// A service for tests with controllable misbehaviour. It implements the health
// protocol of docs/CONTRACTS.md. Not part of any release.
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_term(int) { g_stop = 1; }

long now_ms() {
  return static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count());
}

std::string env(const char* name) {
  const char* value = std::getenv(name);
  return value == nullptr ? "" : value;
}

void note(const std::string& what) {
  std::ofstream(env("UBOS_RUN_DIR") + "/order.log", std::ios::app)
      << what << " " << env("UBOS_SERVICE") << "\n";
}

int count_start() {
  const std::string path = env("UBOS_RUN_DIR") + "/" + env("UBOS_SERVICE") + ".starts";
  int starts = 0;
  std::ifstream(path) >> starts;
  std::ofstream(path) << ++starts;
  return starts;
}

}  // namespace

int main(int argc, char** argv) {
  std::map<std::string, long> options;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    const auto equals = arg.find('=');
    options[arg.substr(0, equals)] =
        equals == std::string::npos ? 1 : std::atol(arg.c_str() + equals + 1);
  }
  const auto has = [&](const char* name) { return options.count(name) != 0; };
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  const int starts = count_start();
  std::printf("start %d of %s version %s uid %d\n", starts, env("UBOS_SERVICE").c_str(),
              env("UBOS_VERSION").c_str(), static_cast<int>(::getuid()));
  std::fprintf(stderr, "stderr line\n");

  if (has("--exit-first") && starts <= options["--exit-first"]) return 3;
  if (has("--exit")) return static_cast<int>(options["--exit"]);
  if (has("--allocate-mb")) {
    const std::size_t size = static_cast<std::size_t>(options["--allocate-mb"]) << 20U;
    void* memory = std::malloc(size);
    if (memory == nullptr) {
      std::printf("allocation refused\n");
      return 9;
    }
    std::memset(memory, 1, size);
  }
  if (has("--flood")) {
    for (long i = 0; i < options["--flood"]; ++i) std::printf("flood line %ld\n", i);
  }
  if (has("--read-file-denied")) {
    // Reports whether the identity directory next to the release is readable.
    std::ifstream key("../../identity/device.key");
    std::printf("identity %s\n", key.good() ? "READABLE" : "denied");
  }
  if (has("--fork-child") && ::fork() == 0) {
    std::signal(SIGTERM, SIG_IGN);
    std::ofstream(env("UBOS_RUN_DIR") + "/child.pid") << ::getpid();
    while (true) ::pause();
  }

  if (has("--ignore-term")) {
    std::signal(SIGTERM, SIG_IGN);
  } else {
    struct sigaction action {};
    action.sa_handler = on_term;
    ::sigaction(SIGTERM, &action, nullptr);
  }

  const std::string path = env("UBOS_HEALTH_SOCK");
  const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::strncpy(address.sun_path, path.c_str(), sizeof address.sun_path - 1);
  if (!has("--no-socket") &&
      (::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 ||
       ::listen(listener, 8) != 0)) {
    std::perror("listen");
    return 4;
  }
  note("up");
  const long begin = now_ms();
  long disconnected_until = 0;
  const auto passed = [&](const char* name) {
    return has(name) && now_ms() - begin >= options[name];
  };
  while (g_stop == 0) {
    if (passed("--crash-after")) std::abort();
    pollfd waiter{listener, POLLIN, 0};
    if (::poll(&waiter, has("--no-socket") ? 0 : 1, 20) <= 0) continue;
    const int client = ::accept(listener, nullptr, nullptr);
    if (client < 0) continue;
    char buffer[128] = {};
    const auto n = ::recv(client, buffer, sizeof buffer - 1, 0);
    const std::string request(buffer, n > 0 ? static_cast<std::size_t>(n) : 0);
    std::string answer = "FAIL unknown request\n";
    if (request == "HEALTH\n") {
      if (has("--silent")) continue;  // keeps the connection open, never answers
      const bool warming = has("--healthy-after") && !passed("--healthy-after");
      const bool bad = has("--fail") || warming || passed("--fail-after");
      answer = bad ? "FAIL not ready\n" : "OK fine\n";
      if (has("--odd-detail")) {
        // One byte that is no UTF-8, then a character across the 256th byte.
        answer = "OK \xFF" + std::string(251, 'a') + "\xE2\x82\xAC\n";
      }
    } else if (request == "READINGS\n") {
      answer = now_ms() < disconnected_until
                   ? "[]\n"
                   : "[{\"name\":\"battery\",\"value\":81.5,\"unit\":\"%\"}]\n";
    } else if (request.rfind("DISCONNECT ", 0) == 0) {
      disconnected_until = now_ms() + std::atol(request.c_str() + 11);
      answer = "OK\n";
    }
    ::send(client, answer.data(), answer.size(), MSG_NOSIGNAL);
    ::close(client);
  }
  note("down");
  return 0;
}
