#include "ubos/supervisor.hpp"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <future>
#include <random>
#include <stdexcept>
#include <utility>

#include "ubos/text.hpp"
#include "ubos/unix_socket.hpp"

namespace ubos {
namespace {

double random_unit() {
  thread_local std::mt19937_64 engine{std::random_device{}()};
  return std::uniform_real_distribution<double>(0.0, 1.0)(engine);
}

std::int64_t millis_between(TimePoint from, TimePoint to) {
  return std::chrono::duration_cast<Millis>(to - from).count();
}

}  // namespace

struct Supervisor::Service {
  Service(ServiceSpec s, const Clock& clock, ServiceLog l)
      : spec(std::move(s)), machine(spec.policy, clock, random_unit), log(std::move(l)) {}

  struct Probe {
    UniqueFd fd;
    TimePoint deadline;
    std::string answer;
  };
  struct Fault {
    std::string experiment_id;
    TimePoint at;
    std::optional<TimePoint> detected;
  };

  ServiceSpec spec;
  RecoveryMachine machine;
  ServiceLog log;
  std::optional<ChildProcess> process;
  std::optional<Probe> probe;
  std::optional<Fault> fault;
  ServiceState seen_state = ServiceState::kStopped;
  std::int64_t since_ms = wall_ms();
  pid_t last_pid = 0;
};

Supervisor::Supervisor(SupervisorOptions options, EventCallback on_event)
    : options_(std::move(options)),
      on_event_(std::move(on_event)),
      wake_fd_(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
  if (!wake_fd_) throw std::runtime_error("eventfd failed");
  thread_ = std::thread([this] { run(); });
}

Supervisor::~Supervisor() {
  {
    const std::lock_guard lock(mutex_);
    quit_ = true;
  }
  wake();
  thread_.join();
}

void Supervisor::wake() const {
  const std::uint64_t one = 1;
  [[maybe_unused]] const auto n = ::write(wake_fd_.get(), &one, sizeof one);
}

void Supervisor::call(const std::function<void()>& work) {
  std::promise<void> done;
  auto finished = done.get_future();
  {
    const std::lock_guard lock(mutex_);
    if (quit_) throw std::logic_error("supervisor is shutting down");
    inbox_.push_back([&] {
      try {
        work();
        refresh_snapshot();
        done.set_value();
      } catch (...) {
        done.set_exception(std::current_exception());
      }
    });
  }
  wake();
  finished.get();
}

Supervisor::Service* Supervisor::find(const std::string& name) {
  const auto it = std::find_if(services_.begin(), services_.end(),
                               [&](const auto& s) { return s->spec.name == name; });
  return it == services_.end() ? nullptr : it->get();
}

std::filesystem::path Supervisor::socket_path(const std::string& name) const {
  return options_.run_dir / (name + ".sock");
}

void Supervisor::load(const std::vector<ServiceSpec>& services,
                      const std::filesystem::path& release_dir,
                      const std::map<std::string, std::string>& env) {
  auto ordered = dependency_order(services);
  call([&] {
    for (const auto& service : services_) {
      if (service->process) throw std::logic_error("cannot load while services are running");
    }
    for (const auto& service : services_) {
      restart_totals_[service->spec.name] = service->machine.restarts();
    }
    services_.clear();
    stopping_all_ = false;
    release_dir_ = release_dir;
    env_ = env;
    for (auto& spec : ordered) {
      const auto file = options_.log_dir.empty() ? std::filesystem::path()
                                                 : options_.log_dir / (spec.name + ".log");
      auto service = std::make_unique<Service>(std::move(spec), clock_,
                                               ServiceLog(file, options_.log_limits));
      const auto total = restart_totals_.find(service->spec.name);
      if (total != restart_totals_.end()) service->machine.carry_restarts(total->second);
      services_.push_back(std::move(service));
    }
  });
}

void Supervisor::start_all(const std::set<std::string>& except) {
  call([&] {
    stopping_all_ = false;
    for (auto& service : services_) {
      if (!except.contains(service->spec.name)) apply(*service, service->machine.request_start());
    }
  });
}

bool Supervisor::stop_all(Millis timeout) {
  const auto all_down = [](const std::vector<ServiceSnapshot>& services) {
    return std::all_of(services.begin(), services.end(),
                       [](const auto& s) { return s.state == ServiceState::kStopped; });
  };
  call([&] {
    stopping_all_ = true;
    advance_stop_all();
  });
  if (wait_until(all_down, timeout)) return true;
  call([&] {
    for (auto& service : services_) {
      apply(*service, service->machine.request_stop());
      if (service->process) service->process->signal_group(SIGKILL);
    }
  });
  wait_until(all_down, Millis(5000));
  return false;
}

bool Supervisor::start(const std::string& name) {
  bool found = false;
  call([&] {
    if (auto* service = find(name)) {
      found = true;
      apply(*service, service->machine.request_start());
    }
  });
  return found;
}

bool Supervisor::stop(const std::string& name) {
  bool found = false;
  call([&] {
    if (auto* service = find(name)) {
      found = true;
      apply(*service, service->machine.request_stop());
    }
  });
  return found;
}

bool Supervisor::restart(const std::string& name) {
  bool found = false;
  call([&] {
    if (auto* service = find(name)) {
      found = true;
      // Without a process no exit ends the fault, and the operator's new process
      // has nothing to do with it.
      if (!service->process) service->fault.reset();
      apply(*service, service->machine.request_restart());
    }
  });
  return found;
}

std::vector<ServiceSnapshot> Supervisor::snapshot() const {
  const std::lock_guard lock(mutex_);
  return snapshot_;
}

std::optional<ServiceSnapshot> Supervisor::service(const std::string& name) const {
  const std::lock_guard lock(mutex_);
  for (const auto& entry : snapshot_) {
    if (entry.name == name) return entry;
  }
  return std::nullopt;
}

std::optional<std::vector<std::string>> Supervisor::logs(const std::string& name,
                                                         std::size_t max_lines) {
  std::optional<std::vector<std::string>> lines;
  call([&] {
    if (const auto* service = find(name)) lines = service->log.tail(max_lines);
  });
  return lines;
}

bool Supervisor::wait_until(
    const std::function<bool(const std::vector<ServiceSnapshot>&)>& done, Millis timeout) const {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  std::unique_lock lock(mutex_);
  while (!done(snapshot_)) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return false;
    changed_.wait_until(lock, std::min(deadline, now + Millis(50)));
  }
  return true;
}

std::optional<pid_t> Supervisor::inject_signal(const std::string& name, int signo,
                                               const std::string& experiment_id,
                                               const std::function<void(pid_t)>& on_sent) {
  std::optional<pid_t> pid;
  call([&] {
    auto* service = find(name);
    if (service == nullptr || !service->process) return;
    service->fault = Service::Fault{experiment_id, clock_.now(), std::nullopt};
    if (service->process->signal(signo)) {
      pid = service->process->pid();
      if (on_sent) on_sent(*pid);
    } else {
      service->fault.reset();
    }
  });
  return pid;
}

bool Supervisor::signal_if(const std::string& name, pid_t pid, int signo) {
  bool sent = false;
  call([&] {
    const auto* service = find(name);
    if (service != nullptr && service->process && service->process->pid() == pid) {
      sent = service->process->signal(signo);
    }
  });
  return sent;
}

void Supervisor::forget_undetected_fault(const std::string& name,
                                         const std::string& experiment_id) {
  call([&] {
    auto* service = find(name);
    if (service != nullptr && service->fault && !service->fault->detected &&
        service->fault->experiment_id == experiment_id) {
      service->fault.reset();
    }
  });
}

void Supervisor::run() {
  while (true) {
    std::vector<std::function<void()>> work;
    {
      const std::lock_guard lock(mutex_);
      if (quit_ && inbox_.empty()) break;
      work.swap(inbox_);
    }
    for (const auto& item : work) item();
    iterate(!work.empty());
    refresh_snapshot();
  }
  services_.clear();  // ~ChildProcess kills and reaps
}

int Supervisor::poll_timeout_ms() const {
  auto next = clock_.now() + Millis(1000);
  for (const auto& service : services_) {
    if (const auto deadline = service->machine.next_deadline()) next = std::min(next, *deadline);
    if (service->probe) next = std::min(next, service->probe->deadline);
  }
  const auto left = millis_between(clock_.now(), next);
  return static_cast<int>(std::max<std::int64_t>(0, left + 1));
}

void Supervisor::iterate(bool state_changed) {
  std::vector<pollfd> fds;
  const auto watch = [&](int fd) {
    if (fd >= 0) fds.push_back({.fd = fd, .events = POLLIN, .revents = 0});
  };
  watch(wake_fd_.get());
  for (const auto& service : services_) {
    if (service->process) {
      watch(service->process->pidfd());
      watch(service->process->out().get());
      watch(service->process->err().get());
    }
    if (service->probe) watch(service->probe->fd.get());
  }
  // A request may have made a service ready to start: that has no deadline and
  // no descriptor, so waiting here would only delay it.
  ::poll(fds.data(), fds.size(), state_changed ? 0 : poll_timeout_ms());
  std::uint64_t ignored = 0;
  [[maybe_unused]] const auto n = ::read(wake_fd_.get(), &ignored, sizeof ignored);

  for (auto& entry : services_) {
    auto& service = *entry;
    if (service.process) {
      drain(service, false);
      if (const auto exit = service.process->try_reap()) {
        drain(service, true);
        service.log.flush(wall_ms());
        service.process.reset();
        service.probe.reset();
        apply(service, service.machine.exited(*exit));
      }
    }
    if (service.probe) read_probe(service);
    apply(service, service.machine.tick());
    if (service.machine.state() == ServiceState::kWaiting) {
      const bool ready = std::all_of(
          service.spec.depends_on.begin(), service.spec.depends_on.end(), [&](const auto& name) {
            const auto* dependency = find(name);
            return dependency != nullptr &&
                   dependency->machine.state() == ServiceState::kHealthy;
          });
      if (ready && !stopping_all_) apply(service, service.machine.dependencies_ready());
    }
    if (service.machine.probe_due()) begin_probe(service);
  }
  if (stopping_all_) advance_stop_all();
  reap_orphans();
}

void Supervisor::advance_stop_all() {
  const auto down = [](const Service& s) { return s.machine.state() == ServiceState::kStopped; };
  if (std::all_of(services_.begin(), services_.end(), [&](const auto& s) { return down(*s); })) {
    stopping_all_ = false;
    return;
  }
  for (auto it = services_.rbegin(); it != services_.rend(); ++it) {
    auto& service = **it;
    const bool blocked = std::any_of(services_.begin(), services_.end(), [&](const auto& other) {
      const auto& deps = other->spec.depends_on;
      return !down(*other) &&
             std::find(deps.begin(), deps.end(), service.spec.name) != deps.end();
    });
    if (!blocked) apply(service, service.machine.request_stop());
  }
}

void Supervisor::apply(Service& service, const Step& step) {
  for (const auto& notice : step.notices) publish(service, notice);
  for (const auto action : step.actions) {
    switch (action) {
      case Action::kSpawn: spawn(service); break;
      case Action::kTerminate:
        if (service.process) service.process->signal_group(SIGTERM);
        break;
      case Action::kKill:
        if (service.process) service.process->signal_group(SIGKILL);
        break;
    }
  }
}

void Supervisor::spawn(Service& service) {
  const auto socket = socket_path(service.spec.name);
  std::error_code ignored;
  std::filesystem::remove(socket, ignored);
  SpawnRequest request{
      .executable = release_dir_ / service.spec.exec,
      .args = service.spec.args,
      .env = env_,
      .working_dir = release_dir_,
      .identity = options_.identity,
      .memory_limit_bytes = service.spec.memory_limit_bytes,
      .max_open_files = service.spec.max_open_files,
      .oom_score_adj = std::nullopt,
  };
  request.env["UBOS_SERVICE"] = service.spec.name;
  request.env["UBOS_RUN_DIR"] = options_.run_dir.string();
  request.env["UBOS_HEALTH_SOCK"] = socket.string();
  service.probe.reset();
  try {
    service.process.emplace(ChildProcess::spawn(request));
    service.last_pid = service.process->pid();
  } catch (const std::exception& error) {
    service.last_pid = 0;
    apply(service, service.machine.spawn_failed(error.what()));
  }
}

void Supervisor::drain(Service& service, bool until_empty) {
  std::array<char, 16384> buffer;
  const auto read_stream = [&](UniqueFd& fd, ServiceLog::Stream stream) {
    // Bounded per iteration: a flooding service is slowed down by its full
    // pipe instead of starving the others.
    for (int round = 0; fd && (until_empty ? round < 64 : round < 4); ++round) {
      const auto n = ::read(fd.get(), buffer.data(), buffer.size());
      if (n > 0) {
        service.log.append(stream, {buffer.data(), static_cast<std::size_t>(n)}, wall_ms());
        continue;
      }
      if (n == 0) fd.reset();
      if (n < 0 && errno == EINTR) continue;
      break;
    }
  };
  read_stream(service.process->out(), ServiceLog::kOut);
  read_stream(service.process->err(), ServiceLog::kErr);
}

void Supervisor::begin_probe(Service& service) {
  service.machine.probe_started();
  UniqueFd fd = connect_unix(socket_path(service.spec.name));
  if (!fd) {
    finish_probe(service, false, "health socket not reachable");
    return;
  }
  constexpr std::string_view kRequest = "HEALTH\n";
  if (::send(fd.get(), kRequest.data(), kRequest.size(), MSG_NOSIGNAL) !=
      static_cast<ssize_t>(kRequest.size())) {
    finish_probe(service, false, "health request could not be sent");
    return;
  }
  service.probe = Service::Probe{std::move(fd), clock_.now() + service.spec.policy.health_timeout,
                                 std::string()};
}

void Supervisor::read_probe(Service& service) {
  auto& probe = *service.probe;
  std::array<char, 512> buffer;
  bool closed = false;
  while (true) {
    const auto n = ::recv(probe.fd.get(), buffer.data(), buffer.size(), 0);
    if (n > 0) {
      probe.answer.append(buffer.data(), static_cast<std::size_t>(n));
      if (probe.answer.size() > 1024 || probe.answer.find('\n') != std::string::npos) break;
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    closed = n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK);
    break;
  }
  const auto end = probe.answer.find('\n');
  if (end != std::string::npos || closed || probe.answer.size() > 1024) {
    const std::string line = clean_text(std::string_view(probe.answer).substr(0, end), 256);
    const bool ok = line == "OK" || line.starts_with("OK ");
    finish_probe(service, ok,
                 ok ? line.substr(std::min<std::size_t>(3, line.size()))
                    : (line.empty() ? "health check returned no answer" : line));
  } else if (clock_.now() >= probe.deadline) {
    finish_probe(service, false, "health check timed out");
  }
}

void Supervisor::finish_probe(Service& service, bool ok, const std::string& detail) {
  service.probe.reset();
  apply(service, service.machine.probe_result(ok, detail));
}

void Supervisor::publish(Service& service, const Notice& notice) {
  SupervisorEvent event;
  event.service = service.spec.name;
  event.at_ms = wall_ms();
  event.message = notice.detail;
  const auto detected = [&] {
    if (service.fault && !service.fault->detected) service.fault->detected = clock_.now();
  };
  bool fault_over = false;
  switch (notice.kind) {
    case NoticeKind::kStarted:
      event.kind = "service.started";
      event.severity = "info";
      event.attrs["start_ms"] = std::to_string(notice.delay.count());
      event.attrs["pid"] = std::to_string(service.last_pid);
      break;
    case NoticeKind::kExited:
      detected();
      event.kind = "service.exited";
      event.severity = "warning";
      event.attrs["exit_code"] = std::to_string(notice.exit.code);
      event.attrs["exit_signal"] = std::to_string(notice.exit.signal);
      event.attrs["pid"] = std::to_string(service.last_pid);
      break;
    case NoticeKind::kUnhealthy:
      detected();
      event.kind = "service.unhealthy";
      event.severity = "warning";
      event.attrs["failures"] = std::to_string(notice.attempt);
      event.attrs["pid"] = std::to_string(service.last_pid);
      break;
    case NoticeKind::kRestarting:
      event.kind = "service.restarting";
      event.severity = "warning";
      event.attrs["delay_ms"] = std::to_string(notice.delay.count());
      event.attrs["attempt"] = std::to_string(notice.attempt);
      break;
    case NoticeKind::kRecovered:
      event.kind = "service.recovered";
      event.severity = "info";
      event.attrs["down_ms"] = std::to_string(notice.down.count());
      event.attrs["pid"] = std::to_string(service.last_pid);
      fault_over = true;
      break;
    case NoticeKind::kFailed:
      event.kind = "service.failed";
      event.severity = "critical";
      event.attrs["restarts"] = std::to_string(notice.attempt);
      fault_over = true;
      break;
    case NoticeKind::kStopped:
      event.kind = "service.stopped";
      event.severity = "info";
      event.attrs["exit_code"] = std::to_string(notice.exit.code);
      event.attrs["exit_signal"] = std::to_string(notice.exit.signal);
      fault_over = true;
      break;
  }
  if (service.fault) {
    const auto& fault = *service.fault;
    event.experiment_id = fault.experiment_id;
    if (fault.detected) {
      event.attrs["detect_ms"] = std::to_string(millis_between(fault.at, *fault.detected));
    }
    if (fault_over) service.fault.reset();
  }
  if (on_event_) on_event_(event);
}

void Supervisor::refresh_snapshot() {
  std::vector<ServiceSnapshot> next;
  next.reserve(services_.size());
  for (const auto& entry : services_) {
    auto& service = *entry;
    const auto state = service.machine.state();
    if (state != service.seen_state) {
      service.seen_state = state;
      service.since_ms = wall_ms();
    }
    next.push_back({.name = service.spec.name,
                    .critical = service.spec.critical,
                    .state = state,
                    .pid = service.process ? service.process->pid() : 0,
                    .restarts = service.machine.restarts(),
                    .since_ms = service.since_ms,
                    .last_exit = service.machine.last_exit(),
                    .detail = service.machine.detail()});
  }
  {
    const std::lock_guard lock(mutex_);
    snapshot_ = std::move(next);
  }
  changed_.notify_all();
}

}  // namespace ubos
