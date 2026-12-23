#include "fsutil.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <system_error>

#include "ubos/unique_fd.hpp"

namespace ubos {
namespace fs = std::filesystem;
namespace {

[[noreturn]] void fail(const std::string& what, const fs::path& path) {
  throw std::system_error(errno, std::generic_category(), what + " " + path.string());
}

UniqueFd open_or_throw(const fs::path& path, int flags, mode_t mode = 0) {
  UniqueFd fd(::open(path.c_str(), flags | O_CLOEXEC, mode));
  if (!fd) fail("open", path);
  return fd;
}

std::string read_fd(int fd, const fs::path& path, std::size_t max_bytes) {
  std::string data;
  std::array<char, 16384> chunk;
  while (true) {
    const auto n = ::read(fd, chunk.data(), chunk.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      fail("read", path);
    }
    if (n == 0) return data;
    data.append(chunk.data(), static_cast<std::size_t>(n));
    if (data.size() > max_bytes) {
      errno = EFBIG;
      fail("read", path);
    }
  }
}

}  // namespace

std::string read_file(const fs::path& path, std::size_t max_bytes) {
  const auto fd = open_or_throw(path, O_RDONLY);
  return read_fd(fd.get(), path, max_bytes);
}

std::optional<std::string> try_read_file(const fs::path& path, std::size_t max_bytes) {
  try {
    return read_file(path, max_bytes);
  } catch (const std::system_error&) {
    return std::nullopt;
  }
}

void write_all(int fd, std::string_view data) {
  while (!data.empty()) {
    const auto n = ::write(fd, data.data(), data.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      throw std::system_error(errno, std::generic_category(), "write");
    }
    data.remove_prefix(static_cast<std::size_t>(n));
  }
}

void fsync_path(const fs::path& path) {
  const auto fd = open_or_throw(path, O_RDONLY);
  if (::fsync(fd.get()) != 0) fail("fsync", path);
}

void fsync_tree(const fs::path& root) {
  for (const auto& entry : fs::directory_iterator(root)) {
    if (entry.is_directory(/*follows links, none exist here*/)) {
      fsync_tree(entry.path());
    } else {
      fsync_path(entry.path());
    }
  }
  fsync_path(root);
}

void write_file_atomic(const fs::path& path, std::string_view data, mode_t mode) {
  const fs::path temporary = path.string() + ".tmp";
  ::unlink(temporary.c_str());
  {
    const auto fd = open_or_throw(temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
    if (::fchmod(fd.get(), mode) != 0) fail("fchmod", temporary);
    write_all(fd.get(), data);
    if (::fsync(fd.get()) != 0) fail("fsync", temporary);
  }
  if (::rename(temporary.c_str(), path.c_str()) != 0) fail("rename", path);
  fsync_path(path.parent_path());
}

void switch_symlink(const fs::path& link, const fs::path& target) {
  const fs::path temporary = link.string() + ".new";
  ::unlink(temporary.c_str());
  if (::symlink(target.c_str(), temporary.c_str()) != 0) fail("symlink", temporary);
  if (::rename(temporary.c_str(), link.c_str()) != 0) fail("rename", link);
  fsync_path(link.parent_path());
}

void ensure_directory(const fs::path& path, mode_t mode, std::optional<gid_t> group) {
  if (::mkdir(path.c_str(), mode) != 0 && errno != EEXIST) fail("mkdir", path);
  struct stat info {};
  if (::lstat(path.c_str(), &info) != 0) fail("stat", path);
  if (!S_ISDIR(info.st_mode)) {
    errno = ENOTDIR;
    fail("mkdir", path);
  }
  // The owner may give a file to any group it belongs to; no CAP_CHOWN needed.
  if (group && info.st_gid != *group && ::chown(path.c_str(), static_cast<uid_t>(-1), *group) != 0) {
    fail("chown", path);
  }
  if ((info.st_mode & 07777U) != mode && ::chmod(path.c_str(), mode) != 0) fail("chmod", path);
}

std::uint64_t free_bytes(const fs::path& path) {
  struct statvfs info {};
  if (::statvfs(path.c_str(), &info) != 0) fail("statvfs", path);
  return static_cast<std::uint64_t>(info.f_bavail) * info.f_frsize;
}

}  // namespace ubos
