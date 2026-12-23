#include "control_socket.hpp"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <system_error>

#include "json_log.hpp"

namespace ubos {

ControlSocket::ControlSocket(std::filesystem::path path, std::function<std::string()> status)
    : path_(std::move(path)),
      status_(std::move(status)),
      listener_(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)),
      stop_(::eventfd(0, EFD_CLOEXEC)) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const auto name = path_.string();
  if (name.size() >= sizeof address.sun_path) throw std::runtime_error("run_dir path is too long");
  std::memcpy(address.sun_path, name.c_str(), name.size() + 1);
  ::unlink(name.c_str());
  if (!listener_ || !stop_ ||
      ::bind(listener_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
      // The agent's own user only; services have no business here.
      ::chmod(name.c_str(), 0600) != 0 || ::listen(listener_.get(), 8) != 0) {
    throw std::system_error(errno, std::generic_category(), "control socket " + name);
  }
  thread_ = std::thread([this] { run(); });
}

ControlSocket::~ControlSocket() {
  const std::uint64_t one = 1;
  [[maybe_unused]] const auto n = ::write(stop_.get(), &one, sizeof one);
  thread_.join();
  ::unlink(path_.c_str());
}

void ControlSocket::run() {
  while (true) {
    std::array<pollfd, 2> fds{pollfd{.fd = listener_.get(), .events = POLLIN, .revents = 0},
                              pollfd{.fd = stop_.get(), .events = POLLIN, .revents = 0}};
    if (::poll(fds.data(), fds.size(), -1) < 0 && errno != EINTR) return;
    if (fds[1].revents != 0) return;
    if (fds[0].revents == 0) continue;
    const UniqueFd client(::accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC));
    if (client) serve(client.get());
  }
}

void ControlSocket::serve(int client) const {
  // One slow client can hold the socket for a second, not longer.
  const timeval limit{.tv_sec = 1, .tv_usec = 0};
  ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
  ::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
  std::array<char, 64> buffer;
  const auto n = ::recv(client, buffer.data(), buffer.size(), 0);
  if (n <= 0) return;
  const std::string_view request(buffer.data(), static_cast<std::size_t>(n));
  std::string answer = R"({"error":"unknown request"})";
  if (request == "STATUS\n") {
    try {
      answer = status_();
    } catch (const std::exception& error) {
      log::error("control", "status failed", {{"error", error.what()}});
      answer = R"({"error":"status is not available"})";
    }
  }
  answer += '\n';
  std::string_view rest = answer;
  while (!rest.empty()) {
    const auto sent = ::send(client, rest.data(), rest.size(), MSG_NOSIGNAL);
    if (sent <= 0) return;
    rest.remove_prefix(static_cast<std::size_t>(sent));
  }
}

}  // namespace ubos
