#include "breakwater/compliance.h"

#include <algorithm>
#include <iomanip>
#include <set>
#include <sstream>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum;
}

[[nodiscard]] std::string json_escape(const std::string_view value) {
  std::ostringstream output;
  for (const unsigned char character : value) {
    switch (character) {
      case '"': output << "\\\""; break;
      case '\\': output << "\\\\"; break;
      case '\b': output << "\\b"; break;
      case '\f': output << "\\f"; break;
      case '\n': output << "\\n"; break;
      case '\r': output << "\\r"; break;
      case '\t': output << "\\t"; break;
      default:
        if (character < 0x20U) {
          output << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                 << static_cast<unsigned>(character) << std::dec;
        } else {
          output << static_cast<char>(character);
        }
    }
  }
  return output.str();
}

[[nodiscard]] std::string summarize_event(const IncidentEvent& event) {
  switch (event.type) {
    case IncidentEventType::reported:
      return "Incident reported for pipe " + event.attributes.at("suspected_pipe");
    case IncidentEventType::field_verified:
      return "Field verification completed";
    case IncidentEventType::triaged:
      return "Incident triaged as " + event.attributes.at("severity");
    case IncidentEventType::isolation_authorized:
      return "Isolation plan authorized";
    case IncidentEventType::valve_operation_recorded:
      return "Valve " + event.attributes.at("valve_id") +
             (event.attributes.at("closed") == "true" ? " closed" : " reopened");
    case IncidentEventType::isolation_confirmed:
      return "Isolation confirmed by pressure evidence";
    case IncidentEventType::repair_started:
      return "Repair work started";
    case IncidentEventType::repair_completed:
      return "Repair work completed";
    case IncidentEventType::flushing_started:
      return "Flushing started";
    case IncidentEventType::flushing_completed:
      return "Flushing completed";
    case IncidentEventType::advisory_attached:
      return "Public health advisory attached";
    case IncidentEventType::sampling_cleared:
      return "Water quality sampling cleared";
    case IncidentEventType::restoration_authorized:
      return "Restoration authorized";
    case IncidentEventType::service_restored:
      return "Service restored";
    case IncidentEventType::evidence_attached:
      return "Additional evidence attached";
    case IncidentEventType::incident_closed:
      return "Incident closed";
    case IncidentEventType::incident_cancelled:
      return "Incident cancelled";
    case IncidentEventType::note_added:
      return "Operational note added";
  }
  return "Incident event";
}

[[nodiscard]] std::optional<Timestamp> event_time(
    const std::vector<IncidentEvent>& events, const IncidentEventType type) {
  const auto found = std::find_if(events.begin(), events.end(),
      [type](const IncidentEvent& event) { return event.type == type; });
  return found == events.end() ? std::nullopt : std::optional<Timestamp>(found->occurred_at);
}

[[nodiscard]] double minutes_between(
    const std::optional<Timestamp>& start, const std::optional<Timestamp>& end) {
  if (!start.has_value() || !end.has_value() || end.value() < start.value()) return 0.0;
  return static_cast<double>(
      end->seconds_since_epoch() - start->seconds_since_epoch()) / 60.0;
}

void finding(
    CompliancePacket& packet, std::string code, const ComplianceFindingLevel level,
    std::string message, std::string related = {}) {
  packet.findings.push_back(ComplianceFinding{
      std::move(code), level, std::move(message), std::move(related)});
}

[[nodiscard]] std::string evidence_category(const IncidentEventType type) {
  switch (type) {
    case IncidentEventType::field_verified: return "field_verification";
    case IncidentEventType::valve_operation_recorded: return "valve_operation";
    case IncidentEventType::isolation_confirmed: return "isolation";
    case IncidentEventType::repair_completed: return "repair";
    case IncidentEventType::flushing_completed: return "flushing";
    case IncidentEventType::service_restored: return "restoration";
    default: return "incident";
  }
}

}  // namespace

ComplianceBuilder::ComplianceBuilder(CompliancePolicy policy) : policy_(std::move(policy)) {}

Result<CompliancePacket> ComplianceBuilder::build(
    const ComplianceInputs& inputs, const Timestamp generated_at,
    std::string generated_by) const {
  if (inputs.incident == nullptr || !valid_text(generated_by, 160) ||
      policy_.maximum_findings == 0) {
    return Error{ErrorCode::invalid_argument, "compliance inputs or generator are invalid"};
  }
  const IncidentCase& incident = *inputs.incident;
  const IncidentSnapshot& snapshot = incident.snapshot();
  if (snapshot.state != IncidentState::restored && snapshot.state != IncidentState::closed) {
    return Error{ErrorCode::infeasible, "compliance packet requires restored or closed incident"};
  }
  if (policy_.require_closed_incident && snapshot.state != IncidentState::closed) {
    return Error{ErrorCode::infeasible, "policy requires closed incident"};
  }
  if (generated_at < snapshot.updated_at) {
    return Error{ErrorCode::invalid_argument, "packet generation predates latest incident event"};
  }

  CompliancePacket packet;
  packet.incident_id = snapshot.id;
  packet.generated_at = generated_at;
  packet.generated_by = std::move(generated_by);
  packet.incident_state = snapshot.state;
  packet.metrics.event_count = incident.events().size();
  packet.metrics.affected_population = inputs.affected_population;
  packet.metrics.affected_facilities = inputs.affected_facilities;

  std::set<std::string> evidence_ids;
  for (const IncidentEvent& event : incident.events()) {
    packet.chronology.push_back(ChronologyEntry{
        event.sequence, event.occurred_at, incident_event_type_name(event.type), event.actor,
        summarize_event(event)});
    const auto evidence = event.attributes.find("evidence_id");
    if (evidence != event.attributes.end() && evidence_ids.insert(evidence->second).second) {
      packet.evidence.push_back(EvidenceManifestEntry{
          evidence->second, evidence_category(event.type), event.event_id});
    }
  }
  for (const std::string& id : snapshot.evidence_ids) {
    if (evidence_ids.insert(id).second) {
      packet.evidence.push_back(EvidenceManifestEntry{id, "incident", "snapshot"});
    }
  }
  std::sort(packet.evidence.begin(), packet.evidence.end(),
            [](const EvidenceManifestEntry& left, const EvidenceManifestEntry& right) {
              return left.id < right.id;
            });
  if (policy_.require_evidence_manifest && packet.evidence.empty()) {
    finding(packet, "EVIDENCE_EMPTY", ComplianceFindingLevel::exception,
            "incident has no evidence manifest");
  }

  const auto reported = event_time(incident.events(), IncidentEventType::reported);
  const auto verified = event_time(incident.events(), IncidentEventType::field_verified);
  const auto isolated = event_time(incident.events(), IncidentEventType::isolation_confirmed);
  const auto repair_started = event_time(incident.events(), IncidentEventType::repair_started);
  const auto repair_completed = event_time(incident.events(), IncidentEventType::repair_completed);
  const auto restored = event_time(incident.events(), IncidentEventType::service_restored);
  packet.metrics.minutes_to_verification = minutes_between(reported, verified);
  packet.metrics.minutes_to_isolation = minutes_between(reported, isolated);
  packet.metrics.repair_duration_minutes = minutes_between(repair_started, repair_completed);
  packet.metrics.outage_duration_minutes = minutes_between(reported, restored);

  if (snapshot.advisory_id.has_value()) {
    if (inputs.advisory == nullptr || inputs.advisory->id != snapshot.advisory_id.value()) {
      finding(packet, "ADVISORY_MISSING", ComplianceFindingLevel::exception,
              "incident references an advisory not included in packet",
              snapshot.advisory_id->value());
    } else {
      packet.declarations["advisory_state"] = advisory_state_name(inputs.advisory->state);
      packet.declarations["advisory_revision"] = std::to_string(inputs.advisory->revision);
      if (policy_.require_lifted_advisory && inputs.advisory->state != AdvisoryState::lifted) {
        finding(packet, "ADVISORY_NOT_LIFTED", ComplianceFindingLevel::exception,
                "linked advisory has not been lifted", inputs.advisory->id.value());
      }
    }
  }
  if (inputs.sampling != nullptr) {
    packet.metrics.samples_assessed = inputs.sampling->samples().size();
    std::size_t invalidated = 0;
    for (const auto& [id, sample] : inputs.sampling->samples()) {
      if (sample.state == SampleState::invalidated) {
        ++invalidated;
        finding(packet, "SAMPLE_INVALIDATED", ComplianceFindingLevel::warning,
                "sample was invalidated: " + sample.invalidation_reason, id.value());
      }
    }
    packet.declarations["invalidated_samples"] = std::to_string(invalidated);
  }
  if (inputs.dispatch != nullptr) {
    for (const CrewAssignment& assignment : inputs.dispatch->assignments) {
      packet.metrics.total_crew_travel_minutes += assignment.travel_minutes;
    }
    for (const UnassignedWork& work : inputs.dispatch->unassigned) {
      finding(packet, "WORK_UNASSIGNED", ComplianceFindingLevel::warning,
              "work package remained unassigned", work.work_id.value());
    }
  }
  if (inputs.inventory != nullptr) {
    for (const auto& [id, reservation] : inputs.inventory->reservations()) {
      if (policy_.require_consumed_repair_materials && !reservation.consumed) {
        const auto level = reservation.released ? ComplianceFindingLevel::information
                                                : ComplianceFindingLevel::exception;
        finding(packet, "MATERIAL_NOT_CONSUMED", level,
                reservation.released ? "material reservation was released"
                                     : "material reservation remains active",
                id);
      }
    }
  }
  if (inputs.permits != nullptr) {
    for (const auto& [id, permit] : inputs.permits->permits()) {
      if (permit.incident_ids.contains(snapshot.id) && permit.state == PermitState::approved) {
        finding(packet, "PERMIT_STILL_OPEN", ComplianceFindingLevel::warning,
                "approved permit has not been closed", id);
      }
    }
  }
  if (packet.findings.size() > policy_.maximum_findings) {
    return Error{ErrorCode::limit_exceeded, "compliance finding count exceeds policy"};
  }
  packet.declarations["incident_version"] = std::to_string(snapshot.version);
  packet.declarations["external_reference"] = snapshot.external_reference;
  packet.canonical_json = render_compliance_json(packet);
  packet.sha256 = hex_digest(sha256(packet.canonical_json));
  return packet;
}

std::string render_compliance_json(const CompliancePacket& packet) {
  std::ostringstream output;
  output << std::setprecision(15);
  output << "{\"schema\":\"" << json_escape(packet.schema) << "\","
         << "\"incident_id\":\"" << json_escape(packet.incident_id.value()) << "\","
         << "\"generated_at\":\"" << packet.generated_at.format() << "\","
         << "\"generated_by\":\"" << json_escape(packet.generated_by) << "\","
         << "\"incident_state\":\"" << incident_state_name(packet.incident_state) << "\","
         << "\"metrics\":{"
         << "\"minutes_to_verification\":" << packet.metrics.minutes_to_verification << ','
         << "\"minutes_to_isolation\":" << packet.metrics.minutes_to_isolation << ','
         << "\"repair_duration_minutes\":" << packet.metrics.repair_duration_minutes << ','
         << "\"outage_duration_minutes\":" << packet.metrics.outage_duration_minutes << ','
         << "\"total_crew_travel_minutes\":" << packet.metrics.total_crew_travel_minutes << ','
         << "\"affected_population\":" << packet.metrics.affected_population << ','
         << "\"affected_facilities\":" << packet.metrics.affected_facilities << ','
         << "\"samples_assessed\":" << packet.metrics.samples_assessed << ','
         << "\"event_count\":" << packet.metrics.event_count << "},";
  output << "\"chronology\":[";
  for (std::size_t index = 0; index < packet.chronology.size(); ++index) {
    const ChronologyEntry& entry = packet.chronology[index];
    if (index != 0) output << ',';
    output << "{\"sequence\":" << entry.sequence << ",\"occurred_at\":\""
           << entry.occurred_at.format() << "\",\"event_type\":\""
           << json_escape(entry.event_type) << "\",\"actor\":\""
           << json_escape(entry.actor) << "\",\"summary\":\""
           << json_escape(entry.summary) << "\"}";
  }
  output << "],\"evidence\":[";
  for (std::size_t index = 0; index < packet.evidence.size(); ++index) {
    const EvidenceManifestEntry& entry = packet.evidence[index];
    if (index != 0) output << ',';
    output << "{\"id\":\"" << json_escape(entry.id) << "\",\"category\":\""
           << json_escape(entry.category) << "\",\"source_event\":\""
           << json_escape(entry.source_event) << "\"}";
  }
  output << "],\"findings\":[";
  for (std::size_t index = 0; index < packet.findings.size(); ++index) {
    const ComplianceFinding& entry = packet.findings[index];
    if (index != 0) output << ',';
    output << "{\"code\":\"" << json_escape(entry.code) << "\",\"level\":\""
           << compliance_finding_level_name(entry.level) << "\",\"message\":\""
           << json_escape(entry.message) << "\",\"related_reference\":\""
           << json_escape(entry.related_reference) << "\"}";
  }
  output << "],\"declarations\":{";
  std::size_t declaration_index = 0;
  for (const auto& [key, value] : packet.declarations) {
    if (declaration_index++ != 0) output << ',';
    output << '"' << json_escape(key) << "\":\"" << json_escape(value) << '"';
  }
  output << "}}";
  return output.str();
}

Result<void> verify_compliance_packet(const CompliancePacket& packet) {
  if (packet.schema != "breakwater-compliance-v1" || packet.incident_id.empty() ||
      !valid_text(packet.generated_by, 160) || packet.sha256.size() != 64) {
    return Error{ErrorCode::invalid_argument, "compliance packet envelope is invalid"};
  }
  if (render_compliance_json(packet) != packet.canonical_json) {
    return Error{ErrorCode::integrity_error, "compliance canonical JSON does not match fields"};
  }
  if (hex_digest(sha256(packet.canonical_json)) != packet.sha256) {
    return Error{ErrorCode::integrity_error, "compliance packet digest does not match"};
  }
  std::uint64_t expected = 1;
  for (const ChronologyEntry& entry : packet.chronology) {
    if (entry.sequence != expected++) {
      return Error{ErrorCode::integrity_error, "compliance chronology is not contiguous"};
    }
  }
  return {};
}

std::string compliance_finding_level_name(const ComplianceFindingLevel level) {
  switch (level) {
    case ComplianceFindingLevel::information: return "information";
    case ComplianceFindingLevel::warning: return "warning";
    case ComplianceFindingLevel::exception: return "exception";
  }
  return "unknown";
}

}  // namespace breakwater

