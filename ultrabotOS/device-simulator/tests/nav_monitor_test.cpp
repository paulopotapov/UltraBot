#include "nav_monitor.hpp"

#include <gtest/gtest.h>

using namespace std::chrono_literals;
using ubos::sim::NavMonitor;
using ubos::sim::Reading;
using ubos::sim::SensorModel;

namespace {
const NavMonitor::TimePoint kStart{std::chrono::hours(1)};
const std::vector<Reading> kSample{{"lidar_min_distance", 2.5, "m"},
                                   {"lidar_min_distance_filtered", 0.5, "m"}};
}  // namespace

TEST(NavMonitor, FailsBeforeTheFirstSample) {
  NavMonitor monitor(SensorModel::Features::kBasic, kStart);
  EXPECT_FALSE(monitor.onSample(kStart, std::nullopt).has_value());
  EXPECT_EQ(monitor.health(kStart + 100ms), "FAIL no sensor data received for 100 ms");
}

TEST(NavMonitor, FailsWhenDataIsStaleAndRecovers) {
  NavMonitor monitor(SensorModel::Features::kBasic, kStart);
  EXPECT_EQ(monitor.onSample(kStart, kSample), "sensor data is fresh");
  EXPECT_EQ(monitor.health(kStart), "OK obstacle distance 2.50 m");
  EXPECT_FALSE(monitor.onSample(kStart + 1500ms, std::vector<Reading>{}).has_value());
  EXPECT_TRUE(monitor.health(kStart + 1500ms).starts_with("OK"));
  EXPECT_EQ(monitor.onSample(kStart + 1700ms, std::vector<Reading>{}), "sensor data is stale");
  EXPECT_EQ(monitor.health(kStart + 1700ms), "FAIL sensor data stale for 1700 ms");
  EXPECT_EQ(monitor.onSample(kStart + 1900ms, kSample), "sensor data is fresh");
  EXPECT_TRUE(monitor.health(kStart + 1900ms).starts_with("OK"));
}

TEST(NavMonitor, SecondFeatureSetUsesTheFilteredDistanceAndZones) {
  NavMonitor monitor(SensorModel::Features::kFiltered, kStart);
  monitor.onSample(kStart, kSample);
  EXPECT_EQ(monitor.health(kStart), "OK zone near, filtered obstacle distance 0.50 m");
  EXPECT_STREQ(ubos::sim::obstacleZone(1.0), "caution");
  EXPECT_STREQ(ubos::sim::obstacleZone(5.0), "clear");
}

TEST(NavMonitor, FailsWhenItsOwnLoopStalls) {
  NavMonitor monitor(SensorModel::Features::kBasic, kStart);
  monitor.onSample(kStart, kSample);
  EXPECT_EQ(monitor.health(kStart + 4s), "FAIL processing loop stalled");
}
