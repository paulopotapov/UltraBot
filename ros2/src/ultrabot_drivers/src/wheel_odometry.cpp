// Odometry for navigation: `odometry` and the transform odom -> base_link.
//
// The driver's own `odom` is not good enough to navigate. It limits the measured wheel acceleration
// to 5000 mRPM/s, 0.045 m/s2, while the supervisor lets the robot accelerate at 0.5 m/s2, so it lags
// behind every start, stop and turn. It stays untouched, because the supervisor reads it. See
// docs/security.md.
#include <cmath>
#include <memory>
#include <optional>
#include <string>

#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <tf2_ros/transform_broadcaster.h>

#include "ultrabot_drivers/odometry_integrator.hpp"

class WheelOdometry : public rclcpp::Node
{
public:
  WheelOdometry()
  : Node("wheel_odometry"),
    integrator_(declare_parameter("wheel_separation", 0.5), declare_parameter("wheel_diameter", 0.17)),
    left_joint_(declare_parameter("left_joint", std::string("left_wheel_joint"))),
    right_joint_(declare_parameter("right_joint", std::string("right_wheel_joint"))),
    odom_frame_(declare_parameter("odom_frame_id", std::string("odom"))),
    base_frame_(declare_parameter("child_frame_id", std::string("base_link"))),
    imu_timeout_(declare_parameter("imu_timeout", 0.2)),
    broadcaster_(*this)
  {
    odometry_pub_ = create_publisher<nav_msgs::msg::Odometry>("odometry", 20);
    imu_sub_ = create_subscription<sensor_msgs::msg::Imu>(
      "imu", rclcpp::SensorDataQoS(),
      [this](sensor_msgs::msg::Imu::ConstSharedPtr message) {
        yaw_rate_ = message->angular_velocity.z;
        imu_stamp_s_ = rclcpp::Time(message->header.stamp).seconds();
      });
    joints_sub_ = create_subscription<sensor_msgs::msg::JointState>(
      "joint_states", 50,
      [this](sensor_msgs::msg::JointState::ConstSharedPtr message) {onJoints(*message);});
  }

private:
  void onJoints(const sensor_msgs::msg::JointState & joints)
  {
    std::optional<double> left, right;
    for (size_t i = 0; i < joints.name.size() && i < joints.position.size(); ++i) {
      if (joints.name[i] == left_joint_) {
        left = joints.position[i];
      } else if (joints.name[i] == right_joint_) {
        right = joints.position[i];
      }
    }
    if (!left || !right) {
      return;
    }
    const double stamp_s = rclcpp::Time(joints.header.stamp).seconds();
    const bool imu_fresh = yaw_rate_ && std::abs(stamp_s - imu_stamp_s_) < imu_timeout_;
    if (!imu_fresh) {
      RCLCPP_WARN_THROTTLE(
        get_logger(), *get_clock(), 10000, "No recent IMU reading, turning by the wheels only");
    }
    if (!integrator_.update(*left, *right, stamp_s, imu_fresh ? yaw_rate_ : std::nullopt)) {
      return;
    }

    nav_msgs::msg::Odometry odometry;
    odometry.header.stamp = joints.header.stamp;
    odometry.header.frame_id = odom_frame_;
    odometry.child_frame_id = base_frame_;
    odometry.pose.pose.position.x = integrator_.x;
    odometry.pose.pose.position.y = integrator_.y;
    odometry.pose.pose.orientation.z = std::sin(integrator_.yaw / 2.0);
    odometry.pose.pose.orientation.w = std::cos(integrator_.yaw / 2.0);
    odometry.twist.twist.linear.x = integrator_.forward_speed;
    odometry.twist.twist.angular.z = integrator_.yaw_rate;
    // Placeholders: real values need measurements on the robot.
    for (const size_t i : {0U, 7U, 35U}) {
      odometry.pose.covariance[i] = 0.01;
      odometry.twist.covariance[i] = 0.001;
    }
    odometry_pub_->publish(odometry);

    geometry_msgs::msg::TransformStamped transform;
    transform.header = odometry.header;
    transform.child_frame_id = base_frame_;
    transform.transform.translation.x = integrator_.x;
    transform.transform.translation.y = integrator_.y;
    transform.transform.rotation = odometry.pose.pose.orientation;
    broadcaster_.sendTransform(transform);
  }

  ultrabot::OdometryIntegrator integrator_;
  std::string left_joint_, right_joint_, odom_frame_, base_frame_;
  double imu_timeout_, imu_stamp_s_{0.0};
  std::optional<double> yaw_rate_;
  tf2_ros::TransformBroadcaster broadcaster_;
  rclcpp::Publisher<nav_msgs::msg::Odometry>::SharedPtr odometry_pub_;
  rclcpp::Subscription<sensor_msgs::msg::Imu>::SharedPtr imu_sub_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joints_sub_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<WheelOdometry>());
  rclcpp::shutdown();
  return 0;
}
