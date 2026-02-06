#include "breakwater/cli.h"

#include "breakwater/hash.h"
#include "breakwater/hydraulics.h"
#include "breakwater/isolation.h"
#include "breakwater/journal.h"
#include "breakwater/network.h"
#include "breakwater/storage.h"

#include <filesystem>
#include <iomanip>
#include <iostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace breakwater {
namespace {

enum class ExitCode { success = 0, usage = 2, data = 3, io = 4, conflict = 5 };

void usage(std::ostream& output) {
  output << "Breakwater Control\n"
         << "usage:\n"
         << "  breakwater validate-assets <asset-file>\n"
         << "  breakwater plan-isolation <asset-file> <pipe-id> <evaluated-at>\n"
         << "  breakwater screen-hydraulics <asset-file> [closed-pipe,...]\n"
         << "  breakwater journal-inspect <journal-file>\n"
         << "  breakwater journal-recover <input> <output>\n"
         << "  breakwater incident-show <repository-root> <incident-id>\n"
         << "  breakwater hash <file>\n";
}

[[nodiscard]] int fail(const Error& failure, std::ostream& error) {
  error << error_code_name(failure.code) << ": " << failure.message;
  if (failure.offset != 0) error << " at " << failure.offset;
  if (!failure.context.empty()) error << " [" << failure.context << ']';
  error << '\n';
  switch (failure.code) {
    case ErrorCode::io_error:
      return static_cast<int>(ExitCode::io);
    case ErrorCode::conflict:
    case ErrorCode::duplicate_record:
      return static_cast<int>(ExitCode::conflict);
    default:
      return static_cast<int>(ExitCode::data);
  }
}

[[nodiscard]] Result<AssetNetwork> load_network(const std::filesystem::path& path) {
  auto text = read_text_file(path, NetworkLimits{}.maximum_input_bytes);
  if (!text) return text.error();
  return parse_asset_network(text.value());
}

[[nodiscard]] int validate_assets(
    const std::filesystem::path& path, std::ostream& output, std::ostream& error) {
  auto network = load_network(path);
  if (!network) return fail(network.error(), error);
  output << "valid=true\n"
         << "zones=" << network.value().zones().size() << '\n'
         << "nodes=" << network.value().junctions().size() << '\n'
         << "pipes=" << network.value().pipes().size() << '\n'
         << "valves=" << network.value().valves().size() << '\n'
         << "facilities=" << network.value().facilities().size() << '\n'
         << "sources=" << network.value().source_nodes().size() << '\n';
  return static_cast<int>(ExitCode::success);
}

[[nodiscard]] int plan_isolation(
    const std::filesystem::path& path, const std::string_view pipe_text,
    const std::string_view time_text, std::ostream& output, std::ostream& error) {
  auto network = load_network(path);
  if (!network) return fail(network.error(), error);
  auto pipe = PipeId::parse(pipe_text);
  if (!pipe) return fail(pipe.error(), error);
  auto evaluated = Timestamp::parse(time_text);
  if (!evaluated) return fail(evaluated.error(), error);
  const IsolationPlanner planner;
  auto search = planner.plan(network.value(), pipe.value(), evaluated.value());
  if (!search) return fail(search.error(), error);
  output << "target_pipe=" << pipe.value().value() << '\n'
         << "candidate_valves=" << search.value().candidate_valves_considered << '\n'
         << "combinations=" << search.value().combinations_evaluated << '\n'
         << "truncated=" << (search.value().truncated ? "true" : "false") << '\n'
         << "plans=" << search.value().plans.size() << '\n';
  for (std::size_t index = 0; index < search.value().plans.size(); ++index) {
    const IsolationPlan& plan = search.value().plans[index];
    output << "plan." << index + 1 << ".score=" << std::setprecision(15) << plan.score << '\n'
           << "plan." << index + 1 << ".demand_lps=" << plan.interrupted_demand.value() << '\n'
           << "plan." << index + 1 << ".population=" << plan.affected_population << '\n'
           << "plan." << index + 1 << ".valves=";
    for (std::size_t valve_index = 0; valve_index < plan.valves_to_close.size(); ++valve_index) {
      if (valve_index != 0) output << ',';
      output << plan.valves_to_close[valve_index].value();
    }
    output << '\n';
  }
  return static_cast<int>(ExitCode::success);
}

[[nodiscard]] Result<std::set<PipeId>> parse_closed_pipes(
    const AssetNetwork& network, const std::string_view value) {
  std::set<PipeId> result;
  if (value.empty()) return result;
  for (const std::string_view item : split_view(value, ',')) {
    auto id = PipeId::parse(item);
    if (!id) return id.error();
    if (!network.pipes().contains(id.value())) {
      return Error{ErrorCode::missing_record, "closed pipe does not exist", 0,
                   id.value().value()};
    }
    if (!result.insert(id.value()).second) {
      return Error{ErrorCode::duplicate_record, "closed pipe is repeated", 0,
                   id.value().value()};
    }
  }
  return result;
}

[[nodiscard]] int screen_hydraulics(
    const std::filesystem::path& path, const std::string_view closed,
    std::ostream& output, std::ostream& error) {
  auto network = load_network(path);
  if (!network) return fail(network.error(), error);
  auto closed_pipes = parse_closed_pipes(network.value(), closed);
  if (!closed_pipes) return fail(closed_pipes.error(), error);
  HydraulicScenario scenario;
  scenario.closed_pipes = std::move(closed_pipes).value();
  const HydraulicAnalyzer analyzer;
  auto screen = analyzer.screen(network.value(), scenario);
  if (!screen) return fail(screen.error(), error);
  std::size_t unsupplied_nodes = 0;
  std::size_t low_pressure_nodes = 0;
  for (const auto& [id, node] : screen.value().nodes) {
    static_cast<void>(id);
    unsupplied_nodes += node.supplied ? 0U : 1U;
    low_pressure_nodes += node.below_minimum ? 1U : 0U;
  }
  output << "converged=" << (screen.value().converged ? "true" : "false") << '\n'
         << "iterations=" << screen.value().iterations << '\n'
         << "total_demand_lps=" << screen.value().total_demand.value() << '\n'
         << "unsupplied_demand_lps=" << screen.value().unsupplied_demand.value() << '\n'
         << "unsupplied_nodes=" << unsupplied_nodes << '\n'
         << "low_pressure_nodes=" << low_pressure_nodes << '\n'
         << "warnings=" << screen.value().warnings.size() << '\n';
  return static_cast<int>(ExitCode::success);
}

[[nodiscard]] int inspect_journal(
    const std::filesystem::path& path, std::ostream& output, std::ostream& error) {
  auto bytes = read_binary_file(path, JournalLimits{}.maximum_journal_bytes);
  if (!bytes) return fail(bytes.error(), error);
  auto decoded = decode_journal(bytes.value());
  if (!decoded) return fail(decoded.error(), error);
  output << "events=" << decoded.value().events.size() << '\n';
  if (!decoded.value().events.empty()) {
    const auto replayed = IncidentCase::replay(decoded.value().events);
    if (!replayed) return fail(replayed.error(), error);
    output << "incident_id=" << replayed.value().snapshot().id.value() << '\n'
           << "version=" << replayed.value().snapshot().version << '\n'
           << "state=" << incident_state_name(replayed.value().snapshot().state) << '\n'
           << "updated_at=" << replayed.value().snapshot().updated_at.format() << '\n';
  }
  return static_cast<int>(ExitCode::success);
}

[[nodiscard]] int recover_journal(
    const std::filesystem::path& input, const std::filesystem::path& output_path,
    std::ostream& output, std::ostream& error) {
  auto bytes = read_binary_file(input, JournalLimits{}.maximum_journal_bytes);
  if (!bytes) return fail(bytes.error(), error);
  JournalLimits limits;
  limits.allow_truncated_tail = true;
  auto decoded = decode_journal(bytes.value(), limits);
  if (!decoded) return fail(decoded.error(), error);
  if (!decoded.value().recovered_truncated_tail) {
    error << "invalid_argument: journal has no truncated tail to recover\n";
    return static_cast<int>(ExitCode::data);
  }
  auto encoded = encode_journal(decoded.value().events);
  if (!encoded) return fail(encoded.error(), error);
  if (auto written = atomic_write_file(output_path, encoded.value()); !written) {
    return fail(written.error(), error);
  }
  output << "recovered_events=" << decoded.value().events.size() << '\n'
         << "discarded_bytes=" << decoded.value().discarded_tail_bytes << '\n';
  return static_cast<int>(ExitCode::success);
}

[[nodiscard]] int show_incident(
    const std::filesystem::path& root, const std::string_view id_text,
    std::ostream& output, std::ostream& error) {
  auto id = IncidentId::parse(id_text);
  if (!id) return fail(id.error(), error);
  const IncidentFileRepository repository(root);
  auto incident = repository.load(id.value());
  if (!incident) return fail(incident.error(), error);
  const IncidentSnapshot& snapshot = incident.value().snapshot();
  output << "incident_id=" << snapshot.id.value() << '\n'
         << "external_reference=" << snapshot.external_reference << '\n'
         << "state=" << incident_state_name(snapshot.state) << '\n'
         << "severity=" << static_cast<int>(snapshot.severity) << '\n'
         << "suspected_pipe=" << snapshot.suspected_pipe.value() << '\n'
         << "version=" << snapshot.version << '\n'
         << "reported_at=" << snapshot.reported_at.format() << '\n'
         << "updated_at=" << snapshot.updated_at.format() << '\n'
         << "evidence_count=" << snapshot.evidence_ids.size() << '\n';
  return static_cast<int>(ExitCode::success);
}

[[nodiscard]] int hash_file(
    const std::filesystem::path& path, std::ostream& output, std::ostream& error) {
  auto bytes = read_binary_file(path, 1024U * 1024U * 1024U);
  if (!bytes) return fail(bytes.error(), error);
  output << hex_digest(sha256(std::span<const std::uint8_t>(bytes.value()))) << "  "
         << path.string() << '\n';
  return static_cast<int>(ExitCode::success);
}

}  // namespace

int run_cli(
    const int argc, const char* const argv[], std::ostream& output, std::ostream& error) {
  if (argc < 2 || std::string_view(argv[1]) == "help" || std::string_view(argv[1]) == "--help" ||
      std::string_view(argv[1]) == "-h") {
    usage(output);
    return static_cast<int>(ExitCode::success);
  }
  const std::string_view command = argv[1];
  if (command == "validate-assets" && argc == 3) return validate_assets(argv[2], output, error);
  if (command == "plan-isolation" && argc == 5)
    return plan_isolation(argv[2], argv[3], argv[4], output, error);
  if (command == "screen-hydraulics" && (argc == 3 || argc == 4))
    return screen_hydraulics(argv[2], argc == 4 ? argv[3] : "", output, error);
  if (command == "journal-inspect" && argc == 3) return inspect_journal(argv[2], output, error);
  if (command == "journal-recover" && argc == 4)
    return recover_journal(argv[2], argv[3], output, error);
  if (command == "incident-show" && argc == 4)
    return show_incident(argv[2], argv[3], output, error);
  if (command == "hash" && argc == 3) return hash_file(argv[2], output, error);
  error << "unknown command or incorrect arguments\n";
  usage(error);
  return static_cast<int>(ExitCode::usage);
}

}  // namespace breakwater

