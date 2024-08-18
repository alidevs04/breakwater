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
}  // namespace

int main() {
  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all tests passed\n";
  return EXIT_SUCCESS;
}
