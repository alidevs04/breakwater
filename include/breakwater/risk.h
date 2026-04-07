#ifndef BREAKWATER_RISK_H
#define BREAKWATER_RISK_H

#include "breakwater/customers.h"
#include "breakwater/repair.h"
#include "breakwater/telemetry.h"

#include <map>
#include <string>
#include <vector>

namespace breakwater {

enum class ResponseTier { routine, priority, emergency, major_incident };

struct RiskInputs {
  const Pipe* pipe{nullptr};
  const BreakAssessment* break_assessment{nullptr};
  const HydraulicScreen* hydraulic{nullptr};
  const ImpactSummary* customer_impact{nullptr};
  const PressureLossEvidence* pressure_evidence{nullptr};
  std::size_t critical_facilities{0};
  std::size_t traffic_lanes_closed{0};
  bool hospital_supply_at_risk{false};
  bool contamination_path_confirmed{false};
  bool flooding_structures{false};
  bool erosion_or_sinkhole{false};
  bool severe_weather{false};
  bool mutual_aid_available{false};
  double current_storage_hours{24.0};
};

struct RiskFactor {
  std::string code;
  double raw_value{0.0};
  double normalized_value{0.0};
  double weight{0.0};
  double contribution{0.0};
  std::string explanation;
};

struct RiskPolicy {
  double leak_rate_weight{12.0};
  double pipe_diameter_weight{8.0};
  double unsupplied_demand_weight{12.0};
  double population_weight{10.0};
  double critical_customer_weight{12.0};
  double facility_weight{10.0};
  double contamination_weight{15.0};
  double public_safety_weight{12.0};
  double storage_weight{5.0};
  double asset_condition_weight{4.0};
  double priority_threshold{25.0};
  double emergency_threshold{50.0};
  double major_incident_threshold{75.0};
  double maximum_leak_rate_lps{200.0};
  double maximum_diameter_mm{1200.0};
  double maximum_unsupplied_demand_lps{500.0};
  double maximum_population{100000.0};
};

struct RiskAssessment {
  double score{0.0};
  ResponseTier tier{ResponseTier::routine};
  std::vector<RiskFactor> factors;
  std::vector<std::string> required_controls;
  std::vector<std::string> escalation_reasons;
  std::int64_t verification_target_seconds{3600};
  std::int64_t isolation_target_seconds{14400};
  bool mutual_aid_recommended{false};
};

class IncidentRiskAssessor {
 public:
  explicit IncidentRiskAssessor(RiskPolicy policy = {});
  [[nodiscard]] Result<RiskAssessment> assess(const RiskInputs& inputs) const;

 private:
  RiskPolicy policy_;
};

[[nodiscard]] std::string response_tier_name(ResponseTier tier);

}  // namespace breakwater

#endif

