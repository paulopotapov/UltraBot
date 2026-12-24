#pragma once

#include <string>
#include <vector>

#include "drive_interface.hpp"

// The boundary between software and hardware. Nothing above it may name EtherCAT, a sensor vendor
// or the simulator. Motors and encoders already have their interface in agv-platform.
namespace ultrabot
{

/// Two wheel motors with their encoders, in milli-RPM.
using MotorDrive = DriveInterface;

struct Pose2D
{
  double x{0.0};
  double y{0.0};
  double yaw{0.0};
};

struct RangeScan
{
  double angle_min{0.0};
  double angle_increment{0.0};
  double range_min{0.0};
  double range_max{0.0};
  std::vector<float> ranges;  // infinity where nothing was hit
};

struct InertialReading
{
  double yaw_rate{0.0};
  double forward_acceleration{0.0};
};

/// read() returns false when the device has no new, valid data. Callers must not reuse the last value.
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
