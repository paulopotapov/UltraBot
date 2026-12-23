#include "sensor_model.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <numbers>

#include <nlohmann/json.hpp>

namespace ubos::sim {
namespace {

constexpr double kPathRadiusM = 6.0;
constexpr double kDischargePercentPerS = 100.0 / (4.0 * 3600.0);
constexpr double kChargePercentPerS = 100.0 / 1800.0;
constexpr double kLidarFilterSeconds = 1.0;

// FNV-1a: std::hash may differ between library versions, and a device must keep its own pattern.
std::uint64_t stableHash(std::string_view text) {
  std::uint64_t hash = 0xcbf29ce484222325ULL;
  for (const char c : text) {
    hash ^= static_cast<unsigned char>(c);
    hash *= 0x100000001b3ULL;
  }
  return hash;
}

double rounded(double value, double scale) { return std::round(value * scale) / scale; }

}  // namespace

std::string toJson(const std::vector<Reading>& readings) {
  auto array = nlohmann::ordered_json::array();
  for (const auto& reading : readings) {
    array.push_back({{"name", reading.name}, {"value", reading.value}, {"unit", reading.unit}});
  }
  return array.dump();
}

std::optional<std::vector<Reading>> readingsFromJson(std::string_view text) {
  const auto parsed = nlohmann::json::parse(text, nullptr, false);
  if (!parsed.is_array()) return std::nullopt;
  std::vector<Reading> readings;
  for (const auto& item : parsed) {
    if (!item.is_object()) return std::nullopt;
    const auto name = item.find("name");
    const auto value = item.find("value");
    const auto unit = item.find("unit");
    if (name == item.end() || !name->is_string() || value == item.end() || !value->is_number() ||
        unit == item.end() || !unit->is_string()) {
      return std::nullopt;
    }
    readings.push_back({name->get<std::string>(), value->get<double>(), unit->get<std::string>()});
  }
  return readings;
}

SensorModel::SensorModel(std::string_view device_id, Features features, TimePoint start)
    : features_(features), random_(stableHash(device_id)), last_step_(start) {
  std::uniform_real_distribution<double> angle(0.0, 2.0 * std::numbers::pi);
  std::uniform_real_distribution<double> battery(55.0, 98.0);
  path_angle_ = angle(random_);
  battery_percent_ = battery(random_);
}

void SensorModel::step(TimePoint now) {
  const std::scoped_lock lock(mutex_);
  const double dt = std::clamp(std::chrono::duration<double>(now - last_step_).count(), 0.0, 1.0);
  last_step_ = now;
  ++steps_;

  speed_mps_ = std::max(0.0, 0.5 + 0.2 * std::sin(path_angle_ * 3.0) + 0.01 * noise_(random_));
  if (charging_) speed_mps_ = 0.0;
  path_angle_ = std::fmod(path_angle_ + speed_mps_ / kPathRadiusM * dt, 2.0 * std::numbers::pi);

  const double wall = 2.2 + 1.4 * std::sin(path_angle_ * 2.0) + 0.5 * std::sin(path_angle_ * 5.0);
  lidar_min_m_ = std::clamp(wall + 0.04 * noise_(random_), 0.1, 30.0);
  if (steps_ == 1) {
    lidar_filtered_m_ = lidar_min_m_;
  } else {
    lidar_filtered_m_ += (lidar_min_m_ - lidar_filtered_m_) * (1.0 - std::exp(-dt / kLidarFilterSeconds));
  }

  battery_percent_ += (charging_ ? kChargePercentPerS : -kDischargePercentPerS) * dt;
  battery_percent_ = std::clamp(battery_percent_, 0.0, 100.0);
  if (battery_percent_ <= 20.0) charging_ = true;
  if (battery_percent_ >= 98.0) charging_ = false;
}

void SensorModel::disconnect(TimePoint now, std::chrono::milliseconds duration) {
  const std::scoped_lock lock(mutex_);
  disconnected_until_ = now + duration;
}

bool SensorModel::connected(TimePoint now) const {
  const std::scoped_lock lock(mutex_);
  return connectedLocked(now);
}

std::vector<Reading> SensorModel::readings(TimePoint now) const {
  const std::scoped_lock lock(mutex_);
  if (!connectedLocked(now) || steps_ == 0) return {};
  std::vector<Reading> result{
      {"lidar_min_distance", rounded(lidar_min_m_, 1000), "m"},
      {"battery_level", rounded(battery_percent_, 100), "%"},
      {"battery_voltage", rounded(44.0 + 0.1 * battery_percent_, 100), "V"},
      {"odom_x", rounded(kPathRadiusM * std::cos(path_angle_), 1000), "m"},
      {"odom_y", rounded(kPathRadiusM * std::sin(path_angle_), 1000), "m"},
      {"odom_speed", rounded(speed_mps_, 1000), "m/s"},
  };
  if (features_ == Features::kFiltered) {
    result.push_back({"lidar_min_distance_filtered", rounded(lidar_filtered_m_, 1000), "m"});
    result.push_back(
        {"battery_runtime", rounded(battery_percent_ / kDischargePercentPerS / 60.0, 10), "min"});
  }
  return result;
}

std::string SensorModel::handle(std::string_view request, TimePoint now) {
  if (request == "READINGS") return toJson(readings(now));
  if (request == "HEALTH") {
    const std::scoped_lock lock(mutex_);
    if (now - last_step_ > kStalled) return "FAIL simulation loop stalled";
    // The process itself works, so a lost sensor is reported but is not a reason to restart it.
    if (!connectedLocked(now)) return "OK simulated sensors disconnected";
    return "OK simulated sensors streaming";
  }
  constexpr std::string_view kDisconnect = "DISCONNECT ";
  if (request.starts_with(kDisconnect)) {
    const std::string_view number = request.substr(kDisconnect.size());
    long long ms = 0;
    const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), ms);
    if (error != std::errc{} || end != number.data() + number.size() || ms < 0 ||
        ms > kMaxDisconnect.count()) {
      return "FAIL DISCONNECT needs 0 to 120000 milliseconds";
    }
    disconnect(now, std::chrono::milliseconds(ms));
    return "OK";
  }
  return "FAIL unknown request";
}

}  // namespace ubos::sim
