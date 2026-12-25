// The node above the hardware boundary, with devices that are neither real nor the virtual robot's.
#include <gtest/gtest.h>

#include <chrono>
#include <memory>

#include "ultrabot_drivers/sensor_node.hpp"

namespace
{
struct Encoders : ultrabot::WheelEncoders
{
  bool read(ultrabot::WheelReading & reading) override
  {
    reading = {1.0, 2.0, 3.0, 4.0};
    return ready;
  }
  bool ready{true};
};

struct Range : ultrabot::RangeSensor
{
  bool read(ultrabot::RangeScan & scan) override
  {
    scan = {-1.0, 0.5, 0.1, 9.0, {1.0F, 2.0F, 3.0F}, 5.0};
    return ready;
  }
  bool ready{true};
};

struct Inertia : ultrabot::InertialSensor
{
  bool read(ultrabot::InertialReading & reading) override
  {
    reading = {0.3, 0.1};
    return ready;
  }
  bool ready{true};
};
}  // namespace

TEST(SensorNode, PublishesReadingsAndIsSilentWithoutThem)
{
  rclcpp::init(0, nullptr);
  {
    auto encoders = std::make_shared<Encoders>();
    auto range = std::make_shared<Range>();
    auto inertia = std::make_shared<Inertia>();
    auto node = std::make_shared<ultrabot::SensorNode>(encoders, range, inertia);
    auto reader = std::make_shared<rclcpp::Node>("reader");
    sensor_msgs::msg::JointState joints;
    sensor_msgs::msg::LaserScan scan;
    sensor_msgs::msg::Imu imu;
    int counts[3] = {0, 0, 0};
    auto a = reader->create_subscription<sensor_msgs::msg::JointState>(
      "joint_states", 20, [&](sensor_msgs::msg::JointState::ConstSharedPtr m) {joints = *m; ++counts[0];});
    auto b = reader->create_subscription<sensor_msgs::msg::LaserScan>(
      "scan", rclcpp::SensorDataQoS(),
      [&](sensor_msgs::msg::LaserScan::ConstSharedPtr m) {scan = *m; ++counts[1];});
    auto c = reader->create_subscription<sensor_msgs::msg::Imu>(
      "imu", rclcpp::SensorDataQoS(), [&](sensor_msgs::msg::Imu::ConstSharedPtr m) {imu = *m; ++counts[2];});
    rclcpp::executors::SingleThreadedExecutor executor;
    executor.add_node(node);
    executor.add_node(reader);
    const auto spin = [&](double seconds, bool until_all = false) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < end &&
          !(until_all && counts[0] && counts[1] && counts[2]))
        {
          executor.spin_once(std::chrono::milliseconds(10));
        }
      };
    spin(10.0, true);
    ASSERT_TRUE(counts[0] && counts[1] && counts[2]);
    EXPECT_EQ(joints.position[1], 2.0);
    EXPECT_EQ(joints.velocity[0], 3.0);
    EXPECT_FLOAT_EQ(scan.angle_max, 0.0F);
    EXPECT_EQ(scan.ranges.size(), 3U);
    // The stamp says when it was measured, not when it was sent
    const double age = (reader->now() - rclcpp::Time(scan.header.stamp)).seconds();
    EXPECT_GE(age, 5.0);
    EXPECT_LT(age, 16.0);
    EXPECT_EQ(imu.angular_velocity.z, 0.3);
    EXPECT_EQ(imu.orientation_covariance[0], -1.0);

    // One device falls silent, the others go on
    range->ready = false;
    spin(0.3);
    counts[0] = counts[1] = counts[2] = 0;
    spin(0.5);
    EXPECT_GT(counts[0], 0);
    EXPECT_EQ(counts[1], 0);
    EXPECT_GT(counts[2], 0);
    encoders->ready = inertia->ready = false;
    spin(0.3);
    counts[0] = counts[2] = 0;
    spin(0.5);
    EXPECT_EQ(counts[0] + counts[1] + counts[2], 0);
  }
  rclcpp::shutdown();
}
