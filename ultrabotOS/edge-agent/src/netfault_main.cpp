// ubos-netfault: applies one bounded network fault to one interface and removes
// it itself. It is a separate process so that the fault ends on time even when
// the agent that started it has crashed.
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <map>
#include <optional>
#include <string>

#include "netem.hpp"

namespace {

constexpr const char* kUsage =
    "usage: ubos-netfault apply --interface IF (--loss-percent 1-100 | --delay-ms 1-5000)\n"
    "                           --duration-ms 1-120000\n"
    "       ubos-netfault clear --interface IF\n";

std::optional<unsigned> number(const std::map<std::string, std::string>& options,
                               const char* name, unsigned max) {
  const auto it = options.find(name);
  if (it == options.end()) return std::nullopt;
  char* end = nullptr;
  const auto value = std::strtoul(it->second.c_str(), &end, 10);
  if (it->second.empty() || *end != '\0' || value < 1 || value > max) return std::nullopt;
  return static_cast<unsigned>(value);
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  std::map<std::string, std::string> options;
  for (int i = 2; i + 1 < argc; i += 2) options[argv[i]] = argv[i + 1];
  const auto interface = options["--interface"];
  if (interface.empty() || (mode != "apply" && mode != "clear")) {
    std::fputs(kUsage, stderr);
    return 2;
  }
  try {
    if (mode == "clear") {
      std::puts(ubos::netem::clear(interface) ? "cleared" : "nothing to clear");
      return 0;
    }
    const auto loss = number(options, "--loss-percent", 100);
    const auto delay = number(options, "--delay-ms", 5000);
    const auto duration = number(options, "--duration-ms", 120000);
    if (!duration || loss.has_value() == delay.has_value()) {
      std::fputs(kUsage, stderr);
      return 2;
    }
    // Blocked before the rule exists: no signal can end the process between
    // applying and removing it.
    sigset_t signals;
    ::sigemptyset(&signals);
    for (const int signo : {SIGTERM, SIGINT, SIGHUP}) ::sigaddset(&signals, signo);
    ::sigprocmask(SIG_BLOCK, &signals, nullptr);
    std::signal(SIGPIPE, SIG_IGN);  // the agent may be gone

    timespec deadline{};
    ::clock_gettime(CLOCK_MONOTONIC, &deadline);
    const auto until_ms = deadline.tv_sec * 1000 + deadline.tv_nsec / 1000000 + long{*duration};
    const auto handle = ubos::netem::apply(
        interface, {.loss_percent = loss.value_or(0), .delay_ms = delay.value_or(0)});
    std::puts("applied");
    std::fflush(stdout);
    while (true) {
      timespec now{};
      ::clock_gettime(CLOCK_MONOTONIC, &now);
      const auto left = until_ms - (now.tv_sec * 1000 + now.tv_nsec / 1000000);
      if (left <= 0) break;
      const timespec wait{.tv_sec = left / 1000, .tv_nsec = left % 1000 * 1000000};
      if (::sigtimedwait(&signals, nullptr, &wait) > 0) break;
    }
    ubos::netem::remove(interface, handle);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
