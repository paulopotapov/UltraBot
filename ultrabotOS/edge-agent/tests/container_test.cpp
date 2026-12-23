// Checks that need root and Linux capabilities. container_check.sh runs them in
// a container of their own; everywhere else they are skipped.
#include <fstream>
#include <sstream>

#include "e2e_fixture.hpp"
#include "metrics.hpp"

namespace ubos {
namespace {

namespace fs = std::filesystem;
namespace pb = ultrabotos::v1;
using nlohmann::json;
using test::test_service_entry;

constexpr const char* kServiceUser = "10002:10002";

std::string proc_status(int pid, const std::string& key) {
  std::ifstream file("/proc/" + std::to_string(pid) + "/status");
  std::string line;
  while (std::getline(file, line)) {
    if (line.starts_with(key + ":")) {
      const auto at = line.find_first_not_of(" \t", key.size() + 1);
      return at == std::string::npos ? "" : line.substr(at);
    }
  }
  return "missing";
}

class Container : public test::EndToEnd {
 protected:
  void SetUp() override {
    if (std::getenv("UBOS_CONTAINER_TEST") == nullptr) {
      GTEST_SKIP() << "runs in a container, see container_check.sh";
    }
    test::EndToEnd::SetUp();
    // The fake server is on the loopback interface, so that is where the
    // network has to fail.
    write_config({{"service_user", kServiceUser}, {"network_interface", "lo"}});
  }
  void start_and_deploy() {
    start_agent();
    ASSERT_TRUE(fleet.wait_session());
    auto entry = test_service_entry("svc", {"--read-file-denied"}, {"sensor-sim"});
    const auto release =
        test::make_release(key, "1.0.0", json::array({test_service_entry("sensor-sim"), entry}));
    fleet.add_artifact(release);
    deploy(release, "a");
    const auto result = fleet.wait_result("a");
    ASSERT_TRUE(result.has_value());
    ASSERT_EQ(result->state(), pb::COMMAND_SUCCEEDED) << result->message();
  }
  void send_fault(pb::InjectFault::Kind kind, std::uint32_t magnitude, std::int64_t duration) {
    pb::Command command;
    command.set_command_id("fault");
    auto& fault = *command.mutable_inject_fault();
    fault.set_experiment_id("exp");
    fault.set_kind(kind);
    fault.set_magnitude(magnitude);
    fault.set_duration_ms(duration);
    EXPECT_TRUE(fleet.send(command));
  }
  pb::CommandUpdate inject(pb::InjectFault::Kind kind, std::uint32_t magnitude,
                           std::int64_t duration) {
    send_fault(kind, magnitude, duration);
    return fleet.wait_result("fault").value_or(pb::CommandUpdate());
  }
  // Runs without the agent; tells whether a rule was still there.
  static std::string clear_rule() {
    auto process = ChildProcess::spawn({.executable = UBOS_TEST_BIN_DIR "/ubos-netfault",
                                        .args = {"clear", "--interface", "lo"},
                                        .env = {},
                                        .identity = std::nullopt,
                                        .oom_score_adj = std::nullopt});
    process.wait(Millis(5000));
    std::string output(256, '\0');
    const auto size = ::read(process.out().get(), output.data(), output.size());
    output.resize(size > 0 ? static_cast<std::size_t>(size) : 0);
    return output;
  }
};

TEST_F(Container, ServicesAreUnprivileged) {
  start_and_deploy();
  const auto state = status();
  for (const auto& service : state["services"]) {
    const int pid = service["pid"].get<int>();
    EXPECT_EQ(proc_status(pid, "Uid"), "10002\t10002\t10002\t10002");
    EXPECT_EQ(proc_status(pid, "Gid"), "10002\t10002\t10002\t10002");
    EXPECT_EQ(proc_status(pid, "Groups"), "10002 ");
    for (const auto* set : {"CapInh", "CapPrm", "CapEff", "CapAmb"}) {
      EXPECT_EQ(proc_status(pid, set), "0000000000000000") << set;
    }
    EXPECT_EQ(proc_status(pid, "NoNewPrivs"), "1");
  }
  pb::Command logs;
  logs.set_command_id("logs");
  logs.mutable_get_logs()->set_service("svc");
  ASSERT_TRUE(fleet.send(logs));
  const auto result = fleet.wait_result("logs");
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(std::any_of(result->log_lines().begin(), result->log_lines().end(),
                          [](const auto& line) { return line.ends_with("identity denied"); }))
      << result->ShortDebugString();

  int agent_pid = 0;
  for (const auto& process : state["processes"]) {
    if (process["role"] == "agent") agent_pid = process["pid"].get<int>();
  }
  // KILL 5, SETGID 6, SETUID 7
  EXPECT_EQ(proc_status(agent_pid, "CapEff"), "00000000000000e0");
}

TEST_F(Container, NetworkLossIsDetectedSurvivedAndEndsByItself) {
  start_and_deploy();
  send_fault(pb::InjectFault::NETWORK_LOSS, 100, 8000);
  // Keepalive 2 s with a timeout of 2 s.
  EXPECT_TRUE(test::eventually([&] { return status()["connected"] == false; }, Millis(5000)));
  // The answer is lost with the network and arrives after the reconnect.
  const auto reply = fleet.wait_result("fault");
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(reply->state(), pb::COMMAND_SUCCEEDED) << reply->message();
  const auto back = fleet.wait_event("agent.reconnected", Millis(30000));
  ASSERT_TRUE(back.has_value());
  const auto cleared = fleet.wait_event("fault.cleared");
  ASSERT_TRUE(cleared.has_value());
  EXPECT_EQ(cleared->experiment_id(), "exp");
  EXPECT_TRUE(fleet.wait_event("fault.injected").has_value());
  EXPECT_NE(clear_rule().find("nothing"), std::string::npos);
  EXPECT_EQ(status()["services"][0]["restarts"], 0);
}

TEST_F(Container, NetworkDelayShowsInTheRoundTripTime) {
  start_and_deploy();
  EXPECT_EQ(inject(pb::InjectFault::NETWORK_DELAY, 200, 5000).state(), pb::COMMAND_SUCCEEDED);
  EXPECT_TRUE(test::eventually([&] { return status()["rtt_us"].get<long>() >= 200000; }));
  EXPECT_TRUE(fleet.wait_event("fault.cleared").has_value());
  EXPECT_TRUE(test::eventually([&] { return status()["rtt_us"].get<long>() < 100000; }));
}

TEST_F(Container, NetworkFaultEndsEvenWhenTheAgentIsKilled) {
  start_and_deploy();
  EXPECT_EQ(inject(pb::InjectFault::NETWORK_DELAY, 50, 3000).state(), pb::COMMAND_SUCCEEDED);
  kill_agent();
  std::this_thread::sleep_for(Millis(4000));
  EXPECT_NE(clear_rule().find("nothing"), std::string::npos);
}

TEST_F(Container, RestartedAgentClearsALeftoverRule) {
  start_and_deploy();
  EXPECT_EQ(inject(pb::InjectFault::NETWORK_DELAY, 50, 60000).state(), pb::COMMAND_SUCCEEDED);
  kill_agent();
  fleet.forget_messages();
  start_agent();
  EXPECT_TRUE(fleet.wait_event("fault.cleared").has_value());
  EXPECT_NE(clear_rule().find("nothing"), std::string::npos);
}

TEST_F(Container, StressRunsUnprivilegedAndEnds) {
  start_and_deploy();
  EXPECT_EQ(inject(pb::InjectFault::MEMORY_PRESSURE, 64, 3000).state(), pb::COMMAND_SUCCEEDED);
  int stress = 0;
  EXPECT_TRUE(test::eventually([&] {
    const auto state = status();
    for (const auto& process : state["processes"]) {
      if (process["role"] == "helper" && process["rss_bytes"].get<long>() > (60L << 20U)) {
        stress = process["pid"].get<int>();
      }
    }
    return stress != 0;
  }));
  EXPECT_EQ(proc_status(stress, "Uid"), "10002\t10002\t10002\t10002");
  EXPECT_TRUE(fleet.wait_event("fault.cleared").has_value());
  EXPECT_FALSE(fs::exists("/proc/" + std::to_string(stress)));
}

}  // namespace
}  // namespace ubos
