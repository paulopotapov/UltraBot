// The robot without hardware: the driver node of agv-platform and the sensor node on virtual devices.
// Like the real driver, it ends with status 1 when the drive does not start. There is no EtherCAT code
// in this program.
#include <chrono>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <lifecycle_msgs/msg/state.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <ultrabot_interfaces/srv/inject_fault.hpp>

#include "somanet_lifecycle_node.hpp"
#include "ultrabot_drivers/sensor_node.hpp"
#include "ultrabot_drivers/virtual_drive.hpp"
#include "ultrabot_drivers/virtual_sensors.hpp"

using ultrabot::Pose2D;
using ultrabot_interfaces::srv::InjectFault;

/// What exists only in a simulation: the devices themselves, their faults, and the true position.
class SimulationNode : public rclcpp::Node
{
public:
  SimulationNode()
  : Node("simulation")
  {
    ultrabot::VirtualDrive::Geometry geometry;
    geometry.wheel_separation = declare_parameter("wheel_separation", geometry.wheel_separation);
    geometry.wheel_diameter = declare_parameter("wheel_diameter", geometry.wheel_diameter);
    metres_per_mrpm_ = 3.14159265358979323846 * geometry.wheel_diameter / 60000.0;
    separation_ = geometry.wheel_separation;
    drive = std::make_shared<ultrabot::VirtualDrive>(geometry);

    // x1 y1 x2 y2 of each wall, one after the other. An invented room of 6 m by 4 m, not a real one
    const auto numbers = declare_parameter("walls", std::vector<double>{
      -2, -2, 4, -2, 4, -2, 4, 2, 4, 2, -2, 2, -2, 2, -2, -2});
    if (numbers.size() % 4 != 0) {
      throw std::invalid_argument("walls needs four numbers per wall");
    }
    std::vector<ultrabot::Segment> walls;
    for (size_t i = 0; i < numbers.size(); i += 4) {
      walls.push_back({numbers[i], numbers[i + 1], numbers[i + 2], numbers[i + 3]});
    }
    ultrabot::VirtualLidar::Config config;
    config.noise_stddev = declare_parameter("lidar_noise_stddev", 0.01);
    lidar = std::make_shared<ultrabot::VirtualLidar>(
      walls, [drive = drive] {return drive->truePose();}, config);
    imu = std::make_shared<ultrabot::VirtualImu>([this] {return motion();}, 0.02);

    const auto fault = declare_parameter("drive_fault_at_start", "none");
    if (!inject("drive", fault)) {
      throw std::invalid_argument("unknown drive fault: " + fault);
    }
    truth_pub_ = create_publisher<nav_msgs::msg::Odometry>("sim/ground_truth", 10);
    truth_timer_ = create_wall_timer(std::chrono::milliseconds(20), [this] {publishTruth();});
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

  std::shared_ptr<ultrabot::VirtualDrive> drive;
  std::shared_ptr<ultrabot::VirtualLidar> lidar;
  std::shared_ptr<ultrabot::VirtualImu> imu;

private:
  bool inject(const std::string & device, const std::string & name)
  {
    if (device == "drive") {
      ultrabot::DriveFault fault;
      if (!ultrabot::parseFault(name, fault)) {
        return false;
      }
      drive->setFault(fault);
      return true;
    }
    if (name != "none" && name != "unavailable") {
      return false;
    }
    if (device == "lidar") {
      lidar->setAvailable(name == "none");
    } else if (device == "imu") {
      imu->setAvailable(name == "none");
    } else {
      return false;
    }
    return true;
  }

  std::pair<double, double> motion() const
  {
    const auto [left, right] = drive->trueVelocity();
    return {(left + right) / 2.0 * metres_per_mrpm_, (right - left) * metres_per_mrpm_ / separation_};
  }

  void publishTruth()
  {
    const Pose2D pose = drive->truePose();
    const auto [forward, yaw_rate] = motion();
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

  double metres_per_mrpm_{0.0}, separation_{0.0};
  rclcpp::Publisher<nav_msgs::msg::Odometry>::SharedPtr truth_pub_;
  rclcpp::Service<InjectFault>::SharedPtr fault_srv_;
  rclcpp::TimerBase::SharedPtr truth_timer_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  int status = 1;
  {
    auto simulation = std::make_shared<SimulationNode>();
    auto sensors = std::make_shared<ultrabot::SensorNode>(simulation->drive, simulation->lidar, simulation->imu);
    auto driver = std::make_shared<SomanetLifecycleNode>(simulation->drive);
    driver->configure();
    driver->activate();
    if (driver->get_current_state().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE) {
      rclcpp::executors::MultiThreadedExecutor executor(rclcpp::ExecutorOptions(), 2);
      executor.add_node(simulation);
      executor.add_node(sensors);
      executor.add_node(driver->get_node_base_interface());
      executor.spin();
      status = 0;
    } else {
      RCLCPP_FATAL(simulation->get_logger(), "The drive did not start");
    }
    simulation->drive->registerUpdateCallback(nullptr);
    simulation->drive->shutdown();
  }
  rclcpp::shutdown();
  return status;
}
