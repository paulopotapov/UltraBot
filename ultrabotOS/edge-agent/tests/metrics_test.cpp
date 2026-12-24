#include "metrics.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>

#include "sensor_monitor.hpp"
#include "support.hpp"

namespace ubos {
namespace {

namespace fs = std::filesystem;

constexpr const char* kNetDev =
    "Inter-|   Receive                                                |  Transmit\n"
    " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop "
    "fifo colls carrier compressed\n"
    "    lo: 1000 10 0 0 0 0 0 0 1000 10 0 0 0 0 0 0\n"
    "  eth0: 5000 50 0 0 0 0 0 0 7000 70 0 0 0 0 0 0\n"
    "  eth1:1 1 0 0 0 0 0 0 2 1 0 0 0 0 0 0\n";

TEST(MetricsParsing, KeyedValues) {
  EXPECT_EQ(parse_keyed_value("usage_usec 123\nuser_usec 5\n", "usage_usec"), 123U);
  EXPECT_EQ(parse_keyed_value("usage_usec 123\nuser_usec 5", "user_usec"), 5U);
  EXPECT_FALSE(parse_keyed_value("usage_usec abc\n", "usage_usec").has_value());
  EXPECT_FALSE(parse_keyed_value("", "usage_usec").has_value());
  EXPECT_FALSE(parse_keyed_value("v max\n", "v").has_value());
}

TEST(MetricsParsing, Meminfo) {
  const char* text = "MemTotal:       16000 kB\nMemFree: 5 kB\nMemAvailable:    8000 kB\n";
  EXPECT_EQ(parse_meminfo(text, "MemTotal"), 16000U * 1024U);
  EXPECT_EQ(parse_meminfo(text, "MemAvailable"), 8000U * 1024U);
  EXPECT_FALSE(parse_meminfo(text, "Mem").has_value());
  EXPECT_FALSE(parse_meminfo("MemTotal: x kB\n", "MemTotal").has_value());
}

TEST(MetricsParsing, NetDevSkipsLoopback) {
  const auto counters = parse_net_dev(kNetDev);
  EXPECT_EQ(counters.rx_bytes, 5001U);
  EXPECT_EQ(counters.tx_bytes, 7002U);
  EXPECT_EQ(parse_net_dev("garbage: 1 2\n").rx_bytes, 0U);
}

TEST(MetricsParsing, ProcCpu) {
  const auto times = parse_proc_cpu("cpu  10 5 20 100 15 1 2 3 0 0\ncpu0 1 1 1 1\n");
  ASSERT_TRUE(times.has_value());
  EXPECT_EQ(times->total, 156U);
  EXPECT_EQ(times->busy, 41U);
  EXPECT_FALSE(parse_proc_cpu("cpu 1 2\n").has_value());
}

class CollectorTest : public ::testing::Test {
 protected:
  void put(const std::string& path, const std::string& content) {
    fs::create_directories((dir.path() / path).parent_path());
    std::ofstream(dir.path() / path) << content;
  }
  void SetUp() override {
    put("proc/meminfo", "MemTotal: 1000 kB\nMemAvailable: 400 kB\n");
    put("proc/net/dev", kNetDev);
    put("proc/loadavg", "0.42 0.1 0.0 1/100 5\n");
    put("proc/stat", "cpu 0 0 0 0 0 0 0 0 0 0\n");
    put("proc/77/stat",
        "77 (svc) S 1 77 77 0 -1 0 0 0 0 0 10 10 0 0 20 0 1 0 5 0 3 0 0 0 0 0 0 0\n");
    paths = {.cgroup = dir.path() / "cg", .proc = dir.path() / "proc", .disk = dir.path()};
  }
  test::TempDir dir;
  MetricsPaths paths;
};

TEST_F(CollectorTest, UsesTheCgroupOfAContainer) {
  put("cg/memory.current", "600000\n");
  put("cg/memory.max", "800000\n");
  put("cg/memory.stat", "anon 1\ninactive_file 100000\n");
  put("cg/cpu.stat", "usage_usec 1000000\n");
  MetricsCollector collector(paths);
  const TimePoint t0(std::chrono::hours(1));
  EXPECT_TRUE(std::isnan(collector.collect({}, t0).cpu_percent()));  // no earlier sample
  put("cg/cpu.stat", "usage_usec 2500000\n");
  const std::vector<ServiceSnapshot> services{
      {.name = "svc", .state = ServiceState::kHealthy, .pid = 77, .last_exit = std::nullopt, .detail = ""}};
  const auto t = collector.collect(services, t0 + Millis(1000));
  EXPECT_DOUBLE_EQ(t.cpu_percent(), 150);
  EXPECT_EQ(t.mem_used_bytes(), 500000U);
  EXPECT_EQ(t.mem_limit_bytes(), 800000U);
  EXPECT_EQ(t.net_rx_bytes(), 5001U);
  EXPECT_DOUBLE_EQ(t.load1(), 0.42);
  EXPECT_EQ(t.process_count(), 1U);
  EXPECT_GT(t.disk_total_bytes(), 0U);
  ASSERT_EQ(t.services_size(), 1);
  EXPECT_EQ(t.services(0).state(), pb::SERVICE_HEALTHY);
  EXPECT_GT(t.services(0).rss_bytes(), 0U);
}

TEST_F(CollectorTest, UnmeasuredCpuIsNotReportedAsIdle) {
  put("cg/memory.current", "600000\n");  // and no cpu.stat
  MetricsCollector collector(paths);
  const TimePoint t0(std::chrono::hours(1));
  std::vector<ServiceSnapshot> services(2);
  services[0].name = "svc";
  services[0].pid = 77;
  services[1].name = "off";
  auto t = collector.collect(services, t0);
  EXPECT_TRUE(std::isnan(t.services(0).cpu_percent()));
  EXPECT_EQ(t.services(1).cpu_percent(), 0);  // known: it has no process
  t = collector.collect(services, t0 + Millis(1000));
  EXPECT_TRUE(std::isnan(t.cpu_percent()));
  EXPECT_EQ(t.services(0).cpu_percent(), 0);  // measured and idle
}

TEST_F(CollectorTest, UnlimitedMemoryReportsTheMachine) {
  put("cg/memory.current", "600000\n");
  put("cg/memory.max", "max\n");
  EXPECT_EQ(MetricsCollector(paths).collect({}, TimePoint{}).mem_limit_bytes(), 1024000U);
}

TEST_F(CollectorTest, FallsBackToProc) {
  MetricsCollector collector(paths);
  const TimePoint t0(std::chrono::hours(1));
  auto t = collector.collect({}, t0);
  EXPECT_EQ(t.mem_used_bytes(), 600U * 1024U);
  EXPECT_EQ(t.mem_limit_bytes(), 1000U * 1024U);
  put("proc/stat", "cpu 50 0 0 50 0 0 0 0 0 0\n");
  t = collector.collect({}, t0 + Millis(1000));
  EXPECT_GT(t.cpu_percent(), 0);
}

TEST_F(CollectorTest, MissingFilesAreNotFatal) {
  MetricsCollector collector(
      {.cgroup = "/nonexistent", .proc = "/nonexistent", .disk = "/nonexistent"});
  EXPECT_EQ(collector.collect({}, TimePoint{}).mem_limit_bytes(), 0U);
}

TEST(Readings, Parsing) {
  const auto readings =
      parse_readings(R"([{"name":"battery_level","value":81.5,"unit":"%"},{"name":"x","value":1}])");
  ASSERT_TRUE(readings.has_value());
  ASSERT_EQ(readings->size(), 2U);
  EXPECT_EQ((*readings)[0].name(), "battery_level");
  EXPECT_DOUBLE_EQ((*readings)[0].value(), 81.5);
  EXPECT_EQ((*readings)[0].unit(), "%");
  EXPECT_TRUE(parse_readings("[]")->empty());
  // A unit that is cut at 16 bytes stays valid text.
  const auto cut = parse_readings("[{\"name\":\"x\",\"value\":1,\"unit\":\"123456789012345\xC2\xB0\"}]");
  ASSERT_TRUE(cut.has_value());
  EXPECT_EQ((*cut)[0].unit(), "123456789012345");
  for (const auto* bad : {"", "FAIL gone", "{}", "[1]", R"([{"name":1,"value":2}])",
                          R"([{"name":"a","value":"2"}])"}) {
    EXPECT_FALSE(parse_readings(bad).has_value()) << bad;
  }
}

}  // namespace
}  // namespace ubos
