#include "breakwater/incident.h"

#include <algorithm>
#include <charconv>
#include <limits>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] const std::string& required_attribute(
    const IncidentEvent& event, std::string_view key) {
  static const std::string empty;
  const auto found = event.attributes.find(std::string(key));
  return found == event.attributes.end() ? empty : found->second;
}

[[nodiscard]] Result<IncidentSeverity> parse_severity(std::string_view value) {
  if (value == "minor") return IncidentSeverity::minor;
  if (value == "moderate") return IncidentSeverity::moderate;
  if (value == "major") return IncidentSeverity::major;
  if (value == "critical") return IncidentSeverity::critical;
  return Error{ErrorCode::invalid_format, "unknown incident severity"};
}

[[nodiscard]] std::string severity_name(const IncidentSeverity severity) {
  switch (severity) {
    case IncidentSeverity::minor: return "minor";
    case IncidentSeverity::moderate: return "moderate";
    case IncidentSeverity::major: return "major";
    case IncidentSeverity::critical: return "critical";
  }
  return "unknown";
}

[[nodiscard]] Result<bool> parse_boolean(std::string_view value) {
  if (value == "true") return true;
  if (value == "false") return false;
  return Error{ErrorCode::invalid_format, "event boolean attribute is invalid"};
}

[[nodiscard]] std::vector<std::string_view> split_csv(std::string_view value) {
  if (value.empty()) return {};
  return split_view(value, ',');
}

[[nodiscard]] std::string join_valves(const std::vector<ValveId>& valves) {
  std::string result;
  for (std::size_t index = 0; index < valves.size(); ++index) {
    if (index != 0) result.push_back(',');
    result += valves[index].value();
  }
  return result;
}

[[nodiscard]] bool state_is_terminal(const IncidentState state) {
  return state == IncidentState::closed || state == IncidentState::cancelled;
}

}  // namespace

Result<void> validate_incident_event(const IncidentEvent& event) {
  if (!valid_text(event.event_id, 160) || event.incident_id.empty() || event.sequence == 0 ||
      !valid_text(event.actor, 160) || !valid_text(event.source, 80) ||
      (!event.correlation_id.empty() && !valid_text(event.correlation_id, 160)) ||
      event.attributes.size() > 1000) {
    return Error{ErrorCode::invalid_argument, "incident event envelope is invalid"};
  }
  std::size_t payload_bytes = 0;
  for (const auto& [key, value] : event.attributes) {
    if (!valid_text(key, 100) || value.size() > 20000 ||
        value.find_first_of("\r\n|") != std::string::npos) {
      return Error{ErrorCode::invalid_argument, "incident event attribute is invalid", 0, key};
    }
    if (payload_bytes > 1000000U - key.size() - value.size()) {
      return Error{ErrorCode::limit_exceeded, "incident event payload is too large"};
    }
    payload_bytes += key.size() + value.size();
  }
  return {};
}

Result<IncidentCase> IncidentCase::report(
    const IncidentId& id, const PipeId& suspected_pipe, const IncidentSeverity severity,
    const Timestamp reported_at, std::string actor, std::string external_reference,
    std::string description) {
  if (id.empty() || suspected_pipe.empty() || !valid_text(actor, 160) ||
      !valid_text(external_reference, 160) || !valid_text(description, 2000)) {
    return Error{ErrorCode::invalid_argument, "incident report fields are invalid"};
  }
  IncidentCase incident;
  incident.snapshot_.id = id;
  auto emitted = incident.emit(IncidentEventType::reported, reported_at, std::move(actor),
      {{"suspected_pipe", suspected_pipe.value()}, {"severity", severity_name(severity)},
       {"external_reference", std::move(external_reference)},
       {"description", std::move(description)}});
  if (!emitted) return emitted.error();
  return incident;
}

Result<IncidentCase> IncidentCase::replay(const std::vector<IncidentEvent>& events) {
  if (events.empty()) return Error{ErrorCode::missing_record, "incident stream is empty"};
  IncidentCase incident;
  if (auto applied = incident.apply_replay_batch(events); !applied) return applied.error();
  return incident;
}

Result<IncidentCase> IncidentCase::replay_sessions(
    const std::vector<std::vector<IncidentEvent>>& sessions) {
  if (sessions.empty()) return Error{ErrorCode::missing_record, "incident sessions are empty"};
  IncidentCase incident;
  bool observed_event = false;
  for (const auto& session : sessions) {
    if (session.empty()) {
      return Error{ErrorCode::invalid_argument, "incident replay session is empty"};
    }
    if (auto applied = incident.apply_replay_batch(session); !applied) return applied.error();
    observed_event = true;
  }
  if (!observed_event) return Error{ErrorCode::missing_record, "incident sessions contain no events"};
  return incident;
}

Result<void> IncidentCase::apply_replay_batch(const std::vector<IncidentEvent>& events) {
  if (events.empty()) return Error{ErrorCode::invalid_argument, "incident replay batch is empty"};

  // Apply to an owning candidate so a malformed later event cannot leave a partially
  // advanced aggregate visible to the caller.
  IncidentCase candidate = *this;
  const IncidentEvent* batch_anchor = nullptr;
  for (const IncidentEvent& event : events) {
    if (auto applied = candidate.apply(event); !applied) return applied.error();
    candidate.events_.push_back(event);
    if (batch_anchor == nullptr) {
      // Remember the first event of this batch so later events in the same
      // batch can be cross-checked against it (e.g. consistent incident id)
      // without re-walking the vector from the start every iteration.
      batch_anchor = &candidate.events_.back();
    } else if (batch_anchor->incident_id != event.incident_id) {
      return Error{ErrorCode::relationship_error, "replay batch mixes incident ids"};
    }
  }
  *this = std::move(candidate);
  return {};
}

Result<void> IncidentCase::check_command(
    const std::uint64_t expected_version, const Timestamp occurred_at,
    const std::string_view actor) const {
  if (expected_version != snapshot_.version) {
    return Error{ErrorCode::conflict, "incident version does not match expected version"};
  }
  if (state_is_terminal(snapshot_.state)) {
    return Error{ErrorCode::invalid_transition, "incident is in a terminal state"};
  }
  if (occurred_at < snapshot_.updated_at || !valid_text(actor, 160)) {
    return Error{ErrorCode::invalid_argument, "command time or actor is invalid"};
  }
  return {};
}

Result<void> IncidentCase::emit(
    const IncidentEventType type, const Timestamp occurred_at, std::string actor,
    std::map<std::string, std::string> attributes) {
  IncidentEvent event;
  event.event_id = snapshot_.id.value() + ":" + std::to_string(snapshot_.version + 1);
  event.incident_id = snapshot_.id;
  event.sequence = snapshot_.version + 1;
  event.type = type;
  event.occurred_at = occurred_at;
  event.actor = std::move(actor);
  event.source = "operator";
  event.correlation_id = snapshot_.id.value();
  event.attributes = std::move(attributes);
  if (auto applied = apply(event); !applied) return applied.error();
  events_.push_back(event);
  uncommitted_.push_back(std::move(event));
  return {};
}

Result<void> IncidentCase::apply(const IncidentEvent& event) {
  if (auto valid = validate_incident_event(event); !valid) return valid.error();
  if (!snapshot_.id.empty() && event.incident_id != snapshot_.id) {
    return Error{ErrorCode::relationship_error, "event belongs to a different incident"};
  }
  if (event.sequence != snapshot_.version + 1) {
    return Error{ErrorCode::conflict, "event sequence is not contiguous"};
  }
  if (snapshot_.version != 0 && event.occurred_at < snapshot_.updated_at) {
    return Error{ErrorCode::invalid_transition, "event time moved backwards"};
  }
  if (snapshot_.version == 0 && event.type != IncidentEventType::reported) {
    return Error{ErrorCode::invalid_transition, "incident stream must begin with reported event"};
  }

  switch (event.type) {
    case IncidentEventType::reported: {
      if (snapshot_.version != 0) return Error{ErrorCode::invalid_transition, "incident reported twice"};
      auto pipe = PipeId::parse(required_attribute(event, "suspected_pipe"));
      auto severity = parse_severity(required_attribute(event, "severity"));
      if (!pipe) return pipe.error();
      if (!severity) return severity.error();
      snapshot_.id = event.incident_id;
      snapshot_.suspected_pipe = pipe.value();
      snapshot_.severity = severity.value();
      snapshot_.reported_at = event.occurred_at;
      snapshot_.external_reference = required_attribute(event, "external_reference");
      snapshot_.description = required_attribute(event, "description");
      snapshot_.state = IncidentState::reported;
      break;
    }
    case IncidentEventType::field_verified:
      if (snapshot_.state != IncidentState::reported)
        return Error{ErrorCode::invalid_transition, "field verification requires reported state"};
      snapshot_.evidence_ids.insert(required_attribute(event, "evidence_id"));
      snapshot_.state = IncidentState::verified;
      break;
    case IncidentEventType::triaged: {
      if (snapshot_.state != IncidentState::verified)
        return Error{ErrorCode::invalid_transition, "triage requires verified state"};
      auto severity = parse_severity(required_attribute(event, "severity"));
      if (!severity) return severity.error();
      snapshot_.severity = severity.value();
      snapshot_.state = IncidentState::triaged;
      break;
    }
    case IncidentEventType::note_added:
      break;
    case IncidentEventType::isolation_authorized:
      if (snapshot_.state != IncidentState::triaged)
        return Error{ErrorCode::invalid_transition, "isolation authorization requires triage"};
      snapshot_.required_valves.clear();
      for (const std::string_view value : split_csv(required_attribute(event, "valves"))) {
        auto id = ValveId::parse(value);
        if (!id) return id.error();
        snapshot_.required_valves.insert(id.value());
      }
      if (snapshot_.required_valves.empty())
        return Error{ErrorCode::invalid_argument, "isolation requires at least one valve"};
      snapshot_.state = IncidentState::isolation_authorized;
      break;
    case IncidentEventType::valve_operation_recorded: {
      if (snapshot_.state != IncidentState::isolation_authorized &&
          snapshot_.state != IncidentState::isolation_in_progress &&
          snapshot_.state != IncidentState::restoration_authorized) {
        return Error{ErrorCode::invalid_transition, "valve operation is not allowed in current state"};
      }
      auto id = ValveId::parse(required_attribute(event, "valve_id"));
      auto closed = parse_boolean(required_attribute(event, "closed"));
      if (!id) return id.error();
      if (!closed) return closed.error();
      if (!snapshot_.required_valves.contains(id.value()))
        return Error{ErrorCode::relationship_error, "valve is not part of authorized plan"};
      if (closed.value()) {
        snapshot_.closed_valves.insert(id.value());
        snapshot_.reopened_valves.erase(id.value());
        snapshot_.state = IncidentState::isolation_in_progress;
      } else {
        if (snapshot_.state != IncidentState::restoration_authorized)
          return Error{ErrorCode::invalid_transition, "valves can reopen only during restoration"};
        snapshot_.reopened_valves.insert(id.value());
      }
      snapshot_.evidence_ids.insert(required_attribute(event, "evidence_id"));
      break;
    }
    case IncidentEventType::isolation_confirmed:
      if (snapshot_.state != IncidentState::isolation_in_progress ||
          snapshot_.closed_valves != snapshot_.required_valves) {
        return Error{ErrorCode::infeasible, "all required valves must be closed before isolation"};
      }
      snapshot_.evidence_ids.insert(required_attribute(event, "evidence_id"));
      snapshot_.state = IncidentState::isolated;
      break;
    case IncidentEventType::repair_started:
      if (snapshot_.state != IncidentState::isolated)
        return Error{ErrorCode::invalid_transition, "repair requires confirmed isolation"};
      snapshot_.state = IncidentState::repair_in_progress;
      break;
    case IncidentEventType::repair_completed:
      if (snapshot_.state != IncidentState::repair_in_progress)
        return Error{ErrorCode::invalid_transition, "repair completion requires active repair"};
      snapshot_.repair_complete = true;
      snapshot_.evidence_ids.insert(required_attribute(event, "evidence_id"));
      snapshot_.state = IncidentState::repaired;
      break;
    case IncidentEventType::flushing_started:
      if (snapshot_.state != IncidentState::repaired)
        return Error{ErrorCode::invalid_transition, "flushing requires completed repair"};
      snapshot_.state = IncidentState::flushing;
      break;
    case IncidentEventType::flushing_completed:
      if (snapshot_.state != IncidentState::flushing)
        return Error{ErrorCode::invalid_transition, "flushing completion requires flushing state"};
      snapshot_.flushing_complete = true;
      snapshot_.evidence_ids.insert(required_attribute(event, "evidence_id"));
      snapshot_.state = IncidentState::sampling;
      break;
    case IncidentEventType::advisory_attached: {
      auto advisory = AdvisoryId::parse(required_attribute(event, "advisory_id"));
      if (!advisory) return advisory.error();
      snapshot_.advisory_id = advisory.value();
      break;
    }
    case IncidentEventType::sampling_cleared:
      if (snapshot_.state != IncidentState::sampling)
        return Error{ErrorCode::invalid_transition, "sampling clearance requires sampling state"};
      snapshot_.sampling_clearance = true;
      break;
    case IncidentEventType::restoration_authorized:
      if (snapshot_.state != IncidentState::sampling || !snapshot_.sampling_clearance ||
          !snapshot_.flushing_complete || !snapshot_.repair_complete) {
        return Error{ErrorCode::infeasible, "restoration prerequisites are incomplete"};
      }
      snapshot_.state = IncidentState::restoration_authorized;
      break;
    case IncidentEventType::service_restored:
      if (snapshot_.state != IncidentState::restoration_authorized ||
          snapshot_.reopened_valves != snapshot_.required_valves) {
        return Error{ErrorCode::infeasible, "all planned valves must reopen before restoration"};
      }
      snapshot_.evidence_ids.insert(required_attribute(event, "evidence_id"));
      snapshot_.state = IncidentState::restored;
      break;
    case IncidentEventType::evidence_attached:
      snapshot_.evidence_ids.insert(required_attribute(event, "evidence_id"));
      break;
    case IncidentEventType::incident_closed:
      if (snapshot_.state != IncidentState::restored)
        return Error{ErrorCode::invalid_transition, "closeout requires restored state"};
      snapshot_.state = IncidentState::closed;
      break;
    case IncidentEventType::incident_cancelled:
      if (snapshot_.state != IncidentState::reported && snapshot_.state != IncidentState::verified &&
          snapshot_.state != IncidentState::triaged)
        return Error{ErrorCode::invalid_transition, "incident is too advanced to cancel"};
      snapshot_.state = IncidentState::cancelled;
      break;
  }
  snapshot_.updated_at = event.occurred_at;
  snapshot_.version = event.sequence;
  return {};
}

Result<void> IncidentCase::field_verify(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string evidence_id, std::string observation) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(evidence_id, 160) || !valid_text(observation, 2000))
    return Error{ErrorCode::invalid_argument, "verification evidence or observation is invalid"};
  return emit(IncidentEventType::field_verified, occurred_at, std::move(actor),
              {{"evidence_id", std::move(evidence_id)}, {"observation", std::move(observation)}});
}

Result<void> IncidentCase::triage(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    const IncidentSeverity severity, std::string rationale) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(rationale, 1000)) return Error{ErrorCode::invalid_argument, "triage rationale is invalid"};
  return emit(IncidentEventType::triaged, occurred_at, std::move(actor),
              {{"severity", severity_name(severity)}, {"rationale", std::move(rationale)}});
}

Result<void> IncidentCase::add_note(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string note) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(note, 4000)) return Error{ErrorCode::invalid_argument, "incident note is invalid"};
  return emit(IncidentEventType::note_added, occurred_at, std::move(actor),
              {{"note", std::move(note)}});
}

Result<void> IncidentCase::authorize_isolation(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::vector<ValveId> required_valves, std::string plan_reference) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (required_valves.empty() || required_valves.size() > 1000 ||
      !valid_text(plan_reference, 300))
    return Error{ErrorCode::invalid_argument, "isolation plan reference or valves are invalid"};
  std::sort(required_valves.begin(), required_valves.end());
  if (std::adjacent_find(required_valves.begin(), required_valves.end()) != required_valves.end())
    return Error{ErrorCode::duplicate_record, "isolation plan repeats a valve"};
  return emit(IncidentEventType::isolation_authorized, occurred_at, std::move(actor),
              {{"valves", join_valves(required_valves)},
               {"plan_reference", std::move(plan_reference)}});
}

Result<void> IncidentCase::record_valve_operation(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    const ValveId& valve_id, const bool closed, std::string evidence_id) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (valve_id.empty() || !valid_text(evidence_id, 160))
    return Error{ErrorCode::invalid_argument, "valve operation evidence is invalid"};
  return emit(IncidentEventType::valve_operation_recorded, occurred_at, std::move(actor),
              {{"valve_id", valve_id.value()}, {"closed", closed ? "true" : "false"},
               {"evidence_id", std::move(evidence_id)}});
}

Result<void> IncidentCase::confirm_isolation(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string pressure_evidence_id) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(pressure_evidence_id, 160))
    return Error{ErrorCode::invalid_argument, "pressure evidence id is invalid"};
  return emit(IncidentEventType::isolation_confirmed, occurred_at, std::move(actor),
              {{"evidence_id", std::move(pressure_evidence_id)}});
}

Result<void> IncidentCase::start_repair(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string work_order) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(work_order, 160)) return Error{ErrorCode::invalid_argument, "work order is invalid"};
  return emit(IncidentEventType::repair_started, occurred_at, std::move(actor),
              {{"work_order", std::move(work_order)}});
}

Result<void> IncidentCase::complete_repair(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string repair_method, std::string evidence_id) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(repair_method, 1000) || !valid_text(evidence_id, 160))
    return Error{ErrorCode::invalid_argument, "repair method or evidence is invalid"};
  return emit(IncidentEventType::repair_completed, occurred_at, std::move(actor),
              {{"repair_method", std::move(repair_method)}, {"evidence_id", std::move(evidence_id)}});
}

Result<void> IncidentCase::start_flushing(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string flushing_plan) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(flushing_plan, 160))
    return Error{ErrorCode::invalid_argument, "flushing plan reference is invalid"};
  return emit(IncidentEventType::flushing_started, occurred_at, std::move(actor),
              {{"flushing_plan", std::move(flushing_plan)}});
}

Result<void> IncidentCase::complete_flushing(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string volume_litres, std::string evidence_id) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  auto volume = parse_decimal(volume_litres, 0.01, 10000000000.0, "flush volume");
  if (!volume || !valid_text(evidence_id, 160))
    return Error{ErrorCode::invalid_argument, "flush volume or evidence is invalid"};
  return emit(IncidentEventType::flushing_completed, occurred_at, std::move(actor),
              {{"volume_litres", std::move(volume_litres)},
               {"evidence_id", std::move(evidence_id)}});
}

Result<void> IncidentCase::attach_advisory(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    const AdvisoryId& advisory_id) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (advisory_id.empty()) return Error{ErrorCode::invalid_argument, "advisory id is required"};
  return emit(IncidentEventType::advisory_attached, occurred_at, std::move(actor),
              {{"advisory_id", advisory_id.value()}});
}

Result<void> IncidentCase::record_sampling_clearance(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string clearance_reference) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(clearance_reference, 300))
    return Error{ErrorCode::invalid_argument, "clearance reference is invalid"};
  return emit(IncidentEventType::sampling_cleared, occurred_at, std::move(actor),
              {{"clearance_reference", std::move(clearance_reference)}});
}

Result<void> IncidentCase::authorize_restoration(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string authorization_reference) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(authorization_reference, 300))
    return Error{ErrorCode::invalid_argument, "restoration authorization is invalid"};
  return emit(IncidentEventType::restoration_authorized, occurred_at, std::move(actor),
              {{"authorization_reference", std::move(authorization_reference)}});
}

Result<void> IncidentCase::restore_service(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string pressure_evidence_id) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(pressure_evidence_id, 160))
    return Error{ErrorCode::invalid_argument, "restoration pressure evidence is invalid"};
  return emit(IncidentEventType::service_restored, occurred_at, std::move(actor),
              {{"evidence_id", std::move(pressure_evidence_id)}});
}

Result<void> IncidentCase::close(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string compliance_packet_reference) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(compliance_packet_reference, 300))
    return Error{ErrorCode::invalid_argument, "compliance packet reference is invalid"};
  return emit(IncidentEventType::incident_closed, occurred_at, std::move(actor),
              {{"compliance_packet_reference", std::move(compliance_packet_reference)}});
}

Result<void> IncidentCase::cancel(
    const std::uint64_t expected_version, const Timestamp occurred_at, std::string actor,
    std::string reason) {
  if (auto checked = check_command(expected_version, occurred_at, actor); !checked) return checked;
  if (!valid_text(reason, 1000)) return Error{ErrorCode::invalid_argument, "cancellation reason is invalid"};
  return emit(IncidentEventType::incident_cancelled, occurred_at, std::move(actor),
              {{"reason", std::move(reason)}});
}

const IncidentSnapshot& IncidentCase::snapshot() const noexcept { return snapshot_; }
const std::vector<IncidentEvent>& IncidentCase::events() const noexcept { return events_; }

std::vector<IncidentEvent> IncidentCase::take_uncommitted_events() {
  std::vector<IncidentEvent> result;
  result.swap(uncommitted_);
  return result;
}

std::string incident_state_name(const IncidentState state) {
  switch (state) {
    case IncidentState::reported: return "reported";
    case IncidentState::verified: return "verified";
    case IncidentState::triaged: return "triaged";
    case IncidentState::isolation_authorized: return "isolation_authorized";
    case IncidentState::isolation_in_progress: return "isolation_in_progress";
    case IncidentState::isolated: return "isolated";
    case IncidentState::repair_in_progress: return "repair_in_progress";
    case IncidentState::repaired: return "repaired";
    case IncidentState::flushing: return "flushing";
    case IncidentState::sampling: return "sampling";
    case IncidentState::restoration_authorized: return "restoration_authorized";
    case IncidentState::restored: return "restored";
    case IncidentState::closed: return "closed";
    case IncidentState::cancelled: return "cancelled";
  }
  return "unknown";
}

std::string incident_event_type_name(const IncidentEventType type) {
  switch (type) {
    case IncidentEventType::reported: return "reported";
    case IncidentEventType::field_verified: return "field_verified";
    case IncidentEventType::triaged: return "triaged";
    case IncidentEventType::note_added: return "note_added";
    case IncidentEventType::isolation_authorized: return "isolation_authorized";
    case IncidentEventType::valve_operation_recorded: return "valve_operation_recorded";
    case IncidentEventType::isolation_confirmed: return "isolation_confirmed";
    case IncidentEventType::repair_started: return "repair_started";
    case IncidentEventType::repair_completed: return "repair_completed";
    case IncidentEventType::flushing_started: return "flushing_started";
    case IncidentEventType::flushing_completed: return "flushing_completed";
    case IncidentEventType::advisory_attached: return "advisory_attached";
    case IncidentEventType::sampling_cleared: return "sampling_cleared";
    case IncidentEventType::restoration_authorized: return "restoration_authorized";
    case IncidentEventType::service_restored: return "service_restored";
    case IncidentEventType::evidence_attached: return "evidence_attached";
    case IncidentEventType::incident_closed: return "incident_closed";
    case IncidentEventType::incident_cancelled: return "incident_cancelled";
  }
  return "unknown";
}

Result<IncidentEventType> parse_incident_event_type(const std::string_view name) {
  for (int value = static_cast<int>(IncidentEventType::reported);
       value <= static_cast<int>(IncidentEventType::incident_cancelled); ++value) {
    const auto type = static_cast<IncidentEventType>(value);
    if (incident_event_type_name(type) == name) return type;
  }
  return Error{ErrorCode::invalid_format, "unknown incident event type"};
}

}  // namespace breakwater
