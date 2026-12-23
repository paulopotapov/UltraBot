#include "line_socket.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <system_error>
#include <utility>
#include <vector>

namespace ubos::sim {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxRequest = 256;
constexpr std::size_t kMaxResponse = 64 * 1024;
constexpr std::size_t kMaxClients = 32;
constexpr auto kClientDeadline = std::chrono::seconds(1);

struct Client {
  int fd;
  std::string buffer;
  Clock::time_point deadline;
};

[[noreturn]] void throwErrno(const std::string& what) {
  throw std::system_error(errno, std::generic_category(), what);
}

sockaddr_un makeAddress(const std::string& path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (path.empty() || path.size() >= sizeof(address.sun_path)) {
    throw std::system_error(ENAMETOOLONG, std::generic_category(), "socket path " + path);
  }
  std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
  return address;
}

int remainingMs(Clock::time_point deadline) {
  const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
  return static_cast<int>(std::clamp<long long>(left, 0, 60'000));
}

}  // namespace

LineServer::LineServer(std::string path, Handler handler)
    : path_(std::move(path)), handler_(std::move(handler)) {}

LineServer::~LineServer() { stop(); }

void LineServer::start() {
  const sockaddr_un address = makeAddress(path_);
  listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (listen_fd_ < 0) throwErrno("socket");
  // A SIGKILLed predecessor leaves its socket file behind.
  ::unlink(path_.c_str());
  if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
      ::chmod(path_.c_str(), 0660) != 0 || ::listen(listen_fd_, 16) != 0) {
    const int error = errno;
    ::close(std::exchange(listen_fd_, -1));
    throw std::system_error(error, std::generic_category(), "listen on " + path_);
  }
  wake_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (wake_fd_ < 0) {
    const int error = errno;
    ::close(std::exchange(listen_fd_, -1));
    throw std::system_error(error, std::generic_category(), "eventfd");
  }
  stopping_ = false;
  thread_ = std::thread([this] { run(); });
}

void LineServer::stop() {
  if (!thread_.joinable()) return;
  stopping_ = true;
  const std::uint64_t one = 1;
  [[maybe_unused]] const auto written = ::write(wake_fd_, &one, sizeof(one));
  thread_.join();
  ::close(std::exchange(listen_fd_, -1));
  ::close(std::exchange(wake_fd_, -1));
  ::unlink(path_.c_str());
}

void LineServer::run() {
  std::vector<Client> clients;
  while (!stopping_) {
    std::vector<pollfd> fds{{wake_fd_, POLLIN, 0},
                            {clients.size() < kMaxClients ? listen_fd_ : -1, POLLIN, 0}};
    int timeout = -1;
    for (const auto& client : clients) {
      fds.push_back({client.fd, POLLIN, 0});
      const int left = remainingMs(client.deadline);
      timeout = timeout < 0 ? left : std::min(timeout, left);
    }
    if (::poll(fds.data(), fds.size(), timeout) < 0 && errno != EINTR) break;

    std::vector<Client> kept;
    for (std::size_t i = 0; i < clients.size(); ++i) {
      Client& client = clients[i];
      bool done = Clock::now() >= client.deadline;
      if ((fds[i + 2].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
        char chunk[kMaxRequest];
        const ssize_t count = ::recv(client.fd, chunk, sizeof(chunk), 0);
        if (count > 0) {
          client.buffer.append(chunk, static_cast<std::size_t>(count));
          if (const auto end = client.buffer.find('\n'); end != std::string::npos) {
            std::string answer = handler_(std::string_view(client.buffer).substr(0, end));
            answer.push_back('\n');
            [[maybe_unused]] const auto sent =
                ::send(client.fd, answer.data(), answer.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
            done = true;
          } else if (client.buffer.size() > kMaxRequest) {
            done = true;
          }
        } else if (count == 0 || (errno != EAGAIN && errno != EINTR)) {
          done = true;
        }
      }
      if (done) {
        ::close(client.fd);
      } else {
        kept.push_back(std::move(client));
      }
    }
    clients = std::move(kept);

    if ((fds[1].revents & POLLIN) != 0) {
      const int fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
      if (fd >= 0) clients.push_back({fd, {}, Clock::now() + kClientDeadline});
    }
  }
  for (const auto& client : clients) ::close(client.fd);
}

std::optional<std::string> requestLine(const std::string& path, std::string_view request,
                                       std::chrono::milliseconds timeout) {
  const auto deadline = Clock::now() + timeout;
  sockaddr_un address{};
  try {
    address = makeAddress(path);
  } catch (const std::system_error&) {
    return std::nullopt;
  }
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0) return std::nullopt;
  std::optional<std::string> result;
  std::string message(request);
  message.push_back('\n');
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
      ::send(fd, message.data(), message.size(), MSG_NOSIGNAL) ==
          static_cast<ssize_t>(message.size())) {
    std::string answer;
    while (answer.size() <= kMaxResponse) {
      pollfd waiter{fd, POLLIN, 0};
      const int ready = ::poll(&waiter, 1, remainingMs(deadline));
      if (ready < 0 && errno == EINTR) continue;
      if (ready <= 0) break;
      char chunk[4096];
      const ssize_t count = ::recv(fd, chunk, sizeof(chunk), 0);
      if (count < 0 && (errno == EAGAIN || errno == EINTR)) continue;
      if (count <= 0) break;
      answer.append(chunk, static_cast<std::size_t>(count));
      if (const auto end = answer.find('\n'); end != std::string::npos) {
        result = answer.substr(0, end);
        break;
      }
    }
  }
  ::close(fd);
  return result;
}

}  // namespace ubos::sim
