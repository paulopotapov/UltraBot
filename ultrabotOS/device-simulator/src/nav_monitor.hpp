#pragma once

#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "sensor_model.hpp"

namespace ubos::sim {

// Judges the freshness of the sensor data and derives an informational obstacle zone from it.
// It produces no motion command.
class NavMonitor {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;

  NavMonitor(SensorModel::Features features, TimePoint start);

  // Call once per cycle with the newest sample, or nothing when there was no usable answer.
  // Returns a message when the data became stale or fresh again.
  std::optional<std::string> onSample(TimePoint now,
                                      const std::optional<std::vector<Reading>>& sample);
  std::string health(TimePoint now) const;

  static constexpr std::chrono::milliseconds kStaleAfter{1'500};
  static constexpr std::chrono::milliseconds kStalled{3'000};

 private:
  bool freshLocked(TimePoint now) const {
    return last_data_ && now - *last_data_ <= kStaleAfter;
  }

  mutable std::mutex mutex_;
  SensorModel::Features features_;
  TimePoint start_;
  TimePoint last_cycle_;
  std::optional<TimePoint> last_data_;
  bool was_fresh_ = false;
  double distance_m_ = 0;
};

const char* obstacleZone(double distance_m);

}  // namespace ubos::sim
