#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "fleet.pb.h"
#include "ubos/clock.hpp"
#include "ubos/supervisor.hpp"

namespace ubos {

namespace pb = ultrabotos::v1;

inline constexpr const char* kSensorService = "sensor-sim";

// Parses the READINGS answer; nothing when it is not a list of readings.
std::optional<std::vector<pb::SimulatedReading>> parse_readings(const std::string& json);

// Reads the simulated sensors of the running release and reports when they
// disappear and return. Used from one thread.
class SensorMonitor {
 public:
  SensorMonitor(const Supervisor& supervisor, std::function<void(pb::DeviceEvent)> on_event);
  // `experiment_id` is attached to a disconnection noticed now.
  std::vector<pb::SimulatedReading> poll(const std::string& experiment_id);
  [[nodiscard]] bool disconnected() const { return disconnected_at_.has_value(); }

 private:
  const Supervisor& supervisor_;
  std::function<void(pb::DeviceEvent)> on_event_;
  bool seen_ = false;
  std::optional<TimePoint> disconnected_at_;
  std::string experiment_id_;
};

}  // namespace ubos
