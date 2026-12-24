#pragma once

#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>

#include "crypto.hpp"
#include "fleet.pb.h"
#include "manifest.hpp"
#include "release_store.hpp"
#include "store.hpp"
#include "ubos/supervisor.hpp"

namespace ubos {

struct FetchResult {
  enum class Status {
    kOk,         // the server ended the stream
    kRetry,      // try again later from the reached offset
    kPermanent,  // the server refuses
  };
  Status status = Status::kOk;
  std::string message;
};

class ArtifactSource {
 public:
  virtual ~ArtifactSource() = default;
  // Streams the artifact from `offset`. The sink returns false to stop. `stop`
  // ends the transfer also while no data arrives.
  virtual FetchResult fetch(const std::string& sha256, std::uint64_t offset,
                            const std::string& deployment_id, const std::stop_token& stop,
                            const std::function<bool(std::uint64_t, std::string_view)>& sink) = 0;
};

struct EngineOptions {
  std::string arch;
  std::string profile;
  std::string agent_version;
  std::map<std::string, std::string> service_env;
  Millis stable_for{3000};         // continuous health needed for success
  Millis stop_timeout{10000};
  Millis retry_initial{250};
  Millis retry_max{5000};
  Millis download_patience{600000};  // give up after this long without a new byte
  // Never used up by a release: without space for its own database the agent
  // could not even accept the command that repairs the device.
  std::uint64_t disk_reserve = 32ULL << 20U;
  std::function<std::int64_t()> wall_clock = wall_ms;
  // Tests simulate a crash at a named point by throwing from here.
  std::function<void(std::string_view)> checkpoint;
};

// Thrown out of deploy() and rollback() when the agent shuts down. The stored
// operation stays unfinished and continues at the next start.
class Interrupted : public std::exception {
 public:
  [[nodiscard]] const char* what() const noexcept override { return "agent is shutting down"; }
};

// Installs releases. Progress is stored before each phase begins, so a crash at
// any point is continued by calling the same command again:
//   before SWITCHING    the interrupted step is repeated; the old release runs on
//   SWITCHING and later the switch is completed and checked, or rolled back
// Every other problem ends the operation with a terminal phase.
class DeploymentEngine {
 public:
  using UpdateSink = std::function<void(const pb::DeploymentUpdate&)>;
  using EventSink = std::function<void(pb::DeviceEvent)>;

  DeploymentEngine(EngineOptions options, Store& store, ReleaseStore& releases,
                   const TrustStore& trust, Supervisor& supervisor, ArtifactSource& source,
                   UpdateSink on_update, EventSink on_event);

  // Block until the operation has ended; call from one thread only.
  pb::CommandUpdate deploy(const pb::Command& command);
  pb::CommandUpdate rollback(const pb::Command& command);

  // Starts the services of the current release unless an interrupted operation
  // will do that itself. Closes operations that no command will continue.
  void boot();

  // Thread-safe.
  void shut_down();
  // Ends a running deployment early with a rollback.
  void abort(const std::string& deployment_id);
  [[nodiscard]] std::optional<pb::DeploymentUpdate> active_update() const;
  [[nodiscard]] bool busy() const { return active_update().has_value(); }

 private:
  enum class Gate { kHealthy, kFailed };

  Operation begin(const pb::Command& command, const std::string& deployment_id, bool rollback);
  void run(Operation& operation, const std::function<void()>& steps);
  void install_release(Operation& operation, const pb::Deploy& request);
  void return_to_previous(Operation& operation, const pb::Rollback& request);
  [[nodiscard]] std::string version_before(const Operation& operation) const;
  std::int64_t next_stamp();
  void prune();
  void advance(Operation& operation, pb::DeploymentPhase phase, const std::string& message = "");
  void progress(const Operation& operation, std::uint64_t done, std::uint64_t total);
  pb::CommandUpdate result(const Operation& operation);
  Manifest verify(const pb::Deploy& request) const;
  void download(const Operation& operation, const Manifest& manifest);
  void install(const Operation& operation, const Manifest& manifest, const pb::Deploy& request);
  void switch_over(const Operation& operation, const Manifest& manifest);
  void roll_back(Operation& operation, Millis health_timeout);
  void stop_services();
  void run_release(const std::string& version, const Manifest& manifest,
                   const std::set<std::string>& except);
  // Starts every service for this step, also those an operator had stopped.
  void run_all(const Operation& operation, const std::string& version, const Manifest& manifest);
  [[nodiscard]] bool in_place(const Operation& operation, const std::string& version) const;
  Gate health_gate(const Manifest& manifest, Millis timeout, std::string& reason,
                   const std::string& deployment_id);
  void checkpoint(std::string_view point) const;
  void pause(Millis duration);  // throws Interrupted on shutdown
  [[nodiscard]] bool aborted(const std::string& deployment_id) const;
  void finish_active();

  EngineOptions options_;
  Store& store_;
  ReleaseStore& releases_;
  const TrustStore& trust_;
  Supervisor& supervisor_;
  ArtifactSource& source_;
  UpdateSink on_update_;
  EventSink on_event_;
  std::string running_version_;  // loaded into the supervisor; empty while services stop
  std::string started_for_;      // the operation that started it
  std::int64_t stamp_ = 0;          // of the latest update
  std::int64_t stored_stamp_ = 0;  // no update so far was later than this

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  bool shutting_down_ = false;
  std::string abort_id_;
  std::stop_source stop_fetch_;  // on shutdown and abort
  std::optional<pb::DeploymentUpdate> active_;
};

const char* phase_name(pb::DeploymentPhase phase);  // "verifying", "rolled_back", ...

// Services the operator stopped; they stay stopped across agent restarts until
// started again or until another release is installed.
std::set<std::string> operator_stopped(Store& store);
void set_operator_stopped(Store& store, const std::string& service, bool stopped);

}  // namespace ubos
