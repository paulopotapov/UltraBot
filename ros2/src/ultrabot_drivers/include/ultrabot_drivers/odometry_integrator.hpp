#pragma once

#include <cmath>
#include <optional>

namespace ultrabot
{

/// Position of a differential drive from its wheel angles, and from a gyro when there is one.
class OdometryIntegrator
{
public:
  OdometryIntegrator(double wheel_separation, double wheel_diameter)
  : separation_(wheel_separation), radius_(wheel_diameter / 2.0) {}

  /// `gyro_yaw_rate`: rad/s, or nothing to use the wheels for the turn too.
  /// Returns false for the first reading and for a time that did not advance.
  bool update(double left, double right, double stamp_s, std::optional<double> gyro_yaw_rate)
  {
    const double dt = stamp_s - stamp_s_;
    if (!started_ || dt <= 0.0) {
      if (!started_ || dt < 0.0) {  // the clock went back: go on from here, without a jump
        left_ = left;
        right_ = right;
        stamp_s_ = stamp_s;
        started_ = true;
      }
      return false;
    }
    const double left_distance = (left - left_) * radius_;
    const double right_distance = (right - right_) * radius_;
    const double distance = (left_distance + right_distance) / 2.0;
    const double turn = gyro_yaw_rate ?
      *gyro_yaw_rate * dt : (right_distance - left_distance) / separation_;
    x += distance * std::cos(yaw + turn / 2.0);
    y += distance * std::sin(yaw + turn / 2.0);
    yaw = std::remainder(yaw + turn, 2.0 * 3.14159265358979323846);
    forward_speed = distance / dt;
    yaw_rate = turn / dt;
    left_ = left;
    right_ = right;
    stamp_s_ = stamp_s;
    return true;
  }

  double x{0.0}, y{0.0}, yaw{0.0}, forward_speed{0.0}, yaw_rate{0.0};

private:
  double separation_, radius_;
  double left_{0.0}, right_{0.0}, stamp_s_{0.0};
  bool started_{false};
};

}  // namespace ultrabot
