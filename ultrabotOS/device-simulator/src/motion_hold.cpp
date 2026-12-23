#include "motion_hold.hpp"

#include <utility>

// Upstream header without an include guard: include it in this file only.
#include "mock_driver.hpp"

namespace ubos::sim {

std::unique_ptr<DriveInterface> makeMockDrive() { return std::make_unique<MockDriver>(); }

MotionHold::MotionHold(std::unique_ptr<DriveInterface> drive) : drive_(std::move(drive)) {}

MotionHold::~MotionHold() { drive_->shutdown(); }

bool MotionHold::start() {
  const std::scoped_lock lock(mutex_);
  return drive_->initialize("mock");
}

void MotionHold::hold() {
  const std::scoped_lock lock(mutex_);
  accepted_ = drive_->setVelocity(0, 0);
}

std::string MotionHold::health() const {
  const std::scoped_lock lock(mutex_);
  if (!drive_->isOperational()) return "FAIL mock drive is not operational";
  if (!accepted_) return "FAIL mock drive refused the zero-velocity hold";
  const auto [left, right] = drive_->getVelocity();
  if (left != 0 || right != 0) return "FAIL mock drive reports a velocity other than zero";
  return "OK holding zero velocity, " + drive_->getStatusString();
}

}  // namespace ubos::sim
