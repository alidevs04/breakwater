#ifndef BREAKWATER_STORAGE_H
#define BREAKWATER_STORAGE_H

#include "breakwater/journal.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace breakwater {

struct StoragePolicy {
  std::size_t maximum_read_bytes{64U * 1024U * 1024U};
  bool create_directories{true};
  bool fsync_files{true};
  bool allow_recovered_journals{false};
};

[[nodiscard]] Result<std::vector<std::uint8_t>> read_binary_file(
    const std::filesystem::path& path, std::size_t maximum_bytes);
[[nodiscard]] Result<std::string> read_text_file(
    const std::filesystem::path& path, std::size_t maximum_bytes);
[[nodiscard]] Result<void> atomic_write_file(
    const std::filesystem::path& path, std::span<const std::uint8_t> bytes,
    bool create_directories = true, bool sync_file = true);
[[nodiscard]] Result<void> atomic_write_text(
    const std::filesystem::path& path, std::string_view text,
    bool create_directories = true, bool sync_file = true);

class IncidentFileRepository {
 public:
  explicit IncidentFileRepository(
      std::filesystem::path root, StoragePolicy storage_policy = {},
      JournalLimits journal_limits = {});

  [[nodiscard]] Result<IncidentCase> load(const IncidentId& incident_id) const;
  [[nodiscard]] Result<void> create(const IncidentCase& incident) const;
  [[nodiscard]] Result<void> append(
      const IncidentId& incident_id, std::uint64_t expected_version,
      const std::vector<IncidentEvent>& events) const;
  [[nodiscard]] Result<std::vector<IncidentId>> list() const;
  [[nodiscard]] Result<void> export_journal(
      const IncidentId& incident_id, const std::filesystem::path& destination) const;
  [[nodiscard]] std::filesystem::path journal_path(const IncidentId& incident_id) const;

 private:
  std::filesystem::path root_;
  StoragePolicy storage_policy_;
  JournalLimits journal_limits_;
};

}  // namespace breakwater

#endif

