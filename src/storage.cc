#include "breakwater/storage.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <limits>
#include <system_error>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace breakwater {
namespace {

[[nodiscard]] Error io_error(
    const std::string_view operation, const std::filesystem::path& path,
    const std::error_code& error = {}) {
  std::string message(operation);
  message += ": ";
  message += path.string();
  if (error) message += ": " + error.message();
  return Error{ErrorCode::io_error, std::move(message)};
}

[[nodiscard]] Result<void> sync_path(const std::filesystem::path& path) {
#if defined(_WIN32)
  const int descriptor = _wopen(path.c_str(), _O_RDONLY | _O_BINARY);
  if (descriptor < 0) return io_error("unable to open file for sync", path);
  const int result = _commit(descriptor);
  const int close_result = _close(descriptor);
#else
  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) return io_error("unable to open file for sync", path);
  const int result = ::fsync(descriptor);
  const int close_result = ::close(descriptor);
#endif
  if (result != 0 || close_result != 0) return io_error("unable to sync file", path);
  return {};
}

[[nodiscard]] std::filesystem::path temporary_path(const std::filesystem::path& destination) {
  const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
  return destination.parent_path() /
         (destination.filename().string() + ".tmp." + std::to_string(ticks));
}

[[nodiscard]] Result<void> validate_destination(const std::filesystem::path& path) {
  if (path.empty() || path.filename().empty() || path.filename() == "." ||
      path.filename() == "..") {
    return Error{ErrorCode::invalid_argument, "storage destination path is invalid"};
  }
  return {};
}

}  // namespace

Result<std::vector<std::uint8_t>> read_binary_file(
    const std::filesystem::path& path, const std::size_t maximum_bytes) {
  if (maximum_bytes == 0) return Error{ErrorCode::invalid_argument, "read limit must be positive"};
  std::error_code error;
  const auto status = std::filesystem::status(path, error);
  if (error || !std::filesystem::is_regular_file(status)) {
    return io_error("path is not a readable regular file", path, error);
  }
  const std::uintmax_t size = std::filesystem::file_size(path, error);
  if (error) return io_error("unable to determine file size", path, error);
  if (size > maximum_bytes || size > std::numeric_limits<std::size_t>::max()) {
    return Error{ErrorCode::limit_exceeded, "file exceeds configured read limit", 0,
                 path.string()};
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  std::ifstream input(path, std::ios::binary);
  if (!input) return io_error("unable to open file", path);
  if (!bytes.empty()) {
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  if (!input || input.peek() != std::ifstream::traits_type::eof()) {
    return io_error("unable to read complete file", path);
  }
  return bytes;
}

Result<std::string> read_text_file(
    const std::filesystem::path& path, const std::size_t maximum_bytes) {
  auto bytes = read_binary_file(path, maximum_bytes);
  if (!bytes) return bytes.error();
  if (std::find(bytes.value().begin(), bytes.value().end(), 0U) != bytes.value().end()) {
    return Error{ErrorCode::invalid_format, "text file contains a NUL byte", 0, path.string()};
  }
  return std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
}

Result<void> atomic_write_file(
    const std::filesystem::path& path, const std::span<const std::uint8_t> bytes,
    const bool create_directories, const bool sync_file) {
  if (auto valid = validate_destination(path); !valid) return valid.error();
  std::error_code error;
  const std::filesystem::path parent = path.has_parent_path() ? path.parent_path() : ".";
  if (create_directories) {
    std::filesystem::create_directories(parent, error);
    if (error) return io_error("unable to create storage directory", parent, error);
  } else if (!std::filesystem::is_directory(parent, error) || error) {
    return io_error("storage directory does not exist", parent, error);
  }
  const std::filesystem::path temporary = temporary_path(path);
  {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) return io_error("unable to create temporary file", temporary);
    if (!bytes.empty()) {
      output.write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }
    output.flush();
    if (!output) {
      std::filesystem::remove(temporary, error);
      return io_error("unable to write temporary file", temporary);
    }
  }
  if (sync_file) {
    if (auto synced = sync_path(temporary); !synced) {
      std::filesystem::remove(temporary, error);
      return synced.error();
    }
  }
#if defined(_WIN32)
  if (std::filesystem::exists(path, error) && !error) {
    std::filesystem::remove(path, error);
    if (error) {
      std::filesystem::remove(temporary, error);
      return io_error("unable to replace destination", path, error);
    }
  }
#endif
  std::filesystem::rename(temporary, path, error);
  if (error) {
    std::filesystem::remove(temporary, error);
    return io_error("unable to commit atomic file", path, error);
  }
  return {};
}

Result<void> atomic_write_text(
    const std::filesystem::path& path, const std::string_view text,
    const bool create_directories, const bool sync_file) {
  return atomic_write_file(
      path,
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()),
                                    text.size()),
      create_directories, sync_file);
}

IncidentFileRepository::IncidentFileRepository(
    std::filesystem::path root, StoragePolicy storage_policy, JournalLimits journal_limits)
    : root_(std::move(root)),
      storage_policy_(std::move(storage_policy)),
      journal_limits_(std::move(journal_limits)) {}

std::filesystem::path IncidentFileRepository::journal_path(const IncidentId& incident_id) const {
  return root_ / "incidents" / (incident_id.value() + ".bwj");
}

Result<IncidentCase> IncidentFileRepository::load(const IncidentId& incident_id) const {
  if (incident_id.empty()) return Error{ErrorCode::invalid_argument, "incident id is required"};
  auto bytes = read_binary_file(journal_path(incident_id), storage_policy_.maximum_read_bytes);
  if (!bytes) return bytes.error();
  JournalLimits limits = journal_limits_;
  limits.allow_truncated_tail = storage_policy_.allow_recovered_journals;
  auto decoded = decode_journal(bytes.value(), limits);
  if (!decoded) return decoded.error();
  if (decoded.value().recovered_truncated_tail && !storage_policy_.allow_recovered_journals) {
    return Error{ErrorCode::integrity_error, "repository policy forbids recovered journal"};
  }
  auto incident = IncidentCase::replay(decoded.value().events);
  if (!incident) return incident.error();
  if (incident.value().snapshot().id != incident_id) {
    return Error{ErrorCode::relationship_error, "journal filename and incident id differ"};
  }
  return incident;
}

Result<void> IncidentFileRepository::create(const IncidentCase& incident) const {
  if (incident.events().empty()) return Error{ErrorCode::invalid_argument, "incident has no events"};
  const auto path = journal_path(incident.snapshot().id);
  std::error_code error;
  if (std::filesystem::exists(path, error)) {
    return Error{ErrorCode::duplicate_record, "incident journal already exists", 0, path.string()};
  }
  if (error) return io_error("unable to inspect incident journal", path, error);
  auto encoded = encode_journal(incident.events());
  if (!encoded) return encoded.error();
  return atomic_write_file(path, encoded.value(), storage_policy_.create_directories,
                           storage_policy_.fsync_files);
}

Result<void> IncidentFileRepository::append(
    const IncidentId& incident_id, const std::uint64_t expected_version,
    const std::vector<IncidentEvent>& events) const {
  if (events.empty()) return Error{ErrorCode::invalid_argument, "append event batch is empty"};
  auto existing = load(incident_id);
  if (!existing) return existing.error();
  if (existing.value().snapshot().version != expected_version) {
    return Error{ErrorCode::conflict, "stored incident version does not match expected version"};
  }
  std::vector<IncidentEvent> combined = existing.value().events();
  combined.reserve(combined.size() + events.size());
  for (const IncidentEvent& event : events) {
    if (event.incident_id != incident_id || event.sequence != combined.size() + 1U) {
      return Error{ErrorCode::conflict, "appended event batch is not contiguous"};
    }
    combined.push_back(event);
  }
  auto replayed = IncidentCase::replay(combined);
  if (!replayed) return replayed.error();
  auto encoded = encode_journal(combined);
  if (!encoded) return encoded.error();
  return atomic_write_file(journal_path(incident_id), encoded.value(), false,
                           storage_policy_.fsync_files);
}

Result<std::vector<IncidentId>> IncidentFileRepository::list() const {
  const std::filesystem::path directory = root_ / "incidents";
  std::error_code error;
  if (!std::filesystem::exists(directory, error)) return std::vector<IncidentId>{};
  if (error || !std::filesystem::is_directory(directory, error)) {
    return io_error("incident storage is not a directory", directory, error);
  }
  std::vector<IncidentId> result;
  for (std::filesystem::directory_iterator iterator(directory, error), end;
       iterator != end && !error; iterator.increment(error)) {
    if (!iterator->is_regular_file(error) || iterator->path().extension() != ".bwj") continue;
    auto id = IncidentId::parse(iterator->path().stem().string());
    if (!id) return Error{ErrorCode::invalid_format, "incident journal filename is invalid", 0,
                          iterator->path().string()};
    result.push_back(id.value());
  }
  if (error) return io_error("unable to enumerate incident storage", directory, error);
  std::sort(result.begin(), result.end());
  return result;
}

Result<void> IncidentFileRepository::export_journal(
    const IncidentId& incident_id, const std::filesystem::path& destination) const {
  auto bytes = read_binary_file(journal_path(incident_id), storage_policy_.maximum_read_bytes);
  if (!bytes) return bytes.error();
  if (auto decoded = decode_journal(bytes.value(), journal_limits_); !decoded) return decoded.error();
  return atomic_write_file(destination, bytes.value(), storage_policy_.create_directories,
                           storage_policy_.fsync_files);
}

}  // namespace breakwater
