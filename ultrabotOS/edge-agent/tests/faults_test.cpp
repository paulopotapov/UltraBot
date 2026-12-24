#include "faults.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <fstream>
#include <map>

#include "device.hpp"
#include "limits.hpp"
#include "sensor_monitor.hpp"

namespace ubos {
namespace {

using nlohmann::json;
using test::test_service_entry;

class FaultTest : public ::testing::Test {
 protected:
  void SetUp() override {
    key.trust_in(dir.path() / "keys");
    device = std::make_unique<test::Device>(dir.path(), source);
    const auto release = test::make_release(
        key, "1.0.0",
        json::array({test_service_entry("svc"), test_service_entry("sensor-sim")}));
    source.add(release);
    ASSERT_EQ(device->engine->deploy(test::deploy_command(release, "a", "d")).state(),
              pb::COMMAND_SUCCEEDED);
    open(true);
  }
  void open(bool is_virtual, const std::filesystem::path& netfault = UBOS_TEST_BIN_DIR
                             "/ubos-netfault") {
    faults.reset();
    faults = std::make_unique<FaultManager>(
        FaultOptions{.is_virtual = is_virtual,
                     .netfault = netfault,
                     .stress = std::string(UBOS_TEST_BIN_DIR) + "/ubos-stress",
                     .interface = "lo",  // exists on every machine
                     .identity = std::nullopt},
        *device->supervisor, *device->store,
        [this](pb::DeviceEvent event) { device->outbox->add(std::move(event)); });
  }
  static pb::InjectFault request(pb::InjectFault::Kind kind, std::int64_t duration,
                                 std::uint32_t magnitude = 0, const std::string& service = "") {
    pb::InjectFault r;
    r.set_experiment_id("exp");
    r.set_kind(kind);
    r.set_duration_ms(duration);
    r.set_magnitude(magnitude);
    r.set_service(service);
    return r;
  }
  std::vector<pb::DeviceEvent> events(const std::string& kind) {
    device->outbox->flush();
    std::vector<pb::DeviceEvent> result;
    for (const auto& stored : device->store->events_after(0, 1000)) {
      if (stored.event.kind() == kind) result.push_back(stored.event);
    }
    return result;
  }
  // Stands in for ubos-netfault. It cannot remove the rule while `broken` exists.
  std::filesystem::path fake_netfault() {
    const auto script = dir.path() / "netfault";
    std::ofstream(script) << "#!/bin/sh\n"
                          << "if [ $1 = apply ]; then echo applied; exec /bin/sleep 60; fi\n"
                          << "[ -e " << broken.string() << " ] || exit 0\n"
                          << "echo rule is stuck >&2; exit 1\n";
    std::filesystem::permissions(script, std::filesystem::perms::owner_all);
    std::ofstream(broken) << "";
    return script;
  }
  bool cleared() {
    return test::eventually([&] { return !events("fault.cleared").empty(); });
  }

  test::TempDir dir;
  std::filesystem::path broken = dir.path() / "broken";
  test::SigningKey key;
  test::FakeSource source;
  std::unique_ptr<test::Device> device;
  std::unique_ptr<FaultManager> faults;
};

TEST_F(FaultTest, RealDevicesRefuseEveryFault) {
  open(false);
  const auto pid = device->supervisor->service("svc")->pid;
  for (int kind = pb::InjectFault::PROCESS_KILL; kind <= pb::InjectFault::SENSOR_DISCONNECT;
       ++kind) {
    const auto outcome =
        faults->inject(request(static_cast<pb::InjectFault::Kind>(kind), 100, 10, "svc"));
    EXPECT_EQ(outcome.state, pb::COMMAND_REJECTED) << kind;
  }
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
  EXPECT_TRUE(events("fault.injected").empty());
}

TEST_F(FaultTest, LimitsAreEnforced) {
  using F = pb::InjectFault;
  const std::vector<pb::InjectFault> bad{
      request(F::PROCESS_KILL, 0, 0, "svc"),   request(F::PROCESS_KILL, 120001, 0, "svc"),
      request(F::PROCESS_KILL, 100),           request(F::PROCESS_KILL, 100, 0, "../x"),
      request(F::NETWORK_DELAY, 100, 5001),    request(F::NETWORK_DELAY, 100, 0),
      request(F::NETWORK_LOSS, 100, 101),      request(F::CPU_STRESS, 100, 201),
      request(F::MEMORY_PRESSURE, 100, 257),   request(F::KIND_UNSPECIFIED, 100),
      request(F::PROCESS_KILL, 100, 0, "nope")};
  for (const auto& r : bad) {
    EXPECT_EQ(faults->inject(r).state, pb::COMMAND_REJECTED) << r.ShortDebugString();
  }
  EXPECT_FALSE(faults->active().has_value());
}

TEST_F(FaultTest, KillIsAnnouncedBeforeItsConsequences) {
  ASSERT_EQ(faults->inject(request(pb::InjectFault::PROCESS_KILL, 1000, 0, "svc")).state,
            pb::COMMAND_SUCCEEDED);
  EXPECT_FALSE(faults->active().has_value());
  ASSERT_TRUE(test::eventually([&] { return !events("service.recovered").empty(); }));
  device->outbox->flush();
  std::vector<std::string> kinds;
  for (const auto& stored : device->store->events_after(0, 1000)) {
    if (stored.event.experiment_id() == "exp") kinds.push_back(stored.event.kind());
  }
  ASSERT_FALSE(kinds.empty());
  EXPECT_EQ(kinds.front(), "fault.injected");
  const auto injected = events("fault.injected").at(0);
  EXPECT_EQ(injected.attrs().at("kind"), "process_kill");
  EXPECT_EQ(injected.attrs().at("duration_ms"), "1000");
  EXPECT_EQ(injected.attrs().at("at_ms"), std::to_string(injected.at_ms()));
  const auto recovered = events("service.recovered").at(0);
  EXPECT_EQ(recovered.experiment_id(), "exp");
  EXPECT_TRUE(recovered.attrs().contains("detect_ms"));
  EXPECT_TRUE(recovered.attrs().contains("down_ms"));
}

TEST_F(FaultTest, LongHangIsReplacedByTheWatchdog) {
  const auto pid = device->supervisor->service("svc")->pid;
  ASSERT_EQ(faults->inject(request(pb::InjectFault::PROCESS_HANG, 60000, 0, "svc")).state,
            pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(faults->inject(request(pb::InjectFault::CPU_STRESS, 100, 10)).state,
            pb::COMMAND_REJECTED);  // one at a time
  ASSERT_TRUE(cleared());
  EXPECT_NE(events("fault.cleared").at(0).message().find("replaced"), std::string::npos);
  ASSERT_TRUE(test::eventually([&] { return device->healthy(); }));
  EXPECT_NE(device->supervisor->service("svc")->pid, pid);
}

TEST_F(FaultTest, ShortHangContinuesTheSameProcess) {
  const auto pid = device->supervisor->service("svc")->pid;
  ASSERT_EQ(faults->inject(request(pb::InjectFault::PROCESS_HANG, 100, 0, "svc")).state,
            pb::COMMAND_SUCCEEDED);
  ASSERT_TRUE(cleared());
  EXPECT_NE(events("fault.cleared").at(0).message().find("continued"), std::string::npos);
  std::this_thread::sleep_for(Millis(700));
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
  EXPECT_TRUE(events("service.exited").empty());
}

TEST_F(FaultTest, CancelContinuesAHungProcess) {
  const auto pid = device->supervisor->service("svc")->pid;
  ASSERT_EQ(faults->inject(request(pb::InjectFault::PROCESS_HANG, 60000, 0, "svc")).state,
            pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(faults->cancel("someone else").message, "no such fault is active");
  EXPECT_TRUE(faults->active().has_value());
  EXPECT_EQ(faults->cancel("exp").state, pb::COMMAND_SUCCEEDED);
  EXPECT_FALSE(faults->active().has_value());
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
}

TEST_F(FaultTest, StressEndsByItself) {
  for (const auto& r : {request(pb::InjectFault::CPU_STRESS, 300, 50),
                        request(pb::InjectFault::MEMORY_PRESSURE, 300, 16)}) {
    const auto before = events("fault.cleared").size();
    const auto begin = std::chrono::steady_clock::now();
    ASSERT_EQ(faults->inject(r).state, pb::COMMAND_SUCCEEDED);
    ASSERT_TRUE(test::eventually([&] { return events("fault.cleared").size() > before; }));
    EXPECT_GE(std::chrono::steady_clock::now() - begin, Millis(290));
    EXPECT_NE(events("fault.cleared").back().message().find("duration is over"), std::string::npos);
  }
}

TEST_F(FaultTest, SensorDisconnectIsSeenAndEnds) {
  SensorMonitor monitor(*device->supervisor,
                        [this](pb::DeviceEvent event) { device->outbox->add(std::move(event)); });
  EXPECT_EQ(monitor.poll("").size(), 1U);
  ASSERT_EQ(faults->inject(request(pb::InjectFault::SENSOR_DISCONNECT, 400)).state,
            pb::COMMAND_SUCCEEDED);
  EXPECT_TRUE(monitor.poll("exp").empty());
  EXPECT_TRUE(monitor.disconnected());
  ASSERT_TRUE(test::eventually([&] { return !monitor.poll("").empty(); }));
  EXPECT_EQ(events("sensor.disconnected").at(0).experiment_id(), "exp");
  const auto back = events("sensor.reconnected").at(0);
  EXPECT_EQ(back.experiment_id(), "exp");
  EXPECT_GE(std::stoi(back.attrs().at("down_ms")), 300);
  EXPECT_TRUE(cleared());
}

TEST_F(FaultTest, UnfinishedFaultIsReportedAfterARestart) {
  ASSERT_EQ(faults->inject(request(pb::InjectFault::CPU_STRESS, 60000, 10)).state,
            pb::COMMAND_SUCCEEDED);
  const auto stored = device->store->get("active_fault");
  ASSERT_TRUE(stored.has_value());
  faults.reset();
  EXPECT_EQ(events("fault.cleared").size(), 1U);
  EXPECT_FALSE(device->store->get("active_fault").has_value());
  device->store->set("active_fault", *stored);  // as a killed agent leaves it
  open(true);
  faults->clear_leftovers();
  EXPECT_EQ(events("fault.cleared").size(), 2U);
  EXPECT_FALSE(device->store->get("active_fault").has_value());
}

TEST_F(FaultTest, EndIsReportedAlthoughTheRecordCannotBeErased) {
  ASSERT_EQ(faults->inject(request(pb::InjectFault::CPU_STRESS, 200, 10)).state,
            pb::COMMAND_SUCCEEDED);
  device->outbox->flush();
  {
    const test::DatabaseLock full_disk(dir.path() / "state/agent.db");
    ASSERT_TRUE(test::eventually([&] { return !faults->active().has_value(); }));
    std::this_thread::sleep_for(Millis(2500));
  }
  EXPECT_TRUE(cleared());
  EXPECT_TRUE(test::eventually([&] { return !device->store->get("active_fault").has_value(); }));
  EXPECT_EQ(events("fault.cleared").size(), 1U);
}

TEST_F(FaultTest, NetworkFaultIsClearedOnlyWhenTheRuleIsGone) {
  open(true, fake_netfault());
  ASSERT_EQ(faults->inject(request(pb::InjectFault::NETWORK_DELAY, 200, 100)).state,
            pb::COMMAND_SUCCEEDED);
  std::this_thread::sleep_for(Millis(1000));
  EXPECT_TRUE(faults->active().has_value());
  EXPECT_TRUE(events("fault.cleared").empty());
  const auto refused = faults->cancel("exp");
  EXPECT_EQ(refused.state, pb::COMMAND_FAILED);
  EXPECT_NE(refused.message.find("rule is stuck"), std::string::npos) << refused.message;
  EXPECT_TRUE(events("fault.cleared").empty());
  std::filesystem::remove(broken);
  ASSERT_TRUE(cleared());
  EXPECT_EQ(events("fault.cleared").size(), 1U);
  EXPECT_NE(events("fault.cleared")[0].message().find("duration is over"), std::string::npos);
  EXPECT_FALSE(faults->active().has_value());
}

TEST_F(FaultTest, SlowNetworkHelperLeavesNoRule) {
  const auto script = dir.path() / "slow";
  const auto rule = dir.path() / "rule";
  std::ofstream(script) << "#!/bin/sh\n"
                        << "if [ $1 = apply ]; then trap '' TERM; touch " << rule.string()
                        << "; exec /bin/sleep 60; fi\n"
                        << "[ -e " << broken.string() << " ] && { echo rule is stuck >&2; exit 1; }\n"
                        << "rm -f " << rule.string() << "\n";
  std::filesystem::permissions(script, std::filesystem::perms::owner_all);
  open(true, script);
  auto outcome = faults->inject(request(pb::InjectFault::NETWORK_LOSS, 60000));
  EXPECT_EQ(outcome.state, pb::COMMAND_FAILED);
  EXPECT_FALSE(std::filesystem::exists(rule));
  EXPECT_FALSE(faults->active().has_value());
  EXPECT_FALSE(device->store->get("active_fault").has_value());
  EXPECT_TRUE(events("fault.injected").empty());

  // The rule cannot be removed: the fault is reported until that has worked.
  std::ofstream(broken) << "";
  outcome = faults->inject(request(pb::InjectFault::NETWORK_LOSS, 60000));
  EXPECT_EQ(outcome.state, pb::COMMAND_FAILED);
  EXPECT_NE(outcome.message.find("rule is stuck"), std::string::npos) << outcome.message;
  EXPECT_TRUE(faults->active().has_value());
  EXPECT_EQ(events("fault.injected").size(), 1U);
  EXPECT_TRUE(events("fault.cleared").empty());
  std::filesystem::remove(broken);
  EXPECT_TRUE(cleared());
  EXPECT_FALSE(std::filesystem::exists(rule));
}

TEST_F(FaultTest, LeftoverNetworkFaultIsClearedOnlyWhenTheRuleIsGone) {
  open(true, fake_netfault());
  device->store->set("active_fault",
                     base64_encode(request(pb::InjectFault::NETWORK_LOSS, 60000).SerializeAsString()));
  faults->clear_leftovers();
  std::this_thread::sleep_for(Millis(700));
  EXPECT_TRUE(events("fault.cleared").empty());
  // Nor by an agent that stops while the rule is still there.
  faults.reset();
  EXPECT_TRUE(events("fault.cleared").empty());
  EXPECT_TRUE(device->store->get("active_fault").has_value());
  open(true, dir.path() / "netfault");
  faults->clear_leftovers();
  std::filesystem::remove(broken);
  EXPECT_TRUE(cleared());
  EXPECT_TRUE(test::eventually([&] { return !device->store->get("active_fault").has_value(); }));
}

TEST_F(FaultTest, CancelledSensorFaultNeedsAnAnswer) {
  ASSERT_EQ(faults->inject(request(pb::InjectFault::SENSOR_DISCONNECT, 60000)).state,
            pb::COMMAND_SUCCEEDED);
  const auto pid = device->supervisor->service("sensor-sim")->pid;
  ASSERT_TRUE(device->supervisor->signal_if("sensor-sim", pid, SIGSTOP));
  EXPECT_EQ(faults->cancel("exp").state, pb::COMMAND_FAILED);
  EXPECT_TRUE(events("fault.cleared").empty());
  // The watchdog replaces the process, and the new one answers.
  EXPECT_TRUE(cleared());
  EXPECT_NE(device->supervisor->service("sensor-sim")->pid, pid);
}

TEST_F(FaultTest, NetworkFaultWithoutPrivilegeFailsCleanly) {
  if (::geteuid() == 0) GTEST_SKIP() << "covered by the container check";
  const auto outcome = faults->inject(request(pb::InjectFault::NETWORK_LOSS, 1000, 100));
  EXPECT_EQ(outcome.state, pb::COMMAND_FAILED);
  EXPECT_NE(outcome.message.find("CAP_NET_ADMIN"), std::string::npos) << outcome.message;
  EXPECT_FALSE(faults->active().has_value());
  EXPECT_TRUE(events("fault.injected").empty());
}

}  // namespace
}  // namespace ubos
