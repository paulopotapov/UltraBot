#include "faults.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <csignal>

#include "crypto.hpp"
#include "json_log.hpp"
#include "manifest.hpp"
#include "sensor_monitor.hpp"
#include "ubos/unix_socket.hpp"

namespace ubos {
namespace {

constexpr const char* kActiveKey = "active_fault";

bool is_process_fault(pb::InjectFault::Kind kind) {
  return kind == pb::InjectFault::PROCESS_KILL || kind == pb::InjectFault::PROCESS_HANG;
}
bool is_network_fault(pb::InjectFault::Kind kind) {
  return kind == pb::InjectFault::NETWORK_LOSS || kind == pb::InjectFault::NETWORK_DELAY;
}

}  // namespace

const char* fault_name(pb::InjectFault::Kind kind) {
  switch (kind) {
    case pb::InjectFault::PROCESS_KILL: return "process_kill";
    case pb::InjectFault::PROCESS_HANG: return "process_hang";
    case pb::InjectFault::NETWORK_LOSS: return "network_loss";
    case pb::InjectFault::NETWORK_DELAY: return "network_delay";
    case pb::InjectFault::CPU_STRESS: return "cpu_stress";
    case pb::InjectFault::MEMORY_PRESSURE: return "memory_pressure";
    case pb::InjectFault::SENSOR_DISCONNECT: return "sensor_disconnect";
    default: return "unspecified";
  }
}

std::string invalid_fault(const pb::InjectFault& request) {
  if (request.experiment_id().empty() || request.experiment_id().size() > 64) {
    return "experiment id is missing or too long";
  }
  if (request.duration_ms() < 1 || request.duration_ms() > 120000) {
    return "duration must be 1 to 120000 ms";
  }
  const auto magnitude = request.magnitude();
  switch (request.kind()) {
    case pb::InjectFault::PROCESS_KILL:
    case pb::InjectFault::PROCESS_HANG:
      return valid_service_name(request.service()) ? "" : "a service name is required";
    case pb::InjectFault::NETWORK_LOSS:
      return magnitude <= 100 ? "" : "loss must be at most 100 percent";
    case pb::InjectFault::NETWORK_DELAY:
      return magnitude >= 1 && magnitude <= 5000 ? "" : "delay must be 1 to 5000 ms";
    case pb::InjectFault::CPU_STRESS:
      return magnitude >= 1 && magnitude <= 200 ? "" : "cpu load must be 1 to 200 percent";
    case pb::InjectFault::MEMORY_PRESSURE:
      return magnitude >= 1 && magnitude <= 256 ? "" : "memory must be 1 to 256 MiB";
    case pb::InjectFault::SENSOR_DISCONNECT: return "";
    default: return "unknown fault kind";
  }
}

FaultManager::FaultManager(FaultOptions options, Supervisor& supervisor, Store& store,
                           EventSink on_event)
    : options_(std::move(options)),
      supervisor_(supervisor),
      store_(store),
      on_event_(std::move(on_event)),
      thread_([this] { run(); }) {}

FaultManager::~FaultManager() {
  {
    const std::lock_guard lock(mutex_);
    quit_ = true;
    try {
      if (active_) end_locked("agent stopped");
    } catch (const std::exception& error) {
      log::error("fault", "could not end the fault cleanly", {{"error", error.what()}});
    }
  }
  wake_.notify_all();
  thread_.join();
}

std::optional<pb::InjectFault> FaultManager::active() const {
  const std::lock_guard lock(mutex_);
  if (!active_) return std::nullopt;
  return active_->request;
}

void FaultManager::emit(const pb::InjectFault& request, bool injected, std::int64_t at_ms,
                        const std::string& message) {
  pb::DeviceEvent event;
  event.set_kind(injected ? "fault.injected" : "fault.cleared");
  event.set_severity(injected ? "warning" : "info");
  event.set_at_ms(at_ms);
  event.set_service(request.service());
  event.set_experiment_id(request.experiment_id());
  event.set_message(message);
  auto& attrs = *event.mutable_attrs();
  attrs["kind"] = fault_name(request.kind());
  attrs["at_ms"] = std::to_string(at_ms);
  attrs["duration_ms"] = std::to_string(request.duration_ms());
  attrs["magnitude"] = std::to_string(request.magnitude());
  on_event_(std::move(event));
}

void FaultManager::clear_leftovers() {
  if (!options_.is_virtual) return;
  const std::lock_guard lock(mutex_);
  // Services and stress processes die with the agent. Only the network fault
  // outlives it, until its own deadline.
  try {
    auto helper = ChildProcess::spawn({.executable = options_.netfault,
                                       .args = {"clear", "--interface", options_.interface},
                                       .env = {},
                                       .identity = std::nullopt,
                                       .capture_output = false,
                                       .oom_score_adj = std::nullopt});
    const auto exit = helper.wait(Millis(3000));
    if (!exit || exit->code != 0 || exit->signal != 0) {
      log::warn("fault", "could not check for leftover network faults");
    }
  } catch (const std::exception& error) {
    log::warn("fault", "network fault helper is not usable", {{"error", error.what()}});
  }
  if (const auto stored = store_.get(kActiveKey)) {
    pb::InjectFault request;
    if (const auto raw = base64_decode(*stored); raw && request.ParseFromString(*raw)) {
      emit(request, false, wall_ms(), "cleared at agent start");
    }
    store_.erase(kActiveKey);
  }
}

std::string FaultManager::start_network_helper(Active& fault) {
  const auto& request = fault.request;
  const bool loss = request.kind() == pb::InjectFault::NETWORK_LOSS;
  // No magnitude means complete loss.
  const auto magnitude = loss && request.magnitude() == 0 ? 100U : request.magnitude();
  fault.helper.emplace(ChildProcess::spawn(
      {.executable = options_.netfault,
       .args = {"apply", "--interface", options_.interface, loss ? "--loss-percent" : "--delay-ms",
                std::to_string(magnitude), "--duration-ms", std::to_string(request.duration_ms())},
       .env = {},
       .identity = std::nullopt,
       .die_with_parent = false,  // it must outlive a crashed agent to clean up
       .oom_score_adj = std::nullopt}));
  // The helper prints one line as soon as the fault is active.
  std::string output;
  const auto deadline = std::chrono::steady_clock::now() + Millis(3000);
  while (std::chrono::steady_clock::now() < deadline) {
    pollfd waiter{.fd = fault.helper->out().get(), .events = POLLIN, .revents = 0};
    if (::poll(&waiter, 1, 100) <= 0) continue;
    std::array<char, 256> buffer;
    const auto n = ::read(waiter.fd, buffer.data(), buffer.size());
    if (n <= 0) break;
    output.append(buffer.data(), static_cast<std::size_t>(n));
    if (output.starts_with("applied\n")) return "";
  }
  std::array<char, 256> buffer;
  const auto n = ::read(fault.helper->err().get(), buffer.data(), buffer.size());
  std::string reason(buffer.data(), n > 0 ? static_cast<std::size_t>(n) : 0);
  while (!reason.empty() && reason.back() == '\n') reason.pop_back();
  fault.helper->signal(SIGTERM);
  fault.helper->wait(Millis(1000));
  return reason.empty() ? "network fault helper did not start" : reason;
}

FaultOutcome FaultManager::inject(const pb::InjectFault& request) {
  if (!options_.is_virtual) {
    return {pb::COMMAND_REJECTED, "fault injection is only allowed on virtual devices"};
  }
  if (const auto reason = invalid_fault(request); !reason.empty()) {
    return {pb::COMMAND_REJECTED, reason};
  }
  FaultOutcome outcome;
  {
    const std::lock_guard lock(mutex_);
    if (quit_) return {pb::COMMAND_FAILED, "agent is shutting down"};
    if (active_) {
      return {pb::COMMAND_REJECTED,
              "fault of experiment " + active_->request.experiment_id() + " is still active"};
    }
    // Recorded first: a crash right after the injection must not leave a fault
    // that nobody reports as cleared.
    store_.set(kActiveKey, base64_encode(request.SerializeAsString()));
    try {
      outcome = start_locked(request, wall_ms());
    } catch (const std::exception& error) {
      outcome = {pb::COMMAND_FAILED, error.what()};
    }
    if (outcome.state != pb::COMMAND_SUCCEEDED) {
      active_.reset();
      store_.erase(kActiveKey);
    }
  }
  wake_.notify_all();
  return outcome;
}

FaultOutcome FaultManager::start_locked(const pb::InjectFault& request, std::int64_t at_ms) {
  const auto announce = [&](const std::string& message) { emit(request, true, at_ms, message); };
  Active fault;
  fault.request = request;
  fault.ends_at = std::chrono::steady_clock::now() + Millis(request.duration_ms());

  if (is_process_fault(request.kind())) {
    if (!supervisor_.service(request.service())) {
      return {pb::COMMAND_REJECTED, "unknown service " + request.service()};
    }
    const bool hang = request.kind() == pb::InjectFault::PROCESS_HANG;
    // Announced on the supervisor thread, so that the event is ordered before
    // the failure it causes.
    const auto pid = supervisor_.inject_signal(
        request.service(), hang ? SIGSTOP : SIGKILL, request.experiment_id(), [&](pid_t target) {
          announce(std::string(hang ? "SIGSTOP" : "SIGKILL") + " sent to pid " +
                   std::to_string(target));
        });
    if (!pid) return {pb::COMMAND_FAILED, "service " + request.service() + " is not running"};
    if (!hang) {
      emit(request, false, wall_ms(), "a kill has no duration");
      store_.erase(kActiveKey);
      return {pb::COMMAND_SUCCEEDED, "killed pid " + std::to_string(*pid)};
    }
    fault.pid = *pid;
    active_ = std::move(fault);
    return {pb::COMMAND_SUCCEEDED, "stopped pid " + std::to_string(*pid)};
  }
  if (is_network_fault(request.kind())) {
    if (const auto error = start_network_helper(fault); !error.empty()) {
      return {pb::COMMAND_FAILED, error};
    }
    announce("network fault applied to " + options_.interface);
    active_ = std::move(fault);
    return {pb::COMMAND_SUCCEEDED, "network fault is active"};
  }
  if (request.kind() == pb::InjectFault::SENSOR_DISCONNECT) {
    const auto service = supervisor_.service(kSensorService);
    if (!service || service->state != ServiceState::kHealthy) {
      return {pb::COMMAND_FAILED, "sensor-sim is not running"};
    }
    const auto answer =
        unix_request(supervisor_.socket_path(kSensorService),
                     "DISCONNECT " + std::to_string(request.duration_ms()), Millis(1000));
    if (!answer || !answer->starts_with("OK")) {
      return {pb::COMMAND_FAILED, "sensor-sim refused: " + answer.value_or("no answer")};
    }
    announce("simulated sensors disconnected");
    active_ = std::move(fault);
    return {pb::COMMAND_SUCCEEDED, "simulated sensors disconnected"};
  }
  const bool cpu = request.kind() == pb::InjectFault::CPU_STRESS;
  fault.helper.emplace(ChildProcess::spawn(
      {.executable = options_.stress,
       .args = {cpu ? "cpu" : "memory", cpu ? "--percent" : "--mib",
                std::to_string(request.magnitude()), "--duration-ms",
                std::to_string(request.duration_ms())},
       .env = {},
       .identity = options_.identity,
       .capture_output = false,
       .oom_score_adj = 1000}));  // out of memory must hit this process first
  announce(std::string(cpu ? "cpu" : "memory") + " stress started as pid " +
           std::to_string(fault.helper->pid()));
  active_ = std::move(fault);
  return {pb::COMMAND_SUCCEEDED, "stress is running"};
}

void FaultManager::end_locked(const std::string& reason) {
  auto& fault = *active_;
  const auto kind = fault.request.kind();
  std::string message = reason;
  if (kind == pb::InjectFault::PROCESS_HANG) {
    if (supervisor_.signal_if(fault.request.service(), fault.pid, SIGCONT)) {
      message += "; process continued";
    }
    supervisor_.forget_undetected_fault(fault.request.service(), fault.request.experiment_id());
  } else if (kind == pb::InjectFault::SENSOR_DISCONNECT) {
    // Harmless when the time is already over; needed after a cancel.
    unix_request(supervisor_.socket_path(kSensorService), "DISCONNECT 0", Millis(300));
  } else if (fault.helper) {
    // ubos-netfault removes its rule on SIGTERM.
    if (fault.helper->signal(SIGTERM) && !fault.helper->wait(Millis(2000))) {
      message += "; helper had to be killed";
    }
    fault.helper.reset();
    if (is_network_fault(kind)) {
      auto clear = ChildProcess::spawn({.executable = options_.netfault,
                                        .args = {"clear", "--interface", options_.interface},
                                        .env = {},
                                        .identity = std::nullopt,
                                        .capture_output = false,
                                        .oom_score_adj = std::nullopt});
      clear.wait(Millis(2000));
    }
  }
  const auto request = fault.request;
  active_.reset();
  store_.erase(kActiveKey);
  emit(request, false, wall_ms(), message);
}

FaultOutcome FaultManager::cancel(const std::string& experiment_id) {
  const std::lock_guard lock(mutex_);
  if (!active_ || active_->request.experiment_id() != experiment_id) {
    return {pb::COMMAND_SUCCEEDED, "no such fault is active"};
  }
  end_locked("cancelled");
  return {pb::COMMAND_SUCCEEDED, "fault ended"};
}

void FaultManager::run() {
  std::unique_lock lock(mutex_);
  while (!quit_) {
    if (!active_) {
      wake_.wait(lock);
      continue;
    }
    std::string reason;
    if (std::chrono::steady_clock::now() >= active_->ends_at) {
      reason = "duration is over";
    } else if (active_->pid != 0) {
      const auto service = supervisor_.service(active_->request.service());
      if (!service || service->pid != active_->pid) reason = "the hung process was replaced";
    } else if (active_->helper) {
      if (const auto exit = active_->helper->try_reap()) {
        reason = exit->code == 0 && exit->signal == 0
                     ? "duration is over"
                     : "helper ended early with code " + std::to_string(exit->code) + ", signal " +
                           std::to_string(exit->signal);
      }
    }
    if (reason.empty()) {
      wake_.wait_until(lock, std::min(active_->ends_at,
                                      std::chrono::steady_clock::now() + Millis(50)));
      continue;
    }
    try {
      end_locked(reason);
    } catch (const std::exception& error) {
      log::error("fault", "could not end the fault cleanly, trying again",
                 {{"error", error.what()}});
      wake_.wait_for(lock, Millis(500));
    }
  }
}

}  // namespace ubos
