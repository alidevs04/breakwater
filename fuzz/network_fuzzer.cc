#include "breakwater/network.h"

#include <cstddef>
#include <cstdint>
#include <set>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size) {
  constexpr std::size_t maximum_fuzz_input = 2U * 1024U * 1024U;
  if (size > maximum_fuzz_input) return 0;

  const auto* characters = reinterpret_cast<const char*>(data);
  breakwater::NetworkLimits limits;
  limits.maximum_input_bytes = maximum_fuzz_input;
  limits.maximum_nodes = 20000;
  limits.maximum_pipes = 30000;
  limits.maximum_valves = 30000;
  const auto parsed = breakwater::parse_asset_network(
      std::string_view(characters, size), limits);
  if (!parsed) return 0;

  const breakwater::AssetNetwork& network = parsed.value();
  const std::set<breakwater::NodeId> supplied = network.reachable_from_sources();
  static_cast<void>(network.demand_for_nodes(supplied));
  static_cast<void>(network.facilities_for_nodes(supplied));
  for (const auto& [pipe_id, pipe] : network.pipes()) {
    static_cast<void>(pipe);
    const std::set<breakwater::PipeId> closed{pipe_id};
    static_cast<void>(network.reachable_from_sources(closed));
  }

  const std::string serialized = breakwater::serialize_asset_network(network);
  static_cast<void>(breakwater::parse_asset_network(serialized, limits));
  return 0;
}
