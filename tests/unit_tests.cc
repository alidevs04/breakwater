#include "breakwater/core.h"
#include "breakwater/network.h"
#include "breakwater/isolation.h"
#include "breakwater/hydraulics.h"
#include "breakwater/dispatch.h"
#include "breakwater/inventory.h"
#include "breakwater/sampling.h"
#include "breakwater/advisory.h"
#include "breakwater/incident.h"
#include "breakwater/journal.h"
#include "breakwater/repair.h"
#include "breakwater/hash.h"
#include "breakwater/compliance.h"
#include "breakwater/storage.h"
#include "breakwater/cli.h"
#include "breakwater/customers.h"
#include "breakwater/telemetry.h"
#include "breakwater/risk.h"
#include "breakwater/operations.h"
#include "breakwater/restoration.h"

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

void test_numbers_and_coordinates() {
  const auto integer = breakwater::parse_integer("42", 0, 100, "turns");
  expect(integer && integer.value() == 42, "bounded integer parses");
  expect(!breakwater::parse_integer("42x", 0, 100, "turns"), "integer consumes all bytes");
  expect(!breakwater::parse_decimal("nan", 0.0, 10.0, "pressure"), "NaN rejected");
  const auto origin = breakwater::Coordinate::checked(100.0, 200.0);
  const auto other = breakwater::Coordinate::checked(103.0, 204.0);
  expect(origin && other && origin.value().distance_to(other.value()) == 5.0,
         "coordinate distance uses both dimensions");
}

void test_evidence() {
  const auto id = breakwater::EvidenceId::parse("evidence-1");
  const auto observed = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  expect(id && observed, "evidence fixtures parse");
  if (!id || !observed) {
    return;
  }
  const breakwater::EvidenceReference evidence{
      id.value(), "file:///incident/photo.jpg", std::string(64, 'a'), "image/jpeg",
      observed.value()};
  expect(evidence.validate().has_value(), "complete evidence validates");
  auto invalid = evidence;
  invalid.sha256 = "ABC";
  expect(!invalid.validate(), "malformed digest fails");
}

std::string network_fixture() {
  return
      "BREAKWATER-ASSETS|1\n"
      "ZONE|central|Central District|140|320|12500\n"
      "NODE|source-a|central|0|0|100|0|true|false|0\n"
      "NODE|junction-a|central|100|0|95|12.5|false|true|0\n"
      "NODE|junction-b|central|200|0|90|8.25|false|false|0\n"
      "PIPE|main-1|source-a|junction-a|ductile_iron|300|100|120|1998|active|0\n"
      "PIPE|main-2|junction-a|junction-b|pvc|200|100|140|2012|active|0\n"
      "VALVE|valve-1|main-1|gate|open|open|true|true|24|2026-01-10T09:00:00Z\n"
      "VALVE|valve-2|main-2|butterfly|open|open|true|true|12|2026-02-10T09:00:00Z\n"
      "FACILITY|hospital-1|Regional Hospital|hospital|junction-b|250|true\n";
}

void test_network_parse_and_trace() {
  const auto parsed = breakwater::parse_asset_network(network_fixture());
  expect(parsed.has_value(), "complete network parses");
  if (!parsed) return;
  const auto& network = parsed.value();
  expect(network.finalized(), "parsed network is finalized");
  expect(network.zones().size() == 1 && network.pipes().size() == 2,
         "network retains all assets");
  const auto all = network.reachable_from_sources();
  expect(all.size() == 3, "all active nodes are source reachable");
  const auto pipe = breakwater::PipeId::parse("main-1");
  expect(pipe.has_value(), "closed pipe fixture parses");
  if (pipe) {
    const auto isolated = network.reachable_from_sources({pipe.value()});
    expect(isolated.size() == 1, "closed source pipe isolates downstream nodes");
  }
  expect(network.demand_for_nodes(all).value() == 20.75, "network demand is aggregated");
  expect(network.facilities_for_nodes(all).size() == 1, "facility impact is indexed");
  const auto round_trip = breakwater::parse_asset_network(
      breakwater::serialize_asset_network(network));
  expect(round_trip.has_value(), "serialized network parses again");
}

void test_network_rejects_bad_records() {
  std::string missing = network_fixture();
  const auto marker = missing.find("NODE|junction-b");
  const auto end = missing.find('\n', marker);
  missing.erase(marker, end - marker + 1);
  const auto parsed = breakwater::parse_asset_network(missing);
  expect(!parsed, "missing pipe endpoint is rejected");
  expect(!parsed && parsed.error().code == breakwater::ErrorCode::relationship_error,
         "relationship failure has stable error code");

  breakwater::NetworkLimits limits;
  limits.maximum_input_bytes = 8;
  expect(!breakwater::parse_asset_network(network_fixture(), limits),
         "network byte limit is enforced before parsing");
  expect(!breakwater::parse_asset_network("not-a-header\n"), "format header is mandatory");
}

void test_isolation_planning() {
  const auto parsed = breakwater::parse_asset_network(network_fixture());
  const auto target = breakwater::PipeId::parse("main-2");
  const auto evaluated = breakwater::Timestamp::parse("2027-06-27T09:00:00Z");
  expect(parsed && target && evaluated, "isolation fixtures parse");
  if (!parsed || !target || !evaluated) return;

  const breakwater::IsolationPlanner planner;
  const auto search = planner.plan(parsed.value(), target.value(), evaluated.value());
  expect(search.has_value(), "isolation planner finds a closure set");
  if (!search) return;
  expect(!search.value().plans.empty(), "isolation search contains ranked plans");
  const auto& best = search.value().plans.front();
  expect(best.valves_to_close.size() == 1, "minimal closure is ranked first");
  expect(best.interrupted_nodes.size() == 2, "downstream nodes are interrupted");
  expect(best.interrupted_demand.value() == 20.75, "interrupted demand is calculated");
  expect(best.affected_facilities.size() == 1, "critical facility impact is retained");
  expect(best.affected_population == 12500, "population follows zone demand share");
  expect(std::find(best.warnings.begin(), best.warnings.end(),
                   breakwater::IsolationWarning::stale_valve_exercise) != best.warnings.end(),
         "stale exercise history adds a plan warning");
}

void test_isolation_validation_and_limits() {
  const auto parsed = breakwater::parse_asset_network(network_fixture());
  const auto target = breakwater::PipeId::parse("main-2");
  const auto valve = breakwater::ValveId::parse("valve-1");
  const auto evaluated = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  expect(parsed && target && valve && evaluated, "isolation validation fixtures parse");
  if (!parsed || !target || !valve || !evaluated) return;
  const breakwater::IsolationPlanner planner;
  expect(!planner.evaluate(parsed.value(), target.value(), {}, evaluated.value()),
         "empty closure set is rejected");
  expect(!planner.evaluate(parsed.value(), target.value(), {valve.value(), valve.value()},
                           evaluated.value()),
         "duplicate valve closure is rejected");

  breakwater::IsolationPolicy invalid_policy;
  invalid_policy.maximum_combinations = 0;
  const breakwater::IsolationPlanner invalid(invalid_policy);
  expect(!invalid.plan(parsed.value(), target.value(), evaluated.value()),
         "zero combination policy is rejected");

  std::string unavailable = network_fixture();
  const auto marker = unavailable.find("VALVE|valve-1");
  const auto operable = unavailable.find("|true|true|24", marker);
  unavailable.replace(operable, std::string("|true").size(), "|false");
  const auto constrained = breakwater::parse_asset_network(unavailable);
  expect(constrained.has_value(), "network with inoperable valve remains valid data");
  if (constrained) {
    expect(!planner.plan(constrained.value(), target.value(), evaluated.value()),
           "inoperable boundary makes target infeasible");
  }
}

void test_hydraulic_screening() {
  const auto parsed = breakwater::parse_asset_network(network_fixture());
  expect(parsed.has_value(), "hydraulic fixture parses");
  if (!parsed) return;
  const breakwater::HydraulicAnalyzer analyzer;
  const auto baseline = analyzer.screen(parsed.value(), {});
  expect(baseline.has_value(), "baseline hydraulic screen succeeds");
  if (baseline) {
    expect(baseline.value().converged, "baseline hydraulic iteration converges");
    expect(baseline.value().nodes.size() == 3, "all node states are reported");
    expect(baseline.value().pipes.size() == 2, "all pipe states are reported");
    expect(baseline.value().unsupplied_demand.value() == 0.0,
           "connected baseline has no unsupplied demand");
    expect(baseline.value().total_demand.value() == 20.75,
           "hydraulic total matches network demand");
  }

  const auto source_pipe = breakwater::PipeId::parse("main-1");
  expect(source_pipe.has_value(), "hydraulic closure fixture parses");
  if (source_pipe) {
    breakwater::HydraulicScenario outage;
    outage.closed_pipes.insert(source_pipe.value());
    const auto screened = analyzer.screen(parsed.value(), outage);
    expect(screened.has_value(), "outage hydraulic screen succeeds");
    expect(screened && screened.value().unsupplied_demand.value() == 20.75,
           "outage reports downstream unsupplied demand");
  }
}

void test_hydraulic_validation_and_flushing() {
  const auto parsed = breakwater::parse_asset_network(network_fixture());
  const auto target = breakwater::PipeId::parse("main-2");
  const auto evaluated = breakwater::Timestamp::parse("2027-06-27T09:00:00Z");
  expect(parsed && target && evaluated, "flushing fixtures parse");
  if (!parsed || !target || !evaluated) return;
  const breakwater::HydraulicAnalyzer analyzer;
  breakwater::HydraulicScenario invalid;
  const auto missing = breakwater::NodeId::parse("missing-node");
  expect(missing.has_value(), "missing node fixture parses");
  if (missing) invalid.demand_multipliers[missing.value()] = 2.0;
  expect(!analyzer.screen(parsed.value(), invalid), "unknown demand node is rejected");

  const breakwater::IsolationPlanner planner;
  const auto search = planner.plan(parsed.value(), target.value(), evaluated.value());
  expect(search.has_value(), "flushing has an isolation plan");
  if (!search) return;
  const auto flushing = analyzer.plan_flushing(parsed.value(), search.value().plans.front());
  expect(flushing.has_value(), "flushing plan is generated");
  if (flushing) {
    expect(flushing.value().isolated_volume_litres > 0.0,
           "flushing computes isolated pipe volume");
    expect(flushing.value().target_flush_volume_litres >
               flushing.value().isolated_volume_litres,
           "flushing target applies turnover count");
    expect(flushing.value().steps.size() == 1, "available hydrant becomes flush step");
    expect(flushing.value().estimated_duration_minutes > 0.0,
           "flushing duration is positive");
  }
  breakwater::FlushingPolicy bad_policy;
  bad_policy.turnover_count = 0.0;
  expect(!analyzer.plan_flushing(parsed.value(), search.value().plans.front(), bad_policy),
         "invalid flushing policy is rejected");
}

breakwater::Crew crew_fixture(std::string_view identifier, double easting) {
  const auto id = breakwater::CrewId::parse(identifier);
  const auto start = breakwater::Timestamp::parse("2026-06-27T08:00:00Z");
  const auto end = breakwater::Timestamp::parse("2026-06-27T18:00:00Z");
  const auto expiry = breakwater::Timestamp::parse("2027-01-01T00:00:00Z");
  if (!id || !start || !end || !expiry) std::abort();
  breakwater::Crew crew;
  crew.id = id.value();
  crew.name = "Distribution Response";
  crew.skills = {breakwater::CrewSkill::water_distribution,
                 breakwater::CrewSkill::valve_operation,
                 breakwater::CrewSkill::excavation};
  crew.certification_expiry[breakwater::CrewSkill::valve_operation] = expiry.value();
  crew.base_location = {easting, 0.0};
  crew.current_location = crew.base_location;
  crew.shift_start = start.value();
  crew.shift_end = end.value();
  crew.available_at = start.value();
  crew.member_count = 4;
  crew.travel_speed_kph = 40.0;
  crew.maximum_duty_hours = 14.0;
  crew.equipment = {"valve-key", "excavator"};
  return crew;
}

breakwater::WorkPackage work_fixture(
    std::string_view identifier, breakwater::CrewSkill skill, double easting,
    std::uint32_t priority = 10) {
  const auto id = breakwater::WorkId::parse(identifier);
  const auto incident = breakwater::IncidentId::parse("incident-dispatch");
  const auto earliest = breakwater::Timestamp::parse("2026-06-27T08:15:00Z");
  const auto deadline = breakwater::Timestamp::parse("2026-06-27T12:00:00Z");
  if (!id || !incident || !earliest || !deadline) std::abort();
  breakwater::WorkPackage work;
  work.id = id.value();
  work.incident_id = incident.value();
  work.kind = breakwater::WorkKind::valve_isolation;
  work.location = {easting, 0.0};
  work.required_skills = {skill};
  work.earliest_start = earliest.value();
  work.deadline = deadline.value();
  work.duration_hours = 2.0;
  work.required_members = 2;
  work.priority = priority;
  return work;
}

void test_dispatch_schedules_qualified_crew_without_overlap() {
  auto crew = crew_fixture("crew-a", 0.0);
  auto first = work_fixture("work-high", breakwater::CrewSkill::valve_operation, 10000.0, 100);
  first.required_equipment = {"valve-key"};
  auto second = work_fixture("work-low", breakwater::CrewSkill::excavation, 12000.0, 10);
  second.required_equipment = {"excavator"};
  const auto planned = breakwater::Timestamp::parse("2026-06-27T08:00:00Z");
  expect(planned.has_value(), "dispatch timestamp parses");
  if (!planned) return;
  const breakwater::DispatchPlanner planner;
  const auto schedule = planner.schedule({crew}, {second, first}, planned.value());
  expect(schedule.has_value(), "dispatch schedule succeeds");
  if (!schedule) return;
  expect(schedule.value().assignments.size() == 2, "both packages are assigned");
  expect(schedule.value().unassigned.empty(), "qualified work has no rejection");
  if (schedule.value().assignments.size() == 2) {
    const auto& a = schedule.value().assignments[0];
    const auto& b = schedule.value().assignments[1];
    expect(a.finish_at <= b.start_at, "crew assignments do not overlap");
    expect(a.work_id.value() == "work-high", "priority controls scheduling order");
    expect(b.depart_at == a.finish_at, "second dispatch departs after first work");
  }
}

void test_dispatch_reports_constraints_and_warnings() {
  auto crew = crew_fixture("crew-a", 0.0);
  auto sampling = work_fixture("sample", breakwater::CrewSkill::sampling, 1000.0);
  const auto planned = breakwater::Timestamp::parse("2026-06-27T08:00:00Z");
  expect(planned.has_value(), "dispatch rejection timestamp parses");
  if (!planned) return;
  const breakwater::DispatchPlanner planner;
  const auto rejected = planner.schedule({crew}, {sampling}, planned.value());
  expect(rejected && rejected.value().unassigned.size() == 1,
         "unqualified package is explicitly unassigned");
  expect(rejected && !rejected.value().unassigned.front().reasons.empty(),
         "unassigned package retains reason");

  auto distant = work_fixture("distant", breakwater::CrewSkill::valve_operation, 100000.0);
  distant.deadline = breakwater::Timestamp::parse("2026-06-27T08:30:00Z").value();
  const auto warned = planner.schedule({crew}, {distant}, planned.value());
  expect(warned && warned.value().assignments.size() == 1,
         "late work remains assignable for operator decision");
  if (warned && !warned.value().assignments.empty()) {
    const auto& warnings = warned.value().assignments.front().warnings;
    expect(std::find(warnings.begin(), warnings.end(),
                     breakwater::AssignmentWarning::long_travel) != warnings.end(),
           "long travel warning is emitted");
    expect(std::find(warnings.begin(), warnings.end(),
                     breakwater::AssignmentWarning::deadline_risk) != warnings.end(),
           "deadline risk warning is emitted");
  }
}

void test_dispatch_rejects_invalid_and_duplicate_inputs() {
  auto crew = crew_fixture("crew-a", 0.0);
  auto work = work_fixture("work-a", breakwater::CrewSkill::valve_operation, 1000.0);
  const auto planned = breakwater::Timestamp::parse("2026-06-27T08:00:00Z");
  expect(planned.has_value(), "dispatch validation timestamp parses");
  if (!planned) return;
  const breakwater::DispatchPlanner planner;
  expect(!planner.schedule({crew, crew}, {work}, planned.value()),
         "duplicate crew ids are rejected");
  expect(!planner.schedule({crew}, {work, work}, planned.value()),
         "duplicate work ids are rejected");
  const auto empty = planner.schedule({}, {work}, planned.value());
  expect(empty && empty.value().unassigned.size() == 1,
         "empty fleet returns an unassigned record");
  work.duration_hours = 0.0;
  expect(!planner.schedule({crew}, {work}, planned.value()),
         "zero duration work is invalid");
}

breakwater::PartSpecification clamp_spec(double minimum, double maximum, std::uint32_t pressure) {
  return breakwater::PartSpecification{
      breakwater::PartKind::repair_clamp, breakwater::PipeMaterial::ductile_iron,
      minimum, maximum, pressure, "AWWA-C230"};
}

breakwater::StockLot stock_fixture(
    std::string_view identifier, std::string sku, std::string yard,
    breakwater::PartSpecification specification, std::uint64_t quantity,
    std::uint64_t floor = 0) {
  const auto id = breakwater::StockId::parse(identifier);
  if (!id) std::abort();
  breakwater::StockLot lot;
  lot.id = id.value();
  lot.sku = std::move(sku);
  lot.yard = std::move(yard);
  lot.bin = "A-01";
  lot.specification = std::move(specification);
  lot.on_hand = quantity;
  lot.emergency_floor = floor;
  return lot;
}

void test_inventory_atomic_reservation_and_release() {
  breakwater::StockLedger ledger;
  expect(ledger.add_lot(stock_fixture("lot-exact", "CL-300", "north",
                                      clamp_spec(300.0, 300.0, 1600), 5, 2)),
         "exact stock lot is added");
  expect(ledger.add_lot(stock_fixture("lot-wide", "CL-275-325", "south",
                                      clamp_spec(275.0, 325.0, 2000), 4)),
         "substitute stock lot is added");
  const auto incident = breakwater::IncidentId::parse("incident-stock");
  const auto work = breakwater::WorkId::parse("repair-stock");
  const auto created = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  expect(incident && work && created, "inventory reservation fixtures parse");
  if (!incident || !work || !created) return;
  breakwater::PartRequest request;
  request.line_id = "clamp-line";
  request.required = clamp_spec(300.0, 300.0, 1600);
  request.quantity = 5;
  request.substitutions_allowed = true;
  request.preferred_yards = {"north", "south"};
  const auto reserved = ledger.reserve(
      "reservation-1", incident.value(), work.value(), {request}, created.value());
  expect(reserved.has_value(), "stock reservation spans compatible lots");
  if (!reserved) return;
  expect(reserved.value().lines.size() == 2, "reservation records each source lot");
  expect(reserved.value().lines[0].quantity == 3,
         "emergency floor is preserved on exact lot");
  expect(reserved.value().lines[1].substituted, "wide clamp is marked as substitution");
  expect(ledger.verify_invariants(), "reservation preserves ledger invariants");
  expect(ledger.release("reservation-1"), "active reservation can be released");
  expect(!ledger.release("reservation-1"), "released reservation cannot release twice");
  expect(ledger.lots().at(breakwater::StockId::parse("lot-exact").value()).reserved == 0,
         "release returns stock to availability");
}

void test_inventory_failed_reservation_is_atomic_and_consumption_is_final() {
  breakwater::StockLedger ledger;
  const auto lot_id = breakwater::StockId::parse("lot-a");
  expect(lot_id.has_value(), "stock id fixture parses");
  if (!lot_id) return;
  expect(ledger.add_lot(stock_fixture("lot-a", "CL-300", "north",
                                      clamp_spec(300.0, 300.0, 1600), 3)),
         "stock lot is added");
  const auto incident = breakwater::IncidentId::parse("incident-stock");
  const auto work = breakwater::WorkId::parse("repair-stock");
  const auto created = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  if (!incident || !work || !created) std::abort();
  breakwater::PartRequest impossible;
  impossible.line_id = "line-a";
  impossible.required = clamp_spec(300.0, 300.0, 1600);
  impossible.quantity = 4;
  expect(!ledger.reserve("too-large", incident.value(), work.value(), {impossible},
                         created.value()),
         "insufficient reservation fails");
  expect(ledger.lots().at(lot_id.value()).reserved == 0,
         "failed reservation leaves ledger unchanged");
  impossible.quantity = 2;
  const auto reserved = ledger.reserve(
      "consume-me", incident.value(), work.value(), {impossible}, created.value());
  expect(reserved.has_value(), "satisfiable reservation succeeds");
  expect(ledger.consume("consume-me"), "reservation can be consumed");
  expect(ledger.lots().at(lot_id.value()).on_hand == 1,
         "consumption decrements on-hand stock");
  expect(!ledger.consume("consume-me"), "consumption is not repeatable");
  expect(!ledger.release("consume-me"), "consumed reservation cannot be released");
}

void test_inventory_transfer_adjustment_and_disposition() {
  breakwater::StockLedger ledger;
  const auto source = breakwater::StockId::parse("lot-source");
  const auto destination = breakwater::StockId::parse("lot-destination");
  if (!source || !destination) std::abort();
  expect(ledger.add_lot(stock_fixture("lot-source", "CL-300", "north",
                                      clamp_spec(300.0, 300.0, 1600), 10, 2)),
         "transfer source is added");
  expect(ledger.transfer(source.value(), "south", "B-02", 4, destination.value()),
         "unreserved stock transfers to a new lot");
  expect(ledger.lots().at(source.value()).on_hand == 6, "source quantity decreases");
  expect(ledger.lots().at(destination.value()).on_hand == 4,
         "destination lot contains transferred quantity");
  expect(ledger.adjust(destination.value(), -1, "cycle count correction"),
         "negative unreserved adjustment succeeds");
  expect(ledger.adjust(destination.value(), 2, "received loose units"),
         "positive adjustment succeeds");
  expect(ledger.set_disposition(destination.value(), breakwater::StockDisposition::quarantined),
         "unreserved destination can be quarantined");
  expect(ledger.available_quantity(ledger.lots().at(destination.value())) == 0,
         "quarantined stock is unavailable");
  expect(!ledger.transfer(source.value(), "south", "B-03", 100,
                          breakwater::StockId::parse("lot-too-large").value()),
         "transfer cannot exceed unreserved stock");
}

breakwater::SamplingPlan sampling_plan_fixture() {
  const auto advisory = breakwater::AdvisoryId::parse("advisory-1");
  const auto node = breakwater::NodeId::parse("junction-a");
  const auto created = breakwater::Timestamp::parse("2026-06-27T07:00:00Z");
  if (!advisory || !node || !created) std::abort();
  breakwater::SamplingPlan plan;
  plan.id = "plan-1";
  plan.advisory_id = advisory.value();
  plan.created_at = created.value();
  plan.approved_by = "water-quality-supervisor";
  plan.sites.emplace("site-a", breakwater::SamplingSite{
      "site-a", node.value(), breakwater::SamplingSiteKind::flushing_endpoint,
      "Hydrant at junction A",
      {breakwater::SamplingPurpose::bacteriological,
       breakwater::SamplingPurpose::disinfectant_residual,
       breakwater::SamplingPurpose::turbidity,
       breakwater::SamplingPurpose::return_to_service},
      true});
  plan.rounds.push_back(breakwater::SamplingRound{
      1, breakwater::Timestamp::parse("2026-06-27T08:00:00Z").value(),
      breakwater::Timestamp::parse("2026-06-27T10:00:00Z").value(), {"site-a"}});
  plan.rounds.push_back(breakwater::SamplingRound{
      2, breakwater::Timestamp::parse("2026-06-28T08:00:00Z").value(),
      breakwater::Timestamp::parse("2026-06-28T10:00:00Z").value(), {"site-a"}});
  return plan;
}

breakwater::SampleRecord sample_fixture(std::string_view identifier, std::uint32_t round) {
  const auto id = breakwater::SampleId::parse(identifier);
  if (!id) std::abort();
  breakwater::SampleRecord sample;
  sample.id = id.value();
  sample.plan_id = "plan-1";
  sample.site_id = "site-a";
  sample.round_number = round;
  return sample;
}

void complete_sample(
    breakwater::SamplingRegistry& registry, const breakwater::SampleId& id,
    std::string_view collected, std::string_view received, std::string_view analyzed,
    bool coliform = false) {
  const auto collected_at = breakwater::Timestamp::parse(collected);
  const auto received_at = breakwater::Timestamp::parse(received);
  const auto analyzed_at = breakwater::Timestamp::parse(analyzed);
  if (!collected_at || !received_at || !analyzed_at) std::abort();
  expect(registry.collect(id, collected_at.value(), "sampler", "utility"),
         "sample collection succeeds");
  expect(registry.transfer(id, collected_at.value().add_seconds(600), "courier", "utility"),
         "sample custody transfer succeeds");
  expect(registry.receive(id, received_at.value(), "receiver", "regional-lab"),
         "sample laboratory receipt succeeds");
  breakwater::LaboratoryResult result;
  result.analyzed_at = analyzed_at.value();
  result.laboratory = "regional-lab";
  result.method = "SM-9223B";
  result.total_coliform_present = coliform;
  result.e_coli_present = false;
  result.chlorine_residual = breakwater::ChlorineMgPerLitre(0.6);
  result.turbidity = breakwater::TurbidityNtu(0.2);
  result.sample_temperature_celsius = 8.0;
  result.quality_control_accepted = true;
  expect(registry.analyze(id, std::move(result), "analyst"),
         "sample analysis succeeds");
}

void test_sampling_two_round_clearance() {
  breakwater::SamplingRegistry registry;
  expect(registry.register_plan(sampling_plan_fixture()), "sampling plan registers");
  auto first = sample_fixture("sample-1", 1);
  auto second = sample_fixture("sample-2", 2);
  const auto first_id = first.id;
  const auto second_id = second.id;
  expect(registry.schedule_sample(std::move(first)), "first sample schedules");
  expect(registry.schedule_sample(std::move(second)), "second sample schedules");
  complete_sample(registry, first_id, "2026-06-27T08:30:00Z",
                  "2026-06-27T09:30:00Z", "2026-06-27T12:00:00Z");
  complete_sample(registry, second_id, "2026-06-28T08:30:00Z",
                  "2026-06-28T09:30:00Z", "2026-06-28T12:00:00Z");
  const auto evaluated = breakwater::Timestamp::parse("2026-06-28T13:00:00Z");
  if (!evaluated) std::abort();
  const auto assessment = registry.assess_clearance("plan-1", {}, evaluated.value());
  expect(assessment.has_value(), "clearance assessment succeeds");
  expect(assessment && assessment.value().state == breakwater::ClearanceState::eligible,
         "two acceptable spaced rounds become eligible");
  expect(assessment && assessment.value().samples.size() == 2,
         "clearance retains each sample assessment");
}

void test_sampling_contamination_and_lifecycle_guards() {
  breakwater::SamplingRegistry registry;
  expect(registry.register_plan(sampling_plan_fixture()), "hold sampling plan registers");
  auto first = sample_fixture("sample-hold", 1);
  const auto id = first.id;
  expect(registry.schedule_sample(std::move(first)), "hold sample schedules");
  expect(!registry.receive(id, breakwater::Timestamp::parse("2026-06-27T09:00:00Z").value(),
                           "receiver", "regional-lab"),
         "uncollected sample cannot be received");
  complete_sample(registry, id, "2026-06-27T08:30:00Z",
                  "2026-06-27T09:30:00Z", "2026-06-27T12:00:00Z", true);
  expect(!registry.collect(id, breakwater::Timestamp::parse("2026-06-27T09:00:00Z").value(),
                           "sampler", "utility"),
         "analyzed sample cannot be collected again");
  expect(!registry.invalidate(id, breakwater::Timestamp::parse("2026-06-27T13:00:00Z").value(),
                              "supervisor", "container damaged"),
         "analyzed sample cannot be invalidated");
  const auto evaluated = breakwater::Timestamp::parse("2026-06-27T13:00:00Z");
  const auto assessment = registry.assess_clearance("plan-1", {}, evaluated.value());
  expect(assessment && assessment.value().state == breakwater::ClearanceState::hold,
         "positive coliform result places clearance on hold");
  expect(assessment && !assessment.value().hold_reasons.empty(),
         "health hold retains its reasons");
}

breakwater::Result<breakwater::Advisory> advisory_fixture(
    breakwater::AdvisoryService& service) {
  const auto network = breakwater::parse_asset_network(network_fixture());
  const auto target = breakwater::PipeId::parse("main-2");
  const auto now = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  const auto advisory_id = breakwater::AdvisoryId::parse("advisory-1");
  const auto incident = breakwater::IncidentId::parse("incident-advisory");
  if (!network || !target || !now || !advisory_id || !incident) std::abort();
  const breakwater::IsolationPlanner isolation_planner;
  const auto isolation = isolation_planner.plan(network.value(), target.value(), now.value());
  if (!isolation) return isolation.error();
  breakwater::HydraulicScenario scenario;
  scenario.closed_pipes = isolation.value().plans.front().closed_pipes;
  const breakwater::HydraulicAnalyzer hydraulic_analyzer;
  const auto hydraulic = hydraulic_analyzer.screen(network.value(), scenario);
  if (!hydraulic) return hydraulic.error();
  return service.create(advisory_id.value(), incident.value(),
                        breakwater::AdvisoryCause::main_break, network.value(),
                        isolation.value().plans.front(), hydraulic.value(), now.value(),
                        "duty-manager");
}

breakwater::EvidenceReference restoration_evidence_fixture(std::string_view observed) {
  const auto id = breakwater::EvidenceId::parse("restoration-pressure-log");
  const auto timestamp = breakwater::Timestamp::parse(observed);
  if (!id || !timestamp) std::abort();
  return breakwater::EvidenceReference{
      id.value(), "file:///incidents/restoration.csv", std::string(64, 'b'), "text/csv",
      timestamp.value()};
}

void test_advisory_full_lifecycle() {
  breakwater::AdvisoryService service;
  auto created = advisory_fixture(service);
  expect(created.has_value(), "advisory is derived from operational evidence");
  if (!created) return;
  auto advisory = std::move(created).value();
  expect(!advisory.boundary.nodes.empty(), "advisory boundary contains affected nodes");
  const auto notice_time = breakwater::Timestamp::parse("2026-06-27T09:10:00Z").value();
  expect(service.add_notice(
      advisory, notice_time, "communications-lead", "Boil water advisory",
      "Customers in the Central District must boil water before consumption.",
      {breakwater::AudienceKind::all_customers,
       breakwater::AudienceKind::critical_facilities},
      "pressure loss following main break"),
      "initial advisory notice is recorded");
  const auto issue_time = breakwater::Timestamp::parse("2026-06-27T09:15:00Z").value();
  expect(service.issue(advisory, issue_time, "public-health-officer",
                       "precautionary advisory authorized"),
         "advisory is issued by authority");
  auto plan = sampling_plan_fixture();
  expect(service.attach_sampling_plan(
      advisory, plan, breakwater::Timestamp::parse("2026-06-27T10:00:00Z").value(),
      "water-quality-supervisor"),
      "matching sampling plan attaches");
  breakwater::ClearanceAssessment clearance;
  clearance.state = breakwater::ClearanceState::eligible;
  clearance.latest_qualifying_result =
      breakwater::Timestamp::parse("2026-06-28T12:00:00Z").value();
  expect(service.record_clearance(
      advisory, clearance, breakwater::Timestamp::parse("2026-06-28T12:15:00Z").value(),
      "water-quality-supervisor"),
      "eligible clearance is recorded");
  const auto lift_time = breakwater::Timestamp::parse("2026-06-28T13:00:00Z").value();
  expect(service.lift(advisory, lift_time, "public-health-officer",
                      restoration_evidence_fixture("2026-06-28T12:30:00Z"),
                      "pressure and sample evidence support return to service"),
         "cleared advisory can be lifted");
  expect(advisory.state == breakwater::AdvisoryState::lifted,
         "advisory ends in lifted state");
  expect(advisory.revision >= 6 && advisory.decisions.size() >= 5,
         "advisory retains revisioned decision history");
  expect(!service.add_notice(advisory, lift_time, "author", "title", "body",
                             {breakwater::AudienceKind::internal_operations}, "late edit"),
         "lifted advisory is immutable");
}

void test_advisory_transition_guards() {
  breakwater::AdvisoryService service;
  auto created = advisory_fixture(service);
  if (!created) std::abort();
  auto advisory = std::move(created).value();
  const auto issue_time = breakwater::Timestamp::parse("2026-06-27T09:15:00Z").value();
  expect(!service.issue(advisory, issue_time, "public-health-officer", "missing notice"),
         "advisory cannot issue without notice");
  expect(service.cancel_draft(advisory, issue_time, "duty-manager", "break report disproven"),
         "draft advisory can be cancelled");
  expect(!service.issue(advisory, issue_time, "public-health-officer", "too late"),
         "cancelled advisory cannot issue");

  auto second = advisory_fixture(service);
  if (!second) std::abort();
  auto active = std::move(second).value();
  expect(service.add_notice(active, issue_time, "author", "Advisory", "Boil water.",
                            {breakwater::AudienceKind::all_customers}, "main break"),
         "guard fixture notice is added");
  expect(service.issue(active, issue_time, "authority", "authorized"),
         "guard fixture is issued");
  auto wrong_plan = sampling_plan_fixture();
  wrong_plan.advisory_id = breakwater::AdvisoryId::parse("other-advisory").value();
  expect(!service.attach_sampling_plan(active, wrong_plan, issue_time, "supervisor"),
         "mismatched sampling plan is rejected");
  breakwater::ClearanceAssessment hold;
  hold.state = breakwater::ClearanceState::hold;
  expect(!service.record_clearance(active, hold, issue_time, "supervisor"),
         "clearance requires attached sampling plan");
}

void test_incident_full_event_sourced_lifecycle() {
  const auto incident_id = breakwater::IncidentId::parse("incident-case-1");
  const auto pipe_id = breakwater::PipeId::parse("main-2");
  const auto valve_1 = breakwater::ValveId::parse("valve-1");
  const auto valve_2 = breakwater::ValveId::parse("valve-2");
  const auto advisory_id = breakwater::AdvisoryId::parse("advisory-1");
  const auto base = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  if (!incident_id || !pipe_id || !valve_1 || !valve_2 || !advisory_id || !base) std::abort();
  auto reported = breakwater::IncidentCase::report(
      incident_id.value(), pipe_id.value(), breakwater::IncidentSeverity::major,
      base.value(), "dispatcher", "CALL-2026-144", "water surfacing through pavement");
  expect(reported.has_value(), "incident report creates aggregate");
  if (!reported) return;
  auto incident = std::move(reported).value();
  auto at = [&](std::int64_t minutes) { return base.value().add_seconds(minutes * 60); };
  expect(incident.field_verify(1, at(5), "field-lead", "photo-1", "active main break"),
         "incident is field verified");
  expect(incident.triage(2, at(10), "duty-manager", breakwater::IncidentSeverity::critical,
                         "hospital service is at risk"),
         "incident is triaged");
  expect(incident.attach_advisory(3, at(12), "health-liaison", advisory_id.value()),
         "advisory link can be recorded during response");
  expect(incident.authorize_isolation(4, at(15), "distribution-supervisor",
                                      {valve_1.value(), valve_2.value()}, "isolation-plan-7"),
         "isolation is authorized");
  expect(incident.record_valve_operation(5, at(20), "operator-a", valve_1.value(), true,
                                         "valve-photo-1"),
         "first valve closure is recorded");
  expect(incident.record_valve_operation(6, at(25), "operator-b", valve_2.value(), true,
                                         "valve-photo-2"),
         "second valve closure is recorded");
  expect(incident.confirm_isolation(7, at(30), "field-lead", "pressure-zero-log"),
         "complete closure set confirms isolation");
  expect(incident.start_repair(8, at(35), "repair-lead", "work-order-22"),
         "repair starts after isolation");
  expect(incident.complete_repair(9, at(120), "repair-lead", "installed stainless clamp",
                                  "repair-photo-1"),
         "repair completion records method and evidence");
  expect(incident.start_flushing(10, at(125), "water-quality", "flush-plan-4"),
         "flushing starts after repair");
  expect(incident.complete_flushing(11, at(180), "water-quality", "45000",
                                    "flush-meter-log"),
         "flushing completion records measured volume");
  expect(incident.record_sampling_clearance(12, at(300), "water-quality",
                                            "clearance-assessment-5"),
         "sampling clearance is recorded");
  expect(incident.authorize_restoration(13, at(305), "duty-manager", "restore-auth-2"),
         "restoration prerequisites authorize reopening");
  expect(incident.record_valve_operation(14, at(310), "operator-b", valve_2.value(), false,
                                         "reopen-photo-2"),
         "first valve reopening is recorded");
  expect(incident.record_valve_operation(15, at(315), "operator-a", valve_1.value(), false,
                                         "reopen-photo-1"),
         "second valve reopening is recorded");
  expect(incident.restore_service(16, at(330), "field-lead", "restored-pressure-log"),
         "service restoration requires every valve reopened");
  expect(incident.close(17, at(360), "compliance-manager", "packet-incident-case-1"),
         "restored incident closes with compliance packet");
  expect(incident.snapshot().state == breakwater::IncidentState::closed,
         "incident reaches closed state");
  expect(incident.snapshot().version == 18, "every accepted command advances version");
  const auto replayed = breakwater::IncidentCase::replay(incident.events());
  expect(replayed.has_value(), "incident event stream replays");
  expect(replayed && replayed.value().snapshot().state == breakwater::IncidentState::closed,
         "replay reproduces terminal state");
  expect(replayed && replayed.value().snapshot().evidence_ids == incident.snapshot().evidence_ids,
         "replay reproduces evidence manifest");
  expect(incident.take_uncommitted_events().size() == 18,
         "new aggregate exposes uncommitted event batch");
  expect(incident.take_uncommitted_events().empty(), "taking uncommitted events drains batch");
}

void test_incident_guards_conflicts_and_bad_replay() {
  const auto incident_id = breakwater::IncidentId::parse("incident-case-2");
  const auto pipe_id = breakwater::PipeId::parse("main-2");
  const auto valve = breakwater::ValveId::parse("valve-1");
  const auto base = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  if (!incident_id || !pipe_id || !valve || !base) std::abort();
  auto reported = breakwater::IncidentCase::report(
      incident_id.value(), pipe_id.value(), breakwater::IncidentSeverity::moderate,
      base.value(), "dispatcher", "CALL-145", "suspected leak");
  if (!reported) std::abort();
  auto incident = std::move(reported).value();
  expect(!incident.field_verify(0, base.value().add_seconds(60), "field", "evidence", "leak"),
         "stale expected version is rejected");
  expect(incident.field_verify(1, base.value().add_seconds(60), "field", "evidence", "leak"),
         "correct expected version succeeds");
  expect(!incident.start_repair(2, base.value().add_seconds(120), "repair", "work-1"),
         "repair cannot skip triage and isolation");
  expect(incident.triage(2, base.value().add_seconds(120), "manager",
                         breakwater::IncidentSeverity::major, "confirmed break"),
         "triage succeeds after verification");
  expect(incident.authorize_isolation(3, base.value().add_seconds(180), "manager",
                                      {valve.value()}, "plan-1"),
         "single valve isolation is authorized");
  expect(!incident.confirm_isolation(4, base.value().add_seconds(240), "field", "pressure"),
         "isolation cannot confirm before closure");
  auto corrupted = incident.events();
  corrupted.back().sequence = 99;
  expect(!breakwater::IncidentCase::replay(corrupted), "non-contiguous event stream is rejected");

  auto cancel_case = breakwater::IncidentCase::report(
      breakwater::IncidentId::parse("incident-cancel").value(), pipe_id.value(),
      breakwater::IncidentSeverity::minor, base.value(), "dispatcher", "CALL-146",
      "report could not be located");
  if (!cancel_case) std::abort();
  expect(cancel_case.value().cancel(1, base.value().add_seconds(60), "manager",
                                    "duplicate customer call"),
         "early incident can be cancelled");
  expect(!cancel_case.value().add_note(2, base.value().add_seconds(120), "dispatcher", "late"),
         "terminal cancelled incident is immutable");
}

void test_incident_replay_keeps_valve_attribute_storage_alive() {
  const auto incident_id = breakwater::IncidentId::parse("incident-valve-view").value();
  const auto pipe_id = breakwater::PipeId::parse("main-2").value();
  const auto valve_1 = breakwater::ValveId::parse("valve-view-1").value();
  const auto valve_2 = breakwater::ValveId::parse("valve-view-2").value();
  const auto base = breakwater::Timestamp::parse("2026-06-27T09:00:00Z").value();
  auto incident = breakwater::IncidentCase::report(
      incident_id, pipe_id, breakwater::IncidentSeverity::major, base, "dispatcher",
      "CALL-VIEW", "valve list lifetime regression");
  if (!incident) std::abort();
  expect(incident.value().field_verify(1, base.add_seconds(60), "field", "evidence-view",
                                       "break confirmed"),
         "valve view fixture verifies");
  expect(incident.value().triage(2, base.add_seconds(120), "manager",
                                 breakwater::IncidentSeverity::major, "isolation required"),
         "valve view fixture triages");
  expect(incident.value().authorize_isolation(
             3, base.add_seconds(180), "manager", {valve_1, valve_2}, "plan-view"),
         "valve view fixture authorizes isolation");

  const auto replayed = breakwater::IncidentCase::replay(incident.value().events());
  expect(replayed.has_value(), "isolation event with comma-separated valves replays");
  expect(replayed && replayed.value().snapshot().required_valves ==
                         std::set<breakwater::ValveId>{valve_1, valve_2},
         "replay parses valve views while event attribute storage remains alive");
}

std::vector<breakwater::IncidentEvent> short_incident_stream();

std::vector<breakwater::IncidentEvent> short_incident_stream() {
  const auto incident_id = breakwater::IncidentId::parse("journal-incident");
  const auto pipe_id = breakwater::PipeId::parse("main-2");
  const auto base = breakwater::Timestamp::parse("2026-06-27T09:00:00Z");
  if (!incident_id || !pipe_id || !base) std::abort();
  auto incident = breakwater::IncidentCase::report(
      incident_id.value(), pipe_id.value(), breakwater::IncidentSeverity::major,
      base.value(), "dispatcher", "CALL-JOURNAL", "journal codec test break");
  if (!incident) std::abort();
  expect(incident.value().field_verify(1, base.value().add_seconds(60), "field-lead",
                                       "evidence-1", "break confirmed"),
         "journal fixture verification succeeds");
  expect(incident.value().triage(2, base.value().add_seconds(120), "duty-manager",
                                 breakwater::IncidentSeverity::critical,
                                 "critical customer affected"),
         "journal fixture triage succeeds");
  return incident.value().events();
}

void test_incident_replay_sessions_are_atomic_and_owned() {
  const auto events = short_incident_stream();
  std::vector<std::vector<breakwater::IncidentEvent>> sessions{
      std::vector<breakwater::IncidentEvent>(events.begin(), events.begin() + 1),
      std::vector<breakwater::IncidentEvent>(events.begin() + 1, events.begin() + 2),
      std::vector<breakwater::IncidentEvent>(events.begin() + 2, events.end()),
  };
  const auto replayed = breakwater::IncidentCase::replay_sessions(sessions);
  expect(replayed.has_value(), "incident stream resumes across replay sessions");
  expect(replayed && replayed.value().snapshot().version == events.size(),
         "session replay advances each event exactly once");
  expect(replayed && replayed.value().events() == events,
         "session replay retains an owned canonical event history");

  sessions[1].front().sequence = 99;
  expect(!breakwater::IncidentCase::replay_sessions(sessions),
         "invalid event rolls back its complete replay session");
  sessions[1].front() = events[1];
  sessions.push_back({});
  expect(!breakwater::IncidentCase::replay_sessions(sessions),
         "empty persistence session is rejected explicitly");
  expect(!breakwater::IncidentCase::replay_sessions({}),
         "missing persistence sessions are rejected explicitly");
}

void test_journal_round_trip_append_and_replay() {
  const auto events = short_incident_stream();
  const auto encoded = breakwater::encode_journal(events);
  expect(encoded.has_value(), "incident journal encodes");
  if (!encoded) return;
  const auto decoded = breakwater::decode_journal(encoded.value());
  expect(decoded.has_value(), "incident journal decodes");
  expect(decoded && decoded.value().events == events, "journal preserves every event field");
  const auto replayed = decoded ? breakwater::IncidentCase::replay(decoded.value().events)
                                : breakwater::Result<breakwater::IncidentCase>(
                                      breakwater::Error{breakwater::ErrorCode::invalid_format,
                                                        "decode failed"});
  expect(replayed && replayed.value().snapshot().state == breakwater::IncidentState::triaged,
         "decoded journal replays into aggregate state");

  auto empty = breakwater::encode_journal({});
  expect(empty.has_value(), "empty journal header encodes");
  if (!empty) return;
  for (const auto& event : events) {
    expect(breakwater::append_journal_event(empty.value(), event),
           "contiguous event appends to journal");
  }
  const auto appended = breakwater::decode_journal(empty.value());
  expect(appended && appended.value().events == events,
         "incrementally appended journal equals batch encoding");
}

void test_journal_detects_corruption_and_recovers_only_torn_tail() {
  const auto encoded = breakwater::encode_journal(short_incident_stream());
  if (!encoded) std::abort();
  auto corrupted = encoded.value();
  corrupted.back() ^= 0x5aU;
  const auto failed = breakwater::decode_journal(corrupted);
  expect(!failed, "journal checksum detects payload corruption");
  expect(!failed && failed.error().code == breakwater::ErrorCode::integrity_error,
         "checksum failure has integrity error code");

  auto truncated = encoded.value();
  truncated.resize(truncated.size() - 5);
  expect(!breakwater::decode_journal(truncated), "strict decode rejects torn final record");
  breakwater::JournalLimits recovery;
  recovery.allow_truncated_tail = true;
  const auto recovered = breakwater::decode_journal(truncated, recovery);
  expect(recovered.has_value(), "recovery mode accepts torn final record");
  expect(recovered && recovered.value().recovered_truncated_tail,
         "recovery reports discarded tail");
  expect(recovered && recovered.value().events.size() == 2,
         "recovery retains only complete records before torn tail");
  expect(recovered && recovered.value().discarded_tail_bytes > 0,
         "recovery reports discarded byte count");
}

void test_journal_limits_and_append_conflicts() {
  const auto events = short_incident_stream();
  const auto encoded = breakwater::encode_journal(events);
  if (!encoded) std::abort();
  breakwater::JournalLimits tiny;
  tiny.maximum_journal_bytes = 16;
  expect(!breakwater::decode_journal(encoded.value(), tiny),
         "journal total byte limit is enforced");
  tiny.maximum_journal_bytes = 1024 * 1024;
  tiny.maximum_record_bytes = 8;
  expect(!breakwater::decode_journal(encoded.value(), tiny),
         "journal record byte limit is enforced");

  auto one = breakwater::encode_journal({events.front()});
  if (!one) std::abort();
  expect(!breakwater::append_journal_event(one.value(), events.front()),
         "append rejects repeated event sequence");
  auto other = events[1];
  other.incident_id = breakwater::IncidentId::parse("different-incident").value();
  expect(!breakwater::append_journal_event(one.value(), other),
         "append rejects another incident id");
}

breakwater::BreakAssessment break_assessment_fixture(const breakwater::Pipe& pipe) {
  breakwater::BreakAssessment assessment;
  assessment.pipe_id = pipe.id;
  assessment.failure_mode = breakwater::FailureMode::circumferential_crack;
  assessment.surface = breakwater::SurfaceKind::roadway;
  assessment.defect_length_mm = 120.0;
  assessment.leak_rate_lps = 35.0;
  assessment.burial_depth_metres = 1.5;
  assessment.groundwater_depth_metres = 2.5;
  assessment.traffic_lanes_affected = 1.0;
  assessment.nearby_utilities = true;
  assessment.shoring_required = true;
  assessment.assessed_at = breakwater::Timestamp::parse("2026-06-27T09:00:00Z").value();
  assessment.assessed_by = "repair-supervisor";
  return assessment;
}

void test_repair_planner_ranks_feasible_alternatives() {
  const auto network = breakwater::parse_asset_network(network_fixture());
  if (!network) std::abort();
  const auto pipe_id = breakwater::PipeId::parse("main-2").value();
  const auto& pipe = network.value().pipes().at(pipe_id);
  const breakwater::RepairPlanner planner;
  const auto plan = planner.plan(
      pipe, break_assessment_fixture(pipe),
      breakwater::Timestamp::parse("2026-06-27T09:10:00Z").value());
  expect(plan.has_value(), "repair plan is generated from field assessment");
  if (!plan) return;
  expect(plan.value().alternatives.size() == 3, "repair plan compares three methods");
  expect(plan.value().recommended_index.has_value(), "repair plan recommends feasible method");
  const auto& recommendation =
      plan.value().alternatives.at(plan.value().recommended_index.value());
  expect(recommendation.feasible, "recommended repair is feasible");
  expect(!recommendation.parts.empty(), "recommended repair declares material requests");
  expect(recommendation.required_permits.contains(breakwater::PermitKind::road_opening),
         "roadway repair requires opening permit");
  expect(recommendation.required_equipment.contains("trench-shoring"),
         "deep shored excavation declares equipment");
}

void test_repair_constraints_and_readiness() {
  const auto network = breakwater::parse_asset_network(network_fixture());
  if (!network) std::abort();
  const auto& pipe = network.value().pipes().at(breakwater::PipeId::parse("main-2").value());
  auto assessment = break_assessment_fixture(pipe);
  assessment.failure_mode = breakwater::FailureMode::complete_rupture;
  assessment.asbestos_cement_suspected = true;
  const breakwater::RepairPlanner planner;
  const auto constrained = planner.plan(
      pipe, assessment, breakwater::Timestamp::parse("2026-06-27T09:10:00Z").value());
  expect(constrained.has_value(), "constrained assessment still produces auditable alternatives");
  expect(constrained && !constrained.value().recommended_index.has_value(),
         "all-blocked alternatives have no recommendation");

  assessment = break_assessment_fixture(pipe);
  const auto normal = planner.plan(
      pipe, assessment, breakwater::Timestamp::parse("2026-06-27T09:10:00Z").value());
  if (!normal || !normal.value().recommended_index) std::abort();
  const auto& repair = normal.value().alternatives.at(normal.value().recommended_index.value());
  const auto incident = breakwater::IncidentId::parse("repair-incident").value();
  const auto start = breakwater::Timestamp::parse("2026-06-27T10:00:00Z").value();
  const auto until = breakwater::Timestamp::parse("2026-06-28T10:00:00Z").value();
  breakwater::PermitRegistry permits;
  for (const breakwater::PermitKind kind : repair.required_permits) {
    breakwater::Permit permit;
    permit.id = "permit-" + breakwater::permit_kind_name(kind);
    permit.kind = kind;
    permit.authority = "regional-authority";
    permit.valid_from = start.add_seconds(-3600);
    permit.valid_until = until;
    permit.incident_ids.insert(incident);
    permit.reference = "AUTH-2026";
    expect(permits.add(permit), "required permit registers");
    expect(permits.transition(permit.id, breakwater::PermitState::approved,
                              start.add_seconds(-1800), "permit-officer", "approved"),
           "required permit is approved");
  }
  breakwater::ReadinessEvidence evidence;
  const auto blocked = breakwater::assess_repair_readiness(
      repair, permits, incident, start, evidence);
  expect(blocked && !blocked.value().ready && !blocked.value().blockers.empty(),
         "missing field prerequisites block repair");
  evidence.isolation_confirmed = true;
  evidence.utility_locates_complete = true;
  evidence.traffic_plan_approved = true;
  evidence.shoring_plan_approved = true;
  evidence.material_reservation_active = true;
  evidence.qualified_crew_assigned = true;
  evidence.evidence_ids.insert("readiness-checklist");
  const auto ready = breakwater::assess_repair_readiness(
      repair, permits, incident, start, evidence);
  expect(ready && ready.value().ready, "complete prerequisites make repair ready");
  expect(ready && ready.value().accepted_permits.size() == repair.required_permits.size(),
         "readiness records every accepted permit");
}

void test_sha256_vectors_and_incremental_updates() {
  expect(breakwater::hex_digest(breakwater::sha256("abc")) ==
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
         "SHA-256 matches standard abc vector");
  breakwater::Sha256 incremental;
  incremental.update("a");
  incremental.update("bc");
  expect(breakwater::hex_digest(incremental.finish()) ==
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
         "incremental SHA-256 matches one-shot digest");
  expect(breakwater::hex_digest(breakwater::sha256("")) ==
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
         "SHA-256 matches empty input vector");
}

breakwater::IncidentCase restored_incident_fixture() {
  const auto id = breakwater::IncidentId::parse("compliance-incident").value();
  const auto pipe = breakwater::PipeId::parse("main-2").value();
  const auto valve = breakwater::ValveId::parse("valve-1").value();
  const auto base = breakwater::Timestamp::parse("2026-06-27T09:00:00Z").value();
  auto incident = breakwater::IncidentCase::report(
      id, pipe, breakwater::IncidentSeverity::major, base, "dispatcher", "CALL-COMP-1",
      "distribution main failure");
  if (!incident) std::abort();
  auto& value = incident.value();
  auto at = [&](std::int64_t minutes) { return base.add_seconds(minutes * 60); };
  if (!value.field_verify(1, at(5), "field", "field-photo", "break confirmed") ||
      !value.triage(2, at(10), "manager", breakwater::IncidentSeverity::major,
                    "major outage") ||
      !value.authorize_isolation(3, at(15), "manager", {valve}, "plan-1") ||
      !value.record_valve_operation(4, at(20), "operator", valve, true, "valve-close") ||
      !value.confirm_isolation(5, at(25), "field", "zero-pressure") ||
      !value.start_repair(6, at(30), "repair", "work-1") ||
      !value.complete_repair(7, at(90), "repair", "full circle clamp", "repair-photo") ||
      !value.start_flushing(8, at(95), "quality", "flush-1") ||
      !value.complete_flushing(9, at(150), "quality", "30000", "flush-log") ||
      !value.record_sampling_clearance(10, at(240), "quality", "clearance-1") ||
      !value.authorize_restoration(11, at(245), "manager", "restore-1") ||
      !value.record_valve_operation(12, at(250), "operator", valve, false, "valve-open") ||
      !value.restore_service(13, at(260), "field", "pressure-restored")) {
    std::abort();
  }
  return std::move(value);
}

void test_compliance_packet_build_and_verification() {
  auto incident = restored_incident_fixture();
  breakwater::ComplianceInputs inputs;
  inputs.incident = &incident;
  inputs.affected_population = 12500;
  inputs.affected_facilities = 1;
  const breakwater::ComplianceBuilder builder;
  const auto generated = breakwater::Timestamp::parse("2026-06-27T14:00:00Z").value();
  const auto packet = builder.build(inputs, generated, "compliance-manager");
  expect(packet.has_value(), "restored incident produces compliance packet");
  if (!packet) return;
  expect(packet.value().metrics.event_count == incident.events().size(),
         "packet metric counts event chronology");
  expect(packet.value().metrics.minutes_to_verification == 5.0,
         "packet computes verification response time");
  expect(packet.value().metrics.minutes_to_isolation == 25.0,
         "packet computes isolation response time");
  expect(packet.value().metrics.repair_duration_minutes == 60.0,
         "packet computes repair duration");
  expect(packet.value().chronology.size() == incident.events().size(),
         "packet includes complete chronology");
  expect(!packet.value().evidence.empty(), "packet includes evidence manifest");
  expect(packet.value().sha256.size() == 64, "packet contains SHA-256 digest");
  expect(breakwater::verify_compliance_packet(packet.value()),
         "fresh compliance packet verifies");

  auto tampered = packet.value();
  tampered.metrics.event_count += 1;
  expect(!breakwater::verify_compliance_packet(tampered),
         "field mutation invalidates canonical packet");
  tampered = packet.value();
  tampered.sha256[0] = tampered.sha256[0] == '0' ? '1' : '0';
  expect(!breakwater::verify_compliance_packet(tampered),
         "digest mutation is detected");
}

void test_compliance_policy_requires_expected_state() {
  auto incident = restored_incident_fixture();
  breakwater::ComplianceInputs inputs;
  inputs.incident = &incident;
  breakwater::CompliancePolicy policy;
  policy.require_closed_incident = true;
  const breakwater::ComplianceBuilder strict(policy);
  const auto generated = breakwater::Timestamp::parse("2026-06-27T14:00:00Z").value();
  expect(!strict.build(inputs, generated, "compliance-manager"),
         "strict packet policy rejects merely restored incident");
  expect(incident.close(14, generated.add_seconds(-60), "compliance-manager", "packet-ref"),
         "fixture incident closes");
  expect(strict.build(inputs, generated, "compliance-manager"),
         "strict packet policy accepts closed incident");
}

void test_file_storage_and_incident_repository() {
  const std::filesystem::path root = "build/test-storage-repository";
  std::error_code cleanup_error;
  std::filesystem::remove_all(root, cleanup_error);
  breakwater::StoragePolicy policy;
  policy.fsync_files = false;
  const breakwater::IncidentFileRepository repository(root, policy);
  const auto id = breakwater::IncidentId::parse("stored-incident").value();
  const auto pipe = breakwater::PipeId::parse("main-2").value();
  const auto base = breakwater::Timestamp::parse("2026-06-27T09:00:00Z").value();
  auto incident = breakwater::IncidentCase::report(
      id, pipe, breakwater::IncidentSeverity::moderate, base, "dispatcher", "CALL-STORAGE",
      "stored main break");
  if (!incident) std::abort();
  expect(repository.create(incident.value()), "incident repository creates journal atomically");
  expect(!repository.create(incident.value()), "incident repository rejects duplicate create");
  auto loaded = repository.load(id);
  expect(loaded && loaded.value().snapshot().version == 1,
         "created incident loads at expected version");
  static_cast<void>(incident.value().take_uncommitted_events());
  expect(incident.value().field_verify(1, base.add_seconds(60), "field", "evidence-store",
                                       "break confirmed"),
         "stored fixture receives next event");
  const auto pending = incident.value().take_uncommitted_events();
  expect(repository.append(id, 1, pending), "contiguous event batch appends atomically");
  expect(!repository.append(id, 1, pending), "stale repository version is rejected");
  loaded = repository.load(id);
  expect(loaded && loaded.value().snapshot().state == breakwater::IncidentState::verified,
         "appended journal replays updated state");
  const auto listed = repository.list();
  expect(listed && listed.value().size() == 1 && listed.value().front() == id,
         "repository lists stored incident ids");
  const auto export_path = root / "exports" / "incident.bwj";
  expect(repository.export_journal(id, export_path), "repository exports verified journal");
  expect(breakwater::read_binary_file(export_path, 1024 * 1024),
         "exported journal is readable");
  std::filesystem::remove_all(root, cleanup_error);
}

void test_bounded_file_helpers() {
  const std::filesystem::path root = "build/test-storage-files";
  std::error_code cleanup_error;
  std::filesystem::remove_all(root, cleanup_error);
  const auto path = root / "nested" / "record.txt";
  expect(breakwater::atomic_write_text(path, "first", true, false),
         "atomic text write creates parent directory");
  const auto first = breakwater::read_text_file(path, 100);
  expect(first && first.value() == "first", "text helper reads complete content");
  expect(breakwater::atomic_write_text(path, "replacement", true, false),
         "atomic text write replaces destination");
  const auto replacement = breakwater::read_text_file(path, 100);
  expect(replacement && replacement.value() == "replacement",
         "replacement content is visible");
  expect(!breakwater::read_binary_file(path, 2), "binary read enforces file size limit");
  const std::array<std::uint8_t, 3> with_nul{'a', 0, 'b'};
  expect(breakwater::atomic_write_file(root / "nul.txt", with_nul, true, false),
         "binary helper writes NUL fixture");
  expect(!breakwater::read_text_file(root / "nul.txt", 100),
         "text helper rejects embedded NUL");
  expect(!breakwater::read_binary_file(root / "missing", 100),
         "read helper reports missing file");
  std::filesystem::remove_all(root, cleanup_error);
}

int invoke_cli(
    const std::vector<std::string>& arguments, std::ostringstream& output,
    std::ostringstream& error) {
  std::vector<const char*> argv;
  argv.reserve(arguments.size());
  for (const std::string& argument : arguments) argv.push_back(argument.c_str());
  return breakwater::run_cli(static_cast<int>(argv.size()), argv.data(), output, error);
}

void test_cli_asset_planning_and_hydraulic_commands() {
  const std::filesystem::path root = "build/test-cli-assets";
  std::error_code cleanup_error;
  std::filesystem::remove_all(root, cleanup_error);
  const auto asset_path = root / "district.assets";
  expect(breakwater::atomic_write_text(asset_path, network_fixture(), true, false),
         "CLI asset fixture writes");
  std::ostringstream output;
  std::ostringstream error;
  expect(invoke_cli({"breakwater", "validate-assets", asset_path.string()}, output, error) == 0,
         "validate-assets command succeeds");
  expect(output.str().find("valid=true") != std::string::npos &&
             output.str().find("pipes=2") != std::string::npos,
         "validate-assets reports network counts");
  output.str("");
  error.str("");
  expect(invoke_cli({"breakwater", "plan-isolation", asset_path.string(), "main-2",
                     "2027-06-27T09:00:00Z"}, output, error) == 0,
         "plan-isolation command succeeds");
  expect(output.str().find("plans=") != std::string::npos &&
             output.str().find("valve-1") != std::string::npos,
         "plan-isolation prints ranked closure details");
  output.str("");
  error.str("");
  expect(invoke_cli({"breakwater", "screen-hydraulics", asset_path.string(), "main-1"},
                    output, error) == 0,
         "screen-hydraulics command succeeds");
  expect(output.str().find("unsupplied_demand_lps=20.75") != std::string::npos,
         "hydraulic command reports outage demand");
  std::filesystem::remove_all(root, cleanup_error);
}

void test_cli_journal_hash_and_usage_commands() {
  const std::filesystem::path root = "build/test-cli-journal";
  std::error_code cleanup_error;
  std::filesystem::remove_all(root, cleanup_error);
  const auto journal = breakwater::encode_journal(short_incident_stream());
  if (!journal) std::abort();
  const auto path = root / "incident.bwj";
  expect(breakwater::atomic_write_file(path, journal.value(), true, false),
         "CLI journal fixture writes");
  std::ostringstream output;
  std::ostringstream error;
  expect(invoke_cli({"breakwater", "journal-inspect", path.string()}, output, error) == 0,
         "journal-inspect command succeeds");
  expect(output.str().find("events=3") != std::string::npos &&
             output.str().find("state=triaged") != std::string::npos,
         "journal-inspect reports replayed state");
  output.str("");
  error.str("");
  expect(invoke_cli({"breakwater", "hash", path.string()}, output, error) == 0,
         "hash command succeeds");
  expect(output.str().size() > 64 && output.str().find(path.string()) != std::string::npos,
         "hash command prints digest and path");
  output.str("");
  error.str("");
  expect(invoke_cli({"breakwater", "unknown"}, output, error) == 2,
         "unknown command returns usage exit code");
  expect(error.str().find("usage:") != std::string::npos,
         "unknown command prints usage to error stream");
  std::filesystem::remove_all(root, cleanup_error);
}

breakwater::CustomerAccount customer_fixture(
    std::string id, breakwater::CustomerClass customer_class,
    const breakwater::NodeId& node, bool vulnerable = false) {
  breakwater::CustomerAccount customer;
  customer.id = std::move(id);
  customer.name = "Account " + customer.id;
  customer.customer_class = customer_class;
  customer.service_node = node;
  customer.occupants = customer_class == breakwater::CustomerClass::hospital ? 250 : 4;
  customer.medically_vulnerable = vulnerable;
  customer.contacts.push_back(breakwater::ContactEndpoint{
      "sms-1", breakwater::ContactChannel::sms, "+15550100", "en", true, true, 1});
  customer.contacts.push_back(breakwater::ContactEndpoint{
      "email-1", breakwater::ContactChannel::email, "ops@example.invalid", "ur", true, true, 2});
  return customer;
}

void test_customer_impact_prioritization() {
  const auto affected = breakwater::NodeId::parse("junction-a").value();
  const auto unaffected = breakwater::NodeId::parse("source-a").value();
  breakwater::CustomerRegistry registry;
  expect(registry.add(customer_fixture("hospital", breakwater::CustomerClass::hospital,
                                       affected)),
         "hospital customer registers");
  expect(registry.add(customer_fixture("resident", breakwater::CustomerClass::residential,
                                       affected, true)),
         "vulnerable resident registers");
  expect(registry.add(customer_fixture("outside", breakwater::CustomerClass::commercial,
                                       unaffected)),
         "unaffected customer registers");
  breakwater::AdvisoryBoundary boundary;
  boundary.nodes.insert(affected);
  boundary.zones.insert(breakwater::ZoneId::parse("central").value());
  boundary.estimated_population = 254;
  boundary.interrupted_demand = breakwater::DemandLitresPerSecond(10.0);
  const auto impact = registry.assess(boundary);
  expect(impact.has_value(), "customer impact assessment succeeds");
  expect(impact && impact.value().affected_accounts == 2,
         "impact includes only boundary service nodes");
  expect(impact && impact.value().estimated_people == 254,
         "impact aggregates account occupants");
  expect(impact && impact.value().customers.front().customer_id == "hospital",
         "hospital is ranked before residential account");
  expect(impact && impact.value().customers.front().priority ==
                       breakwater::ImpactPriority::critical,
         "hospital receives critical priority");
  expect(!registry.add(customer_fixture("hospital", breakwater::CustomerClass::hospital,
                                        affected)),
         "duplicate customer id is rejected");
}

void test_notification_preparation_delivery_and_retry() {
  const auto affected = breakwater::NodeId::parse("junction-a").value();
  breakwater::CustomerRegistry registry;
  expect(registry.add(customer_fixture("hospital", breakwater::CustomerClass::hospital,
                                       affected)),
         "notification customer registers");
  breakwater::AdvisoryBoundary boundary;
  boundary.nodes.insert(affected);
  boundary.zones.insert(breakwater::ZoneId::parse("central").value());
  boundary.estimated_population = 250;
  boundary.interrupted_demand = breakwater::DemandLitresPerSecond(10.0);
  const auto impact = registry.assess(boundary);
  if (!impact) std::abort();

  breakwater::AdvisoryService service;
  auto advisory_result = advisory_fixture(service);
  if (!advisory_result) std::abort();
  auto advisory = std::move(advisory_result).value();
  const auto queued = breakwater::Timestamp::parse("2026-06-27T09:10:00Z").value();
  expect(service.add_notice(advisory, queued, "communications", "Boil water",
                            "Boil water before consumption.",
                            {breakwater::AudienceKind::all_customers}, "main break"),
         "notification advisory notice is added");
  expect(service.issue(advisory, queued.add_seconds(60), "authority", "authorized"),
         "notification advisory is issued");
  breakwater::NotificationLedger ledger;
  const auto messages = ledger.prepare(
      advisory, impact.value(), "Boil water advisory",
      {{"en", "Boil water before drinking."}, {"ur", "Pani ubal kar istemal karein."}}, queued);
  expect(messages.has_value(), "notification batch is prepared");
  expect(messages && messages.value().size() == 2,
         "one verified endpoint per channel is selected");
  const auto duplicate = ledger.prepare(
      advisory, impact.value(), "Boil water advisory",
      {{"en", "Boil water before drinking."}}, queued);
  expect(duplicate && duplicate.value().empty(), "same notice revision is deduplicated");
  if (!messages || messages.value().empty()) return;
  const auto& id = messages.value().front().id;
  expect(ledger.record_attempt(id, queued.add_seconds(30), breakwater::DeliveryState::failed,
                               "provider-1", "temporary carrier error"),
         "failed delivery attempt is recorded");
  expect(ledger.retryable(queued.add_seconds(60)).empty(),
         "failed message is not retryable before delay");
  expect(ledger.retryable(queued.add_seconds(16 * 60)).size() == 1,
         "failed message becomes retryable after delay");
  expect(ledger.record_attempt(id, queued.add_seconds(17 * 60), breakwater::DeliveryState::sent,
                               "provider-2", "accepted"),
         "retry can move message back to sent");
  expect(ledger.acknowledge(id, queued.add_seconds(20 * 60), "hospital-operator"),
         "sent critical message can be acknowledged");
  expect(!ledger.record_attempt(id, queued.add_seconds(21 * 60),
                                breakwater::DeliveryState::delivered, "provider-2", "late"),
         "acknowledged message is terminal");
}

void test_telemetry_statistics_and_pressure_loss() {
  const auto node = breakwater::NodeId::parse("junction-a").value();
  const auto calibrated = breakwater::Timestamp::parse("2026-01-01T00:00:00Z").value();
  const auto expires = breakwater::Timestamp::parse("2027-01-01T00:00:00Z").value();
  const auto base = breakwater::Timestamp::parse("2026-06-27T08:00:00Z").value();
  breakwater::Sensor sensor;
  sensor.id = "pressure-central-1";
  sensor.kind = breakwater::SensorKind::pressure_kpa;
  sensor.node_id = node;
  sensor.minimum_value = 0.0;
  sensor.maximum_value = 1000.0;
  sensor.accuracy = 2.0;
  sensor.expected_interval_seconds = 300;
  sensor.calibrated_at = calibrated;
  sensor.calibration_expires_at = expires;
  breakwater::TelemetryStore store;
  expect(store.register_sensor(sensor), "pressure sensor registers");
  std::vector<breakwater::Observation> observations;
  observations.push_back({sensor.id, base, 310.0, breakwater::ObservationQuality::good, 1});
  observations.push_back({sensor.id, base.add_seconds(300), 305.0,
                          breakwater::ObservationQuality::good, 2});
  observations.push_back({sensor.id, base.add_seconds(600), 300.0,
                          breakwater::ObservationQuality::good, 3});
  observations.push_back({sensor.id, base.add_seconds(1200), 50.0,
                          breakwater::ObservationQuality::good, 4});
  observations.push_back({sensor.id, base.add_seconds(1500), 45.0,
                          breakwater::ObservationQuality::good, 5});
  observations.push_back({sensor.id, base.add_seconds(1800), 40.0,
                          breakwater::ObservationQuality::good, 6});
  expect(store.ingest_batch(observations, base.add_seconds(1900)),
         "telemetry batch ingests atomically");
  const auto statistics = store.statistics(sensor.id, base, base.add_seconds(1800));
  expect(statistics && statistics.value().accepted_count == 6,
         "statistics counts accepted observations");
  expect(statistics && statistics.value().minimum == 40.0 &&
                         statistics.value().maximum == 310.0,
         "statistics retain observed extrema");
  breakwater::PressureLossPolicy policy;
  policy.persistence_seconds = 600;
  const auto evidence = store.detect_pressure_loss(
      {sensor.id}, base, base.add_seconds(600), base.add_seconds(1200),
      base.add_seconds(1800), policy);
  expect(evidence && evidence.value().confirmed,
         "sustained pressure drop confirms loss evidence");
  expect(evidence && evidence.value().confirming_sensors.size() == 1,
         "pressure evidence names confirming sensor");
}

void test_telemetry_rejects_duplicates_and_bad_batches_atomically() {
  const auto node = breakwater::NodeId::parse("junction-a").value();
  const auto calibrated = breakwater::Timestamp::parse("2026-01-01T00:00:00Z").value();
  const auto expires = breakwater::Timestamp::parse("2027-01-01T00:00:00Z").value();
  const auto now = breakwater::Timestamp::parse("2026-06-27T08:00:00Z").value();
  breakwater::Sensor sensor{
      "pressure-2", breakwater::SensorKind::pressure_kpa, node, std::nullopt,
      0.0, 1000.0, 2.0, 300, calibrated, expires, true};
  breakwater::TelemetryStore store;
  expect(store.register_sensor(sensor), "second pressure sensor registers");
  const breakwater::Observation first{
      sensor.id, now, 300.0, breakwater::ObservationQuality::good, 1};
  expect(store.ingest(first, now), "first observation ingests");
  expect(!store.ingest(first, now), "duplicate observation is rejected");
  std::vector<breakwater::Observation> batch{
      {sensor.id, now.add_seconds(300), 290.0, breakwater::ObservationQuality::good, 2},
      {"missing-sensor", now.add_seconds(600), 280.0,
       breakwater::ObservationQuality::good, 3}};
  expect(!store.ingest_batch(batch, now.add_seconds(700)), "invalid telemetry batch fails");
  expect(store.observations().at(sensor.id).size() == 1,
         "failed telemetry batch leaves store unchanged");
}

void test_incident_risk_assessment_escalates_health_and_hospital_impacts() {
  const auto network = breakwater::parse_asset_network(network_fixture());
  if (!network) std::abort();
  const auto& pipe = network.value().pipes().at(breakwater::PipeId::parse("main-2").value());
  auto assessment = break_assessment_fixture(pipe);
  assessment.leak_rate_lps = 180.0;
  assessment.active_contamination_path = true;
  breakwater::HydraulicScreen hydraulic;
  hydraulic.unsupplied_demand = breakwater::DemandLitresPerSecond(400.0);
  breakwater::ImpactSummary impact;
  impact.estimated_people = 80000;
  impact.critical_accounts = 5;
  breakwater::RiskInputs inputs;
  inputs.pipe = &pipe;
  inputs.break_assessment = &assessment;
  inputs.hydraulic = &hydraulic;
  inputs.customer_impact = &impact;
  inputs.critical_facilities = 3;
  inputs.traffic_lanes_closed = 2;
  inputs.hospital_supply_at_risk = true;
  inputs.contamination_path_confirmed = true;
  inputs.flooding_structures = true;
  inputs.erosion_or_sinkhole = true;
  inputs.mutual_aid_available = true;
  inputs.current_storage_hours = 2.0;
  const breakwater::IncidentRiskAssessor assessor;
  const auto risk = assessor.assess(inputs);
  expect(risk.has_value(), "complete risk inputs are assessed");
  expect(risk && risk.value().tier == breakwater::ResponseTier::major_incident,
         "combined health and hospital impact reaches major incident tier");
  expect(risk && risk.value().factors.size() == 10,
         "risk assessment exposes every weighted factor");
  expect(risk && risk.value().mutual_aid_recommended,
         "major incident recommends available mutual aid");
  expect(risk && !risk.value().required_controls.empty(),
         "risk assessment derives operational controls");
}

void test_incident_risk_validation_and_routine_tier() {
  const auto network = breakwater::parse_asset_network(network_fixture());
  if (!network) std::abort();
  const auto& pipe = network.value().pipes().at(breakwater::PipeId::parse("main-2").value());
  auto assessment = break_assessment_fixture(pipe);
  assessment.leak_rate_lps = 1.0;
  assessment.surface = breakwater::SurfaceKind::verge;
  assessment.traffic_lanes_affected = 0.0;
  assessment.active_contamination_path = false;
  breakwater::RiskInputs inputs;
  inputs.pipe = &pipe;
  inputs.break_assessment = &assessment;
  inputs.current_storage_hours = 24.0;
  const breakwater::IncidentRiskAssessor assessor;
  const auto risk = assessor.assess(inputs);
  expect(risk && risk.value().tier == breakwater::ResponseTier::routine,
         "small low-impact break remains routine tier");
  inputs.pipe = nullptr;
  expect(!assessor.assess(inputs), "missing pipe is rejected by risk assessor");
  breakwater::RiskPolicy invalid_policy;
  invalid_policy.maximum_population = 0.0;
  const breakwater::IncidentRiskAssessor invalid(invalid_policy);
  inputs.pipe = &pipe;
  expect(!invalid.assess(inputs), "invalid risk policy is rejected");
}

void test_operations_coordinator_builds_cross_domain_response() {
  const auto network = breakwater::parse_asset_network(network_fixture());
  if (!network) std::abort();
  breakwater::CustomerRegistry customers;
  const auto affected = breakwater::NodeId::parse("junction-a").value();
  expect(customers.add(customer_fixture("hospital", breakwater::CustomerClass::hospital,
                                        affected)),
         "operations customer registers");
  auto crew = crew_fixture("crew-response", 0.0);
  crew.skills.insert(breakwater::CrewSkill::sampling);
  crew.skills.insert(breakwater::CrewSkill::traffic_control);
  crew.skills.insert(breakwater::CrewSkill::confined_space);
  crew.skills.insert(breakwater::CrewSkill::disinfection);
  crew.equipment.insert("sampling-kit");
  crew.equipment.insert("traffic-control-kit");
  crew.equipment.insert("dewatering-pump");
  crew.equipment.insert("trench-shoring");
  crew.equipment.insert("pipe-cutter");
  breakwater::BreakReport report;
  report.incident_id = breakwater::IncidentId::parse("ops-incident").value();
  report.suspected_pipe = breakwater::PipeId::parse("main-2").value();
  report.reported_at = breakwater::Timestamp::parse("2026-06-27T08:00:00Z").value();
  report.reported_by = "dispatcher";
  report.external_reference = "CALL-OPS-1";
  report.reported_location = {150.0, 0.0};
  report.suspected_failure = breakwater::FailureMode::circumferential_crack;
  report.surface = breakwater::SurfaceKind::roadway;
  report.estimated_leak_lps = 45.0;
  report.defect_length_mm = 100.0;
  report.burial_depth_metres = 1.5;
  report.traffic_lanes_affected = 1.0;
  report.contamination_path = true;
  report.description = "water surfacing through eastbound lane";
  breakwater::ResponsePlanningOptions options;
  options.evaluated_at = report.reported_at.add_seconds(300);
  options.mutual_aid_available = true;
  options.zone_storage_hours = 8.0;
  const breakwater::OperationsCoordinator coordinator;
  const auto response = coordinator.plan_initial_response(
      report, network.value(), customers, {crew}, options);
  expect(response.has_value(), "operations coordinator produces response plan");
  if (!response) return;
  expect(!response.value().isolation_search.plans.empty(),
         "response includes ranked isolation search");
  expect(response.value().hydraulic.unsupplied_demand.value() > 0.0,
         "response simulates selected isolation hydraulics");
  expect(response.value().customer_impact.affected_accounts == 1,
         "response assesses affected customer accounts");
  expect(response.value().repair_plan.recommended_index.has_value(),
         "response includes feasible repair recommendation");
  expect(response.value().work_packages.size() == 4,
         "response creates verification, isolation, repair, and sampling work");
  expect(response.value().advisory_draft.has_value(),
         "contamination path creates precautionary advisory draft");
  expect(!response.value().risk.factors.empty(), "response includes transparent risk factors");
}

void test_operations_handover_restoration_and_review() {
  const auto network = breakwater::parse_asset_network(network_fixture());
  if (!network) std::abort();
  auto incident = restored_incident_fixture();
  breakwater::HydraulicAnalyzer analyzer;
  const auto hydraulic = analyzer.screen(network.value(), {});
  if (!hydraulic) std::abort();
  const breakwater::OperationsCoordinator coordinator;
  const auto readiness = coordinator.assess_restoration(
      incident, network.value(), hydraulic.value(), nullptr, nullptr);
  expect(readiness && readiness.value().ready,
         "restored incident with normal hydraulics is restoration-ready");
  const auto handover = coordinator.build_handover(
      incident, nullptr, nullptr,
      breakwater::Timestamp::parse("2026-06-27T14:00:00Z").value());
  expect(handover.has_value(), "shift handover builds from incident state");
  expect(handover && handover.value().summary.find("restored") != std::string::npos,
         "handover summary names current incident state");

  breakwater::ComplianceInputs inputs;
  inputs.incident = &incident;
  const breakwater::ComplianceBuilder builder;
  const auto generated = breakwater::Timestamp::parse("2026-06-27T14:00:00Z").value();
  const auto packet = builder.build(inputs, generated, "compliance-manager");
  if (!packet) std::abort();
  const auto review = coordinator.review(packet.value(), generated.add_seconds(3600));
  expect(review.has_value(), "after-action review builds from verified packet");
  expect(review && !review.value().strengths.empty(),
         "after-action review recognizes timely response strengths");
  auto tampered = packet.value();
  tampered.sha256[0] = '0';
  expect(!coordinator.review(tampered, generated.add_seconds(3600)),
         "after-action review rejects tampered compliance packet");
}

void test_restoration_plan_and_execution_holds() {
  const auto network = breakwater::parse_asset_network(network_fixture());
  const auto target = breakwater::PipeId::parse("main-2");
  const auto now = breakwater::Timestamp::parse("2026-06-27T14:00:00Z");
  if (!network || !target || !now) std::abort();
  const breakwater::IsolationPlanner isolation_planner;
  const auto isolation = isolation_planner.plan(network.value(), target.value(), now.value());
  if (!isolation) std::abort();
  const breakwater::HydraulicAnalyzer hydraulic_analyzer;
  const auto restored = hydraulic_analyzer.screen(network.value(), {});
  if (!restored) std::abort();
  const auto incident = breakwater::IncidentId::parse("restoration-incident").value();
  const breakwater::RestorationPlanner planner;
  const auto plan = planner.plan(
      incident, network.value(), isolation.value().plans.front(), restored.value(), now.value());
  expect(plan.has_value(), "restoration plan is generated");
  if (!plan) return;
  expect(plan.value().steps.front().kind == breakwater::RestorationStepKind::verify_repair,
         "restoration begins with repair verification");
  expect(plan.value().steps.back().kind == breakwater::RestorationStepKind::release_zone,
         "restoration ends with zone release");
  expect(!plan.value().pressure_monitor_nodes.empty(),
         "restoration identifies pressure monitoring nodes");
  expect(breakwater::render_restoration_plan(plan.value()).find(
             "BREAKWATER-RESTORATION-PLAN|1") == 0,
         "restoration plan renders stable format header");

  const breakwater::RestorationExecutor executor;
  auto progress = executor.begin(plan.value());
  expect(progress.has_value(), "restoration execution begins");
  if (!progress) return;
  expect(executor.start_step(progress.value(), now.value(), "field-lead"),
         "repair verification step starts");
  expect(executor.complete_step(progress.value(), now.value(), "field-lead", "repair-check"),
         "zero-duration verification step completes with evidence");
  const auto valve_start = now.value().add_seconds(60);
  expect(executor.start_step(progress.value(), valve_start, "valve-operator"),
         "valve reopen step starts");
  expect(!executor.complete_step(progress.value(), valve_start.add_seconds(30),
                                 "valve-operator", "valve-open-photo"),
         "valve step cannot complete before settle duration");
  expect(executor.complete_step(progress.value(), valve_start.add_seconds(300),
                                "valve-operator", "valve-open-photo"),
         "valve step completes after settle duration");
  const auto hold_start = valve_start.add_seconds(360);
  expect(executor.start_step(progress.value(), hold_start, "field-lead"),
         "pressure hold step starts");
  breakwater::PressureCheck pressure;
  pressure.observed_at = hold_start.add_seconds(900);
  pressure.maximum_change_kpa_per_minute = 5.0;
  pressure.evidence_id = "pressure-hold-log";
  for (const auto& node : plan.value().pressure_monitor_nodes) {
    pressure.pressures[node] = breakwater::PressureKpa(250.0);
  }
  expect(executor.complete_step(progress.value(), hold_start.add_seconds(900), "field-lead",
                                "pressure-hold-log", pressure),
         "stable pressure hold completes");
  const auto inspect_start = hold_start.add_seconds(960);
  expect(executor.start_step(progress.value(), inspect_start, "repair-lead"),
         "leak inspection starts");
  expect(executor.place_hold(progress.value(), inspect_start.add_seconds(10), "repair-lead",
                             "seepage observed", "seepage-photo"),
         "visible issue places restoration on hold");
  expect(!executor.start_step(progress.value(), inspect_start.add_seconds(20), "repair-lead"),
         "held restoration cannot advance");
  expect(executor.release_hold(progress.value(), inspect_start.add_seconds(30), "duty-manager",
                               "AUTH-HOLD-1"),
         "authorized hold release resets current step");
  expect(!progress.value().held &&
             progress.value().records[progress.value().current_index].state ==
                 breakwater::RestorationStepState::pending,
         "released hold returns step to pending");
  expect(breakwater::validate_restoration_progress(progress.value()),
         "restoration progress invariants remain valid");
  expect(breakwater::render_restoration_progress(progress.value()).find(
             "revision|") != std::string::npos,
         "restoration progress renders revision evidence");
}
}  // namespace

int main() {
  test_identifiers();
  test_timestamps();
  test_numbers_and_coordinates();
  test_evidence();
  test_network_parse_and_trace();
  test_network_rejects_bad_records();
  test_isolation_planning();
  test_isolation_validation_and_limits();
  test_hydraulic_screening();
  test_hydraulic_validation_and_flushing();
  test_dispatch_schedules_qualified_crew_without_overlap();
  test_dispatch_reports_constraints_and_warnings();
  test_dispatch_rejects_invalid_and_duplicate_inputs();
  test_inventory_atomic_reservation_and_release();
  test_inventory_failed_reservation_is_atomic_and_consumption_is_final();
  test_inventory_transfer_adjustment_and_disposition();
  test_sampling_two_round_clearance();
  test_sampling_contamination_and_lifecycle_guards();
  test_advisory_full_lifecycle();
  test_advisory_transition_guards();
  test_incident_full_event_sourced_lifecycle();
  test_incident_guards_conflicts_and_bad_replay();
  test_incident_replay_keeps_valve_attribute_storage_alive();
  test_incident_replay_sessions_are_atomic_and_owned();
  test_journal_round_trip_append_and_replay();
  test_journal_detects_corruption_and_recovers_only_torn_tail();
  test_journal_limits_and_append_conflicts();
  test_repair_planner_ranks_feasible_alternatives();
  test_repair_constraints_and_readiness();
  test_sha256_vectors_and_incremental_updates();
  test_compliance_packet_build_and_verification();
  test_compliance_policy_requires_expected_state();
  test_file_storage_and_incident_repository();
  test_bounded_file_helpers();
  test_cli_asset_planning_and_hydraulic_commands();
  test_cli_journal_hash_and_usage_commands();
  test_customer_impact_prioritization();
  test_notification_preparation_delivery_and_retry();
  test_telemetry_statistics_and_pressure_loss();
  test_telemetry_rejects_duplicates_and_bad_batches_atomically();
  test_incident_risk_assessment_escalates_health_and_hospital_impacts();
  test_incident_risk_validation_and_routine_tier();
  test_operations_coordinator_builds_cross_domain_response();
  test_operations_handover_restoration_and_review();
  test_restoration_plan_and_execution_holds();
  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all tests passed\n";
  return EXIT_SUCCESS;
}
