#pragma once

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "ubos/child_process.hpp"
#include "ubos/recovery.hpp"
#include "ubos/service_log.hpp"
#include "ubos/service_spec.hpp"

namespace ubos {

struct ServiceSnapshot {
  std::string name;
  bool critical = false;
  ServiceState state = ServiceState::kStopped;
  pid_t pid = 0;  // 0 when no process exists
  int restarts = 0;
  std::int64_t since_ms = 0;
  std::optional<ExitInfo> last_exit;
  std::string detail;
};

struct SupervisorEvent {
  std::string kind;      // service.exited, service.recovered, ...
  std::string severity;  // info | warning | critical
  std::string service;
  std::string experiment_id;  // set while a noted fault is being recovered
  std::string message;
  std::int64_t at_ms = 0;
  std::map<std::string, std::string> attrs;
};

struct SupervisorOptions {
  std::filesystem::path run_dir;  // shared by the services, must exist
  std::filesystem::path log_dir;  // empty: no log files
  std::optional<RunIdentity> identity;
  ServiceLogLimits log_limits;
};

// Runs the services of one release. One thread owns all processes, pipes,
// probes and state machines; the public functions post work to it, so they may
// be called from any thread except from inside the event callback.
class Supervisor {
 public:
  using EventCallback = std::function<void(const SupervisorEvent&)>;

  // The callback runs on the supervisor thread and must not block for long.
  Supervisor(SupervisorOptions options, EventCallback on_event);
  ~Supervisor();  // kills everything that is still running
  Supervisor(const Supervisor&) = delete;
  Supervisor& operator=(const Supervisor&) = delete;

  // Replaces the service set. Throws std::logic_error while a process exists
  // and std::invalid_argument for an invalid dependency graph.
  void load(const std::vector<ServiceSpec>& services, const std::filesystem::path& release_dir,
            const std::map<std::string, std::string>& env);
  void start_all(const std::set<std::string>& except = {});
  // Stops dependents before their dependencies. After `timeout` everything left
  // is killed. Returns true when no kill was needed at the deadline.
  bool stop_all(Millis timeout);

  // These return false for an unknown service.
  bool start(const std::string& name);
  bool stop(const std::string& name);
  bool restart(const std::string& name);

  [[nodiscard]] std::vector<ServiceSnapshot> snapshot() const;
  [[nodiscard]] std::optional<ServiceSnapshot> service(const std::string& name) const;
  [[nodiscard]] std::optional<std::vector<std::string>> logs(const std::string& name,
                                                             std::size_t max_lines);
  [[nodiscard]] std::filesystem::path socket_path(const std::string& name) const;

  // Waits until `done` holds for the current snapshot; re-evaluated on every
  // change and at least every 50 ms.
  bool wait_until(const std::function<bool(const std::vector<ServiceSnapshot>&)>& done,
                  Millis timeout) const;

  // Sends `signo` to the main process as a deliberate fault, so that the
  // resulting events carry the experiment id and the detection time. Returns
  // the pid, or nothing when the service has no process. `on_sent` runs on the
  // supervisor thread before any consequence of the signal is handled.
  std::optional<pid_t> inject_signal(const std::string& name, int signo,
                                     const std::string& experiment_id,
                                     const std::function<void(pid_t)>& on_sent = nullptr);
  // Call when a fault ended without breaking the service (a hang shorter than
  // the watchdog limit), so that a later failure is not attributed to it.
  void forget_undetected_fault(const std::string& name, const std::string& experiment_id);
  // Signals the service only if its process is still `pid`.
  bool signal_if(const std::string& name, pid_t pid, int signo);

 private:
  struct Service;

  void run();
  void iterate(bool state_changed);
  int poll_timeout_ms() const;
  void apply(Service& service, const Step& step);
  void spawn(Service& service);
  void publish(Service& service, const Notice& notice);
  void begin_probe(Service& service);
  void read_probe(Service& service);
  void finish_probe(Service& service, bool ok, const std::string& detail);
  void drain(Service& service, bool until_empty);
  void advance_stop_all();
  void refresh_snapshot();
  Service* find(const std::string& name);
  void call(const std::function<void()>& work);
  void wake() const;

  SupervisorOptions options_;
  EventCallback on_event_;
  SteadyClock clock_;

  // Owned by the supervisor thread.
  std::vector<std::unique_ptr<Service>> services_;
  std::filesystem::path release_dir_;
  std::map<std::string, std::string> env_;
  std::map<std::string, int> restart_totals_;
  bool stopping_all_ = false;

  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  std::vector<std::function<void()>> inbox_;
  std::vector<ServiceSnapshot> snapshot_;
  bool quit_ = false;

  UniqueFd wake_fd_;
  std::thread thread_;
};

}  // namespace ubos
