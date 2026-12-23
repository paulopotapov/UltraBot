#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace ubos::sim {

struct Reading {
  std::string name;
  double value;
  std::string unit;
};

std::string toJson(const std::vector<Reading>& readings);
// Nothing when the text is not a JSON array of readings.
std::optional<std::vector<Reading>> readingsFromJson(std::string_view text);

// A synthetic robot that follows a closed patrol path in a made-up corridor. The values exist to
// exercise the platform; they are not measurements and no motor is involved.
class SensorModel {
 public:
  enum class Features { kBasic = 1, kFiltered = 2 };
  using TimePoint = std::chrono::steady_clock::time_point;

  SensorModel(std::string_view device_id, Features features, TimePoint start);

  void step(TimePoint now);
  void disconnect(TimePoint now, std::chrono::milliseconds duration);
  bool connected(TimePoint now) const;
  // Empty while the sensors are disconnected: old values are never repeated as new ones.
  std::vector<Reading> readings(TimePoint now) const;

  // The protocol of the sensor-sim socket: HEALTH, READINGS and DISCONNECT <ms>.
  std::string handle(std::string_view request, TimePoint now);

  static constexpr std::chrono::milliseconds kMaxDisconnect{120'000};
  static constexpr std::chrono::milliseconds kStalled{2'000};

 private:
  bool connectedLocked(TimePoint now) const { return now >= disconnected_until_; }

  mutable std::mutex mutex_;
  Features features_;
  std::mt19937_64 random_;
  std::normal_distribution<double> noise_{0.0, 1.0};
  TimePoint last_step_;
  TimePoint disconnected_until_{};
  double path_angle_;
  double battery_percent_;
  bool charging_ = false;
  double lidar_min_m_ = 0;
  double lidar_filtered_m_ = 0;
  double speed_mps_ = 0;
  std::uint64_t steps_ = 0;
};

}  // namespace ubos::sim
