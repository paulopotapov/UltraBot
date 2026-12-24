#include "ubos/proc_stats.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

namespace ubos {
namespace {

constexpr const char* kStat =
    "4242 (odd) name (x)) S 1 4240 4240 0 -1 4194560 100 0 0 0 150 50 0 0 20 0 4 0 987654 "
    "12345678 256 18446744073709551615 1 1 0 0 0 0 0 0 0 0 0 0 17 2 0 0 0 0 0\n";

TEST(ProcStat, ParsesNamesWithBrackets) {
  const auto info = parse_proc_stat(kStat, 4096);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->pid, 4242);
  EXPECT_EQ(info->comm, "odd) name (x)");
  EXPECT_EQ(info->state, 'S');
  EXPECT_EQ(info->ppid, 1);
  EXPECT_EQ(info->pgid, 4240);
  EXPECT_EQ(info->cpu_ticks, 200U);
  EXPECT_EQ(info->start_ticks, 987654U);
  EXPECT_EQ(info->rss_bytes, 256U * 4096U);
}

TEST(ProcStat, RejectsMalformedInput) {
  EXPECT_FALSE(parse_proc_stat("", 4096));
  EXPECT_FALSE(parse_proc_stat("12 (x", 4096));
  EXPECT_FALSE(parse_proc_stat("12 (x) S 1 2 3", 4096));
  EXPECT_FALSE(parse_proc_stat("ab (x) S 1 1 1 0 0 0 0 0 0 0 1 1 0 0 0 0 0 0 1 1 1", 4096));
  EXPECT_FALSE(parse_proc_stat(")(", 4096));
}

TEST(ProcStat, FindsItself) {
  bool found = false;
  for (const auto& process : list_processes()) {
    if (process.pid == ::getpid()) {
      found = true;
      EXPECT_GT(process.rss_bytes, 0U);
    }
  }
  EXPECT_TRUE(found);
}

TEST(GroupUsage, AggregatesByGroupAndIgnoresReusedPids) {
  GroupUsageSampler sampler(100);
  const TimePoint t0{};
  const auto process = [](pid_t pid, pid_t group, std::uint64_t ticks, std::uint64_t start) {
    ProcessInfo info;
    info.pid = pid;
    info.pgid = group;
    info.cpu_ticks = ticks;
    info.start_ticks = start;
    info.rss_bytes = 1000;
    return info;
  };
  auto usage = sampler.sample({process(10, 10, 500, 1), process(11, 10, 0, 1)}, t0);
  EXPECT_FALSE(usage[10].cpu_percent.has_value());
  EXPECT_EQ(usage[10].rss_bytes, 2000U);
  EXPECT_EQ(usage[10].processes, 2);
  usage = sampler.sample({process(10, 10, 550, 1), process(11, 10, 50, 1)}, t0 + Millis(1000));
  EXPECT_DOUBLE_EQ(usage[10].cpu_percent.value(), 100);
  // Same pid, other start time: a new process, so no bogus delta.
  usage = sampler.sample({process(10, 10, 9000, 7)}, t0 + Millis(2000));
  EXPECT_FALSE(usage[10].cpu_percent.has_value());
}

}  // namespace
}  // namespace ubos
