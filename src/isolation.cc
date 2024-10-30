#include "breakwater/isolation.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <tuple>

namespace breakwater {
namespace {

struct CandidateValve {
  const Valve* valve{nullptr};
  std::size_t distance{0};
};

[[nodiscard]] std::vector<CandidateValve> discover_candidates(
    const AssetNetwork& network, const Pipe& target, const IsolationPolicy& policy) {
  std::map<NodeId, std::size_t> distance;
  std::deque<NodeId> pending;
  distance.emplace(target.from, 0);
  pending.push_back(target.from);
  if (distance.emplace(target.to, 0).second) pending.push_back(target.to);

  std::map<ValveId, CandidateValve> candidates;
  while (!pending.empty()) {
    const NodeId node = pending.front();
    pending.pop_front();
    const std::size_t hops = distance.at(node);
    for (const PipeId& pipe_id : network.incident_pipes(node)) {
      const Pipe& pipe = network.pipes().at(pipe_id);
      if (const Valve* valve = network.valve_for_pipe(pipe_id); valve != nullptr) {
        if (valve->operable && valve->accessible &&
            valve->current_position != ValvePosition::closed) {
          auto found = candidates.find(valve->id);
          if (found == candidates.end() || hops < found->second.distance) {
            candidates[valve->id] = CandidateValve{valve, hops};
          }
        }
      }
      if (hops >= policy.search_hops || pipe.state != AssetState::active) continue;
      const NodeId next = pipe.from == node ? pipe.to : pipe.from;
      if (distance.emplace(next, hops + 1).second) pending.push_back(next);
    }
  }

  std::vector<CandidateValve> result;
  result.reserve(candidates.size());
  for (const auto& [id, candidate] : candidates) {
    static_cast<void>(id);
    result.push_back(candidate);
  }
  std::sort(result.begin(), result.end(), [](const CandidateValve& left, const CandidateValve& right) {
    return std::tie(left.distance, left.valve->turns_to_close, left.valve->id) <
           std::tie(right.distance, right.valve->turns_to_close, right.valve->id);
  });
  if (result.size() > policy.maximum_candidate_valves) {
    result.resize(policy.maximum_candidate_valves);
  }
  return result;
}

[[nodiscard]] std::set<NodeId> interrupted_nodes(
    const AssetNetwork& network, const std::set<PipeId>& closed) {
  const std::set<NodeId> supplied = network.reachable_from_sources(closed);
  std::set<NodeId> interrupted;
  for (const auto& [id, junction] : network.junctions()) {
    static_cast<void>(junction);
    if (!supplied.contains(id)) interrupted.insert(id);
  }
  return interrupted;
}

[[nodiscard]] std::size_t population_for_nodes(
    const AssetNetwork& network, const std::set<NodeId>& nodes) {
  std::map<ZoneId, std::pair<double, double>> demand_by_zone;
  for (const auto& [id, junction] : network.junctions()) {
    auto& totals = demand_by_zone[junction.zone_id];
    totals.second += junction.base_demand.value();
    if (nodes.contains(id)) totals.first += junction.base_demand.value();
  }
  std::size_t population = 0;
  for (const auto& [zone_id, totals] : demand_by_zone) {
    const auto zone = network.zones().find(zone_id);
    if (zone == network.zones().end() || totals.first <= 0.0) continue;
    const double fraction = totals.second > 0.0 ? std::min(1.0, totals.first / totals.second) : 1.0;
    population += static_cast<std::size_t>(
        std::llround(static_cast<double>(zone->second.population) * fraction));
  }
  return population;
}

void append_warning(std::vector<IsolationWarning>& warnings, IsolationWarning warning) {
  if (std::find(warnings.begin(), warnings.end(), warning) == warnings.end()) {
    warnings.push_back(warning);
  }
}

[[nodiscard]] bool plan_order(const IsolationPlan& left, const IsolationPlan& right) {
  if (left.score != right.score) return left.score < right.score;
  if (left.valves_to_close.size() != right.valves_to_close.size()) {
    return left.valves_to_close.size() < right.valves_to_close.size();
  }
  return left.valves_to_close < right.valves_to_close;
}

}  // namespace

IsolationPlanner::IsolationPlanner(IsolationPolicy policy) : policy_(std::move(policy)) {}

Result<IsolationPlan> IsolationPlanner::evaluate(
    const AssetNetwork& network, const PipeId& target_pipe,
    const std::vector<ValveId>& closures, const Timestamp evaluated_at) const {
  if (!network.finalized()) {
    return Error{ErrorCode::invalid_argument, "isolation requires a finalized network"};
  }
  const auto target = network.pipes().find(target_pipe);
  if (target == network.pipes().end()) {
    return Error{ErrorCode::missing_record, "target pipe does not exist", 0, target_pipe.value()};
  }
  if (closures.empty() || closures.size() > policy_.maximum_valves_per_plan) {
    return Error{ErrorCode::invalid_argument, "closure count is outside policy"};
  }

  IsolationPlan plan;
  plan.valves_to_close = closures;
  std::sort(plan.valves_to_close.begin(), plan.valves_to_close.end());
  if (std::adjacent_find(plan.valves_to_close.begin(), plan.valves_to_close.end()) !=
      plan.valves_to_close.end()) {
    return Error{ErrorCode::duplicate_record, "closure plan repeats a valve"};
  }
  plan.closed_pipes.insert(target_pipe);
  plan.assumptions.push_back("target pipe is unavailable for the duration of repair");
  plan.assumptions.push_back("active source nodes represent the current supply configuration");

  for (const ValveId& valve_id : plan.valves_to_close) {
    const auto found = network.valves().find(valve_id);
    if (found == network.valves().end()) {
      return Error{ErrorCode::missing_record, "closure references missing valve", 0,
                   valve_id.value()};
    }
    const Valve& valve = found->second;
    if (!valve.operable || !valve.accessible) {
      return Error{ErrorCode::infeasible, "closure contains unavailable valve", 0,
                   valve_id.value()};
    }
    if (valve.current_position == ValvePosition::closed) {
      return Error{ErrorCode::infeasible, "closure contains already closed valve", 0,
                   valve_id.value()};
    }
    plan.closed_pipes.insert(valve.pipe_id);
    plan.total_turns += valve.turns_to_close;
    plan.score += policy_.valve_weight +
                  policy_.turn_weight * static_cast<double>(valve.turns_to_close);
    const std::int64_t age =
        evaluated_at.seconds_since_epoch() - valve.last_exercised.seconds_since_epoch();
    if (age > policy_.stale_exercise_seconds) {
      append_warning(plan.warnings, IsolationWarning::stale_valve_exercise);
      plan.score += policy_.stale_valve_weight;
    }
    if (valve.current_position == ValvePosition::unknown) {
      append_warning(plan.warnings, IsolationWarning::unknown_valve_position);
      plan.score += policy_.unknown_position_weight;
    }
    if (valve.kind == ValveKind::control) {
      append_warning(plan.warnings, IsolationWarning::closes_control_valve);
      plan.score += policy_.control_valve_weight;
    }
  }

  const std::set<NodeId> supplied = network.reachable_from_sources(plan.closed_pipes);
  if (supplied.contains(target->second.from) || supplied.contains(target->second.to)) {
    return Error{ErrorCode::infeasible, "closure set does not isolate both break endpoints"};
  }
  plan.interrupted_nodes = interrupted_nodes(network, plan.closed_pipes);
  plan.interrupted_demand = network.demand_for_nodes(plan.interrupted_nodes);
  plan.affected_facilities = network.facilities_for_nodes(plan.interrupted_nodes);
  plan.affected_population = population_for_nodes(network, plan.interrupted_nodes);
  plan.score += policy_.demand_weight * plan.interrupted_demand.value();
  if (plan.interrupted_demand.value() > policy_.high_demand_lps) {
    append_warning(plan.warnings, IsolationWarning::high_demand_interruption);
  }
  for (const CriticalFacility& facility : plan.affected_facilities) {
    append_warning(plan.warnings, IsolationWarning::critical_facility_affected);
    plan.score += policy_.facility_weight;
    if (!facility.backup_supply) {
      append_warning(plan.warnings, IsolationWarning::no_backup_supply);
      plan.score += policy_.unbacked_facility_weight;
    }
  }
  std::sort(plan.warnings.begin(), plan.warnings.end());
  return plan;
}

Result<IsolationSearch> IsolationPlanner::plan(
    const AssetNetwork& network, const PipeId& target_pipe, const Timestamp evaluated_at) const {
  const auto target = network.pipes().find(target_pipe);
  if (target == network.pipes().end()) {
    return Error{ErrorCode::missing_record, "target pipe does not exist", 0, target_pipe.value()};
  }
  if (policy_.maximum_valves_per_plan == 0 || policy_.maximum_combinations == 0 ||
      policy_.maximum_results == 0) {
    return Error{ErrorCode::invalid_argument, "isolation policy limits must be positive"};
  }
  const std::vector<CandidateValve> candidates =
      discover_candidates(network, target->second, policy_);
  if (candidates.empty()) {
    return Error{ErrorCode::infeasible, "no operable accessible valves were found"};
  }

  IsolationSearch search;
  search.target_pipe = target_pipe;
  search.candidate_valves_considered = candidates.size();
  std::vector<ValveId> selected;
  const std::size_t maximum_depth = std::min(policy_.maximum_valves_per_plan, candidates.size());

  std::function<void(std::size_t, std::size_t)> enumerate =
      [&](const std::size_t begin, const std::size_t remaining) {
        if (search.truncated) return;
        if (remaining == 0) {
          if (search.combinations_evaluated >= policy_.maximum_combinations) {
            search.truncated = true;
            return;
          }
          ++search.combinations_evaluated;
          auto evaluated = evaluate(network, target_pipe, selected, evaluated_at);
          if (evaluated) search.plans.push_back(std::move(evaluated).value());
          return;
        }
        if (candidates.size() - begin < remaining) return;
        for (std::size_t index = begin; index + remaining <= candidates.size(); ++index) {
          selected.push_back(candidates[index].valve->id);
          enumerate(index + 1, remaining - 1);
          selected.pop_back();
          if (search.truncated) return;
        }
      };

  for (std::size_t size = 1; size <= maximum_depth && !search.truncated; ++size) {
    enumerate(0, size);
  }
  std::sort(search.plans.begin(), search.plans.end(), plan_order);
  search.plans.erase(std::unique(search.plans.begin(), search.plans.end(),
      [](const IsolationPlan& left, const IsolationPlan& right) {
        return left.valves_to_close == right.valves_to_close;
      }), search.plans.end());
  if (search.plans.size() > policy_.maximum_results) search.plans.resize(policy_.maximum_results);
  if (search.truncated) {
    for (IsolationPlan& result : search.plans) {
      append_warning(result.warnings, IsolationWarning::search_truncated);
      std::sort(result.warnings.begin(), result.warnings.end());
    }
  }
  if (search.plans.empty()) {
    return Error{ErrorCode::infeasible, "no candidate closure set fully isolates the break"};
  }
  return search;
}

std::string isolation_warning_name(const IsolationWarning warning) {
  switch (warning) {
    case IsolationWarning::stale_valve_exercise: return "stale_valve_exercise";
    case IsolationWarning::unknown_valve_position: return "unknown_valve_position";
    case IsolationWarning::closes_control_valve: return "closes_control_valve";
    case IsolationWarning::critical_facility_affected: return "critical_facility_affected";
    case IsolationWarning::no_backup_supply: return "no_backup_supply";
    case IsolationWarning::high_demand_interruption: return "high_demand_interruption";
    case IsolationWarning::search_truncated: return "search_truncated";
  }
  return "unknown";
}

}  // namespace breakwater

