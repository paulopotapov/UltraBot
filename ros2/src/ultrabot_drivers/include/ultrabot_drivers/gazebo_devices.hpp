#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <utility>

#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>
#include <std_msgs/msg/float64.hpp>

#include "ultrabot_drivers/devices.hpp"
#include "ultrabot_drivers/virtual_drive.hpp"

// The devices of a robot that lives in Gazebo, behind the same interfaces as real ones. Everything
// above them runs on the clock of the computer, as on a robot. The time of Gazebo stops here.
namespace ultrabot
{

using SteadyTime = std::chrono::steady_clock::time_point;

/// Two wheel joints. Like a drive on a bus, it is not operational without recent feedback.
class GazeboDrive : public MotorDrive, public WheelEncoders
{
public:
  explicit GazeboDrive(rclcpp::Node & node, double feedback_timeout_s = 0.5);

  bool initialize(const std::string & interface_name) override;
  bool setVelocity(int left_mrpm, int right_mrpm) override;
  std::pair<int, int> getVelocity() const override;
  bool isOperational() const override;
  void emergencyStop(const std::string & reason) override;
  void shutdown() override;
  void registerUpdateCallback(std::function<void(int, int)> callback) override;
  std::string getStatusString() const override;
  double getCycleTimeUs() const override {return 20000.0;}
  bool read(WheelReading & reading) override;

  void setFault(DriveFault fault);
  bool hasFeedback() const;

private:
  void onJoints(const sensor_msgs::msg::JointState & message);
  void send(double left_mrpm, double right_mrpm);
  bool connected() const;

  const std::chrono::duration<double> feedback_timeout_;
  rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr left_pub_, right_pub_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joints_sub_;
  mutable std::mutex mutex_;
  std::function<void(int, int)> callback_;
  std::string stop_reason_;
  DriveFault fault_{DriveFault::None};
  bool initialized_{false}, stopped_{false}, seen_{false}, fresh_{false};
  double target_left_{0.0}, target_right_{0.0};
  WheelReading reading_;
  SteadyTime received_;
};

class GazeboLidar : public RangeSensor
{
public:
  explicit GazeboLidar(rclcpp::Node & node);
  bool read(RangeScan & scan) override;
  void setAvailable(bool available) {available_ = available;}

private:
  rclcpp::Subscription<sensor_msgs::msg::LaserScan>::SharedPtr sub_;
  std::mutex mutex_;
  RangeScan scan_;
  SteadyTime received_;
  bool fresh_{false};
  std::atomic<bool> available_{true};
};

class GazeboImu : public InertialSensor
{
public:
  explicit GazeboImu(rclcpp::Node & node);
  bool read(InertialReading & reading) override;
  void setAvailable(bool available) {available_ = available;}

private:
  rclcpp::Subscription<sensor_msgs::msg::Imu>::SharedPtr sub_;
  std::mutex mutex_;
  InertialReading reading_;
  SteadyTime received_;
  bool fresh_{false};
  std::atomic<bool> available_{true};
};

}  // namespace ultrabot
