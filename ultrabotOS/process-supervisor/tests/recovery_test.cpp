#include "ubos/recovery.hpp"

#include <gtest/gtest.h>

#include "ubos/service_spec.hpp"

namespace ubos {
namespace {

class ManualClock final : public Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return now_; }
  void advance(Millis by) { now_ += by; }

 private:
  TimePoint now_ = TimePoint(std::chrono::hours(1));
};

bool has(const Step& step, Action action) {
  for (const auto a : step.actions) {
    if (a == action) return true;
  }
  return false;
}

const Notice* find(const Step& step, NoticeKind kind) {
  for (const auto& n : step.notices) {
    if (n.kind == kind) return &n;
  }
  return nullptr;
}

class RecoveryTest : public ::testing::Test {
 protected:
  RecoveryPolicy policy{.health_interval = Millis(500),
                        .health_timeout = Millis(1000),
                        .health_failures = 3,
                        .start_grace = Millis(5000),
                        .max_restarts = 3,
                        .restart_window = Millis(60000),
                        .backoff_initial = Millis(200),
                        .backoff_max = Millis(1000),
                        .stop_timeout = Millis(3000)};
  ManualClock clock;
  double jitter = 0.999999;
  RecoveryMachine machine{policy, clock, [this] { return jitter; }};

  void start_process() {
    machine.request_start();
    ASSERT_EQ(machine.state(), ServiceState::kWaiting);
    ASSERT_TRUE(has(machine.dependencies_ready(), Action::kSpawn));
    ASSERT_EQ(machine.state(), ServiceState::kStarting);
  }
  Step probe(bool ok) {
    machine.probe_started();
    return machine.probe_result(ok, ok ? "fine" : "bad");
  }
  void make_healthy() {
    start_process();
    ASSERT_NE(find(probe(true), NoticeKind::kStarted), nullptr);
    ASSERT_EQ(machine.state(), ServiceState::kHealthy);
  }
  void respawn_after_backoff() {
    ASSERT_EQ(machine.state(), ServiceState::kBackoff);
    clock.advance(policy.backoff_max);
    machine.tick();
    ASSERT_EQ(machine.state(), ServiceState::kWaiting);
    ASSERT_TRUE(has(machine.dependencies_ready(), Action::kSpawn));
  }
};

TEST_F(RecoveryTest, StartsOnlyWhenDependenciesAreReady) {
  EXPECT_TRUE(machine.dependencies_ready().actions.empty());  // not asked to run
  machine.request_start();
  EXPECT_EQ(machine.state(), ServiceState::kWaiting);
  EXPECT_FALSE(machine.has_process());
  EXPECT_FALSE(machine.probe_due());
  EXPECT_TRUE(has(machine.dependencies_ready(), Action::kSpawn));
}

TEST_F(RecoveryTest, FailuresDuringGraceDoNotCount) {
  start_process();
  for (int i = 0; i < 20; ++i) {
    EXPECT_TRUE(probe(false).actions.empty());
    clock.advance(Millis(100));
  }
  EXPECT_EQ(machine.state(), ServiceState::kStarting);
}

TEST_F(RecoveryTest, NeverHealthyAfterGraceIsKilled) {
  start_process();
  clock.advance(policy.start_grace);
  EXPECT_TRUE(probe(false).actions.empty());
  EXPECT_TRUE(probe(false).actions.empty());
  const auto step = probe(false);
  EXPECT_TRUE(has(step, Action::kKill));
  EXPECT_NE(find(step, NoticeKind::kUnhealthy), nullptr);
  EXPECT_EQ(machine.state(), ServiceState::kUnhealthy);
}

TEST_F(RecoveryTest, WatchdogNeedsConsecutiveFailures) {
  make_healthy();
  probe(false);
  probe(false);
  probe(true);
  probe(false);
  probe(false);
  EXPECT_EQ(machine.state(), ServiceState::kHealthy);
  EXPECT_TRUE(has(probe(false), Action::kKill));
}

TEST_F(RecoveryTest, RecoveryReportsDowntimeFromDetection) {
  make_healthy();
  clock.advance(Millis(10000));
  const auto crash = machine.exited({.code = 0, .signal = 9});
  ASSERT_NE(find(crash, NoticeKind::kExited), nullptr);
  EXPECT_EQ(find(crash, NoticeKind::kExited)->exit.signal, 9);
  ASSERT_NE(find(crash, NoticeKind::kRestarting), nullptr);
  respawn_after_backoff();
  clock.advance(Millis(700));
  const auto step = probe(true);
  const auto* recovered = find(step, NoticeKind::kRecovered);
  ASSERT_NE(recovered, nullptr);
  EXPECT_EQ(recovered->down, policy.backoff_max + Millis(700));
  EXPECT_EQ(find(step, NoticeKind::kStarted), nullptr);
  EXPECT_FALSE(machine.down_since().has_value());
}

TEST_F(RecoveryTest, HangCountsDowntimeFromWatchdogNotFromExit) {
  make_healthy();
  probe(false);
  probe(false);
  probe(false);
  ASSERT_EQ(machine.state(), ServiceState::kUnhealthy);
  clock.advance(Millis(50));
  machine.exited({.code = 0, .signal = 9});
  respawn_after_backoff();
  const auto step = probe(true);
  ASSERT_NE(find(step, NoticeKind::kRecovered), nullptr);
  EXPECT_EQ(find(step, NoticeKind::kRecovered)->down, policy.backoff_max + Millis(50));
}

TEST_F(RecoveryTest, BackoffDoublesIsCappedAndJittered) {
  policy.max_restarts = 6;
  machine = RecoveryMachine(policy, clock, [this] { return jitter; });
  make_healthy();
  std::vector<Millis::rep> delays;
  for (int i = 0; i < 5; ++i) {
    const auto step = machine.exited({.code = 1, .signal = 0});
    delays.push_back(find(step, NoticeKind::kRestarting)->delay.count());
    respawn_after_backoff();
  }
  EXPECT_NEAR(static_cast<double>(delays[0]), 200, 1);
  EXPECT_NEAR(static_cast<double>(delays[1]), 400, 1);
  EXPECT_NEAR(static_cast<double>(delays[2]), 800, 1);
  EXPECT_NEAR(static_cast<double>(delays[3]), 1000, 1);
  EXPECT_NEAR(static_cast<double>(delays[4]), 1000, 1);
  jitter = 0;
  const auto step = machine.exited({.code = 1, .signal = 0});
  EXPECT_EQ(find(step, NoticeKind::kRestarting)->delay, Millis(500));
}

TEST_F(RecoveryTest, BudgetExhaustionFailsUntilOperatorStarts) {
  make_healthy();
  for (int i = 0; i < policy.max_restarts; ++i) {
    machine.exited({.code = 1, .signal = 0});
    respawn_after_backoff();
  }
  const auto step = machine.exited({.code = 1, .signal = 0});
  EXPECT_NE(find(step, NoticeKind::kFailed), nullptr);
  EXPECT_EQ(machine.state(), ServiceState::kFailed);
  EXPECT_EQ(machine.restarts(), policy.max_restarts);
  clock.advance(std::chrono::hours(1));
  EXPECT_TRUE(machine.tick().actions.empty());
  EXPECT_EQ(machine.state(), ServiceState::kFailed);

  start_process();
  EXPECT_NE(find(machine.exited({.code = 1, .signal = 0}), NoticeKind::kRestarting), nullptr);
}

TEST_F(RecoveryTest, OldRestartsLeaveTheWindow) {
  make_healthy();
  for (int i = 0; i < 10; ++i) {
    machine.exited({.code = 1, .signal = 0});
    ASSERT_EQ(machine.state(), ServiceState::kBackoff) << i;
    respawn_after_backoff();
    probe(true);
    clock.advance(policy.restart_window / 2);
  }
  EXPECT_EQ(machine.restarts(), 10);
}

TEST_F(RecoveryTest, StopEscalatesToKillOnce) {
  make_healthy();
  EXPECT_TRUE(has(machine.request_stop(), Action::kTerminate));
  EXPECT_TRUE(machine.request_stop().actions.empty());
  clock.advance(policy.stop_timeout - Millis(1));
  EXPECT_TRUE(machine.tick().actions.empty());
  clock.advance(Millis(1));
  EXPECT_TRUE(has(machine.tick(), Action::kKill));
  EXPECT_TRUE(machine.tick().actions.empty());
  const auto step = machine.exited({.code = 0, .signal = 9});
  EXPECT_NE(find(step, NoticeKind::kStopped), nullptr);
  EXPECT_EQ(find(step, NoticeKind::kExited), nullptr);
  EXPECT_EQ(machine.state(), ServiceState::kStopped);
}

TEST_F(RecoveryTest, StopDuringBackoffIsImmediate) {
  make_healthy();
  machine.exited({.code = 1, .signal = 0});
  EXPECT_NE(find(machine.request_stop(), NoticeKind::kStopped), nullptr);
  clock.advance(std::chrono::hours(1));
  machine.tick();
  EXPECT_EQ(machine.state(), ServiceState::kStopped);
}

TEST_F(RecoveryTest, StopWhileWatchdogKillIsPending) {
  make_healthy();
  probe(false);
  probe(false);
  probe(false);
  EXPECT_TRUE(machine.request_stop().actions.empty());  // SIGKILL is already on its way
  EXPECT_FALSE(machine.next_deadline().has_value());
  machine.exited({.code = 0, .signal = 9});
  EXPECT_EQ(machine.state(), ServiceState::kStopped);
}

TEST_F(RecoveryTest, RestartStopsThenStartsWithoutUsingBudget) {
  make_healthy();
  EXPECT_TRUE(has(machine.request_restart(), Action::kTerminate));
  const auto step = machine.exited({.code = 0, .signal = 15});
  EXPECT_NE(find(step, NoticeKind::kStopped), nullptr);
  EXPECT_EQ(machine.state(), ServiceState::kWaiting);
  machine.dependencies_ready();
  EXPECT_NE(find(probe(true), NoticeKind::kStarted), nullptr);
  EXPECT_EQ(machine.restarts(), 0);
}

TEST_F(RecoveryTest, StopCancelsPendingRestart) {
  make_healthy();
  machine.request_restart();
  machine.request_stop();
  machine.exited({.code = 0, .signal = 15});
  // The stop came last, but the machine was already stopping for the restart.
  EXPECT_EQ(machine.state(), ServiceState::kStopped);
}

TEST_F(RecoveryTest, SpawnFailureFollowsTheSameBudget) {
  machine.request_start();
  for (int i = 0; i <= policy.max_restarts; ++i) {
    machine.dependencies_ready();
    const auto step = machine.spawn_failed("no such file");
    ASSERT_NE(find(step, NoticeKind::kExited), nullptr);
    EXPECT_EQ(find(step, NoticeKind::kExited)->detail, "no such file");
    clock.advance(policy.backoff_max);
    machine.tick();
  }
  EXPECT_EQ(machine.state(), ServiceState::kFailed);
}

TEST_F(RecoveryTest, LateProbeResultOfDeadProcessIsIgnored) {
  make_healthy();
  machine.probe_started();
  machine.exited({.code = 1, .signal = 0});
  EXPECT_TRUE(machine.probe_result(true, "late").notices.empty());
  EXPECT_EQ(machine.state(), ServiceState::kBackoff);
}

TEST_F(RecoveryTest, ProbeCadence) {
  start_process();
  EXPECT_FALSE(machine.probe_due());
  clock.advance(Millis(100));
  EXPECT_TRUE(machine.probe_due());
  machine.probe_started();
  EXPECT_FALSE(machine.probe_due());
  machine.probe_result(true, "");
  clock.advance(Millis(100));
  EXPECT_TRUE(machine.probe_due());
  machine.probe_started();
  machine.probe_result(true, "");
  clock.advance(Millis(499));
  EXPECT_FALSE(machine.probe_due());
  clock.advance(Millis(1));
  EXPECT_TRUE(machine.probe_due());
}

TEST(DependencyOrder, SortsAndRejectsBadGraphs) {
  const auto service = [](std::string name, std::vector<std::string> deps) {
    ServiceSpec spec;
    spec.name = std::move(name);
    spec.depends_on = std::move(deps);
    return spec;
  };
  const auto ordered = dependency_order(
      {service("motion", {"nav"}), service("nav", {"sensor"}), service("sensor", {})});
  ASSERT_EQ(ordered.size(), 3U);
  EXPECT_EQ(ordered[0].name, "sensor");
  EXPECT_EQ(ordered[1].name, "nav");
  EXPECT_EQ(ordered[2].name, "motion");
  EXPECT_THROW(dependency_order({service("a", {"b"}), service("b", {"a"})}),
               std::invalid_argument);
  EXPECT_THROW(dependency_order({service("a", {"a"})}), std::invalid_argument);
  EXPECT_THROW(dependency_order({service("a", {"ghost"})}), std::invalid_argument);
  EXPECT_THROW(dependency_order({service("a", {}), service("a", {})}), std::invalid_argument);
}

}  // namespace
}  // namespace ubos
