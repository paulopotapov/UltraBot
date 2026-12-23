#include "metrics.hpp"

#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <vector>

#include "fsutil.hpp"

namespace ubos {
namespace {

constexpr std::size_t kMaxText = 1U << 20U;

std::vector<std::string_view> words(std::string_view text) {
  std::vector<std::string_view> result;
  while (true) {
    const auto begin = text.find_first_not_of(" \t\n");
    if (begin == std::string_view::npos) return result;
    text.remove_prefix(begin);
    const auto end = std::min(text.find_first_of(" \t\n"), text.size());
    result.push_back(text.substr(0, end));
    text.remove_prefix(end);
  }
}

template <typename Visit>
void each_line(std::string_view text, const Visit& visit) {
  while (!text.empty()) {
    const auto end = std::min(text.find('\n'), text.size());
    if (!visit(text.substr(0, end))) return;
    text.remove_prefix(std::min(end + 1, text.size()));
  }
}

std::optional<std::uint64_t> to_number(std::string_view text) {
  std::uint64_t value = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
  return value;
}

std::string load(const std::filesystem::path& path) {
  return try_read_file(path, kMaxText).value_or("");
}

}  // namespace

std::optional<std::uint64_t> parse_keyed_value(std::string_view text, std::string_view key) {
  std::optional<std::uint64_t> value;
  each_line(text, [&](std::string_view line) {
    const auto parts = words(line);
    if (parts.size() != 2 || parts[0] != key) return true;
    value = to_number(parts[1]);
    return false;
  });
  return value;
}

std::optional<std::uint64_t> parse_meminfo(std::string_view text, std::string_view field) {
  std::optional<std::uint64_t> value;
  each_line(text, [&](std::string_view line) {
    if (!line.starts_with(field) || line.substr(field.size(), 1) != ":") return true;
    const auto parts = words(line.substr(field.size() + 1));
    if (parts.size() == 2 && parts[1] == "kB") {
      if (const auto number = to_number(parts[0])) value = *number * 1024;
    }
    return false;
  });
  return value;
}

NetCounters parse_net_dev(std::string_view text) {
  NetCounters counters;
  each_line(text, [&](std::string_view line) {
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) return true;  // header
    const auto name = words(line.substr(0, colon));
    const auto values = words(line.substr(colon + 1));
    if (name.size() != 1 || name[0] == "lo" || values.size() < 9) return true;
    counters.rx_bytes += to_number(values[0]).value_or(0);
    counters.tx_bytes += to_number(values[8]).value_or(0);
    return true;
  });
  return counters;
}

std::optional<CpuTimes> parse_proc_cpu(std::string_view text) {
  const auto parts = words(text.substr(0, text.find('\n')));
  // user nice system idle iowait irq softirq steal; guest time is in user.
  if (parts.size() < 9 || parts[0] != "cpu") return std::nullopt;
  CpuTimes times;
  for (std::size_t i = 1; i <= 8; ++i) {
    const auto value = to_number(parts[i]);
    if (!value) return std::nullopt;
    times.total += *value;
    if (i != 4 && i != 5) times.busy += *value;
  }
  return times;
}

MetricsCollector::MetricsCollector(MetricsPaths paths) : paths_(std::move(paths)) {}

std::optional<double> MetricsCollector::cpu_percent(TimePoint now) {
  const double elapsed_us = std::chrono::duration<double, std::micro>(now - last_at_).count();
  last_at_ = now;
  // The root cgroup of a host has no memory.current; its cpu.stat would count
  // the whole machine, which the /proc fallback reports just as well.
  if (std::filesystem::exists(paths_.cgroup / "memory.current")) {
    const auto usec = parse_keyed_value(load(paths_.cgroup / "cpu.stat"), "usage_usec");
    const auto before = std::exchange(last_cgroup_usec_, usec);
    if (!usec || !before || *usec < *before || elapsed_us <= 0) return std::nullopt;
    return 100.0 * static_cast<double>(*usec - *before) / elapsed_us;
  }
  const auto times = parse_proc_cpu(load(paths_.proc / "stat"));
  const auto before = std::exchange(last_cpu_, times);
  if (!times || !before || times->total <= before->total || times->busy < before->busy) {
    return std::nullopt;
  }
  const auto cores = static_cast<double>(std::max(1L, ::sysconf(_SC_NPROCESSORS_ONLN)));
  return 100.0 * cores * static_cast<double>(times->busy - before->busy) /
         static_cast<double>(times->total - before->total);
}

pb::ServiceStatus to_proto(const ServiceSnapshot& service) {
  pb::ServiceStatus status;
  status.set_name(service.name);
  status.set_state(static_cast<pb::ServiceState>(service.state));
  status.set_pid(service.pid);
  status.set_restarts(static_cast<std::uint32_t>(service.restarts));
  status.set_since_ms(service.since_ms);
  if (service.last_exit) {
    status.set_last_exit_code(service.last_exit->code);
    status.set_last_exit_signal(service.last_exit->signal);
  }
  status.set_detail(service.detail);
  return status;
}

pb::Telemetry MetricsCollector::collect(const std::vector<ServiceSnapshot>& services,
                                        TimePoint now) {
  pb::Telemetry telemetry;
  const auto meminfo = load(paths_.proc / "meminfo");
  const auto machine_total = parse_meminfo(meminfo, "MemTotal").value_or(0);
  const auto current = parse_keyed_value("v " + load(paths_.cgroup / "memory.current"), "v");
  if (current) {
    // Like "docker stats": page cache the kernel can drop is not in use.
    const auto cache =
        parse_keyed_value(load(paths_.cgroup / "memory.stat"), "inactive_file").value_or(0);
    telemetry.set_mem_used_bytes(*current > cache ? *current - cache : 0);
    // "max" does not parse as a number: no limit below the machine's memory.
    const auto limit = parse_keyed_value("v " + load(paths_.cgroup / "memory.max"), "v");
    telemetry.set_mem_limit_bytes(limit ? std::min(*limit, machine_total) : machine_total);
  } else {
    const auto available = parse_meminfo(meminfo, "MemAvailable").value_or(0);
    telemetry.set_mem_used_bytes(machine_total - std::min(machine_total, available));
    telemetry.set_mem_limit_bytes(machine_total);
  }

  struct statvfs disk {};
  if (::statvfs(paths_.disk.c_str(), &disk) == 0) {
    telemetry.set_disk_total_bytes(static_cast<std::uint64_t>(disk.f_blocks) * disk.f_frsize);
    telemetry.set_disk_used_bytes(static_cast<std::uint64_t>(disk.f_blocks - disk.f_bfree) *
                                  disk.f_frsize);
  }
  const auto net = parse_net_dev(load(paths_.proc / "net/dev"));
  telemetry.set_net_rx_bytes(net.rx_bytes);
  telemetry.set_net_tx_bytes(net.tx_bytes);
  telemetry.set_load1(std::strtod(load(paths_.proc / "loadavg").c_str(), nullptr));

  const auto processes = list_processes(paths_.proc);
  telemetry.set_process_count(static_cast<std::uint32_t>(processes.size()));
  const auto usage = usage_.sample(processes, now);
  auto cpu = cpu_percent(now);
  if (!cpu) {
    // The protocol has no "unknown", and 0 would claim an idle device. The sum
    // over all visible processes only misses those that already ended.
    cpu = 0;
    for (const auto& [group, use] : usage) *cpu += use.cpu_percent;
  }
  telemetry.set_cpu_percent(*cpu);
  for (const auto& service : services) {
    auto status = to_proto(service);
    // Every service is the leader of its own process group.
    if (const auto it = usage.find(service.pid); service.pid != 0 && it != usage.end()) {
      status.set_cpu_percent(it->second.cpu_percent);
      status.set_rss_bytes(it->second.rss_bytes);
    }
    *telemetry.add_services() = std::move(status);
  }
  return telemetry;
}

}  // namespace ubos
