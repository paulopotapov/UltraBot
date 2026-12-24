#pragma once

#include <sys/types.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ubos/clock.hpp"

namespace ubos {

struct ProcessInfo {
  pid_t pid = 0;
  pid_t ppid = 0;
  pid_t pgid = 0;
  char state = '?';
  std::string comm;
  std::uint64_t cpu_ticks = 0;  // user + system
  std::uint64_t rss_bytes = 0;
  std::uint64_t start_ticks = 0;
};

// Parses the content of /proc/<pid>/stat; comm may contain spaces and brackets.
std::optional<ProcessInfo> parse_proc_stat(std::string_view text, std::uint64_t page_size);

std::vector<ProcessInfo> list_processes(const std::filesystem::path& proc = "/proc");

struct GroupUsage {
  // 100 = one core. Nothing while no process of the group was seen before.
  std::optional<double> cpu_percent;
  std::uint64_t rss_bytes = 0;
  int processes = 0;
};

// CPU and memory per process group. Each supervised service is one group, so
// helper processes of a service are attributed to it.
class GroupUsageSampler {
 public:
  explicit GroupUsageSampler(long ticks_per_second);
  GroupUsageSampler();

  std::map<pid_t, GroupUsage> sample(const std::vector<ProcessInfo>& processes, TimePoint now);

 private:
  struct Key {
    pid_t pid;
    std::uint64_t start;
    auto operator<=>(const Key&) const = default;
  };
  long ticks_per_second_;
  std::map<Key, std::uint64_t> previous_;
  std::optional<TimePoint> previous_at_;
};

}  // namespace ubos
