#include "sensor_model.hpp"

#include <gtest/gtest.h>

#include <algorithm>

using namespace std::chrono_literals;
using ubos::sim::Reading;
using ubos::sim::SensorModel;

namespace {
const SensorModel::TimePoint kStart{std::chrono::hours(1)};

double valueOf(const std::vector<Reading>& readings, const std::string& name) {
  const auto it = std::find_if(readings.begin(), readings.end(),
                               [&](const Reading& r) { return r.name == name; });
  EXPECT_NE(it, readings.end()) << name;
  return it == readings.end() ? -1 : it->value;
}

bool has(const std::vector<Reading>& readings, const std::string& name) {
  return std::any_of(readings.begin(), readings.end(),
                     [&](const Reading& r) { return r.name == name; });
}
}  // namespace

TEST(SensorModel, StaysInsidePlausibleRangesForSixSimulatedHours) {
  SensorModel model("ubot-001", SensorModel::Features::kFiltered, kStart);
  bool moved = false;
  auto now = kStart;
  model.step(now);
  const double x0 = valueOf(model.readings(now), "odom_x");
  for (int i = 0; i < 6 * 3600; ++i) {
    now += 1s;
    model.step(now);
    const auto r = model.readings(now);
    ASSERT_GE(valueOf(r, "lidar_min_distance"), 0.1);
    ASSERT_LE(valueOf(r, "lidar_min_distance"), 30.0);
    ASSERT_GE(valueOf(r, "battery_level"), 19.0);
    ASSERT_LE(valueOf(r, "battery_level"), 100.0);
    moved = moved || std::abs(valueOf(r, "odom_x") - x0) > 1.0;
  }
  EXPECT_TRUE(moved);
}

TEST(SensorModel, IsReproduciblePerDeviceAndDiffersBetweenDevices) {
  SensorModel a("ubot-001", SensorModel::Features::kBasic, kStart);
  SensorModel b("ubot-001", SensorModel::Features::kBasic, kStart);
  SensorModel c("ubot-002", SensorModel::Features::kBasic, kStart);
  for (auto* m : {&a, &b, &c}) m->step(kStart + 1s);
  EXPECT_EQ(a.handle("READINGS", kStart + 1s), b.handle("READINGS", kStart + 1s));
  EXPECT_NE(a.handle("READINGS", kStart + 1s), c.handle("READINGS", kStart + 1s));
}

TEST(SensorModel, OnlyTheSecondFeatureSetHasFilteredReadings) {
  SensorModel basic("d", SensorModel::Features::kBasic, kStart);
  SensorModel filtered("d", SensorModel::Features::kFiltered, kStart);
  basic.step(kStart);
  filtered.step(kStart);
  EXPECT_FALSE(has(basic.readings(kStart), "battery_runtime"));
  EXPECT_FALSE(has(basic.readings(kStart), "lidar_min_distance_filtered"));
  EXPECT_TRUE(has(filtered.readings(kStart), "battery_runtime"));
  EXPECT_TRUE(has(filtered.readings(kStart), "lidar_min_distance_filtered"));
}

TEST(SensorModel, DisconnectHidesReadingsUntilItsTimeIsOver) {
  SensorModel model("d", SensorModel::Features::kBasic, kStart);
  model.step(kStart);
  EXPECT_EQ(model.handle("DISCONNECT 1000", kStart), "OK");
  EXPECT_EQ(model.handle("READINGS", kStart + 999ms), "[]");
  EXPECT_EQ(model.handle("HEALTH", kStart + 999ms), "OK simulated sensors disconnected");
  EXPECT_NE(model.handle("READINGS", kStart + 1000ms), "[]");
  EXPECT_EQ(model.handle("HEALTH", kStart + 1000ms), "OK simulated sensors streaming");
}

TEST(SensorModel, DisconnectZeroEndsADisconnection) {
  SensorModel model("d", SensorModel::Features::kBasic, kStart);
  model.step(kStart);
  model.handle("DISCONNECT 60000", kStart);
  EXPECT_FALSE(model.connected(kStart + 1s));
  EXPECT_EQ(model.handle("DISCONNECT 0", kStart + 1s), "OK");
  EXPECT_TRUE(model.connected(kStart + 1s));
}

TEST(SensorModel, RefusesInvalidRequests) {
  SensorModel model("d", SensorModel::Features::kBasic, kStart);
  model.step(kStart);
  for (const char* request : {"DISCONNECT ", "DISCONNECT x", "DISCONNECT -1", "DISCONNECT 5x",
                              "DISCONNECT 120001", "DISCONNECT 99999999999999999999", "DISCONNECT",
                              "MOVE 1", "", "health"}) {
    EXPECT_TRUE(model.handle(request, kStart).starts_with("FAIL")) << request;
  }
  EXPECT_TRUE(model.connected(kStart));
}

TEST(SensorModel, HealthFailsWhenTheLoopStalls) {
  SensorModel model("d", SensorModel::Features::kBasic, kStart);
  model.step(kStart);
  EXPECT_TRUE(model.handle("HEALTH", kStart + 1s).starts_with("OK"));
  EXPECT_TRUE(model.handle("HEALTH", kStart + 3s).starts_with("FAIL"));
}

TEST(Readings, JsonRoundTripAndRejection) {
  const auto parsed = ubos::sim::readingsFromJson(ubos::sim::toJson({{"a", 1.5, "m"}, {"b", 2, "%"}}));
  ASSERT_TRUE(parsed.has_value());
  ASSERT_EQ(parsed->size(), 2u);
  EXPECT_EQ((*parsed)[0].name, "a");
  EXPECT_DOUBLE_EQ((*parsed)[0].value, 1.5);
  EXPECT_EQ((*parsed)[1].unit, "%");
  for (const char* text : {"", "{}", "[1]", "[{\"name\":\"a\"}]", "[{\"name\":1,\"value\":1,\"unit\":\"\"}]",
                           "FAIL x"}) {
    EXPECT_FALSE(ubos::sim::readingsFromJson(text).has_value()) << text;
  }
}
