#ifndef BREAKWATER_SAMPLING_H
#define BREAKWATER_SAMPLING_H

#include "breakwater/network.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class SamplingPurpose {
  bacteriological,
  disinfectant_residual,
  turbidity,
  return_to_service,
  complaint_follow_up,
};

enum class SamplingSiteKind {
  source_boundary,
  pressure_extremity,
  critical_facility,
  representative_customer,
  repaired_segment,
  flushing_endpoint,
};

enum class SampleState { scheduled, collected, received, analyzed, invalidated };
enum class CustodyAction { scheduled, collected, transferred, received, analyzed, invalidated };
enum class ClearanceState { incomplete, hold, eligible };

struct SamplingSite {
  std::string id;
  NodeId node_id;
  SamplingSiteKind kind{SamplingSiteKind::representative_customer};
  std::string description;
  std::set<SamplingPurpose> purposes;
  bool required{true};
};

struct SamplingRound {
  std::uint32_t number{1};
  Timestamp opens_at;
  Timestamp closes_at;
  std::vector<std::string> site_ids;
};

struct SamplingPlan {
  std::string id;
  AdvisoryId advisory_id;
  std::uint64_t revision{1};
  Timestamp created_at;
  std::map<std::string, SamplingSite> sites;
  std::vector<SamplingRound> rounds;
  std::string approved_by;
};

struct CustodyEvent {
  CustodyAction action{CustodyAction::scheduled};
  Timestamp occurred_at;
  std::string actor;
  std::string organization;
  std::string note;
};

struct LaboratoryResult {
  Timestamp analyzed_at;
  std::string laboratory;
  std::string method;
  std::optional<bool> total_coliform_present;
  std::optional<bool> e_coli_present;
  std::optional<ChlorineMgPerLitre> chlorine_residual;
  std::optional<TurbidityNtu> turbidity;
  double sample_temperature_celsius{0.0};
  bool quality_control_accepted{false};
};

struct SampleRecord {
  SampleId id;
  std::string plan_id;
  std::string site_id;
  std::uint32_t round_number{1};
  SampleState state{SampleState::scheduled};
  std::optional<Timestamp> collected_at;
  std::optional<Timestamp> received_at;
  std::optional<LaboratoryResult> result;
  std::vector<CustodyEvent> custody;
  std::string invalidation_reason;
  std::uint64_t revision{1};
};

struct ClearancePolicy {
  std::uint32_t required_rounds{2};
  std::int64_t minimum_round_spacing_seconds{16LL * 60LL * 60LL};
  std::int64_t maximum_sample_age_seconds{72LL * 60LL * 60LL};
  std::int64_t maximum_transit_seconds{12LL * 60LL * 60LL};
  double minimum_chlorine_mg_l{0.2};
  double maximum_turbidity_ntu{1.0};
  bool require_total_coliform_absent{true};
  bool require_e_coli_absent{true};
};

struct SampleAssessment {
  SampleId sample_id;
  bool acceptable{false};
  std::vector<std::string> reasons;
};

struct ClearanceAssessment {
  ClearanceState state{ClearanceState::incomplete};
  std::vector<SampleAssessment> samples;
  std::vector<std::string> missing_requirements;
  std::vector<std::string> hold_reasons;
  std::optional<Timestamp> latest_qualifying_result;
};

class SamplingRegistry {
 public:
  [[nodiscard]] Result<void> register_plan(SamplingPlan plan);
  [[nodiscard]] Result<void> schedule_sample(SampleRecord sample);
  [[nodiscard]] Result<void> collect(
      const SampleId& sample_id, Timestamp collected_at, std::string collector,
      std::string organization, std::string note = {});
  [[nodiscard]] Result<void> transfer(
      const SampleId& sample_id, Timestamp transferred_at, std::string actor,
      std::string organization, std::string note = {});
  [[nodiscard]] Result<void> receive(
      const SampleId& sample_id, Timestamp received_at, std::string receiver,
      std::string laboratory);
  [[nodiscard]] Result<void> analyze(
      const SampleId& sample_id, LaboratoryResult result, std::string analyst);
  [[nodiscard]] Result<void> invalidate(
      const SampleId& sample_id, Timestamp invalidated_at, std::string actor,
      std::string reason);
  [[nodiscard]] Result<ClearanceAssessment> assess_clearance(
      std::string_view plan_id, const ClearancePolicy& policy, Timestamp evaluated_at) const;

  [[nodiscard]] const std::map<std::string, SamplingPlan>& plans() const noexcept;
  [[nodiscard]] const std::map<SampleId, SampleRecord>& samples() const noexcept;

 private:
  std::map<std::string, SamplingPlan> plans_;
  std::map<SampleId, SampleRecord> samples_;
};

[[nodiscard]] Result<void> validate_sampling_plan(const SamplingPlan& plan);
[[nodiscard]] Result<void> validate_clearance_policy(const ClearancePolicy& policy);
[[nodiscard]] std::string sample_state_name(SampleState state);

}  // namespace breakwater

#endif

