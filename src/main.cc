#include "breakwater/cli.h"

#include <iostream>

int main(const int argc, const char* const argv[]) {
  return breakwater::run_cli(argc, argv, std::cout, std::cerr);
}
