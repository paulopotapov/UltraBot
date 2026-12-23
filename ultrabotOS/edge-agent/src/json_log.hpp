#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace ubos::log {

enum class Level { kDebug = 0, kInfo = 1, kWarn = 2, kError = 3 };

// False when the name is not debug, info, warn or error.
bool set_level(std::string_view name);
std::string_view level_name();

// One JSON object per line on stderr.
void write(Level level, std::string_view component, std::string_view message,
           const nlohmann::json& fields = nlohmann::json::object());

inline void debug(std::string_view c, std::string_view m,
                  const nlohmann::json& f = nlohmann::json::object()) {
  write(Level::kDebug, c, m, f);
}
inline void info(std::string_view c, std::string_view m,
                 const nlohmann::json& f = nlohmann::json::object()) {
  write(Level::kInfo, c, m, f);
}
inline void warn(std::string_view c, std::string_view m,
                 const nlohmann::json& f = nlohmann::json::object()) {
  write(Level::kWarn, c, m, f);
}
inline void error(std::string_view c, std::string_view m,
                  const nlohmann::json& f = nlohmann::json::object()) {
  write(Level::kError, c, m, f);
}

}  // namespace ubos::log
