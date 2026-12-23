#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "drive_interface.hpp"

namespace ubos::sim {

// Holds zero velocity on a DriveInterface and reports its state. There is deliberately no way to
// ask it for any other velocity.
class MotionHold {
 public:
  explicit MotionHold(std::unique_ptr<DriveInterface> drive);
  ~MotionHold();
  MotionHold(const MotionHold&) = delete;
  MotionHold& operator=(const MotionHold&) = delete;

  bool start();
  void hold();  // one cycle
  std::string health() const;

 private:
  mutable std::mutex mutex_;
  std::unique_ptr<DriveInterface> drive_;
  bool accepted_ = false;
};

std::unique_ptr<DriveInterface> makeMockDrive();

}  // namespace ubos::sim
