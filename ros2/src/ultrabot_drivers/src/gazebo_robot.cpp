// The robot in Gazebo: the driver node of agv-platform and the sensor node on simulated joints and
// sensors. Without Gazebo it ends with status 1, as the real driver does without its drives.
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>

#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>

#include "ultrabot_drivers/gazebo_devices.hpp"
#include "ultrabot_drivers/simulated_robot.hpp"

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  int status = 1;
  {
    auto simulation = std::make_shared<ultrabot::SimulationNode>();
    auto drive = std::make_shared<ultrabot::GazeboDrive>(*simulation);
    auto lidar = std::make_shared<ultrabot::GazeboLidar>(*simulation);
    auto imu = std::make_shared<ultrabot::GazeboImu>(*simulation);
    simulation->offerFaults({
        [drive](ultrabot::DriveFault fault) {drive->setFault(fault);},
        [lidar](bool available) {lidar->setAvailable(available);},
        [imu](bool available) {imu->setAvailable(available);}});

    // Some versions of Gazebo count from the origin of the world, others from where the robot started
    std::optional<ultrabot::Pose2D> first;
    const auto truth = simulation->create_subscription<nav_msgs::msg::Odometry>(
      "gazebo/odometry", 10,
      [node = simulation.get(), &first](nav_msgs::msg::Odometry::ConstSharedPtr message) {
        const auto & now = message->pose.pose;
        const double yaw = 2.0 * std::atan2(now.orientation.z, now.orientation.w);
        if (!first) {
          first = ultrabot::Pose2D{now.position.x, now.position.y, yaw};
        }
        ultrabot::Pose2D pose = node->start();
        const double turned = pose.yaw - first->yaw;
        const double dx = now.position.x - first->x;
        const double dy = now.position.y - first->y;
        pose.x += dx * std::cos(turned) - dy * std::sin(turned);
        pose.y += dx * std::sin(turned) + dy * std::cos(turned);
        pose.yaw = yaw + turned;
        node->publishTruth(pose, message->twist.twist.linear.x, message->twist.twist.angular.z);
      });

    const double patience = simulation->declare_parameter("gazebo_timeout", 60.0);
    {
      rclcpp::executors::SingleThreadedExecutor executor;
      executor.add_node(simulation);
      const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(patience);
      while (rclcpp::ok() && !drive->hasFeedback() && std::chrono::steady_clock::now() < end) {
        executor.spin_once(std::chrono::milliseconds(100));
      }
      executor.remove_node(simulation);
    }
    if (rclcpp::ok()) {  // not stopped while it waited
      status = ultrabot::runRobot(simulation, drive, drive, lidar, imu);
    }
  }
  rclcpp::shutdown();
  return status;
}
