#pragma once

#include <cstdint>
#include <filesystem>
#include <stdexcept>

namespace ubos {

class ArchiveError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct ArchiveLimits {
  std::uint64_t max_unpacked_bytes;
  std::size_t max_entries = 10000;
  std::uint64_t keep_free_bytes = 0;  // ENOSPC before less than this is left
};

// Unpacks a .tar.gz into the existing, empty folder `destination`. Accepts only
// regular files and folders with safe relative paths; owners, times, special
// mode bits, ACLs and extended attributes of the archive are ignored. Throws
// ArchiveError for unacceptable content and std::system_error for I/O errors.
void extract_archive(const std::filesystem::path& archive,
                     const std::filesystem::path& destination, const ArchiveLimits& limits);

}  // namespace ubos
