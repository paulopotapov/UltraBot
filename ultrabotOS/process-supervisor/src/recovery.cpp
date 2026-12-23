#include "ubos/recovery.hpp"

#include <algorithm>
#include <utility>

namespace ubos {

const char* to_string(ServiceState state) {
  switch (state) {
    case ServiceState::kStopped: return "STOPPED";
    case ServiceState::kWaiting: return "WAITING";
    case ServiceState::kStarting: return "STARTING";
    case ServiceState::kHealthy: return "HEALTHY";
    case ServiceState::kUnhealthy: return "UNHEALTHY";
    case ServiceState::kBackoff: return "BACKOFF";
    case ServiceState::kStopping: return "STOPPING";
    case ServiceState::kFailed: return "FAILED";
  }
  return "UNKNOWN";
}

namespace {
std::string describe(ExitInfo info) {
  return info.signal != 0 ? "killed by signal " + std::to_string(info.signal)
                          : "exited with code " + std::to_string(info.code);
}
}  // namespace

RecoveryMachine::RecoveryMachine(RecoveryPolicy policy, const Clock& clock,
                                 std::function<double()> jitter)
    : policy_(policy), clock_(&clock), jitter_(std::move(jitter)) {}

void RecoveryMachine::enter(ServiceState next, std::string detail) {
  state_ = next;
  detail_ = std::move(detail);
}

void RecoveryMachine::mark_down() {
  if (!down_since_) down_since_ = clock_->now();
}

void RecoveryMachine::reset_history() {
  recent_restarts_.clear();
  down_since_.reset();
  consecutive_failures_ = 0;
  announced_ = false;
}

Step RecoveryMachine::request_start() {
  Step step;
  switch (state_) {
    case ServiceState::kStopped:
    case ServiceState::kFailed:
      reset_history();
      enter(ServiceState::kWaiting, "waiting for dependencies");
      break;
    case ServiceState::kStopping:
      start_after_stop_ = true;
      break;
    default:
      break;
  }
  return step;
}

void RecoveryMachine::begin_stop(Step& step) {
  if (!process_) {
    enter(ServiceState::kStopped, "stopped");
    step.notices.push_back({.kind = NoticeKind::kStopped, .detail = "stopped"});
    return;
  }
  const bool already_killed = state_ == ServiceState::kUnhealthy;
  enter(ServiceState::kStopping, "stopping");
  stop_deadline_ = clock_->now() + policy_.stop_timeout;
  kill_sent_ = already_killed;
  if (!already_killed) step.actions.push_back(Action::kTerminate);
}

Step RecoveryMachine::request_stop() {
  Step step;
  start_after_stop_ = false;
  if (state_ == ServiceState::kStopped || state_ == ServiceState::kStopping) return step;
  begin_stop(step);
  return step;
}

Step RecoveryMachine::request_restart() {
  Step step;
  if (state_ == ServiceState::kStopping) {
    start_after_stop_ = true;
    return step;
  }
  if (process_) {
    begin_stop(step);
    start_after_stop_ = true;
    return step;
  }
  reset_history();
  enter(ServiceState::kWaiting, "waiting for dependencies");
  return step;
}

Step RecoveryMachine::dependencies_ready() {
  Step step;
  if (state_ != ServiceState::kWaiting) return step;
  enter(ServiceState::kStarting, "starting");
  process_ = true;
  probing_ = false;
  kill_sent_ = false;
  consecutive_failures_ = 0;
  started_at_ = clock_->now();
  next_probe_ = started_at_ + std::min(policy_.health_interval, Millis(100));
  step.actions.push_back(Action::kSpawn);
  return step;
}

Step RecoveryMachine::spawn_failed(const std::string& reason) {
  Step step = exited({.code = 127, .signal = 0});
  for (auto& notice : step.notices) {
    if (notice.kind == NoticeKind::kExited) notice.detail = reason;
  }
  return step;
}

Millis RecoveryMachine::backoff_delay(int attempt) {
  auto ceiling = policy_.backoff_initial;
  for (int i = 1; i < attempt && ceiling < policy_.backoff_max; ++i) ceiling *= 2;
  ceiling = std::min(ceiling, policy_.backoff_max);
  // Half fixed, half random: spreads restarts without ever retrying at once.
  const double factor = 0.5 + 0.5 * std::clamp(jitter_(), 0.0, 1.0);
  return Millis(static_cast<Millis::rep>(static_cast<double>(ceiling.count()) * factor));
}

void RecoveryMachine::schedule_restart(Step& step) {
  const auto now = clock_->now();
  while (!recent_restarts_.empty() && now - recent_restarts_.front() >= policy_.restart_window) {
    recent_restarts_.pop_front();
  }
  if (static_cast<int>(recent_restarts_.size()) >= policy_.max_restarts) {
    enter(ServiceState::kFailed,
          "restart budget exhausted: " + std::to_string(policy_.max_restarts) + " restarts in " +
              std::to_string(policy_.restart_window.count()) + " ms");
    step.notices.push_back({.kind = NoticeKind::kFailed,
                            .exit = last_exit_.value_or(ExitInfo{}),
                            .attempt = static_cast<int>(recent_restarts_.size()),
                            .detail = detail_});
    return;
  }
  recent_restarts_.push_back(now);
  ++restarts_;
  const int attempt = static_cast<int>(recent_restarts_.size());
  const auto delay = backoff_delay(attempt);
  resume_at_ = now + delay;
  enter(ServiceState::kBackoff, describe(last_exit_.value_or(ExitInfo{})));
  step.notices.push_back(
      {.kind = NoticeKind::kRestarting, .delay = delay, .attempt = attempt, .detail = detail_});
}

Step RecoveryMachine::exited(ExitInfo info) {
  Step step;
  if (!process_) return step;
  process_ = false;
  probing_ = false;
  last_exit_ = info;
  if (state_ == ServiceState::kStopping) {
    enter(ServiceState::kStopped, "stopped");
    step.notices.push_back(
        {.kind = NoticeKind::kStopped, .exit = info, .detail = describe(info)});
    if (std::exchange(start_after_stop_, false)) {
      reset_history();
      enter(ServiceState::kWaiting, "waiting for dependencies");
    }
    return step;
  }
  mark_down();
  step.notices.push_back({.kind = NoticeKind::kExited, .exit = info, .detail = describe(info)});
  schedule_restart(step);
  return step;
}

bool RecoveryMachine::probe_due() const {
  if (!process_ || probing_) return false;
  if (state_ != ServiceState::kStarting && state_ != ServiceState::kHealthy) return false;
  return clock_->now() >= next_probe_;
}

void RecoveryMachine::probe_started() {
  probing_ = true;
  // Within the start grace, poll faster so that recovery time is not dominated
  // by the probe interval. Failures do not count there.
  const auto now = clock_->now();
  const bool in_grace =
      state_ == ServiceState::kStarting && now - started_at_ < policy_.start_grace;
  next_probe_ = now + (in_grace ? std::min(policy_.health_interval, Millis(100))
                                : policy_.health_interval);
}

Step RecoveryMachine::probe_result(bool ok, const std::string& detail) {
  Step step;
  if (!probing_) return step;  // belongs to a process that is already gone
  probing_ = false;
  if (state_ != ServiceState::kStarting && state_ != ServiceState::kHealthy) return step;
  const auto now = clock_->now();
  if (ok) {
    consecutive_failures_ = 0;
    const bool was_starting = state_ == ServiceState::kStarting;
    enter(ServiceState::kHealthy, detail);
    if (was_starting) {
      if (down_since_) {
        step.notices.push_back(
            {.kind = NoticeKind::kRecovered,
             .down = std::chrono::duration_cast<Millis>(now - *down_since_),
             .attempt = static_cast<int>(recent_restarts_.size()),
             .detail = detail});
        down_since_.reset();
      } else if (!announced_) {
        step.notices.push_back({.kind = NoticeKind::kStarted,
                                .delay = std::chrono::duration_cast<Millis>(now - started_at_),
                                .detail = detail});
      }
      announced_ = true;
    }
    return step;
  }
  detail_ = detail;
  if (state_ == ServiceState::kStarting && now - started_at_ < policy_.start_grace) return step;
  if (++consecutive_failures_ < policy_.health_failures) return step;
  mark_down();
  enter(ServiceState::kUnhealthy, detail);
  step.notices.push_back(
      {.kind = NoticeKind::kUnhealthy, .attempt = consecutive_failures_, .detail = detail});
  step.actions.push_back(Action::kKill);
  return step;
}

Step RecoveryMachine::tick() {
  Step step;
  const auto now = clock_->now();
  if (state_ == ServiceState::kBackoff && now >= resume_at_) {
    enter(ServiceState::kWaiting, "waiting for dependencies");
  } else if (state_ == ServiceState::kStopping && !kill_sent_ && now >= stop_deadline_) {
    kill_sent_ = true;
    detail_ = "did not stop in time, killing";
    step.actions.push_back(Action::kKill);
  }
  return step;
}

std::optional<TimePoint> RecoveryMachine::next_deadline() const {
  switch (state_) {
    case ServiceState::kBackoff: return resume_at_;
    case ServiceState::kStopping:
      if (!kill_sent_) return stop_deadline_;
      return std::nullopt;
    case ServiceState::kStarting:
    case ServiceState::kHealthy:
      if (!probing_) return next_probe_;
      return std::nullopt;
    default: return std::nullopt;
  }
}

}  // namespace ubos
