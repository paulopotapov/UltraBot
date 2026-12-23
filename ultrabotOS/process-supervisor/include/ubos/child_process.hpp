#pragma once

#include <sys/types.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "ubos/recovery.hpp"
#include "ubos/unique_fd.hpp"

namespace ubos {

struct RunIdentity {
  uid_t uid = 0;
  gid_t gid = 0;
};

struct SpawnRequest {
  std::filesystem::path executable;  // absolute
  std::vector<std::string> args;     // without argv[0]
  std::map<std::string, std::string> env;  // the complete environment
  std::filesystem::path working_dir = "/";
  std::optional<RunIdentity> identity;  // switch to this uid and gid
  std::uint64_t memory_limit_bytes = 0;  // RLIMIT_DATA, 0 = inherit
  std::uint64_t max_open_files = 0;      // RLIMIT_NOFILE, 0 = inherit
  bool die_with_parent = true;   // SIGKILL when the spawning thread ends
  bool capture_output = true;    // otherwise stdout/stderr are inherited
  bool no_new_privileges = true;
  std::optional<int> oom_score_adj;
};

// A child in its own process group. The pid stays reserved (zombie) until
// try_reap() succeeds, so signalling through this object can never hit an
// unrelated process that reused the number.
class ChildProcess {
 public:
  // Throws std::system_error when the process cannot be created or exec fails.
  static ChildProcess spawn(const SpawnRequest& request);

  ChildProcess(ChildProcess&& other) noexcept;
  ChildProcess& operator=(ChildProcess&& other) noexcept;
  ChildProcess(const ChildProcess&) = delete;
  ChildProcess& operator=(const ChildProcess&) = delete;
  // Kills the group and reaps the child if it is still there.
  ~ChildProcess();

  [[nodiscard]] pid_t pid() const { return pid_; }
  [[nodiscard]] int pidfd() const { return pidfd_.get(); }
  UniqueFd& out() { return out_; }
  UniqueFd& err() { return err_; }

  bool signal(int signo) const;        // the main process
  bool signal_group(int signo) const;  // the whole process group
  // Reaps when the process has exited; kills what is left of its group first.
  std::optional<ExitInfo> try_reap();
  // Waits up to `timeout` for the exit and reaps.
  std::optional<ExitInfo> wait(Millis timeout);
  // Gives up ownership: the process keeps running and is reaped by reap_orphans().
  void detach();

 private:
  ChildProcess() = default;
  void dispose() noexcept;

  pid_t pid_ = -1;
  UniqueFd pidfd_;
  UniqueFd out_;
  UniqueFd err_;
};

// Reaps exited children that no ChildProcess owns. Needed when the agent is
// pid 1 of its container, because orphans are re-parented to it.
int reap_orphans();

}  // namespace ubos
