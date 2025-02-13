#ifndef BREAKWATER_INVENTORY_H
#define BREAKWATER_INVENTORY_H

#include "breakwater/network.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace breakwater {

enum class PartKind {
  repair_clamp,
  coupling,
  pipe_section,
  gasket,
  valve,
  disinfectant,
  sampling_kit,
};

enum class StockDisposition { available, quarantined, expired, inspection_hold };

struct PartSpecification {
  PartKind kind{PartKind::repair_clamp};
  std::optional<PipeMaterial> material;
  double minimum_diameter_mm{0.0};
  double maximum_diameter_mm{0.0};
  std::uint32_t pressure_class_kpa{0};
  std::string standard;
};

struct StockLot {
  StockId id;
  std::string sku;
  std::string yard;
  std::string bin;
  PartSpecification specification;
  std::uint64_t on_hand{0};
  std::uint64_t reserved{0};
  std::uint64_t emergency_floor{0};
  StockDisposition disposition{StockDisposition::available};
  std::optional<Timestamp> expires_at;
  std::uint64_t revision{1};
};

struct PartRequest {
  std::string line_id;
  PartSpecification required;
  std::uint64_t quantity{0};
  bool substitutions_allowed{false};
  bool emergency_override{false};
  std::vector<std::string> preferred_yards;
};

struct ReservationLine {
  std::string request_line_id;
  StockId lot_id;
  std::string sku;
  std::string yard;
  std::uint64_t quantity{0};
  bool substituted{false};
};

struct Reservation {
  std::string id;
  IncidentId incident_id;
  WorkId work_id;
  Timestamp created_at;
  std::vector<ReservationLine> lines;
  bool consumed{false};
  bool released{false};
};

struct InventoryPolicy {
  std::uint64_t maximum_request_quantity{100000};
  std::size_t maximum_request_lines{1000};
  double substitute_diameter_tolerance_mm{25.0};
  bool allow_higher_pressure_class{true};
};

class StockLedger {
 public:
  explicit StockLedger(InventoryPolicy policy = {});

  [[nodiscard]] Result<void> add_lot(StockLot lot);
  [[nodiscard]] Result<Reservation> reserve(
      std::string reservation_id, const IncidentId& incident_id, const WorkId& work_id,
      const std::vector<PartRequest>& requests, Timestamp created_at);
  [[nodiscard]] Result<void> release(std::string_view reservation_id);
  [[nodiscard]] Result<void> consume(std::string_view reservation_id);
  [[nodiscard]] Result<void> transfer(
      const StockId& lot_id, std::string destination_yard, std::string destination_bin,
      std::uint64_t quantity, const StockId& destination_lot_id);
  [[nodiscard]] Result<void> adjust(
      const StockId& lot_id, std::int64_t delta, std::string_view reason);
  [[nodiscard]] Result<void> set_disposition(
      const StockId& lot_id, StockDisposition disposition);
  [[nodiscard]] Result<void> verify_invariants() const;

  [[nodiscard]] const std::map<StockId, StockLot>& lots() const noexcept;
  [[nodiscard]] const std::map<std::string, Reservation>& reservations() const noexcept;
  [[nodiscard]] std::uint64_t available_quantity(
      const StockLot& lot, bool emergency_override = false) const noexcept;

 private:
  InventoryPolicy policy_;
  std::map<StockId, StockLot> lots_;
  std::map<std::string, Reservation> reservations_;
};

[[nodiscard]] Result<void> validate_part_specification(const PartSpecification& specification);
[[nodiscard]] bool exact_part_match(
    const PartSpecification& available, const PartSpecification& required);
[[nodiscard]] bool compatible_substitute(
    const PartSpecification& available, const PartSpecification& required,
    const InventoryPolicy& policy);
[[nodiscard]] std::string part_kind_name(PartKind kind);

}  // namespace breakwater

#endif

