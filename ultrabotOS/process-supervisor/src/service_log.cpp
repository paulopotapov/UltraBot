#include "ubos/service_log.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <system_error>
#include <utility>

namespace ubos {

std::string format_utc(std::int64_t unix_ms) {
  const auto seconds = static_cast<std::time_t>(unix_ms / 1000);
  std::tm parts{};
  ::gmtime_r(&seconds, &parts);
  char date[32];
  const auto length = std::strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &parts);
  char fraction[8];
  std::snprintf(fraction, sizeof fraction, ".%03dZ", static_cast<int>(unix_ms % 1000));
  return std::string(date, length) + fraction;
}

ServiceLog::ServiceLog(std::filesystem::path file, const ServiceLogLimits& limits)
    : path_(std::move(file)), limits_(limits) {
  if (!path_.empty()) open_file();
}

void ServiceLog::open_file() {
  file_.reset(::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0640));
  struct stat info {};
  file_bytes_ = file_ && ::fstat(file_.get(), &info) == 0
                    ? static_cast<std::uint64_t>(info.st_size)
                    : 0;
}

void ServiceLog::append(Stream stream, std::string_view data, std::int64_t now_ms) {
  auto& partial = partial_[stream];
  while (!data.empty()) {
    const auto newline = data.find('\n');
    const auto piece = data.substr(0, newline);
    const auto room = limits_.max_line_bytes - std::min(limits_.max_line_bytes, partial.text.size());
    partial.text.append(piece.substr(0, room));
    partial.truncated = partial.truncated || piece.size() > room;
    if (newline == std::string_view::npos) return;
    emit(stream, partial, now_ms);
    data.remove_prefix(newline + 1);
  }
}

void ServiceLog::flush(std::int64_t now_ms) {
  for (const auto stream : {kOut, kErr}) {
    if (!partial_[stream].text.empty()) emit(stream, partial_[stream], now_ms);
  }
}

void ServiceLog::emit(Stream stream, Partial& partial, std::int64_t now_ms) {
  std::string line = format_utc(now_ms) + (stream == kOut ? " out " : " err ") + partial.text;
  if (partial.truncated) line += " [cut]";
  partial = Partial{};
  write_file(line);
  memory_ += line.size();
  lines_.push_back(std::move(line));
  while (lines_.size() > limits_.max_lines || memory_ > limits_.max_memory_bytes) {
    memory_ -= lines_.front().size();
    lines_.pop_front();
  }
}

void ServiceLog::write_file(const std::string& line) {
  if (!file_) return;
  if (file_bytes_ + line.size() + 1 > limits_.max_file_bytes) {
    std::error_code ignored;
    std::filesystem::rename(path_, path_.string() + ".1", ignored);
    open_file();
    if (!file_) return;
  }
  const std::string record = line + "\n";
  const auto written = ::write(file_.get(), record.data(), record.size());
  if (written > 0) file_bytes_ += static_cast<std::uint64_t>(written);
}

std::vector<std::string> ServiceLog::tail(std::size_t max_lines) const {
  const auto count = std::min(max_lines, lines_.size());
  return {lines_.end() - static_cast<std::ptrdiff_t>(count), lines_.end()};
}

}  // namespace ubos
