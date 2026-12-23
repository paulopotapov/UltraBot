#include "commands.hpp"

#include <gtest/gtest.h>

#include "device.hpp"
#include "limits.hpp"

namespace ubos {
namespace {

using nlohmann::json;
using test::test_service_entry;

class CommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    key.trust_in(dir.path() / "keys");
    open();
    const auto one = release("1.0.0");
    ASSERT_EQ(device->engine->deploy(test::deploy_command(one, "setup", "d0")).state(),
              pb::COMMAND_SUCCEEDED);
  }
  void TearDown() override { close(); }

  test::Release release(const std::string& version) {
    auto made = test::make_release(key, version, json::array({test_service_entry("svc")}));
    source.add(made);
    return made;
  }
  void close() {
    if (device) device->engine->shut_down();
    processor.reset();
    faults.reset();
    device.reset();
  }
  void open() {
    close();
    device = std::make_unique<test::Device>(dir.path(), source);
    faults = std::make_unique<FaultManager>(FaultOptions{.is_virtual = true, .identity = std::nullopt},
                                            *device->supervisor, *device->store,
                                            [](pb::DeviceEvent) {});
    processor = std::make_unique<CommandProcessor>(
        *device->store, *device->supervisor, *device->engine, *faults,
        CommandProcessor::Hooks{.send_now =
                                    [this](const pb::CommandUpdate& u) {
                                      const std::lock_guard lock(mutex);
                                      sent.push_back(u);
                                    },
                                .results_changed = [this] { ++result_signals; },
                                .set_telemetry_interval = [this](Millis v) { interval = v; }});
  }
  static pb::Command service(const std::string& id, pb::ServiceAction::Op op,
                             const std::string& name = "svc") {
    pb::Command command;
    command.set_command_id(id);
    command.set_expires_at_ms(wall_ms() + 60000);
    command.mutable_service()->set_op(op);
    command.mutable_service()->set_service(name);
    return command;
  }
  pb::CommandUpdate finish(const pb::Command& command) {
    processor->submit(command);
    return result(command.command_id());
  }
  pb::CommandUpdate result(const std::string& id) {
    EXPECT_TRUE(test::eventually([&] {
      const auto record = device->store->command(id);
      return record && record->finished();
    }));
    return device->store->command(id)->result;
  }

  test::TempDir dir;
  test::SigningKey key;
  test::FakeSource source;
  std::unique_ptr<test::Device> device;
  std::unique_ptr<FaultManager> faults;
  std::unique_ptr<CommandProcessor> processor;
  std::mutex mutex;
  std::vector<pb::CommandUpdate> sent;
  std::atomic<int> result_signals{0};
  std::atomic<Millis> interval{Millis(0)};
};

TEST_F(CommandTest, DuplicateIsAnsweredNotRepeated) {
  const auto command = service("c1", pb::ServiceAction::RESTART);
  const auto before = device->supervisor->service("svc")->pid;
  EXPECT_EQ(finish(command).state(), pb::COMMAND_SUCCEEDED);
  const auto after = device->supervisor->service("svc")->pid;
  EXPECT_NE(after, before);
  device->store->acknowledge_command("c1");
  for (int i = 0; i < 5; ++i) processor->submit(command);
  std::this_thread::sleep_for(Millis(300));
  EXPECT_EQ(device->supervisor->service("svc")->pid, after);
  // The stored result is offered to the server again.
  EXPECT_EQ(device->store->unacknowledged_results(10).size(), 1U);
}

TEST_F(CommandTest, DuplicateWhileRunningRepeatsAccepted) {
  source.offline = true;
  const auto command = test::deploy_command(release("1.1.0"), "c1", "d1");
  processor->submit(command);
  processor->submit(command);
  {
    const std::lock_guard lock(mutex);
    ASSERT_EQ(sent.size(), 2U);
    EXPECT_EQ(sent[1].state(), pb::COMMAND_ACCEPTED);
  }
  // A service must not be restarted under a running deployment.
  ASSERT_TRUE(test::eventually([&] { return device->engine->busy(); }));
  EXPECT_EQ(finish(service("c2", pb::ServiceAction::RESTART)).state(), pb::COMMAND_FAILED);
  source.offline = false;
  EXPECT_EQ(result("c1").state(), pb::COMMAND_SUCCEEDED);
}

TEST_F(CommandTest, ExpiredUnknownAndMalformedCommands) {
  auto expired = service("late", pb::ServiceAction::STOP);
  expired.set_expires_at_ms(wall_ms() - 1);
  EXPECT_EQ(finish(expired).state(), pb::COMMAND_REJECTED);
  pb::Command empty;
  empty.set_command_id("empty");
  EXPECT_EQ(finish(empty).state(), pb::COMMAND_REJECTED);
  EXPECT_EQ(finish(service("ghost", pb::ServiceAction::STOP, "ghost")).state(),
            pb::COMMAND_REJECTED);
  EXPECT_EQ(finish(service("op", pb::ServiceAction::OP_UNSPECIFIED)).state(),
            pb::COMMAND_REJECTED);
  processor->submit(service("bad id;", pb::ServiceAction::STOP));
  EXPECT_FALSE(device->store->command("bad id;").has_value());
  EXPECT_TRUE(device->healthy());
}

TEST_F(CommandTest, ExpiryIsJudgedByTheClockOfTheServer) {
  // This device is five minutes ahead: the command is new, not expired.
  const auto server_now = wall_ms() - 300000;
  auto command = service("fresh", pb::ServiceAction::RESTART);
  command.set_expires_at_ms(server_now + 60000);
  processor->submit(command, server_now);
  EXPECT_EQ(result("fresh").state(), pb::COMMAND_SUCCEEDED);
  // Five minutes behind: it has expired although the own clock says otherwise.
  processor->submit(service("late", pb::ServiceAction::STOP), wall_ms() + 300000);
  EXPECT_EQ(result("late").state(), pb::COMMAND_REJECTED);
  EXPECT_EQ(result("late").message(), "command expired before it arrived");
  EXPECT_TRUE(device->healthy());
}

TEST_F(CommandTest, ResultIsStoredAsSoonAsTheStoreWorksAgain) {
  const auto before = device->supervisor->service("svc")->pid;
  processor->submit(service("c1", pb::ServiceAction::RESTART));
  {
    const test::DatabaseLock lock(dir.path() / "state/agent.db");
    std::this_thread::sleep_for(Millis(7000));  // several failed attempts
    EXPECT_FALSE(device->store->command("c1")->finished());
  }
  EXPECT_EQ(result("c1").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_NE(device->supervisor->service("svc")->pid, before);
}

TEST_F(CommandTest, StopIsRememberedAndStartClearsIt) {
  EXPECT_EQ(finish(service("c1", pb::ServiceAction::STOP)).state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(operator_stopped(*device->store).count("svc"), 1U);
  EXPECT_EQ(finish(service("c2", pb::ServiceAction::START)).state(), pb::COMMAND_SUCCEEDED);
  EXPECT_TRUE(operator_stopped(*device->store).empty());
  EXPECT_TRUE(device->healthy());
}

TEST_F(CommandTest, LogsAreCappedAndPrintable) {
  pb::Command command;
  command.set_command_id("logs");
  command.mutable_get_logs()->set_service("svc");
  command.mutable_get_logs()->set_max_lines(100000);
  const auto update = finish(command);
  EXPECT_EQ(update.state(), pb::COMMAND_SUCCEEDED);
  EXPECT_GE(update.log_lines_size(), 2);
  EXPECT_LE(update.log_lines_size(), 500);
}

TEST_F(CommandTest, SettingsAllowlist) {
  const auto set = [&](const std::string& id, const std::string& key_name,
                       const std::string& value) {
    pb::Command command;
    command.set_command_id(id);
    (*command.mutable_set_config()->mutable_values())[key_name] = value;
    return finish(command).state();
  };
  EXPECT_EQ(set("a", "telemetry_interval_ms", "5000"), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(interval.load(), Millis(5000));
  EXPECT_EQ(device->store->get("config.telemetry_interval_ms"), "5000");
  EXPECT_EQ(set("b", "telemetry_interval_ms", "1"), pb::COMMAND_REJECTED);
  EXPECT_EQ(set("c", "telemetry_interval_ms", "5000x"), pb::COMMAND_REJECTED);
  EXPECT_EQ(set("d", "virtual", "true"), pb::COMMAND_REJECTED);
  EXPECT_EQ(set("e", "log_level", "trace"), pb::COMMAND_REJECTED);
  EXPECT_EQ(set("f", "log_level", "info"), pb::COMMAND_SUCCEEDED);
}

TEST_F(CommandTest, RestartSettlesCommandsAndContinuesDeployments) {
  // What a crash leaves: accepted commands without a result.
  const auto deploy = test::deploy_command(release("1.1.0"), "dep", "d1");
  const auto restart = service("res", pb::ServiceAction::RESTART);
  for (const auto& command : {deploy, restart}) {
    pb::CommandUpdate accepted;
    accepted.set_command_id(command.command_id());
    accepted.set_state(pb::COMMAND_ACCEPTED);
    device->store->insert_command(command, accepted);
  }
  open();
  device->engine->boot();
  processor->resume();
  EXPECT_EQ(result("res").state(), pb::COMMAND_FAILED);
  EXPECT_EQ(result("dep").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(device->releases->current(), "1.1.0");
}

TEST_F(CommandTest, RollbackEndsARunningDeployment) {
  const auto slow = test::make_release(
      key, "1.1.0", json::array({test_service_entry("svc", {"--healthy-after=60000"})}));
  source.add(slow);
  processor->submit(test::deploy_command(slow, "dep", "d1", 60000));
  ASSERT_TRUE(test::eventually([&] {
    const auto active = device->engine->active_update();
    return active && active->phase() == pb::DEPLOY_HEALTH_CHECK;
  }));
  pb::Command rollback;
  rollback.set_command_id("back");
  rollback.mutable_rollback()->set_deployment_id("d1");
  EXPECT_EQ(finish(rollback).state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(result("dep").state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->releases->current(), "1.0.0");
  EXPECT_TRUE(device->healthy());
}

TEST_F(CommandTest, FullQueueLeavesCommandsUnrecorded) {
  source.offline = true;
  const auto next = release("1.1.0");
  for (int i = 0; i < 40; ++i) {
    processor->submit(
        test::deploy_command(next, "q" + std::to_string(i), "d" + std::to_string(i)));
  }
  EXPECT_TRUE(device->store->command("q0").has_value());
  EXPECT_FALSE(device->store->command("q39").has_value());
}

}  // namespace
}  // namespace ubos
