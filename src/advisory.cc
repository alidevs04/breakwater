#include "breakwater/advisory.h"

#include <algorithm>
#include <cmath>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] bool mutable_advisory_state(const AdvisoryState state) {
  return state == AdvisoryState::draft || state == AdvisoryState::issued ||
         state == AdvisoryState::revised || state == AdvisoryState::clearance_pending;
}

void append_decision(
    Advisory& advisory, const Timestamp occurred_at, std::string actor, std::string action,
    std::string rationale, std::optional<EvidenceReference> evidence = std::nullopt) {
  advisory.decisions.push_back(AdvisoryDecision{
      occurred_at, std::move(actor), std::move(action), std::move(rationale),
      std::move(evidence)});
  ++advisory.revision;
}

[[nodiscard]] AdvisoryBoundary derive_boundary(
    const AssetNetwork& network, const IsolationPlan& isolation,
    const HydraulicScreen& hydraulic, const AdvisoryPolicy& policy) {
  AdvisoryBoundary boundary;
  boundary.nodes = isolation.interrupted_nodes;
  boundary.estimated_population = isolation.affected_population;
  boundary.interrupted_demand = isolation.interrupted_demand;
  for (const auto& [id, state] : hydraulic.nodes) {
    if (!state.supplied || state.pressure.value() < policy.pressure_loss_threshold_kpa) {
      boundary.nodes.insert(id);
    }
  }
  for (const NodeId& node : boundary.nodes) {
    const auto found = network.junctions().find(node);
    if (found != network.junctions().end()) boundary.zones.insert(found->second.zone_id);
  }
  if (policy.include_entire_zone_on_source_loss) {
    std::set<ZoneId> source_loss_zones;
    for (const auto& [id, junction] : network.junctions()) {
      const auto state = hydraulic.nodes.find(id);
      if (junction.source && state != hydraulic.nodes.end() && !state->second.supplied) {
        source_loss_zones.insert(junction.zone_id);
      }
    }
    for (const auto& [id, junction] : network.junctions()) {
      if (source_loss_zones.contains(junction.zone_id)) boundary.nodes.insert(id);
    }
    boundary.zones.insert(source_loss_zones.begin(), source_loss_zones.end());
  }
  boundary.interrupted_demand = network.demand_for_nodes(boundary.nodes);
  if (boundary.estimated_population == 0) {
    for (const ZoneId& zone_id : boundary.zones) {
      const auto zone = network.zones().find(zone_id);
      if (zone != network.zones().end()) boundary.estimated_population += zone->second.population;
    }
  }
  return boundary;
}

}  // namespace

Result<void> validate_advisory_boundary(const AdvisoryBoundary& boundary) {
  if (boundary.nodes.empty() || boundary.zones.empty()) {
    return Error{ErrorCode::invalid_argument, "advisory boundary requires nodes and zones"};
  }
  if (!std::isfinite(boundary.interrupted_demand.value()) ||
      boundary.interrupted_demand.value() < 0.0 || boundary.estimated_population > 1000000000U) {
    return Error{ErrorCode::invalid_argument, "advisory boundary impact is invalid"};
  }
  return {};
}

AdvisoryService::AdvisoryService(AdvisoryPolicy policy) : policy_(std::move(policy)) {}

Result<Advisory> AdvisoryService::create(
    const AdvisoryId& id, const IncidentId& incident_id, const AdvisoryCause cause,
    const AssetNetwork& network, const IsolationPlan& isolation,
    const HydraulicScreen& hydraulic, const Timestamp created_at, std::string actor) const {
  if (id.empty() || incident_id.empty() || !valid_text(actor, 160)) {
    return Error{ErrorCode::invalid_argument, "advisory identity or actor is invalid"};
  }
  if (!network.finalized() || hydraulic.nodes.size() != network.junctions().size()) {
    return Error{ErrorCode::relationship_error,
                 "advisory requires matching finalized network and hydraulic screen"};
  }
  if (!std::isfinite(policy_.pressure_loss_threshold_kpa) ||
      policy_.pressure_loss_threshold_kpa < 0.0 || policy_.maximum_notice_bytes == 0) {
    return Error{ErrorCode::invalid_argument, "advisory policy contains invalid limits"};
  }
  Advisory advisory;
  advisory.id = id;
  advisory.incident_id = incident_id;
  advisory.cause = cause;
  advisory.created_at = created_at;
  advisory.boundary = derive_boundary(network, isolation, hydraulic, policy_);
  if (auto valid = validate_advisory_boundary(advisory.boundary); !valid) return valid.error();
  append_decision(advisory, created_at, std::move(actor), "created",
                  "boundary derived from isolation and hydraulic evidence");
  return advisory;
}

Result<void> AdvisoryService::add_notice(
    Advisory& advisory, const Timestamp created_at, std::string author, std::string title,
    std::string body, std::set<AudienceKind> audiences, std::string rationale) const {
  if (!mutable_advisory_state(advisory.state)) {
    return Error{ErrorCode::invalid_transition, "notice cannot be added in current state"};
  }
  if (created_at < advisory.created_at || !valid_text(author, 160) ||
      !valid_text(title, 300) || body.empty() || body.size() > policy_.maximum_notice_bytes ||
      audiences.empty() || !valid_text(rationale, 500)) {
    return Error{ErrorCode::invalid_argument, "notice content or time is invalid"};
  }
  const std::uint64_t revision = static_cast<std::uint64_t>(advisory.notices.size()) + 1U;
  advisory.notices.push_back(NoticeRevision{
      revision, created_at, author, std::move(title), std::move(body), std::move(audiences),
      rationale});
  append_decision(advisory, created_at, std::move(author), "notice_revised", std::move(rationale));
  return {};
}

Result<void> AdvisoryService::issue(
    Advisory& advisory, const Timestamp effective_at, std::string authority,
    std::string rationale) const {
  if (advisory.state != AdvisoryState::draft) {
    return Error{ErrorCode::invalid_transition, "only a draft advisory can be issued"};
  }
  if (effective_at < advisory.created_at || !valid_text(authority, 160) ||
      !valid_text(rationale, 500) || (policy_.require_notice_for_issue && advisory.notices.empty())) {
    return Error{ErrorCode::invalid_argument, "issue authority, time, rationale, or notice is invalid"};
  }
  advisory.state = AdvisoryState::issued;
  advisory.effective_at = effective_at;
  advisory.authority = authority;
  append_decision(advisory, effective_at, std::move(authority), "issued", std::move(rationale));
  return {};
}

Result<void> AdvisoryService::revise_boundary(
    Advisory& advisory, AdvisoryBoundary boundary, const Timestamp revised_at,
    std::string actor, std::string rationale) const {
  if (advisory.state != AdvisoryState::issued && advisory.state != AdvisoryState::revised &&
      advisory.state != AdvisoryState::clearance_pending) {
    return Error{ErrorCode::invalid_transition, "advisory boundary cannot be revised in current state"};
  }
  if (auto valid = validate_advisory_boundary(boundary); !valid) return valid.error();
  if (!advisory.effective_at.has_value() || revised_at < advisory.effective_at.value() ||
      !valid_text(actor, 160) || !valid_text(rationale, 500)) {
    return Error{ErrorCode::invalid_argument, "boundary revision metadata is invalid"};
  }
  advisory.boundary = std::move(boundary);
  advisory.state = AdvisoryState::revised;
  advisory.clearance.reset();
  append_decision(advisory, revised_at, std::move(actor), "boundary_revised", std::move(rationale));
  return {};
}

Result<void> AdvisoryService::attach_sampling_plan(
    Advisory& advisory, const SamplingPlan& plan, const Timestamp attached_at,
    std::string actor) const {
  if (advisory.state != AdvisoryState::issued && advisory.state != AdvisoryState::revised &&
      advisory.state != AdvisoryState::clearance_pending) {
    return Error{ErrorCode::invalid_transition, "sampling plan cannot be attached in current state"};
  }
  if (plan.advisory_id != advisory.id || !valid_text(actor, 160) ||
      attached_at < advisory.created_at) {
    return Error{ErrorCode::relationship_error, "sampling plan does not match advisory"};
  }
  if (auto valid = validate_sampling_plan(plan); !valid) return valid.error();
  advisory.sampling_plan_id = plan.id;
  advisory.clearance.reset();
  advisory.state = AdvisoryState::clearance_pending;
  append_decision(advisory, attached_at, std::move(actor), "sampling_plan_attached", plan.id);
  return {};
}

Result<void> AdvisoryService::record_clearance(
    Advisory& advisory, ClearanceAssessment clearance, const Timestamp assessed_at,
    std::string actor) const {
  if (advisory.state != AdvisoryState::clearance_pending &&
      advisory.state != AdvisoryState::revised) {
    return Error{ErrorCode::invalid_transition, "clearance cannot be recorded in current state"};
  }
  if ((policy_.require_sampling_plan_for_clearance && !advisory.sampling_plan_id.has_value()) ||
      !valid_text(actor, 160) || assessed_at < advisory.created_at) {
    return Error{ErrorCode::invalid_argument, "clearance metadata or sampling plan is invalid"};
  }
  const std::string rationale =
      clearance.state == ClearanceState::eligible ? "clearance eligible" :
      clearance.state == ClearanceState::hold ? "clearance hold" : "clearance incomplete";
  advisory.clearance = std::move(clearance);
  advisory.state = AdvisoryState::clearance_pending;
  append_decision(advisory, assessed_at, std::move(actor), "clearance_assessed", rationale);
  return {};
}

Result<void> AdvisoryService::lift(
    Advisory& advisory, const Timestamp lifted_at, std::string authority,
    EvidenceReference restoration_evidence, std::string rationale) const {
  if (advisory.state != AdvisoryState::clearance_pending) {
    return Error{ErrorCode::invalid_transition, "advisory cannot be lifted in current state"};
  }
  if (!advisory.clearance.has_value() ||
      advisory.clearance->state != ClearanceState::eligible) {
    return Error{ErrorCode::infeasible, "advisory clearance is not eligible"};
  }
  if (!advisory.effective_at.has_value() || lifted_at <= advisory.effective_at.value() ||
      !valid_text(authority, 160) || !valid_text(rationale, 500)) {
    return Error{ErrorCode::invalid_argument, "lift authority, time, or rationale is invalid"};
  }
  if (auto valid = restoration_evidence.validate(); !valid) return valid.error();
  if (restoration_evidence.observed_at > lifted_at) {
    return Error{ErrorCode::invalid_argument, "restoration evidence postdates advisory lift"};
  }
  advisory.state = AdvisoryState::lifted;
  advisory.lifted_at = lifted_at;
  append_decision(advisory, lifted_at, std::move(authority), "lifted", std::move(rationale),
                  std::move(restoration_evidence));
  return {};
}

Result<void> AdvisoryService::cancel_draft(
    Advisory& advisory, const Timestamp cancelled_at, std::string actor,
    std::string rationale) const {
  if (advisory.state != AdvisoryState::draft) {
    return Error{ErrorCode::invalid_transition, "only draft advisory can be cancelled"};
  }
  if (cancelled_at < advisory.created_at || !valid_text(actor, 160) ||
      !valid_text(rationale, 500)) {
    return Error{ErrorCode::invalid_argument, "cancellation metadata is invalid"};
  }
  advisory.state = AdvisoryState::cancelled;
  append_decision(advisory, cancelled_at, std::move(actor), "cancelled", std::move(rationale));
  return {};
}

std::string advisory_state_name(const AdvisoryState state) {
  switch (state) {
    case AdvisoryState::draft: return "draft";
    case AdvisoryState::issued: return "issued";
    case AdvisoryState::revised: return "revised";
    case AdvisoryState::clearance_pending: return "clearance_pending";
    case AdvisoryState::lifted: return "lifted";
    case AdvisoryState::cancelled: return "cancelled";
  }
  return "unknown";
}

}  // namespace breakwater

