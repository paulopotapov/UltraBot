#include <gtest/gtest.h>
#include <sys/stat.h>

#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>

#include "crypto.hpp"
#include "fake_fleet.hpp"
#include "support.hpp"
#include "ubos/child_process.hpp"
#include "ubos/unix_socket.hpp"

namespace ubos {
namespace {

namespace fs = std::filesystem;
namespace pb = ultrabotos::v1;
using nlohmann::json;
using test::test_service_entry;

// The real ubos-agent program as a child process, talking to a fake server.
class EndToEnd : public ::testing::Test {
 protected:
  void SetUp() override {
    key.trust_in(dir.path() / "keys");
    std::ofstream(dir.path() / "ca.crt") << fleet.ca_pem();
    put_token("token-1");
    fleet.add_token("token-1");
    write_config(json::object());
  }
  void TearDown() override {
    if (agent) stop_agent();
    const auto log = test::file_content(dir.path() / "agent.log");
    EXPECT_EQ(log.find("Sanitizer"), std::string::npos) << log;
    if (HasFailure()) std::cerr << log;
  }
  void put_token(const std::string& token) {
    std::ofstream(dir.path() / "token") << token << "\n";
  }
  void write_config(const json& changes) {
    json config{{"device_id", "ubot-001"},
                {"profile", "ultrabot-virtual"},
                {"virtual", true},
                {"enroll_addr", "127.0.0.1:" + std::to_string(fleet.enroll_port())},
                {"fleet_addr", "127.0.0.1:" + std::to_string(fleet.fleet_port())},
                {"server_name", "server"},
                {"ca_file", (dir.path() / "ca.crt").string()},
                {"enrollment_token_file", (dir.path() / "token").string()},
                {"trusted_keys_dir", (dir.path() / "keys").string()},
                {"state_dir", (dir.path() / "state").string()},
                {"run_dir", (dir.path() / "run").string()},
                {"service_user", ""},
                {"log_level", "debug"}};
    config.update(changes);
    std::ofstream(dir.path() / "agent.json") << config.dump();
  }
  void start_agent() {
    const std::string command = "exec " UBOS_TEST_BIN_DIR "/ubos-agent --config " +
                                (dir.path() / "agent.json").string() + " 2>>" +
                                (dir.path() / "agent.log").string();
    std::map<std::string, std::string> env;
    for (const char* name : {"TSAN_OPTIONS", "ASAN_OPTIONS", "UBSAN_OPTIONS"}) {
      if (const char* value = std::getenv(name)) env[name] = value;
    }
    agent.emplace(ChildProcess::spawn({.executable = "/bin/sh",
                                       .args = {"-c", command},
                                       .env = env,
                                       .identity = std::nullopt,
                                       .capture_output = false,
                                       .oom_score_adj = std::nullopt}));
  }
  void kill_agent() {
    ASSERT_TRUE(agent->signal(SIGKILL));
    ASSERT_TRUE(agent->wait(Millis(5000)).has_value());
    agent.reset();
  }
  void stop_agent() {
    agent->signal(SIGTERM);
    const auto exit = agent->wait(Millis(15000));
    ASSERT_TRUE(exit.has_value()) << "the agent did not stop";
    EXPECT_EQ(exit->signal, 0);
    EXPECT_EQ(exit->code, 0);
    agent.reset();
  }
  json status() {
    const auto answer = unix_request(dir.path() / "run/agent.sock", "STATUS", Millis(3000));
    return answer ? json::parse(*answer, nullptr, false) : json();
  }
  test::Release release(const std::string& version, const std::vector<std::string>& args = {}) {
    auto made = test::make_release(key, version,
                                   json::array({test_service_entry("sensor-sim"),
                                                test_service_entry("svc", args, {"sensor-sim"})}));
    fleet.add_artifact(made);
    return made;
  }
  void deploy(const test::Release& r, const std::string& id) {
    ASSERT_TRUE(fleet.send(test::deploy_command(r, id, "dep-" + id)));
  }
  void deploy_and_expect_success(const std::string& version, const std::string& id) {
    deploy(release(version), id);
    const auto result = fleet.wait_result(id);
    ASSERT_TRUE(result.has_value());
    ASSERT_EQ(result->state(), pb::COMMAND_SUCCEEDED) << result->message();
  }

  test::TempDir dir;
  test::SigningKey key;
  test::FakeFleet fleet;
  std::optional<ChildProcess> agent;
};

TEST_F(EndToEnd, EnrollsOnceAndReports) {
  start_agent();
  const auto hello = fleet.wait_for([](const auto& m) { return m.has_hello(); });
  ASSERT_TRUE(hello.has_value());
  EXPECT_EQ(fleet.last_peer_cn(), "ubot-001");
  EXPECT_EQ(hello->hello().info().profile(), "ultrabot-virtual");
  EXPECT_TRUE(hello->hello().info().virtual_());
  EXPECT_FALSE(hello->hello().info().boot_id().empty());
  EXPECT_TRUE(fleet.wait_event("agent.started").has_value());
  EXPECT_TRUE(fleet
                  .wait_for([](const auto& m) {
                    return m.has_heartbeat() && m.heartbeat().last_rtt_us() > 0;
                  })
                  .has_value());
  const auto telemetry = fleet.wait_for(
      [](const auto& m) { return m.has_telemetry() && m.telemetry().cpu_percent() > 0; });
  ASSERT_TRUE(telemetry.has_value());
  EXPECT_GT(telemetry->telemetry().mem_used_bytes(), 0U);
  EXPECT_GT(telemetry->telemetry().disk_total_bytes(), 0U);
  EXPECT_GT(telemetry->telemetry().process_count(), 1U);

  struct stat info {};
  ASSERT_EQ(::stat((dir.path() / "state/identity").c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & 0777U, 0700U);
  ASSERT_EQ(::stat((dir.path() / "state/identity/device.key").c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & 0777U, 0600U);
  const auto log = test::file_content(dir.path() / "agent.log");
  EXPECT_EQ(log.find("token-1"), std::string::npos);
  EXPECT_EQ(log.find("PRIVATE"), std::string::npos);

  stop_agent();
  fleet.forget_messages();
  start_agent();
  ASSERT_TRUE(fleet.wait_for([](const auto& m) { return m.has_hello(); }).has_value());
  EXPECT_EQ(fleet.enrollments, 1);
  const auto started = fleet.wait_event("agent.started");
  ASSERT_TRUE(started.has_value());
  EXPECT_EQ(started->attrs().at("clean_stop"), "true");
}

TEST_F(EndToEnd, RefusedTokenThenNewToken) {
  put_token("wrong");
  start_agent();
  ASSERT_TRUE(test::eventually([&] { return fleet.refused_enrollments > 0; }));
  EXPECT_FALSE(fs::exists(dir.path() / "state/identity/device.crt"));
  EXPECT_EQ(status()["enrolled"], false);
  stop_agent();
  put_token("token-1");
  start_agent();
  EXPECT_TRUE(fleet.wait_session());
}

TEST_F(EndToEnd, DoesNotTalkToAServerOfAnotherAuthority) {
  const test::TestCa other("Other CA");
  std::ofstream(dir.path() / "ca.crt") << other.certificate_pem();
  start_agent();
  EXPECT_FALSE(fleet.wait_session(Millis(2000)));
  EXPECT_EQ(fleet.enrollments, 0);
  EXPECT_EQ(fleet.refused_enrollments, 0);  // the token was never sent
}

TEST_F(EndToEnd, WrongServerNameIsRefused) {
  write_config({{"server_name", "elsewhere"}});
  start_agent();
  EXPECT_FALSE(fleet.wait_session(Millis(2000)));
  EXPECT_EQ(fleet.enrollments, 0);
}

TEST_F(EndToEnd, DeploysOnceDespiteDuplicates) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  const auto one = release("1.0.0");
  deploy(one, "a");
  deploy(one, "a");
  const auto result = fleet.wait_result("a");
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->state(), pb::COMMAND_SUCCEEDED) << result->message();
  for (const auto phase : {pb::DEPLOY_VERIFYING, pb::DEPLOY_DOWNLOADING, pb::DEPLOY_INSTALLING,
                           pb::DEPLOY_SWITCHING, pb::DEPLOY_HEALTH_CHECK, pb::DEPLOY_SUCCEEDED}) {
    EXPECT_TRUE(fleet.wait_phase("dep-a", phase)) << phase;
  }
  fleet.forget_messages();
  deploy(one, "a");
  EXPECT_TRUE(fleet.wait_result("a").has_value());
  std::this_thread::sleep_for(Millis(300));
  EXPECT_EQ(fleet.count([](const auto& m) { return m.has_deployment_update(); }), 0);

  const auto state = status();
  EXPECT_EQ(state["current_version"], "1.0.0");
  EXPECT_EQ(state["connected"], true);
  EXPECT_EQ(state["services"].size(), 2U);
  int service_processes = 0;
  for (const auto& process : state["processes"]) {
    if (process["role"] == "service") ++service_processes;
  }
  EXPECT_EQ(service_processes, 2);
  EXPECT_FALSE(json::parse(*unix_request(dir.path() / "run/agent.sock", "STOP svc", Millis(1000)))
                   ["error"]
                       .is_null());

  const auto telemetry = fleet.wait_for([](const auto& m) {
    return m.has_telemetry() && m.telemetry().services_size() == 2 &&
           m.telemetry().simulated_size() == 1;
  });
  ASSERT_TRUE(telemetry.has_value());
  EXPECT_GT(telemetry->telemetry().services(0).rss_bytes(), 0U);
}

TEST_F(EndToEnd, CorruptedStreamIsRejected) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  deploy_and_expect_success("1.0.0", "a");
  fleet.corrupt = true;
  deploy(release("1.1.0"), "b");
  const auto result = fleet.wait_result("b");
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->state(), pb::COMMAND_REJECTED);
  EXPECT_TRUE(fleet.wait_phase("dep-b", pb::DEPLOY_REJECTED));
  EXPECT_EQ(status()["current_version"], "1.0.0");
}

TEST_F(EndToEnd, FailedReleaseRollsBack) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  deploy_and_expect_success("1.0.0", "a");
  deploy(release("1.9.0", {"--exit=1"}), "b");
  const auto result = fleet.wait_result("b");
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->state(), pb::COMMAND_FAILED);
  EXPECT_TRUE(fleet.wait_phase("dep-b", pb::DEPLOY_ROLLING_BACK));
  EXPECT_TRUE(fleet.wait_phase("dep-b", pb::DEPLOY_ROLLED_BACK));
  EXPECT_EQ(status()["current_version"], "1.0.0");
}

TEST_F(EndToEnd, SurvivesServerRestartAndDeliversWhatHappenedMeanwhile) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  deploy_and_expect_success("1.0.0", "a");
  const auto state = status();
  const int pid = state["services"][1]["pid"].get<int>();
  fleet.stop();
  fleet.forget_messages();
  ASSERT_EQ(::kill(pid, SIGKILL), 0);  // the service fails while the server is away
  ASSERT_TRUE(test::eventually([&] {
    const auto now = status();
    return now["services"][1]["state"] == "HEALTHY" && now["services"][1]["pid"] != pid;
  }));
  EXPECT_EQ(status()["connected"], false);
  EXPECT_GT(status()["outbox_events"].get<int>(), 0);
  fleet.start();
  const auto reconnected = fleet.wait_event("agent.reconnected");
  ASSERT_TRUE(reconnected.has_value());
  EXPECT_GT(std::stoi(reconnected->attrs().at("down_ms")), 0);
  const auto exited = fleet.wait_event("service.exited");
  ASSERT_TRUE(exited.has_value());
  EXPECT_EQ(exited->attrs().at("exit_signal"), "9");
  EXPECT_TRUE(fleet.wait_event("service.recovered").has_value());
  EXPECT_TRUE(test::eventually([&] { return status()["outbox_events"] == 0; }));
}

TEST_F(EndToEnd, UnacknowledgedResultsAndEventsAreRepeated) {
  fleet.acknowledge = false;
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  const auto is_started = [](const auto& m) {
    return m.has_event() && m.event().kind() == "agent.started";
  };
  pb::Command logs;
  logs.set_command_id("logs");
  logs.mutable_get_logs()->set_service("none");
  ASSERT_TRUE(fleet.send(logs));
  const auto is_result = [](const auto& m) {
    return m.has_command_update() && m.command_update().state() == pb::COMMAND_REJECTED;
  };
  EXPECT_TRUE(test::eventually(
      [&] { return fleet.count(is_started) >= 2 && fleet.count(is_result) >= 2; }, Millis(15000)));
  fleet.acknowledge = true;
  EXPECT_TRUE(
      test::eventually([&] { return status()["outbox_events"] == 0; }, Millis(15000)));
}

TEST_F(EndToEnd, FaultInjectionReportsTheWholeStory) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  deploy_and_expect_success("1.0.0", "a");
  pb::Command fault;
  fault.set_command_id("f1");
  fault.mutable_inject_fault()->set_experiment_id("exp-1");
  fault.mutable_inject_fault()->set_kind(pb::InjectFault::PROCESS_KILL);
  fault.mutable_inject_fault()->set_service("svc");
  fault.mutable_inject_fault()->set_duration_ms(1000);
  ASSERT_TRUE(fleet.send(fault));
  EXPECT_EQ(fleet.wait_result("f1")->state(), pb::COMMAND_SUCCEEDED);
  for (const auto* kind : {"fault.injected", "service.exited", "service.restarting",
                           "service.recovered", "fault.cleared"}) {
    const auto event = fleet.wait_event(kind);
    ASSERT_TRUE(event.has_value()) << kind;
    EXPECT_EQ(event->experiment_id(), "exp-1") << kind;
  }
}

TEST_F(EndToEnd, NonVirtualDeviceRefusesFaults) {
  write_config({{"virtual", false}});
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  pb::Command fault;
  fault.set_command_id("f1");
  fault.mutable_inject_fault()->set_experiment_id("exp-1");
  fault.mutable_inject_fault()->set_kind(pb::InjectFault::CPU_STRESS);
  fault.mutable_inject_fault()->set_magnitude(10);
  fault.mutable_inject_fault()->set_duration_ms(1000);
  ASSERT_TRUE(fleet.send(fault));
  EXPECT_EQ(fleet.wait_result("f1")->state(), pb::COMMAND_REJECTED);
}

TEST_F(EndToEnd, StopsServicesInOrderWithinTheGracePeriod) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  deploy_and_expect_success("1.0.0", "a");
  const auto begin = std::chrono::steady_clock::now();
  stop_agent();
  EXPECT_LT(std::chrono::steady_clock::now() - begin, Millis(8000));
  const auto order = test::file_content(dir.path() / "run/services/order.log");
  EXPECT_TRUE(order.ends_with("down svc\ndown sensor-sim\n")) << order;
  // The last events reached the server before the connection was closed.
  EXPECT_EQ(fleet.count([](const auto& m) {
              return m.has_event() && m.event().kind() == "service.stopped";
            }),
            2);
}

TEST_F(EndToEnd, SecondAgentOnTheSameStateIsRefused) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  auto second = ChildProcess::spawn({.executable = UBOS_TEST_BIN_DIR "/ubos-agent",
                                           .args = {"--config", dir.path() / "agent.json"},
                                           .env = {},
                                           .identity = std::nullopt,
                                           .oom_score_adj = std::nullopt});
  const auto exit = second.wait(Millis(10000));
  ASSERT_TRUE(exit.has_value());
  EXPECT_EQ(exit->code, 1);
}

// SIGKILL of the real process while the server sees a deployment phase.
class KilledDuring : public EndToEnd, public ::testing::WithParamInterface<pb::DeploymentPhase> {};
TEST_P(KilledDuring, DeploymentContinuesAfterRestart) {
  start_agent();
  ASSERT_TRUE(fleet.wait_session());
  deploy_and_expect_success("1.0.0", "a");
  fleet.chunk_delay_ms = 20;  // long enough to be killed in the middle
  deploy(release("1.1.0"), "b");
  ASSERT_TRUE(fleet.wait_phase("dep-b", GetParam()));
  kill_agent();
  fleet.chunk_delay_ms = 0;
  fleet.forget_messages();
  start_agent();
  const auto result = fleet.wait_result("b");
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->state(), pb::COMMAND_SUCCEEDED) << result->message();
  const auto started = fleet.wait_event("agent.started");
  ASSERT_TRUE(started.has_value());
  EXPECT_EQ(started->attrs().at("clean_stop"), "false");
  const auto state = status();
  EXPECT_EQ(state["current_version"], "1.1.0");
  EXPECT_EQ(state["previous_version"], "1.0.0");
}
INSTANTIATE_TEST_SUITE_P(Phases, KilledDuring,
                         ::testing::Values(pb::DEPLOY_DOWNLOADING, pb::DEPLOY_SWITCHING,
                                           pb::DEPLOY_HEALTH_CHECK),
                         [](const auto& c) { return pb::DeploymentPhase_Name(c.param); });

}  // namespace
}  // namespace ubos
