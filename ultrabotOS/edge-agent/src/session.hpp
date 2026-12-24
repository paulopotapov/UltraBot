#pragma once

#include <grpcpp/grpcpp.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>

#include "deployment.hpp"
#include "fleet.grpc.pb.h"
#include "identity.hpp"
#include "store.hpp"
#include "ubos/clock.hpp"

namespace ubos {

struct SessionOptions {
  std::string address;
  std::string server_name;
  std::string ca_pem;
  Millis backoff_initial{250};
  Millis backoff_max{5000};
  Millis connect_timeout{5000};
  Millis resend_after{5000};
  // Backstop for a server that keeps the connection open but does not answer.
  Millis silence_limit{10000};
};

// The connection to the fleet server: one bidirectional stream, replaced with
// backoff and full jitter whenever it breaks. One thread reads, one writes.
// Everything that must arrive (events, final results) is read from the store
// and repeated until acknowledged; the rest is best effort and bounded.
class Session final : public ArtifactSource {
 public:
  struct Callbacks {
    std::function<pb::Hello()> hello;
    std::function<void(const pb::Command&)> command;
    std::function<void(const pb::Welcome&)> welcome;
    std::function<std::optional<pb::DeploymentUpdate>()> active_deployment;
    // After a session was lost and another one is established.
    std::function<void(Millis down, int attempts)> reconnected;
  };

  Session(SessionOptions options, Store& store, Callbacks callbacks);

  enum class End { kStopped, kExpired, kRefused };

  // Blocks: keeps a session open until stop(), until the certificate expires, or
  // until the server says that this identity is not admitted (any more).
  End run(const Identity& identity);
  void stop();

  // Thread-safe; all return at once.
  void send_command_update(const pb::CommandUpdate& update);
  void send_deployment_update(const pb::DeploymentUpdate& update);
  void send_inventory(pb::Inventory inventory);
  void offer_telemetry(pb::Telemetry telemetry);  // only the newest one is kept
  void outbox_changed();
  [[nodiscard]] bool connected() const;
  [[nodiscard]] std::int64_t last_rtt_us() const;  // 0 when not measured in this session
  // The server's clock as far as it is known, otherwise this device's clock.
  [[nodiscard]] std::int64_t server_now_ms() const;

  // Waits until the server has acknowledged the outbox, while connected.
  bool drain(Millis timeout);

  FetchResult fetch(const std::string& sha256, std::uint64_t offset,
                    const std::string& deployment_id, const std::stop_token& stop,
                    const std::function<bool(std::uint64_t, std::string_view)>& sink) override;

 private:
  using Stream = grpc::ClientReaderWriter<pb::AgentMessage, pb::ServerMessage>;
  struct Link;

  bool connect_once(const Identity& identity, std::string& problem, bool& refused);
  void begin_session(const std::shared_ptr<pb::Fleet::Stub>& stub,
                     const pb::ServerMessage& message);
  void write_loop(Stream& stream, grpc::ClientContext& context);
  bool write(Stream& stream, pb::AgentMessage& message);
  bool write_outbox(Stream& stream);
  void handle(const pb::ServerMessage& message);
  void queue_transient(pb::AgentMessage message);
  bool sleep(Millis duration);  // false on stop

  static constexpr std::size_t kMaxTransient = 256;
  static constexpr std::size_t kEventWindow = 64;

  SessionOptions options_;
  Store& store_;
  Callbacks callbacks_;

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  bool broken_ = true;    // the current stream has ended
  bool welcomed_ = false;
  bool outbox_dirty_ = true;
  std::uint64_t next_seq_ = 1;
  std::deque<pb::AgentMessage> transient_;
  std::optional<pb::Telemetry> telemetry_;
  Millis heartbeat_interval_{1000};
  std::map<std::uint64_t, TimePoint> heartbeats_;
  std::int64_t rtt_us_ = 0;             // the latest measurement in this session
  std::int64_t unreported_rtt_us_ = 0;  // the same until a heartbeat has reported it
  std::optional<std::int64_t> server_ahead_ms_;  // of boot_ms()
  TimePoint last_received_{};
  std::int64_t event_cursor_ = 0;
  std::map<std::string, TimePoint> events_in_flight_;
  std::map<std::string, TimePoint> results_in_flight_;
  std::shared_ptr<pb::Fleet::Stub> stub_;  // set while a session is established
  std::set<grpc::ClientContext*> cancellable_;

  // Used by the thread inside run() only.
  std::optional<TimePoint> lost_at_;
  int attempts_ = 0;
};

}  // namespace ubos
