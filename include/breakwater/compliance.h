#ifndef BREAKWATER_COMPLIANCE_H
#define BREAKWATER_COMPLIANCE_H

#include "breakwater/advisory.h"
#include "breakwater/dispatch.h"
#include "breakwater/hash.h"
#include "breakwater/incident.h"
#include "breakwater/inventory.h"
#include "breakwater/repair.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace breakwater {

enum class ComplianceFindingLevel { information, warning, exception };

struct ComplianceFinding {
  std::string code;
  ComplianceFindingLevel level{ComplianceFindingLevel::information};
  std::string message;
  std::string related_reference;
};

struct ChronologyEntry {
  std::uint64_t sequence{0};
  Timestamp occurred_at;
  std::string event_type;
  std::string actor;
  std::string summary;
};

struct EvidenceManifestEntry {
  std::string id;
  std::string category;
  std::string source_event;
};

struct ComplianceMetrics {
  double minutes_to_verification{0.0};
  double minutes_to_isolation{0.0};
  double repair_duration_minutes{0.0};
  double outage_duration_minutes{0.0};
  double total_crew_travel_minutes{0.0};
  std::size_t affected_population{0};
  std::size_t affected_facilities{0};
  std::size_t samples_assessed{0};
  std::size_t event_count{0};
};

struct CompliancePacket {
  std::string schema{"breakwater-compliance-v1"};
  IncidentId incident_id;
  Timestamp generated_at;
  std::string generated_by;
  IncidentState incident_state{IncidentState::reported};
  std::vector<ChronologyEntry> chronology;
  std::vector<EvidenceManifestEntry> evidence;
  std::vector<ComplianceFinding> findings;
  ComplianceMetrics metrics;
  std::map<std::string, std::string> declarations;
  std::string canonical_json;
  std::string sha256;
};

struct ComplianceInputs {
  const IncidentCase* incident{nullptr};
  const Advisory* advisory{nullptr};
  const SamplingRegistry* sampling{nullptr};
  const DispatchSchedule* dispatch{nullptr};
  const StockLedger* inventory{nullptr};
  const PermitRegistry* permits{nullptr};
  std::size_t affected_population{0};
  std::size_t affected_facilities{0};
};

struct CompliancePolicy {
  bool require_closed_incident{false};
  bool require_lifted_advisory{true};
  bool require_consumed_repair_materials{true};
  bool require_evidence_manifest{true};
  std::size_t maximum_findings{1000};
};

class ComplianceBuilder {
 public:
  explicit ComplianceBuilder(CompliancePolicy policy = {});
  [[nodiscard]] Result<CompliancePacket> build(
      const ComplianceInputs& inputs, Timestamp generated_at,
      std::string generated_by) const;

 private:
  CompliancePolicy policy_;
};

[[nodiscard]] std::string render_compliance_json(const CompliancePacket& packet);
[[nodiscard]] Result<void> verify_compliance_packet(const CompliancePacket& packet);
[[nodiscard]] std::string compliance_finding_level_name(ComplianceFindingLevel level);

}  // namespace breakwater

#endif

