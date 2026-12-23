#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "fleet.pb.h"
#include "ubos/clock.hpp"
#include "ubos/proc_stats.hpp"
#include "ubos/supervisor.hpp"

namespace ubos {

namespace pb = ultrabotos::v1;

// Value of `key` in "key value" lines (cpu.stat, memory.stat).
std::optional<std::uint64_t> parse_keyed_value(std::string_view text, std::string_view key);
// Bytes of a /proc/meminfo field such as "MemTotal".
std::optional<std::uint64_t> parse_meminfo(std::string_view text, std::string_view field);
struct NetCounters {
  std::uint64_t rx_bytes = 0;
  std::uint64_t tx_bytes = 0;
};
NetCounters parse_net_dev(std::string_view text);  // every interface except lo
struct CpuTimes {
  std::uint64_t busy = 0;
  std::uint64_t total = 0;
};
std::optional<CpuTimes> parse_proc_cpu(std::string_view text);  // first line of /proc/stat

struct MetricsPaths {
  std::filesystem::path cgroup = "/sys/fs/cgroup";
  std::filesystem::path proc = "/proc";
  std::filesystem::path disk = "/";
};

// Resource use of this device: its cgroup when it has one of its own (inside a
// container), otherwise the whole machine. Not thread-safe.
class MetricsCollector {
 public:
  explicit MetricsCollector(MetricsPaths paths);
  // Fills everything except the simulated readings.
  pb::Telemetry collect(const std::vector<ServiceSnapshot>& services, TimePoint now);

 private:
  std::optional<double> cpu_percent(TimePoint now);  // nothing when not measured

  MetricsPaths paths_;
  GroupUsageSampler usage_;
  std::optional<std::uint64_t> last_cgroup_usec_;
  std::optional<CpuTimes> last_cpu_;
  TimePoint last_at_{};
};

pb::ServiceStatus to_proto(const ServiceSnapshot& service);

}  // namespace ubos
