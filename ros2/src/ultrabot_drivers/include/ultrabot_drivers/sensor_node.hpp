#pragma once

#include <memory>

#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>

#include "ultrabot_drivers/devices.hpp"

namespace ultrabot
{

/// Publishes what the sensors measure. It knows the interfaces only, so real and virtual devices use
/// the same code. A device without new data is silent: no old value is ever sent as a new one.
class SensorNode : public rclcpp::Node
{
public:
  SensorNode(
    std::shared_ptr<WheelEncoders> encoders, std::shared_ptr<RangeSensor> range,
    std::shared_ptr<InertialSensor> inertial,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

private:
  void publishWheels();
  void publishScan();
  void publishInertia();

  std::shared_ptr<WheelEncoders> encoders_;
  std::shared_ptr<RangeSensor> range_;
  std::shared_ptr<InertialSensor> inertial_;
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr joints_pub_;
  rclcpp::Publisher<sensor_msgs::msg::LaserScan>::SharedPtr scan_pub_;
  rclcpp::Publisher<sensor_msgs::msg::Imu>::SharedPtr imu_pub_;
  rclcpp::TimerBase::SharedPtr wheels_timer_, scan_timer_, imu_timer_;
};

}  // namespace ultrabot
