#include "ultrabot_drivers/virtual_sensors.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace ultrabot
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
}  // namespace

VirtualLidar::VirtualLidar(
  std::vector<Segment> walls, std::function<Pose2D()> sensor_pose, Config config)
: walls_(std::move(walls)), sensor_pose_(std::move(sensor_pose)), config_(config)
{
  if (config_.samples < 1 || config_.range_max <= config_.range_min) {
    throw std::invalid_argument("lidar needs at least one sample and range_max > range_min");
  }
}

bool VirtualLidar::read(RangeScan & scan)
{
  if (!available_) {
    return false;
  }
  const Pose2D pose = sensor_pose_();
  scan.angle_min = -kPi;
  scan.angle_increment = 2.0 * kPi / config_.samples;
  scan.range_min = config_.range_min;
  scan.range_max = config_.range_max;
  scan.ranges.assign(static_cast<size_t>(config_.samples), std::numeric_limits<float>::infinity());
  std::normal_distribution<double> noise(0.0, config_.noise_stddev > 0.0 ? config_.noise_stddev : 1.0);

  for (int i = 0; i < config_.samples; ++i) {
    const double angle = pose.yaw + scan.angle_min + i * scan.angle_increment;
    const double dx = std::cos(angle);
    const double dy = std::sin(angle);
    double nearest = std::numeric_limits<double>::infinity();
    for (const Segment & wall : walls_) {
      const double sx = wall.x2 - wall.x1;
      const double sy = wall.y2 - wall.y1;
      const double denominator = dx * sy - dy * sx;
      if (std::abs(denominator) < 1e-12) {
        continue;
      }
      const double ox = wall.x1 - pose.x;
      const double oy = wall.y1 - pose.y;
      const double along_ray = (ox * sy - oy * sx) / denominator;
      const double along_wall = (ox * dy - oy * dx) / denominator;
      if (along_ray >= 0.0 && along_wall >= 0.0 && along_wall <= 1.0 && along_ray < nearest) {
        nearest = along_ray;
      }
    }
    if (config_.noise_stddev > 0.0 && std::isfinite(nearest)) {
      nearest += noise(random_);
    }
    if (nearest >= config_.range_min && nearest <= config_.range_max) {
      scan.ranges[static_cast<size_t>(i)] = static_cast<float>(nearest);
    }
  }
  return true;
}

VirtualImu::VirtualImu(
  std::function<std::pair<double, double>()> forward_and_yaw_rate, double period_s)
: motion_(std::move(forward_and_yaw_rate)), period_s_(period_s) {}

bool VirtualImu::read(InertialReading & reading)
{
  if (!available_) {
    return false;
  }
  const auto [forward, yaw_rate] = motion_();
  reading.yaw_rate = yaw_rate;
  reading.forward_acceleration = (forward - previous_forward_) / period_s_;
  previous_forward_ = forward;
  return true;
}

}  // namespace ultrabot
