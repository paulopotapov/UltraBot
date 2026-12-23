#pragma once

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>

#include "crypto.hpp"
#include "fake_fleet.hpp"
#include "support.hpp"
#include "ubos/child_process.hpp"
#include "ubos/unix_socket.hpp"

namespace ubos::test {

namespace fs = std::filesystem;
using nlohmann::json;

// The real ubos-agent program as a child process, talking to a fake server.
class EndToEnd : public ::testing::Test {
 protected:
  void SetUp() override {
    // Reachable for services that run as another user.
    fs::permissions(dir.path(), static_cast<fs::perms>(0755));
    key.trust_in(dir.path() / "keys");
    std::ofstream(dir.path() / "ca.crt") << fleet.ca_pem();
    put_token("token-1");
    fleet.add_token("token-1");
    write_config(json::object());
  }
  void TearDown() override {
    if (agent) stop_agent();
    const auto log = file_content(dir.path() / "agent.log");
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
  Release release(const std::string& version, const std::vector<std::string>& args = {}) {
    auto made = make_release(key, version,
                                   json::array({test_service_entry("sensor-sim"),
                                                test_service_entry("svc", args, {"sensor-sim"})}));
    fleet.add_artifact(made);
    return made;
  }
  void deploy(const Release& r, const std::string& id) {
    ASSERT_TRUE(fleet.send(deploy_command(r, id, "dep-" + id)));
  }
  void deploy_and_expect_success(const std::string& version, const std::string& id) {
    deploy(release(version), id);
    const auto result = fleet.wait_result(id);
    ASSERT_TRUE(result.has_value());
    ASSERT_EQ(result->state(), pb::COMMAND_SUCCEEDED) << result->message();
  }

  TempDir dir;
  SigningKey key;
  FakeFleet fleet;
  std::optional<ChildProcess> agent;
};

}  // namespace ubos::test
