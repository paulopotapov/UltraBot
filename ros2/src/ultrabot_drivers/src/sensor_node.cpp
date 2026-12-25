#include "ultrabot_drivers/sensor_node.hpp"

#include <chrono>
#include <utility>

namespace ultrabot
{

SensorNode::SensorNode(
  std::shared_ptr<WheelEncoders> encoders, std::shared_ptr<RangeSensor> range,
  std::shared_ptr<InertialSensor> inertial, const rclcpp::NodeOptions & options)
: Node("sensors", options), encoders_(std::move(encoders)), range_(std::move(range)),
  inertial_(std::move(inertial)),
  joints_pub_(create_publisher<sensor_msgs::msg::JointState>("joint_states", 20)),
  scan_pub_(create_publisher<sensor_msgs::msg::LaserScan>("scan", rclcpp::SensorDataQoS())),
  imu_pub_(create_publisher<sensor_msgs::msg::Imu>("imu", rclcpp::SensorDataQoS()))
{
  using std::chrono_literals::operator""ms;
  wheels_timer_ = create_wall_timer(20ms, [this] {publishWheels();});
  scan_timer_ = create_wall_timer(100ms, [this] {publishScan();});
  imu_timer_ = create_wall_timer(20ms, [this] {publishInertia();});
}

void SensorNode::publishWheels()
{
  WheelReading reading;
  if (!encoders_->read(reading)) {
    return;
  }
  sensor_msgs::msg::JointState message;
  message.header.stamp = now() - rclcpp::Duration::from_seconds(reading.age);
  message.name = {"left_wheel_joint", "right_wheel_joint"};
  message.position = {reading.left_angle, reading.right_angle};
  message.velocity = {reading.left_speed, reading.right_speed};
  joints_pub_->publish(message);
}

void SensorNode::publishScan()
{
  RangeScan scan;
  if (!range_->read(scan) || scan.ranges.empty()) {
    return;
  }
  sensor_msgs::msg::LaserScan message;
  message.header.stamp = now() - rclcpp::Duration::from_seconds(scan.age);
  message.header.frame_id = "lidar_link";
  message.angle_min = static_cast<float>(scan.angle_min);
  message.angle_increment = static_cast<float>(scan.angle_increment);
  message.angle_max = static_cast<float>(
    scan.angle_min + scan.angle_increment * static_cast<double>(scan.ranges.size() - 1));
  message.scan_time = 0.1F;
  message.range_min = static_cast<float>(scan.range_min);
  message.range_max = static_cast<float>(scan.range_max);
  message.ranges = std::move(scan.ranges);
  scan_pub_->publish(message);
}

void SensorNode::publishInertia()
{
  InertialReading reading;
  if (!inertial_->read(reading)) {
    return;
  }
  sensor_msgs::msg::Imu message;
  message.header.stamp = now() - rclcpp::Duration::from_seconds(reading.age);
  message.header.frame_id = "imu_link";
  message.orientation_covariance[0] = -1.0;  // this sensor gives no orientation
  message.angular_velocity.z = reading.yaw_rate;
  message.angular_velocity_covariance[8] = 1e-4;
  message.linear_acceleration.x = reading.forward_acceleration;
  message.linear_acceleration_covariance[0] = 1e-2;
  imu_pub_->publish(message);
}

}  // namespace ultrabot
