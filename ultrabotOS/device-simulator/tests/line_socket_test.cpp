#include "line_socket.hpp"

#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <cstring>
#include <fstream>
#include <system_error>

#include "test_support.hpp"

using namespace std::chrono_literals;
using ubos::sim::LineServer;
using ubos::sim::requestLine;

namespace {
std::string echo(std::string_view request) { return "got " + std::string(request); }

int rawConnect(const std::string& path) {
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::strcpy(address.sun_path, path.c_str());
  EXPECT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
  return fd;
}
}  // namespace

TEST(LineSocket, AnswersOneRequestPerConnection) {
  TempDir dir;
  LineServer server(dir.file("s"), echo);
  server.start();
  EXPECT_EQ(requestLine(dir.file("s"), "HEALTH", 500ms), "got HEALTH");
  EXPECT_EQ(requestLine(dir.file("s"), "AGAIN", 500ms), "got AGAIN");
}

TEST(LineSocket, SilentClientsDoNotBlockOthersAndAreDropped) {
  TempDir dir;
  LineServer server(dir.file("s"), echo);
  server.start();
  const int first = rawConnect(dir.file("s"));
  const int second = rawConnect(dir.file("s"));
  const auto before = std::chrono::steady_clock::now();
  EXPECT_EQ(requestLine(dir.file("s"), "HEALTH", 500ms), "got HEALTH");
  EXPECT_LT(std::chrono::steady_clock::now() - before, 300ms);
  char byte;
  EXPECT_EQ(::recv(first, &byte, 1, 0), 0) << "the server closes a silent connection";
  ::close(first);
  ::close(second);
}

TEST(LineSocket, AcceptsARequestSentInPieces) {
  TempDir dir;
  LineServer server(dir.file("s"), echo);
  server.start();
  const int fd = rawConnect(dir.file("s"));
  ASSERT_EQ(::send(fd, "HEA", 3, 0), 3);
  std::this_thread::sleep_for(50ms);
  ASSERT_EQ(::send(fd, "LTH\n", 4, 0), 4);
  char answer[32] = {};
  EXPECT_EQ(::recv(fd, answer, sizeof(answer), 0), 11);
  EXPECT_STREQ(answer, "got HEALTH\n");
  ::close(fd);
}

TEST(LineSocket, DropsAnOversizedRequest) {
  TempDir dir;
  LineServer server(dir.file("s"), echo);
  server.start();
  EXPECT_EQ(requestLine(dir.file("s"), std::string(5000, 'x').substr(0, 4096), 500ms).has_value(),
            false);
  EXPECT_EQ(requestLine(dir.file("s"), "HEALTH", 500ms), "got HEALTH");
}

TEST(LineSocket, ReplacesTheSocketFileOfAKilledPredecessor) {
  TempDir dir;
  std::ofstream(dir.file("s")) << "left over";
  LineServer server(dir.file("s"), echo);
  server.start();
  EXPECT_EQ(requestLine(dir.file("s"), "HEALTH", 500ms), "got HEALTH");
  server.stop();
  EXPECT_FALSE(std::filesystem::exists(dir.file("s")));
}

TEST(LineSocket, ReportsAnUnusablePathAndAMissingServer) {
  LineServer server("/nonexistent/folder/s", echo);
  EXPECT_THROW(server.start(), std::system_error);
  EXPECT_FALSE(requestLine("/nonexistent/folder/s", "HEALTH", 100ms).has_value());
  EXPECT_FALSE(requestLine(std::string(300, 'p'), "HEALTH", 100ms).has_value());
}
