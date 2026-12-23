#include "privileges.hpp"

#include <grp.h>
#include <linux/capability.h>
#include <pwd.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace ubos {
namespace {

struct Account {
  uid_t uid;
  gid_t gid;
};

Account find_account(const std::string& user) {
  if (const auto colon = user.find(':'); colon != std::string::npos) {
    uid_t uid = 0;
    gid_t gid = 0;
    const char* end = user.data() + user.size();
    const auto first = std::from_chars(user.data(), user.data() + colon, uid);
    const auto second = std::from_chars(user.data() + colon + 1, end, gid);
    if (first.ec != std::errc{} || first.ptr != user.data() + colon ||
        second.ec != std::errc{} || second.ptr != end) {
      throw std::runtime_error("service_user must be a name or uid:gid");
    }
    return {uid, gid};
  }
  const passwd* entry = ::getpwnam(user.c_str());  // single-threaded here
  if (entry == nullptr) throw std::runtime_error("service_user " + user + " does not exist");
  return {entry->pw_uid, entry->pw_gid};
}

}  // namespace

std::optional<RunIdentity> prepare_service_identity(const std::string& service_user) {
  if (::geteuid() != 0) {
    if (!service_user.empty() && find_account(service_user).uid != ::geteuid()) {
      throw std::runtime_error("only root can start services as " + service_user);
    }
    return std::nullopt;
  }
  if (service_user.empty()) throw std::runtime_error("service_user is required when run as root");
  const auto account = find_account(service_user);
  if (account.uid == 0 || account.gid == 0) {
    throw std::runtime_error("service_user must be an unprivileged account");
  }
  std::vector<gid_t> groups(static_cast<std::size_t>(std::max(0, ::getgroups(0, nullptr))));
  if (!groups.empty() && ::getgroups(static_cast<int>(groups.size()), groups.data()) < 0) {
    throw std::system_error(errno, std::generic_category(), "getgroups");
  }
  if (std::find(groups.begin(), groups.end(), account.gid) == groups.end()) {
    groups.push_back(account.gid);
    if (::setgroups(groups.size(), groups.data()) != 0) {
      throw std::system_error(errno, std::generic_category(),
                              "cannot join the service group (CAP_SETGID missing?)");
    }
  }
  return RunIdentity{account.uid, account.gid};
}

std::string limit_capabilities() {
  __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
  std::array<__user_cap_data_struct, 2> data{};
  if (::syscall(SYS_capget, &header, data.data()) != 0) {
    throw std::system_error(errno, std::generic_category(), "capget");
  }
  constexpr auto bit = [](unsigned capability) { return 1U << capability; };
  constexpr unsigned kEffective = bit(CAP_SETUID) | bit(CAP_SETGID) | bit(CAP_KILL);
  static_assert(CAP_NET_ADMIN < 32 && CAP_SETUID < 32);
  data[0].permitted &= kEffective | bit(CAP_NET_ADMIN);
  data[0].effective = data[0].permitted & kEffective;
  data[0].inheritable = 0;
  data[1] = {};
  if (::syscall(SYS_capset, &header, data.data()) != 0) {
    throw std::system_error(errno, std::generic_category(), "capset");
  }
  std::string names;
  for (const auto& [capability, name] :
       {std::pair{CAP_KILL, "KILL"}, {CAP_SETGID, "SETGID"}, {CAP_SETUID, "SETUID"}}) {
    if ((data[0].effective & bit(static_cast<unsigned>(capability))) != 0) {
      names += (names.empty() ? "" : ",") + std::string(name);
    }
  }
  return names.empty() ? "none" : names;
}

}  // namespace ubos
