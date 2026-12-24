#include <gtest/gtest.h>

#include <cmath>
#include <memory>
#include <stdexcept>

#include "command_limiter.hpp"
#include "ultrabot_drivers/virtual_drive.hpp"
#include "ultrabot_drivers/virtual_sensors.hpp"

using ultrabot::DriveFault;
using ultrabot::VirtualDrive;

namespace
{
std::unique_ptr<VirtualDrive> readyDrive()
{
  auto drive = std::make_unique<VirtualDrive>();
  drive->setManualStepping(true);
  EXPECT_TRUE(drive->initialize("virtual"));
  return drive;
}

void run(VirtualDrive & drive, double seconds)
{
  for (int i = 0; i < static_cast<int>(seconds * 100.0); ++i) {
    drive.step(0.01);
  }
}
}  // namespace

TEST(VirtualDrive, RefusesCommandsBeforeInitialize)
{
  VirtualDrive drive;
  EXPECT_FALSE(drive.isOperational());
  EXPECT_FALSE(drive.setVelocity(1000, 1000));
}

TEST(VirtualDrive, MovesAsFarAsTheDriverLimiterAsks)
{
  auto drive = readyDrive();
  CommandLimiter limiter(0.5, 0.17, 1.0, 1.0, 1, 1);
  geometry_msgs::msg::Twist command;
  command.linear.x = 0.15;
  const auto [left, right] = limiter.computeWheelSpeeds(command);
  ASSERT_LT(left, CommandLimiter::kMaxCommandMrpm);
  ASSERT_TRUE(drive->setVelocity(left, right));
  run(*drive, 5.0);
  EXPECT_NEAR(drive->truePose().x, 0.75, 0.02);
  EXPECT_NEAR(drive->truePose().yaw, 0.0, 1e-6);
}

// agv-platform limits each wheel to 20000 mRPM. With its 0.17 m wheels that is 0.178 m/s, although
// its parameters allow 1.0 m/s. Our speeds must stay below this.
TEST(VirtualDrive, DriverLimiterCapsTheSpeedAt178MillimetresPerSecond)
{
  auto drive = readyDrive();
  CommandLimiter limiter(0.5, 0.17, 1.0, 1.0, 1, 1);
  geometry_msgs::msg::Twist command;
  command.linear.x = 1.0;
  const auto [left, right] = limiter.computeWheelSpeeds(command);
  EXPECT_EQ(left, CommandLimiter::kMaxCommandMrpm);
  drive->setVelocity(left, right);
  run(*drive, 10.0);
  EXPECT_NEAR(drive->truePose().x, 1.78, 0.02);
}

TEST(VirtualDrive, PositiveTurnIsToTheLeft)
{
  auto drive = readyDrive();
  drive->setVelocity(-5000, 5000);
  run(*drive, 1.0);
  EXPECT_GT(drive->truePose().yaw, 0.1);
}

TEST(VirtualDrive, StopStaysUntilInitializedAgain)
{
  auto drive = readyDrive();
  drive->setVelocity(5000, 5000);
  run(*drive, 0.5);
  drive->emergencyStop("test");
  EXPECT_FALSE(drive->setVelocity(5000, 5000));
  run(*drive, 1.0);
  EXPECT_EQ(drive->getVelocity(), std::make_pair(0, 0));
  EXPECT_TRUE(drive->initialize("virtual"));
  EXPECT_TRUE(drive->setVelocity(100, 100));
}

TEST(VirtualDrive, MissingDriveFailsInitialize)
{
  VirtualDrive drive;
  drive.setFault(DriveFault::RefuseInitialize);
  EXPECT_FALSE(drive.initialize("virtual"));
  EXPECT_FALSE(drive.isOperational());
}

TEST(VirtualDrive, LostConnectionStopsWheelsAndFeedback)
{
  auto drive = readyDrive();
  int updates = 0;
  drive->registerUpdateCallback([&](int, int) {++updates;});
  drive->setVelocity(5000, 5000);
  run(*drive, 0.5);
  EXPECT_EQ(updates, 50);
  drive->setFault(DriveFault::LostConnection);
  EXPECT_FALSE(drive->isOperational());
  EXPECT_FALSE(drive->setVelocity(5000, 5000));
  run(*drive, 1.0);
  EXPECT_EQ(updates, 50);
  EXPECT_EQ(drive->trueVelocity(), std::make_pair(0, 0));
}

TEST(VirtualDrive, FrozenEncoderHidesTheRealSpeed)
{
  auto drive = readyDrive();
  drive->setFault(DriveFault::FrozenEncoder);
  drive->setVelocity(5000, 5000);
  run(*drive, 1.0);
  EXPECT_EQ(drive->getVelocity(), std::make_pair(0, 0));
  EXPECT_NEAR(drive->trueVelocity().first, 5000, 5);
  EXPECT_TRUE(drive->isOperational());
}

TEST(VirtualDrive, StuckWheelTurnsTheRobot)
{
  auto drive = readyDrive();
  drive->setFault(DriveFault::LeftWheelStuck);
  drive->setVelocity(5000, 5000);
  run(*drive, 1.0);
  EXPECT_EQ(drive->getVelocity().first, 0);
  EXPECT_GT(drive->truePose().yaw, 0.05);
}

TEST(VirtualDrive, FaultNames)
{
  DriveFault fault;
  EXPECT_TRUE(ultrabot::parseFault("lost_connection", fault));
  EXPECT_EQ(fault, DriveFault::LostConnection);
  EXPECT_FALSE(ultrabot::parseFault("unknown", fault));
}

TEST(VirtualDrive, EncodersFollowTheWheelsUntilTheConnectionIsLost)
{
  VirtualDrive missing;
  ultrabot::WheelReading reading;
  EXPECT_FALSE(missing.read(reading));

  auto drive = readyDrive();
  drive->setVelocity(6000, -6000);  // a tenth of a turn each second
  run(*drive, 10.0);
  ASSERT_TRUE(drive->read(reading));
  EXPECT_NEAR(reading.left_speed, 0.628, 0.001);
  EXPECT_NEAR(reading.left_angle, 6.28, 0.05);
  EXPECT_NEAR(reading.right_angle, -6.28, 0.05);
  drive->setFault(DriveFault::LostConnection);
  EXPECT_FALSE(drive->read(reading));
}

TEST(VirtualDrive, RefusesAnImpossibleGeometry)
{
  EXPECT_THROW(VirtualDrive({0.0, 0.17}), std::invalid_argument);
  EXPECT_THROW(VirtualDrive({0.5, 0.17}, 0.0), std::invalid_argument);
}

TEST(VirtualLidar, MeasuresWalls)
{
  ultrabot::VirtualLidar::Config config;
  config.samples = 4;  // back, right, front, left
  ultrabot::VirtualLidar lidar(
    {{2, -5, 2, 5}, {-1, -5, -1, 5}, {-5, 40, 5, 40}}, [] {return ultrabot::Pose2D{};}, config);
  ultrabot::RangeScan scan;
  ASSERT_TRUE(lidar.read(scan));
  ASSERT_EQ(scan.ranges.size(), 4U);
  EXPECT_NEAR(scan.ranges[0], 1.0, 1e-6);
  EXPECT_TRUE(std::isinf(scan.ranges[1]));  // nothing there
  EXPECT_NEAR(scan.ranges[2], 2.0, 1e-6);
  EXPECT_TRUE(std::isinf(scan.ranges[3]));  // beyond range_max
  lidar.setAvailable(false);
  EXPECT_FALSE(lidar.read(scan));
}

TEST(VirtualImu, ReportsRatesAndUnavailability)
{
  double forward = 0.0;
  ultrabot::VirtualImu imu([&] {return std::make_pair(forward, 0.3);}, 0.1);
  ultrabot::InertialReading reading;
  ASSERT_TRUE(imu.read(reading));
  forward = 0.05;
  ASSERT_TRUE(imu.read(reading));
  EXPECT_NEAR(reading.forward_acceleration, 0.5, 1e-9);
  EXPECT_NEAR(reading.yaw_rate, 0.3, 1e-9);
  imu.setAvailable(false);
  EXPECT_FALSE(imu.read(reading));
}
