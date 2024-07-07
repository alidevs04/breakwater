#!/bin/bash -eu

ROOT="${SRC:-$(pwd)}"
mkdir -p "$OUT"

COMMON_SOURCES=(
  "$ROOT/src/core.cc"
  "$ROOT/src/network.cc"
)

"$CXX" $CXXFLAGS -std=c++20 -I"$ROOT/include" \
  "$ROOT/fuzz/network_fuzzer.cc" "${COMMON_SOURCES[@]}" \
  $LIB_FUZZING_ENGINE -o "$OUT/network_fuzzer"

"$CXX" $CXXFLAGS -std=c++20 -I"$ROOT/include" \
  "$ROOT/fuzz/incident_journal_fuzzer.cc" \
  "$ROOT/src/core.cc" "$ROOT/src/incident.cc" "$ROOT/src/journal.cc" \
  $LIB_FUZZING_ENGINE -o "$OUT/incident_journal_fuzzer"
