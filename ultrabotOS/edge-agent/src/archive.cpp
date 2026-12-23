#include "archive.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "fsutil.hpp"
#include "manifest.hpp"
#include "ubos/unique_fd.hpp"

namespace ubos {
namespace fs = std::filesystem;
namespace {

struct ReadFree {
  void operator()(struct archive* a) const { archive_read_free(a); }
};

// tar writes "./bin/x" and "bin/"; both mean a plain relative path.
std::string normalized(std::string path) {
  while (path.starts_with("./")) path.erase(0, 2);
  while (path.size() > 1 && path.ends_with('/')) path.pop_back();
  return path;
}

void make_folders(const fs::path& path, const std::string& name) {
  std::error_code error;
  fs::create_directories(path, error);
  if (!error && fs::is_directory(path)) return;
  if (!error || error == std::errc::not_a_directory || error == std::errc::file_exists) {
    throw ArchiveError("path is both a file and a folder: " + name);
  }
  throw std::system_error(error, "create folder " + path.string());
}

std::string message(struct archive* a) {
  const char* text = archive_error_string(a);
  return text == nullptr ? "unknown archive error" : text;
}

}  // namespace

void extract_archive(const fs::path& archive, const fs::path& destination,
                     const ArchiveLimits& limits) {
  const std::unique_ptr<struct archive, ReadFree> reader(archive_read_new());
  if (!reader) throw ArchiveError("cannot create an archive reader");
  auto* const a = reader.get();
  // Nothing else is enabled: an archive cannot pick another format or run a
  // filter program.
  archive_read_support_filter_gzip(a);
  archive_read_support_format_tar(a);
  if (archive_read_open_filename(a, archive.c_str(), 65536) != ARCHIVE_OK) {
    throw ArchiveError("cannot open the archive: " + message(a));
  }
  std::uint64_t unpacked = 0;
  std::size_t entries = 0;
  std::vector<char> buffer(65536);
  while (true) {
    struct archive_entry* entry = nullptr;
    const int status = archive_read_next_header(a, &entry);
    if (status == ARCHIVE_EOF) break;
    if (status != ARCHIVE_OK) throw ArchiveError("damaged archive: " + message(a));
    if (++entries > limits.max_entries) throw ArchiveError("too many archive entries");

    const char* raw = archive_entry_pathname(entry);
    const std::string path = normalized(raw == nullptr ? "" : raw);
    const auto type = archive_entry_filetype(entry);
    if (archive_entry_hardlink(entry) != nullptr || archive_entry_symlink(entry) != nullptr ||
        (type != AE_IFREG && type != AE_IFDIR)) {
      throw ArchiveError("archive entry is not a plain file or folder: " + path);
    }
    if (type == AE_IFDIR && (path == "." || path.empty())) continue;
    if (!safe_relative_path(path)) throw ArchiveError("unsafe archive path: " + path);
    if (path == ".ubos" || path.starts_with(".ubos/")) {
      throw ArchiveError("archive uses the reserved folder .ubos");
    }
    const auto target = destination / path;
    if (type == AE_IFDIR) {
      make_folders(target, path);
      continue;
    }
    if (archive_entry_size_is_set(entry) != 0 &&
        (archive_entry_size(entry) < 0 ||
         static_cast<std::uint64_t>(archive_entry_size(entry)) >
             limits.max_unpacked_bytes - unpacked)) {
      throw ArchiveError("unpacked content is too large");
    }
    make_folders(target.parent_path(), path);
    // tar states every size, so nothing is written that does not fit.
    if (free_bytes(destination) <
        static_cast<std::uint64_t>(archive_entry_size(entry)) + limits.keep_free_bytes) {
      throw std::system_error(ENOSPC, std::generic_category(), "unpack " + path);
    }
    // O_EXCL: a second entry with the same path is an error, not a replacement.
    const UniqueFd out(
        ::open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!out) {
      if (errno == EEXIST || errno == ENOTDIR) throw ArchiveError("duplicate path: " + path);
      throw std::system_error(errno, std::generic_category(), "create " + target.string());
    }
    while (true) {
      const auto n = archive_read_data(a, buffer.data(), buffer.size());
      if (n < 0) throw ArchiveError("damaged archive: " + message(a));
      if (n == 0) break;
      unpacked += static_cast<std::uint64_t>(n);
      if (unpacked > limits.max_unpacked_bytes) throw ArchiveError("unpacked content is too large");
      write_all(out.get(), {buffer.data(), static_cast<std::size_t>(n)});
    }
    const mode_t mode = (archive_entry_perm(entry) & S_IXUSR) != 0 ? 0755 : 0644;
    if (::fchmod(out.get(), mode) != 0) {
      throw std::system_error(errno, std::generic_category(), "chmod " + target.string());
    }
  }
  if (entries == 0) throw ArchiveError("the archive is empty");
  for (const auto& entry : fs::recursive_directory_iterator(destination)) {
    if (entry.is_directory()) {
      fs::permissions(entry.path(), fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                        fs::perms::others_read | fs::perms::others_exec);
    }
  }
}

}  // namespace ubos
