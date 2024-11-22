#ifndef BREAKWATER_HYDRAULICS_H
#define BREAKWATER_HYDRAULICS_H

#include "breakwater/isolation.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

struct HydraulicPolicy {
  std::size_t maximum_iterations{500};
  double convergence_tolerance_kpa{0.001};
  double relaxation{0.72};
  double default_source_pressure_kpa{420.0};
  double minimum_pressure_kpa{140.0};
  double maximum_velocity_mps{3.0};
  double conductance_scale{0.25};
};

struct HydraulicScenario {
  std::set<PipeId> closed_pipes;
  std::map<NodeId, double> demand_multipliers;
  std::map<NodeId, PressureKpa> source_pressures;
};

struct NodeHydraulicState {
  NodeId node_id;
  PressureKpa pressure;
  DemandLitresPerSecond demand;
  bool supplied{false};
  bool below_minimum{false};
};

struct PipeHydraulicState {
  PipeId pipe_id;
  FlowLitresPerSecond absolute_flow;
  double velocity_metres_per_second{0.0};
  bool exceeds_velocity_limit{false};
};

struct HydraulicScreen {
  std::map<NodeId, NodeHydraulicState> nodes;
  std::map<PipeId, PipeHydraulicState> pipes;
  bool converged{false};
  std::size_t iterations{0};
  double maximum_pressure_delta_kpa{0.0};
  DemandLitresPerSecond total_demand;
  DemandLitresPerSecond unsupplied_demand;
  std::vector<std::string> warnings;
};

struct FlushingPolicy {
  double turnover_count{3.0};
  double default_hydrant_flow_lps{20.0};
  double maximum_hydrant_flow_lps{60.0};
  std::size_t maximum_simultaneous_hydrants{2};
  std::size_t minimum_hydrants{1};
};

struct FlushStep {
  std::size_t sequence{0};
  NodeId hydrant_node;
  FlowLitresPerSecond target_flow;
  double duration_minutes{0.0};
  double target_volume_litres{0.0};
  std::vector<PipeId> contributing_pipes;
};

struct FlushingPlan {
  double isolated_volume_litres{0.0};
  double target_flush_volume_litres{0.0};
  std::vector<FlushStep> steps;
  double estimated_duration_minutes{0.0};
  std::vector<std::string> warnings;
};

class HydraulicAnalyzer {
 public:
  explicit HydraulicAnalyzer(HydraulicPolicy policy = {});

  [[nodiscard]] Result<HydraulicScreen> screen(
      const AssetNetwork& network, const HydraulicScenario& scenario) const;
  [[nodiscard]] Result<FlushingPlan> plan_flushing(
      const AssetNetwork& network, const IsolationPlan& isolation,
      const FlushingPolicy& policy = {}) const;

 private:
  HydraulicPolicy policy_;
};

}  // namespace breakwater

#endif
