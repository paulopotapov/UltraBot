#include "ubos/unix_socket.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <array>
#include <cerrno>
#include <cstring>

namespace ubos {

UniqueFd connect_unix(const std::filesystem::path& path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::string name = path.string();
  if (name.size() >= sizeof address.sun_path) {
    errno = ENAMETOOLONG;
    return UniqueFd();
  }
  std::memcpy(address.sun_path, name.c_str(), name.size() + 1);
  UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!fd) return fd;
  if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
    const int error = errno;
    fd.reset();
    errno = error;
  }
  return fd;
}

std::optional<std::string> unix_request(const std::filesystem::path& path, const std::string& line,
                                        Millis timeout, std::size_t max_bytes) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  const UniqueFd fd = connect_unix(path);
  if (!fd) return std::nullopt;
  const std::string request = line + "\n";
  // Requests are far smaller than a socket buffer, so one send is enough.
  if (::send(fd.get(), request.data(), request.size(), MSG_NOSIGNAL) !=
      static_cast<ssize_t>(request.size())) {
    return std::nullopt;
  }
  std::string answer;
  std::array<char, 4096> chunk{};
  while (true) {
    const auto left =
        std::chrono::duration_cast<Millis>(deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0) return std::nullopt;
    pollfd waiter{.fd = fd.get(), .events = POLLIN, .revents = 0};
    const int ready = ::poll(&waiter, 1, static_cast<int>(left.count()) + 1);
    if (ready < 0 && errno != EINTR) return std::nullopt;
    if (ready <= 0) continue;
    const auto n = ::recv(fd.get(), chunk.data(), chunk.size(), 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EINTR) continue;
      return std::nullopt;
    }
    if (n == 0) break;
    answer.append(chunk.data(), static_cast<std::size_t>(n));
    if (const auto end = answer.find('\n'); end != std::string::npos) {
      answer.resize(end);
      return answer;
    }
    if (answer.size() > max_bytes) return std::nullopt;
  }
  if (answer.empty()) return std::nullopt;
  return answer;
}

}  // namespace ubos
