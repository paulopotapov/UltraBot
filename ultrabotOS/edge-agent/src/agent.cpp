#include "agent.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <ctime>
#include <fstream>
#include <nlohmann/json.hpp>
#include <random>

#include "crypto.hpp"
#include "fsutil.hpp"
#include "json_log.hpp"
#include "ubos/text.hpp"
#include "version.hpp"

namespace ubos {
namespace {

// Hash of the last enrollment token that the server has decided on.
constexpr const char* kUsedTokenKey = "enrollment.used_token";
// From here on a new token renews the certificate.
constexpr std::int64_t kRenewBeforeS = 30LL * 24 * 3600;

UniqueFd lock_instance(const std::filesystem::path& state_dir) {
  ensure_directory(state_dir, 0755);
  UniqueFd fd(::open((state_dir / "agent.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
  if (!fd || ::flock(fd.get(), LOCK_EX | LOCK_NB) != 0) {
    throw std::runtime_error("another agent uses " + state_dir.string());
  }
  return fd;
}

std::string os_name() {
  std::ifstream file("/etc/os-release");
  std::string line;
  while (std::getline(file, line)) {
    if (!line.starts_with("PRETTY_NAME=")) continue;
    auto name = line.substr(12);
    std::erase(name, '"');
    return clean_text(name, 128);
  }
  return "Linux";
}

}  // namespace

Agent::Agent(AgentOptions options)
    : config_(std::move(options.config)),
      boot_id_(random_uuid()),
      started_at_ms_(wall_ms()),
      instance_lock_(lock_instance(config_.state_dir)),
      service_run_dir_(config_.run_dir / "services"),
      store_(config_.state_dir / "agent.db"),
      identity_(config_.state_dir),
      trust_(config_.trusted_keys_dir),
      releases_(config_.state_dir) {
  utsname system{};
  ::uname(&system);
  arch_ = system.machine;
  ensure_directory(config_.run_dir, 0755);
  const auto& service_identity = options.service_identity;
  // Services create their sockets here; the agent connects through the group.
  ensure_directory(service_run_dir_, service_identity ? 0770 : 0700,
                   service_identity ? std::optional(service_identity->gid) : std::nullopt);
  ensure_directory(config_.state_dir / "logs", 0700);

  clean_stop_ = store_.get("clean_stop").has_value();
  store_.erase("clean_stop");
  if (const auto level = store_.get("config.log_level")) log::set_level(*level);
  if (const auto interval = store_.get("config.telemetry_interval_ms")) {
    telemetry_ms_ = std::clamp(std::strtol(interval->c_str(), nullptr, 10), 500L, 60000L);
  }

  session_ = std::make_unique<Session>(
      SessionOptions{.address = config_.fleet_addr,
                     .server_name = config_.server_name,
                     .ca_pem = read_file(config_.ca_file, 1U << 20U)},
      store_,
      Session::Callbacks{
          .hello = [this] { return hello(); },
          .command = [this](const pb::Command& command) {
            commands_->submit(command, session_->server_now_ms());
          },
          .welcome =
              [this](const pb::Welcome& welcome) {
                // A value set by an operator on this device wins.
                if (welcome.telemetry_interval_ms() > 0 &&
                    !store_.get("config.telemetry_interval_ms")) {
                  telemetry_ms_ =
                      std::clamp<std::int64_t>(welcome.telemetry_interval_ms(), 500, 60000);
                }
              },
          .active_deployment = [this] { return engine_->active_update(); },
          .reconnected =
              [this](Millis down, int attempts) {
                pb::DeviceEvent event;
                event.set_kind("agent.reconnected");
                event.set_severity("info");
                event.set_message("connection to the fleet server restored");
                (*event.mutable_attrs())["down_ms"] = std::to_string(down.count());
                (*event.mutable_attrs())["attempts"] = std::to_string(attempts);
                events_->add(std::move(event));
              }});
  events_ = std::make_unique<EventOutbox>(store_, [this] { session_->outbox_changed(); });
  const auto add_event = [this](pb::DeviceEvent event) { events_->add(std::move(event)); };
  supervisor_ = std::make_unique<Supervisor>(
      SupervisorOptions{.run_dir = service_run_dir_,
                        .log_dir = config_.state_dir / "logs",
                        .identity = service_identity,
                        .log_limits = {}},
      [this](const SupervisorEvent& event) { events_->add(event); });
  engine_ = std::make_unique<DeploymentEngine>(
      EngineOptions{.arch = arch_,
                    .profile = config_.profile,
                    .agent_version = kAgentVersion,
                    .service_env = {{"UBOS_DEVICE_ID", config_.device_id},
                                    {"PATH", "/usr/local/bin:/usr/bin:/bin"},
                                    {"LANG", "C.UTF-8"}},
                    .checkpoint = nullptr},
      store_, releases_, trust_, *supervisor_, *session_,
      [this](const pb::DeploymentUpdate& update) { deployment_update(update); },
      add_event);
  faults_ = std::make_unique<FaultManager>(
      FaultOptions{.is_virtual = config_.is_virtual,
                   .netfault = options.helper_dir / "ubos-netfault",
                   .stress = options.helper_dir / "ubos-stress",
                   .interface = config_.network_interface,
                   .identity = service_identity},
      *supervisor_, store_, add_event);
  commands_ = std::make_unique<CommandProcessor>(
      store_, *supervisor_, *engine_, *faults_,
      CommandProcessor::Hooks{
          .send_now = [this](const pb::CommandUpdate& u) { session_->send_command_update(u); },
          .results_changed = [this] { session_->outbox_changed(); },
          .set_telemetry_interval =
              [this](Millis interval) {
                telemetry_ms_ = interval.count();
                wake_.notify_all();
              }});
}

Agent::~Agent() { stop(); }

pb::DeviceInfo Agent::device_info() const {
  utsname system{};
  ::uname(&system);
  pb::DeviceInfo info;
  info.set_agent_version(kAgentVersion);
  info.set_os(os_name());
  info.set_kernel(system.release);
  info.set_arch(arch_);
  info.set_profile(config_.profile);
  info.set_virtual_(config_.is_virtual);
  info.set_boot_id(boot_id_);
  info.set_started_at_ms(started_at_ms_);
  return info;
}

pb::Inventory Agent::inventory() const {
  pb::Inventory inventory;
  inventory.set_current_version(releases_.current());
  inventory.set_previous_version(releases_.previous());
  for (const auto& version : releases_.installed()) inventory.add_installed_versions(version);
  for (const auto& service : supervisor_->snapshot()) {
    *inventory.add_services() = to_proto(service);
  }
  return inventory;
}

void Agent::deployment_update(const pb::DeploymentUpdate& update) {
  session_->send_deployment_update(update);
  if (update.phase() != pb::DEPLOY_SUCCEEDED && update.phase() != pb::DEPLOY_ROLLED_BACK &&
      update.phase() != pb::DEPLOY_FAILED) {
    return;
  }
  try {
    session_->send_inventory(inventory());  // the installed versions have changed
  } catch (const std::exception& error) {
    log::warn("agent", "cannot list the installed versions", {{"error", error.what()}});
  }
}

pb::Hello Agent::hello() {
  pb::Hello hello;
  *hello.mutable_info() = device_info();
  auto& inventory = *hello.mutable_inventory();
  inventory = this->inventory();
  for (auto& result : store_.unacknowledged_results(50)) {
    // The full result, with its log lines, follows on the stream.
    result.clear_log_lines();
    *inventory.add_recent_commands() = std::move(result);
  }
  for (auto& update : store_.finished_deployments(10)) {
    *inventory.add_recent_deployments() = std::move(update);
  }
  return hello;
}

bool Agent::wait(Millis duration) {
  std::unique_lock lock(mutex_);
  return !wake_.wait_for(lock, duration, [&] { return stopping_; });
}

void Agent::start() {
  pb::DeviceEvent event;
  event.set_kind("agent.started");
  event.set_severity("info");
  event.set_message(clean_stop_ ? "agent started" : "agent started without a clean stop before");
  (*event.mutable_attrs())["agent_version"] = kAgentVersion;
  (*event.mutable_attrs())["boot_id"] = boot_id_;
  (*event.mutable_attrs())["clean_stop"] = clean_stop_ ? "true" : "false";
  if (store_.recreated()) {
    event.set_severity("critical");
    event.set_message("the agent database was damaged and has been recreated");
  }
  events_->add(std::move(event));

  faults_->clear_leftovers();
  try {
    engine_->boot();
  } catch (const std::runtime_error& error) {
    // The device stays manageable, so a new deployment can repair it.
    log::error("agent", "the installed release cannot be started", {{"error", error.what()}});
    pb::DeviceEvent failure;
    failure.set_kind("service.failed");
    failure.set_severity("critical");
    failure.set_message(std::string("the installed release cannot be started: ") + error.what());
    events_->add(std::move(failure));
  }
  commands_->resume();
  control_ = std::make_unique<ControlSocket>(config_.run_dir / "agent.sock",
                                             [this] { return status_json(); });
  telemetry_ = std::thread([this] { telemetry_loop(); });
  network_ = std::thread([this] { network_loop(); });
}

void Agent::stop() {
  {
    const std::lock_guard lock(mutex_);
    if (stopping_) return;
    stopping_ = true;
  }
  wake_.notify_all();
  log::info("agent", "stopping");
  engine_->shut_down();
  commands_->close();
  if (telemetry_.joinable()) telemetry_.join();  // it looks at the faults
  faults_.reset();                               // ends an active fault
  control_.reset();
  // Shorter than the usual 10 s a container runtime grants.
  supervisor_->stop_all(Millis(6000));
  events_->flush();
  session_->drain(Millis(1000));
  session_->stop();
  if (network_.joinable()) network_.join();
  store_.set("clean_stop", "1");
  log::info("agent", "stopped");
}

void Agent::network_loop() {
  int failures = 0;
  bool refused = false;        // the server does not admit the stored identity
  bool renewal_tried = false;  // once is enough while the certificate still works
  std::mt19937_64 engine{std::random_device{}()};
  const auto pause = [&](Millis ceiling) {
    return wait(Millis(std::uniform_int_distribution<Millis::rep>(0, ceiling.count())(engine)));
  };
  while (true) {
    {
      const std::lock_guard lock(mutex_);
      if (stopping_) return;
    }
    try {
      const auto identity = identity_.load(config_.device_id);
      auto token = try_read_file(config_.enrollment_token_file, 4096).value_or("");
      while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back())) != 0) {
        token.pop_back();
      }
      const auto digest = token.empty() ? "" : sha256_hex(token);
      if (identity) {
        // A token works once. One that the server has not seen yet readmits a
        // device that is refused, and renews a certificate that ends soon.
        const bool unused = !token.empty() && store_.get(kUsedTokenKey) != digest;
        const bool renew = !renewal_tried && identity->not_after - std::time(nullptr) < kRenewBeforeS;
        if (!unused || !(refused || renew)) {
          if (refused && !wait(Millis(5000))) return;
          enrolled_ = !refused;
          refused = session_->run(*identity) == Session::End::kRefused;
          enrolled_ = false;
          failures = 0;
          continue;
        }
        renewal_tried = true;
      }
      if (token.empty()) {
        log::error("enrollment", "no readable enrollment token",
                   {{"file", config_.enrollment_token_file.string()}});
        if (!wait(Millis(10000))) return;
        continue;
      }
      const auto result =
          enroll(config_.enroll_addr, config_.server_name, read_file(config_.ca_file, 1U << 20U),
                 token, config_.device_id, device_info(), identity_);
      if (result.ok) refused = false;
      if (result.ok || result.refused) store_.set(kUsedTokenKey, digest);
      if (result.ok) {
        log::info("enrollment", "device certificate received");
        continue;
      }
      log::warn("enrollment", result.refused ? "refused by the server" : "failed",
                {{"reason", result.message}});
      if (result.refused && identity) continue;  // with what it has
      // A refused token does not become valid by asking faster.
      const auto ceiling =
          result.refused ? Millis(30000) : Millis(std::min(5000, 250 << std::min(failures, 5)));
      ++failures;
      if (!pause(ceiling)) return;
    } catch (const std::exception& error) {
      log::error("enrollment", "failed", {{"error", error.what()}});
      if (!wait(Millis(5000))) return;
    }
  }
}

void Agent::telemetry_loop() {
  MetricsCollector metrics({.disk = config_.state_dir});
  SensorMonitor sensors(*supervisor_, [this](pb::DeviceEvent e) { events_->add(std::move(e)); });
  metrics.collect({}, std::chrono::steady_clock::now());  // baseline for the CPU rate
  auto next = std::chrono::steady_clock::now() + Millis(500);
  do {
    try {
      const auto fault = faults_->active();
      const bool sensor_fault =
          fault && fault->kind() == pb::InjectFault::SENSOR_DISCONNECT;
      const auto now = std::chrono::steady_clock::now();
      const bool due = now >= next;
      // Looks more often while sensors are away, for useful recovery times.
      if (!due && !sensor_fault && !sensors.disconnected()) continue;
      const auto readings = sensors.poll(sensor_fault ? fault->experiment_id() : "");
      if (!due) continue;
      next = now + Millis(telemetry_ms_.load());
      auto telemetry = metrics.collect(supervisor_->snapshot(), now);
      for (const auto& reading : readings) *telemetry.add_simulated() = reading;
      session_->offer_telemetry(std::move(telemetry));
    } catch (const std::exception& error) {
      log::warn("telemetry", "collection failed", {{"error", error.what()}});
    }
  } while (wait(Millis(200)));
}

std::string Agent::status_json() {
  nlohmann::ordered_json status;
  status["device_id"] = config_.device_id;
  status["profile"] = config_.profile;
  status["virtual"] = config_.is_virtual;
  status["agent_version"] = kAgentVersion;
  status["boot_id"] = boot_id_;
  status["started_at_ms"] = started_at_ms_;
  status["enrolled"] = enrolled_ || session_->connected();
  status["connected"] = session_->connected();
  status["rtt_us"] = session_->last_rtt_us();
  status["current_version"] = releases_.current();
  status["previous_version"] = releases_.previous();
  status["installed_versions"] = releases_.installed();
  status["outbox_events"] = store_.event_count();
  status["dropped_events"] = store_.dropped_events();
  status["log_level"] = log::level_name();
  if (const auto active = engine_->active_update()) {
    status["deployment"] = {{"id", active->deployment_id()},
                            {"version", active->version()},
                            {"phase", phase_name(active->phase())},
                            {"bytes_done", active->bytes_done()},
                            {"bytes_total", active->bytes_total()}};
  }
  std::map<pid_t, std::string> owners;
  status["services"] = nlohmann::ordered_json::array();
  for (const auto& service : supervisor_->snapshot()) {
    if (service.pid != 0) owners[service.pid] = service.name;
    status["services"].push_back({{"name", service.name},
                                  {"state", to_string(service.state)},
                                  {"critical", service.critical},
                                  {"pid", service.pid},
                                  {"restarts", service.restarts},
                                  {"since_ms", service.since_ms},
                                  {"detail", service.detail}});
  }
  // Everything visible in this PID namespace, attributed through its group.
  status["processes"] = nlohmann::ordered_json::array();
  const pid_t self = ::getpid();
  for (const auto& process : list_processes()) {
    if (status["processes"].size() >= 200) break;
    const auto owner = owners.find(process.pgid);
    const std::string role = process.pid == self         ? "agent"
                             : owner != owners.end()     ? "service"
                             : process.ppid == self      ? "helper"
                                                         : "other";
    status["processes"].push_back({{"pid", process.pid},
                                   {"name", process.comm},
                                   {"role", role},
                                   {"service", owner != owners.end() ? owner->second : ""},
                                   {"rss_bytes", process.rss_bytes}});
  }
  return status.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
}

}  // namespace ubos
