#pragma once

#include <grpcpp/grpcpp.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "fleet.grpc.pb.h"
#include "support.hpp"
#include "ubos/clock.hpp"

namespace ubos::test {

// A throwaway certificate authority.
class TestCa {
 public:
  explicit TestCa(const std::string& name);
  ~TestCa();
  TestCa(const TestCa&) = delete;
  TestCa& operator=(const TestCa&) = delete;
  [[nodiscard]] std::string certificate_pem() const;
  // Returns the certificate for the request; empty when it is not acceptable.
  [[nodiscard]] std::string sign_csr(const std::string& csr_der, const std::string& expected_cn,
                                     int lifetime_s = 3600, int starts_in_s = -60) const;
  struct Pair {
    std::string certificate_pem;
    std::string key_pem;
  };
  [[nodiscard]] Pair issue_server(const std::string& host) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// A small fleet server inside the test process: real TLS, real gRPC.
class FakeFleet final : public pb::Enrollment::Service, public pb::Fleet::Service {
 public:
  FakeFleet();
  ~FakeFleet() override;

  void start();  // on the same ports every time
  void stop();   // cuts all connections
  [[nodiscard]] int enroll_port() const { return enroll_port_; }
  [[nodiscard]] int fleet_port() const { return fleet_port_; }
  [[nodiscard]] std::string ca_pem() const { return ca_.certificate_pem(); }

  void add_token(const std::string& token);
  void add_artifact(const Release& release);
  bool send(const pb::Command& command);  // false without a session
  // Waits for a received message, also among those already received.
  std::optional<pb::AgentMessage> wait_for(
      const std::function<bool(const pb::AgentMessage&)>& match, Millis timeout = Millis(15000));
  std::optional<pb::DeviceEvent> wait_event(const std::string& kind,
                                            Millis timeout = Millis(15000));
  std::optional<pb::CommandUpdate> wait_result(const std::string& command_id,
                                               Millis timeout = Millis(30000));
  bool wait_phase(const std::string& deployment_id, pb::DeploymentPhase phase,
                  Millis timeout = Millis(30000));
  [[nodiscard]] int count(const std::function<bool(const pb::AgentMessage&)>& match);
  void forget_messages();
  [[nodiscard]] bool wait_session(Millis timeout = Millis(15000));

  std::atomic<int> enrollments{0};
  std::atomic<int> refused_enrollments{0};
  std::atomic<bool> acknowledge{true};
  std::atomic<bool> corrupt{false};
  std::atomic<int> chunk_delay_ms{0};
  std::atomic<bool> stall{false};  // artifacts: connected, but no data arrives
  std::atomic<int> stalled{0};
  std::atomic<bool> answer_heartbeats{true};
  std::atomic<bool> admit{true};  // false refuses every device until one enrolls
  std::atomic<int> refused_sessions{0};
  std::atomic<int> welcome_delay_ms{0};
  std::atomic<int> hellos_waiting{0};  // for the delayed welcome
  std::atomic<std::int64_t> clock_ahead_ms{0};  // of the device
  std::string last_peer_cn();

  grpc::Status Enroll(grpc::ServerContext* context, const pb::EnrollRequest* request,
                      pb::EnrollResponse* response) override;
  grpc::Status Connect(
      grpc::ServerContext* context,
      grpc::ServerReaderWriter<pb::ServerMessage, pb::AgentMessage>* stream) override;
  grpc::Status FetchArtifact(grpc::ServerContext* context, const pb::FetchArtifactRequest* request,
                             grpc::ServerWriter<pb::ArtifactChunk>* writer) override;

 private:
  using Stream = grpc::ServerReaderWriter<pb::ServerMessage, pb::AgentMessage>;
  void write(Stream* stream, pb::ServerMessage message);

  TestCa ca_{"UBOS Test CA"};
  TestCa::Pair server_pair_;
  int enroll_port_ = 0;
  int fleet_port_ = 0;
  std::unique_ptr<grpc::Server> enroll_server_;
  std::unique_ptr<grpc::Server> fleet_server_;

  std::mutex mutex_;
  std::condition_variable changed_;
  std::set<std::string> tokens_;
  std::map<std::string, std::string> artifacts_;
  std::vector<pb::AgentMessage> messages_;
  Stream* session_ = nullptr;
  std::string peer_cn_;
  std::mutex write_mutex_;
};

}  // namespace ubos::test
