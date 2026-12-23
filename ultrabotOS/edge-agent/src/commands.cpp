#include "commands.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>

#include "json_log.hpp"
#include "ubos/text.hpp"

namespace ubos {
namespace {

constexpr Millis kServiceTimeout{30000};
constexpr const char* kSettingPrefix = "config.";

pb::CommandUpdate reply(const pb::Command& command, pb::CommandState state,
                        const std::string& message = "") {
  pb::CommandUpdate update;
  update.set_command_id(command.command_id());
  update.set_state(state);
  update.set_message(clean_text(message));
  update.set_at_ms(wall_ms());
  return update;
}

bool valid_id(const std::string& id) {
  return !id.empty() && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-';
  });
}

const char* kind_name(const pb::Command& command) {
  switch (command.action_case()) {
    case pb::Command::kService: return "service";
    case pb::Command::kGetLogs: return "get_logs";
    case pb::Command::kDeploy: return "deploy";
    case pb::Command::kRollback: return "rollback";
    case pb::Command::kInjectFault: return "inject_fault";
    case pb::Command::kCancelFault: return "cancel_fault";
    case pb::Command::kSetConfig: return "set_config";
    case pb::Command::ACTION_NOT_SET: break;
  }
  return "unknown";
}

bool is_deployment(const pb::Command& command) {
  return command.has_deploy() || command.has_rollback();
}

}  // namespace

Lane::Lane(std::size_t capacity) : capacity_(capacity), thread_([this] { run(); }) {}
Lane::~Lane() { close(); }

void Lane::close() {
  {
    const std::lock_guard lock(mutex_);
    closing_ = true;
    tasks_.clear();
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

bool Lane::full() const {
  const std::lock_guard lock(mutex_);
  return closing_ || tasks_.size() >= capacity_;
}

bool Lane::post(std::function<void()> task, bool force) {
  {
    const std::lock_guard lock(mutex_);
    if (closing_ || (!force && tasks_.size() >= capacity_)) return false;
    tasks_.push_back(std::move(task));
  }
  wake_.notify_all();
  return true;
}

void Lane::run() {
  std::unique_lock lock(mutex_);
  while (true) {
    wake_.wait(lock, [&] { return closing_ || !tasks_.empty(); });
    if (closing_) return;
    const auto task = std::move(tasks_.front());
    tasks_.pop_front();
    lock.unlock();
    task();
    lock.lock();
  }
}

CommandProcessor::CommandProcessor(Store& store, Supervisor& supervisor, DeploymentEngine& engine,
                                   FaultManager& faults, Hooks hooks)
    : store_(store),
      supervisor_(supervisor),
      engine_(engine),
      faults_(faults),
      hooks_(std::move(hooks)) {}

CommandProcessor::~CommandProcessor() { close(); }

void CommandProcessor::close() {
  {
    const std::lock_guard lock(closing_mutex_);
    closing_ = true;
  }
  closing_wake_.notify_all();
  quick_.close();
  services_.close();
  deployments_.close();
}

Lane& CommandProcessor::lane_for(const pb::Command& command) {
  if (is_deployment(command)) return deployments_;
  return command.has_service() ? services_ : quick_;
}

void CommandProcessor::resume() {
  for (const auto& record : store_.unfinished_commands()) {
    if (is_deployment(record.command)) {
      deployments_.post([this, command = record.command] { execute(command); }, true);
      continue;
    }
    // Whether it took effect is unknown, and doing it again could be wrong.
    store_.finish_command(reply(record.command, pb::COMMAND_FAILED,
                                "the agent restarted before the command finished"));
  }
  hooks_.results_changed();
}

void CommandProcessor::submit(const pb::Command& command, std::int64_t server_now_ms) {
  const auto& id = command.command_id();
  if (!valid_id(id)) {
    log::warn("command", "ignoring a command without a usable id");
    return;
  }
  try {
    if (const auto known = store_.command(id)) {
      if (known->finished()) {
        store_.send_result_again(id);
        hooks_.results_changed();
      } else {
        hooks_.send_now(known->result);
      }
      return;
    }
    std::string refusal;
    if (command.expires_at_ms() > 0 && server_now_ms > command.expires_at_ms()) {
      refusal = "command expired before it arrived";
    } else if (command.action_case() == pb::Command::ACTION_NOT_SET) {
      refusal = "unknown command";
    }
    if (!refusal.empty()) {
      log::warn("command", refusal, {{"command_id", id}});
      store_.insert_command(command, reply(command, pb::COMMAND_REJECTED, refusal), server_now_ms);
      hooks_.results_changed();
      return;
    }
    if (lane_for(command).full()) {
      // Not recorded, so the server's next attempt is treated as new.
      log::warn("command", "too many commands are waiting, not accepting this one yet",
                {{"command_id", id}});
      return;
    }
    const auto accepted = reply(command, pb::COMMAND_ACCEPTED);
    if (!store_.insert_command(command, accepted, server_now_ms)) return;
    log::info("command", "accepted", {{"command_id", id}, {"kind", kind_name(command)}});
    hooks_.send_now(accepted);
    // submit() has one caller, so the room seen above is still there.
    lane_for(command).post([this, command] { execute(command); });
    // Deployments run one at a time: without this, a rollback would wait for
    // the very deployment it is meant to end.
    if (command.has_rollback()) engine_.abort(command.rollback().deployment_id());
  } catch (const StoreError& error) {
    // Without a durable record the command must not run; the server resends it.
    log::error("command", "cannot record the command",
               {{"command_id", id}, {"error", error.what()}});
  }
}

void CommandProcessor::execute(const pb::Command& command) {
  std::optional<pb::CommandUpdate> done;
  while (true) {
    try {
      if (!done) done = perform(command);
      const auto& result = *done;
      store_.finish_command(result);
      log::info("command", "finished",
                {{"command_id", command.command_id()},
                 {"kind", kind_name(command)},
                 {"state", pb::CommandState_Name(result.state())},
                 {"detail", result.message()}});
      hooks_.results_changed();
      return;
    } catch (const Interrupted&) {
      return;  // continues at the next start
    } catch (const StoreError& error) {
      log::error("command", "storage failed", {{"error", error.what()}});
      // Storing a known result again is always safe. Of the unfinished ones
      // only deployments are; everything else is settled at the next start.
      if (!done && !is_deployment(command)) return;
      std::unique_lock lock(closing_mutex_);
      if (closing_wake_.wait_for(lock, Millis(5000), [&] { return closing_; })) return;
    }
  }
}

pb::CommandUpdate CommandProcessor::perform(const pb::Command& command) {
  try {
    switch (command.action_case()) {
      case pb::Command::kService: return service_action(command);
      case pb::Command::kGetLogs: return get_logs(command);
      case pb::Command::kDeploy: return engine_.deploy(command);
      case pb::Command::kRollback: return engine_.rollback(command);
      case pb::Command::kInjectFault: {
        const auto outcome = faults_.inject(command.inject_fault());
        return reply(command, outcome.state, outcome.message);
      }
      case pb::Command::kCancelFault: {
        const auto outcome = faults_.cancel(command.cancel_fault().experiment_id());
        return reply(command, outcome.state, outcome.message);
      }
      case pb::Command::kSetConfig: return set_config(command);
      case pb::Command::ACTION_NOT_SET: break;
    }
    return reply(command, pb::COMMAND_REJECTED, "unknown command");
  } catch (const Interrupted&) {
    throw;
  } catch (const StoreError&) {
    throw;
  } catch (const std::exception& error) {
    return reply(command, pb::COMMAND_FAILED, error.what());
  }
}

pb::CommandUpdate CommandProcessor::service_action(const pb::Command& command) {
  const auto& action = command.service();
  const auto before = supervisor_.service(action.service());
  if (!before) return reply(command, pb::COMMAND_REJECTED, "unknown service " + action.service());
  if (engine_.busy()) {
    return reply(command, pb::COMMAND_FAILED, "a deployment is running, try again later");
  }
  const auto& name = action.service();
  auto wanted = ServiceState::kHealthy;
  switch (action.op()) {
    case pb::ServiceAction::START:
      set_operator_stopped(store_, name, false);
      supervisor_.start(name);
      break;
    case pb::ServiceAction::RESTART:
      set_operator_stopped(store_, name, false);
      supervisor_.restart(name);
      break;
    case pb::ServiceAction::STOP:
      set_operator_stopped(store_, name, true);
      supervisor_.stop(name);
      wanted = ServiceState::kStopped;
      break;
    default: return reply(command, pb::COMMAND_REJECTED, "unknown service operation");
  }
  const bool replaced = action.op() == pb::ServiceAction::RESTART;
  const auto deadline = std::chrono::steady_clock::now() + kServiceTimeout;
  ServiceSnapshot last = *before;
  while (true) {
    if (const auto now = supervisor_.service(name)) last = *now;
    if (last.state == wanted && (!replaced || last.pid != before->pid)) {
      return reply(command, pb::COMMAND_SUCCEEDED, name + " is " + to_string(last.state));
    }
    if (last.state == ServiceState::kFailed || std::chrono::steady_clock::now() >= deadline) {
      return reply(command, pb::COMMAND_FAILED,
                   name + " is " + to_string(last.state) + ": " + last.detail);
    }
    std::unique_lock lock(closing_mutex_);
    if (closing_wake_.wait_for(lock, Millis(20), [&] { return closing_; })) {
      return reply(command, pb::COMMAND_FAILED, "the agent stopped before the command finished");
    }
  }
}

pb::CommandUpdate CommandProcessor::get_logs(const pb::Command& command) {
  const auto& request = command.get_logs();
  const auto max_lines = request.max_lines() == 0 ? 100U : std::min(request.max_lines(), 500U);
  const auto lines = supervisor_.logs(request.service(), max_lines);
  if (!lines) return reply(command, pb::COMMAND_REJECTED, "unknown service " + request.service());
  auto update = reply(command, pb::COMMAND_SUCCEEDED, std::to_string(lines->size()) + " lines");
  for (const auto& line : *lines) {
    // Protobuf text must be UTF-8; services may print anything.
    auto& target = *update.add_log_lines();
    for (const char c : line) {
      const auto byte = static_cast<unsigned char>(c);
      target += byte >= 0x20 && byte < 0x7F ? c : (c == '\t' ? ' ' : '?');
    }
  }
  return update;
}

std::string apply_settings(const std::map<std::string, std::string>& values,
                           const std::function<void(Millis)>& set_telemetry_interval) {
  if (values.empty()) return "no settings given";
  std::optional<Millis> interval;
  std::string level;
  for (const auto& [key, value] : values) {
    if (key == "log_level") {
      if (value != "debug" && value != "info" && value != "warn" && value != "error") {
        return "log_level must be debug, info, warn or error";
      }
      level = value;
    } else if (key == "telemetry_interval_ms") {
      int number = 0;
      const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
      if (error != std::errc{} || end != value.data() + value.size() || number < 500 ||
          number > 60000) {
        return "telemetry_interval_ms must be 500 to 60000";
      }
      interval = Millis(number);
    } else {
      return "setting is not allowed: " + key.substr(0, 64);
    }
  }
  if (!level.empty()) log::set_level(level);
  if (interval) set_telemetry_interval(*interval);
  return "";
}

pb::CommandUpdate CommandProcessor::set_config(const pb::Command& command) {
  const std::map<std::string, std::string> values(command.set_config().values().begin(),
                                                  command.set_config().values().end());
  const auto refusal = apply_settings(values, hooks_.set_telemetry_interval);
  if (!refusal.empty()) return reply(command, pb::COMMAND_REJECTED, refusal);
  for (const auto& [key, value] : values) store_.set(kSettingPrefix + key, value);
  return reply(command, pb::COMMAND_SUCCEEDED, "settings applied");
}

}  // namespace ubos
