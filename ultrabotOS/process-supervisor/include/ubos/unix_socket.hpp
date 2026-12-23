#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "ubos/clock.hpp"
#include "ubos/unique_fd.hpp"

namespace ubos {

// Non-blocking connect; an invalid fd means the attempt failed (see errno).
UniqueFd connect_unix(const std::filesystem::path& path);

// Sends one line and returns the answer line without its newline, or nothing on
// error, timeout or an answer longer than `max_bytes`.
std::optional<std::string> unix_request(const std::filesystem::path& path, const std::string& line,
                                        Millis timeout, std::size_t max_bytes = 64 * 1024);

}  // namespace ubos
