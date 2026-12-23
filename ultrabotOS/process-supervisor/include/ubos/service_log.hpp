#pragma once

#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "ubos/unique_fd.hpp"

namespace ubos {

struct ServiceLogLimits {
  std::size_t max_lines = 1000;
  std::size_t max_memory_bytes = 256 * 1024;
  std::size_t max_line_bytes = 4096;       // longer lines are cut and marked
  std::uint64_t max_file_bytes = 1024 * 1024;  // per file; one older file is kept
};

// Captured output of one service: a bounded in-memory tail plus a log file that
// never uses more than twice `max_file_bytes`.
class ServiceLog {
 public:
  enum Stream { kOut = 0, kErr = 1 };

  // An empty path disables the file.
  ServiceLog(std::filesystem::path file, const ServiceLogLimits& limits);

  void append(Stream stream, std::string_view data, std::int64_t now_ms);
  // Emits an unterminated last line, called when the process has exited.
  void flush(std::int64_t now_ms);
  [[nodiscard]] std::vector<std::string> tail(std::size_t max_lines) const;
  [[nodiscard]] std::size_t memory_bytes() const { return memory_; }

 private:
  struct Partial {
    std::string text;
    bool truncated = false;
  };
  void emit(Stream stream, Partial& partial, std::int64_t now_ms);
  void write_file(const std::string& line);
  void open_file();

  std::filesystem::path path_;
  ServiceLogLimits limits_;
  std::deque<std::string> lines_;
  std::size_t memory_ = 0;
  Partial partial_[2];
  UniqueFd file_;
  std::uint64_t file_bytes_ = 0;
};

std::string format_utc(std::int64_t unix_ms);  // RFC 3339 with milliseconds

}  // namespace ubos
