#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "fleet.pb.h"
#include "ubos/clock.hpp"

struct sqlite3;

namespace ubos {

namespace pb = ultrabotos::v1;

class StoreError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct CommandRecord {
  pb::Command command;
  pb::CommandUpdate result;  // ACCEPTED until the command has finished
  [[nodiscard]] bool finished() const {
    return result.state() != pb::COMMAND_ACCEPTED;
  }
};

// One deployment or rollback on this device, enough to continue after a crash.
struct Operation {
  std::string op_id;  // the command id
  std::string deployment_id;
  bool rollback = false;  // requested by a Rollback command
  pb::DeploymentPhase phase = pb::DEPLOY_VERIFYING;
  std::string version;      // being installed, or being left by a rollback
  std::string from_version;  // running before; empty on a first installation
  std::string prev_version;  // what `previous` must name after a rollback
  std::string message;
  std::int64_t updated_ms = 0;

  [[nodiscard]] bool terminal() const {
    return phase == pb::DEPLOY_SUCCEEDED || phase == pb::DEPLOY_REJECTED ||
           phase == pb::DEPLOY_ROLLED_BACK || phase == pb::DEPLOY_FAILED;
  }
  [[nodiscard]] pb::DeploymentUpdate update() const;
};

struct StoredEvent {
  std::int64_t sequence = 0;
  pb::DeviceEvent event;
};

struct StoreLimits {
  std::size_t max_events = 10000;
  std::size_t max_commands = 2000;
};

// The agent's durable state: command records (idempotency), the outbox of
// unacknowledged events and results, deployment progress and small settings.
// Thread-safe. Every write is committed and synced before the call returns.
class Store {
 public:
  explicit Store(const std::filesystem::path& file, StoreLimits limits = {});
  ~Store();
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  // True when a damaged database was moved aside and an empty one created. Any
  // other problem (full disk, lock, I/O error) throws and changes no file.
  [[nodiscard]] bool recreated() const { return recreated_; }

  // Records an accepted (or immediately rejected) command. False when the id is
  // already known; nothing is changed in that case. `now_ms` is the time by
  // which the expiry of commands is judged.
  bool insert_command(const pb::Command& command, const pb::CommandUpdate& state,
                      std::int64_t now_ms = wall_ms());
  std::optional<CommandRecord> command(const std::string& id);
  void finish_command(const pb::CommandUpdate& result);
  std::vector<CommandRecord> unfinished_commands();
  // Finished commands whose result the server has not acknowledged.
  std::vector<pb::CommandUpdate> unacknowledged_results(std::size_t limit);
  void acknowledge_command(const std::string& id);
  void send_result_again(const std::string& id);

  void add_event(const pb::DeviceEvent& event);
  std::vector<StoredEvent> events_after(std::int64_t sequence, std::size_t limit);
  void acknowledge_events(const std::vector<std::string>& ids);
  std::size_t event_count();
  // Events discarded because the outbox was full.
  std::int64_t dropped_events();

  void save_operation(const Operation& operation);
  std::optional<Operation> operation(const std::string& op_id);
  std::vector<Operation> unfinished_operations();  // oldest first
  // The latest deploy operation under this id. One that replaced another
  // version goes before later attempts that found its version already running.
  std::optional<Operation> latest_deploy(const std::string& deployment_id);
  std::vector<pb::DeploymentUpdate> finished_deployments(std::size_t limit);

  void set(const std::string& key, const std::string& value);
  std::optional<std::string> get(const std::string& key);
  void erase(const std::string& key);

 private:
  class Statement;
  void set_aside(const std::filesystem::path& file, const std::string& reason);
  void open(const std::filesystem::path& file);
  void close();
  void execute(const char* sql);
  void count_dropped_locked(std::int64_t count);
  void set_locked(const std::string& key, const std::string& value);
  std::optional<std::string> get_locked(const std::string& key);

  std::mutex mutex_;
  sqlite3* db_ = nullptr;
  StoreLimits limits_;
  bool recreated_ = false;
};

}  // namespace ubos
