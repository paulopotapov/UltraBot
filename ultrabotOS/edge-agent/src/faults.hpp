#pragma once

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "fleet.pb.h"
#include "store.hpp"
#include "ubos/child_process.hpp"
#include "ubos/supervisor.hpp"

namespace ubos {

struct FaultOptions {
  bool is_virtual = false;
  std::filesystem::path netfault = "/usr/local/bin/ubos-netfault";
  std::filesystem::path stress = "/usr/local/bin/ubos-stress";
  std::string interface = "eth0";
  std::optional<RunIdentity> identity;  // for ubos-stress
};

struct FaultOutcome {
  pb::CommandState state = pb::COMMAND_SUCCEEDED;
  std::string message;
};

const char* fault_name(pb::InjectFault::Kind kind);  // "process_kill", ...
// Empty when the request is acceptable, otherwise the reason. Applies the
// limits of the protocol again, whatever the server allowed.
std::string invalid_fault(const pb::InjectFault& request);

// Injects at most one controlled fault at a time and ends it on its own timer,
// whether or not the server is reachable. A fault counts as active, and is not
// reported as cleared, until it is known to be over. Refuses everything on a
// device that is not virtual.
class FaultManager {
 public:
  using EventSink = std::function<void(pb::DeviceEvent)>;

  FaultManager(FaultOptions options, Supervisor& supervisor, Store& store, EventSink on_event);
  ~FaultManager();  // ends the active fault
  FaultManager(const FaultManager&) = delete;
  FaultManager& operator=(const FaultManager&) = delete;

  // Removes what a previous agent process may have left behind.
  void clear_leftovers();
  FaultOutcome inject(const pb::InjectFault& request);
  FaultOutcome cancel(const std::string& experiment_id);
  [[nodiscard]] std::optional<pb::InjectFault> active() const;

 private:
  struct Active {
    pb::InjectFault request;
    TimePoint ends_at;
    pid_t pid = 0;  // PROCESS_HANG: the stopped process
    std::optional<ChildProcess> helper;
    std::string ending;  // why it ends; set by the first attempt to end it
  };

  FaultOutcome start_locked(const pb::InjectFault& request, std::int64_t at_ms);
  std::string start_network_helper(Active& fault);
  // Both return why it did not work, or nothing.
  [[nodiscard]] std::string remove_network_rule() const;
  std::string end_locked(const std::string& reason);
  void forget_locked();
  void run();
  void emit(const pb::InjectFault& request, bool injected, std::int64_t at_ms,
            const std::string& message);

  FaultOptions options_;
  Supervisor& supervisor_;
  Store& store_;
  EventSink on_event_;

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  bool quit_ = false;
  std::optional<Active> active_;
  bool forget_ = false;  // the stored record of an ended fault must still go
  std::thread thread_;
};

}  // namespace ubos
