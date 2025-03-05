#include "breakwater/inventory.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <tuple>

namespace breakwater {
namespace {

struct LotCandidate {
  StockId id;
  bool substituted{false};
  std::size_t yard_rank{0};
  double diameter_excess{0.0};
  std::uint32_t pressure_excess{0};
  std::int64_t expiry_rank{std::numeric_limits<std::int64_t>::max()};
};

[[nodiscard]] bool valid_text(std::string_view text, std::size_t maximum) {
  return !text.empty() && text.size() <= maximum &&
         text.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] std::size_t yard_preference(
    const std::vector<std::string>& preferred, const std::string& yard) {
  const auto found = std::find(preferred.begin(), preferred.end(), yard);
  return found == preferred.end()
             ? preferred.size() + 1
             : static_cast<std::size_t>(std::distance(preferred.begin(), found));
}

[[nodiscard]] bool lot_usable_at(const StockLot& lot, const Timestamp now) {
  return lot.disposition == StockDisposition::available &&
         (!lot.expires_at.has_value() || lot.expires_at.value() > now);
}

[[nodiscard]] std::vector<LotCandidate> candidates_for(
    const std::map<StockId, StockLot>& lots, const PartRequest& request,
    const InventoryPolicy& policy, const Timestamp created_at) {
  std::vector<LotCandidate> candidates;
  for (const auto& [id, lot] : lots) {
    if (!lot_usable_at(lot, created_at)) continue;
    const bool exact = exact_part_match(lot.specification, request.required);
    const bool substitute = request.substitutions_allowed &&
                            compatible_substitute(lot.specification, request.required, policy);
    if (!exact && !substitute) continue;
    const double available_midpoint =
        (lot.specification.minimum_diameter_mm + lot.specification.maximum_diameter_mm) / 2.0;
    const double required_midpoint =
        (request.required.minimum_diameter_mm + request.required.maximum_diameter_mm) / 2.0;
    const std::uint32_t pressure_excess =
        lot.specification.pressure_class_kpa >= request.required.pressure_class_kpa
            ? lot.specification.pressure_class_kpa - request.required.pressure_class_kpa
            : 0;
    candidates.push_back(LotCandidate{
        id, !exact, yard_preference(request.preferred_yards, lot.yard),
        std::abs(available_midpoint - required_midpoint), pressure_excess,
        lot.expires_at.has_value() ? lot.expires_at->seconds_since_epoch()
                                   : std::numeric_limits<std::int64_t>::max()});
  }
  std::sort(candidates.begin(), candidates.end(), [](const LotCandidate& left,
                                                      const LotCandidate& right) {
    return std::tie(left.substituted, left.yard_rank, left.expiry_rank,
                    left.diameter_excess, left.pressure_excess, left.id) <
           std::tie(right.substituted, right.yard_rank, right.expiry_rank,
                    right.diameter_excess, right.pressure_excess, right.id);
  });
  return candidates;
}

}  // namespace

Result<void> validate_part_specification(const PartSpecification& specification) {
  if (!std::isfinite(specification.minimum_diameter_mm) ||
      !std::isfinite(specification.maximum_diameter_mm) ||
      specification.minimum_diameter_mm < 0.0 ||
      specification.maximum_diameter_mm < specification.minimum_diameter_mm ||
      specification.maximum_diameter_mm > 10000.0) {
    return Error{ErrorCode::invalid_argument, "part diameter range is invalid"};
  }
  if (specification.pressure_class_kpa == 0 || specification.pressure_class_kpa > 100000) {
    return Error{ErrorCode::invalid_argument, "part pressure class is invalid"};
  }
  if (!valid_text(specification.standard, 120)) {
    return Error{ErrorCode::invalid_argument, "part standard is invalid"};
  }
  if ((specification.kind == PartKind::repair_clamp ||
       specification.kind == PartKind::coupling ||
       specification.kind == PartKind::pipe_section ||
       specification.kind == PartKind::gasket || specification.kind == PartKind::valve) &&
      specification.maximum_diameter_mm <= 0.0) {
    return Error{ErrorCode::invalid_argument, "mechanical part requires a diameter"};
  }
  return {};
}

bool exact_part_match(
    const PartSpecification& available, const PartSpecification& required) {
  return available.kind == required.kind && available.material == required.material &&
         available.minimum_diameter_mm == required.minimum_diameter_mm &&
         available.maximum_diameter_mm == required.maximum_diameter_mm &&
         available.pressure_class_kpa == required.pressure_class_kpa &&
         available.standard == required.standard;
}

bool compatible_substitute(
    const PartSpecification& available, const PartSpecification& required,
    const InventoryPolicy& policy) {
  if (available.kind != required.kind || available.standard != required.standard) return false;
  if (required.material.has_value() && available.material.has_value() &&
      available.material != required.material) {
    if (required.kind == PartKind::pipe_section || required.kind == PartKind::gasket) return false;
  }
  if (available.minimum_diameter_mm >
          required.minimum_diameter_mm + policy.substitute_diameter_tolerance_mm ||
      available.maximum_diameter_mm <
          required.maximum_diameter_mm - policy.substitute_diameter_tolerance_mm) {
    return false;
  }
  if (available.pressure_class_kpa < required.pressure_class_kpa) return false;
  if (!policy.allow_higher_pressure_class &&
      available.pressure_class_kpa != required.pressure_class_kpa) {
    return false;
  }
  return true;
}

StockLedger::StockLedger(InventoryPolicy policy) : policy_(std::move(policy)) {}

Result<void> StockLedger::add_lot(StockLot lot) {
  if (lot.id.empty()) return Error{ErrorCode::invalid_argument, "stock lot id is required"};
  if (!valid_text(lot.sku, 100) || !valid_text(lot.yard, 100) || !valid_text(lot.bin, 100)) {
    return Error{ErrorCode::invalid_argument, "stock location text is invalid"};
  }
  if (auto valid = validate_part_specification(lot.specification); !valid) return valid.error();
  if (lot.reserved > lot.on_hand || lot.emergency_floor > lot.on_hand || lot.revision == 0) {
    return Error{ErrorCode::invalid_argument, "stock quantities or revision are invalid"};
  }
  if (!lots_.emplace(lot.id, std::move(lot)).second) {
    return Error{ErrorCode::duplicate_record, "stock lot identifier is duplicated"};
  }
  return {};
}

std::uint64_t StockLedger::available_quantity(
    const StockLot& lot, const bool emergency_override) const noexcept {
  if (lot.disposition != StockDisposition::available || lot.reserved > lot.on_hand) return 0;
  const std::uint64_t unreserved = lot.on_hand - lot.reserved;
  if (emergency_override) return unreserved;
  return unreserved > lot.emergency_floor ? unreserved - lot.emergency_floor : 0;
}

Result<Reservation> StockLedger::reserve(
    std::string reservation_id, const IncidentId& incident_id, const WorkId& work_id,
    const std::vector<PartRequest>& requests, const Timestamp created_at) {
  if (!valid_text(reservation_id, 120) || incident_id.empty() || work_id.empty()) {
    return Error{ErrorCode::invalid_argument, "reservation identifiers are invalid"};
  }
  if (requests.empty() || requests.size() > policy_.maximum_request_lines) {
    return Error{ErrorCode::invalid_argument, "reservation line count is outside range"};
  }
  if (reservations_.contains(reservation_id)) {
    return Error{ErrorCode::duplicate_record, "reservation identifier is duplicated"};
  }
  std::set<std::string> line_ids;
  for (const PartRequest& request : requests) {
    if (!valid_text(request.line_id, 100) || !line_ids.insert(request.line_id).second) {
      return Error{ErrorCode::duplicate_record, "request line identifier is invalid or duplicated"};
    }
    if (request.quantity == 0 || request.quantity > policy_.maximum_request_quantity) {
      return Error{ErrorCode::invalid_argument, "request quantity is outside range"};
    }
    if (auto valid = validate_part_specification(request.required); !valid) return valid.error();
  }

  std::map<StockId, StockLot> proposed = lots_;
  Reservation reservation;
  reservation.id = std::move(reservation_id);
  reservation.incident_id = incident_id;
  reservation.work_id = work_id;
  reservation.created_at = created_at;
  for (const PartRequest& request : requests) {
    std::uint64_t remaining = request.quantity;
    const auto candidates = candidates_for(proposed, request, policy_, created_at);
    for (const LotCandidate& candidate : candidates) {
      StockLot& lot = proposed.at(candidate.id);
      const std::uint64_t available = available_quantity(lot, request.emergency_override);
      if (available == 0) continue;
      const std::uint64_t quantity = std::min(available, remaining);
      if (std::numeric_limits<std::uint64_t>::max() - lot.reserved < quantity) {
        return Error{ErrorCode::limit_exceeded, "reserved quantity would overflow"};
      }
      lot.reserved += quantity;
      ++lot.revision;
      reservation.lines.push_back(ReservationLine{
          request.line_id, lot.id, lot.sku, lot.yard, quantity, candidate.substituted});
      remaining -= quantity;
      if (remaining == 0) break;
    }
    if (remaining != 0) {
      return Error{ErrorCode::infeasible, "insufficient compatible stock for request line", 0,
                   request.line_id};
    }
  }
  lots_ = std::move(proposed);
  reservations_.emplace(reservation.id, reservation);
  return reservation;
}

Result<void> StockLedger::release(const std::string_view reservation_id) {
  const auto found = reservations_.find(std::string(reservation_id));
  if (found == reservations_.end()) {
    return Error{ErrorCode::missing_record, "reservation does not exist"};
  }
  Reservation& reservation = found->second;
  if (reservation.consumed || reservation.released) {
    return Error{ErrorCode::invalid_transition, "reservation cannot be released in current state"};
  }
  for (const ReservationLine& line : reservation.lines) {
    StockLot& lot = lots_.at(line.lot_id);
    if (lot.reserved < line.quantity) {
      return Error{ErrorCode::integrity_error, "reservation exceeds lot reserved quantity"};
    }
    lot.reserved -= line.quantity;
    ++lot.revision;
  }
  reservation.released = true;
  return verify_invariants();
}

Result<void> StockLedger::consume(const std::string_view reservation_id) {
  const auto found = reservations_.find(std::string(reservation_id));
  if (found == reservations_.end()) {
    return Error{ErrorCode::missing_record, "reservation does not exist"};
  }
  Reservation& reservation = found->second;
  if (reservation.consumed || reservation.released) {
    return Error{ErrorCode::invalid_transition, "reservation cannot be consumed in current state"};
  }
  for (const ReservationLine& line : reservation.lines) {
    StockLot& lot = lots_.at(line.lot_id);
    if (lot.reserved < line.quantity || lot.on_hand < line.quantity) {
      return Error{ErrorCode::integrity_error, "reservation exceeds lot stock quantity"};
    }
    lot.reserved -= line.quantity;
    lot.on_hand -= line.quantity;
    if (lot.emergency_floor > lot.on_hand) lot.emergency_floor = lot.on_hand;
    ++lot.revision;
  }
  reservation.consumed = true;
  return verify_invariants();
}

Result<void> StockLedger::transfer(
    const StockId& lot_id, std::string destination_yard, std::string destination_bin,
    const std::uint64_t quantity, const StockId& destination_lot_id) {
  const auto source = lots_.find(lot_id);
  if (source == lots_.end()) return Error{ErrorCode::missing_record, "source lot does not exist"};
  if (destination_lot_id.empty() || lots_.contains(destination_lot_id)) {
    return Error{ErrorCode::duplicate_record, "destination lot id is invalid or already exists"};
  }
  if (!valid_text(destination_yard, 100) || !valid_text(destination_bin, 100) || quantity == 0) {
    return Error{ErrorCode::invalid_argument, "transfer destination or quantity is invalid"};
  }
  if (available_quantity(source->second, true) < quantity) {
    return Error{ErrorCode::infeasible, "transfer exceeds unreserved stock"};
  }
  StockLot destination = source->second;
  destination.id = destination_lot_id;
  destination.yard = std::move(destination_yard);
  destination.bin = std::move(destination_bin);
  destination.on_hand = quantity;
  destination.reserved = 0;
  destination.emergency_floor = 0;
  destination.revision = 1;
  source->second.on_hand -= quantity;
  if (source->second.emergency_floor > source->second.on_hand) {
    source->second.emergency_floor = source->second.on_hand;
  }
  ++source->second.revision;
  lots_.emplace(destination.id, std::move(destination));
  return verify_invariants();
}

Result<void> StockLedger::adjust(
    const StockId& lot_id, const std::int64_t delta, const std::string_view reason) {
  const auto found = lots_.find(lot_id);
  if (found == lots_.end()) return Error{ErrorCode::missing_record, "stock lot does not exist"};
  if (!valid_text(reason, 240) || delta == 0) {
    return Error{ErrorCode::invalid_argument, "adjustment reason or quantity is invalid"};
  }
  StockLot& lot = found->second;
  if (delta < 0) {
    const std::uint64_t decrease = static_cast<std::uint64_t>(-(delta + 1)) + 1;
    if (decrease > lot.on_hand - lot.reserved) {
      return Error{ErrorCode::infeasible, "negative adjustment would consume reserved stock"};
    }
    lot.on_hand -= decrease;
  } else {
    const std::uint64_t increase = static_cast<std::uint64_t>(delta);
    lot.on_hand += increase;
    if (lot.on_hand < increase) {
      return Error{ErrorCode::limit_exceeded, "positive adjustment would overflow"};
    }
  }
  if (lot.emergency_floor > lot.on_hand) lot.emergency_floor = lot.on_hand;
  ++lot.revision;
  return verify_invariants();
}

Result<void> StockLedger::set_disposition(
    const StockId& lot_id, const StockDisposition disposition) {
  const auto found = lots_.find(lot_id);
  if (found == lots_.end()) return Error{ErrorCode::missing_record, "stock lot does not exist"};
  if (found->second.reserved != 0 && disposition != StockDisposition::available) {
    return Error{ErrorCode::conflict, "reserved lot cannot be placed on hold"};
  }
  found->second.disposition = disposition;
  ++found->second.revision;
  return {};
}

Result<void> StockLedger::verify_invariants() const {
  std::map<StockId, std::uint64_t> active_reserved;
  for (const auto& [id, reservation] : reservations_) {
    static_cast<void>(id);
    if (reservation.consumed || reservation.released) continue;
    for (const ReservationLine& line : reservation.lines) {
      if (!lots_.contains(line.lot_id)) {
        return Error{ErrorCode::integrity_error, "reservation references missing stock lot"};
      }
      if (std::numeric_limits<std::uint64_t>::max() - active_reserved[line.lot_id] <
          line.quantity) {
        return Error{ErrorCode::integrity_error, "reservation total overflows"};
      }
      active_reserved[line.lot_id] += line.quantity;
    }
  }
  for (const auto& [id, lot] : lots_) {
    if (lot.reserved > lot.on_hand || lot.emergency_floor > lot.on_hand ||
        active_reserved[id] != lot.reserved) {
      return Error{ErrorCode::integrity_error, "stock lot invariant failed", 0, id.value()};
    }
  }
  return {};
}

const std::map<StockId, StockLot>& StockLedger::lots() const noexcept { return lots_; }
const std::map<std::string, Reservation>& StockLedger::reservations() const noexcept {
  return reservations_;
}

std::string part_kind_name(const PartKind kind) {
  switch (kind) {
    case PartKind::repair_clamp: return "repair_clamp";
    case PartKind::coupling: return "coupling";
    case PartKind::pipe_section: return "pipe_section";
    case PartKind::gasket: return "gasket";
    case PartKind::valve: return "valve";
    case PartKind::disinfectant: return "disinfectant";
    case PartKind::sampling_kit: return "sampling_kit";
  }
  return "unknown";
}

}  // namespace breakwater

