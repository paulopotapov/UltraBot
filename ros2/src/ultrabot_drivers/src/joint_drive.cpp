#include "ultrabot_drivers/joint_drive.hpp"

#include <algorithm>
#include <cmath>

namespace ultrabot
{
namespace
{
constexpr double kRadPerMrpmSecond = 2.0 * 3.14159265358979323846 / 60000.0;
}  // namespace

JointDrive::JointDrive(rclcpp::Node::SharedPtr node)
: node_(std::move(node)), last_feedback_(0, 0, node_->get_clock()->get_clock_type())
{
  left_joint_ = node_->declare_parameter<std::string>("left_joint", "left_wheel_joint");
  right_joint_ = node_->declare_parameter<std::string>("right_joint", "right_wheel_joint");
  feedback_timeout_s_ = node_->declare_parameter<double>("feedback_timeout", 0.5);
  left_pub_ = node_->create_publisher<std_msgs::msg::Float64>("sim/left_wheel_velocity", 10);
  right_pub_ = node_->create_publisher<std_msgs::msg::Float64>("sim/right_wheel_velocity", 10);
  joints_sub_ = node_->create_subscription<sensor_msgs::msg::JointState>(
    "joint_states", 20,
    [this](sensor_msgs::msg::JointState::ConstSharedPtr message) {onJoints(*message);});
}

bool JointDrive::initialize(const std::string &)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!feedback_seen_) {
    return false;  // no simulator, no drive: the same answer as an empty EtherCAT bus
  }
  initialized_ = true;
  stopped_ = false;
  return true;
}

bool JointDrive::setVelocity(int left_mrpm, int right_mrpm)
{
  if (!isOperational()) {
    send(0.0, 0.0);
    return false;
  }
  send(left_mrpm * kRadPerMrpmSecond, right_mrpm * kRadPerMrpmSecond);
  return true;
}

std::pair<int, int> JointDrive::getVelocity() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return {left_, right_};
}

bool JointDrive::isOperational() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return initialized_ && !stopped_ &&
         (node_->now() - last_feedback_).seconds() <= feedback_timeout_s_;
}

void JointDrive::emergencyStop(const std::string & reason)
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = true;
    stop_reason_ = reason;
  }
  send(0.0, 0.0);
}

void JointDrive::shutdown()
{
  if (rclcpp::ok()) {
    send(0.0, 0.0);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  initialized_ = false;
}

void JointDrive::registerUpdateCallback(std::function<void(int, int)> callback)
{
  std::lock_guard<std::mutex> lock(mutex_);
  callback_ = std::move(callback);
}

std::string JointDrive::getStatusString() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return stopped_ ? "simulated joints stopped: " + stop_reason_ : "simulated joints";
}

void JointDrive::send(double left_rad_s, double right_rad_s)
{
  std_msgs::msg::Float64 left, right;
  left.data = left_rad_s;
  right.data = right_rad_s;
  left_pub_->publish(left);
  right_pub_->publish(right);
}

void JointDrive::onJoints(const sensor_msgs::msg::JointState & message)
{
  const auto velocity = [&message](const std::string & name, int & mrpm) {
      const auto found = std::find(message.name.begin(), message.name.end(), name);
      const auto index = static_cast<size_t>(found - message.name.begin());
      if (index >= message.velocity.size()) {
        return false;
      }
      mrpm = static_cast<int>(std::lround(message.velocity[index] / kRadPerMrpmSecond));
      return true;
    };
  int left = 0;
  int right = 0;
  if (!velocity(left_joint_, left) || !velocity(right_joint_, right)) {
    return;
  }
  std::function<void(int, int)> callback;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    left_ = left;
    right_ = right;
    last_feedback_ = node_->now();
    feedback_seen_ = true;
    if (initialized_) {
      callback = callback_;
    }
  }
  if (callback) {
    callback(left, right);
  }
}

}  // namespace ultrabot
