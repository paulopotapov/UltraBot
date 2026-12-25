#include "ultrabot_drivers/gazebo_devices.hpp"

#include <algorithm>
#include <cmath>

namespace ultrabot
{
namespace
{
constexpr double kRadPerSecondPerMrpm = 2.0 * 3.14159265358979323846 / 60000.0;

double secondsSince(SteadyTime time)
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - time).count();
}
}  // namespace

GazeboDrive::GazeboDrive(rclcpp::Node & node, double feedback_timeout_s)
: feedback_timeout_(feedback_timeout_s),
  left_pub_(node.create_publisher<std_msgs::msg::Float64>("gazebo/left_wheel_velocity", 10)),
  right_pub_(node.create_publisher<std_msgs::msg::Float64>("gazebo/right_wheel_velocity", 10))
{
  joints_sub_ = node.create_subscription<sensor_msgs::msg::JointState>(
    "gazebo/joint_states", 20,
    [this](sensor_msgs::msg::JointState::ConstSharedPtr message) {onJoints(*message);});
}

bool GazeboDrive::connected() const
{
  return seen_ && fault_ != DriveFault::LostConnection &&
         std::chrono::steady_clock::now() - received_ <= feedback_timeout_;
}

bool GazeboDrive::hasFeedback() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return seen_;
}

bool GazeboDrive::initialize(const std::string &)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!connected() || fault_ == DriveFault::RefuseInitialize) {
    return false;
  }
  initialized_ = true;
  stopped_ = false;
  send(0.0, 0.0);
  return true;
}

bool GazeboDrive::setVelocity(int left_mrpm, int right_mrpm)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_ || stopped_ || !connected()) {
    send(0.0, 0.0);
    return false;
  }
  send(left_mrpm, right_mrpm);
  return true;
}

std::pair<int, int> GazeboDrive::getVelocity() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return {static_cast<int>(std::lround(reading_.left_speed / kRadPerSecondPerMrpm)),
    static_cast<int>(std::lround(reading_.right_speed / kRadPerSecondPerMrpm))};
}

bool GazeboDrive::isOperational() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return initialized_ && !stopped_ && connected();
}

void GazeboDrive::emergencyStop(const std::string & reason)
{
  std::lock_guard<std::mutex> lock(mutex_);
  stopped_ = true;
  stop_reason_ = reason;
  send(0.0, 0.0);
}

void GazeboDrive::shutdown()
{
  std::lock_guard<std::mutex> lock(mutex_);
  initialized_ = false;
  if (rclcpp::ok()) {
    send(0.0, 0.0);
  }
}

void GazeboDrive::registerUpdateCallback(std::function<void(int, int)> callback)
{
  std::lock_guard<std::mutex> lock(mutex_);
  callback_ = std::move(callback);
}

std::string GazeboDrive::getStatusString() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (stopped_) {
    return "Gazebo drive stopped: " + stop_reason_;
  }
  return connected() ? "Gazebo drive running" : "Gazebo drive without feedback";
}

bool GazeboDrive::read(WheelReading & reading)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!fresh_ || !initialized_ || !connected()) {
    return false;
  }
  fresh_ = false;
  reading = reading_;
  reading.age = secondsSince(received_);
  return true;
}

void GazeboDrive::setFault(DriveFault fault)
{
  std::lock_guard<std::mutex> lock(mutex_);
  fault_ = fault;
  if (fault == DriveFault::LostConnection) {
    send(0.0, 0.0);
  } else {
    send(target_left_, target_right_);  // a stuck wheel stops now, not with the next command
  }
}

// Needs the mutex
void GazeboDrive::send(double left_mrpm, double right_mrpm)
{
  target_left_ = left_mrpm;
  target_right_ = right_mrpm;
  std_msgs::msg::Float64 left, right;
  left.data = fault_ == DriveFault::LeftWheelStuck ? 0.0 : left_mrpm * kRadPerSecondPerMrpm;
  right.data = right_mrpm * kRadPerSecondPerMrpm;
  left_pub_->publish(left);
  right_pub_->publish(right);
}

void GazeboDrive::onJoints(const sensor_msgs::msg::JointState & message)
{
  const auto index = [&message](const char * name) {
      return static_cast<size_t>(
        std::find(message.name.begin(), message.name.end(), name) - message.name.begin());
    };
  const size_t left = index("left_wheel_joint");
  const size_t right = index("right_wheel_joint");
  const size_t size = std::min(message.position.size(), message.velocity.size());
  if (left >= size || right >= size) {
    return;
  }
  std::function<void(int, int)> callback;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    received_ = std::chrono::steady_clock::now();
    seen_ = fresh_ = true;
    if (fault_ == DriveFault::LostConnection) {
      return;
    }
    if (fault_ != DriveFault::FrozenEncoder) {
      reading_.left_angle = message.position[left];
      reading_.right_angle = message.position[right];
      reading_.left_speed = message.velocity[left];
      reading_.right_speed = message.velocity[right];
    }
    if (initialized_) {
      callback = callback_;
    }
  }
  if (callback) {
    const auto [left_mrpm, right_mrpm] = getVelocity();
    callback(left_mrpm, right_mrpm);
  }
}

GazeboLidar::GazeboLidar(rclcpp::Node & node)
{
  sub_ = node.create_subscription<sensor_msgs::msg::LaserScan>(
    "gazebo/scan", rclcpp::SensorDataQoS(),
    [this](sensor_msgs::msg::LaserScan::ConstSharedPtr message) {
      std::lock_guard<std::mutex> lock(mutex_);
      scan_ = {message->angle_min, message->angle_increment, message->range_min, message->range_max,
        message->ranges};
      received_ = std::chrono::steady_clock::now();
      fresh_ = true;
    });
}

bool GazeboLidar::read(RangeScan & scan)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!fresh_ || !available_) {
    return false;
  }
  fresh_ = false;
  scan = scan_;
  scan.age = secondsSince(received_);
  return true;
}

GazeboImu::GazeboImu(rclcpp::Node & node)
{
  sub_ = node.create_subscription<sensor_msgs::msg::Imu>(
    "gazebo/imu", rclcpp::SensorDataQoS(),
    [this](sensor_msgs::msg::Imu::ConstSharedPtr message) {
      std::lock_guard<std::mutex> lock(mutex_);
      reading_ = {message->angular_velocity.z, message->linear_acceleration.x};
      received_ = std::chrono::steady_clock::now();
      fresh_ = true;
    });
}

bool GazeboImu::read(InertialReading & reading)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!fresh_ || !available_) {
    return false;
  }
  fresh_ = false;
  reading = reading_;
  reading.age = secondsSince(received_);
  return true;
}

}  // namespace ultrabot
