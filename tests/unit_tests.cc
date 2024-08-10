#include "breakwater/core.h"

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

namespace {


int failures = 0;
}  // namespace

int main() {
  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all tests passed\n";
  return EXIT_SUCCESS;
}
