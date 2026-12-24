#include "ubos/proc_stats.hpp"

#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <iterator>
#include <system_error>

namespace ubos {
namespace {

template <typename T>
bool parse_number(std::string_view text, T& out) {
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
  return error == std::errc{} && end == text.data() + text.size();
}

}  // namespace

std::optional<ProcessInfo> parse_proc_stat(std::string_view text, std::uint64_t page_size) {
  const auto open = text.find('(');
  const auto close = text.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos || close < open ||
      open < 2) {
    return std::nullopt;
  }
  ProcessInfo info;
  if (!parse_number(text.substr(0, open - 1), info.pid)) return std::nullopt;
  info.comm = std::string(text.substr(open + 1, close - open - 1));

  // Fields after comm, numbered as in proc(5) starting with 3 (state).
  std::vector<std::string_view> fields;
  auto rest = text.substr(close + 1);
  while (!rest.empty()) {
    const auto begin = rest.find_first_not_of(" \n");
    if (begin == std::string_view::npos) break;
    rest.remove_prefix(begin);
    const auto end = std::min(rest.find_first_of(" \n"), rest.size());
    fields.push_back(rest.substr(0, end));
    rest.remove_prefix(end);
  }
  const auto field = [&](std::size_t number) { return fields[number - 3]; };
  if (fields.size() < 22) return std::nullopt;
  std::uint64_t user = 0;
  std::uint64_t system = 0;
  std::int64_t pages = 0;
  if (field(3).size() != 1 || !parse_number(field(4), info.ppid) ||
      !parse_number(field(5), info.pgid) || !parse_number(field(14), user) ||
      !parse_number(field(15), system) || !parse_number(field(22), info.start_ticks) ||
      !parse_number(field(24), pages)) {
    return std::nullopt;
  }
  info.state = field(3).front();
  info.cpu_ticks = user + system;
  info.rss_bytes = pages > 0 ? static_cast<std::uint64_t>(pages) * page_size : 0;
  return info;
}

std::vector<ProcessInfo> list_processes(const std::filesystem::path& proc) {
  std::vector<ProcessInfo> result;
  const auto page_size = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
  std::error_code error;
  for (std::filesystem::directory_iterator it(proc, error), end; !error && it != end;
       it.increment(error)) {
    const auto name = it->path().filename().string();
    if (!std::all_of(name.begin(), name.end(),
                     [](unsigned char c) { return std::isdigit(c) != 0; })) {
      continue;
    }
    // The process may be gone by now; that is not an error.
    std::ifstream file(it->path() / "stat");
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    if (auto info = parse_proc_stat(text, page_size)) result.push_back(std::move(*info));
  }
  return result;
}

GroupUsageSampler::GroupUsageSampler(long ticks_per_second)
    : ticks_per_second_(ticks_per_second) {}
GroupUsageSampler::GroupUsageSampler() : GroupUsageSampler(::sysconf(_SC_CLK_TCK)) {}

std::map<pid_t, GroupUsage> GroupUsageSampler::sample(const std::vector<ProcessInfo>& processes,
                                                      TimePoint now) {
  std::map<pid_t, GroupUsage> result;
  std::map<Key, std::uint64_t> current;
  const double elapsed =
      previous_at_ ? std::chrono::duration<double>(now - *previous_at_).count() : 0;
  for (const auto& process : processes) {
    auto& usage = result[process.pgid];
    ++usage.processes;
    usage.rss_bytes += process.rss_bytes;
    const Key key{process.pid, process.start_ticks};
    current[key] = process.cpu_ticks;
    const auto before = previous_.find(key);
    if (elapsed > 0 && before != previous_.end() && process.cpu_ticks >= before->second) {
      usage.cpu_percent = usage.cpu_percent.value_or(0) +
                          100.0 * static_cast<double>(process.cpu_ticks - before->second) /
                              static_cast<double>(ticks_per_second_) / elapsed;
    }
  }
  previous_ = std::move(current);
  previous_at_ = now;
  return result;
}

}  // namespace ubos
