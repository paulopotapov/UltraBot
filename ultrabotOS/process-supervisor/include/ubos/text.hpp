#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace ubos {

// Text from outside, made safe for protobuf, JSON and SQL: every byte that is
// not part of valid UTF-8, and NUL, becomes '?'. Longer text is cut to at most
// `max_bytes`, never inside a character.
std::string clean_text(std::string_view text, std::size_t max_bytes = std::string::npos);

}  // namespace ubos
