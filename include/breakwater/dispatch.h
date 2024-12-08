#ifndef BREAKWATER_DISPATCH_H
#define BREAKWATER_DISPATCH_H

#include "breakwater/core.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class CrewSkill {
  water_distribution,
  valve_operation,
  excavation,
  confined_space,
  disinfection,
  sampling,
  traffic_control,
  heavy_equipment,
  electrical,
  supervision,
};

enum class WorkKind {
  field_verification,
  valve_isolation,
  excavation,
  pipe_repair,
  disinfection,
  flushing,
  sampling,
  restoration,
};

enum class AssignmentWarning {
  overtime,
  certification_near_expiry,
  long_travel,
  deadline_risk,
  mutual_aid,
};

struct Crew {
  CrewId id;
  std::string name;
  std::set<CrewSkill> skills;
  std::map<CrewSkill, Timestamp> certification_expiry;
  Coordinate base_location;
  Coordinate current_location;
  Timestamp shift_start;
  Timestamp shift_end;
  Timestamp available_at;
  std::size_t member_count{0};
  double travel_speed_kph{40.0};
  double hours_worked_before_shift{0.0};
  double maximum_duty_hours{16.0};
  bool mutual_aid{false};
  std::set<std::string> equipment;
};

struct WorkPackage {
  WorkId id;
  IncidentId incident_id;
  WorkKind kind{WorkKind::field_verification};
  Coordinate location;
  std::set<CrewSkill> required_skills;
  std::set<std::string> required_equipment;
  Timestamp earliest_start;
  Timestamp deadline;
  double duration_hours{0.0};
  std::size_t required_members{1};
  std::uint32_t priority{1};
  bool overtime_allowed{false};
};

struct DispatchPolicy {
  double long_travel_minutes{60.0};
  double certification_warning_days{30.0};
  double maximum_overtime_hours{4.0};
  double travel_weight{1.0};
  double overtime_weight{20.0};
  double mutual_aid_weight{30.0};
  double deadline_risk_weight{50.0};
};

struct CrewAssignment {
  WorkId work_id;
  CrewId crew_id;
  Timestamp depart_at;
  Timestamp start_at;
  Timestamp finish_at;
  double travel_minutes{0.0};
  double duty_hours_after{0.0};
  double score{0.0};
  std::vector<AssignmentWarning> warnings;
};

struct UnassignedWork {
  WorkId work_id;
  std::vector<std::string> reasons;
};

struct DispatchSchedule {
  std::vector<CrewAssignment> assignments;
  std::vector<UnassignedWork> unassigned;
  Timestamp planned_at;
};

class DispatchPlanner {
 public:
  explicit DispatchPlanner(DispatchPolicy policy = {});

  [[nodiscard]] Result<DispatchSchedule> schedule(
      const std::vector<Crew>& crews, const std::vector<WorkPackage>& work,
      Timestamp planned_at) const;

 private:
  DispatchPolicy policy_;
};

[[nodiscard]] Result<void> validate_crew(const Crew& crew);
[[nodiscard]] Result<void> validate_work_package(const WorkPackage& work);
[[nodiscard]] std::string crew_skill_name(CrewSkill skill);
[[nodiscard]] std::string assignment_warning_name(AssignmentWarning warning);

}  // namespace breakwater

#endif

