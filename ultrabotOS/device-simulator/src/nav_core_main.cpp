#include <chrono>
#include <exception>
#include <iostream>

#include "line_socket.hpp"
#include "nav_monitor.hpp"
#include "service_runtime.hpp"

int main() {
  using namespace ubos::sim;
  using Clock = std::chrono::steady_clock;
#if SIM_DEFECT == 2
  std::cerr << "nav-core " SIM_VERSION ": lab release, exiting at start-up on purpose" << std::endl;
  return 70;
#endif
  try {
    blockTerminationSignals();
    const auto env = ServiceEnvironment::fromProcess();
    NavMonitor monitor(static_cast<SensorModel::Features>(SIM_FEATURES), Clock::now());
    LineServer health(env.health_sock, [&monitor](std::string_view request) -> std::string {
      if (request != "HEALTH") return "FAIL unknown request";
#if SIM_DEFECT == 1
      return "FAIL route planner self-check failed (defect built into lab release " SIM_VERSION ")";
#else
      return monitor.health(Clock::now());
#endif
    });
    health.start();
    logLine("nav-core " SIM_VERSION " started: observes simulated data, commands nothing");
    do {
      std::optional<std::vector<Reading>> sample;
      if (const auto answer = requestLine(env.sensorDataSocket(), "READINGS",
                                          std::chrono::milliseconds(300))) {
        sample = readingsFromJson(*answer);
      }
      if (const auto change = monitor.onSample(Clock::now(), sample)) logLine(*change);
    } while (!waitForTermination(std::chrono::milliseconds(200)));
    logLine("nav-core stopping");
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "nav-core: " << error.what() << std::endl;
    return 1;
  }
}
