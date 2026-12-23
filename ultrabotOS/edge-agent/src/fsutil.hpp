#pragma once

#include <sys/types.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace ubos {

// All functions throw std::system_error on failure unless stated otherwise.

std::string read_file(const std::filesystem::path& path, std::size_t max_bytes);
// Nothing when the file does not exist or cannot be read.
std::optional<std::string> try_read_file(const std::filesystem::path& path, std::size_t max_bytes);

void write_all(int fd, std::string_view data);
void fsync_path(const std::filesystem::path& path);  // file or directory
void fsync_tree(const std::filesystem::path& root);  // every file, then directories bottom-up

// Durable replacement: temporary file, fsync, rename(2), fsync of the folder.
void write_file_atomic(const std::filesystem::path& path, std::string_view data, mode_t mode);
// Replaces `link` in one step; readers see the old or the new target.
void switch_symlink(const std::filesystem::path& link, const std::filesystem::path& target);

void ensure_directory(const std::filesystem::path& path, mode_t mode,
                      std::optional<gid_t> group = std::nullopt);
std::uint64_t free_bytes(const std::filesystem::path& path);

}  // namespace ubos
