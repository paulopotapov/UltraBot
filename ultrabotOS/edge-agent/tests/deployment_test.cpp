#include "deployment.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <set>
#include <thread>

#include "device.hpp"
#include "limits.hpp"

namespace ubos {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using test::Device;
using test::FakeSource;
using test::make_release;
using test::Release;
using test::SimulatedCrash;
using test::test_service_entry;

class DeploymentTest : public ::testing::Test {
 protected:
  DeploymentTest() { key.trust_in(dir.path() / "keys"); }

  Release release(const std::string& version, const std::vector<std::string>& args = {}) {
    auto made = make_release(key, version, json::array({test_service_entry("svc", args)}));
    source.add(made);
    return made;
  }
  void open(std::function<void(std::string_view)> checkpoint = nullptr,
            std::function<std::int64_t()> wall_clock = wall_ms) {
    device.reset();
    device = std::make_unique<Device>(dir.path(), source, std::move(checkpoint),
                                      std::move(wall_clock));
  }
  // Recorded before and after, as the command processor does it.
  pb::CommandUpdate execute(const pb::Command& command) {
    pb::CommandUpdate accepted;
    accepted.set_command_id(command.command_id());
    accepted.set_state(pb::COMMAND_ACCEPTED);
    device->store->insert_command(command, accepted);
    const auto result = command.has_deploy() ? device->engine->deploy(command)
                                             : device->engine->rollback(command);
    device->store->finish_command(result);
    return result;
  }
  pb::CommandUpdate deploy(const Release& r, const std::string& id,
                           const std::string& deployment_id = "") {
    return execute(test::deploy_command(r, id, deployment_id.empty() ? "dep-" + id : deployment_id));
  }
  pb::CommandUpdate rollback(const std::string& id, const std::string& deployment_id) {
    pb::Command command;
    command.set_command_id(id);
    command.mutable_rollback()->set_deployment_id(deployment_id);
    command.mutable_rollback()->set_reason("operator");
    return execute(command);
  }
  void expect_versions(const std::string& current, const std::string& previous) {
    EXPECT_EQ(device->releases->current(), current);
    EXPECT_EQ(device->releases->previous(), previous);
  }

  test::TempDir dir;
  test::SigningKey key;
  FakeSource source;
  std::unique_ptr<Device> device;
};

TEST_F(DeploymentTest, FirstInstallThenUpdateThenPrune) {
  open();
  auto result = deploy(release("1.0.0"), "a");
  EXPECT_EQ(result.state(), pb::COMMAND_SUCCEEDED) << result.message();
  expect_versions("1.0.0", "");
  EXPECT_EQ(device->phases(),
            (std::vector<pb::DeploymentPhase>{pb::DEPLOY_VERIFYING, pb::DEPLOY_DOWNLOADING,
                                              pb::DEPLOY_INSTALLING, pb::DEPLOY_SWITCHING,
                                              pb::DEPLOY_HEALTH_CHECK, pb::DEPLOY_SUCCEEDED}));
  EXPECT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.1.0", "1.0.0");
  EXPECT_EQ(device->running_version(), "1.1.0");
  EXPECT_EQ(deploy(release("1.2.0"), "c").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.2.0", "1.1.0");
  EXPECT_EQ(device->releases->installed(), (std::vector<std::string>{"1.1.0", "1.2.0"}));
  EXPECT_TRUE(fs::is_empty(dir.path() / "state/staging"));
  EXPECT_FALSE(device->engine->busy());
}

TEST_F(DeploymentTest, RejectsBeforeTouchingAnything) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto pid = device->supervisor->service("svc")->pid;
  const int fetches = source.fetches;
  const auto rejected = [&](const Release& r, const std::string& id, const std::string& reason) {
    const auto result = deploy(r, id);
    EXPECT_EQ(result.state(), pb::COMMAND_REJECTED);
    EXPECT_NE(result.message().find(reason), std::string::npos) << result.message();
    EXPECT_EQ(device->phases().back(), pb::DEPLOY_REJECTED);
  };
  auto bad_signature = release("1.1.0");
  bad_signature.manifest += " ";
  rejected(bad_signature, "b", "signature");
  const test::SigningKey stranger;
  rejected(make_release(stranger, "1.1.0", json::array({test_service_entry("svc")})), "c",
           "not trusted");
  const auto services = json::array({test_service_entry("svc")});
  rejected(make_release(key, "1.1.0", services, [](json& m) { m["arch"] = "riscv64"; }), "d",
           "built for");
  rejected(make_release(key, "1.1.0", services, [](json& m) { m["profiles"] = {"other"}; }), "e",
           "profile");
  rejected(make_release(key, "1.1.0", services, [](json& m) { m["min_agent_version"] = "9.0.0"; }),
           "f", "agent");
  rejected(make_release(key, "1.0.0", services, [](json& m) { m["notes"] = "changed"; }), "g",
           "different content");
  EXPECT_EQ(source.fetches, fetches);
  expect_versions("1.0.0", "");
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
}

TEST_F(DeploymentTest, CorruptedDownloadIsRejected) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  source.corrupt = true;
  const auto result = deploy(release("1.1.0"), "b");
  EXPECT_EQ(result.state(), pb::COMMAND_REJECTED);
  EXPECT_NE(result.message().find("checksum"), std::string::npos);
  expect_versions("1.0.0", "");
  EXPECT_TRUE(device->healthy());
  source.corrupt = false;
  EXPECT_EQ(deploy(release("1.1.0"), "c").state(), pb::COMMAND_SUCCEEDED);
}

TEST_F(DeploymentTest, AlreadyInstalledVersionIsStillDownloadedAndChecked) {
  open();
  const auto one = release("1.0.0");
  ASSERT_EQ(deploy(one, "a").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  source.corrupt = true;
  EXPECT_EQ(deploy(one, "c").state(), pb::COMMAND_REJECTED);
  expect_versions("1.1.0", "1.0.0");
  source.corrupt = false;
  EXPECT_EQ(deploy(one, "d").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.0.0", "1.1.0");
}

TEST_F(DeploymentTest, ResumesAnInterruptedTransfer) {
  open();
  source.chunk = 1000;
  source.break_after = 20000;
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(source.fetches, 2);
  EXPECT_EQ(source.last_offset, 20000U);
}

TEST_F(DeploymentTest, DamagedPartialFileIsDownloadedAgain) {
  open();
  const auto one = release("1.0.0");
  std::ofstream(dir.path() / "state/staging" / (one.sha256 + ".part"))
      << std::string(5000, 'z');
  EXPECT_EQ(deploy(one, "a").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(source.fetches, 2);
  EXPECT_EQ(source.last_offset, 0U);
}

TEST_F(DeploymentTest, ServerCannotSendMoreThanAnnounced) {
  open();
  source.extra = "more";
  EXPECT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_REJECTED);
  source.extra.clear();
  source.shift = 7;
  EXPECT_EQ(deploy(release("1.0.0"), "b").state(), pb::COMMAND_REJECTED);
}

TEST_F(DeploymentTest, UnavailableArtifactFailsWithoutChange) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  source.refuse = true;
  auto result = deploy(release("1.1.0"), "b");
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_NE(result.message().find("did not change"), std::string::npos);
  source.refuse = false;
  source.offline = true;
  result = deploy(release("1.1.0"), "c");  // gives up after download_patience
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  expect_versions("1.0.0", "");
  EXPECT_TRUE(device->healthy());
}

TEST_F(DeploymentTest, MaliciousArchiveInSignedReleaseIsRejected) {
  open();
  auto evil = make_release(key, "1.0.0", json::array({test_service_entry("svc")}), [&](json& m) {
    const auto artifact = test::make_tar_gz(
        {{.path = "../../../../tmp/evil", .content = "x", .link = ""}});
    m["artifact"] = {{"sha256", sha256_hex(artifact)}, {"size", artifact.size()}};
    source.artifacts[sha256_hex(artifact)] = artifact;
  });
  const auto result = deploy(evil, "a");
  EXPECT_EQ(result.state(), pb::COMMAND_REJECTED);
  EXPECT_NE(result.message().find("unsafe"), std::string::npos);
  EXPECT_TRUE(device->releases->installed().empty());
}

TEST_F(DeploymentTest, MissingExecutableIsRejected) {
  open();
  auto entry = test_service_entry("svc");
  entry["exec"] = "bin/other";
  const auto r = make_release(key, "1.0.0", json::array({entry}));
  source.add(r);
  EXPECT_EQ(deploy(r, "a").state(), pb::COMMAND_REJECTED);
}

TEST_F(DeploymentTest, UnhealthyReleaseRollsBack) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  pb::Command command = test::deploy_command(release("1.2.0", {"--fail"}), "c", "dep-c", 1500);
  const auto result = device->engine->deploy(command);
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_NE(result.message().find("version 1.1.0 is running"), std::string::npos);
  EXPECT_EQ(device->phases().back(), pb::DEPLOY_ROLLED_BACK);
  expect_versions("1.1.0", "1.0.0");
  EXPECT_EQ(device->running_version(), "1.1.0");
  EXPECT_EQ(device->releases->installed(), (std::vector<std::string>{"1.0.0", "1.1.0"}));
}

TEST_F(DeploymentTest, CrashLoopRollsBackBeforeTheTimeout) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto begin = std::chrono::steady_clock::now();
  const auto result = device->engine->deploy(
      test::deploy_command(release("1.9.0", {"--exit=1"}), "b", "dep-b", 60000));
  EXPECT_LT(std::chrono::steady_clock::now() - begin, Millis(15000));
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  expect_versions("1.0.0", "");
  EXPECT_EQ(device->running_version(), "1.0.0");
}

TEST_F(DeploymentTest, NonCriticalFailureDoesNotRollBack) {
  open();
  const auto r = make_release(key, "1.0.0",
                              json::array({test_service_entry("svc"),
                                           test_service_entry("extra", {"--exit=1"}, {}, false)}));
  source.add(r);
  EXPECT_EQ(deploy(r, "a").state(), pb::COMMAND_SUCCEEDED);
}

TEST_F(DeploymentTest, FirstInstallFailureStopsServices) {
  open();
  const auto result =
      device->engine->deploy(test::deploy_command(release("1.2.0", {"--fail"}), "a", "dep-a", 1200));
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->phases().back(), pb::DEPLOY_FAILED);
  expect_versions("", "");
  EXPECT_EQ(device->supervisor->service("svc")->state, ServiceState::kStopped);
  // A later good release still installs.
  EXPECT_EQ(deploy(release("1.0.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.0.0", "");
}

TEST_F(DeploymentTest, RedeployingTheRunningVersionKeepsPrevious) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(deploy(release("1.1.0"), "c").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.1.0", "1.0.0");
}

TEST_F(DeploymentTest, ManualRollback) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(rollback("r0", "").state(), pb::COMMAND_FAILED);  // nothing to return to
  EXPECT_TRUE(device->healthy());
  ASSERT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(rollback("r1", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.0.0", "1.1.0");
  EXPECT_EQ(device->running_version(), "1.0.0");
  // The same request under a new command id must not flip back.
  const auto again = rollback("r2", "dep-b");
  EXPECT_EQ(again.state(), pb::COMMAND_SUCCEEDED);
  EXPECT_NE(again.message().find("already"), std::string::npos);
  expect_versions("1.0.0", "1.1.0");
}

TEST_F(DeploymentTest, RollbackOfSupersededDeploymentIsRefused) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("1.2.0"), "c").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(rollback("r", "dep-a").state(), pb::COMMAND_FAILED);
  expect_versions("1.2.0", "1.1.0");
}

TEST_F(DeploymentTest, AbortDuringHealthCheckRollsBackAtOnce) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto slow = release("1.1.0", {"--healthy-after=60000"});
  pb::CommandUpdate result;
  std::thread worker([&] {
    result = device->engine->deploy(test::deploy_command(slow, "b", "dep-b", 60000));
  });
  EXPECT_TRUE(test::eventually([&] {
    const auto active = device->engine->active_update();
    return active && active->phase() == pb::DEPLOY_HEALTH_CHECK;
  }));
  device->engine->abort("other");
  device->engine->abort("dep-b");
  worker.join();
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->phases().back(), pb::DEPLOY_ROLLED_BACK);
  expect_versions("1.0.0", "");
}

TEST_F(DeploymentTest, AbortDuringDownloadChangesNothing) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto pid = device->supervisor->service("svc")->pid;
  source.offline = true;
  pb::CommandUpdate result;
  const auto next = release("1.1.0");
  std::thread worker([&] { result = deploy(next, "b"); });
  EXPECT_TRUE(test::eventually([&] { return source.fetches > 2; }));
  device->engine->abort("dep-b");
  worker.join();
  EXPECT_EQ(device->phases().back(), pb::DEPLOY_ROLLED_BACK);
  expect_versions("1.0.0", "");
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
}

TEST_F(DeploymentTest, ShutdownLeavesTheOperationResumable) {
  open();
  source.offline = true;
  const auto one = release("1.0.0");
  bool interrupted = false;
  std::thread worker([&] {
    try {
      deploy(one, "a");
    } catch (const Interrupted&) {
      interrupted = true;
    }
  });
  EXPECT_TRUE(test::eventually([&] { return source.fetches > 1; }));
  device->engine->shut_down();
  worker.join();
  EXPECT_TRUE(interrupted);
  source.offline = false;
  open();
  device->engine->boot();
  EXPECT_EQ(deploy(one, "a").state(), pb::COMMAND_SUCCEEDED);
}

TEST_F(DeploymentTest, StalledDownloadCanBeAbortedAndShutDown) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto next = release("1.1.0");
  source.stalled = true;
  int fetches = source.fetches;
  pb::CommandUpdate result;
  std::thread worker([&] { result = deploy(next, "b"); });
  EXPECT_TRUE(test::eventually([&] { return source.fetches > fetches; }));
  device->engine->abort("dep-b");
  worker.join();
  EXPECT_EQ(device->phases().back(), pb::DEPLOY_ROLLED_BACK);

  // The abort is over: the next deployment transfers again.
  source.stalled = false;
  EXPECT_EQ(deploy(next, "c").state(), pb::COMMAND_SUCCEEDED);

  source.stalled = true;
  fetches = source.fetches;
  const auto last = release("1.2.0");
  std::thread interrupted([&] { EXPECT_THROW(deploy(last, "d"), Interrupted); });
  EXPECT_TRUE(test::eventually([&] { return source.fetches > fetches; }));
  device->engine->shut_down();
  interrupted.join();
}

TEST_F(DeploymentTest, BootRefusesATamperedOrUntrustedRelease) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto manifest = dir.path() / "state/releases/1.0.0/.ubos/manifest.json";
  const auto original = test::file_content(manifest);
  std::ofstream(manifest) << original << " ";
  open();
  EXPECT_THROW(device->engine->boot(), std::runtime_error);
  std::ofstream(manifest) << original;
  open();
  device->engine->boot();
  EXPECT_TRUE(test::eventually([&] { return device->healthy(); }));
  fs::remove(dir.path() / "keys" / (key.id() + ".pub"));
  open();
  EXPECT_THROW(device->engine->boot(), std::runtime_error);
}

TEST_F(DeploymentTest, OperatorStopSurvivesBootButNotADeployment) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  set_operator_stopped(*device->store, "svc", true);
  open();
  device->engine->boot();
  std::this_thread::sleep_for(Millis(200));
  EXPECT_EQ(device->supervisor->service("svc")->state, ServiceState::kStopped);
  EXPECT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_TRUE(device->healthy());
}

// A storage fault in the middle of the switch, also for the rollback.
TEST_F(DeploymentTest, StorageFaultDuringTheSwitchEndsTheOperation) {
  if (::geteuid() == 0) GTEST_SKIP() << "root can write everywhere";
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto state = dir.path() / "state";
  open([&](std::string_view point) {
    if (point == "stopped") fs::permissions(state, static_cast<fs::perms>(0555));
  });
  device->engine->boot();
  const auto result = deploy(release("2.0.0"), "b");
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_NE(result.message().find("Permission denied"), std::string::npos) << result.message();
  // `current` never moved, so the rollback has nothing to write.
  EXPECT_EQ(device->store->operation("b")->phase, pb::DEPLOY_ROLLED_BACK);
  EXPECT_FALSE(device->engine->busy());
  EXPECT_EQ(device->running_version(), "1.0.0");
  fs::permissions(state, static_cast<fs::perms>(0755));
  open();
  device->engine->boot();
  EXPECT_TRUE(test::eventually([&] { return device->running_version() == "1.0.0"; }));
}

TEST_F(DeploymentTest, FullDiskDuringTheRollbackLeavesServicesAlone) {
  std::unique_ptr<test::DatabaseLock> full;  // no write succeeds, as on a full disk
  const auto database = dir.path() / "state/agent.db";
  bool armed = false;
  open([&](std::string_view point) {
    if (!armed) return;
    if (point == "health_check") device->engine->abort("dep-b");
    if (point == "rollback_switched") full = std::make_unique<test::DatabaseLock>(database);
  });
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  armed = true;
  const auto command = test::deploy_command(release("2.0.0"), "b", "dep-b");
  EXPECT_THROW(device->engine->deploy(command), StoreError);
  ASSERT_TRUE(full);
  EXPECT_EQ(device->running_version(), "1.0.0");
  const auto pid = device->supervisor->service("svc")->pid;
  // The command processor repeats it until the end can be stored.
  for (int i = 0; i < 2; ++i) EXPECT_THROW(device->engine->deploy(command), StoreError);
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
  full.reset();
  EXPECT_EQ(device->engine->deploy(command).state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->store->operation("b")->phase, pb::DEPLOY_ROLLED_BACK);
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
}

TEST_F(DeploymentTest, FullDiskDuringTheSwitchDoesNotKeepServicesDown) {
  std::unique_ptr<test::DatabaseLock> full;  // no write succeeds, as on a full disk
  const auto database = dir.path() / "state/agent.db";
  bool armed = false;
  open([&](std::string_view point) {
    if (armed && point == "switched") full = std::make_unique<test::DatabaseLock>(database);
  });
  const auto with_aux = [&](const std::string& version) {
    auto made = make_release(
        key, version,
        json::array({test_service_entry("svc"), test_service_entry("aux", {}, {}, false)}));
    source.add(made);
    return made;
  };
  ASSERT_EQ(deploy(with_aux("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  set_operator_stopped(*device->store, "aux", true);
  armed = true;
  const auto command = test::deploy_command(with_aux("2.0.0"), "b", "dep-b");
  EXPECT_THROW(device->engine->deploy(command), StoreError);
  ASSERT_TRUE(full);
  EXPECT_TRUE(test::eventually([&] { return device->healthy() && device->healthy("aux"); }));
  EXPECT_EQ(device->running_version(), "2.0.0");
  const auto pid = device->supervisor->service("svc")->pid;
  EXPECT_THROW(device->engine->deploy(command), StoreError);
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
  full.reset();
  EXPECT_EQ(device->engine->deploy(command).state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
  EXPECT_TRUE(operator_stopped(*device->store).empty());
}

// For example a process that does not even end after SIGKILL.
TEST_F(DeploymentTest, ErrorInTheRollbackStillEndsTheOperation) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto two = release("2.0.0");
  const auto fail_at = [](std::set<std::string> points) {
    return [points = std::move(points)](std::string_view point) {
      if (points.contains(std::string(point))) {
        throw std::logic_error("cannot load while services are running");
      }
    };
  };
  open(fail_at({"switched", "rollback_stopped"}));
  auto result = deploy(two, "b");
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_NE(result.message().find("cannot load"), std::string::npos) << result.message();
  EXPECT_EQ(device->store->operation("b")->phase, pb::DEPLOY_FAILED);
  EXPECT_FALSE(device->engine->busy());

  open(fail_at({"rollback_stopped"}));
  device->engine->boot();  // the operation has ended, so `current` starts
  EXPECT_TRUE(test::eventually([&] { return device->running_version() == "2.0.0"; }));
  result = rollback("r", "dep-b");
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->store->operation("r")->phase, pb::DEPLOY_FAILED);
  EXPECT_TRUE(device->store->unfinished_operations().empty());
}

TEST_F(DeploymentTest, AbandonedOperationDoesNotKeepServicesDown) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  // Left by an agent that ended the command but not the operation.
  auto stale = *device->store->operation("a");
  stale.op_id = "stale";
  stale.phase = pb::DEPLOY_ROLLING_BACK;
  device->store->save_operation(stale);
  ASSERT_EQ(deploy(release("3.0.0"), "c").state(), pb::COMMAND_SUCCEEDED);
  open();
  device->engine->boot();
  EXPECT_TRUE(test::eventually([&] { return device->running_version() == "3.0.0"; }));
  EXPECT_TRUE(device->store->unfinished_operations().empty());
  // Old news: it must not look like the latest word on a deployment.
  EXPECT_EQ(device->store->operation("stale")->updated_ms, stale.updated_ms);
}

TEST_F(DeploymentTest, RepeatedDeploymentCanStillBeRolledBack) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto two = release("2.0.0");
  ASSERT_EQ(deploy(two, "b1", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(two, "b2", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(two, "b3", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("2.0.0", "1.0.0");
  const auto result = rollback("r", "dep-b");
  EXPECT_EQ(result.state(), pb::COMMAND_SUCCEEDED) << result.message();
  expect_versions("1.0.0", "2.0.0");
  EXPECT_EQ(device->running_version(), "1.0.0");
}

TEST_F(DeploymentTest, RepeatedDeploymentThatFailsRollsBack) {
  bool cancel = false;
  open([&](std::string_view point) {
    if (cancel && point == "health_check") device->engine->abort("dep-b");
  });
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto two = release("2.0.0");
  ASSERT_EQ(deploy(two, "b1", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  cancel = true;
  EXPECT_EQ(deploy(two, "b2", "dep-b").state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->store->operation("b2")->phase, pb::DEPLOY_ROLLED_BACK);
  expect_versions("1.0.0", "");
  EXPECT_EQ(device->running_version(), "1.0.0");
}

// The server may order the rollback long after the success, for example when
// the rollout failed while this device was offline, and may repeat the order.
TEST_F(DeploymentTest, LateRollbackAfterARestartHappensOnce) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("2.0.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  open();
  device->engine->boot();
  EXPECT_EQ(rollback("r1", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(device->phases().back(), pb::DEPLOY_ROLLED_BACK);
  expect_versions("1.0.0", "2.0.0");
  const auto pid = device->supervisor->service("svc")->pid;
  EXPECT_EQ(rollback("r1", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(rollback("r2", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
  open();
  device->engine->boot();
  EXPECT_EQ(rollback("r3", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.0.0", "2.0.0");
}

TEST_F(DeploymentTest, UpdateTimesGrowWhenTheClockIsSetBack) {
  std::vector<pb::DeploymentUpdate> updates;
  const auto collect = [&] {
    updates.insert(updates.end(), device->updates.begin(), device->updates.end());
  };
  std::int64_t ahead = 300000;
  const auto clock = [&] { return wall_ms() + ahead; };
  source.chunk = 1000;
  source.break_after = 20000;
  int fetches = 0;
  open([&](std::string_view point) {
    // Restarts after progress was reported that belongs to no stored phase.
    if (point == "fetch" && ++fetches == 2) throw SimulatedCrash{"fetch"};
  }, clock);
  const auto one = release("1.0.0");
  ASSERT_THROW(deploy(one, "a"), SimulatedCrash);
  collect();
  ASSERT_GT(updates.back().bytes_done(), 0U);
  ahead = 0;
  open([&](std::string_view point) {
    if (point == "switching") ahead = -300000;
  }, clock);
  device->engine->boot();
  ASSERT_EQ(deploy(one, "a").state(), pb::COMMAND_SUCCEEDED);
  collect();
  open();
  device->engine->boot();
  ASSERT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  collect();
  for (std::size_t i = 1; i < updates.size(); ++i) {
    EXPECT_GT(updates[i].at_ms(), updates[i - 1].at_ms()) << updates[i].ShortDebugString();
  }
}

TEST_F(DeploymentTest, FailedUnpackingLeavesNothingBehind) {
  open();
  auto big = make_release(key, "1.0.0", json::array({test_service_entry("svc")}), [&](json& m) {
    const auto artifact = test::make_tar_gz(
        {{.path = "first", .content = std::string(1U << 20U, 'x'), .link = ""},
         {.path = "zeros", .content = std::string(16U << 20U, '\0'), .link = ""}});
    m["artifact"] = {{"sha256", sha256_hex(artifact)}, {"size", artifact.size()}};
    source.artifacts[sha256_hex(artifact)] = artifact;
  });
  {
    const test::FileSizeLimit full_disk(4U << 20U);
    const auto result = deploy(big, "a");
    EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
    EXPECT_NE(result.message().find("did not change"), std::string::npos) << result.message();
  }
  EXPECT_FALSE(fs::exists(dir.path() / "state/staging/tree"));
  EXPECT_TRUE(device->releases->installed().empty());
  EXPECT_EQ(deploy(release("1.0.0"), "b").state(), pb::COMMAND_SUCCEEDED);
}

// Every durable point of a deployment: crash there, start again, repeat the
// command as the command processor does, and end in the same good state.
class CrashResume : public DeploymentTest, public ::testing::WithParamInterface<const char*> {
 protected:
  // Crashes the first time `point` is reached.
  std::function<void(std::string_view)> crash_once() {
    return [this, armed = std::make_shared<bool>(true)](std::string_view point) {
      if (*armed && point == GetParam()) {
        *armed = false;
        throw SimulatedCrash{std::string(point)};
      }
    };
  }
};

class CrashDuringUpdate : public CrashResume {};
TEST_P(CrashDuringUpdate, EndsWithTheNewVersion) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  source.chunk = 30000;
  const auto next = release("1.1.0");
  open(crash_once());
  // What a killed agent leaves when it was unpacking.
  fs::create_directories(dir.path() / "state/staging/tree/junk");
  device->engine->boot();
  ASSERT_THROW(deploy(next, "b"), SimulatedCrash);

  open();
  device->engine->boot();
  const auto operation = device->store->operation("b");
  ASSERT_TRUE(operation.has_value());
  if (operation->phase < pb::DEPLOY_SWITCHING) {
    // The old release keeps running while the deployment is repeated.
    EXPECT_TRUE(test::eventually([&] { return device->running_version() == "1.0.0"; }));
  }
  const auto result = deploy(next, "b");
  EXPECT_EQ(result.state(), pb::COMMAND_SUCCEEDED) << result.message();
  expect_versions("1.1.0", "1.0.0");
  EXPECT_TRUE(test::eventually([&] { return device->running_version() == "1.1.0"; }));
  EXPECT_TRUE(device->store->unfinished_operations().empty());
  // A third delivery is answered from the record.
  const int fetches = source.fetches;
  const auto pid = device->supervisor->service("svc")->pid;
  EXPECT_EQ(deploy(next, "b").state(), pb::COMMAND_SUCCEEDED);
  EXPECT_EQ(source.fetches, fetches);
  EXPECT_EQ(device->supervisor->service("svc")->pid, pid);
}
INSTANTIATE_TEST_SUITE_P(EveryPoint, CrashDuringUpdate,
                         ::testing::Values("verifying", "downloading", "fetch", "installing",
                                           "extracted", "switching", "stopped", "previous_set",
                                           "switched", "health_check", "succeeded"),
                         [](const auto& c) { return std::string(c.param); });

class CrashDuringRollback : public CrashResume {};
TEST_P(CrashDuringRollback, EndsWithTheOldVersion) {
  open();
  ASSERT_EQ(deploy(release("0.9.0"), "z").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  const auto bad = release("1.9.0", {"--exit=1"});
  open(crash_once());
  device->engine->boot();
  ASSERT_THROW(deploy(bad, "b"), SimulatedCrash);
  open();
  device->engine->boot();
  const auto result = deploy(bad, "b");
  EXPECT_EQ(result.state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->store->operation("b")->phase, pb::DEPLOY_ROLLED_BACK);
  expect_versions("1.0.0", "0.9.0");
  EXPECT_TRUE(test::eventually([&] { return device->running_version() == "1.0.0"; }));
}
INSTANTIATE_TEST_SUITE_P(EveryPoint, CrashDuringRollback,
                         ::testing::Values("health_check", "rolling_back", "rollback_stopped",
                                           "rollback_switched", "rolled_back"),
                         [](const auto& c) { return std::string(c.param); });

class CrashDuringManualRollback : public CrashResume {};
TEST_P(CrashDuringManualRollback, FinishesTheRollback) {
  open();
  ASSERT_EQ(deploy(release("1.0.0"), "a").state(), pb::COMMAND_SUCCEEDED);
  ASSERT_EQ(deploy(release("1.1.0"), "b").state(), pb::COMMAND_SUCCEEDED);
  open(crash_once());
  device->engine->boot();
  ASSERT_THROW(rollback("r", "dep-b"), SimulatedCrash);
  open();
  device->engine->boot();
  EXPECT_EQ(rollback("r", "dep-b").state(), pb::COMMAND_SUCCEEDED);
  expect_versions("1.0.0", "1.1.0");
  EXPECT_TRUE(test::eventually([&] { return device->running_version() == "1.0.0"; }));
}
INSTANTIATE_TEST_SUITE_P(EveryPoint, CrashDuringManualRollback,
                         ::testing::Values("rolling_back", "rollback_stopped", "rollback_switched",
                                           "rolled_back"),
                         [](const auto& c) { return std::string(c.param); });

class CrashDuringFirstInstall : public CrashResume {};
TEST_P(CrashDuringFirstInstall, FailedInstallStaysFailed) {
  const auto bad = release("1.9.0", {"--exit=1"});
  open(crash_once());
  ASSERT_THROW(deploy(bad, "a"), SimulatedCrash);
  open();
  device->engine->boot();
  EXPECT_EQ(deploy(bad, "a").state(), pb::COMMAND_FAILED);
  EXPECT_EQ(device->store->operation("a")->phase, pb::DEPLOY_FAILED);
  expect_versions("", "");
  for (const auto& service : device->supervisor->snapshot()) EXPECT_EQ(service.pid, 0);
}
INSTANTIATE_TEST_SUITE_P(EveryPoint, CrashDuringFirstInstall,
                         ::testing::Values("switching", "switched", "health_check",
                                           "rolling_back", "failed"),
                         [](const auto& c) { return std::string(c.param); });

}  // namespace
}  // namespace ubos
