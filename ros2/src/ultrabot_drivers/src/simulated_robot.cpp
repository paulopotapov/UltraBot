#include "ultrabot_drivers/simulated_robot.hpp"

#include <cmath>
#include <stdexcept>
#include <utility>

#include <lifecycle_msgs/msg/state.hpp>

#include "somanet_lifecycle_node.hpp"
#include "ultrabot_drivers/sensor_node.hpp"

namespace ultrabot
{
using ultrabot_interfaces::srv::InjectFault;

SimulationNode::SimulationNode()
: Node("simulation"),
  truth_pub_(create_publisher<nav_msgs::msg::Odometry>("sim/ground_truth", 10))
{
  start_.x = declare_parameter("start_x", 0.0);
  start_.y = declare_parameter("start_y", 0.0);
  start_.yaw = declare_parameter("start_yaw", 0.0);
}

void SimulationNode::offerFaults(Switches switches)
{
  switches_ = std::move(switches);
  const auto fault = declare_parameter("drive_fault_at_start", "none");
  if (!inject("drive", fault)) {
    throw std::invalid_argument("unknown drive fault: " + fault);
  }
  fault_srv_ = create_service<InjectFault>(
    "sim/inject_fault",
    [this](InjectFault::Request::ConstSharedPtr request, InjectFault::Response::SharedPtr response) {
      response->success = inject(request->device, request->fault);
      response->message = response->success ? "" : "unknown device or fault";
      RCLCPP_WARN(
        get_logger(), "Fault %s on %s: %s", request->fault.c_str(), request->device.c_str(),
        response->success ? "injected" : "unknown");
    });
}

bool SimulationNode::inject(const std::string & device, const std::string & fault)
{
  if (device == "drive") {
    DriveFault parsed;
    if (!parseFault(fault, parsed)) {
      return false;
    }
    switches_.drive(parsed);
    return true;
  }
  if ((device != "lidar" && device != "imu") || (fault != "none" && fault != "unavailable")) {
    return false;
  }
  (device == "lidar" ? switches_.lidar : switches_.imu)(fault == "none");
  return true;
}

void SimulationNode::publishTruth(const Pose2D & pose, double forward, double yaw_rate)
{
  nav_msgs::msg::Odometry message;
  message.header.stamp = now();
  message.header.frame_id = "world";
  message.child_frame_id = "base_link";
  message.pose.pose.position.x = pose.x;
  message.pose.pose.position.y = pose.y;
  message.pose.pose.orientation.z = std::sin(pose.yaw / 2.0);
  message.pose.pose.orientation.w = std::cos(pose.yaw / 2.0);
  message.twist.twist.linear.x = forward;
  message.twist.twist.angular.z = yaw_rate;
  truth_pub_->publish(message);
}

int runRobot(
  std::shared_ptr<SimulationNode> simulation, std::shared_ptr<MotorDrive> drive,
  std::shared_ptr<WheelEncoders> encoders, std::shared_ptr<RangeSensor> lidar,
  std::shared_ptr<InertialSensor> imu)
{
  auto sensors = std::make_shared<SensorNode>(encoders, lidar, imu);
  auto driver = std::make_shared<SomanetLifecycleNode>(drive);
  driver->configure();
  driver->activate();
  const bool started =
    driver->get_current_state().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE;
  if (started) {
    rclcpp::executors::MultiThreadedExecutor executor(rclcpp::ExecutorOptions(), 2);
    executor.add_node(simulation);
    executor.add_node(sensors);
    executor.add_node(driver->get_node_base_interface());
    executor.spin();
  } else {
    RCLCPP_FATAL(simulation->get_logger(), "The drive did not start");
  }
  drive->registerUpdateCallback(nullptr);
  drive->shutdown();
  return started ? 0 : 1;
}

}  // namespace ultrabot
