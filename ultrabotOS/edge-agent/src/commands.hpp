#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "deployment.hpp"
#include "faults.hpp"
#include "fleet.pb.h"
#include "store.hpp"
#include "ubos/supervisor.hpp"

namespace ubos {

// A bounded queue with one worker thread.
class Lane {
 public:
  explicit Lane(std::size_t capacity);
  ~Lane();  // drops what is queued, waits for the running task
  Lane(const Lane&) = delete;
  Lane& operator=(const Lane&) = delete;
  // False when closing, or when full unless `force` is set.
  bool post(std::function<void()> task, bool force = false);
  [[nodiscard]] bool full() const;
  void close();

 private:
  void run();
  std::size_t capacity_;
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::function<void()>> tasks_;
  bool closing_ = false;
  std::thread thread_;
};

// Executes each command id at most once. The id is stored before anything
// happens; a repeated command is answered from the store.
class CommandProcessor {
 public:
  struct Hooks {
    // Sends a non-terminal update if a session exists; it may be lost.
    std::function<void(const pb::CommandUpdate&)> send_now;
    // Called after a terminal result was stored and should be sent.
    std::function<void()> results_changed;
    std::function<void(Millis)> set_telemetry_interval;
  };

  CommandProcessor(Store& store, Supervisor& supervisor, DeploymentEngine& engine,
                   FaultManager& faults, Hooks hooks);
  ~CommandProcessor();
  CommandProcessor(const CommandProcessor&) = delete;
  CommandProcessor& operator=(const CommandProcessor&) = delete;

  // Continues interrupted deployments and settles every other command that was
  // cut off by a crash. Call once, before the first submit().
  void resume();
  // `server_now_ms`: the time by the clock that set the expiry of the command.
  void submit(const pb::Command& command, std::int64_t server_now_ms = wall_ms());
  // Stops accepting work and waits for the workers. The deployment engine must
  // have been told to shut down first.
  void close();

 private:
  Lane& lane_for(const pb::Command& command);
  void execute(const pb::Command& command);
  pb::CommandUpdate perform(const pb::Command& command);
  pb::CommandUpdate service_action(const pb::Command& command);
  pb::CommandUpdate get_logs(const pb::Command& command);
  pb::CommandUpdate set_config(const pb::Command& command);

  Store& store_;
  Supervisor& supervisor_;
  DeploymentEngine& engine_;
  FaultManager& faults_;
  Hooks hooks_;
  std::mutex closing_mutex_;
  std::condition_variable closing_wake_;
  bool closing_ = false;
  // Separate workers: a deployment or a slow start must not delay a fault
  // cancellation or a log request.
  Lane deployments_{8};
  Lane services_{32};
  Lane quick_{32};
};

// Applies the settings a server may change. Returns an empty string or the
// reason for refusing all of them.
std::string apply_settings(const std::map<std::string, std::string>& values,
                           const std::function<void(Millis)>& set_telemetry_interval);

}  // namespace ubos
