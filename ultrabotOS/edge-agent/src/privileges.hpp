#pragma once

#include <optional>
#include <string>

#include "ubos/child_process.hpp"

namespace ubos {

// Decides how services are started. As root: `service_user` (a name or
// "uid:gid") must be an unprivileged account; its group is added to this
// process so that the agent can use sockets the services create. Otherwise the
// services run as the agent's own user, which `service_user` must name (or be
// empty). Throws std::runtime_error. Call before any thread exists.
std::optional<RunIdentity> prepare_service_identity(const std::string& service_user);

// Reduces this process to the capabilities the agent uses:
//   SETUID, SETGID  start services as the service user
//   KILL            signal processes of that user
//   NET_ADMIN       kept permitted but not effective; only ubos-netfault, which
//                   gets it back through exec, can use it
// Returns the effective set as text for the log. Call before any thread exists.
std::string limit_capabilities();

}  // namespace ubos
