#ifndef BREAKWATER_ADVISORY_H
#define BREAKWATER_ADVISORY_H

#include "breakwater/hydraulics.h"
#include "breakwater/sampling.h"

#include <optional>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class AdvisoryState { draft, issued, revised, clearance_pending, lifted, cancelled };
enum class AdvisoryCause {
  pressure_loss,
  main_break,
  contamination_suspected,
  positive_sample,
  treatment_interruption,
};

enum class AudienceKind {
  all_customers,
  critical_facilities,
  food_service,
  medical_care,
  schools,
  internal_operations,
};

struct AdvisoryBoundary {
  std::set<NodeId> nodes;
  std::set<ZoneId> zones;
  std::size_t estimated_population{0};
  DemandLitresPerSecond interrupted_demand;
};

struct NoticeRevision {
  std::uint64_t revision{1};
  Timestamp created_at;
  std::string created_by;
  std::string title;
  std::string body;
  std::set<AudienceKind> audiences;
  std::string rationale;
};

struct AdvisoryDecision {
  Timestamp occurred_at;
  std::string actor;
  std::string action;
  std::string rationale;
  std::optional<EvidenceReference> evidence;
};

struct Advisory {
  AdvisoryId id;
  IncidentId incident_id;
  AdvisoryState state{AdvisoryState::draft};
  AdvisoryCause cause{AdvisoryCause::main_break};
  AdvisoryBoundary boundary;
  Timestamp created_at;
  std::optional<Timestamp> effective_at;
  std::optional<Timestamp> lifted_at;
  std::string authority;
  std::vector<NoticeRevision> notices;
  std::vector<AdvisoryDecision> decisions;
  std::optional<std::string> sampling_plan_id;
  std::optional<ClearanceAssessment> clearance;
  std::uint64_t revision{1};
};

struct AdvisoryPolicy {
  double pressure_loss_threshold_kpa{140.0};
  bool include_entire_zone_on_source_loss{true};
  bool require_notice_for_issue{true};
  bool require_sampling_plan_for_clearance{true};
  std::size_t maximum_notice_bytes{20000};
};

class AdvisoryService {
 public:
  explicit AdvisoryService(AdvisoryPolicy policy = {});

  [[nodiscard]] Result<Advisory> create(
      const AdvisoryId& id, const IncidentId& incident_id, AdvisoryCause cause,
      const AssetNetwork& network, const IsolationPlan& isolation,
      const HydraulicScreen& hydraulic, Timestamp created_at, std::string actor) const;
  [[nodiscard]] Result<void> add_notice(
      Advisory& advisory, Timestamp created_at, std::string author, std::string title,
      std::string body, std::set<AudienceKind> audiences, std::string rationale) const;
  [[nodiscard]] Result<void> issue(
      Advisory& advisory, Timestamp effective_at, std::string authority,
      std::string rationale) const;
  [[nodiscard]] Result<void> revise_boundary(
      Advisory& advisory, AdvisoryBoundary boundary, Timestamp revised_at,
      std::string actor, std::string rationale) const;
  [[nodiscard]] Result<void> attach_sampling_plan(
      Advisory& advisory, const SamplingPlan& plan, Timestamp attached_at,
      std::string actor) const;
  [[nodiscard]] Result<void> record_clearance(
      Advisory& advisory, ClearanceAssessment clearance, Timestamp assessed_at,
      std::string actor) const;
  [[nodiscard]] Result<void> lift(
      Advisory& advisory, Timestamp lifted_at, std::string authority,
      EvidenceReference restoration_evidence, std::string rationale) const;
  [[nodiscard]] Result<void> cancel_draft(
      Advisory& advisory, Timestamp cancelled_at, std::string actor,
      std::string rationale) const;

 private:
  AdvisoryPolicy policy_;
};

[[nodiscard]] Result<void> validate_advisory_boundary(const AdvisoryBoundary& boundary);
[[nodiscard]] std::string advisory_state_name(AdvisoryState state);

}  // namespace breakwater

#endif

