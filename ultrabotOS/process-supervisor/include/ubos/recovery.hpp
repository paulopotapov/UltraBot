#pragma once

#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ubos/clock.hpp"

namespace ubos {

// Values match ultrabotos.v1.ServiceState so the agent can cast them.
enum class ServiceState {
  kStopped = 1,
  kWaiting = 2,
  kStarting = 3,
  kHealthy = 4,
  kUnhealthy = 5,
  kBackoff = 6,
  kStopping = 7,
  kFailed = 8,
};

const char* to_string(ServiceState state);

struct ExitInfo {
  int code = 0;    // valid when signal == 0
  int signal = 0;
};

struct RecoveryPolicy {
  Millis health_interval{500};
  Millis health_timeout{1000};
  int health_failures = 3;
  Millis start_grace{5000};
  int max_restarts = 5;
  Millis restart_window{60000};
  Millis backoff_initial{250};
  Millis backoff_max{8000};
  Millis stop_timeout{3000};
};

enum class Action { kSpawn, kTerminate, kKill };

enum class NoticeKind {
  kStarted,     // first time HEALTHY after a requested start
  kExited,      // exited without being asked to
  kUnhealthy,   // watchdog gave up on a live process
  kRestarting,  // restart scheduled after `delay`
  kRecovered,   // HEALTHY again after a failure; `down` is the outage
  kFailed,      // restart budget exhausted
  kStopped,     // requested stop completed
};

struct Notice {
  NoticeKind kind{};
  ExitInfo exit{};
  Millis delay{0};
  Millis down{0};
  int attempt = 0;
  std::string detail;
};

struct Step {
  std::vector<Action> actions;
  std::vector<Notice> notices;
};

// The recovery policy of one service as a pure state machine: no processes, no
// threads, no real time. The supervisor feeds it observations and performs the
// actions it returns.
//
//   STOPPED -> WAITING -> STARTING -> HEALTHY
//                 ^          |  \        |
//                 |          |   \----> UNHEALTHY (SIGKILL) --+
//                 +-- BACKOFF <--- exit ----------------------+
//                        \-- budget exhausted --> FAILED
//   any running state -- stop --> STOPPING (SIGTERM, later SIGKILL) --> STOPPED
class RecoveryMachine {
 public:
  // `jitter` returns a value in [0, 1).
  RecoveryMachine(RecoveryPolicy policy, const Clock& clock, std::function<double()> jitter);

  Step request_start();
  Step request_stop();
  Step request_restart();
  Step dependencies_ready();
  Step spawn_failed(const std::string& reason);
  Step exited(ExitInfo info);
  Step probe_result(bool ok, const std::string& detail);
  Step tick();

  [[nodiscard]] bool probe_due() const;
  void probe_started();

  [[nodiscard]] ServiceState state() const { return state_; }
  [[nodiscard]] bool has_process() const { return process_; }
  [[nodiscard]] int restarts() const { return restarts_; }
  [[nodiscard]] const std::string& detail() const { return detail_; }
  [[nodiscard]] std::optional<ExitInfo> last_exit() const { return last_exit_; }
  [[nodiscard]] std::optional<TimePoint> down_since() const { return down_since_; }
  // Earliest moment at which tick() or a probe has something to do.
  [[nodiscard]] std::optional<TimePoint> next_deadline() const;
  void carry_restarts(int restarts) { restarts_ = restarts; }

 private:
  void enter(ServiceState next, std::string detail);
  void schedule_restart(Step& step);
  void begin_stop(Step& step);
  void mark_down();
  void reset_history();
  Millis backoff_delay(int attempt);

  RecoveryPolicy policy_;
  const Clock* clock_;
  std::function<double()> jitter_;

  ServiceState state_ = ServiceState::kStopped;
  std::string detail_;
  bool process_ = false;
  bool start_after_stop_ = false;
  bool kill_sent_ = false;
  bool probing_ = false;
  bool announced_ = false;
  int consecutive_failures_ = 0;
  int restarts_ = 0;
  std::optional<ExitInfo> last_exit_;
  std::optional<TimePoint> down_since_;
  std::deque<TimePoint> recent_restarts_;
  TimePoint started_at_{};
  TimePoint next_probe_{};
  TimePoint resume_at_{};
  TimePoint stop_deadline_{};
};

}  // namespace ubos
