#include <sys/stat.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "agent.hpp"
#include "config.hpp"
#include "fsutil.hpp"
#include "json_log.hpp"
#include "privileges.hpp"
#include "ubos/unix_socket.hpp"
#include "version.hpp"

namespace {

constexpr const char* kUsage =
    "usage: ubos-agent [run] [--config FILE]   run the edge agent\n"
    "       ubos-agent status [--config FILE]  print the state of the running agent\n"
    "       ubos-agent --version\n";

int show_status(const ubos::Config& config) {
  const auto answer = ubos::unix_request(config.run_dir / "agent.sock", "STATUS",
                                         ubos::Millis(3000), 1U << 20U);
  if (!answer) {
    std::fputs("the agent does not answer\n", stderr);
    return 1;
  }
  std::puts(answer->c_str());
  return 0;
}

int run_agent(ubos::Config config) {
  if (!ubos::log::set_level(config.log_level)) {
    throw std::runtime_error("agent.json: unknown log_level");
  }
  ::umask(022);
  auto identity = ubos::prepare_service_identity(config.service_user);
  const auto capabilities = ubos::limit_capabilities();
  if (!identity) {
    ubos::log::warn("agent", "not running as root: services share the agent's user");
  }

  // Blocked before any thread exists, so that only sigwait() below sees them.
  sigset_t signals;
  ::sigemptyset(&signals);
  ::sigaddset(&signals, SIGTERM);
  ::sigaddset(&signals, SIGINT);
  ::pthread_sigmask(SIG_BLOCK, &signals, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  const auto device_id = config.device_id;
  ubos::Agent agent({.config = std::move(config),
                     .service_identity = identity,
                     .helper_dir = std::filesystem::read_symlink("/proc/self/exe").parent_path()});
  ubos::log::info("agent", "starting",
                  {{"version", ubos::kAgentVersion},
                   {"device_id", device_id},
                   {"capabilities", capabilities}});
  agent.start();
  int received = 0;
  ::sigwait(&signals, &received);
  agent.stop();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::string> args(argv + 1, argv + argc);
  std::string config_file = "/etc/ultrabotos/agent.json";
  std::string command = "run";
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--version") {
      std::printf("ubos-agent %s\n", ubos::kAgentVersion);
      return 0;
    }
    if (args[i] == "--config" && i + 1 < args.size()) {
      config_file = args[++i];
    } else if (i == 0 && (args[i] == "run" || args[i] == "status")) {
      command = args[i];
    } else {
      std::fputs(kUsage, stderr);
      return 2;
    }
  }
  try {
    auto config = ubos::parse_config(ubos::read_file(config_file, 65536));
    return command == "status" ? show_status(config) : run_agent(std::move(config));
  } catch (const std::exception& error) {
    ubos::log::error("agent", "cannot run", {{"error", error.what()}});
    return 1;
  }
}
