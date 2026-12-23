#include "motion_hold.hpp"

#include <gtest/gtest.h>

using ubos::sim::MotionHold;

namespace {
struct Record {
  int calls = 0;
  bool shut_down = false;
};

class FakeDrive : public DriveInterface {
 public:
  FakeDrive(Record& record, std::pair<int, int> velocity, bool operational)
      : record_(record), velocity_(velocity), operational_(operational) {}
  bool initialize(const std::string&) override { return operational_; }
  bool setVelocity(int left, int right) override {
    EXPECT_EQ(left, 0);
    EXPECT_EQ(right, 0);
    ++record_.calls;
    return operational_;
  }
  std::pair<int, int> getVelocity() const override { return velocity_; }
  bool isOperational() const override { return operational_; }
  void emergencyStop(const std::string&) override {}
  void shutdown() override { record_.shut_down = true; }
  void registerUpdateCallback(std::function<void(int, int)>) override {}
  std::string getStatusString() const override { return "fake"; }
  double getCycleTimeUs() const override { return 0; }

 private:
  Record& record_;
  std::pair<int, int> velocity_;
  bool operational_;
};
}  // namespace

TEST(MotionHold, HoldsZeroOnTheUpstreamMockDriver) {
  MotionHold motion(ubos::sim::makeMockDrive());
  EXPECT_TRUE(motion.health().starts_with("FAIL")) << "not started yet";
  ASSERT_TRUE(motion.start());
  for (int i = 0; i < 100; ++i) motion.hold();
  EXPECT_EQ(motion.health(), "OK holding zero velocity, MockDriver: L=0 R=0 mRPM (simulation)");
}

TEST(MotionHold, OnlyEverAsksForZeroAndShutsTheDriveDown) {
  Record record;
  {
    MotionHold motion(std::make_unique<FakeDrive>(record, std::pair{0, 0}, true));
    ASSERT_TRUE(motion.start());
    for (int i = 0; i < 5; ++i) motion.hold();
    EXPECT_TRUE(motion.health().starts_with("OK"));
  }
  EXPECT_EQ(record.calls, 5);
  EXPECT_TRUE(record.shut_down);
}

TEST(MotionHold, ReportsMovementAndADeadDrive) {
  Record record;
  MotionHold moving(std::make_unique<FakeDrive>(record, std::pair{0, 7}, true));
  moving.hold();
  EXPECT_EQ(moving.health(), "FAIL mock drive reports a velocity other than zero");
  MotionHold dead(std::make_unique<FakeDrive>(record, std::pair{0, 0}, false));
  EXPECT_FALSE(dead.start());
  EXPECT_EQ(dead.health(), "FAIL mock drive is not operational");
}
