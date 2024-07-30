#include "breakwater/core.h"

#include <array>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace breakwater {
namespace {

[[nodiscard]] bool is_leap_year(const int year) noexcept {
  return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

[[nodiscard]] int days_in_month(const int year, const int month) noexcept {
  constexpr std::array<int, 12> days{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month == 2 && is_leap_year(year)) {
    return 29;
  }
  if (month < 1 || month > 12) {
    return 0;
  }
  return days[static_cast<std::size_t>(month - 1)];
}

[[nodiscard]] std::int64_t days_from_civil(int year, unsigned month, unsigned day) noexcept {
  year -= month <= 2U ? 1 : 0;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned year_of_era = static_cast<unsigned>(year - era * 400);
  const int adjusted_month = static_cast<int>(month) + (month > 2U ? -3 : 9);
  const unsigned day_of_year =
      (153U * static_cast<unsigned>(adjusted_month) + 2U) / 5U + day - 1U;
  const unsigned day_of_era =
      year_of_era * 365U + year_of_era / 4U - year_of_era / 100U + day_of_year;
  return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(day_of_era) -
         719468;
}

[[nodiscard]] bool read_fixed_integer(
    std::string_view text, std::size_t offset, std::size_t width, int& output) {
  if (offset + width > text.size()) {
    return false;
  }
  const char* first = text.data() + offset;
  const char* last = first + width;
  const auto converted = std::from_chars(first, last, output);
  return converted.ec == std::errc{} && converted.ptr == last;
}

}  // namespace

Result<Timestamp> Timestamp::parse(const std::string_view text) {
  if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
      text[13] != ':' || text[16] != ':' || text[19] != 'Z') {
    return Error{ErrorCode::invalid_format, "timestamp must use YYYY-MM-DDTHH:MM:SSZ"};
  }
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (!read_fixed_integer(text, 0, 4, year) || !read_fixed_integer(text, 5, 2, month) ||
      !read_fixed_integer(text, 8, 2, day) || !read_fixed_integer(text, 11, 2, hour) ||
      !read_fixed_integer(text, 14, 2, minute) ||
      !read_fixed_integer(text, 17, 2, second)) {
    return Error{ErrorCode::invalid_format, "timestamp contains a non-numeric component"};
  }
  if (year < 1970 || year > 2400 || month < 1 || month > 12 || day < 1 ||
      day > days_in_month(year, month) || hour < 0 || hour > 23 || minute < 0 ||
      minute > 59 || second < 0 || second > 59) {
    return Error{ErrorCode::invalid_argument, "timestamp component is outside its range"};
  }
  const std::int64_t days =
      days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
  const std::int64_t seconds = days * 86400 + hour * 3600 + minute * 60 + second;
  return Timestamp(seconds);
}

std::string Timestamp::format() const {
  const std::time_t raw = static_cast<std::time_t>(seconds_);
  std::tm value{};
#if defined(_WIN32)
  gmtime_s(&value, &raw);
#else
  gmtime_r(&raw, &value);
#endif
  std::ostringstream stream;
  stream << std::put_time(&value, "%Y-%m-%dT%H:%M:%SZ");
  return stream.str();
}

Result<Coordinate> Coordinate::checked(const double easting, const double northing) {
  constexpr double coordinate_limit = 100000000.0;
  if (!std::isfinite(easting) || !std::isfinite(northing) ||
      std::abs(easting) > coordinate_limit || std::abs(northing) > coordinate_limit) {
    return Error{ErrorCode::invalid_argument, "coordinate is not finite or exceeds limits"};
  }
  return Coordinate{easting, northing};
}

double Coordinate::distance_to(const Coordinate& other) const noexcept {
  return std::hypot(other.easting - easting, other.northing - northing);
}

Result<void> EvidenceReference::validate() const {
  if (id.empty()) {
    return Error{ErrorCode::invalid_argument, "evidence identifier is required"};
  }
  if (uri.empty() || uri.size() > 2048) {
    return Error{ErrorCode::invalid_argument, "evidence URI length is invalid"};
  }
  if (media_type.empty() || media_type.size() > 120) {
    return Error{ErrorCode::invalid_argument, "evidence media type length is invalid"};
  }
  if (sha256.size() != 64U || !std::all_of(sha256.begin(), sha256.end(), [](const char value) {
        return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
      })) {
    return Error{ErrorCode::invalid_argument, "evidence SHA-256 must be lowercase hexadecimal"};
  }
  return {};
}

Result<std::int64_t> parse_integer(
    const std::string_view text, const std::int64_t minimum, const std::int64_t maximum,
    const std::string_view field) {
  std::int64_t value = 0;
  const auto converted = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || converted.ec != std::errc{} ||
      converted.ptr != text.data() + text.size()) {
    return Error{ErrorCode::invalid_format, std::string(field) + " must be an integer"};
  }
  if (value < minimum || value > maximum) {
    return Error{ErrorCode::invalid_argument, std::string(field) + " is outside its range"};
  }
  return value;
}

Result<double> parse_decimal(
    const std::string_view text, const double minimum, const double maximum,
    const std::string_view field) {
  if (text.empty() || text.size() > 80) {
    return Error{ErrorCode::invalid_format, std::string(field) + " must be a decimal"};
  }
  std::string owned(text);
  char* end = nullptr;
  errno = 0;
  const double value = std::strtod(owned.c_str(), &end);
  if (errno == ERANGE || end != owned.c_str() + owned.size() || !std::isfinite(value)) {
    return Error{ErrorCode::invalid_format, std::string(field) + " must be a finite decimal"};
  }
  if (value < minimum || value > maximum) {
    return Error{ErrorCode::invalid_argument, std::string(field) + " is outside its range"};
  }
  return value;
}

std::string trim_copy(const std::string_view value) {
  const auto begin = value.find_first_not_of(" \t\r\n");
  if (begin == std::string_view::npos) {
    return {};
  }
  const auto end = value.find_last_not_of(" \t\r\n");
  return std::string(value.substr(begin, end - begin + 1));
}

std::vector<std::string_view> split_view(const std::string_view value, const char separator) {
  std::vector<std::string_view> items;
  std::size_t begin = 0;
  while (begin <= value.size()) {
    const std::size_t end = value.find(separator, begin);
    if (end == std::string_view::npos) {
      items.push_back(value.substr(begin));
      break;
    }
    items.push_back(value.substr(begin, end - begin));
    begin = end + 1;
  }
  return items;
}

std::string error_code_name(const ErrorCode code) {
  switch (code) {
    case ErrorCode::invalid_argument:
      return "invalid_argument";
    case ErrorCode::invalid_format:
      return "invalid_format";
    case ErrorCode::truncated_input:
      return "truncated_input";
    case ErrorCode::limit_exceeded:
      return "limit_exceeded";
    case ErrorCode::duplicate_record:
      return "duplicate_record";
    case ErrorCode::missing_record:
      return "missing_record";
    case ErrorCode::relationship_error:
      return "relationship_error";
    case ErrorCode::conflict:
      return "conflict";
    case ErrorCode::invalid_transition:
      return "invalid_transition";
    case ErrorCode::infeasible:
      return "infeasible";
    case ErrorCode::integrity_error:
      return "integrity_error";
    case ErrorCode::io_error:
      return "io_error";
  }
  return "unknown";
}

}  // namespace breakwater

