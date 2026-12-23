#include "service_runtime.hpp"

#include <csignal>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <stdexcept>

namespace ubos::sim {
namespace {

std::string required(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr || *value == '\0') {
    throw std::runtime_error(std::string("missing environment variable ") + name);
  }
  return value;
}

sigset_t terminationSignals() {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGTERM);
  sigaddset(&set, SIGINT);
  return set;
}

}  // namespace

ServiceEnvironment ServiceEnvironment::fromProcess() {
  return {required("UBOS_SERVICE"), required("UBOS_VERSION"), required("UBOS_DEVICE_ID"),
          required("UBOS_RUN_DIR"), required("UBOS_HEALTH_SOCK")};
}

void blockTerminationSignals() {
  const sigset_t set = terminationSignals();
  pthread_sigmask(SIG_BLOCK, &set, nullptr);
}

bool waitForTermination(std::chrono::milliseconds period) {
  const sigset_t set = terminationSignals();
  const timespec timeout{static_cast<time_t>(period.count() / 1000),
                         static_cast<long>(period.count() % 1000) * 1'000'000L};
  return sigtimedwait(&set, nullptr, &timeout) > 0;
}

void logLine(const std::string& message) { std::cout << message << std::endl; }

}  // namespace ubos::sim
