#include "ubos/child_process.hpp"

#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <mutex>
#include <set>
#include <system_error>
#include <utility>

namespace ubos {
namespace {

struct Registry {
  std::mutex mutex;
  std::set<pid_t> owned;
};

Registry& registry() {
  static Registry instance;
  return instance;
}

[[noreturn]] void throw_errno(const char* what, int error = errno) {
  throw std::system_error(error, std::generic_category(), what);
}

struct ChildSetup {
  const char* executable;
  char* const* argv;
  char* const* envp;
  const char* working_dir;
  const RunIdentity* identity;
  std::uint64_t memory_limit;
  std::uint64_t max_open_files;
  bool die_with_parent;
  bool no_new_privileges;
  const char* oom_score;  // null = unchanged
  std::size_t oom_score_length;
  int null_fd;
  int out_fd;
  int err_fd;
  int error_fd;
  pid_t parent;
};

[[noreturn]] void child_fail(int error_fd) {
  const int error = errno;
  [[maybe_unused]] const auto n = ::write(error_fd, &error, sizeof error);
  ::_exit(127);
}

// Runs between fork and exec in a multi-threaded process: only async-signal-safe
// calls are allowed here. Raw syscalls are used for the credential changes
// because the glibc wrappers try to signal threads that do not exist here.
[[noreturn]] void run_child(const ChildSetup& s) {
  ::setpgid(0, 0);
  struct sigaction dfl {};
  dfl.sa_handler = SIG_DFL;
  for (int signo = 1; signo < NSIG; ++signo) ::sigaction(signo, &dfl, nullptr);
  sigset_t none;
  ::sigemptyset(&none);
  ::sigprocmask(SIG_SETMASK, &none, nullptr);

  if (::dup2(s.null_fd, STDIN_FILENO) < 0) child_fail(s.error_fd);
  if (s.out_fd >= 0 && ::dup2(s.out_fd, STDOUT_FILENO) < 0) child_fail(s.error_fd);
  if (s.err_fd >= 0 && ::dup2(s.err_fd, STDERR_FILENO) < 0) child_fail(s.error_fd);
  // Descriptors opened by libraries without O_CLOEXEC must not leak either.
  ::syscall(SYS_close_range, 3U, ~0U, 4U /* CLOSE_RANGE_CLOEXEC */);

  if (s.oom_score != nullptr) {
    const int fd = ::open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (fd < 0 || ::write(fd, s.oom_score, s.oom_score_length) < 0) child_fail(s.error_fd);
    ::close(fd);
  }
  const rlimit no_core{0, 0};
  ::setrlimit(RLIMIT_CORE, &no_core);
  if (s.memory_limit != 0) {
    const rlimit limit{s.memory_limit, s.memory_limit};
    if (::setrlimit(RLIMIT_DATA, &limit) != 0) child_fail(s.error_fd);
  }
  if (s.max_open_files != 0) {
    const rlimit limit{s.max_open_files, s.max_open_files};
    if (::setrlimit(RLIMIT_NOFILE, &limit) != 0) child_fail(s.error_fd);
  }
  // The agent reaches service sockets through the shared group.
  ::umask(0007);
  if (s.identity != nullptr) {
    const gid_t gid = s.identity->gid;
    if (::syscall(SYS_setgroups, 1, &gid) != 0) child_fail(s.error_fd);
    if (::syscall(SYS_setresgid, gid, gid, gid) != 0) child_fail(s.error_fd);
    const uid_t uid = s.identity->uid;
    if (::syscall(SYS_setresuid, uid, uid, uid) != 0) child_fail(s.error_fd);
  }
  if (s.no_new_privileges && ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) child_fail(s.error_fd);
  if (s.die_with_parent) {
    // After the uid change, which clears this setting.
    if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) child_fail(s.error_fd);
    if (::getppid() != s.parent) ::_exit(127);
  }
  if (::chdir(s.working_dir) != 0) child_fail(s.error_fd);
  ::execve(s.executable, s.argv, s.envp);
  child_fail(s.error_fd);
}

std::pair<UniqueFd, UniqueFd> make_pipe() {
  std::array<int, 2> fds{};
  if (::pipe2(fds.data(), O_CLOEXEC) != 0) throw_errno("pipe2");
  return {UniqueFd(fds[0]), UniqueFd(fds[1])};
}

void set_nonblocking(const UniqueFd& fd) {
  const int flags = ::fcntl(fd.get(), F_GETFL);
  if (flags < 0 || ::fcntl(fd.get(), F_SETFL, flags | O_NONBLOCK) != 0) throw_errno("fcntl");
}

}  // namespace

ChildProcess ChildProcess::spawn(const SpawnRequest& request) {
  std::vector<std::string> arg_storage{request.executable.string()};
  arg_storage.insert(arg_storage.end(), request.args.begin(), request.args.end());
  std::vector<char*> argv;
  argv.reserve(arg_storage.size() + 1);
  for (auto& arg : arg_storage) argv.push_back(arg.data());
  argv.push_back(nullptr);
  std::vector<std::string> env_storage;
  env_storage.reserve(request.env.size());
  for (const auto& [key, value] : request.env) {
    env_storage.push_back(key);
    env_storage.back().append("=").append(value);
  }
  std::vector<char*> envp;
  envp.reserve(env_storage.size() + 1);
  for (auto& entry : env_storage) envp.push_back(entry.data());
  envp.push_back(nullptr);
  const std::string working_dir = request.working_dir.string();
  const std::string oom = request.oom_score_adj ? std::to_string(*request.oom_score_adj) : "";

  const UniqueFd null_fd(::open("/dev/null", O_RDONLY | O_CLOEXEC));
  if (!null_fd) throw_errno("open /dev/null");
  auto [error_read, error_write] = make_pipe();
  UniqueFd out_read, out_write, err_read, err_write;
  if (request.capture_output) {
    std::tie(out_read, out_write) = make_pipe();
    std::tie(err_read, err_write) = make_pipe();
    set_nonblocking(out_read);
    set_nonblocking(err_read);
  }

  const ChildSetup setup{
      .executable = arg_storage.front().c_str(),
      .argv = argv.data(),
      .envp = envp.data(),
      .working_dir = working_dir.c_str(),
      .identity = request.identity ? &*request.identity : nullptr,
      .memory_limit = request.memory_limit_bytes,
      .max_open_files = request.max_open_files,
      .die_with_parent = request.die_with_parent,
      .no_new_privileges = request.no_new_privileges,
      .oom_score = request.oom_score_adj ? oom.c_str() : nullptr,
      .oom_score_length = oom.size(),
      .null_fd = null_fd.get(),
      .out_fd = out_write.get(),
      .err_fd = err_write.get(),
      .error_fd = error_write.get(),
      .parent = ::getpid(),
  };

  ChildProcess child;
  {
    // Held across fork so that reap_orphans() never sees an unregistered child.
    const std::lock_guard lock(registry().mutex);
    // Block signals so that no handler of this process runs in the child.
    sigset_t all, previous;
    ::sigfillset(&all);
    ::pthread_sigmask(SIG_SETMASK, &all, &previous);
    const pid_t pid = ::fork();
    if (pid == 0) run_child(setup);
    const int fork_error = errno;
    ::pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    if (pid < 0) throw_errno("fork", fork_error);
    child.pid_ = pid;
    registry().owned.insert(pid);
  }
  ::setpgid(child.pid_, child.pid_);
  child.pidfd_.reset(static_cast<int>(::syscall(SYS_pidfd_open, child.pid_, 0)));
  if (!child.pidfd_) throw_errno("pidfd_open");

  error_write.reset();
  int child_error = 0;
  ssize_t n = 0;
  do {
    n = ::read(error_read.get(), &child_error, sizeof child_error);
  } while (n < 0 && errno == EINTR);
  if (n == static_cast<ssize_t>(sizeof child_error)) {
    throw_errno(("cannot start " + arg_storage.front()).c_str(), child_error);
  }
  child.out_ = std::move(out_read);
  child.err_ = std::move(err_read);
  return child;
}

ChildProcess::ChildProcess(ChildProcess&& other) noexcept
    : pid_(std::exchange(other.pid_, -1)),
      pidfd_(std::move(other.pidfd_)),
      out_(std::move(other.out_)),
      err_(std::move(other.err_)) {}

ChildProcess& ChildProcess::operator=(ChildProcess&& other) noexcept {
  if (this != &other) {
    dispose();
    pid_ = std::exchange(other.pid_, -1);
    pidfd_ = std::move(other.pidfd_);
    out_ = std::move(other.out_);
    err_ = std::move(other.err_);
  }
  return *this;
}

ChildProcess::~ChildProcess() { dispose(); }

void ChildProcess::dispose() noexcept {
  if (pid_ <= 0) return;
  ::kill(-pid_, SIGKILL);
  ::kill(pid_, SIGKILL);
  int status = 0;
  while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
  }
  const std::lock_guard lock(registry().mutex);
  registry().owned.erase(pid_);
  pid_ = -1;
}

void ChildProcess::detach() {
  const std::lock_guard lock(registry().mutex);
  registry().owned.erase(pid_);
  pid_ = -1;
  pidfd_.reset();
}

bool ChildProcess::signal(int signo) const { return pid_ > 0 && ::kill(pid_, signo) == 0; }

bool ChildProcess::signal_group(int signo) const {
  return pid_ > 0 && ::kill(-pid_, signo) == 0;
}

std::optional<ExitInfo> ChildProcess::try_reap() {
  if (pid_ <= 0) return std::nullopt;
  siginfo_t info{};
  const auto id = static_cast<id_t>(pid_);
  if (::waitid(P_PID, id, &info, WEXITED | WNOHANG | WNOWAIT) != 0 || info.si_pid == 0) {
    return std::nullopt;
  }
  // The zombie still pins the pid, so the group id cannot have been reused.
  ::kill(-pid_, SIGKILL);
  const std::lock_guard lock(registry().mutex);
  if (::waitid(P_PID, id, &info, WEXITED | WNOHANG) != 0) return std::nullopt;
  registry().owned.erase(pid_);
  pid_ = -1;
  pidfd_.reset();
  if (info.si_code == CLD_EXITED) return ExitInfo{.code = info.si_status, .signal = 0};
  return ExitInfo{.code = 0, .signal = info.si_status};
}

std::optional<ExitInfo> ChildProcess::wait(Millis timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (pid_ > 0) {
    if (auto info = try_reap()) return info;
    const auto left =
        std::chrono::duration_cast<Millis>(deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0) return std::nullopt;
    pollfd waiter{.fd = pidfd_.get(), .events = POLLIN, .revents = 0};
    ::poll(&waiter, 1, static_cast<int>(left.count()) + 1);
  }
  return std::nullopt;
}

int reap_orphans() {
  int reaped = 0;
  const std::lock_guard lock(registry().mutex);
  while (true) {
    siginfo_t info{};
    if (::waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) != 0 || info.si_pid == 0) break;
    // An owned zombie hides the ones behind it until its owner reaps it, which
    // happens within one supervisor iteration.
    if (registry().owned.contains(info.si_pid)) break;
    if (::waitid(P_PID, static_cast<id_t>(info.si_pid), &info, WEXITED | WNOHANG) != 0) break;
    ++reaped;
  }
  return reaped;
}

}  // namespace ubos
