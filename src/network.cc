#include "breakwater/network.h"

#include <algorithm>
#include <deque>
#include <iomanip>
#include <sstream>

namespace breakwater {
namespace {

template <typename Key, typename Value>
Result<void> insert_unique(std::map<Key, Value>& records, Value value, std::string_view kind) {
  const auto [position, inserted] = records.emplace(value.id, std::move(value));
  if (!inserted) {
    return Error{ErrorCode::duplicate_record,
                 std::string("duplicate ") + std::string(kind) + " identifier: " +
                     position->first.value()};
  }
  return {};
}

Result<bool> parse_boolean(std::string_view value, std::string_view field) {
  if (value == "true" || value == "1") {
    return true;
  }
  if (value == "false" || value == "0") {
    return false;
  }
  return Error{ErrorCode::invalid_format, std::string(field) + " must be true or false"};
}

template <typename IdentifierType>
Result<IdentifierType> parse_id(std::string_view text, std::string_view field) {
  auto result = IdentifierType::parse(text);
  if (!result) {
    return Error{result.error().code, std::string(field) + ": " + result.error().message};
  }
  return result.value();
}

Result<void> expect_field_count(
    const std::vector<std::string_view>& fields, std::size_t expected, std::size_t line) {
  if (fields.size() != expected) {
    return Error{ErrorCode::invalid_format, "record has an unexpected field count", line};
  }
  return {};
}

Result<PressureZone> parse_zone(const std::vector<std::string_view>& fields, std::size_t line) {
  if (auto count = expect_field_count(fields, 6, line); !count) {
    return count.error();
  }
  auto id = parse_id<ZoneId>(fields[1], "zone id");
  auto minimum = parse_decimal(fields[3], 0.0, 2000.0, "minimum pressure");
  auto target = parse_decimal(fields[4], 0.0, 2000.0, "target pressure");
  auto population = parse_integer(fields[5], 0, 100000000, "population");
  if (!id) return id.error();
  if (!minimum) return minimum.error();
  if (!target) return target.error();
  if (!population) return population.error();
  const std::string name = trim_copy(fields[2]);
  if (name.empty() || name.size() > 160) {
    return Error{ErrorCode::invalid_argument, "zone name length is invalid", line};
  }
  if (target.value() < minimum.value()) {
    return Error{ErrorCode::invalid_argument, "target pressure is below minimum", line};
  }
  return PressureZone{id.value(), name, PressureKpa(minimum.value()),
                      PressureKpa(target.value()), static_cast<std::size_t>(population.value())};
}

Result<Junction> parse_junction(
    const std::vector<std::string_view>& fields, std::size_t line) {
  if (auto count = expect_field_count(fields, 10, line); !count) return count.error();
  auto id = parse_id<NodeId>(fields[1], "node id");
  auto zone = parse_id<ZoneId>(fields[2], "zone id");
  auto easting = parse_decimal(fields[3], -100000000.0, 100000000.0, "easting");
  auto northing = parse_decimal(fields[4], -100000000.0, 100000000.0, "northing");
  auto elevation = parse_decimal(fields[5], -1000.0, 10000.0, "elevation");
  auto demand = parse_decimal(fields[6], 0.0, 1000000.0, "demand");
  auto source = parse_boolean(fields[7], "source");
  auto hydrant = parse_boolean(fields[8], "hydrant");
  auto reserved = parse_integer(fields[9], 0, 0, "reserved");
  if (!id) return id.error();
  if (!zone) return zone.error();
  if (!easting) return easting.error();
  if (!northing) return northing.error();
  if (!elevation) return elevation.error();
  if (!demand) return demand.error();
  if (!source) return source.error();
  if (!hydrant) return hydrant.error();
  if (!reserved) return reserved.error();
  return Junction{id.value(), zone.value(), Coordinate{easting.value(), northing.value()},
                  DemandLitresPerSecond(demand.value()), elevation.value(), source.value(),
                  hydrant.value()};
}

Result<Pipe> parse_pipe(const std::vector<std::string_view>& fields, std::size_t line) {
  if (auto count = expect_field_count(fields, 11, line); !count) return count.error();
  auto id = parse_id<PipeId>(fields[1], "pipe id");
  auto from = parse_id<NodeId>(fields[2], "from node");
  auto to = parse_id<NodeId>(fields[3], "to node");
  auto material = parse_pipe_material(fields[4]);
  auto diameter = parse_decimal(fields[5], 10.0, 5000.0, "diameter");
  auto length = parse_decimal(fields[6], 0.01, 1000000.0, "length");
  auto roughness = parse_decimal(fields[7], 1.0, 300.0, "roughness");
  auto installed = parse_integer(fields[8], 1800, 2400, "installed year");
  auto state = parse_asset_state(fields[9]);
  auto reserved = parse_integer(fields[10], 0, 0, "reserved");
  if (!id) return id.error();
  if (!from) return from.error();
  if (!to) return to.error();
  if (!material) return material.error();
  if (!diameter) return diameter.error();
  if (!length) return length.error();
  if (!roughness) return roughness.error();
  if (!installed) return installed.error();
  if (!state) return state.error();
  if (!reserved) return reserved.error();
  if (from.value() == to.value()) {
    return Error{ErrorCode::relationship_error, "pipe endpoints must differ", line};
  }
  return Pipe{id.value(), from.value(), to.value(), material.value(), diameter.value(),
              DistanceMetres(length.value()), roughness.value(),
              static_cast<std::int32_t>(installed.value()), state.value()};
}

Result<Valve> parse_valve(const std::vector<std::string_view>& fields, std::size_t line) {
  if (auto count = expect_field_count(fields, 10, line); !count) return count.error();
  auto id = parse_id<ValveId>(fields[1], "valve id");
  auto pipe = parse_id<PipeId>(fields[2], "pipe id");
  auto kind = parse_valve_kind(fields[3]);
  auto normal = parse_valve_position(fields[4]);
  auto current = parse_valve_position(fields[5]);
  auto operable = parse_boolean(fields[6], "operable");
  auto accessible = parse_boolean(fields[7], "accessible");
  auto turns = parse_integer(fields[8], 0, 10000, "turns");
  auto exercised = Timestamp::parse(fields[9]);
  if (!id) return id.error();
  if (!pipe) return pipe.error();
  if (!kind) return kind.error();
  if (!normal) return normal.error();
  if (!current) return current.error();
  if (!operable) return operable.error();
  if (!accessible) return accessible.error();
  if (!turns) return turns.error();
  if (!exercised) return exercised.error();
  return Valve{id.value(), pipe.value(), kind.value(), normal.value(), current.value(),
               operable.value(), accessible.value(), static_cast<std::uint32_t>(turns.value()),
               exercised.value()};
}

Result<CriticalFacility> parse_facility(
    const std::vector<std::string_view>& fields, std::size_t line) {
  if (auto count = expect_field_count(fields, 7, line); !count) return count.error();
  auto id = parse_id<AssetId>(fields[1], "facility id");
  auto kind = parse_facility_kind(fields[3]);
  auto node = parse_id<NodeId>(fields[4], "service node");
  auto occupants = parse_integer(fields[5], 0, 1000000, "occupants");
  auto backup = parse_boolean(fields[6], "backup supply");
  if (!id) return id.error();
  if (!kind) return kind.error();
  if (!node) return node.error();
  if (!occupants) return occupants.error();
  if (!backup) return backup.error();
  const std::string name = trim_copy(fields[2]);
  if (name.empty() || name.size() > 200) {
    return Error{ErrorCode::invalid_argument, "facility name length is invalid", line};
  }
  return CriticalFacility{id.value(), name, kind.value(), node.value(),
                          static_cast<std::size_t>(occupants.value()), backup.value()};
}

template <typename Enum>
Result<Enum> parse_named(
    std::string_view text, std::initializer_list<std::pair<std::string_view, Enum>> values,
    std::string_view field) {
  for (const auto& [name, value] : values) {
    if (text == name) return value;
  }
  return Error{ErrorCode::invalid_argument, std::string(field) + " has an unknown value"};
}

}  // namespace

Result<void> AssetNetwork::add_zone(PressureZone zone) {
  if (finalized_) return Error{ErrorCode::conflict, "network is already finalized"};
  return insert_unique(zones_, std::move(zone), "zone");
}

Result<void> AssetNetwork::add_junction(Junction junction) {
  if (finalized_) return Error{ErrorCode::conflict, "network is already finalized"};
  return insert_unique(junctions_, std::move(junction), "junction");
}

Result<void> AssetNetwork::add_pipe(Pipe pipe) {
  if (finalized_) return Error{ErrorCode::conflict, "network is already finalized"};
  return insert_unique(pipes_, std::move(pipe), "pipe");
}

Result<void> AssetNetwork::add_valve(Valve valve) {
  if (finalized_) return Error{ErrorCode::conflict, "network is already finalized"};
  return insert_unique(valves_, std::move(valve), "valve");
}

Result<void> AssetNetwork::add_facility(CriticalFacility facility) {
  if (finalized_) return Error{ErrorCode::conflict, "network is already finalized"};
  return insert_unique(facilities_, std::move(facility), "facility");
}

Result<void> AssetNetwork::finalize() {
  if (finalized_) return {};
  if (zones_.empty() || junctions_.empty() || pipes_.empty()) {
    return Error{ErrorCode::missing_record, "network requires zones, junctions, and pipes"};
  }
  std::size_t source_count = 0;
  for (const auto& [id, junction] : junctions_) {
    if (!zones_.contains(junction.zone_id)) {
      return Error{ErrorCode::relationship_error, "junction references missing zone", 0,
                   id.value()};
    }
    source_count += junction.source ? 1U : 0U;
    adjacency_.try_emplace(id);
  }
  if (source_count == 0) {
    return Error{ErrorCode::relationship_error, "network requires at least one source node"};
  }
  for (const auto& [id, pipe] : pipes_) {
    if (!junctions_.contains(pipe.from) || !junctions_.contains(pipe.to)) {
      return Error{ErrorCode::relationship_error, "pipe references missing endpoint", 0,
                   id.value()};
    }
    adjacency_[pipe.from].push_back(id);
    adjacency_[pipe.to].push_back(id);
  }
  for (auto& [node, pipes] : adjacency_) {
    static_cast<void>(node);
    std::sort(pipes.begin(), pipes.end());
  }
  for (const auto& [id, valve] : valves_) {
    if (!pipes_.contains(valve.pipe_id)) {
      return Error{ErrorCode::relationship_error, "valve references missing pipe", 0,
                   id.value()};
    }
    if (!valve_by_pipe_.emplace(valve.pipe_id, id).second) {
      return Error{ErrorCode::relationship_error, "pipe has more than one isolation valve", 0,
                   valve.pipe_id.value()};
    }
  }
  for (const auto& [id, facility] : facilities_) {
    if (!junctions_.contains(facility.service_node)) {
      return Error{ErrorCode::relationship_error, "facility references missing service node", 0,
                   id.value()};
    }
  }
  finalized_ = true;
  return {};
}

const std::map<ZoneId, PressureZone>& AssetNetwork::zones() const noexcept { return zones_; }
const std::map<NodeId, Junction>& AssetNetwork::junctions() const noexcept { return junctions_; }
const std::map<PipeId, Pipe>& AssetNetwork::pipes() const noexcept { return pipes_; }
const std::map<ValveId, Valve>& AssetNetwork::valves() const noexcept { return valves_; }
const std::map<AssetId, CriticalFacility>& AssetNetwork::facilities() const noexcept {
  return facilities_;
}

const std::vector<PipeId>& AssetNetwork::incident_pipes(const NodeId& node) const {
  static const std::vector<PipeId> empty;
  const auto found = adjacency_.find(node);
  return found == adjacency_.end() ? empty : found->second;
}

const Valve* AssetNetwork::valve_for_pipe(const PipeId& pipe) const noexcept {
  const auto index = valve_by_pipe_.find(pipe);
  if (index == valve_by_pipe_.end()) return nullptr;
  const auto valve = valves_.find(index->second);
  return valve == valves_.end() ? nullptr : &valve->second;
}

std::vector<NodeId> AssetNetwork::source_nodes() const {
  std::vector<NodeId> result;
  for (const auto& [id, junction] : junctions_) {
    if (junction.source) result.push_back(id);
  }
  return result;
}

std::set<NodeId> AssetNetwork::reachable_from_sources(const std::set<PipeId>& closed_pipes) const {
  std::set<NodeId> reached;
  std::deque<NodeId> pending;
  for (const auto& source : source_nodes()) {
    reached.insert(source);
    pending.push_back(source);
  }
  while (!pending.empty()) {
    const NodeId current = pending.front();
    pending.pop_front();
    for (const PipeId& pipe_id : incident_pipes(current)) {
      const Pipe& pipe = pipes_.at(pipe_id);
      if (closed_pipes.contains(pipe_id) || pipe.state != AssetState::active) continue;
      const NodeId next = pipe.from == current ? pipe.to : pipe.from;
      if (reached.insert(next).second) pending.push_back(next);
    }
  }
  return reached;
}

std::set<NodeId> AssetNetwork::connected_component(
    const NodeId& start, const std::set<PipeId>& closed_pipes) const {
  if (!junctions_.contains(start)) return {};
  std::set<NodeId> reached{start};
  std::deque<NodeId> pending{start};
  while (!pending.empty()) {
    const NodeId current = pending.front();
    pending.pop_front();
    for (const PipeId& pipe_id : incident_pipes(current)) {
      const Pipe& pipe = pipes_.at(pipe_id);
      if (closed_pipes.contains(pipe_id) || pipe.state != AssetState::active) continue;
      const NodeId next = pipe.from == current ? pipe.to : pipe.from;
      if (reached.insert(next).second) pending.push_back(next);
    }
  }
  return reached;
}

DemandLitresPerSecond AssetNetwork::demand_for_nodes(const std::set<NodeId>& nodes) const {
  double total = 0.0;
  for (const NodeId& id : nodes) {
    const auto found = junctions_.find(id);
    if (found != junctions_.end()) total += found->second.base_demand.value();
  }
  return DemandLitresPerSecond(total);
}

std::vector<CriticalFacility> AssetNetwork::facilities_for_nodes(
    const std::set<NodeId>& nodes) const {
  std::vector<CriticalFacility> result;
  for (const auto& [id, facility] : facilities_) {
    static_cast<void>(id);
    if (nodes.contains(facility.service_node)) result.push_back(facility);
  }
  return result;
}

bool AssetNetwork::finalized() const noexcept { return finalized_; }

Result<AssetNetwork> parse_asset_network(
    const std::string_view input, const NetworkLimits& limits) {
  if (input.size() > limits.maximum_input_bytes) {
    return Error{ErrorCode::limit_exceeded, "asset input exceeds byte limit"};
  }
  AssetNetwork network;
  bool header_seen = false;
  std::size_t line_number = 0;
  std::size_t begin = 0;
  while (begin <= input.size()) {
    ++line_number;
    std::size_t end = input.find('\n', begin);
    if (end == std::string_view::npos) end = input.size();
    std::string_view line = input.substr(begin, end - begin);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.size() > limits.maximum_line_bytes) {
      return Error{ErrorCode::limit_exceeded, "asset line exceeds byte limit", line_number};
    }
    if (!line.empty() && line.front() != '#') {
      if (!header_seen) {
        if (line != "BREAKWATER-ASSETS|1") {
          return Error{ErrorCode::invalid_format, "missing asset format header", line_number};
        }
        header_seen = true;
      } else {
        const auto fields = split_view(line, '|');
        Result<void> added;
        if (fields[0] == "ZONE") {
          if (network.zones().size() >= limits.maximum_zones)
            return Error{ErrorCode::limit_exceeded, "zone count exceeds limit", line_number};
          auto record = parse_zone(fields, line_number);
          if (!record) return record.error();
          added = network.add_zone(std::move(record).value());
        } else if (fields[0] == "NODE") {
          if (network.junctions().size() >= limits.maximum_nodes)
            return Error{ErrorCode::limit_exceeded, "node count exceeds limit", line_number};
          auto record = parse_junction(fields, line_number);
          if (!record) return record.error();
          added = network.add_junction(std::move(record).value());
        } else if (fields[0] == "PIPE") {
          if (network.pipes().size() >= limits.maximum_pipes)
            return Error{ErrorCode::limit_exceeded, "pipe count exceeds limit", line_number};
          auto record = parse_pipe(fields, line_number);
          if (!record) return record.error();
          added = network.add_pipe(std::move(record).value());
        } else if (fields[0] == "VALVE") {
          if (network.valves().size() >= limits.maximum_valves)
            return Error{ErrorCode::limit_exceeded, "valve count exceeds limit", line_number};
          auto record = parse_valve(fields, line_number);
          if (!record) return record.error();
          added = network.add_valve(std::move(record).value());
        } else if (fields[0] == "FACILITY") {
          if (network.facilities().size() >= limits.maximum_facilities)
            return Error{ErrorCode::limit_exceeded, "facility count exceeds limit", line_number};
          auto record = parse_facility(fields, line_number);
          if (!record) return record.error();
          added = network.add_facility(std::move(record).value());
        } else {
          return Error{ErrorCode::invalid_format, "unknown asset record type", line_number};
        }
        if (!added) return added.error();
      }
    }
    if (end == input.size()) break;
    begin = end + 1;
  }
  if (!header_seen) return Error{ErrorCode::invalid_format, "asset input is empty"};
  if (auto finalized = network.finalize(); !finalized) return finalized.error();
  return network;
}

std::string serialize_asset_network(const AssetNetwork& network) {
  std::ostringstream output;
  output << std::setprecision(15) << "BREAKWATER-ASSETS|1\n";
  for (const auto& [id, zone] : network.zones()) {
    output << "ZONE|" << id.value() << '|' << zone.name << '|'
           << zone.minimum_service_pressure.value() << '|' << zone.target_pressure.value()
           << '|' << zone.population << '\n';
  }
  for (const auto& [id, node] : network.junctions()) {
    output << "NODE|" << id.value() << '|' << node.zone_id.value() << '|'
           << node.location.easting << '|' << node.location.northing << '|'
           << node.elevation_metres << '|' << node.base_demand.value() << '|'
           << (node.source ? "true" : "false") << '|'
           << (node.hydrant ? "true" : "false") << "|0\n";
  }
  for (const auto& [id, pipe] : network.pipes()) {
    output << "PIPE|" << id.value() << '|' << pipe.from.value() << '|' << pipe.to.value()
           << '|' << pipe_material_name(pipe.material) << '|' << pipe.diameter_mm << '|'
           << pipe.length.value() << '|' << pipe.roughness << '|' << pipe.installed_year
           << '|' << asset_state_name(pipe.state) << "|0\n";
  }
  for (const auto& [id, valve] : network.valves()) {
    output << "VALVE|" << id.value() << '|' << valve.pipe_id.value() << "|gate|open|";
    switch (valve.current_position) {
      case ValvePosition::open: output << "open"; break;
      case ValvePosition::closed: output << "closed"; break;
      case ValvePosition::throttled: output << "throttled"; break;
      case ValvePosition::unknown: output << "unknown"; break;
    }
    output << '|' << (valve.operable ? "true" : "false") << '|'
           << (valve.accessible ? "true" : "false") << '|' << valve.turns_to_close << '|'
           << valve.last_exercised.format() << '\n';
  }
  return output.str();
}

std::string pipe_material_name(const PipeMaterial material) {
  switch (material) {
    case PipeMaterial::ductile_iron: return "ductile_iron";
    case PipeMaterial::cast_iron: return "cast_iron";
    case PipeMaterial::pvc: return "pvc";
    case PipeMaterial::steel: return "steel";
    case PipeMaterial::concrete: return "concrete";
    case PipeMaterial::polyethylene: return "polyethylene";
  }
  return "unknown";
}

Result<PipeMaterial> parse_pipe_material(const std::string_view text) {
  return parse_named<PipeMaterial>(text,
      {{"ductile_iron", PipeMaterial::ductile_iron}, {"cast_iron", PipeMaterial::cast_iron},
       {"pvc", PipeMaterial::pvc}, {"steel", PipeMaterial::steel},
       {"concrete", PipeMaterial::concrete}, {"polyethylene", PipeMaterial::polyethylene}},
      "pipe material");
}

std::string asset_state_name(const AssetState state) {
  switch (state) {
    case AssetState::active: return "active";
    case AssetState::closed: return "closed";
    case AssetState::abandoned: return "abandoned";
    case AssetState::unknown: return "unknown";
  }
  return "unknown";
}

Result<AssetState> parse_asset_state(const std::string_view text) {
  return parse_named<AssetState>(text,
      {{"active", AssetState::active}, {"closed", AssetState::closed},
       {"abandoned", AssetState::abandoned}, {"unknown", AssetState::unknown}}, "asset state");
}

Result<ValveKind> parse_valve_kind(const std::string_view text) {
  return parse_named<ValveKind>(text,
      {{"gate", ValveKind::gate}, {"butterfly", ValveKind::butterfly},
       {"plug", ValveKind::plug}, {"check", ValveKind::check},
       {"control", ValveKind::control}}, "valve kind");
}

Result<ValvePosition> parse_valve_position(const std::string_view text) {
  return parse_named<ValvePosition>(text,
      {{"open", ValvePosition::open}, {"closed", ValvePosition::closed},
       {"throttled", ValvePosition::throttled}, {"unknown", ValvePosition::unknown}},
      "valve position");
}

Result<FacilityKind> parse_facility_kind(const std::string_view text) {
  return parse_named<FacilityKind>(text,
      {{"hospital", FacilityKind::hospital}, {"school", FacilityKind::school},
       {"care_home", FacilityKind::care_home}, {"food_service", FacilityKind::food_service},
       {"emergency", FacilityKind::emergency}, {"industrial", FacilityKind::industrial}},
      "facility kind");
}

}  // namespace breakwater

