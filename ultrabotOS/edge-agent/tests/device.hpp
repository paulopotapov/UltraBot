#pragma once

#include <gtest/gtest.h>
#include <sys/utsname.h>

#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "deployment.hpp"
#include "event_outbox.hpp"
#include "fsutil.hpp"
#include "support.hpp"

namespace ubos::test {

// Serves artifacts from memory and can misbehave.
class FakeSource final : public ArtifactSource {
 public:
  FetchResult fetch(const std::string& sha256, std::uint64_t offset, const std::string&,
                    const std::stop_token& stop,
                    const std::function<bool(std::uint64_t, std::string_view)>& sink) override {
    ++fetches;
    last_offset = offset;
    if (refuse) return {FetchResult::Status::kPermanent, "gone"};
    if (offline) return {FetchResult::Status::kRetry, "not connected"};
    while (stalled && !stop.stop_requested()) std::this_thread::sleep_for(Millis(5));
    if (stop.stop_requested()) return {FetchResult::Status::kRetry, "cancelled"};
    auto data = artifacts.at(sha256);
    if (corrupt) data[data.size() / 2] = static_cast<char>(data[data.size() / 2] ^ 1);
    data += extra;
    std::uint64_t sent = 0;
    while (offset < data.size()) {
      const auto size = std::min<std::uint64_t>(chunk, data.size() - offset);
      if (!sink(offset + shift, std::string_view(data).substr(offset, size))) {
        return {FetchResult::Status::kRetry, "stopped"};
      }
      offset += size;
      sent += size;
      if (break_after != 0 && sent >= break_after) {
        break_after = 0;
        return {FetchResult::Status::kRetry, "connection lost"};
      }
    }
    return {};
  }
  void add(const Release& release) { artifacts[release.sha256] = release.artifact; }

  std::map<std::string, std::string> artifacts;
  std::atomic<int> fetches{0};
  std::atomic<std::uint64_t> last_offset{0};
  std::uint64_t chunk = 65536;
  std::uint64_t break_after = 0;
  std::uint64_t shift = 0;
  std::string extra;
  std::atomic<bool> corrupt{false};
  std::atomic<bool> refuse{false};
  std::atomic<bool> offline{false};
  std::atomic<bool> stalled{false};  // connected, but no data arrives
};

struct SimulatedCrash {
  std::string point;
};

// The device-side stack without a network. Destroying it is the closest thing
// to a crash inside one process: services are killed and nothing is saved.
class Device {
 public:
  Device(const std::filesystem::path& root, FakeSource& source,
         std::function<void(std::string_view)> checkpoint = nullptr,
         std::function<std::int64_t()> wall_clock = wall_ms)
      : trust(root / "keys") {
    ensure_directory(root / "state", 0755);
    ensure_directory(root / "run", 0755);
    store = std::make_unique<Store>(root / "state/agent.db");
    releases = std::make_unique<ReleaseStore>(root / "state");
    outbox = std::make_unique<EventOutbox>(*store, [] {});
    supervisor = std::make_unique<Supervisor>(
        SupervisorOptions{.run_dir = root / "run", .log_dir = {}, .identity = std::nullopt,
                          .log_limits = {}},
        [this](const SupervisorEvent& event) { outbox->add(event); });
    utsname system{};
    ::uname(&system);
    engine = std::make_unique<DeploymentEngine>(
        EngineOptions{.arch = system.machine,
                      .profile = "ultrabot-virtual",
                      .agent_version = "0.1.0",
                      .service_env = {},
                      .stable_for = Millis(150),
                      .stop_timeout = Millis(3000),
                      .retry_initial = Millis(5),
                      .retry_max = Millis(20),
                      .download_patience = Millis(2000),
                      .wall_clock = std::move(wall_clock),
                      .checkpoint = std::move(checkpoint)},
        *store, *releases, trust, *supervisor, source,
        [this](const pb::DeploymentUpdate& update) {
          const std::lock_guard lock(mutex);
          updates.push_back(update);
        },
        [this](pb::DeviceEvent event) { outbox->add(std::move(event)); });
  }
  [[nodiscard]] std::vector<pb::DeploymentPhase> phases() {
    const std::lock_guard lock(mutex);
    std::vector<pb::DeploymentPhase> result;
    for (const auto& update : updates) {
      if (result.empty() || result.back() != update.phase()) result.push_back(update.phase());
    }
    return result;
  }
  [[nodiscard]] bool healthy(const std::string& name = "svc") const {
    const auto service = supervisor->service(name);
    return service && service->state == ServiceState::kHealthy;
  }
  // The version the running process was started with, as it reported itself.
  [[nodiscard]] std::string running_version(const std::string& name = "svc") const {
    const auto lines = supervisor->logs(name, 100);
    if (!lines || !healthy(name)) return "";
    for (auto it = lines->rbegin(); it != lines->rend(); ++it) {
      const auto at = it->find(" version ");
      if (at != std::string::npos) return it->substr(at + 9, it->find(' ', at + 9) - at - 9);
    }
    return "";
  }

  std::mutex mutex;
  std::vector<pb::DeploymentUpdate> updates;
  TrustStore trust;
  std::unique_ptr<Store> store;
  std::unique_ptr<ReleaseStore> releases;
  std::unique_ptr<EventOutbox> outbox;
  std::unique_ptr<Supervisor> supervisor;
  std::unique_ptr<DeploymentEngine> engine;
};

}  // namespace ubos::test
