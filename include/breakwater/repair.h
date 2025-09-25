#ifndef BREAKWATER_REPAIR_H
#define BREAKWATER_REPAIR_H

#include "breakwater/dispatch.h"
#include "breakwater/inventory.h"
#include "breakwater/isolation.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class FailureMode {
  circumferential_crack,
  longitudinal_split,
  corrosion_hole,
  joint_failure,
  service_connection_failure,
  complete_rupture,
  unknown,
};

enum class SurfaceKind { roadway, sidewalk, verge, unpaved, watercourse, railway };
enum class RepairMethod {
  full_circle_clamp,
  split_sleeve,
  restrained_coupling,
  pipe_replacement,
  joint_rebuild,
  service_reconnection,
};

enum class PermitKind {
  road_opening,
  traffic_control,
  environmental,
  excavation,
  confined_space,
  railway_access,
  watercourse_crossing,
};

enum class PermitState { requested, approved, denied, expired, revoked, closed };

struct BreakAssessment {
  PipeId pipe_id;
  FailureMode failure_mode{FailureMode::unknown};
  SurfaceKind surface{SurfaceKind::roadway};
  double defect_length_mm{0.0};
  double leak_rate_lps{0.0};
  double burial_depth_metres{0.0};
  double groundwater_depth_metres{0.0};
  double traffic_lanes_affected{0.0};
  bool active_contamination_path{false};
  bool nearby_utilities{false};
  bool shoring_required{false};
  bool asbestos_cement_suspected{false};
  Timestamp assessed_at;
  std::string assessed_by;
};

struct RepairAlternative {
  RepairMethod method{RepairMethod::full_circle_clamp};
  bool feasible{false};
  bool temporary{false};
  double estimated_duration_hours{0.0};
  double excavation_length_metres{0.0};
  double excavation_volume_cubic_metres{0.0};
  std::set<CrewSkill> required_skills;
  std::set<std::string> required_equipment;
  std::vector<PartRequest> parts;
  std::set<PermitKind> required_permits;
  std::vector<std::string> assumptions;
  std::vector<std::string> blockers;
  double score{0.0};
};

struct RepairPlan {
  PipeId pipe_id;
  Timestamp planned_at;
  std::vector<RepairAlternative> alternatives;
  std::optional<std::size_t> recommended_index;
};

struct RepairPolicy {
  double clamp_maximum_defect_mm{300.0};
  double replacement_allowance_metres{2.0};
  double trench_width_allowance_metres{0.8};
  double base_setup_hours{1.5};
  double roadway_restoration_hours{3.0};
  double high_leak_rate_lps{50.0};
  std::int32_t old_pipe_year{1970};
  bool prohibit_temporary_critical_repairs{true};
};

struct Permit {
  std::string id;
  PermitKind kind{PermitKind::road_opening};
  PermitState state{PermitState::requested};
  std::string authority;
  Timestamp valid_from;
  Timestamp valid_until;
  std::set<IncidentId> incident_ids;
  std::string reference;
  std::uint64_t revision{1};
};

struct ReadinessEvidence {
  bool isolation_confirmed{false};
  bool utility_locates_complete{false};
  bool traffic_plan_approved{false};
  bool shoring_plan_approved{false};
  bool material_reservation_active{false};
  bool qualified_crew_assigned{false};
  std::set<std::string> evidence_ids;
};

struct ReadinessAssessment {
  bool ready{false};
  std::vector<std::string> blockers;
  std::vector<std::string> warnings;
  std::set<std::string> accepted_permits;
};

class RepairPlanner {
 public:
  explicit RepairPlanner(RepairPolicy policy = {});
  [[nodiscard]] Result<RepairPlan> plan(
      const Pipe& pipe, const BreakAssessment& assessment, Timestamp planned_at) const;

 private:
  RepairPolicy policy_;
};

class PermitRegistry {
 public:
  [[nodiscard]] Result<void> add(Permit permit);
  [[nodiscard]] Result<void> transition(
      std::string_view permit_id, PermitState state, Timestamp occurred_at,
      std::string actor, std::string reason);
  [[nodiscard]] std::vector<const Permit*> valid_for(
      const IncidentId& incident_id, PermitKind kind, Timestamp at) const;
  [[nodiscard]] const std::map<std::string, Permit>& permits() const noexcept;

 private:
  std::map<std::string, Permit> permits_;
};

[[nodiscard]] Result<ReadinessAssessment> assess_repair_readiness(
    const RepairAlternative& repair, const PermitRegistry& permits,
    const IncidentId& incident_id, Timestamp start_at, const ReadinessEvidence& evidence);
[[nodiscard]] std::string repair_method_name(RepairMethod method);
[[nodiscard]] std::string permit_kind_name(PermitKind kind);

}  // namespace breakwater

#endif

