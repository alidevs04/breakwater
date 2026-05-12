#include "breakwater/operations.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] BreakAssessment assessment_from_report(
    const BreakReport& report, const Pipe& pipe) {
  BreakAssessment assessment;
  assessment.pipe_id = pipe.id;
  assessment.failure_mode = report.suspected_failure;
  assessment.surface = report.surface;
  assessment.defect_length_mm = report.defect_length_mm;
  assessment.leak_rate_lps = report.estimated_leak_lps;
  assessment.burial_depth_metres = report.burial_depth_metres;
  assessment.groundwater_depth_metres = report.burial_depth_metres + 2.0;
  assessment.traffic_lanes_affected = report.traffic_lanes_affected;
  assessment.active_contamination_path = report.contamination_path;
  assessment.nearby_utilities = report.surface == SurfaceKind::roadway ||
                                report.surface == SurfaceKind::sidewalk;
  assessment.shoring_required = report.burial_depth_metres >= 1.2;
  assessment.assessed_at = report.reported_at;
  assessment.assessed_by = report.reported_by;
  return assessment;
}

[[nodiscard]] std::set<CrewSkill> verification_skills() {
  return {CrewSkill::water_distribution};
}

[[nodiscard]] WorkPackage make_work(
    const IncidentId& incident_id, std::string_view suffix, const WorkKind kind,
    const Coordinate location, std::set<CrewSkill> skills,
    std::set<std::string> equipment, const Timestamp earliest, const Timestamp deadline,
    const double duration, const std::size_t members, const std::uint32_t priority,
    const bool overtime) {
  const auto id = WorkId::parse(incident_id.value() + ":" + std::string(suffix));
  if (!id) throw std::logic_error("generated work identifier is invalid");
  WorkPackage work;
  work.id = id.value();
  work.incident_id = incident_id;
  work.kind = kind;
  work.location = location;
  work.required_skills = std::move(skills);
  work.required_equipment = std::move(equipment);
  work.earliest_start = earliest;
  work.deadline = deadline;
  work.duration_hours = duration;
  work.required_members = members;
  work.priority = priority;
  work.overtime_allowed = overtime;
  return work;
}

[[nodiscard]] std::vector<WorkPackage> build_work_packages(
    const BreakReport& report, const RiskAssessment& risk,
    const IsolationPlan& isolation, const RepairPlan& repair_plan,
    const Timestamp evaluated_at) {
  std::vector<WorkPackage> work;
  const double verification_hours =
      static_cast<double>(risk.verification_target_seconds) / 3600.0;
  const double isolation_hours = static_cast<double>(risk.isolation_target_seconds) / 3600.0;
  work.push_back(make_work(
      report.incident_id, "verify", WorkKind::field_verification, report.reported_location,
      verification_skills(), {}, evaluated_at,
      report.reported_at.add_seconds(risk.verification_target_seconds), 1.0, 1,
      risk.tier >= ResponseTier::emergency ? 100U : 70U, true));
  work.push_back(make_work(
      report.incident_id, "isolate", WorkKind::valve_isolation, report.reported_location,
      {CrewSkill::water_distribution, CrewSkill::valve_operation}, {"valve-key"},
      evaluated_at, report.reported_at.add_seconds(risk.isolation_target_seconds),
      std::max(1.0, static_cast<double>(isolation.valves_to_close.size()) * 0.75), 2,
      risk.tier >= ResponseTier::emergency ? 95U : 65U, true));
  if (repair_plan.recommended_index.has_value()) {
    const RepairAlternative& repair =
        repair_plan.alternatives.at(repair_plan.recommended_index.value());
    work.push_back(make_work(
        report.incident_id, "repair", WorkKind::pipe_repair, report.reported_location,
        repair.required_skills, repair.required_equipment,
        evaluated_at.add_seconds(static_cast<std::int64_t>(isolation_hours * 1800.0)),
        evaluated_at.add_seconds(static_cast<std::int64_t>(
            (isolation_hours + repair.estimated_duration_hours + verification_hours) * 3600.0)),
        repair.estimated_duration_hours, 3, 80, true));
  }
  work.push_back(make_work(
      report.incident_id, "sample", WorkKind::sampling, report.reported_location,
      {CrewSkill::sampling}, {"sampling-kit"}, evaluated_at,
      evaluated_at.add_seconds(24 * 60 * 60), 2.0, 1, 50, false));
  return work;
}

[[nodiscard]] std::size_t critical_facilities(const IsolationPlan& isolation) {
  return static_cast<std::size_t>(std::count_if(
      isolation.affected_facilities.begin(), isolation.affected_facilities.end(),
      [](const CriticalFacility& facility) {
        return facility.kind == FacilityKind::hospital ||
               facility.kind == FacilityKind::care_home ||
               facility.kind == FacilityKind::emergency;
      }));
}

[[nodiscard]] bool hospital_affected(const IsolationPlan& isolation) {
  return std::any_of(isolation.affected_facilities.begin(), isolation.affected_facilities.end(),
                     [](const CriticalFacility& facility) {
                       return facility.kind == FacilityKind::hospital;
                     });
}

void append_unique(std::vector<std::string>& values, std::string value) {
  if (std::find(values.begin(), values.end(), value) == values.end()) {
    values.push_back(std::move(value));
  }
}

}  // namespace

Result<void> validate_break_report(const BreakReport& report) {
  if (report.incident_id.empty() || report.suspected_pipe.empty() ||
      !valid_text(report.reported_by, 160) || !valid_text(report.external_reference, 160) ||
      !valid_text(report.description, 2000) || !std::isfinite(report.estimated_leak_lps) ||
      report.estimated_leak_lps < 0.0 || report.estimated_leak_lps > 100000.0 ||
      !std::isfinite(report.defect_length_mm) || report.defect_length_mm < 0.0 ||
      report.defect_length_mm > 10000.0 || !std::isfinite(report.burial_depth_metres) ||
      report.burial_depth_metres < 0.0 || report.burial_depth_metres > 30.0 ||
      !std::isfinite(report.traffic_lanes_affected) || report.traffic_lanes_affected < 0.0 ||
      report.traffic_lanes_affected > 20.0) {
    return Error{ErrorCode::invalid_argument, "break report is invalid"};
  }
  return {};
}

OperationsCoordinator::OperationsCoordinator(
    IsolationPolicy isolation_policy, HydraulicPolicy hydraulic_policy,
    RepairPolicy repair_policy, DispatchPolicy dispatch_policy, RiskPolicy risk_policy,
    AdvisoryPolicy advisory_policy)
    : isolation_planner_(std::move(isolation_policy)),
      hydraulic_analyzer_(std::move(hydraulic_policy)),
      repair_planner_(std::move(repair_policy)),
      dispatch_planner_(std::move(dispatch_policy)),
      risk_assessor_(std::move(risk_policy)),
      advisory_service_(std::move(advisory_policy)) {}

Result<InitialResponsePlan> OperationsCoordinator::plan_initial_response(
    const BreakReport& report, const AssetNetwork& network,
    const CustomerRegistry& customers, const std::vector<Crew>& crews,
    const ResponsePlanningOptions& options) const {
  if (auto valid = validate_break_report(report); !valid) return valid.error();
  if (!network.finalized() || options.evaluated_at < report.reported_at ||
      !std::isfinite(options.zone_storage_hours) || options.zone_storage_hours < 0.0) {
    return Error{ErrorCode::invalid_argument, "response planning context is invalid"};
  }
  const auto pipe = network.pipes().find(report.suspected_pipe);
  if (pipe == network.pipes().end()) {
    return Error{ErrorCode::missing_record, "reported pipe does not exist", 0,
                 report.suspected_pipe.value()};
  }
  InitialResponsePlan result;
  result.report = report;
  auto isolation = isolation_planner_.plan(network, report.suspected_pipe, options.evaluated_at);
  if (!isolation) return isolation.error();
  result.isolation_search = isolation.value();
  if (options.isolation_plan_index >= result.isolation_search.plans.size()) {
    return Error{ErrorCode::invalid_argument, "selected isolation plan index is outside results"};
  }
  result.selected_isolation =
      result.isolation_search.plans.at(options.isolation_plan_index);
  result.assumptions = result.selected_isolation.assumptions;

  HydraulicScenario scenario;
  scenario.closed_pipes = result.selected_isolation.closed_pipes;
  auto hydraulic = hydraulic_analyzer_.screen(network, scenario);
  if (!hydraulic) return hydraulic.error();
  result.hydraulic = hydraulic.value();
  for (const std::string& warning : result.hydraulic.warnings) {
    append_unique(result.warnings, warning);
  }

  AdvisoryBoundary impact_boundary;
  impact_boundary.nodes = result.selected_isolation.interrupted_nodes;
  for (const NodeId& node : impact_boundary.nodes) {
    const auto junction = network.junctions().find(node);
    if (junction != network.junctions().end()) impact_boundary.zones.insert(junction->second.zone_id);
  }
  impact_boundary.estimated_population = result.selected_isolation.affected_population;
  impact_boundary.interrupted_demand = result.selected_isolation.interrupted_demand;
  auto impact = customers.assess(impact_boundary);
  if (!impact) return impact.error();
  result.customer_impact = impact.value();
  if (result.customer_impact.accounts_without_contact > 0) {
    result.warnings.push_back(std::to_string(result.customer_impact.accounts_without_contact) +
                              " affected accounts have no emergency contact");
  }

  const BreakAssessment assessment = assessment_from_report(report, pipe->second);
  auto repair = repair_planner_.plan(pipe->second, assessment, options.evaluated_at);
  if (!repair) return repair.error();
  result.repair_plan = repair.value();
  if (!result.repair_plan.recommended_index.has_value()) {
    result.blockers.push_back("no feasible repair alternative was identified");
  }

  RiskInputs risk_inputs;
  risk_inputs.pipe = &pipe->second;
  risk_inputs.break_assessment = &assessment;
  risk_inputs.hydraulic = &result.hydraulic;
  risk_inputs.customer_impact = &result.customer_impact;
  risk_inputs.critical_facilities = critical_facilities(result.selected_isolation);
  risk_inputs.traffic_lanes_closed = static_cast<std::size_t>(
      std::ceil(report.traffic_lanes_affected));
  risk_inputs.hospital_supply_at_risk = hospital_affected(result.selected_isolation);
  risk_inputs.contamination_path_confirmed = report.contamination_path;
  risk_inputs.flooding_structures = report.flooding_structures;
  risk_inputs.erosion_or_sinkhole = report.ground_instability;
  risk_inputs.severe_weather = report.severe_weather;
  risk_inputs.mutual_aid_available = options.mutual_aid_available;
  risk_inputs.current_storage_hours = options.zone_storage_hours;
  auto risk = risk_assessor_.assess(risk_inputs);
  if (!risk) return risk.error();
  result.risk = risk.value();
  result.work_packages = build_work_packages(
      report, result.risk, result.selected_isolation, result.repair_plan,
      options.evaluated_at);
  auto dispatch = dispatch_planner_.schedule(crews, result.work_packages, options.evaluated_at);
  if (!dispatch) return dispatch.error();
  result.dispatch = dispatch.value();
  for (const UnassignedWork& unassigned : result.dispatch.unassigned) {
    result.blockers.push_back("work package is unassigned: " + unassigned.work_id.value());
  }

  if (options.create_precautionary_advisory &&
      (report.contamination_path || result.hydraulic.unsupplied_demand.value() > 0.0)) {
    const auto advisory_id = AdvisoryId::parse("advisory:" + report.incident_id.value());
    if (!advisory_id) return advisory_id.error();
    auto advisory = advisory_service_.create(
        advisory_id.value(), report.incident_id, AdvisoryCause::main_break, network,
        result.selected_isolation, result.hydraulic, options.evaluated_at, report.reported_by);
    if (!advisory) return advisory.error();
    result.advisory_draft = std::move(advisory).value();
  }
  if (result.risk.mutual_aid_recommended) {
    result.warnings.push_back("activate mutual-aid coordination");
  }
  for (const std::string& control : result.risk.required_controls) {
    append_unique(result.assumptions, "control: " + control);
  }
  std::sort(result.blockers.begin(), result.blockers.end());
  std::sort(result.warnings.begin(), result.warnings.end());
  return result;
}

Result<RestorationReadiness> OperationsCoordinator::assess_restoration(
    const IncidentCase& incident, const AssetNetwork& network,
    const HydraulicScreen& restored_hydraulic, const Advisory* advisory,
    const ClearanceAssessment* clearance) const {
  if (!network.finalized() || restored_hydraulic.nodes.size() != network.junctions().size()) {
    return Error{ErrorCode::relationship_error, "restoration hydraulic result does not match network"};
  }
  const IncidentSnapshot& snapshot = incident.snapshot();
  RestorationReadiness result;
  if (!snapshot.repair_complete) result.blockers.push_back("repair is not complete");
  if (!snapshot.flushing_complete) result.blockers.push_back("flushing is not complete");
  if (!snapshot.sampling_clearance) result.blockers.push_back("sampling clearance is not recorded");
  if (snapshot.state != IncidentState::restoration_authorized &&
      snapshot.state != IncidentState::restored) {
    result.blockers.push_back("restoration is not authorized");
  }
  for (const ValveId& valve : snapshot.required_valves) {
    if (!snapshot.reopened_valves.contains(valve)) result.valves_remaining_to_open.insert(valve);
  }
  if (!result.valves_remaining_to_open.empty()) {
    result.blockers.push_back("authorized isolation valves remain closed");
  }
  for (const auto& [id, node] : restored_hydraulic.nodes) {
    static_cast<void>(id);
    result.unsupplied_nodes += node.supplied ? 0U : 1U;
    result.low_pressure_nodes += node.below_minimum ? 1U : 0U;
  }
  if (result.unsupplied_nodes > 0) result.blockers.push_back("hydraulic screen has unsupplied nodes");
  if (result.low_pressure_nodes > 0) result.blockers.push_back("hydraulic screen has low-pressure nodes");
  if (!restored_hydraulic.converged) result.warnings.push_back("hydraulic screen did not converge");
  if (snapshot.advisory_id.has_value()) {
    if (advisory == nullptr || advisory->id != snapshot.advisory_id.value()) {
      result.blockers.push_back("linked advisory evidence is missing");
    } else if (advisory->state != AdvisoryState::lifted &&
               advisory->state != AdvisoryState::clearance_pending) {
      result.blockers.push_back("linked advisory is not ready for lift");
    }
    if (clearance == nullptr || clearance->state != ClearanceState::eligible) {
      result.blockers.push_back("water quality clearance is not eligible");
    }
  }
  std::sort(result.blockers.begin(), result.blockers.end());
  result.blockers.erase(std::unique(result.blockers.begin(), result.blockers.end()),
                        result.blockers.end());
  result.ready = result.blockers.empty();
  return result;
}

Result<ShiftHandover> OperationsCoordinator::build_handover(
    const IncidentCase& incident, const InitialResponsePlan* response,
    const Advisory* advisory, const Timestamp generated_at) const {
  const IncidentSnapshot& snapshot = incident.snapshot();
  if (generated_at < snapshot.updated_at) {
    return Error{ErrorCode::invalid_argument, "handover predates latest incident event"};
  }
  ShiftHandover handover;
  handover.incident_id = snapshot.id;
  handover.generated_at = generated_at;
  handover.incident_state = snapshot.state;
  handover.summary = snapshot.external_reference + " is " + incident_state_name(snapshot.state) +
                     " on pipe " + snapshot.suspected_pipe.value();
  handover.evidence_ids.assign(snapshot.evidence_ids.begin(), snapshot.evidence_ids.end());
  if (response != nullptr) {
    for (const UnassignedWork& work : response->dispatch.unassigned) {
      handover.items.push_back(HandoverItem{
          "dispatch", "urgent", "assign work package " + work.work_id.value(),
          "incoming duty manager", std::nullopt});
    }
    for (const std::string& blocker : response->blockers) {
      handover.items.push_back(HandoverItem{
          "response", "urgent", blocker, "incident command", std::nullopt});
    }
    if (response->risk.mutual_aid_recommended) {
      handover.items.push_back(HandoverItem{
          "mutual_aid", "elevated", "confirm mutual-aid activation and arrival",
          "logistics lead", std::nullopt});
    }
  }
  if (snapshot.state == IncidentState::isolation_authorized ||
      snapshot.state == IncidentState::isolation_in_progress) {
    for (const ValveId& valve : snapshot.required_valves) {
      if (!snapshot.closed_valves.contains(valve)) {
        handover.items.push_back(HandoverItem{
            "isolation", "critical", "close and confirm valve " + valve.value(),
            "field operations", std::nullopt});
      }
    }
  }
  if (snapshot.state == IncidentState::sampling && !snapshot.sampling_clearance) {
    handover.items.push_back(HandoverItem{
        "water_quality", "urgent", "complete required sampling rounds",
        "water quality lead", std::nullopt});
  }
  if (advisory != nullptr && advisory->state != AdvisoryState::lifted &&
      advisory->state != AdvisoryState::cancelled) {
    handover.items.push_back(HandoverItem{
        "advisory", "urgent", "maintain and review advisory " + advisory->id.value(),
        "public information lead", std::nullopt});
  }
  std::sort(handover.items.begin(), handover.items.end(),
            [](const HandoverItem& left, const HandoverItem& right) {
              if (left.priority != right.priority) return left.priority < right.priority;
              if (left.category != right.category) return left.category < right.category;
              return left.summary < right.summary;
            });
  return handover;
}

Result<AfterActionReview> OperationsCoordinator::review(
    const CompliancePacket& packet, const Timestamp generated_at) const {
  if (auto verified = verify_compliance_packet(packet); !verified) return verified.error();
  if (generated_at < packet.generated_at) {
    return Error{ErrorCode::invalid_argument, "after-action review predates compliance packet"};
  }
  AfterActionReview review;
  review.incident_id = packet.incident_id;
  review.generated_at = generated_at;
  review.metrics = packet.metrics;
  if (packet.metrics.minutes_to_verification <= 30.0) {
    review.strengths.push_back("field verification completed within 30 minutes");
  } else {
    review.observations.push_back(AfterActionObservation{
        "response_time", "warning", "field verification exceeded 30 minutes",
        "review standby coverage and dispatch travel"});
  }
  if (packet.metrics.minutes_to_isolation > 120.0) {
    review.observations.push_back(AfterActionObservation{
        "isolation", "warning", "isolation exceeded two hours",
        "review valve accessibility, operability, and plan precomputation"});
  } else {
    review.strengths.push_back("isolation completed within two hours");
  }
  if (packet.metrics.total_crew_travel_minutes > 180.0) {
    review.observations.push_back(AfterActionObservation{
        "dispatch", "information", "crew travel exceeded three aggregate hours",
        "review yard coverage and mutual-aid staging"});
  }
  for (const ComplianceFinding& finding_value : packet.findings) {
    if (finding_value.level == ComplianceFindingLevel::exception) {
      review.observations.push_back(AfterActionObservation{
          "compliance", "exception", finding_value.message,
          "assign corrective action for " + finding_value.code});
      review.follow_up_actions.push_back(
          finding_value.code + ": resolve " + finding_value.related_reference);
    } else if (finding_value.level == ComplianceFindingLevel::warning) {
      review.observations.push_back(AfterActionObservation{
          "compliance", "warning", finding_value.message,
          "review evidence and close residual action"});
    }
  }
  if (packet.evidence.size() >= 5) {
    review.strengths.push_back("incident retained a multi-stage evidence trail");
  }
  std::sort(review.follow_up_actions.begin(), review.follow_up_actions.end());
  return review;
}

}  // namespace breakwater
