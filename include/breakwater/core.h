#ifndef BREAKWATER_CORE_H
#define BREAKWATER_CORE_H

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace breakwater {

enum class ErrorCode {
  invalid_argument,
  invalid_format,
  truncated_input,
  limit_exceeded,
  duplicate_record,
  missing_record,
  relationship_error,
  conflict,
  invalid_transition,
  infeasible,
  integrity_error,
  io_error,
};

struct Error {
  ErrorCode code{ErrorCode::invalid_argument};
  std::string message;
  std::size_t offset{0};
  std::string context;

  Error() = default;
  Error(ErrorCode error_code, std::string error_message, std::size_t error_offset = 0,
        std::string error_context = {})
      : code(error_code),
        message(std::move(error_message)),
        offset(error_offset),
        context(std::move(error_context)) {}

  [[nodiscard]] bool operator==(const Error&) const = default;
};

template <typename T>
class Result {
 public:
  Result(T value) : storage_(std::move(value)) {}
  Result(Error error) : storage_(std::move(error)) {}

  [[nodiscard]] bool has_value() const noexcept {
    return std::holds_alternative<T>(storage_);
  }

  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }

  [[nodiscard]] const T& value() const& { return std::get<T>(storage_); }
  [[nodiscard]] T& value() & { return std::get<T>(storage_); }
  [[nodiscard]] T&& value() && { return std::get<T>(std::move(storage_)); }
  [[nodiscard]] const Error& error() const& { return std::get<Error>(storage_); }

 private:
  std::variant<T, Error> storage_;
};

template <>
class Result<void> {
 public:
  Result() = default;
  Result(Error error) : error_(std::move(error)) {}

  [[nodiscard]] bool has_value() const noexcept { return !error_.has_value(); }
  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }
  [[nodiscard]] const Error& error() const& { return error_.value(); }

 private:
  std::optional<Error> error_;
};

template <typename Tag>
class Identifier {
 public:
  Identifier() = default;

  [[nodiscard]] static Result<Identifier> parse(std::string_view value) {
    if (value.empty() || value.size() > 80) {
      return Error{ErrorCode::invalid_argument, "identifier length is invalid"};
    }
    if (value.front() == '-' || value.back() == '-') {
      return Error{ErrorCode::invalid_argument, "identifier cannot start or end with dash"};
    }
    for (const unsigned char character : value) {
      const bool accepted =
          (character >= 'a' && character <= 'z') ||
          (character >= 'A' && character <= 'Z') ||
          (character >= '0' && character <= '9') || character == '-' ||
          character == '_' || character == '.' || character == ':';
      if (!accepted) {
        return Error{ErrorCode::invalid_argument, "identifier contains invalid character"};
      }
    }
    return Identifier(std::string(value));
  }

  [[nodiscard]] const std::string& value() const noexcept { return value_; }
  [[nodiscard]] bool empty() const noexcept { return value_.empty(); }
  [[nodiscard]] auto operator<=>(const Identifier&) const = default;

 private:
  explicit Identifier(std::string value) : value_(std::move(value)) {}
  std::string value_;
};

struct IncidentTag;
struct AssetTag;
struct NodeTag;
struct PipeTag;
struct ValveTag;
struct ZoneTag;
struct CrewTag;
struct WorkTag;
struct StockTag;
struct AdvisoryTag;
struct SampleTag;
struct EvidenceTag;

using IncidentId = Identifier<IncidentTag>;
using AssetId = Identifier<AssetTag>;
using NodeId = Identifier<NodeTag>;
using PipeId = Identifier<PipeTag>;
using ValveId = Identifier<ValveTag>;
using ZoneId = Identifier<ZoneTag>;
using CrewId = Identifier<CrewTag>;
using WorkId = Identifier<WorkTag>;
using StockId = Identifier<StockTag>;
using AdvisoryId = Identifier<AdvisoryTag>;
using SampleId = Identifier<SampleTag>;
using EvidenceId = Identifier<EvidenceTag>;

class Timestamp {
 public:
  using rep = std::int64_t;

  constexpr Timestamp() = default;
  explicit constexpr Timestamp(rep seconds_since_epoch) : seconds_(seconds_since_epoch) {}

  [[nodiscard]] static Result<Timestamp> parse(std::string_view text);
  [[nodiscard]] std::string format() const;
  [[nodiscard]] constexpr rep seconds_since_epoch() const noexcept { return seconds_; }
  [[nodiscard]] constexpr auto operator<=>(const Timestamp&) const = default;

  [[nodiscard]] constexpr Timestamp add_seconds(rep seconds) const {
    return Timestamp(seconds_ + seconds);
  }

 private:
  rep seconds_{0};
};

template <typename Tag>
class Quantity {
 public:
  constexpr Quantity() = default;
  explicit constexpr Quantity(double value) : value_(value) {}

  [[nodiscard]] static Result<Quantity> checked(
      double value, double minimum, double maximum, std::string_view name) {
    if (!std::isfinite(value) || value < minimum || value > maximum) {
      return Error{ErrorCode::invalid_argument,
                   std::string(name) + " is outside the accepted range"};
    }
    return Quantity(value);
  }

  [[nodiscard]] constexpr double value() const noexcept { return value_; }
  [[nodiscard]] constexpr auto operator<=>(const Quantity&) const = default;

 private:
  double value_{0.0};
};

struct FlowTag;
struct PressureTag;
struct DistanceTag;
struct DemandTag;
struct TurbidityTag;
struct ChlorineTag;

using FlowLitresPerSecond = Quantity<FlowTag>;
using PressureKpa = Quantity<PressureTag>;
using DistanceMetres = Quantity<DistanceTag>;
using DemandLitresPerSecond = Quantity<DemandTag>;
using TurbidityNtu = Quantity<TurbidityTag>;
using ChlorineMgPerLitre = Quantity<ChlorineTag>;

struct Coordinate {
  double easting{0.0};
  double northing{0.0};

  [[nodiscard]] static Result<Coordinate> checked(double easting, double northing);
  [[nodiscard]] double distance_to(const Coordinate& other) const noexcept;
  [[nodiscard]] bool operator==(const Coordinate&) const = default;
};

struct EvidenceReference {
  EvidenceId id;
  std::string uri;
  std::string sha256;
  std::string media_type;
  Timestamp observed_at;

  [[nodiscard]] Result<void> validate() const;
};

[[nodiscard]] Result<std::int64_t> parse_integer(
    std::string_view text, std::int64_t minimum, std::int64_t maximum,
    std::string_view field);
[[nodiscard]] Result<double> parse_decimal(
    std::string_view text, double minimum, double maximum, std::string_view field);
[[nodiscard]] std::string trim_copy(std::string_view value);
[[nodiscard]] std::vector<std::string_view> split_view(std::string_view value, char separator);
[[nodiscard]] std::string error_code_name(ErrorCode code);

}  // namespace breakwater

#endif
