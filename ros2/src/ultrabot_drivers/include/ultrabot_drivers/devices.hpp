#pragma once

#include <string>
#include <vector>

#include "drive_interface.hpp"

// The boundary between software and hardware. Nothing above it may name EtherCAT, a sensor vendor
// or the simulator. A real device gets a class of its own that implements one of these.
namespace ultrabot
{

/// Two wheel motors, in milli-RPM. The interface is the one of agv-platform.
using MotorDrive = DriveInterface;

struct Pose2D
{
  double x{0.0};
  double y{0.0};
  double yaw{0.0};
};

/// What the wheels did: angles in radians since the start, speeds in rad/s.
struct WheelReading
{
  double left_angle{0.0}, right_angle{0.0};
  double left_speed{0.0}, right_speed{0.0};
  double age{0.0};  // seconds since it was measured
};

struct RangeScan
{
  double angle_min{0.0};
  double angle_increment{0.0};
  double range_min{0.0};
  double range_max{0.0};
  std::vector<float> ranges;  // infinity where nothing was hit
  double age{0.0};
};

struct InertialReading
{
  double yaw_rate{0.0};
  double forward_acceleration{0.0};
  double age{0.0};
};

/// read() returns false when the device has no new, valid data. Callers must not reuse the last value.
class WheelEncoders
{
public:
  virtual ~WheelEncoders() = default;
  virtual bool read(WheelReading & reading) = 0;
};

class RangeSensor
{
public:
  virtual ~RangeSensor() = default;
  virtual bool read(RangeScan & scan) = 0;
};

class InertialSensor
{
public:
  virtual ~InertialSensor() = default;
  virtual bool read(InertialReading & reading) = 0;
};

}  // namespace ultrabot
