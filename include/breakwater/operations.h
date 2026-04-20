#ifndef BREAKWATER_OPERATIONS_H
#define BREAKWATER_OPERATIONS_H

#include "breakwater/compliance.h"
#include "breakwater/customers.h"
#include "breakwater/risk.h"

#include <optional>
#include <string>
#include <vector>

namespace breakwater {

struct BreakReport {
  IncidentId incident_id;
  PipeId suspected_pipe;
  Timestamp reported_at;
  std::string reported_by;
  std::string external_reference;
  Coordinate reported_location;
  FailureMode suspected_failure{FailureMode::unknown};
  SurfaceKind surface{SurfaceKind::roadway};
  double estimated_leak_lps{0.0};
  double defect_length_mm{0.0};
  double burial_depth_metres{1.5};
  double traffic_lanes_affected{0.0};
  bool contamination_path{false};
  bool flooding_structures{false};
  bool ground_instability{false};
  bool severe_weather{false};
  std::string description;
};

struct ResponsePlanningOptions {
  Timestamp evaluated_at;
  std::size_t isolation_plan_index{0};
  bool create_precautionary_advisory{true};
  bool mutual_aid_available{false};
  double zone_storage_hours{24.0};
};

struct InitialResponsePlan {
  BreakReport report;
  RiskAssessment risk;
  IsolationSearch isolation_search;
  IsolationPlan selected_isolation;
  HydraulicScreen hydraulic;
  ImpactSummary customer_impact;
  RepairPlan repair_plan;
  DispatchSchedule dispatch;
  std::optional<Advisory> advisory_draft;
  std::vector<WorkPackage> work_packages;
  std::vector<std::string> blockers;
  std::vector<std::string> warnings;
  std::vector<std::string> assumptions;
};

struct RestorationReadiness {
  bool ready{false};
  std::vector<std::string> blockers;
  std::vector<std::string> warnings;
  std::set<ValveId> valves_remaining_to_open;
  std::size_t low_pressure_nodes{0};
  std::size_t unsupplied_nodes{0};
};

struct HandoverItem {
  std::string category;
  std::string priority;
  std::string summary;
  std::string owner;
  std::optional<Timestamp> due_at;
};

struct ShiftHandover {
  IncidentId incident_id;
  Timestamp generated_at;
  IncidentState incident_state{IncidentState::reported};
  std::string summary;
  std::vector<HandoverItem> items;
  std::vector<std::string> evidence_ids;
};

struct AfterActionObservation {
  std::string category;
  std::string severity;
  std::string observation;
  std::string recommendation;
};

struct AfterActionReview {
  IncidentId incident_id;
  Timestamp generated_at;
  ComplianceMetrics metrics;
  std::vector<AfterActionObservation> observations;
  std::vector<std::string> strengths;
  std::vector<std::string> follow_up_actions;
};

class OperationsCoordinator {
 public:
  OperationsCoordinator(
      IsolationPolicy isolation_policy = {}, HydraulicPolicy hydraulic_policy = {},
      RepairPolicy repair_policy = {}, DispatchPolicy dispatch_policy = {},
      RiskPolicy risk_policy = {}, AdvisoryPolicy advisory_policy = {});

  [[nodiscard]] Result<InitialResponsePlan> plan_initial_response(
      const BreakReport& report, const AssetNetwork& network,
      const CustomerRegistry& customers, const std::vector<Crew>& crews,
      const ResponsePlanningOptions& options) const;
  [[nodiscard]] Result<RestorationReadiness> assess_restoration(
      const IncidentCase& incident, const AssetNetwork& network,
      const HydraulicScreen& restored_hydraulic, const Advisory* advisory,
      const ClearanceAssessment* clearance) const;
  [[nodiscard]] Result<ShiftHandover> build_handover(
      const IncidentCase& incident, const InitialResponsePlan* response,
      const Advisory* advisory, Timestamp generated_at) const;
  [[nodiscard]] Result<AfterActionReview> review(
      const CompliancePacket& packet, Timestamp generated_at) const;

 private:
  IsolationPlanner isolation_planner_;
  HydraulicAnalyzer hydraulic_analyzer_;
  RepairPlanner repair_planner_;
  DispatchPlanner dispatch_planner_;
  IncidentRiskAssessor risk_assessor_;
  AdvisoryService advisory_service_;
};

[[nodiscard]] Result<void> validate_break_report(const BreakReport& report);

}  // namespace breakwater

#endif

