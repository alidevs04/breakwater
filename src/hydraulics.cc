#include "breakwater/hydraulics.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <tuple>

namespace breakwater {
namespace {

[[nodiscard]] double pipe_conductance(const Pipe& pipe, const HydraulicPolicy& policy) {
  if (pipe.state != AssetState::active || pipe.length.value() <= 0.0 ||
      pipe.diameter_mm <= 0.0 || pipe.roughness <= 0.0) {
    return 0.0;
  }
  const double diameter_metres = pipe.diameter_mm / 1000.0;
  const double diameter_factor = std::pow(diameter_metres, 4.87);
  const double roughness_factor = std::pow(pipe.roughness / 100.0, 1.852);
  return policy.conductance_scale * diameter_factor * roughness_factor /
         pipe.length.value();
}

[[nodiscard]] double node_minimum_pressure(
    const AssetNetwork& network, const Junction& junction, const HydraulicPolicy& policy) {
  const auto zone = network.zones().find(junction.zone_id);
  if (zone == network.zones().end()) return policy.minimum_pressure_kpa;
  return std::max(policy.minimum_pressure_kpa,
                  zone->second.minimum_service_pressure.value());
}

[[nodiscard]] double source_pressure(
    const Junction& junction, const HydraulicScenario& scenario,
    const HydraulicPolicy& policy) {
  const auto configured = scenario.source_pressures.find(junction.id);
  return configured == scenario.source_pressures.end()
             ? policy.default_source_pressure_kpa
             : configured->second.value();
}

[[nodiscard]] double demand_multiplier(
    const NodeId& node, const HydraulicScenario& scenario) {
  const auto configured = scenario.demand_multipliers.find(node);
  return configured == scenario.demand_multipliers.end() ? 1.0 : configured->second;
}

[[nodiscard]] std::vector<PipeId> pipes_for_isolated_volume(
    const AssetNetwork& network, const std::set<NodeId>& isolated) {
  std::vector<PipeId> result;
  for (const auto& [id, pipe] : network.pipes()) {
    if (isolated.contains(pipe.from) || isolated.contains(pipe.to)) result.push_back(id);
  }
  return result;
}

[[nodiscard]] double pipe_volume_litres(const Pipe& pipe) {
  const double radius_metres = pipe.diameter_mm / 2000.0;
  const double cubic_metres =
      std::numbers::pi * radius_metres * radius_metres * pipe.length.value();
  return cubic_metres * 1000.0;
}

}  // namespace

HydraulicAnalyzer::HydraulicAnalyzer(HydraulicPolicy policy) : policy_(std::move(policy)) {}

Result<HydraulicScreen> HydraulicAnalyzer::screen(
    const AssetNetwork& network, const HydraulicScenario& scenario) const {
  if (!network.finalized()) {
    return Error{ErrorCode::invalid_argument, "hydraulic screening requires finalized network"};
  }
  if (policy_.maximum_iterations == 0 || policy_.convergence_tolerance_kpa <= 0.0 ||
      policy_.relaxation <= 0.0 || policy_.relaxation > 1.0 ||
      policy_.default_source_pressure_kpa <= 0.0 || policy_.maximum_velocity_mps <= 0.0 ||
      policy_.conductance_scale <= 0.0) {
    return Error{ErrorCode::invalid_argument, "hydraulic policy contains invalid limits"};
  }
  for (const auto& [node, multiplier] : scenario.demand_multipliers) {
    if (!network.junctions().contains(node)) {
      return Error{ErrorCode::missing_record, "demand multiplier references missing node", 0,
                   node.value()};
    }
    if (!std::isfinite(multiplier) || multiplier < 0.0 || multiplier > 20.0) {
      return Error{ErrorCode::invalid_argument, "demand multiplier is outside range", 0,
                   node.value()};
    }
  }
  for (const auto& [node, pressure] : scenario.source_pressures) {
    const auto found = network.junctions().find(node);
    if (found == network.junctions().end() || !found->second.source) {
      return Error{ErrorCode::relationship_error,
                   "source pressure references a missing or non-source node", 0, node.value()};
    }
    if (!std::isfinite(pressure.value()) || pressure.value() <= 0.0 ||
        pressure.value() > 5000.0) {
      return Error{ErrorCode::invalid_argument, "source pressure is outside range", 0,
                   node.value()};
    }
  }
  for (const PipeId& pipe : scenario.closed_pipes) {
    if (!network.pipes().contains(pipe)) {
      return Error{ErrorCode::missing_record, "closed pipe does not exist", 0, pipe.value()};
    }
  }

  const std::set<NodeId> supplied = network.reachable_from_sources(scenario.closed_pipes);
  std::map<NodeId, double> pressure;
  std::map<NodeId, double> demand;
  for (const auto& [id, junction] : network.junctions()) {
    const double multiplier = demand_multiplier(id, scenario);
    demand[id] = junction.base_demand.value() * multiplier;
    if (!supplied.contains(id)) {
      pressure[id] = 0.0;
    } else if (junction.source) {
      pressure[id] = source_pressure(junction, scenario, policy_);
    } else {
      const auto zone = network.zones().find(junction.zone_id);
      pressure[id] = zone == network.zones().end()
                         ? policy_.default_source_pressure_kpa * 0.75
                         : zone->second.target_pressure.value();
    }
  }

  HydraulicScreen result;
  for (std::size_t iteration = 1; iteration <= policy_.maximum_iterations; ++iteration) {
    double maximum_delta = 0.0;
    for (const auto& [id, junction] : network.junctions()) {
      if (junction.source || !supplied.contains(id)) continue;
      double weighted_pressure = 0.0;
      double conductance_sum = 0.0;
      for (const PipeId& pipe_id : network.incident_pipes(id)) {
        if (scenario.closed_pipes.contains(pipe_id)) continue;
        const Pipe& pipe = network.pipes().at(pipe_id);
        const double conductance = pipe_conductance(pipe, policy_);
        if (conductance <= 0.0) continue;
        const NodeId neighbor = pipe.from == id ? pipe.to : pipe.from;
        if (!supplied.contains(neighbor)) continue;
        weighted_pressure += conductance * pressure.at(neighbor);
        conductance_sum += conductance;
      }
      if (conductance_sum <= std::numeric_limits<double>::epsilon()) continue;
      const double pressure_drop = demand.at(id) / conductance_sum / 1000000.0;
      const double solved = std::max(0.0, weighted_pressure / conductance_sum - pressure_drop);
      const double relaxed =
          pressure.at(id) + policy_.relaxation * (solved - pressure.at(id));
      maximum_delta = std::max(maximum_delta, std::abs(relaxed - pressure.at(id)));
      pressure[id] = relaxed;
    }
    result.iterations = iteration;
    result.maximum_pressure_delta_kpa = maximum_delta;
    if (maximum_delta <= policy_.convergence_tolerance_kpa) {
      result.converged = true;
      break;
    }
  }
  if (!result.converged) result.warnings.push_back("hydraulic iteration did not converge");

  double total_demand = 0.0;
  double unsupplied_demand = 0.0;
  for (const auto& [id, junction] : network.junctions()) {
    const bool is_supplied = supplied.contains(id);
    const bool low = is_supplied && pressure.at(id) < node_minimum_pressure(network, junction, policy_);
    result.nodes.emplace(id, NodeHydraulicState{
        id, PressureKpa(pressure.at(id)), DemandLitresPerSecond(demand.at(id)), is_supplied, low});
    total_demand += demand.at(id);
    if (!is_supplied) unsupplied_demand += demand.at(id);
    if (low) result.warnings.push_back("node " + id.value() + " is below minimum pressure");
  }
  result.total_demand = DemandLitresPerSecond(total_demand);
  result.unsupplied_demand = DemandLitresPerSecond(unsupplied_demand);

  for (const auto& [id, pipe] : network.pipes()) {
    double flow_lps = 0.0;
    if (!scenario.closed_pipes.contains(id) && pipe.state == AssetState::active &&
        supplied.contains(pipe.from) && supplied.contains(pipe.to)) {
      flow_lps = std::abs(pipe_conductance(pipe, policy_) *
                          (pressure.at(pipe.from) - pressure.at(pipe.to))) * 1000000.0;
    }
    const double radius_metres = pipe.diameter_mm / 2000.0;
    const double area = std::numbers::pi * radius_metres * radius_metres;
    const double velocity = area > 0.0 ? flow_lps / 1000.0 / area : 0.0;
    result.pipes.emplace(id, PipeHydraulicState{
        id, FlowLitresPerSecond(flow_lps), velocity, velocity > policy_.maximum_velocity_mps});
    if (velocity > policy_.maximum_velocity_mps) {
      result.warnings.push_back("pipe " + id.value() + " exceeds velocity limit");
    }
  }
  return result;
}

Result<FlushingPlan> HydraulicAnalyzer::plan_flushing(
    const AssetNetwork& network, const IsolationPlan& isolation,
    const FlushingPolicy& policy) const {
  if (!network.finalized()) {
    return Error{ErrorCode::invalid_argument, "flushing requires a finalized network"};
  }
  if (!std::isfinite(policy.turnover_count) || policy.turnover_count <= 0.0 ||
      policy.turnover_count > 20.0 || !std::isfinite(policy.default_hydrant_flow_lps) ||
      policy.default_hydrant_flow_lps <= 0.0 ||
      policy.default_hydrant_flow_lps > policy.maximum_hydrant_flow_lps ||
      policy.maximum_simultaneous_hydrants == 0 || policy.minimum_hydrants == 0) {
    return Error{ErrorCode::invalid_argument, "flushing policy contains invalid limits"};
  }
  if (isolation.interrupted_nodes.empty()) {
    return Error{ErrorCode::invalid_argument, "flushing requires an interrupted service area"};
  }

  const std::vector<PipeId> volume_pipes =
      pipes_for_isolated_volume(network, isolation.interrupted_nodes);
  FlushingPlan result;
  for (const PipeId& id : volume_pipes) {
    result.isolated_volume_litres += pipe_volume_litres(network.pipes().at(id));
  }
  result.target_flush_volume_litres = result.isolated_volume_litres * policy.turnover_count;

  std::vector<NodeId> hydrants;
  for (const NodeId& id : isolation.interrupted_nodes) {
    const auto found = network.junctions().find(id);
    if (found != network.junctions().end() && found->second.hydrant) hydrants.push_back(id);
  }
  std::sort(hydrants.begin(), hydrants.end(), [&](const NodeId& left, const NodeId& right) {
    const auto left_degree = network.incident_pipes(left).size();
    const auto right_degree = network.incident_pipes(right).size();
    return std::tie(left_degree, left) < std::tie(right_degree, right);
  });
  if (hydrants.size() < policy.minimum_hydrants) {
    return Error{ErrorCode::infeasible, "isolated service area has too few flushing hydrants"};
  }

  const double per_hydrant_volume =
      result.target_flush_volume_litres / static_cast<double>(hydrants.size());
  for (std::size_t index = 0; index < hydrants.size(); ++index) {
    const NodeId& hydrant = hydrants[index];
    const double minutes = per_hydrant_volume / policy.default_hydrant_flow_lps / 60.0;
    result.steps.push_back(FlushStep{
        index + 1, hydrant, FlowLitresPerSecond(policy.default_hydrant_flow_lps), minutes,
        per_hydrant_volume, network.incident_pipes(hydrant)});
  }
  for (std::size_t begin = 0; begin < result.steps.size();
       begin += policy.maximum_simultaneous_hydrants) {
    double batch_minutes = 0.0;
    const std::size_t end =
        std::min(result.steps.size(), begin + policy.maximum_simultaneous_hydrants);
    for (std::size_t index = begin; index < end; ++index) {
      batch_minutes = std::max(batch_minutes, result.steps[index].duration_minutes);
    }
    result.estimated_duration_minutes += batch_minutes;
  }
  if (hydrants.size() == 1) {
    result.warnings.push_back("single hydrant plan has no alternate discharge point");
  }
  if (result.estimated_duration_minutes > 480.0) {
    result.warnings.push_back("estimated flushing duration exceeds one shift");
  }
  return result;
}

}  // namespace breakwater

