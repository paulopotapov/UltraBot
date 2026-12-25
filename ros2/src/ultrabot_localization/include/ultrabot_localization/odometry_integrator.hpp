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
  /// Returns false for the first reading, for a time that did not advance and for wheel angles that are
  /// no numbers. A gyro reading that is no number counts as nothing.
  bool update(double left, double right, double stamp_s, std::optional<double> gyro_yaw_rate)
  {
    if (!std::isfinite(left) || !std::isfinite(right)) {
      return false;  // one such reading would spoil the position for good
    }
    if (gyro_yaw_rate && !std::isfinite(*gyro_yaw_rate)) {
      gyro_yaw_rate.reset();
    }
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
    double turn = (right_distance - left_distance) / separation_;
    // One gyro reading says nothing about a long gap, and the wheels still count across one. A gyro
    // that reports a slow turn while both wheels stand still is only drifting
    const bool drift = gyro_yaw_rate && left == left_ && right == right_ && std::abs(*gyro_yaw_rate) < kDrift;
    if (gyro_yaw_rate && dt < kGap && !drift) {
      turn = *gyro_yaw_rate * dt;
    }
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
  static constexpr double kGap = 0.2;     // seconds
  static constexpr double kDrift = 0.02;  // rad/s. Chosen, not measured
  double separation_, radius_;
  double left_{0.0}, right_{0.0}, stamp_s_{0.0};
  bool started_{false};
};

}  // namespace ultrabot
