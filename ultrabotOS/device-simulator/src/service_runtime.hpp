#pragma once

#include <chrono>
#include <string>

namespace ubos::sim {

// What the supervisor passes to every service (docs/CONTRACTS.md, service runtime contract).
struct ServiceEnvironment {
  std::string service;
  std::string version;
  std::string device_id;
  std::string run_dir;
  std::string health_sock;

  // Throws std::runtime_error naming the missing variable.
  static ServiceEnvironment fromProcess();

  // Where sensor-sim serves its readings to the other services of the same device.
  std::string sensorDataSocket() const { return run_dir + "/sensor-sim.data"; }
};

// Blocks SIGTERM and SIGINT in the calling thread and in every thread it starts afterwards.
void blockTerminationSignals();

// Sleeps for the period or until SIGTERM or SIGINT arrives; true means the service must stop.
bool waitForTermination(std::chrono::milliseconds period);

void logLine(const std::string& message);

}  // namespace ubos::sim
