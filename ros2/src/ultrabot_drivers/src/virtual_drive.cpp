#include "ultrabot_drivers/virtual_drive.hpp"

#include <cmath>
#include <map>
#include <stdexcept>

namespace ultrabot
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kRadPerSecondPerMrpm = 2.0 * kPi / 60000.0;
constexpr std::chrono::milliseconds kPeriod{10};
}  // namespace

bool parseFault(const std::string & name, DriveFault & fault)
{
  static const std::map<std::string, DriveFault> names{
    {"none", DriveFault::None},
    {"refuse_initialize", DriveFault::RefuseInitialize},
    {"lost_connection", DriveFault::LostConnection},
    {"frozen_encoder", DriveFault::FrozenEncoder},
    {"left_wheel_stuck", DriveFault::LeftWheelStuck}};
  const auto found = names.find(name);
  if (found == names.end()) {
    return false;
  }
  fault = found->second;
  return true;
}

VirtualDrive::VirtualDrive()
: VirtualDrive(Geometry{}) {}

VirtualDrive::VirtualDrive(Geometry geometry, double time_constant_s, Pose2D start)
: geometry_(geometry), time_constant_s_(time_constant_s), pose_(start)
{
  if (!(geometry.wheel_separation > 0.0 && geometry.wheel_diameter > 0.0 && time_constant_s > 0.0)) {
    throw std::invalid_argument("wheel separation, wheel diameter and time constant must be positive");
  }
}

VirtualDrive::~VirtualDrive() {shutdown();}

bool VirtualDrive::initialize(const std::string &)
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fault_ == DriveFault::RefuseInitialize) {
      return false;
    }
    initialized_ = true;
    stopped_ = false;
    target_left_ = target_right_ = 0.0;
  }
  if (!manual_ && !running_.exchange(true)) {
    thread_ = std::thread(&VirtualDrive::run, this);
  }
  return true;
}

bool VirtualDrive::setVelocity(int left_mrpm, int right_mrpm)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_ || stopped_ || fault_ == DriveFault::LostConnection) {
    return false;
  }
  target_left_ = left_mrpm;
  target_right_ = right_mrpm;
  return true;
}

std::pair<int, int> VirtualDrive::getVelocity() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return {reported_left_, reported_right_};
}

bool VirtualDrive::isOperational() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return initialized_ && !stopped_ && fault_ != DriveFault::LostConnection;
}

void VirtualDrive::emergencyStop(const std::string & reason)
{
  std::lock_guard<std::mutex> lock(mutex_);
  stopped_ = true;
  stop_reason_ = reason;
  target_left_ = target_right_ = 0.0;
}

void VirtualDrive::shutdown()
{
  running_ = false;
  if (thread_.joinable()) {
    thread_.join();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  initialized_ = false;
  target_left_ = target_right_ = left_ = right_ = 0.0;
  reported_left_ = reported_right_ = 0;
}

void VirtualDrive::registerUpdateCallback(std::function<void(int, int)> callback)
{
  std::lock_guard<std::mutex> lock(mutex_);
  callback_ = std::move(callback);
}

std::string VirtualDrive::getStatusString() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (stopped_) {
    return "virtual drive stopped: " + stop_reason_;
  }
  if (fault_ != DriveFault::None) {
    return "virtual drive with an injected fault";
  }
  return initialized_ ? "virtual drive running" : "virtual drive not initialised";
}

double VirtualDrive::getCycleTimeUs() const
{
  return std::chrono::duration<double, std::micro>(kPeriod).count();
}

void VirtualDrive::setFault(DriveFault fault)
{
  std::lock_guard<std::mutex> lock(mutex_);
  fault_ = fault;
  if (fault == DriveFault::LostConnection) {
    target_left_ = target_right_ = 0.0;
  }
}

void VirtualDrive::step(double dt_s)
{
  std::function<void(int, int)> callback;
  int left = 0;
  int right = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || dt_s <= 0.0) {
      return;
    }
    const double blend = 1.0 - std::exp(-dt_s / time_constant_s_);
    left_ += (target_left_ - left_) * blend;
    right_ += (target_right_ - right_) * blend;
    if (fault_ == DriveFault::LeftWheelStuck) {
      left_ = 0.0;
    }

    const double metres_per_mrpm = kPi * geometry_.wheel_diameter / 60000.0;
    const double v_left = left_ * metres_per_mrpm;
    const double v_right = right_ * metres_per_mrpm;
    const double turn = (v_right - v_left) / geometry_.wheel_separation * dt_s;
    const double forward = (v_left + v_right) / 2.0 * dt_s;
    pose_.x += forward * std::cos(pose_.yaw + turn / 2.0);
    pose_.y += forward * std::sin(pose_.yaw + turn / 2.0);
    pose_.yaw = std::remainder(pose_.yaw + turn, 2.0 * kPi);

    if (fault_ == DriveFault::LostConnection) {
      return;
    }
    if (fault_ != DriveFault::FrozenEncoder) {
      reported_left_ = static_cast<int>(std::lround(left_));
      reported_right_ = static_cast<int>(std::lround(right_));
    }
    reported_angle_left_ += reported_left_ * kRadPerSecondPerMrpm * dt_s;
    reported_angle_right_ += reported_right_ * kRadPerSecondPerMrpm * dt_s;
    left = reported_left_;
    right = reported_right_;
    callback = callback_;
  }
  if (callback) {
    callback(left, right);
  }
}

Pose2D VirtualDrive::truePose() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return pose_;
}

std::pair<int, int> VirtualDrive::trueVelocity() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return {static_cast<int>(std::lround(left_)), static_cast<int>(std::lround(right_))};
}

bool VirtualDrive::read(WheelReading & reading)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_ || fault_ == DriveFault::LostConnection) {
    return false;
  }
  reading = {reported_angle_left_, reported_angle_right_,
    reported_left_ * kRadPerSecondPerMrpm, reported_right_ * kRadPerSecondPerMrpm};
  return true;
}

void VirtualDrive::run()
{
  auto previous = std::chrono::steady_clock::now();
  while (running_) {
    std::this_thread::sleep_for(kPeriod);
    const auto now = std::chrono::steady_clock::now();
    step(std::chrono::duration<double>(now - previous).count());
    previous = now;
  }
}

}  // namespace ultrabot
