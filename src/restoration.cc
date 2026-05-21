#include "breakwater/restoration.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iomanip>
#include <map>
#include <sstream>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] Result<void> validate_policy(const RestorationPolicy& policy) {
  if (!std::isfinite(policy.minimum_hold_pressure_kpa) ||
      policy.minimum_hold_pressure_kpa <= 0.0 ||
      !std::isfinite(policy.maximum_pressure_change_kpa_per_minute) ||
      policy.maximum_pressure_change_kpa_per_minute <= 0.0 ||
      policy.hold_duration_seconds <= 0 || policy.valve_settle_seconds < 0 ||
      policy.maximum_valves_per_phase == 0) {
    return Error{ErrorCode::invalid_argument, "restoration policy is invalid"};
  }
  return {};
}

[[nodiscard]] std::map<NodeId, std::size_t> source_distance(const AssetNetwork& network) {
  std::map<NodeId, std::size_t> distance;
  std::deque<NodeId> pending;
  for (const NodeId& source : network.source_nodes()) {
    distance.emplace(source, 0);
    pending.push_back(source);
  }
  while (!pending.empty()) {
    const NodeId current = pending.front();
    pending.pop_front();
    for (const PipeId& pipe_id : network.incident_pipes(current)) {
      const Pipe& pipe = network.pipes().at(pipe_id);
      if (pipe.state != AssetState::active) continue;
      const NodeId next = pipe.from == current ? pipe.to : pipe.from;
      if (distance.emplace(next, distance.at(current) + 1U).second) pending.push_back(next);
    }
  }
  return distance;
}

[[nodiscard]] std::size_t valve_distance(
    const AssetNetwork& network, const Valve& valve,
    const std::map<NodeId, std::size_t>& distance) {
  const Pipe& pipe = network.pipes().at(valve.pipe_id);
  const auto from = distance.find(pipe.from);
  const auto to = distance.find(pipe.to);
  const std::size_t unknown = network.junctions().size() + 1U;
  return std::min(from == distance.end() ? unknown : from->second,
                  to == distance.end() ? unknown : to->second);
}

[[nodiscard]] std::set<NodeId> monitoring_nodes(
    const AssetNetwork& network, const IsolationPlan& isolation,
    const HydraulicScreen& screen) {
  std::set<NodeId> result;
  for (const NodeId& node : isolation.interrupted_nodes) {
    const auto junction = network.junctions().find(node);
    if (junction != network.junctions().end() && junction->second.hydrant) result.insert(node);
  }
  for (const auto& facility : isolation.affected_facilities) result.insert(facility.service_node);
  for (const auto& [id, state] : screen.nodes) {
    if (state.below_minimum || !state.supplied) result.insert(id);
  }
  if (result.empty() && !isolation.interrupted_nodes.empty()) {
    result.insert(*isolation.interrupted_nodes.begin());
  }
  return result;
}

[[nodiscard]] bool step_requires_pressure(const RestorationStepKind kind) {
  return kind == RestorationStepKind::pressure_hold || kind == RestorationStepKind::release_zone;
}

[[nodiscard]] Result<void> validate_pressure_check(
    const PressureCheck& check, const RestorationStep& step,
    const RestorationPolicy& policy) {
  if (!valid_text(check.evidence_id, 160) || !std::isfinite(check.maximum_change_kpa_per_minute) ||
      check.maximum_change_kpa_per_minute < 0.0) {
    return Error{ErrorCode::invalid_argument, "restoration pressure check is invalid"};
  }
  if (check.visible_leak) return Error{ErrorCode::infeasible, "visible leak requires restoration hold"};
  if (check.maximum_change_kpa_per_minute > policy.maximum_pressure_change_kpa_per_minute) {
    return Error{ErrorCode::infeasible, "pressure change exceeds restoration ramp limit"};
  }
  for (const NodeId& node : step.monitored_nodes) {
    const auto pressure = check.pressures.find(node);
    if (pressure == check.pressures.end()) {
      return Error{ErrorCode::missing_record, "pressure check omits monitored node", 0,
                   node.value()};
    }
    if (pressure->second.value() < policy.minimum_hold_pressure_kpa) {
      return Error{ErrorCode::infeasible, "monitored pressure is below hold threshold", 0,
                   node.value()};
    }
  }
  return {};
}

}  // namespace

RestorationPlanner::RestorationPlanner(RestorationPolicy policy) : policy_(std::move(policy)) {}

Result<RestorationPlan> RestorationPlanner::plan(
    const IncidentId& incident_id, const AssetNetwork& network,
    const IsolationPlan& isolation, const HydraulicScreen& restored_screen,
    const Timestamp created_at) const {
  if (auto valid = validate_policy(policy_); !valid) return valid.error();
  if (incident_id.empty() || !network.finalized() || isolation.valves_to_close.empty() ||
      restored_screen.nodes.size() != network.junctions().size()) {
    return Error{ErrorCode::invalid_argument, "restoration planning inputs are invalid"};
  }
  RestorationPlan result;
  result.incident_id = incident_id;
  result.created_at = created_at;
  result.pressure_monitor_nodes = monitoring_nodes(network, isolation, restored_screen);
  result.valves_to_open.insert(isolation.valves_to_close.begin(), isolation.valves_to_close.end());
  result.assumptions.push_back("repair and disinfection are complete before valve reopening");
  result.assumptions.push_back("source configuration matches the restored hydraulic screen");
  if (!restored_screen.converged) result.warnings.push_back("restored hydraulic screen did not converge");

  std::uint32_t sequence = 1;
  result.steps.push_back(RestorationStep{
      sequence++, RestorationStepKind::verify_repair, std::nullopt,
      result.pressure_monitor_nodes, 0, "verify repair, restraints, and excavation safety"});
  const auto distances = source_distance(network);
  std::vector<const Valve*> valves;
  for (const ValveId& id : result.valves_to_open) {
    const auto found = network.valves().find(id);
    if (found == network.valves().end()) {
      return Error{ErrorCode::missing_record, "restoration valve does not exist", 0, id.value()};
    }
    valves.push_back(&found->second);
  }
  std::sort(valves.begin(), valves.end(), [&](const Valve* left, const Valve* right) {
    const std::size_t left_distance = valve_distance(network, *left, distances);
    const std::size_t right_distance = valve_distance(network, *right, distances);
    if (left_distance != right_distance) return left_distance < right_distance;
    return left->id < right->id;
  });
  for (const Valve* valve : valves) {
    result.steps.push_back(RestorationStep{
        sequence++, RestorationStepKind::open_valve, valve->id, {},
        policy_.valve_settle_seconds,
        "open valve " + valve->id.value() + " slowly and confirm final position"});
    result.steps.push_back(RestorationStep{
        sequence++, RestorationStepKind::pressure_hold, valve->id,
        result.pressure_monitor_nodes, policy_.hold_duration_seconds,
        "hold pressure and verify stable readings after valve operation"});
    if (policy_.require_leak_inspection_after_each_valve) {
      result.steps.push_back(RestorationStep{
          sequence++, RestorationStepKind::inspect_leak, valve->id, {}, 0,
          "inspect repair and exposed joints for leakage"});
    }
  }
  result.steps.push_back(RestorationStep{
      sequence++, RestorationStepKind::flush_boundary, std::nullopt,
      result.pressure_monitor_nodes, policy_.hold_duration_seconds,
      "flush boundary points until field parameters stabilize"});
  result.steps.push_back(RestorationStep{
      sequence, RestorationStepKind::release_zone, std::nullopt,
      result.pressure_monitor_nodes, policy_.hold_duration_seconds,
      "authorize normal service after final pressure hold"});
  return result;
}

RestorationExecutor::RestorationExecutor(RestorationPolicy policy) : policy_(std::move(policy)) {}

Result<RestorationProgress> RestorationExecutor::begin(const RestorationPlan& plan) const {
  if (auto valid = validate_policy(policy_); !valid) return valid.error();
  if (plan.incident_id.empty() || plan.steps.empty()) {
    return Error{ErrorCode::invalid_argument, "restoration plan is empty"};
  }
  RestorationProgress progress;
  progress.incident_id = plan.incident_id;
  for (std::size_t index = 0; index < plan.steps.size(); ++index) {
    if (plan.steps[index].sequence != index + 1U) {
      return Error{ErrorCode::conflict, "restoration step sequence is not contiguous"};
    }
    progress.records.push_back(RestorationStepRecord{
        plan.steps[index], RestorationStepState::pending, std::nullopt, std::nullopt,
        {}, {}, {}});
  }
  return progress;
}

Result<void> RestorationExecutor::start_step(
    RestorationProgress& progress, const Timestamp started_at, std::string actor) const {
  if (progress.complete || progress.held || progress.current_index >= progress.records.size() ||
      !valid_text(actor, 160)) {
    return Error{ErrorCode::invalid_transition, "restoration step cannot start"};
  }
  RestorationStepRecord& record = progress.records[progress.current_index];
  if (record.state != RestorationStepState::pending ||
      (progress.current_index > 0 &&
       progress.records[progress.current_index - 1].completed_at.has_value() &&
       started_at < progress.records[progress.current_index - 1].completed_at.value())) {
    return Error{ErrorCode::invalid_transition, "restoration step start is out of sequence"};
  }
  record.state = RestorationStepState::active;
  record.started_at = started_at;
  record.actor = std::move(actor);
  ++progress.revision;
  return {};
}

Result<void> RestorationExecutor::complete_step(
    RestorationProgress& progress, const Timestamp completed_at, std::string actor,
    std::string evidence_id, const std::optional<PressureCheck>& pressure_check) const {
  if (progress.complete || progress.held || progress.current_index >= progress.records.size() ||
      !valid_text(actor, 160)) {
    return Error{ErrorCode::invalid_transition, "restoration step cannot complete"};
  }
  RestorationStepRecord& record = progress.records[progress.current_index];
  if (record.state != RestorationStepState::active || !record.started_at.has_value() ||
      completed_at < record.started_at.value()) {
    return Error{ErrorCode::invalid_transition, "restoration completion is out of sequence"};
  }
  if (completed_at.seconds_since_epoch() - record.started_at->seconds_since_epoch() <
      record.step.minimum_duration_seconds) {
    return Error{ErrorCode::infeasible, "restoration step minimum duration is not satisfied"};
  }
  if (policy_.require_evidence_for_every_step && !valid_text(evidence_id, 160)) {
    return Error{ErrorCode::invalid_argument, "restoration evidence is required"};
  }
  if (step_requires_pressure(record.step.kind)) {
    if (!pressure_check.has_value()) {
      return Error{ErrorCode::missing_record, "pressure hold step requires pressure check"};
    }
    if (pressure_check->observed_at < record.started_at.value() ||
        pressure_check->observed_at > completed_at) {
      return Error{ErrorCode::invalid_argument, "pressure observation is outside step window"};
    }
    if (auto valid = validate_pressure_check(pressure_check.value(), record.step, policy_); !valid) {
      return valid.error();
    }
  }
  record.state = RestorationStepState::complete;
  record.completed_at = completed_at;
  record.actor = std::move(actor);
  record.evidence_id = std::move(evidence_id);
  ++progress.current_index;
  progress.complete = progress.current_index == progress.records.size();
  ++progress.revision;
  return {};
}

Result<void> RestorationExecutor::place_hold(
    RestorationProgress& progress, const Timestamp occurred_at, std::string actor,
    std::string reason, std::string evidence_id) const {
  if (progress.complete || progress.held || progress.current_index >= progress.records.size() ||
      !valid_text(actor, 160) || !valid_text(reason, 500) || !valid_text(evidence_id, 160)) {
    return Error{ErrorCode::invalid_transition, "restoration hold request is invalid"};
  }
  RestorationStepRecord& record = progress.records[progress.current_index];
  if (record.started_at.has_value() && occurred_at < record.started_at.value()) {
    return Error{ErrorCode::invalid_argument, "restoration hold predates active step"};
  }
  record.state = RestorationStepState::held;
  record.actor = std::move(actor);
  record.evidence_id = std::move(evidence_id);
  record.hold_reason = reason;
  progress.held = true;
  progress.hold_reason = std::move(reason);
  ++progress.revision;
  return {};
}

Result<void> RestorationExecutor::release_hold(
    RestorationProgress& progress, const Timestamp occurred_at, std::string actor,
    std::string authorization) const {
  if (!progress.held || progress.current_index >= progress.records.size() ||
      !valid_text(actor, 160) || !valid_text(authorization, 300)) {
    return Error{ErrorCode::invalid_transition, "restoration hold cannot be released"};
  }
  RestorationStepRecord& record = progress.records[progress.current_index];
  if (record.started_at.has_value() && occurred_at < record.started_at.value()) {
    return Error{ErrorCode::invalid_argument, "hold release predates active step"};
  }
  record.state = RestorationStepState::pending;
  record.started_at.reset();
  record.actor = std::move(actor);
  record.hold_reason.clear();
  progress.held = false;
  progress.hold_reason.clear();
  ++progress.revision;
  return {};
}

std::string restoration_step_kind_name(const RestorationStepKind kind) {
  switch (kind) {
    case RestorationStepKind::verify_repair: return "verify_repair";
    case RestorationStepKind::open_valve: return "open_valve";
    case RestorationStepKind::pressure_hold: return "pressure_hold";
    case RestorationStepKind::flush_boundary: return "flush_boundary";
    case RestorationStepKind::inspect_leak: return "inspect_leak";
    case RestorationStepKind::release_zone: return "release_zone";
  }
  return "unknown";
}

Result<void> validate_restoration_progress(const RestorationProgress& progress) {
  if (progress.incident_id.empty() || progress.records.empty() ||
      progress.current_index > progress.records.size() || progress.revision == 0) {
    return Error{ErrorCode::invalid_argument, "restoration progress envelope is invalid"};
  }
  std::size_t completed = 0;
  for (std::size_t index = 0; index < progress.records.size(); ++index) {
    const RestorationStepRecord& record = progress.records[index];
    if (record.step.sequence != index + 1U) {
      return Error{ErrorCode::conflict, "restoration progress sequence is not contiguous"};
    }
    if (record.state == RestorationStepState::complete) {
      if (!record.started_at.has_value() || !record.completed_at.has_value() ||
          record.completed_at.value() < record.started_at.value() ||
          record.evidence_id.empty()) {
        return Error{ErrorCode::integrity_error, "completed restoration step lacks evidence"};
      }
      ++completed;
    } else if (index < progress.current_index) {
      return Error{ErrorCode::integrity_error, "past restoration step is not complete"};
    }
  }
  if (completed != progress.current_index || progress.complete !=
      (progress.current_index == progress.records.size()) ||
      progress.held != !progress.hold_reason.empty()) {
    return Error{ErrorCode::integrity_error, "restoration progress counters are inconsistent"};
  }
  return {};
}

std::string render_restoration_plan(const RestorationPlan& plan) {
  std::ostringstream output;
  output << "BREAKWATER-RESTORATION-PLAN|1\n"
         << "incident|" << plan.incident_id.value() << '\n'
         << "created_at|" << plan.created_at.format() << '\n'
         << "steps|" << plan.steps.size() << '\n';
  for (const RestorationStep& step : plan.steps) {
    output << "step|" << step.sequence << '|'
           << restoration_step_kind_name(step.kind) << '|';
    if (step.valve_id.has_value()) output << step.valve_id->value();
    output << '|' << step.minimum_duration_seconds << '|' << step.instruction << '|';
    std::size_t node_index = 0;
    for (const NodeId& node : step.monitored_nodes) {
      if (node_index++ != 0) output << ',';
      output << node.value();
    }
    output << '\n';
  }
  for (const std::string& assumption : plan.assumptions) {
    output << "assumption|" << assumption << '\n';
  }
  for (const std::string& warning : plan.warnings) {
    output << "warning|" << warning << '\n';
  }
  return output.str();
}

std::string render_restoration_progress(const RestorationProgress& progress) {
  std::ostringstream output;
  output << "BREAKWATER-RESTORATION-PROGRESS|1\n"
         << "incident|" << progress.incident_id.value() << '\n'
         << "revision|" << progress.revision << '\n'
         << "current_index|" << progress.current_index << '\n'
         << "held|" << (progress.held ? "true" : "false") << '\n'
         << "complete|" << (progress.complete ? "true" : "false") << '\n';
  if (!progress.hold_reason.empty()) output << "hold_reason|" << progress.hold_reason << '\n';
  for (const RestorationStepRecord& record : progress.records) {
    output << "record|" << record.step.sequence << '|'
           << restoration_step_kind_name(record.step.kind) << '|'
           << static_cast<int>(record.state) << '|';
    if (record.started_at.has_value()) output << record.started_at->format();
    output << '|';
    if (record.completed_at.has_value()) output << record.completed_at->format();
    output << '|' << record.actor << '|' << record.evidence_id << '|'
           << record.hold_reason << '\n';
  }
  return output.str();
}

}  // namespace breakwater
