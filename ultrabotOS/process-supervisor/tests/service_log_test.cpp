#include "ubos/service_log.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>

namespace ubos {
namespace {

TEST(ServiceLog, SplitsLinesAcrossChunksAndStreams) {
  ServiceLog log({}, {});
  log.append(ServiceLog::kOut, "hel", 0);
  log.append(ServiceLog::kErr, "bad\n", 0);
  log.append(ServiceLog::kOut, "lo\nwor", 1500);
  auto lines = log.tail(10);
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(lines[0], "1970-01-01T00:00:00.000Z err bad");
  EXPECT_EQ(lines[1], "1970-01-01T00:00:01.500Z out hello");
  log.flush(2000);
  EXPECT_EQ(log.tail(1).at(0), "1970-01-01T00:00:02.000Z out wor");
}

TEST(ServiceLog, BoundsLinesMemoryAndLineLength) {
  ServiceLog log({}, {.max_lines = 5, .max_memory_bytes = 400, .max_line_bytes = 50});
  log.append(ServiceLog::kOut, std::string(100000, 'x') + "\n", 0);
  const auto cut = log.tail(1).at(0);
  EXPECT_LT(cut.size(), 100U);
  EXPECT_TRUE(cut.ends_with("[cut]"));
  for (int i = 0; i < 100; ++i) log.append(ServiceLog::kOut, "line\n", 0);
  EXPECT_EQ(log.tail(1000).size(), 5U);
  for (int i = 0; i < 100; ++i) log.append(ServiceLog::kOut, std::string(50, 'y') + "\n", 0);
  EXPECT_LE(log.memory_bytes(), 400U);
}

TEST(ServiceLog, FileRotatesWithinTheCap) {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("ubos-log-" + std::to_string(::getpid()));
  std::filesystem::create_directories(dir);
  const auto file = dir / "a.log";
  {
    ServiceLog log(file, {.max_file_bytes = 1000});
    for (int i = 0; i < 500; ++i) log.append(ServiceLog::kOut, "some line of text\n", 0);
  }
  EXPECT_LE(std::filesystem::file_size(file), 1000U);
  EXPECT_LE(std::filesystem::file_size(dir / "a.log.1"), 1000U);
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(dir), {}), 2);
  std::filesystem::remove_all(dir);
}

}  // namespace
}  // namespace ubos
