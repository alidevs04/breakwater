#include "breakwater/repair.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] Result<void> validate_assessment(
    const Pipe& pipe, const BreakAssessment& assessment) {
  if (assessment.pipe_id != pipe.id || !valid_text(assessment.assessed_by, 160)) {
    return Error{ErrorCode::relationship_error, "break assessment does not match pipe"};
  }
  if (!std::isfinite(assessment.defect_length_mm) || assessment.defect_length_mm < 0.0 ||
      assessment.defect_length_mm > 10000.0 || !std::isfinite(assessment.leak_rate_lps) ||
      assessment.leak_rate_lps < 0.0 || assessment.leak_rate_lps > 100000.0 ||
      !std::isfinite(assessment.burial_depth_metres) ||
      assessment.burial_depth_metres < 0.0 || assessment.burial_depth_metres > 30.0 ||
      !std::isfinite(assessment.groundwater_depth_metres) ||
      assessment.groundwater_depth_metres < 0.0 ||
      !std::isfinite(assessment.traffic_lanes_affected) ||
      assessment.traffic_lanes_affected < 0.0 || assessment.traffic_lanes_affected > 20.0) {
    return Error{ErrorCode::invalid_argument, "break assessment measurements are invalid"};
  }
  return {};
}

[[nodiscard]] PartSpecification repair_part(
    const PartKind kind, const Pipe& pipe, const double tolerance_mm = 0.0) {
  PartSpecification specification;
  specification.kind = kind;
  specification.material = pipe.material;
  specification.minimum_diameter_mm = std::max(0.0, pipe.diameter_mm - tolerance_mm);
  specification.maximum_diameter_mm = pipe.diameter_mm + tolerance_mm;
  specification.pressure_class_kpa = 1600;
  specification.standard = kind == PartKind::repair_clamp ? "AWWA-C230" : "AWWA-C219";
  return specification;
}

[[nodiscard]] PartRequest request(
    std::string line, PartSpecification specification, const std::uint64_t quantity,
    const bool substitutions) {
  PartRequest result;
  result.line_id = std::move(line);
  result.required = std::move(specification);
  result.quantity = quantity;
  result.substitutions_allowed = substitutions;
  return result;
}

[[nodiscard]] double excavation_volume(
    const Pipe& pipe, const BreakAssessment& assessment, const double length,
    const RepairPolicy& policy) {
  const double pipe_width = pipe.diameter_mm / 1000.0;
  const double width = std::max(1.0, pipe_width + policy.trench_width_allowance_metres);
  return length * width * std::max(0.5, assessment.burial_depth_metres + 0.5);
}

void apply_site_requirements(
    RepairAlternative& alternative, const BreakAssessment& assessment) {
  alternative.required_skills.insert(CrewSkill::water_distribution);
  alternative.required_skills.insert(CrewSkill::excavation);
  alternative.required_equipment.insert("excavator");
  alternative.required_equipment.insert("dewatering-pump");
  alternative.required_permits.insert(PermitKind::excavation);
  if (assessment.surface == SurfaceKind::roadway || assessment.traffic_lanes_affected > 0.0) {
    alternative.required_skills.insert(CrewSkill::traffic_control);
    alternative.required_equipment.insert("traffic-control-kit");
    alternative.required_permits.insert(PermitKind::road_opening);
    alternative.required_permits.insert(PermitKind::traffic_control);
  }
  if (assessment.surface == SurfaceKind::watercourse) {
    alternative.required_permits.insert(PermitKind::environmental);
    alternative.required_permits.insert(PermitKind::watercourse_crossing);
  }
  if (assessment.surface == SurfaceKind::railway) {
    alternative.required_permits.insert(PermitKind::railway_access);
  }
  if (assessment.burial_depth_metres >= 1.2) {
    alternative.required_skills.insert(CrewSkill::confined_space);
    alternative.required_permits.insert(PermitKind::confined_space);
  }
  if (assessment.shoring_required) alternative.required_equipment.insert("trench-shoring");
  if (assessment.nearby_utilities) {
    alternative.assumptions.push_back("utility locates and daylighting precede excavation");
  }
}

[[nodiscard]] RepairAlternative clamp_alternative(
    const Pipe& pipe, const BreakAssessment& assessment, const RepairPolicy& policy) {
  RepairAlternative result;
  result.method = RepairMethod::full_circle_clamp;
  result.temporary = assessment.failure_mode == FailureMode::longitudinal_split ||
                     assessment.failure_mode == FailureMode::complete_rupture;
  result.feasible = assessment.failure_mode == FailureMode::circumferential_crack ||
                    assessment.failure_mode == FailureMode::corrosion_hole ||
                    assessment.failure_mode == FailureMode::longitudinal_split;
  if (assessment.defect_length_mm <= 0.0 ||
      assessment.defect_length_mm > policy.clamp_maximum_defect_mm) {
    result.feasible = false;
    result.blockers.push_back("defect length exceeds clamp policy");
  }
  if (assessment.failure_mode == FailureMode::complete_rupture) {
    result.feasible = false;
    result.blockers.push_back("complete rupture requires structural replacement");
  }
  result.excavation_length_metres =
      std::max(1.5, assessment.defect_length_mm / 1000.0 + 1.0);
  result.excavation_volume_cubic_metres =
      excavation_volume(pipe, assessment, result.excavation_length_metres, policy);
  result.estimated_duration_hours = policy.base_setup_hours + 3.0 +
      (assessment.surface == SurfaceKind::roadway ? policy.roadway_restoration_hours : 1.0);
  result.parts.push_back(request("repair-clamp", repair_part(PartKind::repair_clamp, pipe, 25.0),
                                 1, true));
  result.parts.push_back(request("gasket", repair_part(PartKind::gasket, pipe), 1, false));
  apply_site_requirements(result, assessment);
  result.score = result.estimated_duration_hours * 100.0 +
                 result.excavation_volume_cubic_metres * 10.0 +
                 (result.temporary ? 5000.0 : 0.0) + (result.feasible ? 0.0 : 1000000.0);
  return result;
}

[[nodiscard]] RepairAlternative coupling_alternative(
    const Pipe& pipe, const BreakAssessment& assessment, const RepairPolicy& policy) {
  RepairAlternative result;
  result.method = RepairMethod::restrained_coupling;
  result.feasible = assessment.failure_mode == FailureMode::joint_failure ||
                    assessment.failure_mode == FailureMode::circumferential_crack;
  if (!result.feasible) result.blockers.push_back("failure mode is unsuitable for coupling repair");
  result.excavation_length_metres = 2.5;
  result.excavation_volume_cubic_metres =
      excavation_volume(pipe, assessment, result.excavation_length_metres, policy);
  result.estimated_duration_hours = policy.base_setup_hours + 4.0 +
      (assessment.surface == SurfaceKind::roadway ? policy.roadway_restoration_hours : 1.0);
  result.parts.push_back(request("coupling", repair_part(PartKind::coupling, pipe, 10.0), 1, true));
  apply_site_requirements(result, assessment);
  result.score = result.estimated_duration_hours * 100.0 +
                 result.excavation_volume_cubic_metres * 10.0 +
                 (result.feasible ? 0.0 : 1000000.0);
  return result;
}

[[nodiscard]] RepairAlternative replacement_alternative(
    const Pipe& pipe, const BreakAssessment& assessment, const RepairPolicy& policy) {
  RepairAlternative result;
  result.method = RepairMethod::pipe_replacement;
  result.feasible = true;
  result.excavation_length_metres = std::max(
      policy.replacement_allowance_metres,
      assessment.defect_length_mm / 1000.0 + policy.replacement_allowance_metres);
  result.excavation_volume_cubic_metres =
      excavation_volume(pipe, assessment, result.excavation_length_metres, policy);
  result.estimated_duration_hours = policy.base_setup_hours + 8.0 +
      result.excavation_length_metres * 0.75 +
      (assessment.surface == SurfaceKind::roadway ? policy.roadway_restoration_hours : 1.0);
  result.parts.push_back(request("pipe-section", repair_part(PartKind::pipe_section, pipe), 1, false));
  result.parts.push_back(request("couplings", repair_part(PartKind::coupling, pipe, 10.0), 2, true));
  result.required_skills.insert(CrewSkill::disinfection);
  result.required_equipment.insert("pipe-cutter");
  apply_site_requirements(result, assessment);
  result.score = result.estimated_duration_hours * 100.0 +
                 result.excavation_volume_cubic_metres * 10.0;
  if (assessment.asbestos_cement_suspected) {
    result.feasible = false;
    result.blockers.push_back("suspected asbestos cement requires specialist assessment");
    result.score += 1000000.0;
  }
  return result;
}

[[nodiscard]] bool permit_transition_allowed(PermitState from, PermitState to) {
  if (from == PermitState::requested) return to == PermitState::approved || to == PermitState::denied;
  if (from == PermitState::approved)
    return to == PermitState::expired || to == PermitState::revoked || to == PermitState::closed;
  return false;
}

}  // namespace

RepairPlanner::RepairPlanner(RepairPolicy policy) : policy_(std::move(policy)) {}

Result<RepairPlan> RepairPlanner::plan(
    const Pipe& pipe, const BreakAssessment& assessment, const Timestamp planned_at) const {
  if (auto valid = validate_assessment(pipe, assessment); !valid) return valid.error();
  if (planned_at < assessment.assessed_at || policy_.clamp_maximum_defect_mm <= 0.0 ||
      policy_.replacement_allowance_metres <= 0.0 || policy_.base_setup_hours < 0.0) {
    return Error{ErrorCode::invalid_argument, "repair planning time or policy is invalid"};
  }
  RepairPlan plan;
  plan.pipe_id = pipe.id;
  plan.planned_at = planned_at;
  plan.alternatives.push_back(clamp_alternative(pipe, assessment, policy_));
  plan.alternatives.push_back(coupling_alternative(pipe, assessment, policy_));
  plan.alternatives.push_back(replacement_alternative(pipe, assessment, policy_));
  std::sort(plan.alternatives.begin(), plan.alternatives.end(),
            [](const RepairAlternative& left, const RepairAlternative& right) {
              if (left.feasible != right.feasible) return left.feasible > right.feasible;
              if (left.score != right.score) return left.score < right.score;
              return left.method < right.method;
            });
  const auto recommended = std::find_if(plan.alternatives.begin(), plan.alternatives.end(),
                                        [](const RepairAlternative& value) { return value.feasible; });
  if (recommended != plan.alternatives.end()) {
    plan.recommended_index = static_cast<std::size_t>(
        std::distance(plan.alternatives.begin(), recommended));
  }
  return plan;
}

Result<void> PermitRegistry::add(Permit permit) {
  if (!valid_text(permit.id, 120) || !valid_text(permit.authority, 160) ||
      !valid_text(permit.reference, 200) || permit.valid_until <= permit.valid_from ||
      permit.incident_ids.empty() || permit.revision == 0) {
    return Error{ErrorCode::invalid_argument, "permit fields are invalid"};
  }
  if (!permits_.emplace(permit.id, std::move(permit)).second) {
    return Error{ErrorCode::duplicate_record, "permit identifier is duplicated"};
  }
  return {};
}

Result<void> PermitRegistry::transition(
    const std::string_view permit_id, const PermitState state, const Timestamp occurred_at,
    const std::string actor, const std::string reason) {
  const auto found = permits_.find(std::string(permit_id));
  if (found == permits_.end()) return Error{ErrorCode::missing_record, "permit does not exist"};
  if (!valid_text(actor, 160) || !valid_text(reason, 500)) {
    return Error{ErrorCode::invalid_argument, "permit transition actor or reason is invalid"};
  }
  Permit& permit = found->second;
  if (!permit_transition_allowed(permit.state, state)) {
    return Error{ErrorCode::invalid_transition, "permit state transition is not allowed"};
  }
  if (occurred_at > permit.valid_until && state == PermitState::approved) {
    return Error{ErrorCode::invalid_argument, "permit cannot be approved after validity window"};
  }
  permit.state = state;
  ++permit.revision;
  return {};
}

std::vector<const Permit*> PermitRegistry::valid_for(
    const IncidentId& incident_id, const PermitKind kind, const Timestamp at) const {
  std::vector<const Permit*> result;
  for (const auto& [id, permit] : permits_) {
    static_cast<void>(id);
    if (permit.kind == kind && permit.state == PermitState::approved &&
        permit.incident_ids.contains(incident_id) && permit.valid_from <= at &&
        permit.valid_until >= at) {
      result.push_back(&permit);
    }
  }
  std::sort(result.begin(), result.end(), [](const Permit* left, const Permit* right) {
    if (left->valid_until != right->valid_until) return left->valid_until < right->valid_until;
    return left->id < right->id;
  });
  return result;
}

const std::map<std::string, Permit>& PermitRegistry::permits() const noexcept { return permits_; }

Result<ReadinessAssessment> assess_repair_readiness(
    const RepairAlternative& repair, const PermitRegistry& permits,
    const IncidentId& incident_id, const Timestamp start_at, const ReadinessEvidence& evidence) {
  if (incident_id.empty() || !repair.feasible) {
    return Error{ErrorCode::infeasible, "repair alternative is not feasible"};
  }
  ReadinessAssessment result;
  result.blockers = repair.blockers;
  if (!evidence.isolation_confirmed) result.blockers.push_back("isolation is not confirmed");
  if (!evidence.material_reservation_active)
    result.blockers.push_back("repair materials are not reserved");
  if (!evidence.qualified_crew_assigned)
    result.blockers.push_back("qualified repair crew is not assigned");
  if (!evidence.utility_locates_complete)
    result.blockers.push_back("utility locates are incomplete");
  if (repair.required_permits.contains(PermitKind::traffic_control) &&
      !evidence.traffic_plan_approved) {
    result.blockers.push_back("traffic control plan is not approved");
  }
  if (repair.required_equipment.contains("trench-shoring") && !evidence.shoring_plan_approved) {
    result.blockers.push_back("shoring plan is not approved");
  }
  for (const PermitKind kind : repair.required_permits) {
    const auto matching = permits.valid_for(incident_id, kind, start_at);
    if (matching.empty()) {
      result.blockers.push_back("missing valid permit: " + permit_kind_name(kind));
    } else {
      result.accepted_permits.insert(matching.front()->id);
      const std::int64_t remaining =
          matching.front()->valid_until.seconds_since_epoch() - start_at.seconds_since_epoch();
      if (remaining < 4LL * 60LL * 60LL) {
        result.warnings.push_back("permit expires within four hours: " + matching.front()->id);
      }
    }
  }
  if (evidence.evidence_ids.empty()) result.warnings.push_back("readiness evidence has no attachments");
  std::sort(result.blockers.begin(), result.blockers.end());
  result.blockers.erase(std::unique(result.blockers.begin(), result.blockers.end()),
                        result.blockers.end());
  result.ready = result.blockers.empty();
  return result;
}

std::string repair_method_name(const RepairMethod method) {
  switch (method) {
    case RepairMethod::full_circle_clamp: return "full_circle_clamp";
    case RepairMethod::split_sleeve: return "split_sleeve";
    case RepairMethod::restrained_coupling: return "restrained_coupling";
    case RepairMethod::pipe_replacement: return "pipe_replacement";
    case RepairMethod::joint_rebuild: return "joint_rebuild";
    case RepairMethod::service_reconnection: return "service_reconnection";
  }
  return "unknown";
}

std::string permit_kind_name(const PermitKind kind) {
  switch (kind) {
    case PermitKind::road_opening: return "road_opening";
    case PermitKind::traffic_control: return "traffic_control";
    case PermitKind::environmental: return "environmental";
    case PermitKind::excavation: return "excavation";
    case PermitKind::confined_space: return "confined_space";
    case PermitKind::railway_access: return "railway_access";
    case PermitKind::watercourse_crossing: return "watercourse_crossing";
  }
  return "unknown";
}

}  // namespace breakwater

