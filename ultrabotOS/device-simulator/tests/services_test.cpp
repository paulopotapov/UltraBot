// Runs the real release binaries the way the supervisor does.
#include <gtest/gtest.h>
#include <signal.h>
#include <sys/wait.h>

#include <map>

#include "line_socket.hpp"
#include "sensor_model.hpp"
#include "test_support.hpp"

using namespace std::chrono_literals;
using ubos::sim::requestLine;

namespace {

class Service {
 public:
  Service(const std::string& release, const std::string& name, const TempDir& dir)
      : sock_(dir.file(name + ".health")) {
    const std::string binary = std::string(SIM_RELEASES_DIR) + "/" + release + "/bin/" + name;
    std::vector<std::string> env{"UBOS_SERVICE=" + name, "UBOS_VERSION=" + release,
                                 "UBOS_DEVICE_ID=ubot-test", "UBOS_RUN_DIR=" + dir.path(),
                                 "UBOS_HEALTH_SOCK=" + sock_};
    pid_ = ::fork();
    if (pid_ == 0) {
      std::vector<char*> envp;
      for (auto& item : env) envp.push_back(item.data());
      envp.push_back(nullptr);
      ::execle(binary.c_str(), name.c_str(), nullptr, envp.data());
      ::_exit(127);
    }
  }
  ~Service() {
    if (pid_ > 0) {
      ::kill(pid_, SIGKILL);
      ::waitpid(pid_, nullptr, 0);
    }
  }
  Service(const Service&) = delete;
  Service& operator=(const Service&) = delete;

  std::string ask(const std::string& request) const {
    return requestLine(sock_, request, 1000ms).value_or("no answer");
  }
  bool becomes(const std::string& prefix, std::chrono::milliseconds limit) const {
    return eventually([&] { return ask("HEALTH").starts_with(prefix); }, limit);
  }
  void signal(int number) const { ::kill(pid_, number); }
  int waitExit() {
    int status = 0;
    ::waitpid(std::exchange(pid_, -1), &status, 0);
    return status;
  }

 private:
  std::string sock_;
  pid_t pid_ = -1;
};

}  // namespace

TEST(Services, GoodReleasesBecomeHealthy) {
  for (const std::string release : {"1.0.0", "1.1.0"}) {
    TempDir dir;
    Service sensor(release, "sensor-sim", dir), nav(release, "nav-core", dir),
        motion(release, "motion-mock", dir);
    EXPECT_TRUE(sensor.becomes("OK simulated", 3s)) << release;
    EXPECT_TRUE(nav.becomes(release == "1.0.0" ? "OK obstacle" : "OK zone", 3s)) << nav.ask("HEALTH");
    EXPECT_TRUE(motion.becomes("OK holding zero velocity", 3s)) << motion.ask("HEALTH");
    const auto readings = ubos::sim::readingsFromJson(sensor.ask("READINGS"));
    ASSERT_TRUE(readings.has_value());
    EXPECT_EQ(readings->size(), release == "1.0.0" ? 6u : 8u);
    EXPECT_TRUE(motion.ask("SET_VELOCITY 100").starts_with("FAIL"));
  }
}

TEST(Services, NavCoreFailsWhileTheSensorsAreDisconnectedAndRecovers) {
  TempDir dir;
  Service sensor("1.0.0", "sensor-sim", dir), nav("1.0.0", "nav-core", dir);
  ASSERT_TRUE(nav.becomes("OK", 3s));
  ASSERT_EQ(sensor.ask("DISCONNECT 3000"), "OK");
  EXPECT_EQ(sensor.ask("READINGS"), "[]");
  EXPECT_TRUE(nav.becomes("FAIL sensor data stale", 2500ms));
  EXPECT_TRUE(sensor.ask("HEALTH").starts_with("OK"));
  EXPECT_TRUE(nav.becomes("OK", 3s));
}

TEST(Services, NavCoreRecoversAfterSensorSimIsKilledAndRestarted) {
  TempDir dir;
  auto sensor = std::make_unique<Service>("1.0.0", "sensor-sim", dir);
  Service nav("1.0.0", "nav-core", dir);
  ASSERT_TRUE(nav.becomes("OK", 3s));
  sensor.reset();
  EXPECT_TRUE(nav.becomes("FAIL sensor data stale", 3s));
  sensor = std::make_unique<Service>("1.0.0", "sensor-sim", dir);
  EXPECT_TRUE(nav.becomes("OK", 3s));
}

TEST(Services, FaultyReleaseStartsButNeverBecomesHealthy) {
  TempDir dir;
  Service sensor("1.2.0", "sensor-sim", dir), nav("1.2.0", "nav-core", dir);
  EXPECT_TRUE(sensor.becomes("OK", 3s));
  EXPECT_TRUE(nav.becomes("FAIL route planner", 3s));
  std::this_thread::sleep_for(500ms);
  EXPECT_TRUE(nav.ask("HEALTH").starts_with("FAIL route planner"));
}

TEST(Services, FailedStartupReleaseExitsAtOnce) {
  TempDir dir;
  Service nav("1.9.0", "nav-core", dir);
  const int status = nav.waitExit();
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 70);
}

TEST(Services, SigtermStopsCleanlyAndRemovesTheSockets) {
  for (const std::string name : {"sensor-sim", "nav-core", "motion-mock"}) {
    TempDir dir;
    Service service("1.1.0", name, dir);
    ASSERT_TRUE(eventually([&] { return service.ask("HEALTH") != "no answer"; }, 3s));
    service.signal(SIGTERM);
    const int status = service.waitExit();
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << name;
    EXPECT_TRUE(std::filesystem::is_empty(dir.path())) << name;
  }
}

TEST(Services, MissingEnvironmentIsReported) {
  const std::string binary = std::string(SIM_RELEASES_DIR) + "/1.0.0/bin/sensor-sim";
  const int status = std::system(("env -i " + binary + " 2>/dev/null").c_str());
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 1);
}
