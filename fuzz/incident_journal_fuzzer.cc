#include "breakwater/incident.h"
#include "breakwater/journal.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size) {
  constexpr std::size_t maximum_fuzz_input = 4U * 1024U * 1024U;
  if (size > maximum_fuzz_input) return 0;

  breakwater::JournalLimits limits;
  limits.maximum_journal_bytes = maximum_fuzz_input;
  limits.maximum_record_bytes = 512U * 1024U;
  limits.maximum_events = 2000;
  limits.maximum_string_bytes = 128U * 1024U;
  limits.maximum_attributes = 200;
  limits.allow_truncated_tail = size > 0U && (data[0] & 1U) != 0U;
  const auto decoded = breakwater::decode_journal(
      std::span<const std::uint8_t>(data, size), limits);
  if (!decoded || decoded.value().events.empty()) return 0;

  const auto replayed = breakwater::IncidentCase::replay(decoded.value().events);
  if (!replayed) return 0;

  std::vector<std::vector<breakwater::IncidentEvent>> sessions;
  std::size_t cursor = 0;
  std::size_t selector = 0;
  while (cursor < decoded.value().events.size()) {
    const std::size_t remaining = decoded.value().events.size() - cursor;
    const std::uint8_t control = size == 0U ? 0U : data[selector++ % size];
    const std::size_t width = 1U + static_cast<std::size_t>(control) % remaining;
    sessions.emplace_back(decoded.value().events.begin() + static_cast<std::ptrdiff_t>(cursor),
                          decoded.value().events.begin() +
                              static_cast<std::ptrdiff_t>(cursor + width));
    cursor += width;
  }

  const auto session_replay = breakwater::IncidentCase::replay_sessions(sessions);
  if (!session_replay ||
      session_replay.value().snapshot().version != replayed.value().snapshot().version ||
      session_replay.value().events() != replayed.value().events()) {
    __builtin_trap();
  }

  std::vector<std::vector<breakwater::IncidentEvent>> persisted_sessions;
  persisted_sessions.reserve(sessions.size());
  for (const auto& session : sessions) {
    const auto batch_bytes = breakwater::encode_journal(session);
    if (!batch_bytes) return 0;
    const auto batch = breakwater::decode_journal(batch_bytes.value(), limits);
    if (!batch) return 0;
    persisted_sessions.push_back(batch.value().events);
  }
  const auto persisted_replay =
      breakwater::IncidentCase::replay_sessions(persisted_sessions);
  if (!persisted_replay ||
      persisted_replay.value().snapshot().version != replayed.value().snapshot().version) {
    __builtin_trap();
  }

  const auto encoded = breakwater::encode_journal(replayed.value().events());
  if (encoded) static_cast<void>(breakwater::decode_journal(encoded.value(), limits));
  return 0;
}
