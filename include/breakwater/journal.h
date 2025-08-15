#ifndef BREAKWATER_JOURNAL_H
#define BREAKWATER_JOURNAL_H

#include "breakwater/incident.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace breakwater {

struct JournalLimits {
  std::size_t maximum_journal_bytes{64U * 1024U * 1024U};
  std::size_t maximum_record_bytes{2U * 1024U * 1024U};
  std::size_t maximum_events{100000};
  std::size_t maximum_string_bytes{1024U * 1024U};
  std::size_t maximum_attributes{1000};
  bool allow_truncated_tail{false};
};

struct JournalDecodeResult {
  std::vector<IncidentEvent> events;
  std::size_t bytes_consumed{0};
  std::size_t discarded_tail_bytes{0};
  bool recovered_truncated_tail{false};
  std::vector<std::string> warnings;
};

[[nodiscard]] Result<std::vector<std::uint8_t>> encode_journal(
    const std::vector<IncidentEvent>& events);
[[nodiscard]] Result<JournalDecodeResult> decode_journal(
    std::span<const std::uint8_t> bytes, const JournalLimits& limits = {});
[[nodiscard]] Result<void> append_journal_event(
    std::vector<std::uint8_t>& journal, const IncidentEvent& event,
    const JournalLimits& limits = {});
[[nodiscard]] std::uint32_t crc32(std::span<const std::uint8_t> bytes) noexcept;

}  // namespace breakwater

#endif

