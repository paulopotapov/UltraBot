#pragma once

#include <mutex>
#include <string>

#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/float64.hpp>

#include "ultrabot_drivers/devices.hpp"

namespace ultrabot
{

/// Drives two wheel joints of an external simulator through topics, so that the unmodified driver
/// node, its limits and its odometry stay in the loop.
class JointDrive : public MotorDrive
{
public:
  explicit JointDrive(rclcpp::Node::SharedPtr node);

  bool initialize(const std::string & interface_name) override;
  bool setVelocity(int left_mrpm, int right_mrpm) override;
  std::pair<int, int> getVelocity() const override;
  bool isOperational() const override;
  void emergencyStop(const std::string & reason) override;
  void shutdown() override;
  void registerUpdateCallback(std::function<void(int, int)> callback) override;
  std::string getStatusString() const override;
  double getCycleTimeUs() const override {return 20000.0;}

private:
  void onJoints(const sensor_msgs::msg::JointState & message);
  void send(double left_rad_s, double right_rad_s);

  rclcpp::Node::SharedPtr node_;
  rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr left_pub_, right_pub_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joints_sub_;
  mutable std::mutex mutex_;
  std::function<void(int, int)> callback_;
  std::string left_joint_, right_joint_, stop_reason_;
  double feedback_timeout_s_;
  rclcpp::Time last_feedback_;
  bool initialized_{false}, stopped_{false}, feedback_seen_{false};
  int left_{0}, right_{0};
};

}  // namespace ultrabot
