#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "ultrabot_drivers/devices.hpp"

namespace ultrabot
{

enum class DriveFault
{
  None,
  RefuseInitialize,  // the bus or a drive is missing at start-up
  LostConnection,    // commands are refused, feedback stops, wheels coast to zero
  FrozenEncoder,     // wheels turn, the encoders keep reporting the last value
  LeftWheelStuck,    // one wheel does not turn, whatever is commanded
};

/// Returns false for an unknown name.
bool parseFault(const std::string & name, DriveFault & fault);

/// Two wheels that follow their command with a first-order lag. The lag is a simulation choice, not
/// a measured property of the robot.
class VirtualDrive : public MotorDrive
{
public:
  struct Geometry
  {
    double wheel_separation{0.5};
    double wheel_diameter{0.17};
  };

  VirtualDrive();
  explicit VirtualDrive(Geometry geometry, double time_constant_s = 0.05);
  ~VirtualDrive() override;

  bool initialize(const std::string & interface_name) override;
  bool setVelocity(int left_mrpm, int right_mrpm) override;
  std::pair<int, int> getVelocity() const override;
  bool isOperational() const override;
  void emergencyStop(const std::string & reason) override;
  void shutdown() override;
  void registerUpdateCallback(std::function<void(int, int)> callback) override;
  std::string getStatusString() const override;
  double getCycleTimeUs() const override;

  void setFault(DriveFault fault);
  /// Advances the wheels. Called by the background thread, or directly by a test.
  void step(double dt_s);
  /// Where the simulated robot really is, which odometry can only estimate.
  Pose2D truePose() const;
  std::pair<int, int> trueVelocity() const;
  /// Wheel angles that the encoders report, in radians.
  std::pair<double, double> getAngles() const;
  /// Tests step the drive themselves instead of using wall time.
  void setManualStepping(bool manual) {manual_ = manual;}

private:
  void run();

  const Geometry geometry_;
  const double time_constant_s_;
  mutable std::mutex mutex_;
  std::function<void(int, int)> callback_;
  std::thread thread_;
  std::atomic<bool> running_{false};
  bool manual_{false};
  bool initialized_{false};
  bool stopped_{false};
  DriveFault fault_{DriveFault::None};
  std::string stop_reason_;
  double target_left_{0.0}, target_right_{0.0};
  double left_{0.0}, right_{0.0};
  int reported_left_{0}, reported_right_{0};
  double reported_angle_left_{0.0}, reported_angle_right_{0.0};
  Pose2D pose_;
};

}  // namespace ultrabot
