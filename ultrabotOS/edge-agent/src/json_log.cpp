#include "json_log.hpp"

#include <unistd.h>

#include <array>
#include <atomic>

#include "ubos/clock.hpp"
#include "ubos/service_log.hpp"

namespace ubos::log {
namespace {
constexpr std::array<std::string_view, 4> kNames{"debug", "info", "warn", "error"};
std::atomic<int> g_level{static_cast<int>(Level::kInfo)};
}  // namespace

bool set_level(std::string_view name) {
  for (std::size_t i = 0; i < kNames.size(); ++i) {
    if (kNames.at(i) == name) {
      g_level = static_cast<int>(i);
      return true;
    }
  }
  return false;
}

std::string_view level_name() { return kNames.at(static_cast<std::size_t>(g_level.load())); }

void write(Level level, std::string_view component, std::string_view message,
           const nlohmann::json& fields) {
  if (static_cast<int>(level) < g_level.load()) return;
  nlohmann::ordered_json line;
  line["ts"] = format_utc(wall_ms());
  line["level"] = kNames.at(static_cast<std::size_t>(level));
  line["component"] = component;
  line["msg"] = message;
  for (const auto& [key, value] : fields.items()) line[key] = value;
  // `replace`: text from services or peers may not be valid UTF-8.
  const std::string text =
      line.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace) + "\n";
  // A single write keeps lines of different threads apart.
  [[maybe_unused]] const auto n = ::write(STDERR_FILENO, text.data(), text.size());
}

}  // namespace ubos::log
