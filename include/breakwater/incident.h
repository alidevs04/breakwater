#ifndef BREAKWATER_INCIDENT_H
#define BREAKWATER_INCIDENT_H

#include "breakwater/core.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class IncidentState {
  reported,
  verified,
  triaged,
  isolation_authorized,
  isolation_in_progress,
  isolated,
  repair_in_progress,
  repaired,
  flushing,
  sampling,
  restoration_authorized,
  restored,
  closed,
  cancelled,
};

enum class IncidentSeverity { minor, moderate, major, critical };

enum class IncidentEventType {
  reported,
  field_verified,
  triaged,
  note_added,
  isolation_authorized,
  valve_operation_recorded,
  isolation_confirmed,
  repair_started,
  repair_completed,
  flushing_started,
  flushing_completed,
  advisory_attached,
  sampling_cleared,
  restoration_authorized,
  service_restored,
  evidence_attached,
  incident_closed,
  incident_cancelled,
};

struct IncidentEvent {
  std::string event_id;
  IncidentId incident_id;
  std::uint64_t sequence{0};
  IncidentEventType type{IncidentEventType::reported};
  Timestamp occurred_at;
  std::string actor;
  std::string source;
  std::string correlation_id;
  std::map<std::string, std::string> attributes;

  [[nodiscard]] bool operator==(const IncidentEvent&) const = default;
};

struct IncidentSnapshot {
  IncidentId id;
  IncidentState state{IncidentState::reported};
  IncidentSeverity severity{IncidentSeverity::moderate};
  PipeId suspected_pipe;
  Timestamp reported_at;
  Timestamp updated_at;
  std::string external_reference;
  std::string description;
  std::set<ValveId> required_valves;
  std::set<ValveId> closed_valves;
  std::set<ValveId> reopened_valves;
  std::set<std::string> evidence_ids;
  std::optional<AdvisoryId> advisory_id;
  bool sampling_clearance{false};
  bool flushing_complete{false};
  bool repair_complete{false};
  std::uint64_t version{0};
};

class IncidentCase {
 public:
  [[nodiscard]] static Result<IncidentCase> report(
      const IncidentId& id, const PipeId& suspected_pipe, IncidentSeverity severity,
      Timestamp reported_at, std::string actor, std::string external_reference,
      std::string description);
  [[nodiscard]] static Result<IncidentCase> replay(
      const std::vector<IncidentEvent>& events);
  [[nodiscard]] static Result<IncidentCase> replay_sessions(
      const std::vector<std::vector<IncidentEvent>>& sessions);

  [[nodiscard]] Result<void> field_verify(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string evidence_id, std::string observation);
  [[nodiscard]] Result<void> triage(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      IncidentSeverity severity, std::string rationale);
  [[nodiscard]] Result<void> add_note(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string note);
  [[nodiscard]] Result<void> authorize_isolation(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::vector<ValveId> required_valves, std::string plan_reference);
  [[nodiscard]] Result<void> record_valve_operation(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      const ValveId& valve_id, bool closed, std::string evidence_id);
  [[nodiscard]] Result<void> confirm_isolation(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string pressure_evidence_id);
  [[nodiscard]] Result<void> start_repair(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string work_order);
  [[nodiscard]] Result<void> complete_repair(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string repair_method, std::string evidence_id);
  [[nodiscard]] Result<void> start_flushing(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string flushing_plan);
  [[nodiscard]] Result<void> complete_flushing(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string volume_litres, std::string evidence_id);
  [[nodiscard]] Result<void> attach_advisory(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      const AdvisoryId& advisory_id);
  [[nodiscard]] Result<void> record_sampling_clearance(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string clearance_reference);
  [[nodiscard]] Result<void> authorize_restoration(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string authorization_reference);
  [[nodiscard]] Result<void> restore_service(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string pressure_evidence_id);
  [[nodiscard]] Result<void> close(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string compliance_packet_reference);
  [[nodiscard]] Result<void> cancel(
      std::uint64_t expected_version, Timestamp occurred_at, std::string actor,
      std::string reason);

  [[nodiscard]] const IncidentSnapshot& snapshot() const noexcept;
  [[nodiscard]] const std::vector<IncidentEvent>& events() const noexcept;
  [[nodiscard]] std::vector<IncidentEvent> take_uncommitted_events();
  [[nodiscard]] Result<void> apply(const IncidentEvent& event);

 private:
  [[nodiscard]] Result<void> emit(
      IncidentEventType type, Timestamp occurred_at, std::string actor,
      std::map<std::string, std::string> attributes);
  [[nodiscard]] Result<void> check_command(
      std::uint64_t expected_version, Timestamp occurred_at, std::string_view actor) const;
  [[nodiscard]] Result<void> apply_replay_batch(
      const std::vector<IncidentEvent>& events);

  IncidentSnapshot snapshot_;
  std::vector<IncidentEvent> events_;
  std::vector<IncidentEvent> uncommitted_;
};

[[nodiscard]] Result<void> validate_incident_event(const IncidentEvent& event);
[[nodiscard]] std::string incident_state_name(IncidentState state);
[[nodiscard]] std::string incident_event_type_name(IncidentEventType type);
[[nodiscard]] Result<IncidentEventType> parse_incident_event_type(std::string_view name);

}  // namespace breakwater

#endif
