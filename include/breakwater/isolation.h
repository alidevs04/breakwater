#ifndef BREAKWATER_ISOLATION_H
#define BREAKWATER_ISOLATION_H

#include "breakwater/network.h"

#include <cstddef>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class IsolationWarning {
  stale_valve_exercise,
  unknown_valve_position,
  closes_control_valve,
  critical_facility_affected,
  no_backup_supply,
  high_demand_interruption,
  search_truncated,
};

struct IsolationPolicy {
  std::size_t maximum_valves_per_plan{5};
  std::size_t maximum_candidate_valves{24};
  std::size_t maximum_combinations{50000};
  std::size_t maximum_results{20};
  std::size_t search_hops{6};
  std::int64_t stale_exercise_seconds{365LL * 24LL * 60LL * 60LL};
  double high_demand_lps{100.0};
  double demand_weight{10.0};
  double facility_weight{5000.0};
  double unbacked_facility_weight{12000.0};
  double valve_weight{250.0};
  double turn_weight{2.0};
  double stale_valve_weight{750.0};
  double unknown_position_weight{1500.0};
  double control_valve_weight{3000.0};
};

struct IsolationPlan {
  std::vector<ValveId> valves_to_close;
  std::set<PipeId> closed_pipes;
  std::set<NodeId> interrupted_nodes;
  std::vector<CriticalFacility> affected_facilities;
  DemandLitresPerSecond interrupted_demand;
  std::size_t affected_population{0};
  std::uint64_t total_turns{0};
  double score{0.0};
  std::vector<IsolationWarning> warnings;
  std::vector<std::string> assumptions;

  [[nodiscard]] bool operator==(const IsolationPlan&) const = default;
};

struct IsolationSearch {
  PipeId target_pipe;
  std::vector<IsolationPlan> plans;
  std::size_t combinations_evaluated{0};
  std::size_t candidate_valves_considered{0};
  bool truncated{false};
};

class IsolationPlanner {
 public:
  explicit IsolationPlanner(IsolationPolicy policy = {});

  [[nodiscard]] Result<IsolationSearch> plan(
      const AssetNetwork& network, const PipeId& target_pipe, Timestamp evaluated_at) const;
  [[nodiscard]] Result<IsolationPlan> evaluate(
      const AssetNetwork& network, const PipeId& target_pipe,
      const std::vector<ValveId>& closures, Timestamp evaluated_at) const;

 private:
  IsolationPolicy policy_;
};

[[nodiscard]] std::string isolation_warning_name(IsolationWarning warning);

}  // namespace breakwater

#endif

