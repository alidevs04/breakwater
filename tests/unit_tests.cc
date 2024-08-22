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
}  // namespace

int main() {
  test_identifiers();
  test_timestamps();
  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all tests passed\n";
  return EXIT_SUCCESS;
}
