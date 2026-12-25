#pragma once

#include <functional>
#include <memory>
#include <string>

#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <ultrabot_interfaces/srv/inject_fault.hpp>

#include "ultrabot_drivers/devices.hpp"
#include "ultrabot_drivers/virtual_drive.hpp"

namespace ultrabot
{

/// What exists only in a simulation: the way to break a device, and the true position. The same
/// services and topics, whatever simulates the devices.
class SimulationNode : public rclcpp::Node
{
public:
  SimulationNode();

  /// Where the robot starts in the world, from the parameters start_x, start_y and start_yaw.
  Pose2D start() const {return start_;}

  struct Switches
  {
    std::function<void(DriveFault)> drive;
    std::function<void(bool available)> lidar, imu;
  };
  /// Offers sim/inject_fault, and applies the parameter drive_fault_at_start.
  void offerFaults(Switches switches);

  void publishTruth(const Pose2D & pose, double forward, double yaw_rate);

private:
  bool inject(const std::string & device, const std::string & fault);

  Pose2D start_;
  Switches switches_;
  rclcpp::Publisher<nav_msgs::msg::Odometry>::SharedPtr truth_pub_;
  rclcpp::Service<ultrabot_interfaces::srv::InjectFault>::SharedPtr fault_srv_;
};

/// Runs the driver node of agv-platform and the sensor node on these devices. Returns the exit
/// status: like the real driver, 1 when the drive does not start.
int runRobot(
  std::shared_ptr<SimulationNode> simulation, std::shared_ptr<MotorDrive> drive,
  std::shared_ptr<WheelEncoders> encoders, std::shared_ptr<RangeSensor> lidar,
  std::shared_ptr<InertialSensor> imu);

}  // namespace ultrabot
