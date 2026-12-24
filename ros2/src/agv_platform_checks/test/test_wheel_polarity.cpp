// Records what the unmodified code does with the wheel polarities. It does not say which setting
// the real robot needs: nobody on this project has seen its wiring. See docs/investigations.md
#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>

#include <cmath>
#include <utility>

#include "command_limiter.hpp"
#include "odometry_calculator.hpp"

namespace
{
int sign(int value) {return (value > 0) - (value < 0);}

// The wheels and the command of CommandLimiterTest.AppliesClampingAndWheelPolarities
std::pair<int, int> speeds(double linear, double angular, int left, int right)
{
  geometry_msgs::msg::Twist command;
  command.linear.x = linear;
  command.angular.z = angular;
  const auto [l, r] = CommandLimiter(0.6, 0.2, 1.0, 1.5, left, right).computeWheelSpeeds(command);
  return {sign(l), sign(r)};
}
}  // namespace

TEST(WheelPolarity, PlusOneKeepsTheSignAndMinusOneInvertsIt)
{
  using Signs = std::pair<int, int>;
  // Forwards, turning left while driving fast: both wheels go forwards
  EXPECT_EQ(speeds(2.0, 3.0, 1, 1), Signs(1, 1));
  EXPECT_EQ(speeds(2.0, 3.0, 1, -1), Signs(1, -1));   // what the failing test sets
  EXPECT_EQ(speeds(2.0, 3.0, -1, 1), Signs(-1, 1));   // what it expects
  EXPECT_EQ(speeds(2.0, 3.0, -1, -1), Signs(-1, -1));
  // Turning on the spot to the left: the left wheel goes backwards
  EXPECT_EQ(speeds(0.0, 1.0, 1, 1), Signs(-1, 1));
  EXPECT_EQ(speeds(0.0, 1.0, 1, -1), Signs(-1, -1));
}

TEST(WheelPolarity, OdometryAgreesWithTheCommandForAnySetting)
{
  // The encoder value is corrected with the same polarity as the command. So odometry shows the
  // motion that was asked for even when the setting is wrong for the wiring.
  for (const int left : {1, -1}) {
    for (const int right : {1, -1}) {
      geometry_msgs::msg::Twist command;
      command.linear.x = 0.02;
      const auto [l, r] = CommandLimiter(0.5, 0.17, 1.0, 1.5, left, right).computeWheelSpeeds(command);
      OdometryCalculator odometry(0.5, 0.17, left, right);
      for (int i = 0; i < 100; i++) {
        odometry.update(l, r, 0.02);
      }
      double x, y, yaw;
      odometry.getPose(x, y, yaw);
      EXPECT_GT(x, 0.02) << left << " " << right;
      EXPECT_NEAR(yaw, 0.0, 1e-9) << left << " " << right;
    }
  }
}
