#include "netem.hpp"

#include <linux/netlink.h>
#include <linux/pkt_sched.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <system_error>
#include <vector>

#include "ubos/unique_fd.hpp"

namespace ubos::netem {
namespace {

// Major numbers 0x7500 to 0x75ff mark our qdiscs. The low byte differs between
// processes, so a late helper cannot remove the rule of its successor.
constexpr std::uint32_t kHandleMask = 0xFF000000U;
constexpr std::uint32_t kHandleBase = 0x75000000U;

[[noreturn]] void fail(const std::string& what, int error) {
  throw std::system_error(error, std::generic_category(), what);
}

class Message {
 public:
  Message(std::uint16_t type, std::uint16_t flags, int interface_index, std::uint32_t handle) {
    data_.resize(NLMSG_SPACE(sizeof(tcmsg)));
    nlmsghdr header{};
    header.nlmsg_type = type;
    header.nlmsg_flags = static_cast<std::uint16_t>(NLM_F_REQUEST | flags);
    header.nlmsg_seq = 1;
    std::memcpy(data_.data(), &header, sizeof header);
    tcmsg body{};
    body.tcm_family = AF_UNSPEC;
    body.tcm_ifindex = interface_index;
    body.tcm_parent = TC_H_ROOT;
    body.tcm_handle = handle;
    std::memcpy(data_.data() + NLMSG_HDRLEN, &body, sizeof body);
  }
  std::size_t attribute(std::uint16_t type, const void* value, std::size_t size) {
    const auto start = data_.size();
    data_.resize(start + RTA_SPACE(size));
    rtattr header{};
    header.rta_len = static_cast<std::uint16_t>(RTA_LENGTH(size));
    header.rta_type = type;
    std::memcpy(data_.data() + start, &header, sizeof header);
    if (size != 0) std::memcpy(data_.data() + start + RTA_LENGTH(0), value, size);
    return start;
  }
  // Extends the attribute at `start` over everything appended after it.
  void close(std::size_t start) {
    const auto length = static_cast<std::uint16_t>(data_.size() - start);
    std::memcpy(data_.data() + start, &length, sizeof length);
  }
  [[nodiscard]] std::vector<char> finish() {
    const auto length = static_cast<std::uint32_t>(data_.size());
    std::memcpy(data_.data(), &length, sizeof length);
    return data_;
  }

 private:
  std::vector<char> data_;
};

class Socket {
 public:
  Socket() : fd_(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE)) {
    if (!fd_) fail("netlink socket", errno);
  }
  // Returns the kernel's errno, 0 for success. Visits every other answer.
  template <typename Visit>
  int exchange(const std::vector<char>& request, const Visit& visit) {
    if (::send(fd_.get(), request.data(), request.size(), 0) < 0) return errno;
    alignas(nlmsghdr) std::array<char, 32768> buffer;
    while (true) {
      const auto n = ::recv(fd_.get(), buffer.data(), buffer.size(), 0);
      if (n < 0) {
        if (errno == EINTR) continue;
        return errno;
      }
      std::string_view rest(buffer.data(), static_cast<std::size_t>(n));
      while (rest.size() >= sizeof(nlmsghdr)) {
        nlmsghdr header{};
        std::memcpy(&header, rest.data(), sizeof header);
        if (header.nlmsg_len < sizeof header || header.nlmsg_len > rest.size()) return EBADMSG;
        const auto payload = rest.substr(NLMSG_HDRLEN, header.nlmsg_len - NLMSG_HDRLEN);
        if (header.nlmsg_type == NLMSG_DONE) return 0;
        if (header.nlmsg_type == NLMSG_ERROR) {
          int error = 0;
          std::memcpy(&error, payload.data(), std::min(payload.size(), sizeof error));
          return -error;
        }
        visit(header, payload);
        rest.remove_prefix(std::min<std::size_t>(NLMSG_ALIGN(header.nlmsg_len), rest.size()));
      }
    }
  }

 private:
  UniqueFd fd_;
};

int index_of(const std::string& interface) {
  const auto index = ::if_nametoindex(interface.c_str());
  if (index == 0) fail("interface " + interface, errno);
  return static_cast<int>(index);
}

std::optional<std::uint32_t> own_handle(Socket& socket, int index) {
  std::optional<std::uint32_t> found;
  Message request(RTM_GETQDISC, NLM_F_DUMP, index, 0);
  const int error = socket.exchange(
      request.finish(), [&](const nlmsghdr& header, std::string_view payload) {
        tcmsg body{};
        if (header.nlmsg_type != RTM_NEWQDISC || payload.size() < sizeof body) return;
        std::memcpy(&body, payload.data(), sizeof body);
        if (body.tcm_ifindex == index && body.tcm_parent == TC_H_ROOT &&
            (body.tcm_handle & kHandleMask) == kHandleBase) {
          found = body.tcm_handle;
        }
      });
  if (error != 0) fail("list qdiscs", error);
  return found;
}

}  // namespace

std::uint32_t apply(const std::string& interface, Rule rule) {
  const int index = index_of(interface);
  const std::uint32_t handle =
      kHandleBase | ((static_cast<std::uint32_t>(::getpid()) & 0xFFU) << 16U);
  Message request(RTM_NEWQDISC, NLM_F_ACK | NLM_F_CREATE | NLM_F_EXCL, index, handle);
  request.attribute(TCA_KIND, "netem", sizeof "netem");
  tc_netem_qopt options{};
  options.limit = 1000;
  options.loss = rule.loss_percent >= 100
                     ? std::numeric_limits<std::uint32_t>::max()
                     : static_cast<std::uint32_t>(
                           std::uint64_t{rule.loss_percent} *
                           std::numeric_limits<std::uint32_t>::max() / 100U);
  const auto nested = request.attribute(TCA_OPTIONS, &options, sizeof options);
  // Nanoseconds, which avoids the clock tick conversion of the older field.
  const std::int64_t latency_ns = std::int64_t{rule.delay_ms} * 1000000;
  request.attribute(TCA_NETEM_LATENCY64, &latency_ns, sizeof latency_ns);
  request.close(nested);
  Socket socket;
  const int error = socket.exchange(request.finish(), [](const auto&, const auto&) {});
  if (error == EEXIST) throw std::runtime_error("a queue discipline is already configured");
  if (error == EPERM) throw std::runtime_error("CAP_NET_ADMIN is required for network faults");
  if (error != 0) fail("add netem to " + interface, error);
  return handle;
}

bool remove(const std::string& interface, std::uint32_t handle) {
  Socket socket;
  const int index = index_of(interface);
  // The kernel compares the handle, so a rule of someone else stays.
  Message request(RTM_DELQDISC, NLM_F_ACK, index, handle);
  const int error = socket.exchange(request.finish(), [](const auto&, const auto&) {});
  if (error == ENOENT || error == EINVAL) return false;
  if (error != 0) fail("remove netem from " + interface, error);
  return true;
}

bool clear(const std::string& interface) {
  std::optional<std::uint32_t> handle;
  {
    Socket socket;
    handle = own_handle(socket, index_of(interface));
  }
  return handle && remove(interface, *handle);
}

}  // namespace ubos::netem
