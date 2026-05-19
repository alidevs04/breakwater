#ifndef BREAKWATER_RESTORATION_H
#define BREAKWATER_RESTORATION_H

#include "breakwater/hydraulics.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class RestorationStepKind {
  verify_repair,
  open_valve,
  pressure_hold,
  flush_boundary,
  inspect_leak,
  release_zone,
};

enum class RestorationStepState { pending, active, complete, held, skipped };

struct RestorationPolicy {
  double minimum_hold_pressure_kpa{140.0};
  double maximum_pressure_change_kpa_per_minute{35.0};
  std::int64_t hold_duration_seconds{15 * 60};
  std::int64_t valve_settle_seconds{5 * 60};
  std::size_t maximum_valves_per_phase{1};
  bool require_leak_inspection_after_each_valve{true};
  bool require_evidence_for_every_step{true};
};

struct RestorationStep {
  std::uint32_t sequence{0};
  RestorationStepKind kind{RestorationStepKind::verify_repair};
  std::optional<ValveId> valve_id;
  std::set<NodeId> monitored_nodes;
  std::int64_t minimum_duration_seconds{0};
  std::string instruction;
};

struct RestorationPlan {
  IncidentId incident_id;
  Timestamp created_at;
  std::vector<RestorationStep> steps;
  std::set<ValveId> valves_to_open;
  std::set<NodeId> pressure_monitor_nodes;
  std::vector<std::string> assumptions;
  std::vector<std::string> warnings;
};

struct PressureCheck {
  Timestamp observed_at;
  std::map<NodeId, PressureKpa> pressures;
  double maximum_change_kpa_per_minute{0.0};
  bool visible_leak{false};
  std::string evidence_id;
};

struct RestorationStepRecord {
  RestorationStep step;
  RestorationStepState state{RestorationStepState::pending};
  std::optional<Timestamp> started_at;
  std::optional<Timestamp> completed_at;
  std::string actor;
  std::string evidence_id;
  std::string hold_reason;
};

struct RestorationProgress {
  IncidentId incident_id;
  std::vector<RestorationStepRecord> records;
  std::size_t current_index{0};
  bool held{false};
  bool complete{false};
  std::string hold_reason;
  std::uint64_t revision{1};
};

class RestorationPlanner {
 public:
  explicit RestorationPlanner(RestorationPolicy policy = {});
  [[nodiscard]] Result<RestorationPlan> plan(
      const IncidentId& incident_id, const AssetNetwork& network,
      const IsolationPlan& isolation, const HydraulicScreen& restored_screen,
      Timestamp created_at) const;

 private:
  RestorationPolicy policy_;
};

class RestorationExecutor {
 public:
  explicit RestorationExecutor(RestorationPolicy policy = {});
  [[nodiscard]] Result<RestorationProgress> begin(const RestorationPlan& plan) const;
  [[nodiscard]] Result<void> start_step(
      RestorationProgress& progress, Timestamp started_at, std::string actor) const;
  [[nodiscard]] Result<void> complete_step(
      RestorationProgress& progress, Timestamp completed_at, std::string actor,
      std::string evidence_id, const std::optional<PressureCheck>& pressure_check = std::nullopt) const;
  [[nodiscard]] Result<void> place_hold(
      RestorationProgress& progress, Timestamp occurred_at, std::string actor,
      std::string reason, std::string evidence_id) const;
  [[nodiscard]] Result<void> release_hold(
      RestorationProgress& progress, Timestamp occurred_at, std::string actor,
      std::string authorization) const;

 private:
  RestorationPolicy policy_;
};

[[nodiscard]] std::string restoration_step_kind_name(RestorationStepKind kind);
[[nodiscard]] std::string render_restoration_plan(const RestorationPlan& plan);
[[nodiscard]] std::string render_restoration_progress(const RestorationProgress& progress);
[[nodiscard]] Result<void> validate_restoration_progress(const RestorationProgress& progress);

}  // namespace breakwater

#endif
