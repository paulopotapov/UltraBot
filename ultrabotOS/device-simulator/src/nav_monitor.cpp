#include "nav_monitor.hpp"

#include <cstdio>

namespace ubos::sim {
namespace {

long long elapsedMs(std::chrono::steady_clock::duration duration) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}

}  // namespace

const char* obstacleZone(double distance_m) {
  if (distance_m < 0.8) return "near";
  if (distance_m < 1.8) return "caution";
  return "clear";
}

NavMonitor::NavMonitor(SensorModel::Features features, TimePoint start)
    : features_(features), start_(start), last_cycle_(start) {}

std::optional<std::string> NavMonitor::onSample(TimePoint now,
                                                const std::optional<std::vector<Reading>>& sample) {
  const std::scoped_lock lock(mutex_);
  last_cycle_ = now;
  const std::string wanted = features_ == SensorModel::Features::kFiltered
                                 ? "lidar_min_distance_filtered"
                                 : "lidar_min_distance";
  if (sample) {
    for (const auto& reading : *sample) {
      if (reading.name != wanted) continue;
      distance_m_ = reading.value;
      last_data_ = now;
      break;
    }
  }
  const bool fresh = freshLocked(now);
  if (fresh == was_fresh_) return std::nullopt;
  was_fresh_ = fresh;
  return fresh ? "sensor data is fresh" : "sensor data is stale";
}

std::string NavMonitor::health(TimePoint now) const {
  const std::scoped_lock lock(mutex_);
  if (now - last_cycle_ > kStalled) return "FAIL processing loop stalled";
  if (!last_data_) {
    return "FAIL no sensor data received for " + std::to_string(elapsedMs(now - start_)) + " ms";
  }
  if (!freshLocked(now)) {
    return "FAIL sensor data stale for " + std::to_string(elapsedMs(now - *last_data_)) + " ms";
  }
  char text[96];
  if (features_ == SensorModel::Features::kFiltered) {
    std::snprintf(text, sizeof(text), "OK zone %s, filtered obstacle distance %.2f m",
                  obstacleZone(distance_m_), distance_m_);
  } else {
    std::snprintf(text, sizeof(text), "OK obstacle distance %.2f m", distance_m_);
  }
  return text;
}

}  // namespace ubos::sim
