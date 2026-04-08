#include "breakwater/risk.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace breakwater {
namespace {

[[nodiscard]] double clamp_unit(const double value) {
  return std::clamp(value, 0.0, 1.0);
}

void add_factor(
    RiskAssessment& result, std::string code, const double raw, const double normalized,
    const double weight, std::string explanation) {
  const double bounded = clamp_unit(normalized);
  result.factors.push_back(RiskFactor{
      std::move(code), raw, bounded, weight, bounded * weight, std::move(explanation)});
}

[[nodiscard]] double old_asset_factor(const Pipe& pipe) {
  if (pipe.installed_year <= 0) return 0.5;
  if (pipe.installed_year < 1950) return 1.0;
  if (pipe.installed_year < 1970) return 0.8;
  if (pipe.installed_year < 1990) return 0.5;
  if (pipe.installed_year < 2010) return 0.25;
  return 0.1;
}

[[nodiscard]] double material_factor(const PipeMaterial material) {
  switch (material) {
    case PipeMaterial::cast_iron: return 1.0;
    case PipeMaterial::concrete: return 0.7;
    case PipeMaterial::steel: return 0.6;
    case PipeMaterial::ductile_iron: return 0.4;
    case PipeMaterial::pvc: return 0.3;
    case PipeMaterial::polyethylene: return 0.2;
  }
  return 0.5;
}

[[nodiscard]] Result<void> validate_policy(const RiskPolicy& policy) {
  const std::vector<double> weights{
      policy.leak_rate_weight, policy.pipe_diameter_weight, policy.unsupplied_demand_weight,
      policy.population_weight, policy.critical_customer_weight, policy.facility_weight,
      policy.contamination_weight, policy.public_safety_weight, policy.storage_weight,
      policy.asset_condition_weight};
  if (std::any_of(weights.begin(), weights.end(), [](const double value) {
        return !std::isfinite(value) || value < 0.0;
      }) || policy.maximum_leak_rate_lps <= 0.0 || policy.maximum_diameter_mm <= 0.0 ||
      policy.maximum_unsupplied_demand_lps <= 0.0 || policy.maximum_population <= 0.0 ||
      policy.priority_threshold < 0.0 || policy.emergency_threshold < policy.priority_threshold ||
      policy.major_incident_threshold < policy.emergency_threshold) {
    return Error{ErrorCode::invalid_argument, "risk policy is invalid"};
  }
  const double total = std::accumulate(weights.begin(), weights.end(), 0.0);
  if (total <= 0.0) return Error{ErrorCode::invalid_argument, "risk policy has zero total weight"};
  return {};
}

void derive_controls(RiskAssessment& result, const RiskInputs& inputs) {
  result.required_controls.push_back("verify break location and asset identity");
  result.required_controls.push_back("confirm isolation authorization before valve operation");
  if (inputs.contamination_path_confirmed ||
      (inputs.break_assessment != nullptr && inputs.break_assessment->active_contamination_path)) {
    result.required_controls.push_back("activate water quality incident protocol");
    result.required_controls.push_back("evaluate boil-water advisory boundary");
  }
  if (inputs.traffic_lanes_closed > 0) {
    result.required_controls.push_back("deploy approved traffic control plan");
  }
  if (inputs.flooding_structures) {
    result.required_controls.push_back("coordinate structure flooding response");
  }
  if (inputs.erosion_or_sinkhole) {
    result.required_controls.push_back("establish geotechnical exclusion zone");
  }
  if (inputs.hospital_supply_at_risk) {
    result.required_controls.push_back("contact hospital facilities command directly");
  }
  if (inputs.severe_weather) {
    result.required_controls.push_back("apply severe-weather crew safety controls");
  }
  std::sort(result.required_controls.begin(), result.required_controls.end());
  result.required_controls.erase(
      std::unique(result.required_controls.begin(), result.required_controls.end()),
      result.required_controls.end());
}

}  // namespace

IncidentRiskAssessor::IncidentRiskAssessor(RiskPolicy policy) : policy_(std::move(policy)) {}

Result<RiskAssessment> IncidentRiskAssessor::assess(const RiskInputs& inputs) const {
  if (auto valid = validate_policy(policy_); !valid) return valid.error();
  if (inputs.pipe == nullptr || inputs.break_assessment == nullptr ||
      inputs.break_assessment->pipe_id != inputs.pipe->id ||
      !std::isfinite(inputs.current_storage_hours) || inputs.current_storage_hours < 0.0 ||
      inputs.current_storage_hours > 1000.0) {
    return Error{ErrorCode::invalid_argument, "risk inputs are missing or inconsistent"};
  }
  const Pipe& pipe = *inputs.pipe;
  const BreakAssessment& assessment = *inputs.break_assessment;
  RiskAssessment result;
  add_factor(result, "leak_rate", assessment.leak_rate_lps,
             assessment.leak_rate_lps / policy_.maximum_leak_rate_lps,
             policy_.leak_rate_weight, "estimated leak discharge");
  add_factor(result, "pipe_diameter", pipe.diameter_mm,
             pipe.diameter_mm / policy_.maximum_diameter_mm,
             policy_.pipe_diameter_weight, "failed main diameter");
  const double unsupplied = inputs.hydraulic == nullptr
                                ? 0.0
                                : inputs.hydraulic->unsupplied_demand.value();
  add_factor(result, "unsupplied_demand", unsupplied,
             unsupplied / policy_.maximum_unsupplied_demand_lps,
             policy_.unsupplied_demand_weight, "modeled customer demand without supply");
  const double population = inputs.customer_impact == nullptr
                                ? 0.0
                                : static_cast<double>(inputs.customer_impact->estimated_people);
  add_factor(result, "affected_population", population,
             population / policy_.maximum_population, policy_.population_weight,
             "estimated affected people");
  const double critical = inputs.customer_impact == nullptr
                              ? 0.0
                              : static_cast<double>(inputs.customer_impact->critical_accounts);
  add_factor(result, "critical_customers", critical, critical / 10.0,
             policy_.critical_customer_weight, "critical customer accounts affected");
  const double facilities = static_cast<double>(inputs.critical_facilities);
  add_factor(result, "critical_facilities", facilities, facilities / 5.0,
             policy_.facility_weight, "critical facilities affected");
  const bool contamination = inputs.contamination_path_confirmed ||
                             assessment.active_contamination_path;
  add_factor(result, "contamination_path", contamination ? 1.0 : 0.0,
             contamination ? 1.0 : 0.0, policy_.contamination_weight,
             "potential pathway for contamination ingress");
  const double safety_signals =
      static_cast<double>((inputs.flooding_structures ? 1 : 0) +
                          (inputs.erosion_or_sinkhole ? 1 : 0) +
                          (inputs.traffic_lanes_closed > 0 ? 1 : 0) +
                          (inputs.severe_weather ? 1 : 0));
  add_factor(result, "public_safety", safety_signals, safety_signals / 4.0,
             policy_.public_safety_weight, "traffic, flooding, ground, and weather hazards");
  add_factor(result, "storage_resilience", inputs.current_storage_hours,
             1.0 - inputs.current_storage_hours / 24.0, policy_.storage_weight,
             "remaining pressure-zone storage duration");
  const double condition = (old_asset_factor(pipe) + material_factor(pipe.material)) / 2.0;
  add_factor(result, "asset_condition", condition, condition,
             policy_.asset_condition_weight, "age and material condition proxy");

  result.score = std::accumulate(result.factors.begin(), result.factors.end(), 0.0,
      [](const double sum, const RiskFactor& factor) { return sum + factor.contribution; });
  result.score = std::clamp(result.score, 0.0, 100.0);
  if (result.score >= policy_.major_incident_threshold ||
      (inputs.hospital_supply_at_risk && contamination)) {
    result.tier = ResponseTier::major_incident;
    result.verification_target_seconds = 15 * 60;
    result.isolation_target_seconds = 60 * 60;
  } else if (result.score >= policy_.emergency_threshold || inputs.hospital_supply_at_risk) {
    result.tier = ResponseTier::emergency;
    result.verification_target_seconds = 30 * 60;
    result.isolation_target_seconds = 2 * 60 * 60;
  } else if (result.score >= policy_.priority_threshold) {
    result.tier = ResponseTier::priority;
    result.verification_target_seconds = 60 * 60;
    result.isolation_target_seconds = 4 * 60 * 60;
  } else {
    result.tier = ResponseTier::routine;
    result.verification_target_seconds = 2 * 60 * 60;
    result.isolation_target_seconds = 8 * 60 * 60;
  }
  if (inputs.hospital_supply_at_risk) result.escalation_reasons.push_back("hospital supply at risk");
  if (contamination) result.escalation_reasons.push_back("contamination pathway identified");
  if (inputs.erosion_or_sinkhole) result.escalation_reasons.push_back("ground stability hazard");
  if (inputs.pressure_evidence != nullptr && !inputs.pressure_evidence->confirmed) {
    result.escalation_reasons.push_back("pressure-loss evidence remains inconclusive");
  }
  result.mutual_aid_recommended =
      (result.tier == ResponseTier::major_incident || result.tier == ResponseTier::emergency) &&
      inputs.mutual_aid_available;
  derive_controls(result, inputs);
  return result;
}

std::string response_tier_name(const ResponseTier tier) {
  switch (tier) {
    case ResponseTier::routine: return "routine";
    case ResponseTier::priority: return "priority";
    case ResponseTier::emergency: return "emergency";
    case ResponseTier::major_incident: return "major_incident";
  }
  return "unknown";
}

}  // namespace breakwater
