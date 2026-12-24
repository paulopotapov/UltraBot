#pragma once

#include <atomic>
#include <functional>
#include <random>
#include <utility>
#include <vector>

#include "ultrabot_drivers/devices.hpp"

namespace ultrabot
{

struct Segment
{
  double x1, y1, x2, y2;
};

/// Planar laser scanner in a world of straight walls.
class VirtualLidar : public RangeSensor
{
public:
  struct Config
  {
    int samples{360};
    double range_min{0.1};
    double range_max{12.0};
    double noise_stddev{0.0};
  };

  VirtualLidar(std::vector<Segment> walls, std::function<Pose2D()> sensor_pose, Config config);
  bool read(RangeScan & scan) override;
  void setAvailable(bool available) {available_ = available;}

private:
  const std::vector<Segment> walls_;
  const std::function<Pose2D()> sensor_pose_;
  const Config config_;
  std::atomic<bool> available_{true};
  std::mt19937 random_{1};  // fixed seed: a run can be repeated
};

/// Rates derived from the true wheel speeds.
class VirtualImu : public InertialSensor
{
public:
  VirtualImu(std::function<std::pair<double, double>()> forward_and_yaw_rate, double period_s);
  bool read(InertialReading & reading) override;
  void setAvailable(bool available) {available_ = available;}

private:
  const std::function<std::pair<double, double>()> motion_;
  const double period_s_;
  double previous_forward_{0.0};
  std::atomic<bool> available_{true};
};

}  // namespace ultrabot
