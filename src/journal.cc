#include "breakwater/journal.h"

#include <array>
#include <limits>

namespace breakwater {
namespace {

constexpr std::array<std::uint8_t, 8> journal_magic{
    'B', 'W', 'J', 'O', 'U', 'R', 'N', '1'};
constexpr std::uint16_t journal_version = 1;
constexpr std::size_t journal_header_size = 16;
constexpr std::size_t record_header_size = 8;

class Writer {
 public:
  void u16(const std::uint16_t value) {
    bytes_.push_back(static_cast<std::uint8_t>(value & 0xffU));
    bytes_.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
  }

  void u32(const std::uint32_t value) {
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
      bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
  }

  void u64(const std::uint64_t value) {
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
      bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
  }

  void i64(const std::int64_t value) { u64(static_cast<std::uint64_t>(value)); }

  Result<void> text(const std::string_view value) {
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
      return Error{ErrorCode::limit_exceeded, "journal string exceeds encoding limit"};
    }
    u32(static_cast<std::uint32_t>(value.size()));
    bytes_.insert(bytes_.end(), value.begin(), value.end());
    return {};
  }

  void raw(const std::span<const std::uint8_t> value) {
    bytes_.insert(bytes_.end(), value.begin(), value.end());
  }

  [[nodiscard]] std::vector<std::uint8_t> take() { return std::move(bytes_); }

 private:
  std::vector<std::uint8_t> bytes_;
};

class Reader {
 public:
  Reader(std::span<const std::uint8_t> bytes, std::size_t base_offset,
         const JournalLimits& limits)
      : bytes_(bytes), base_offset_(base_offset), limits_(limits) {}

  [[nodiscard]] Result<std::uint16_t> u16() {
    if (!available(2)) return truncated("16-bit integer");
    const std::uint16_t value = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes_[position_]) |
        static_cast<std::uint16_t>(bytes_[position_ + 1]) << 8U);
    position_ += 2;
    return value;
  }

  [[nodiscard]] Result<std::uint32_t> u32() {
    if (!available(4)) return truncated("32-bit integer");
    std::uint32_t value = 0;
    for (unsigned index = 0; index < 4U; ++index) {
      value |= static_cast<std::uint32_t>(bytes_[position_ + index]) << (index * 8U);
    }
    position_ += 4;
    return value;
  }

  [[nodiscard]] Result<std::uint64_t> u64() {
    if (!available(8)) return truncated("64-bit integer");
    std::uint64_t value = 0;
    for (unsigned index = 0; index < 8U; ++index) {
      value |= static_cast<std::uint64_t>(bytes_[position_ + index]) << (index * 8U);
    }
    position_ += 8;
    return value;
  }

  [[nodiscard]] Result<std::int64_t> i64() {
    auto value = u64();
    if (!value) return value.error();
    return static_cast<std::int64_t>(value.value());
  }

  [[nodiscard]] Result<std::string> text() {
    auto length = u32();
    if (!length) return length.error();
    if (length.value() > limits_.maximum_string_bytes) {
      return Error{ErrorCode::limit_exceeded, "journal string exceeds configured limit",
                   base_offset_ + position_};
    }
    const std::size_t count = static_cast<std::size_t>(length.value());
    if (!available(count)) return truncated("string payload");
    const char* begin = reinterpret_cast<const char*>(bytes_.data() + position_);
    std::string value(begin, count);
    position_ += count;
    return value;
  }

  [[nodiscard]] std::size_t position() const noexcept { return position_; }
  [[nodiscard]] bool finished() const noexcept { return position_ == bytes_.size(); }

 private:
  [[nodiscard]] bool available(const std::size_t count) const noexcept {
    return count <= bytes_.size() - position_ + 1U;
  }

  [[nodiscard]] Error truncated(const std::string_view field) const {
    return Error{ErrorCode::truncated_input,
                 std::string("journal record is truncated while reading ") + std::string(field),
                 base_offset_ + position_};
  }

  std::span<const std::uint8_t> bytes_;
  std::size_t base_offset_{0};
  const JournalLimits& limits_;
  std::size_t position_{0};
};

[[nodiscard]] Result<std::vector<std::uint8_t>> encode_event(const IncidentEvent& event) {
  if (auto valid = validate_incident_event(event); !valid) return valid.error();
  Writer writer;
  writer.u64(event.sequence);
  writer.u16(static_cast<std::uint16_t>(event.type));
  writer.i64(event.occurred_at.seconds_since_epoch());
  if (auto result = writer.text(event.event_id); !result) return result.error();
  if (auto result = writer.text(event.incident_id.value()); !result) return result.error();
  if (auto result = writer.text(event.actor); !result) return result.error();
  if (auto result = writer.text(event.source); !result) return result.error();
  if (auto result = writer.text(event.correlation_id); !result) return result.error();
  if (event.attributes.size() > std::numeric_limits<std::uint32_t>::max()) {
    return Error{ErrorCode::limit_exceeded, "journal attribute count exceeds encoding limit"};
  }
  writer.u32(static_cast<std::uint32_t>(event.attributes.size()));
  for (const auto& [key, value] : event.attributes) {
    if (auto result = writer.text(key); !result) return result.error();
    if (auto result = writer.text(value); !result) return result.error();
  }
  return writer.take();
}

[[nodiscard]] Result<IncidentEvent> decode_event(
    const std::span<const std::uint8_t> bytes, const std::size_t base_offset,
    const JournalLimits& limits) {
  Reader reader(bytes, base_offset, limits);
  auto sequence = reader.u64();
  auto type_raw = reader.u16();
  auto occurred = reader.i64();
  if (!sequence) return sequence.error();
  if (!type_raw) return type_raw.error();
  if (!occurred) return occurred.error();
  if (type_raw.value() > static_cast<std::uint16_t>(IncidentEventType::incident_cancelled)) {
    return Error{ErrorCode::invalid_format, "journal event type is outside range", base_offset + 8};
  }
  auto event_id = reader.text();
  auto incident_text = reader.text();
  auto actor = reader.text();
  auto source = reader.text();
  auto correlation = reader.text();
  if (!event_id) return event_id.error();
  if (!incident_text) return incident_text.error();
  if (!actor) return actor.error();
  if (!source) return source.error();
  if (!correlation) return correlation.error();
  auto incident_id = IncidentId::parse(incident_text.value());
  if (!incident_id) return incident_id.error();
  auto attribute_count = reader.u32();
  if (!attribute_count) return attribute_count.error();
  if (attribute_count.value() > limits.maximum_attributes) {
    return Error{ErrorCode::limit_exceeded, "journal attribute count exceeds configured limit",
                 base_offset + reader.position()};
  }
  std::map<std::string, std::string> attributes;
  for (std::uint32_t index = 0; index < attribute_count.value(); ++index) {
    auto key = reader.text();
    auto value = reader.text();
    if (!key) return key.error();
    if (!value) return value.error();
    if (!attributes.emplace(std::move(key).value(), std::move(value).value()).second) {
      return Error{ErrorCode::duplicate_record, "journal event repeats an attribute",
                   base_offset + reader.position()};
    }
  }
  if (!reader.finished()) {
    return Error{ErrorCode::invalid_format, "journal event has trailing payload bytes",
                 base_offset + reader.position()};
  }
  IncidentEvent event{
      std::move(event_id).value(), incident_id.value(), sequence.value(),
      static_cast<IncidentEventType>(type_raw.value()), Timestamp(occurred.value()),
      std::move(actor).value(), std::move(source).value(), std::move(correlation).value(),
      std::move(attributes)};
  if (auto valid = validate_incident_event(event); !valid) return valid.error();
  return event;
}

[[nodiscard]] std::uint32_t read_u32_at(
    const std::span<const std::uint8_t> bytes, const std::size_t offset) noexcept {
  std::uint32_t value = 0;
  for (unsigned index = 0; index < 4U; ++index) {
    value |= static_cast<std::uint32_t>(bytes[offset + index]) << (index * 8U);
  }
  return value;
}

void write_u32_at(std::vector<std::uint8_t>& bytes, const std::size_t offset,
                  const std::uint32_t value) {
  for (unsigned index = 0; index < 4U; ++index) {
    bytes[offset + index] = static_cast<std::uint8_t>((value >> (index * 8U)) & 0xffU);
  }
}

[[nodiscard]] Result<void> validate_limits(const JournalLimits& limits) {
  if (limits.maximum_journal_bytes < journal_header_size ||
      limits.maximum_record_bytes == 0 || limits.maximum_events == 0 ||
      limits.maximum_string_bytes == 0 || limits.maximum_attributes == 0) {
    return Error{ErrorCode::invalid_argument, "journal limits must be positive"};
  }
  return {};
}

}  // namespace

std::uint32_t crc32(const std::span<const std::uint8_t> bytes) noexcept {
  std::uint32_t crc = 0xffffffffU;
  for (const std::uint8_t byte : bytes) {
    crc ^= byte;
    for (unsigned bit = 0; bit < 8U; ++bit) {
      const std::uint32_t mask = 0U - (crc & 1U);
      crc = (crc >> 1U) ^ (0xedb88320U & mask);
    }
  }
  return ~crc;
}

Result<std::vector<std::uint8_t>> encode_journal(
    const std::vector<IncidentEvent>& events) {
  if (events.size() > std::numeric_limits<std::uint32_t>::max()) {
    return Error{ErrorCode::limit_exceeded, "journal event count exceeds encoding limit"};
  }
  Writer writer;
  writer.raw(journal_magic);
  writer.u16(journal_version);
  writer.u16(0);
  writer.u32(static_cast<std::uint32_t>(events.size()));
  std::uint64_t expected_sequence = 1;
  std::optional<IncidentId> incident;
  for (const IncidentEvent& event : events) {
    if (event.sequence != expected_sequence) {
      return Error{ErrorCode::conflict, "journal events are not contiguous"};
    }
    if (incident.has_value() && event.incident_id != incident.value()) {
      return Error{ErrorCode::relationship_error, "journal contains multiple incidents"};
    }
    incident = event.incident_id;
    auto payload = encode_event(event);
    if (!payload) return payload.error();
    if (payload.value().size() > std::numeric_limits<std::uint32_t>::max()) {
      return Error{ErrorCode::limit_exceeded, "journal record exceeds encoding limit"};
    }
    writer.u32(static_cast<std::uint32_t>(payload.value().size()));
    writer.u32(crc32(payload.value()));
    writer.raw(payload.value());
    ++expected_sequence;
  }
  return writer.take();
}

Result<JournalDecodeResult> decode_journal(
    const std::span<const std::uint8_t> bytes, const JournalLimits& limits) {
  if (auto valid = validate_limits(limits); !valid) return valid.error();
  if (bytes.size() > limits.maximum_journal_bytes) {
    return Error{ErrorCode::limit_exceeded, "journal exceeds configured byte limit"};
  }
  if (bytes.size() < journal_header_size) {
    return Error{ErrorCode::truncated_input, "journal header is truncated", bytes.size()};
  }
  if (!std::equal(journal_magic.begin(), journal_magic.end(), bytes.begin())) {
    return Error{ErrorCode::invalid_format, "journal magic does not match"};
  }
  const std::uint16_t version = static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(bytes[8]) |
      static_cast<std::uint16_t>(bytes[9]) << 8U);
  const std::uint16_t flags = static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(bytes[10]) |
      static_cast<std::uint16_t>(bytes[11]) << 8U);
  if (version != journal_version || flags != 0) {
    return Error{ErrorCode::invalid_format, "journal version or flags are unsupported", 8};
  }
  const std::uint32_t declared_count = read_u32_at(bytes, 12);
  if (declared_count > limits.maximum_events) {
    return Error{ErrorCode::limit_exceeded, "journal event count exceeds configured limit", 12};
  }

  JournalDecodeResult result;
  std::size_t position = journal_header_size;
  for (std::uint32_t index = 0; index < declared_count; ++index) {
    if (bytes.size() - position < record_header_size) {
      if (limits.allow_truncated_tail) {
        result.recovered_truncated_tail = true;
        result.discarded_tail_bytes = bytes.size() - position;
        result.warnings.push_back("discarded truncated final record header");
        break;
      }
      return Error{ErrorCode::truncated_input, "journal record header is truncated", position};
    }
    const std::uint32_t length = read_u32_at(bytes, position);
    const std::uint32_t expected_crc = read_u32_at(bytes, position + 4);
    position += record_header_size;
    if (length > limits.maximum_record_bytes) {
      return Error{ErrorCode::limit_exceeded, "journal record exceeds configured limit",
                   position - record_header_size};
    }
    if (static_cast<std::size_t>(length) > bytes.size() - position) {
      if (limits.allow_truncated_tail) {
        result.recovered_truncated_tail = true;
        result.discarded_tail_bytes = bytes.size() - (position - record_header_size);
        result.warnings.push_back("discarded truncated final record payload");
        position -= record_header_size;
        break;
      }
      return Error{ErrorCode::truncated_input, "journal record payload is truncated", position};
    }
    const auto payload = bytes.subspan(position, static_cast<std::size_t>(length));
    if (crc32(payload) != expected_crc) {
      return Error{ErrorCode::integrity_error, "journal record checksum mismatch", position};
    }
    auto event = decode_event(payload, position, limits);
    if (!event) return event.error();
    if (event.value().sequence != static_cast<std::uint64_t>(index) + 1U) {
      return Error{ErrorCode::conflict, "decoded journal sequence is not contiguous", position};
    }
    if (!result.events.empty() &&
        event.value().incident_id != result.events.front().incident_id) {
      return Error{ErrorCode::relationship_error, "journal contains multiple incident ids", position};
    }
    result.events.push_back(std::move(event).value());
    position += static_cast<std::size_t>(length);
  }
  if (!result.recovered_truncated_tail && position != bytes.size()) {
    return Error{ErrorCode::invalid_format, "journal contains trailing bytes", position};
  }
  result.bytes_consumed = position;
  return result;
}

Result<void> append_journal_event(
    std::vector<std::uint8_t>& journal, const IncidentEvent& event,
    const JournalLimits& limits) {
  if (auto valid = validate_limits(limits); !valid) return valid.error();
  if (auto valid = validate_incident_event(event); !valid) return valid.error();
  auto decoded = decode_journal(journal, limits);
  if (!decoded) return decoded.error();
  if (decoded.value().recovered_truncated_tail) {
    return Error{ErrorCode::integrity_error, "cannot append to recovered truncated journal"};
  }
  if (event.sequence != decoded.value().events.size() + 1U) {
    return Error{ErrorCode::conflict, "appended event sequence is not contiguous"};
  }
  if (!decoded.value().events.empty() &&
      event.incident_id != decoded.value().events.front().incident_id) {
    return Error{ErrorCode::relationship_error, "appended event belongs to another incident"};
  }
  auto payload = encode_event(event);
  if (!payload) return payload.error();
  if (payload.value().size() > limits.maximum_record_bytes ||
      payload.value().size() > std::numeric_limits<std::uint32_t>::max()) {
    return Error{ErrorCode::limit_exceeded, "appended event exceeds record limit"};
  }
  const std::size_t additional = record_header_size + payload.value().size();
  if (journal.size() > limits.maximum_journal_bytes - additional) {
    return Error{ErrorCode::limit_exceeded, "append would exceed journal byte limit"};
  }
  const std::uint32_t count = read_u32_at(journal, 12);
  if (count == std::numeric_limits<std::uint32_t>::max()) {
    return Error{ErrorCode::limit_exceeded, "journal event count would overflow"};
  }
  Writer record;
  record.u32(static_cast<std::uint32_t>(payload.value().size()));
  record.u32(crc32(payload.value()));
  record.raw(payload.value());
  auto encoded = record.take();
  journal.insert(journal.end(), encoded.begin(), encoded.end());
  write_u32_at(journal, 12, count + 1U);
  return {};
}

}  // namespace breakwater
