// The driver node of agv-platform on a virtual drive, with a virtual lidar and IMU.
// No hardware and no simulator is needed. Lifecycle transitions come from outside.
#include <memory>
#include <string>
#include <vector>

#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/executors/multi_threaded_executor.hpp>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>
#include <ultrabot_interfaces/srv/inject_fault.hpp>

#include "somanet_lifecycle_node.hpp"
#include "ultrabot_drivers/virtual_drive.hpp"
#include "ultrabot_drivers/virtual_sensors.hpp"

using ultrabot::DriveFault;
using ultrabot::Pose2D;
using ultrabot_interfaces::srv::InjectFault;

class VirtualSensorsNode : public rclcpp::Node
{
public:
  VirtualSensorsNode()
  : Node("virtual_sensors")
  {
    ultrabot::VirtualDrive::Geometry geometry;
    geometry.wheel_separation = declare_parameter("wheel_separation", geometry.wheel_separation);
    geometry.wheel_diameter = declare_parameter("wheel_diameter", geometry.wheel_diameter);
    start_.x = declare_parameter("start_x", 0.0);
    start_.y = declare_parameter("start_y", 0.0);
    start_.yaw = declare_parameter("start_yaw", 0.0);
    drive_ = std::make_shared<ultrabot::VirtualDrive>(geometry);
    metres_per_mrpm_ = 3.14159265358979323846 * geometry.wheel_diameter / 60000.0;
    separation_ = geometry.wheel_separation;

    // x1 y1 x2 y2 of each wall, one after the other
    const auto numbers = declare_parameter("walls", std::vector<double>{});
    if (numbers.size() % 4 != 0) {
      throw std::invalid_argument("walls needs four numbers per wall");
    }
    std::vector<ultrabot::Segment> walls;
    for (size_t i = 0; i < numbers.size(); i += 4) {
      walls.push_back({numbers[i], numbers[i + 1], numbers[i + 2], numbers[i + 3]});
    }
    ultrabot::VirtualLidar::Config config;
    config.noise_stddev = declare_parameter("lidar_noise_stddev", 0.01);
    const double lidar_x = declare_parameter("lidar_x", 0.0);
    lidar_ = std::make_unique<ultrabot::VirtualLidar>(
      walls, [this, lidar_x] {
        Pose2D pose = truth();
        pose.x += lidar_x * std::cos(pose.yaw);
        pose.y += lidar_x * std::sin(pose.yaw);
        return pose;
      }, config);
    imu_ = std::make_unique<ultrabot::VirtualImu>([this] {return motion();}, 0.02);

    scan_pub_ = create_publisher<sensor_msgs::msg::LaserScan>("scan", rclcpp::SensorDataQoS());
    imu_pub_ = create_publisher<sensor_msgs::msg::Imu>("imu", rclcpp::SensorDataQoS());
    joints_pub_ = create_publisher<sensor_msgs::msg::JointState>("joint_states", 20);
    truth_pub_ = create_publisher<nav_msgs::msg::Odometry>("sim/ground_truth", 10);
    fault_srv_ = create_service<InjectFault>(
      "sim/inject_fault",
      [this](InjectFault::Request::ConstSharedPtr request, InjectFault::Response::SharedPtr response) {
        inject(*request, *response);
      });
    scan_timer_ = create_wall_timer(std::chrono::milliseconds(100), [this] {publishScan();});
    imu_timer_ = create_wall_timer(std::chrono::milliseconds(20), [this] {publishMotion();});
  }

  std::shared_ptr<ultrabot::VirtualDrive> drive() const {return drive_;}

private:
  Pose2D truth() const
  {
    const Pose2D local = drive_->truePose();
    const double c = std::cos(start_.yaw);
    const double s = std::sin(start_.yaw);
    return {start_.x + c * local.x - s * local.y, start_.y + s * local.x + c * local.y,
      start_.yaw + local.yaw};
  }

  std::pair<double, double> motion() const
  {
    const auto [left, right] = drive_->trueVelocity();
    return {(left + right) / 2.0 * metres_per_mrpm_, (right - left) * metres_per_mrpm_ / separation_};
  }

  void inject(const InjectFault::Request & request, InjectFault::Response & response)
  {
    if (request.device == "drive") {
      DriveFault fault;
      response.success = ultrabot::parseFault(request.fault, fault);
      if (response.success) {
        drive_->setFault(fault);
      }
    } else if (
      (request.device == "lidar" || request.device == "imu") &&
      (request.fault == "none" || request.fault == "unavailable"))
    {
      const bool available = request.fault == "none";
      request.device == "lidar" ? lidar_->setAvailable(available) : imu_->setAvailable(available);
      response.success = true;
    }
    response.message = response.success ?
      request.device + ": " + request.fault : "unknown device or fault";
    RCLCPP_WARN(get_logger(), "Fault injection, %s", response.message.c_str());
  }

  void publishScan()
  {
    ultrabot::RangeScan scan;
    if (!lidar_->read(scan)) {
      return;
    }
    sensor_msgs::msg::LaserScan message;
    message.header.stamp = now();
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

  void publishMotion()
  {
    ultrabot::InertialReading reading;
    if (imu_->read(reading)) {
      sensor_msgs::msg::Imu message;
      message.header.stamp = now();
      message.header.frame_id = "imu_link";
      message.orientation_covariance[0] = -1.0;  // this sensor gives no orientation
      message.angular_velocity.z = reading.yaw_rate;
      message.angular_velocity_covariance[8] = 1e-4;
      message.linear_acceleration.x = reading.forward_acceleration;
      message.linear_acceleration_covariance[0] = 1e-2;
      imu_pub_->publish(message);
    }
    if (drive_->isOperational()) {  // a lost drive gives no encoder readings either
      constexpr double rad_s_per_mrpm = 2.0 * 3.14159265358979323846 / 60000.0;
      const auto [left_angle, right_angle] = drive_->getAngles();
      const auto [left_mrpm, right_mrpm] = drive_->getVelocity();
      sensor_msgs::msg::JointState joints;
      joints.header.stamp = now();
      joints.name = {"left_wheel_joint", "right_wheel_joint"};
      joints.position = {left_angle, right_angle};
      joints.velocity = {left_mrpm * rad_s_per_mrpm, right_mrpm * rad_s_per_mrpm};
      joints_pub_->publish(joints);
    }
    const Pose2D pose = truth();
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

  std::shared_ptr<ultrabot::VirtualDrive> drive_;
  std::unique_ptr<ultrabot::VirtualLidar> lidar_;
  std::unique_ptr<ultrabot::VirtualImu> imu_;
  Pose2D start_;
  double metres_per_mrpm_{0.0}, separation_{0.5};
  rclcpp::Publisher<sensor_msgs::msg::LaserScan>::SharedPtr scan_pub_;
  rclcpp::Publisher<sensor_msgs::msg::Imu>::SharedPtr imu_pub_;
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr joints_pub_;
  rclcpp::Publisher<nav_msgs::msg::Odometry>::SharedPtr truth_pub_;
  rclcpp::Service<InjectFault>::SharedPtr fault_srv_;
  rclcpp::TimerBase::SharedPtr scan_timer_, imu_timer_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  {
    auto sensors = std::make_shared<VirtualSensorsNode>();
    auto driver = std::make_shared<SomanetLifecycleNode>(sensors->drive());
    rclcpp::executors::MultiThreadedExecutor executor(rclcpp::ExecutorOptions(), 2);
    executor.add_node(sensors);
    executor.add_node(driver->get_node_base_interface());
    executor.spin();
    sensors->drive()->registerUpdateCallback(nullptr);
    sensors->drive()->shutdown();
  }
  rclcpp::shutdown();
  return 0;
}
