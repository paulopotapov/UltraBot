#include "ubos/supervisor.hpp"

#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <fstream>
#include <mutex>
#include <sstream>

#include "ubos/unix_socket.hpp"

namespace ubos {
namespace {

namespace fs = std::filesystem;

class SupervisorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (fs::temp_directory_path() / "ubos-sup-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root = pattern;
    fs::create_directories(root / "run");
    fs::create_directories(root / "log");
    fs::create_directories(root / "release/bin");
    fs::copy_file(UBOS_TEST_SERVICE, root / "release/bin/svc");
    supervisor = std::make_unique<Supervisor>(
        SupervisorOptions{.run_dir = root / "run", .log_dir = root / "log",
                          .identity = std::nullopt, .log_limits = {}},
        [this](const SupervisorEvent& event) {
          const std::lock_guard lock(mutex);
          events.push_back(event);
        });
  }
  void TearDown() override {
    supervisor.reset();
    fs::remove_all(root);
  }

  static ServiceSpec spec(std::string name, std::vector<std::string> args = {},
                          std::vector<std::string> deps = {}) {
    ServiceSpec s;
    s.name = std::move(name);
    s.exec = "bin/svc";
    s.args = std::move(args);
    s.depends_on = std::move(deps);
    s.critical = true;
    s.policy = {.health_interval = Millis(50),
                .health_timeout = Millis(150),
                .health_failures = 3,
                .start_grace = Millis(500),
                .max_restarts = 3,
                .restart_window = Millis(60000),
                .backoff_initial = Millis(20),
                .backoff_max = Millis(80),
                .stop_timeout = Millis(300)};
    return s;
  }
  void run(const std::vector<ServiceSpec>& services) {
    supervisor->load(services, root / "release", {{"UBOS_VERSION", "1.2.3"}});
    supervisor->start_all();
  }
  bool reaches(const std::string& name, ServiceState state, Millis timeout = Millis(8000)) {
    return supervisor->wait_until(
        [&](const auto& all) {
          return std::any_of(all.begin(), all.end(),
                             [&](const auto& s) { return s.name == name && s.state == state; });
        },
        timeout);
  }
  std::optional<SupervisorEvent> event(const std::string& kind) {
    const auto deadline = std::chrono::steady_clock::now() + Millis(8000);
    while (std::chrono::steady_clock::now() < deadline) {
      {
        const std::lock_guard lock(mutex);
        for (const auto& e : events) {
          if (e.kind == kind) return e;
        }
      }
      std::this_thread::sleep_for(Millis(5));
    }
    return std::nullopt;
  }
  std::string order() const {
    std::ifstream file(root / "run/order.log");
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
  }

  fs::path root;
  std::mutex mutex;
  std::vector<SupervisorEvent> events;
  std::unique_ptr<Supervisor> supervisor;
};

TEST_F(SupervisorTest, StartsInDependencyOrderAndStopsInReverse) {
  run({spec("motion", {}, {"nav"}), spec("nav", {"--healthy-after=150"}, {"sensor"}),
       spec("sensor", {"--healthy-after=150"})});
  ASSERT_TRUE(reaches("motion", ServiceState::kHealthy));
  EXPECT_TRUE(supervisor->stop_all(Millis(5000)));
  EXPECT_EQ(order(), "up sensor\nup nav\nup motion\ndown motion\ndown nav\ndown sensor\n");
  for (const auto& s : supervisor->snapshot()) EXPECT_EQ(s.pid, 0);
}

TEST_F(SupervisorTest, DependentWaitsForHealthNotForStart) {
  run({spec("sensor", {"--fail"}), spec("nav", {}, {"sensor"})});
  ASSERT_TRUE(reaches("sensor", ServiceState::kStarting));
  std::this_thread::sleep_for(Millis(200));
  EXPECT_EQ(supervisor->service("nav")->state, ServiceState::kWaiting);
}

TEST_F(SupervisorTest, RecoversFromKillAndReportsDetection) {
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  const auto pid = supervisor->inject_signal("svc", SIGKILL, "exp-1");
  ASSERT_TRUE(pid.has_value());
  const auto exited = event("service.exited");
  ASSERT_TRUE(exited.has_value());
  EXPECT_EQ(exited->attrs.at("exit_signal"), "9");
  EXPECT_EQ(exited->attrs.at("pid"), std::to_string(*pid));
  EXPECT_EQ(exited->experiment_id, "exp-1");
  const auto recovered = event("service.recovered");
  ASSERT_TRUE(recovered.has_value());
  EXPECT_LT(std::stoi(recovered->attrs.at("detect_ms")), 1000);
  EXPECT_GE(std::stoi(recovered->attrs.at("down_ms")), 10);
  const auto now = supervisor->service("svc");
  EXPECT_NE(now->pid, *pid);
  EXPECT_EQ(now->restarts, 1);
}

TEST_F(SupervisorTest, WatchdogReplacesStoppedProcess) {
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  const auto pid = supervisor->inject_signal("svc", SIGSTOP, "exp-2");
  ASSERT_TRUE(pid.has_value());
  const auto unhealthy = event("service.unhealthy");
  ASSERT_TRUE(unhealthy.has_value());
  EXPECT_EQ(unhealthy->experiment_id, "exp-2");
  ASSERT_TRUE(event("service.recovered").has_value());
  EXPECT_FALSE(supervisor->signal_if("svc", *pid, SIGCONT));
}

TEST_F(SupervisorTest, WatchdogReplacesSilentService) {
  run({spec("svc", {"--silent"})});
  ASSERT_TRUE(event("service.unhealthy").has_value());
  EXPECT_EQ(event("service.unhealthy")->message, "health check timed out");
  ASSERT_TRUE(event("service.exited").has_value());
}

TEST_F(SupervisorTest, HarmlessFaultIsNotBlamedLater) {
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  const auto pid = supervisor->inject_signal("svc", SIGSTOP, "exp-3");
  ASSERT_TRUE(supervisor->signal_if("svc", *pid, SIGCONT));
  supervisor->forget_undetected_fault("svc", "exp-3");
  ::kill(*pid, SIGKILL);
  EXPECT_EQ(event("service.recovered")->experiment_id, "");
}

TEST_F(SupervisorTest, CrashLoopEndsInFailedAndCanBeRestarted) {
  auto crashing = spec("svc", {"--exit=7"});
  run({crashing});
  ASSERT_TRUE(reaches("svc", ServiceState::kFailed));
  const auto status = supervisor->service("svc");
  EXPECT_EQ(status->last_exit->code, 7);
  EXPECT_EQ(status->restarts, 3);
  EXPECT_EQ(status->pid, 0);
  ASSERT_TRUE(event("service.failed").has_value());
  EXPECT_TRUE(supervisor->start("svc"));
  ASSERT_TRUE(reaches("svc", ServiceState::kFailed));
}

TEST_F(SupervisorTest, TransientStartFailureRecovers) {
  run({spec("svc", {"--exit-first=2"})});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  EXPECT_EQ(supervisor->service("svc")->restarts, 2);
}

TEST_F(SupervisorTest, AbortIsReportedAsSignal) {
  run({spec("svc", {"--crash-after=50"})});
  EXPECT_EQ(event("service.exited")->attrs.at("exit_signal"), std::to_string(SIGABRT));
}

TEST_F(SupervisorTest, MissingExecutableIsReported) {
  auto missing = spec("svc");
  missing.exec = "bin/none";
  run({missing});
  ASSERT_TRUE(reaches("svc", ServiceState::kFailed));
  EXPECT_EQ(event("service.exited")->attrs.at("exit_code"), "127");
  EXPECT_NE(event("service.exited")->message.find("No such file"), std::string::npos);
}

TEST_F(SupervisorTest, IgnoredTermIsKilled) {
  run({spec("svc", {"--ignore-term"})});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  const auto begin = std::chrono::steady_clock::now();
  EXPECT_TRUE(supervisor->stop("svc"));
  ASSERT_TRUE(reaches("svc", ServiceState::kStopped));
  EXPECT_GE(std::chrono::steady_clock::now() - begin, Millis(280));
  EXPECT_EQ(event("service.stopped")->attrs.at("exit_signal"), "9");
}

TEST_F(SupervisorTest, StopAllDeadlineKills) {
  auto stubborn = spec("svc", {"--ignore-term"});
  stubborn.policy.stop_timeout = Millis(60000);
  run({stubborn});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  EXPECT_FALSE(supervisor->stop_all(Millis(200)));
  EXPECT_EQ(supervisor->service("svc")->state, ServiceState::kStopped);
}

TEST_F(SupervisorTest, GrandchildrenDieWithTheService) {
  run({spec("svc", {"--fork-child"})});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  pid_t child = 0;
  std::ifstream(root / "run/child.pid") >> child;
  ASSERT_GT(child, 0);
  supervisor->inject_signal("svc", SIGKILL, "");
  ASSERT_TRUE(event("service.exited").has_value());
  // Whoever adopts the grandchild may take a moment to reap it.
  bool gone = false;
  for (int i = 0; i < 200 && !gone; ++i) {
    std::ifstream stat("/proc/" + std::to_string(child) + "/stat");
    std::string text((std::istreambuf_iterator<char>(stat)), {});
    gone = text.empty() || text.find(") Z") != std::string::npos;
    std::this_thread::sleep_for(Millis(5));
  }
  EXPECT_TRUE(gone);
}

TEST_F(SupervisorTest, OperatorRestartKeepsTheBudget) {
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  const auto first = supervisor->service("svc")->pid;
  EXPECT_TRUE(supervisor->restart("svc"));
  ASSERT_TRUE(supervisor->wait_until(
      [&](const auto& all) {
        return all.at(0).state == ServiceState::kHealthy && all.at(0).pid != first;
      },
      Millis(5000)));
  EXPECT_EQ(supervisor->service("svc")->restarts, 0);
  EXPECT_FALSE(supervisor->restart("nope"));
}

TEST_F(SupervisorTest, StartsAtOnce) {
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(supervisor->stop_all(Millis(3000)));
    // Until the supervisor waits again.
    std::this_thread::sleep_for(Millis(50));
    const auto start = std::chrono::steady_clock::now();
    supervisor->start_all({});
    ASSERT_TRUE(supervisor->wait_until([](const auto& all) { return all.at(0).pid != 0; },
                                       Millis(3000)));
    EXPECT_LT(std::chrono::steady_clock::now() - start, Millis(500));
  }
}

TEST_F(SupervisorTest, OperatorRestartDuringBackoffEndsTheFault) {
  auto slow = spec("svc");
  slow.policy.backoff_initial = Millis(60000);
  slow.policy.backoff_max = Millis(60000);
  run({slow});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  ASSERT_TRUE(supervisor->inject_signal("svc", SIGKILL, "exp-1").has_value());
  ASSERT_TRUE(reaches("svc", ServiceState::kBackoff));
  ASSERT_TRUE(supervisor->restart("svc"));
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  // An unrelated crash later on.
  ASSERT_TRUE(supervisor->signal_if("svc", supervisor->service("svc")->pid, SIGKILL));
  ASSERT_TRUE(reaches("svc", ServiceState::kBackoff));
  std::vector<std::string> blamed;
  const std::lock_guard lock(mutex);
  for (const auto& event : events) {
    if (event.kind == "service.exited") blamed.push_back(event.experiment_id);
  }
  EXPECT_EQ(blamed, (std::vector<std::string>{"exp-1", ""}));
}

TEST_F(SupervisorTest, CapturesOutputAndEnvironment) {
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  const auto lines = supervisor->logs("svc", 10);
  ASSERT_TRUE(lines.has_value());
  const auto contains = [&](const std::string& text) {
    return std::any_of(lines->begin(), lines->end(),
                       [&](const auto& l) { return l.find(text) != std::string::npos; });
  };
  EXPECT_TRUE(contains(" out start 1 of svc version 1.2.3"));
  EXPECT_TRUE(contains(" err stderr line"));
  EXPECT_FALSE(supervisor->logs("nope", 10).has_value());
  EXPECT_TRUE(fs::exists(root / "log/svc.log"));
}

TEST_F(SupervisorTest, HealthDetailIsAlwaysValidText) {
  run({spec("svc", {"--odd-detail"})});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  const auto expected = "?" + std::string(251, 'a');
  EXPECT_EQ(supervisor->service("svc")->detail, expected);
  EXPECT_EQ(event("service.started")->message, expected);
}

TEST_F(SupervisorTest, FloodingServiceStaysBounded) {
  auto noisy = spec("svc", {"--flood=50000"});
  noisy.policy.start_grace = Millis(20000);
  run({noisy});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy, Millis(20000)));
  EXPECT_LE(supervisor->logs("svc", 100000)->size(), 1000U);
  EXPECT_LE(fs::file_size(root / "log/svc.log"), 1024U * 1024U);
}

TEST_F(SupervisorTest, MemoryLimitApplies) {
  auto greedy = spec("svc", {"--allocate-mb=200"});
  greedy.memory_limit_bytes = 64ULL << 20U;
  run({greedy});
  EXPECT_EQ(event("service.exited")->attrs.at("exit_code"), "9");
}

TEST_F(SupervisorTest, RestartTotalsSurviveReload) {
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  EXPECT_THROW(supervisor->load({spec("svc")}, root / "release", {}), std::logic_error);
  supervisor->inject_signal("svc", SIGKILL, "");
  ASSERT_TRUE(event("service.recovered").has_value());
  supervisor->stop_all(Millis(3000));
  run({spec("svc")});
  ASSERT_TRUE(reaches("svc", ServiceState::kHealthy));
  EXPECT_EQ(supervisor->service("svc")->restarts, 1);
}

TEST_F(SupervisorTest, ServicesDieWhenTheAgentProcessDies) {
  // A real process tree: this test process forks an "agent" that supervises a
  // service and is then killed with SIGKILL.
  const auto pid_file = root / "service.pid";
  const pid_t agent = ::fork();
  ASSERT_GE(agent, 0);
  if (agent == 0) {
    ::execl("/proc/self/exe", "supervisor_tests", "--gtest_also_run_disabled_tests",
            "--gtest_filter=AgentStandIn.DISABLED_Run", root.c_str(), nullptr);
    ::_exit(127);
  }
  pid_t service = 0;
  for (int i = 0; i < 1000 && service == 0; ++i) {
    std::ifstream(pid_file) >> service;
    std::this_thread::sleep_for(Millis(10));
  }
  ASSERT_GT(service, 0);
  ASSERT_EQ(::kill(service, 0), 0);
  ::kill(agent, SIGKILL);
  ::waitpid(agent, nullptr, 0);
  bool gone = false;
  for (int i = 0; i < 400 && !gone; ++i) {
    std::ifstream stat("/proc/" + std::to_string(service) + "/stat");
    std::string text((std::istreambuf_iterator<char>(stat)), {});
    gone = text.empty() || text.find(") Z") != std::string::npos;
    std::this_thread::sleep_for(Millis(5));
  }
  EXPECT_TRUE(gone);
}

TEST(AgentStandIn, DISABLED_Run) {
  const auto args = ::testing::internal::GetArgvs();
  const fs::path root = args.back();
  Supervisor supervisor({.run_dir = root / "run", .log_dir = {}, .identity = std::nullopt,
                         .log_limits = {}},
                        nullptr);
  ServiceSpec spec;
  spec.name = "svc";
  spec.exec = "bin/svc";
  supervisor.load({spec}, root / "release", {});
  supervisor.start_all();
  ASSERT_TRUE(supervisor.wait_until(
      [](const auto& all) { return all.at(0).state == ServiceState::kHealthy; }, Millis(8000)));
  {
    std::ofstream(root / "service.tmp") << supervisor.service("svc")->pid;
    fs::rename(root / "service.tmp", root / "service.pid");
  }
  std::this_thread::sleep_for(std::chrono::seconds(30));
}

TEST_F(SupervisorTest, DestructorLeavesNoProcess) {
  run({spec("a"), spec("b", {"--ignore-term"})});
  ASSERT_TRUE(reaches("a", ServiceState::kHealthy));
  ASSERT_TRUE(reaches("b", ServiceState::kHealthy));
  const auto pids = supervisor->snapshot();
  supervisor.reset();
  for (const auto& s : pids) EXPECT_EQ(::kill(s.pid, 0), -1);
}

TEST(ChildProcess, ReapOrphansLeavesOwnedChildrenAlone) {
  auto child = ChildProcess::spawn({.executable = "/bin/true",
                                    .args = {},
                                    .env = {},
                                    .identity = std::nullopt,
                                    .oom_score_adj = std::nullopt});
  std::this_thread::sleep_for(Millis(100));
  EXPECT_EQ(reap_orphans(), 0);
  const auto exit = child.wait(Millis(2000));
  ASSERT_TRUE(exit.has_value());
  EXPECT_EQ(exit->code, 0);
  auto detached = ChildProcess::spawn({.executable = "/bin/true",
                                       .args = {},
                                       .env = {},
                                       .identity = std::nullopt,
                                       .oom_score_adj = std::nullopt});
  detached.detach();
  std::this_thread::sleep_for(Millis(200));
  EXPECT_EQ(reap_orphans(), 1);
}

TEST(UnixRequest, TimesOutAndHandlesMissingSocket) {
  EXPECT_FALSE(unix_request("/nonexistent.sock", "HEALTH", Millis(100)).has_value());
  EXPECT_FALSE(unix_request(std::string(200, 'a'), "HEALTH", Millis(100)).has_value());
}

}  // namespace
}  // namespace ubos
