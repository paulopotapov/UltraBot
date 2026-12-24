#include "session.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <thread>

#include "crypto.hpp"
#include "fake_fleet.hpp"

namespace ubos {
namespace {

class SessionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fleet.add_token("token");
    IdentityStore identities(dir.path());
    const auto result = enroll("127.0.0.1:" + std::to_string(fleet.enroll_port()), "server",
                               fleet.ca_pem(), "token", "ubot-001", {}, identities);
    ASSERT_TRUE(result.ok) << result.message;
    identity = identities.load("ubot-001").value();
  }
  void TearDown() override {
    if (!session) return;
    session->stop();
    if (thread.joinable()) thread.join();
  }
  void run(Session::Callbacks callbacks) {
    if (!callbacks.hello) callbacks.hello = [] { return pb::Hello(); };
    if (!callbacks.welcome) callbacks.welcome = [](const pb::Welcome&) {};
    if (!callbacks.command) callbacks.command = [](const pb::Command&) {};
    callbacks.active_deployment = [] { return std::nullopt; };
    callbacks.reconnected = [](Millis, int) {};
    session = std::make_unique<Session>(
        SessionOptions{.address = "127.0.0.1:" + std::to_string(fleet.fleet_port()),
                       .server_name = "server",
                       .ca_pem = fleet.ca_pem(),
                       .backoff_initial = Millis(20),
                       .backoff_max = Millis(100)},
        store, std::move(callbacks));
    thread = std::thread([this] { session->run(identity); });
  }
  static bool is_heartbeat(const pb::AgentMessage& m) { return m.has_heartbeat(); }
  static bool has_rtt(const pb::AgentMessage& m) {
    return m.has_heartbeat() && m.heartbeat().last_rtt_us() > 0;
  }

  test::TempDir dir;
  test::FakeFleet fleet;
  Store store{dir.path() / "agent.db"};
  Identity identity;
  std::unique_ptr<Session> session;
  std::thread thread;
};

TEST(Certificate, NewCertificateIsAcceptedWithASlowClock) {
  const test::TestCa ca("CA");
  const auto key = generate_device_key_pem();
  // Not valid for another ten minutes, as a device with a slow clock sees it.
  const auto certificate = ca.sign_csr(make_csr_der(key, "ubot-001"), "ubot-001", 3600, 600);
  EXPECT_EQ(check_certificate(certificate, key, ca.certificate_pem()).common_name, "ubot-001");
  const test::TestCa other("CA");
  EXPECT_THROW(check_certificate(certificate, key, other.certificate_pem()), std::runtime_error);
}

TEST_F(SessionTest, FailingHelloIsAFailedConnection) {
  std::atomic<int> calls{0};
  run({.hello = [&] {
    if (++calls <= 2) throw StoreError("disk I/O error");
    return pb::Hello();
  }});
  EXPECT_TRUE(fleet.wait_for(is_heartbeat).has_value());
  EXPECT_EQ(calls, 3);
  EXPECT_TRUE(session->connected());
}

TEST_F(SessionTest, FailingWelcomeIsAFailedConnection) {
  std::atomic<int> calls{0};
  run({.welcome = [&](const pb::Welcome&) {
    if (++calls <= 2) throw StoreError("disk I/O error");
  }});
  EXPECT_TRUE(test::eventually([&] { return calls >= 3 && session->connected(); }));
  EXPECT_EQ(calls, 3);
}

// What ends between Hello and Welcome is in neither of the two.
TEST_F(SessionTest, UpdateBeforeTheWelcomeIsNotLost) {
  fleet.welcome_delay_ms = 500;
  run({});
  ASSERT_TRUE(test::eventually([&] { return fleet.hellos_waiting == 1; }));
  pb::DeploymentUpdate update;
  update.set_deployment_id("d");
  update.set_phase(pb::DEPLOY_ROLLED_BACK);
  session->send_deployment_update(update);
  EXPECT_FALSE(session->connected());
  EXPECT_TRUE(fleet.wait_phase("d", pb::DEPLOY_ROLLED_BACK, Millis(5000)));
}

TEST_F(SessionTest, RefusalEndsTheRun) {
  fleet.admit = false;
  auto end = Session::End::kStopped;
  Session refused({.address = "127.0.0.1:" + std::to_string(fleet.fleet_port()),
                   .server_name = "server",
                   .ca_pem = fleet.ca_pem()},
                  store,
                  {.hello = [] { return pb::Hello(); },
                   .command = {},
                   .welcome = {},
                   .active_deployment = {},
                   .reconnected = {}});
  end = refused.run(identity);
  EXPECT_EQ(end, Session::End::kRefused);
}

TEST_F(SessionTest, EveryRoundTripIsReportedOnce) {
  run({});
  ASSERT_TRUE(fleet.wait_for(has_rtt).has_value());
  EXPECT_GT(session->last_rtt_us(), 0);
  // A server that stops answering heartbeats: there is nothing new to report.
  fleet.answer_heartbeats = false;
  std::this_thread::sleep_for(Millis(500));  // the last measurement is on its way
  fleet.forget_messages();
  ASSERT_TRUE(test::eventually([&] { return fleet.count(is_heartbeat) >= 3; }));
  EXPECT_EQ(fleet.count(has_rtt), 0);
}

TEST_F(SessionTest, RoundTripOfAnEarlierConnectionIsForgotten) {
  run({});
  ASSERT_TRUE(fleet.wait_for(has_rtt).has_value());
  // Ends the connection while a measurement is waiting for the next heartbeat.
  ASSERT_TRUE(test::eventually([&] { return session->last_rtt_us() > 0; }));
  fleet.stop();
  EXPECT_TRUE(test::eventually([&] { return !session->connected(); }));
  EXPECT_EQ(session->last_rtt_us(), 0);
  fleet.forget_messages();
  fleet.answer_heartbeats = false;
  fleet.start();
  ASSERT_TRUE(test::eventually([&] { return fleet.count(is_heartbeat) >= 2; }));
  EXPECT_EQ(fleet.count(has_rtt), 0);
}

TEST_F(SessionTest, KnowsTheTimeOfTheServer) {
  fleet.clock_ahead_ms = -600000;
  std::atomic<std::int64_t> seen{0};
  run({.command = [&](const pb::Command&) { seen = session->server_now_ms(); }});
  ASSERT_TRUE(fleet.wait_session());
  pb::Command command;
  command.set_command_id("c");
  ASSERT_TRUE(fleet.send(command));
  ASSERT_TRUE(test::eventually([&] { return seen != 0; }));
  EXPECT_LT(std::abs(seen - (wall_ms() - 600000)), 3000);
  // The server's clock is corrected while the session goes on.
  fleet.clock_ahead_ms = 0;
  EXPECT_TRUE(
      test::eventually([&] { return std::abs(session->server_now_ms() - wall_ms()) < 3000; }));
}

}  // namespace
}  // namespace ubos
