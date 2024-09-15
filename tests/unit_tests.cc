#include "breakwater/core.h"

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

namespace {


int failures = 0;

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

template <typename T>
void expect(const breakwater::Result<T>& result, const std::string& message) {
  expect(result.has_value(), message);
}

void test_identifiers() {
  const auto valid = breakwater::IncidentId::parse("INC-2026-0042");
  expect(valid.has_value(), "valid incident identifier parses");
  expect(valid && valid.value().value() == "INC-2026-0042", "identifier retains value");
  expect(!breakwater::IncidentId::parse("bad id"), "identifier rejects spaces");
  expect(!breakwater::IncidentId::parse("-bad"), "identifier rejects leading dash");
  expect(!breakwater::IncidentId::parse(std::string(81, 'a')), "identifier enforces bound");
}

void test_timestamps() {
  const auto leap = breakwater::Timestamp::parse("2024-02-29T23:59:59Z");
  expect(leap.has_value(), "leap day timestamp parses");
  expect(leap && leap.value().format() == "2024-02-29T23:59:59Z", "timestamp round trip");
  expect(!breakwater::Timestamp::parse("2023-02-29T00:00:00Z"), "invalid leap day fails");
  expect(!breakwater::Timestamp::parse("2026-01-01 00:00:00"), "timezone is mandatory");
}

void test_numbers_and_coordinates() {
  const auto integer = breakwater::parse_integer("42", 0, 100, "turns");
  expect(integer && integer.value() == 42, "bounded integer parses");
  expect(!breakwater::parse_integer("42x", 0, 100, "turns"), "integer consumes all bytes");
  expect(!breakwater::parse_decimal("nan", 0.0, 10.0, "pressure"), "NaN rejected");
  const auto origin = breakwater::Coordinate::checked(100.0, 200.0);
  const auto other = breakwater::Coordinate::checked(103.0, 204.0);
  expect(origin && other && origin.value().distance_to(other.value()) == 5.0,
         "coordinate distance uses both dimensions");
}

void test_evidence() {
  const auto id = breakwater::EvidenceId::parse("evidence-1");
  const auto observed = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  expect(id && observed, "evidence fixtures parse");
  if (!id || !observed) {
    return;
  }
  const breakwater::EvidenceReference evidence{
      id.value(), "file:///incident/photo.jpg", std::string(64, 'a'), "image/jpeg",
      observed.value()};
  expect(evidence.validate().has_value(), "complete evidence validates");
  auto invalid = evidence;
  invalid.sha256 = "ABC";
  expect(!invalid.validate(), "malformed digest fails");
}
}  // namespace

int main() {
  test_identifiers();
  test_timestamps();
  test_numbers_and_coordinates();
  test_evidence();
  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all tests passed\n";
  return EXIT_SUCCESS;
}
