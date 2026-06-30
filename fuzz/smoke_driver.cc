#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

int main(const int argc, const char* const argv[]) {
  if (argc != 2) {
    std::cerr << "usage: fuzz_smoke <input>\n";
    return 2;
  }
  std::ifstream input(argv[1], std::ios::binary);
  if (!input) {
    std::cerr << "unable to open input\n";
    return 2;
  }
  const std::vector<std::uint8_t> bytes{
      std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  return LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
}
