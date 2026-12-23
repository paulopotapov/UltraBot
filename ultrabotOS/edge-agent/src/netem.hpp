#pragma once

#include <cstdint>
#include <string>

namespace ubos::netem {

struct Rule {
  std::uint32_t loss_percent = 0;
  std::uint32_t delay_ms = 0;
};

// Installs a netem qdisc as the root of `interface` and returns its handle.
// Fails when a netem qdisc or another configured root is already there. Needs
// CAP_NET_ADMIN. All functions throw std::system_error or std::runtime_error.
std::uint32_t apply(const std::string& interface, Rule rule);

// Removes the root qdisc if it has this handle. False when it has not.
bool remove(const std::string& interface, std::uint32_t handle);

// Removes any qdisc installed by apply(), of this or another process. Leaves
// qdiscs of other origin alone.
bool clear(const std::string& interface);

}  // namespace ubos::netem
