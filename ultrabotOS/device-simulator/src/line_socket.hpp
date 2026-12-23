#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace ubos::sim {

// Serves the one-request-per-connection, newline-terminated protocol of docs/CONTRACTS.md
// on a Unix stream socket. A slow or silent client never delays the others.
class LineServer {
 public:
  using Handler = std::function<std::string(std::string_view request)>;

  LineServer(std::string path, Handler handler);
  ~LineServer();
  LineServer(const LineServer&) = delete;
  LineServer& operator=(const LineServer&) = delete;

  void start();  // throws std::system_error when the socket cannot be created
  void stop();

 private:
  void run();

  std::string path_;
  Handler handler_;
  int listen_fd_ = -1;
  int wake_fd_ = -1;
  std::atomic<bool> stopping_{false};
  std::thread thread_;
};

// Sends one request and returns the answer without its newline, or nothing on error or timeout.
std::optional<std::string> requestLine(const std::string& path, std::string_view request,
                                       std::chrono::milliseconds timeout);

}  // namespace ubos::sim
