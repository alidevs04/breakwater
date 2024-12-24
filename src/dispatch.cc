#include "breakwater/dispatch.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <tuple>

namespace breakwater {
namespace {

constexpr double seconds_per_hour = 3600.0;
constexpr double seconds_per_minute = 60.0;

struct CrewRuntime {
  Crew crew;
  Timestamp available_at;
  Coordinate location;
  double accumulated_duty_hours{0.0};
};

struct Candidate {
  std::size_t crew_index{0};
  CrewAssignment assignment;
};

[[nodiscard]] bool contains_all(
    const std::set<CrewSkill>& available, const std::set<CrewSkill>& required) {
  return std::includes(available.begin(), available.end(), required.begin(), required.end());
}

[[nodiscard]] bool contains_all(
    const std::set<std::string>& available, const std::set<std::string>& required) {
  return std::includes(available.begin(), available.end(), required.begin(), required.end());
}

[[nodiscard]] std::int64_t rounded_seconds(const double seconds) {
  if (seconds <= 0.0) return 0;
  if (seconds >= static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
    return std::numeric_limits<std::int64_t>::max();
  }
  return static_cast<std::int64_t>(std::ceil(seconds));
}

[[nodiscard]] double travel_minutes(
    const Coordinate& from, const Coordinate& to, const double speed_kph) {
  const double distance_km = from.distance_to(to) / 1000.0;
  return distance_km / speed_kph * 60.0;
}

[[nodiscard]] std::vector<std::string> permanent_rejections(
    const Crew& crew, const WorkPackage& work, const Timestamp planned_at) {
  std::vector<std::string> reasons;
  if (!contains_all(crew.skills, work.required_skills)) {
    reasons.push_back("missing required skill");
  }
  if (!contains_all(crew.equipment, work.required_equipment)) {
    reasons.push_back("missing required equipment");
  }
  if (crew.member_count < work.required_members) {
    reasons.push_back("crew has insufficient members");
  }
  for (const CrewSkill skill : work.required_skills) {
    const auto expiry = crew.certification_expiry.find(skill);
    if (expiry != crew.certification_expiry.end() && expiry->second < planned_at) {
      reasons.push_back("required certification is expired: " + crew_skill_name(skill));
    }
  }
  return reasons;
}

[[nodiscard]] Result<CrewAssignment> evaluate_candidate(
    const CrewRuntime& runtime, const WorkPackage& work, const DispatchPolicy& policy,
    const Timestamp planned_at) {
  const Crew& crew = runtime.crew;
  const auto permanent = permanent_rejections(crew, work, planned_at);
  if (!permanent.empty()) {
    return Error{ErrorCode::infeasible, permanent.front()};
  }
  const Timestamp ready = runtime.available_at < planned_at ? planned_at : runtime.available_at;
  const double travel = travel_minutes(runtime.location, work.location, crew.travel_speed_kph);
  const Timestamp arrival = ready.add_seconds(rounded_seconds(travel * seconds_per_minute));
  const Timestamp start = arrival < work.earliest_start ? work.earliest_start : arrival;
  const Timestamp finish = start.add_seconds(rounded_seconds(work.duration_hours * seconds_per_hour));
  if (start < crew.shift_start) {
    return Error{ErrorCode::infeasible, "crew shift has not started"};
  }
  const double duty_after = runtime.accumulated_duty_hours + travel / 60.0 + work.duration_hours;
  const double overtime = std::max(
      0.0, static_cast<double>(finish.seconds_since_epoch() - crew.shift_end.seconds_since_epoch()) /
               seconds_per_hour);
  if (overtime > 0.0 && !work.overtime_allowed) {
    return Error{ErrorCode::infeasible, "work would exceed shift and overtime is not allowed"};
  }
  if (overtime > policy.maximum_overtime_hours || duty_after > crew.maximum_duty_hours) {
    return Error{ErrorCode::infeasible, "work would exceed crew duty limit"};
  }

  CrewAssignment assignment;
  assignment.work_id = work.id;
  assignment.crew_id = crew.id;
  assignment.depart_at = ready;
  assignment.start_at = start;
  assignment.finish_at = finish;
  assignment.travel_minutes = travel;
  assignment.duty_hours_after = duty_after;
  assignment.score = travel * policy.travel_weight + overtime * policy.overtime_weight;
  if (travel > policy.long_travel_minutes) {
    assignment.warnings.push_back(AssignmentWarning::long_travel);
  }
  if (overtime > 0.0) assignment.warnings.push_back(AssignmentWarning::overtime);
  if (crew.mutual_aid) {
    assignment.warnings.push_back(AssignmentWarning::mutual_aid);
    assignment.score += policy.mutual_aid_weight;
  }
  if (finish > work.deadline) {
    assignment.warnings.push_back(AssignmentWarning::deadline_risk);
    assignment.score += policy.deadline_risk_weight;
  }
  const double warning_seconds = policy.certification_warning_days * 24.0 * seconds_per_hour;
  for (const CrewSkill skill : work.required_skills) {
    const auto expiry = crew.certification_expiry.find(skill);
    if (expiry != crew.certification_expiry.end()) {
      const double remaining = static_cast<double>(
          expiry->second.seconds_since_epoch() - finish.seconds_since_epoch());
      if (remaining >= 0.0 && remaining <= warning_seconds) {
        assignment.warnings.push_back(AssignmentWarning::certification_near_expiry);
      }
    }
  }
  std::sort(assignment.warnings.begin(), assignment.warnings.end());
  assignment.warnings.erase(
      std::unique(assignment.warnings.begin(), assignment.warnings.end()),
      assignment.warnings.end());
  return assignment;
}

[[nodiscard]] bool work_order(const WorkPackage& left, const WorkPackage& right) {
  if (left.priority != right.priority) return left.priority > right.priority;
  if (left.deadline != right.deadline) return left.deadline < right.deadline;
  if (left.earliest_start != right.earliest_start) return left.earliest_start < right.earliest_start;
  return left.id < right.id;
}

}  // namespace

Result<void> validate_crew(const Crew& crew) {
  if (crew.id.empty()) return Error{ErrorCode::invalid_argument, "crew id is required"};
  if (crew.name.empty() || crew.name.size() > 160) {
    return Error{ErrorCode::invalid_argument, "crew name length is invalid"};
  }
  if (crew.skills.empty()) return Error{ErrorCode::invalid_argument, "crew requires skills"};
  if (crew.member_count == 0 || crew.member_count > 100) {
    return Error{ErrorCode::invalid_argument, "crew member count is outside range"};
  }
  if (!std::isfinite(crew.travel_speed_kph) || crew.travel_speed_kph <= 0.0 ||
      crew.travel_speed_kph > 160.0) {
    return Error{ErrorCode::invalid_argument, "crew travel speed is outside range"};
  }
  if (crew.shift_end <= crew.shift_start) {
    return Error{ErrorCode::invalid_argument, "crew shift end must follow start"};
  }
  if (crew.available_at < crew.shift_start) {
    return Error{ErrorCode::invalid_argument, "crew availability precedes shift"};
  }
  if (!std::isfinite(crew.hours_worked_before_shift) || crew.hours_worked_before_shift < 0.0 ||
      !std::isfinite(crew.maximum_duty_hours) || crew.maximum_duty_hours <= 0.0 ||
      crew.maximum_duty_hours > 24.0 ||
      crew.hours_worked_before_shift > crew.maximum_duty_hours) {
    return Error{ErrorCode::invalid_argument, "crew duty hours are outside range"};
  }
  return {};
}

Result<void> validate_work_package(const WorkPackage& work) {
  if (work.id.empty() || work.incident_id.empty()) {
    return Error{ErrorCode::invalid_argument, "work and incident identifiers are required"};
  }
  if (work.required_skills.empty()) {
    return Error{ErrorCode::invalid_argument, "work requires at least one skill"};
  }
  if (work.deadline < work.earliest_start) {
    return Error{ErrorCode::invalid_argument, "work deadline precedes earliest start"};
  }
  if (!std::isfinite(work.duration_hours) || work.duration_hours <= 0.0 ||
      work.duration_hours > 72.0) {
    return Error{ErrorCode::invalid_argument, "work duration is outside range"};
  }
  if (work.required_members == 0 || work.required_members > 100) {
    return Error{ErrorCode::invalid_argument, "required member count is outside range"};
  }
  if (work.priority == 0 || work.priority > 1000) {
    return Error{ErrorCode::invalid_argument, "work priority is outside range"};
  }
  for (const std::string& equipment : work.required_equipment) {
    if (equipment.empty() || equipment.size() > 80) {
      return Error{ErrorCode::invalid_argument, "equipment identifier length is invalid"};
    }
  }
  return {};
}

DispatchPlanner::DispatchPlanner(DispatchPolicy policy) : policy_(std::move(policy)) {}

Result<DispatchSchedule> DispatchPlanner::schedule(
    const std::vector<Crew>& crews, const std::vector<WorkPackage>& work,
    const Timestamp planned_at) const {
  if (!std::isfinite(policy_.long_travel_minutes) || policy_.long_travel_minutes < 0.0 ||
      !std::isfinite(policy_.certification_warning_days) ||
      policy_.certification_warning_days < 0.0 ||
      !std::isfinite(policy_.maximum_overtime_hours) || policy_.maximum_overtime_hours < 0.0) {
    return Error{ErrorCode::invalid_argument, "dispatch policy contains invalid limits"};
  }
  std::set<CrewId> crew_ids;
  std::vector<CrewRuntime> runtime;
  runtime.reserve(crews.size());
  for (const Crew& crew : crews) {
    if (auto valid = validate_crew(crew); !valid) return valid.error();
    if (!crew_ids.insert(crew.id).second) {
      return Error{ErrorCode::duplicate_record, "crew identifier is duplicated", 0,
                   crew.id.value()};
    }
    runtime.push_back(CrewRuntime{
        crew, crew.available_at, crew.current_location, crew.hours_worked_before_shift});
  }

  std::set<WorkId> work_ids;
  std::vector<WorkPackage> ordered = work;
  for (const WorkPackage& package : ordered) {
    if (auto valid = validate_work_package(package); !valid) return valid.error();
    if (!work_ids.insert(package.id).second) {
      return Error{ErrorCode::duplicate_record, "work identifier is duplicated", 0,
                   package.id.value()};
    }
  }
  std::sort(ordered.begin(), ordered.end(), work_order);

  DispatchSchedule result;
  result.planned_at = planned_at;
  for (const WorkPackage& package : ordered) {
    std::vector<Candidate> candidates;
    std::set<std::string> rejection_reasons;
    for (std::size_t index = 0; index < runtime.size(); ++index) {
      auto evaluated = evaluate_candidate(runtime[index], package, policy_, planned_at);
      if (!evaluated) {
        rejection_reasons.insert(evaluated.error().message);
      } else {
        candidates.push_back(Candidate{index, std::move(evaluated).value()});
      }
    }
    if (candidates.empty()) {
      if (crews.empty()) rejection_reasons.insert("no crews are available");
      result.unassigned.push_back(
          UnassignedWork{package.id, {rejection_reasons.begin(), rejection_reasons.end()}});
      continue;
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
      if (left.assignment.score != right.assignment.score) {
        return left.assignment.score < right.assignment.score;
      }
      if (left.assignment.finish_at != right.assignment.finish_at) {
        return left.assignment.finish_at < right.assignment.finish_at;
      }
      return left.assignment.crew_id < right.assignment.crew_id;
    });
    Candidate selected = std::move(candidates.front());
    CrewRuntime& selected_runtime = runtime[selected.crew_index];
    selected_runtime.available_at = selected.assignment.finish_at;
    selected_runtime.location = package.location;
    selected_runtime.accumulated_duty_hours = selected.assignment.duty_hours_after;
    result.assignments.push_back(std::move(selected.assignment));
  }
  std::sort(result.assignments.begin(), result.assignments.end(),
            [](const CrewAssignment& left, const CrewAssignment& right) {
              return std::tie(left.start_at, left.work_id) < std::tie(right.start_at, right.work_id);
            });
  return result;
}

std::string crew_skill_name(const CrewSkill skill) {
  switch (skill) {
    case CrewSkill::water_distribution: return "water_distribution";
    case CrewSkill::valve_operation: return "valve_operation";
    case CrewSkill::excavation: return "excavation";
    case CrewSkill::confined_space: return "confined_space";
    case CrewSkill::disinfection: return "disinfection";
    case CrewSkill::sampling: return "sampling";
    case CrewSkill::traffic_control: return "traffic_control";
    case CrewSkill::heavy_equipment: return "heavy_equipment";
    case CrewSkill::electrical: return "electrical";
    case CrewSkill::supervision: return "supervision";
  }
  return "unknown";
}

std::string assignment_warning_name(const AssignmentWarning warning) {
  switch (warning) {
    case AssignmentWarning::overtime: return "overtime";
    case AssignmentWarning::certification_near_expiry: return "certification_near_expiry";
    case AssignmentWarning::long_travel: return "long_travel";
    case AssignmentWarning::deadline_risk: return "deadline_risk";
    case AssignmentWarning::mutual_aid: return "mutual_aid";
  }
  return "unknown";
}

}  // namespace breakwater

