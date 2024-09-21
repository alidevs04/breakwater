#ifndef BREAKWATER_NETWORK_H
#define BREAKWATER_NETWORK_H

#include "breakwater/core.h"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace breakwater {

enum class PipeMaterial {
  ductile_iron,
  cast_iron,
  pvc,
  steel,
  concrete,
  polyethylene,
};

enum class AssetState { active, closed, abandoned, unknown };
enum class ValveKind { gate, butterfly, plug, check, control };
enum class ValvePosition { open, closed, throttled, unknown };
enum class FacilityKind { hospital, school, care_home, food_service, emergency, industrial };

struct PressureZone {
  ZoneId id;
  std::string name;
  PressureKpa minimum_service_pressure;
  PressureKpa target_pressure;
  std::size_t population{0};
};

struct Junction {
  NodeId id;
  ZoneId zone_id;
  Coordinate location;
  DemandLitresPerSecond base_demand;
  double elevation_metres{0.0};
  bool source{false};
  bool hydrant{false};
};

struct Pipe {
  PipeId id;
  NodeId from;
  NodeId to;
  PipeMaterial material{PipeMaterial::ductile_iron};
  double diameter_mm{0.0};
  DistanceMetres length;
  double roughness{0.0};
  std::int32_t installed_year{0};
  AssetState state{AssetState::active};
};

struct Valve {
  ValveId id;
  PipeId pipe_id;
  ValveKind kind{ValveKind::gate};
  ValvePosition normal_position{ValvePosition::open};
  ValvePosition current_position{ValvePosition::open};
  bool operable{true};
  bool accessible{true};
  std::uint32_t turns_to_close{0};
  Timestamp last_exercised;
};

struct CriticalFacility {
  AssetId id;
  std::string name;
  FacilityKind kind{FacilityKind::hospital};
  NodeId service_node;
  std::size_t occupants{0};
  bool backup_supply{false};
};

struct NetworkLimits {
  std::size_t maximum_input_bytes{8U * 1024U * 1024U};
  std::size_t maximum_line_bytes{16U * 1024U};
  std::size_t maximum_zones{1000};
  std::size_t maximum_nodes{200000};
  std::size_t maximum_pipes{300000};
  std::size_t maximum_valves{300000};
  std::size_t maximum_facilities{50000};
};

class AssetNetwork {
 public:
  [[nodiscard]] Result<void> add_zone(PressureZone zone);
  [[nodiscard]] Result<void> add_junction(Junction junction);
  [[nodiscard]] Result<void> add_pipe(Pipe pipe);
  [[nodiscard]] Result<void> add_valve(Valve valve);
  [[nodiscard]] Result<void> add_facility(CriticalFacility facility);
  [[nodiscard]] Result<void> finalize();

  [[nodiscard]] const std::map<ZoneId, PressureZone>& zones() const noexcept;
  [[nodiscard]] const std::map<NodeId, Junction>& junctions() const noexcept;
  [[nodiscard]] const std::map<PipeId, Pipe>& pipes() const noexcept;
  [[nodiscard]] const std::map<ValveId, Valve>& valves() const noexcept;
  [[nodiscard]] const std::map<AssetId, CriticalFacility>& facilities() const noexcept;
  [[nodiscard]] const std::vector<PipeId>& incident_pipes(const NodeId& node) const;
  [[nodiscard]] const Valve* valve_for_pipe(const PipeId& pipe) const noexcept;
  [[nodiscard]] std::vector<NodeId> source_nodes() const;
  [[nodiscard]] std::set<NodeId> reachable_from_sources(
      const std::set<PipeId>& closed_pipes = {}) const;
  [[nodiscard]] std::set<NodeId> connected_component(
      const NodeId& start, const std::set<PipeId>& closed_pipes = {}) const;
  [[nodiscard]] DemandLitresPerSecond demand_for_nodes(const std::set<NodeId>& nodes) const;
  [[nodiscard]] std::vector<CriticalFacility> facilities_for_nodes(
      const std::set<NodeId>& nodes) const;
  [[nodiscard]] bool finalized() const noexcept;

 private:
  std::map<ZoneId, PressureZone> zones_;
  std::map<NodeId, Junction> junctions_;
  std::map<PipeId, Pipe> pipes_;
  std::map<ValveId, Valve> valves_;
  std::map<AssetId, CriticalFacility> facilities_;
  std::map<NodeId, std::vector<PipeId>> adjacency_;
  std::map<PipeId, ValveId> valve_by_pipe_;
  bool finalized_{false};
};

[[nodiscard]] Result<AssetNetwork> parse_asset_network(
    std::string_view input, const NetworkLimits& limits = {});
[[nodiscard]] std::string serialize_asset_network(const AssetNetwork& network);
[[nodiscard]] std::string pipe_material_name(PipeMaterial material);
[[nodiscard]] Result<PipeMaterial> parse_pipe_material(std::string_view text);
[[nodiscard]] std::string asset_state_name(AssetState state);
[[nodiscard]] Result<AssetState> parse_asset_state(std::string_view text);
[[nodiscard]] Result<ValveKind> parse_valve_kind(std::string_view text);
[[nodiscard]] Result<ValvePosition> parse_valve_position(std::string_view text);
[[nodiscard]] Result<FacilityKind> parse_facility_kind(std::string_view text);

}  // namespace breakwater

#endif

