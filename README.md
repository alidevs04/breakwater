# Breakwater Control

Breakwater Control is an offline-first municipal water incident planning service
for utility operations desks. It coordinates the record of a distribution-main
failure from the first field report through valve isolation, hydraulic screening,
repair crew dispatch, material allocation, boil-water advisory management,
water-quality sampling, phased restoration, and compliance closeout. It is built
as a dependency-free C++20 executable so a utility can run it on an isolated
operations workstation or in a controlled container without a package registry,
database service, or internet connection.

The project is not a valve-control system. Every closure and restoration step is
a proposed or recorded operator action; physical work still requires qualified
utility personnel, local procedures, and required regulatory authorization.

## Build and test

On Linux, macOS, or MSYS2 with GNU Make and a C++20 compiler:

```sh
make clean
make release
make test
```

The build treats conversion, shadowing, and common warning classes as errors.
`build/breakwater` is the operator CLI and `build/breakwater_tests` is the
dependency-free behavioral test executable. Run `build/breakwater help` for the
available import, planning, incident, and reporting commands.

## Operational data

Asset snapshots and incident journals use documented, checksummed formats. Input
is parsed with explicit size, count, numeric, and relationship limits before it
enters planning logic. Example records describe a fictional regional utility and
are suitable for local evaluation; an operator supplies their own exported asset
and incident files in deployment. See `docs/formats.md` for the format contract
and `docs/operations_runbook.md` for operating and recovery procedures.

Useful first-run commands are:

```sh
build/breakwater validate-assets examples/district.assets
build/breakwater plan-isolation examples/district.assets main-2 2027-06-27T09:00:00Z
build/breakwater screen-hydraulics examples/district.assets main-1
build/breakwater journal-inspect path/to/incident.bwj
build/breakwater hash path/to/compliance.json
```

`validate-assets` performs record validation and graph finalization, proving that
pipe endpoints, zones, valves, facilities, and source connectivity are coherent.
`plan-isolation` performs a bounded valve cut-set search and ranks feasible plans
by interrupted demand, critical facilities, valve effort, exercise history, and
control-valve risk. Hydraulic screening evaluates a closure state before approval.

## Application architecture

Public headers under `include/breakwater` separate the asset graph, isolation and
hydraulic analysis, repair engineering, crew dispatch, stock reservations,
customer impact, advisory notification, sampling custody, incident events,
telemetry, restoration, and compliance reporting. `OperationsCoordinator`
composes these services into initial response, restoration gate, shift handover,
and after-action workflows. Algorithms return typed errors and explicit blockers;
they do not represent an infeasible plan as an empty success.

Incident state is event sourced. The journal bounds every count and length,
checks CRC32 per event, requires contiguous sequences, and replays decoded events
through the same transition rules used by live commands. File storage uses
same-directory temporary files and atomic replacement. Recovery may discard only
an incomplete final record; checksum corruption in a complete record is fatal.

Compliance packets contain deterministic chronology, evidence, timing metrics,
exceptions, and declarations. Their canonical representation is protected by the
dependency-free SHA-256 implementation and is verified before after-action review.

## Verification

The behavioral suite covers graph import, cut-set search, hydraulic simulation,
flushing, scheduling, inventory transactions, sampling, advisories, event replay,
journal corruption, storage, repair readiness, notifications, telemetry, risk,
restoration, CLI behavior, and compliance integrity. On a supported GCC or Clang
host, run sanitizer verification with:

```sh
make sanitize
```

Fuzz testing configuration is under `.clusterfuzzlite/`. The network and incident
journal targets exercise parsing, graph traversal, replay, and serialization with
representative asset and journal corpora.

The Docker image installs pinned compiler and Make packages, builds the release
executable, and runs the behavioral suite. Runtime operations need no network,
credentials, package manager, or external database.
