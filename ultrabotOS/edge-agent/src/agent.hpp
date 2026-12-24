#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "commands.hpp"
#include "config.hpp"
#include "control_socket.hpp"
#include "deployment.hpp"
#include "event_outbox.hpp"
#include "faults.hpp"
#include "identity.hpp"
#include "metrics.hpp"
#include "release_store.hpp"
#include "sensor_monitor.hpp"
#include "session.hpp"
#include "store.hpp"
#include "ubos/supervisor.hpp"

namespace ubos {

struct AgentOptions {
  Config config;
  std::optional<RunIdentity> service_identity;
  std::filesystem::path helper_dir;  // holds ubos-netfault and ubos-stress
};

// Wires the parts together. The services of the installed release run whether
// or not the fleet server is reachable or the device is enrolled.
class Agent {
 public:
  explicit Agent(AgentOptions options);
  ~Agent();
  Agent(const Agent&) = delete;
  Agent& operator=(const Agent&) = delete;

  void start();
  // Stops services in reverse order, hands the last events to the server if it
  // is connected and leaves unfinished deployments resumable.
  void stop();
  [[nodiscard]] std::string status_json();

 private:
  [[nodiscard]] pb::DeviceInfo device_info() const;
  [[nodiscard]] pb::Inventory inventory() const;
  void deployment_update(const pb::DeploymentUpdate& update);
  pb::Hello hello();
  void network_loop();
  void telemetry_loop();
  bool wait(Millis duration);  // false when stopping

  Config config_;
  std::string boot_id_;
  std::int64_t started_at_ms_;
  std::string arch_;
  UniqueFd instance_lock_;
  std::filesystem::path service_run_dir_;
  bool clean_stop_ = false;  // of the previous run

  Store store_;
  std::unique_ptr<Session> session_;
  std::unique_ptr<EventOutbox> events_;
  IdentityStore identity_;
  TrustStore trust_;
  ReleaseStore releases_;
  std::unique_ptr<Supervisor> supervisor_;
  std::unique_ptr<DeploymentEngine> engine_;
  std::unique_ptr<FaultManager> faults_;
  std::unique_ptr<CommandProcessor> commands_;
  std::unique_ptr<ControlSocket> control_;

  std::atomic<Millis::rep> telemetry_ms_{2000};
  std::atomic<bool> enrolled_{false};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  std::thread network_;
  std::thread telemetry_;
};

}  // namespace ubos
