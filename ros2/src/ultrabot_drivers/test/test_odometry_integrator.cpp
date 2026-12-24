#include <gtest/gtest.h>

#include "ultrabot_drivers/odometry_integrator.hpp"

using ultrabot::OdometryIntegrator;

TEST(OdometryIntegrator, StraightAndTurn)
{
  OdometryIntegrator odometry(0.5, 0.2);  // radius 0.1
  EXPECT_FALSE(odometry.update(3.0, 5.0, 1.0, std::nullopt));  // where the wheels were does not matter
  EXPECT_TRUE(odometry.update(13.0, 15.0, 2.0, std::nullopt));
  EXPECT_NEAR(odometry.x, 1.0, 1e-9);
  EXPECT_NEAR(odometry.forward_speed, 1.0, 1e-9);
  EXPECT_TRUE(odometry.update(12.0, 16.0, 3.0, std::nullopt));  // 0.1 m each way
  EXPECT_NEAR(odometry.yaw, 0.4, 1e-9);
  EXPECT_NEAR(odometry.x, 1.0, 1e-9);
}

TEST(OdometryIntegrator, GyroWinsOverWheelsThatSlip)
{
  OdometryIntegrator odometry(0.5, 0.2);
  odometry.update(0.0, 0.0, 0.5, 0.0);
  odometry.update(-1.0, 1.0, 1.5, 0.1);
  EXPECT_NEAR(odometry.yaw, 0.1, 1e-9);
}

TEST(OdometryIntegrator, ClockThatGoesBackDoesNotMoveTheRobot)
{
  OdometryIntegrator odometry(0.5, 0.2);
  odometry.update(0.0, 0.0, 10.0, std::nullopt);
  odometry.update(1.0, 1.0, 11.0, std::nullopt);
  const double x = odometry.x;
  EXPECT_FALSE(odometry.update(50.0, 50.0, 1.0, std::nullopt));
  EXPECT_FALSE(odometry.update(50.0, 50.0, 1.0, std::nullopt));
  EXPECT_TRUE(odometry.update(51.0, 51.0, 2.0, std::nullopt));
  EXPECT_NEAR(odometry.x, x + 0.1, 1e-9);
}
