#ifndef BREAKWATER_CLI_H
#define BREAKWATER_CLI_H

#include <iosfwd>

namespace breakwater {

[[nodiscard]] int run_cli(
    int argc, const char* const argv[], std::ostream& output, std::ostream& error);

}  // namespace breakwater

#endif

