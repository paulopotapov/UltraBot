#include "deployment.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <nlohmann/json.hpp>
#include <random>
#include <system_error>

#include "archive.hpp"
#include "fsutil.hpp"
#include "json_log.hpp"
#include "ubos/text.hpp"
#include "ubos/unique_fd.hpp"

namespace ubos {
namespace fs = std::filesystem;
namespace {

// Ends an operation as DEPLOY_REJECTED: the release itself is not acceptable.
class Rejected : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};
// Ends an operation before the switch; the running version is untouched.
class Failed : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};
class Aborted : public std::exception {};

// Removes a folder at the end of the scope, however that is reached.
struct RemoveTree {
  fs::path path;
  ~RemoveTree() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};

constexpr const char* kStoppedKey = "operator_stopped";
constexpr const char* kStampKey = "last_update_ms";
constexpr std::int64_t kStampStepMs = 2000;

Millis clamp_health_timeout(std::int64_t requested) {
  if (requested <= 0) return Millis(60000);
  return Millis(std::clamp<std::int64_t>(requested, 1000, 600000));
}

Millis full_jitter(Millis ceiling) {
  thread_local std::mt19937_64 engine{std::random_device{}()};
  return Millis(std::uniform_int_distribution<Millis::rep>(0, ceiling.count())(engine));
}

std::string partial_name(const Manifest& manifest) { return manifest.artifact_sha256 + ".part"; }

}  // namespace

const char* phase_name(pb::DeploymentPhase phase) {
  switch (phase) {
    case pb::DEPLOY_VERIFYING: return "verifying";
    case pb::DEPLOY_DOWNLOADING: return "downloading";
    case pb::DEPLOY_INSTALLING: return "installing";
    case pb::DEPLOY_SWITCHING: return "switching";
    case pb::DEPLOY_HEALTH_CHECK: return "health_check";
    case pb::DEPLOY_SUCCEEDED: return "succeeded";
    case pb::DEPLOY_REJECTED: return "rejected";
    case pb::DEPLOY_ROLLING_BACK: return "rolling_back";
    case pb::DEPLOY_ROLLED_BACK: return "rolled_back";
    case pb::DEPLOY_FAILED: return "failed";
    default: return "unspecified";
  }
}

std::set<std::string> operator_stopped(Store& store) {
  const auto text = store.get(kStoppedKey);
  const auto list = nlohmann::json::parse(text.value_or("[]"), nullptr, false);
  std::set<std::string> names;
  if (list.is_array()) {
    for (const auto& name : list) {
      if (name.is_string()) names.insert(name.get<std::string>());
    }
  }
  return names;
}

void set_operator_stopped(Store& store, const std::string& service, bool stopped) {
  auto names = operator_stopped(store);
  if (stopped ? names.insert(service).second : names.erase(service) > 0) {
    store.set(kStoppedKey, nlohmann::json(names).dump());
  }
}

DeploymentEngine::DeploymentEngine(EngineOptions options, Store& store, ReleaseStore& releases,
                                   const TrustStore& trust, Supervisor& supervisor,
                                   ArtifactSource& source, UpdateSink on_update,
                                   EventSink on_event)
    : options_(std::move(options)),
      store_(store),
      releases_(releases),
      trust_(trust),
      supervisor_(supervisor),
      source_(source),
      on_update_(std::move(on_update)),
      on_event_(std::move(on_event)),
      stamp_(std::strtoll(store_.get(kStampKey).value_or("0").c_str(), nullptr, 10)),
      stored_stamp_(stamp_) {}

void DeploymentEngine::checkpoint(std::string_view point) const {
  if (options_.checkpoint) options_.checkpoint(point);
}

void DeploymentEngine::shut_down() {
  {
    const std::lock_guard lock(mutex_);
    shutting_down_ = true;
    stop_fetch_.request_stop();
  }
  wake_.notify_all();
}

void DeploymentEngine::abort(const std::string& deployment_id) {
  {
    const std::lock_guard lock(mutex_);
    if (!active_ || active_->deployment_id() != deployment_id ||
        active_->phase() == pb::DEPLOY_ROLLING_BACK) {
      return;
    }
    abort_id_ = deployment_id;
    stop_fetch_.request_stop();
  }
  wake_.notify_all();
}

bool DeploymentEngine::aborted(const std::string& deployment_id) const {
  const std::lock_guard lock(mutex_);
  return !abort_id_.empty() && abort_id_ == deployment_id;
}

std::optional<pb::DeploymentUpdate> DeploymentEngine::active_update() const {
  const std::lock_guard lock(mutex_);
  return active_;
}

void DeploymentEngine::finish_active() {
  const std::lock_guard lock(mutex_);
  active_.reset();
  abort_id_.clear();
  if (!shutting_down_) stop_fetch_ = {};
}

void DeploymentEngine::pause(Millis duration) {
  std::unique_lock lock(mutex_);
  wake_.wait_for(lock, duration, [&] { return shutting_down_ || !abort_id_.empty(); });
  if (shutting_down_) throw Interrupted();
}

Operation DeploymentEngine::begin(const pb::Command& command, const std::string& deployment_id,
                                  bool rollback) {
  if (auto existing = store_.operation(command.command_id())) {
    if (!existing->terminal()) {
      log::info("deploy", "continuing an interrupted operation",
                {{"deployment_id", deployment_id}, {"phase", phase_name(existing->phase)}});
      stamp_ = std::max(stamp_, existing->updated_ms);
      const std::lock_guard lock(mutex_);
      active_ = existing->update();
    }
    return *existing;
  }
  Operation operation;
  operation.op_id = command.command_id();
  operation.deployment_id = deployment_id;
  operation.rollback = rollback;
  return operation;
}

// The server orders updates by their time. It must therefore grow, also when the
// clock is set back and after a restart. A mark ahead of the latest time is
// stored, so that not every progress report needs a write.
std::int64_t DeploymentEngine::next_stamp() {
  const auto next = std::max(options_.wall_clock(), stamp_ + 1);
  if (next > stored_stamp_) {
    store_.set(kStampKey, std::to_string(next + kStampStepMs));
    stored_stamp_ = next + kStampStepMs;
  }
  stamp_ = next;
  return next;
}

// An operation that never ended would block every later start of the services.
void DeploymentEngine::run(Operation& operation, const std::function<void()>& steps) {
  try {
    steps();
  } catch (const Interrupted&) {
    throw;
  } catch (const StoreError&) {
    // Without durable state no further step is safe; the command is repeated.
    throw;
  } catch (const std::exception& error) {
    advance(operation, pb::DEPLOY_FAILED,
            (operation.message.empty() ? "" : operation.message + "; ") + error.what());
  }
}

void DeploymentEngine::advance(Operation& operation, pb::DeploymentPhase phase,
                               const std::string& message) {
  operation.phase = phase;
  operation.message = clean_text(message);
  operation.updated_ms = next_stamp();
  store_.save_operation(operation);
  const auto update = operation.update();
  {
    const std::lock_guard lock(mutex_);
    active_ = update;
  }
  const bool bad = phase == pb::DEPLOY_FAILED || phase == pb::DEPLOY_REJECTED ||
                   phase == pb::DEPLOY_ROLLING_BACK || phase == pb::DEPLOY_ROLLED_BACK;
  log::write(bad ? log::Level::kWarn : log::Level::kInfo, "deploy", phase_name(phase),
             {{"deployment_id", operation.deployment_id},
              {"version", operation.version},
              {"from_version", operation.from_version},
              {"detail", operation.message}});
  pb::DeviceEvent event;
  event.set_kind("deploy.phase");
  event.set_severity(phase == pb::DEPLOY_FAILED ? "critical" : bad ? "warning" : "info");
  event.set_message(operation.message);
  (*event.mutable_attrs())["deployment_id"] = operation.deployment_id;
  (*event.mutable_attrs())["phase"] = phase_name(phase);
  (*event.mutable_attrs())["version"] = operation.version;
  on_event_(std::move(event));
  on_update_(update);
  checkpoint(phase_name(phase));
}

void DeploymentEngine::progress(const Operation& operation, std::uint64_t done,
                                std::uint64_t total) {
  auto update = operation.update();
  update.set_at_ms(next_stamp());
  update.set_bytes_done(done);
  update.set_bytes_total(total);
  {
    const std::lock_guard lock(mutex_);
    active_ = update;
  }
  on_update_(update);
}

pb::CommandUpdate DeploymentEngine::result(const Operation& operation) {
  pb::CommandUpdate update;
  update.set_command_id(operation.op_id);
  update.set_at_ms(wall_ms());
  update.set_message(operation.message);
  const auto good = operation.rollback ? pb::DEPLOY_ROLLED_BACK : pb::DEPLOY_SUCCEEDED;
  update.set_state(operation.phase == good                   ? pb::COMMAND_SUCCEEDED
                   : operation.phase == pb::DEPLOY_REJECTED ? pb::COMMAND_REJECTED
                                                             : pb::COMMAND_FAILED);
  finish_active();
  return update;
}

Manifest DeploymentEngine::verify(const pb::Deploy& request) const {
  std::string error;
  if (!trust_.verify(request.key_id(), request.manifest(), request.signature(), error)) {
    throw Rejected(error);
  }
  Manifest manifest;
  try {
    manifest = parse_manifest(request.manifest());
  } catch (const ManifestError& problem) {
    throw Rejected(std::string("invalid manifest: ") + problem.what());
  }
  error = incompatibility(manifest, options_.arch, options_.profile, options_.agent_version);
  if (!error.empty()) throw Rejected(error);
  // A version number means one content. Replacing the running release or the
  // rollback target under the same number would make a rollback meaningless.
  for (const auto& version : {releases_.current(), releases_.previous()}) {
    if (version != manifest.version) continue;
    const auto stored = releases_.stored_manifest(version);
    if (stored && stored->manifest != request.manifest()) {
      throw Rejected("version " + version + " is already installed with different content");
    }
  }
  return manifest;
}

void DeploymentEngine::download(const Operation& operation, const Manifest& manifest) {
  const auto part = releases_.staging() / partial_name(manifest);
  releases_.clean_staging(partial_name(manifest));
  const auto total = manifest.artifact_size;
  if (free_bytes(releases_.staging()) < total * 2 + options_.disk_reserve) {
    throw Failed("not enough free disk space for the artifact");
  }
  bool clean_retry_used = false;
  while (true) {
    const UniqueFd file(::open(part.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!file) throw std::system_error(errno, std::generic_category(), "open " + part.string());
    struct stat info {};
    if (::fstat(file.get(), &info) != 0) throw std::system_error(errno, std::generic_category());
    auto offset = static_cast<std::uint64_t>(info.st_size);
    if (offset > total) {
      if (::ftruncate(file.get(), 0) != 0) throw std::system_error(errno, std::generic_category());
      offset = 0;
    }
    bool resumed = offset > 0;
    ::lseek(file.get(), static_cast<off_t>(offset), SEEK_SET);
    auto last_byte = std::chrono::steady_clock::now();
    auto last_report = TimePoint{};
    int failures = 0;
    std::string violation;
    const auto stop = [&] {
      const std::lock_guard lock(mutex_);
      return stop_fetch_.get_token();
    }();
    while (offset < total) {
      checkpoint("fetch");
      const auto before = offset;
      const auto outcome = source_.fetch(
          manifest.artifact_sha256, offset, operation.deployment_id, stop,
          [&](std::uint64_t chunk_offset, std::string_view data) {
            if (chunk_offset != offset || data.size() > total - offset) {
              violation = "the server sent more or other data than the manifest announces";
              return false;
            }
            write_all(file.get(), data);
            offset += data.size();
            const auto now = std::chrono::steady_clock::now();
            if (now - last_report >= Millis(250) || offset == total) {
              last_report = now;
              progress(operation, offset, total);
            }
            return !stop.stop_requested();
          });
      if (!violation.empty()) {
        ::unlink(part.c_str());
        throw Rejected(violation);
      }
      if (aborted(operation.deployment_id)) throw Aborted();
      if (offset == total) break;
      if (outcome.status == FetchResult::Status::kPermanent) {
        throw Failed("artifact is not available: " + outcome.message);
      }
      if (offset > before) {
        failures = 0;
        last_byte = std::chrono::steady_clock::now();
      }
      if (std::chrono::steady_clock::now() - last_byte >= options_.download_patience) {
        throw Failed("download made no progress: " + outcome.message);
      }
      const auto ceiling =
          std::min(options_.retry_max, options_.retry_initial * (1 << std::min(failures, 10)));
      ++failures;
      log::warn("deploy", "download interrupted",
                {{"offset", offset}, {"total", total}, {"reason", outcome.message}});
      pause(full_jitter(ceiling));
      resumed = true;
    }
    if (::fsync(file.get()) != 0) throw std::system_error(errno, std::generic_category(), "fsync");
    if (sha256_file_hex(part) == manifest.artifact_sha256) return;
    ::unlink(part.c_str());
    // Bytes kept from an earlier attempt may be the damaged ones: one attempt
    // from the start decides whether the server's data is at fault.
    if (!resumed || clean_retry_used) {
      throw Rejected("artifact checksum does not match the signed manifest");
    }
    clean_retry_used = true;
    log::warn("deploy", "resumed download has a wrong checksum, downloading again");
  }
}

void DeploymentEngine::install(const Operation& operation, const Manifest& manifest,
                               const pb::Deploy& request) {
  const auto part = releases_.staging() / partial_name(manifest);
  const auto tree = releases_.staging() / "tree";
  fs::remove_all(tree);
  // The download may be from before a crash; never unpack unchecked bytes.
  std::error_code error;
  if (fs::file_size(part, error) != manifest.artifact_size || error ||
      sha256_file_hex(part) != manifest.artifact_sha256) {
    download(operation, manifest);
  }
  // A tree that filled the disk would also keep the database from writing.
  const RemoveTree cleanup{tree};
  ensure_directory(tree, 0755);
  try {
    extract_archive(part, tree,
                    {.max_unpacked_bytes = kMaxUnpackedBytes,
                     .keep_free_bytes = options_.disk_reserve});
  } catch (const ArchiveError& problem) {
    throw Rejected(problem.what());
  }
  for (const auto& service : manifest.services) {
    struct stat info {};
    if (::lstat((tree / service.exec).c_str(), &info) != 0 || !S_ISREG(info.st_mode) ||
        (info.st_mode & S_IXUSR) == 0) {
      throw Rejected("executable " + service.exec + " is missing from the artifact");
    }
  }
  checkpoint("extracted");
  releases_.install(tree, manifest.version,
                    {request.manifest(), request.signature(), request.key_id()});
  ::unlink(part.c_str());
}

void DeploymentEngine::stop_services() {
  running_version_.clear();
  started_for_.clear();
  supervisor_.stop_all(options_.stop_timeout);
}

void DeploymentEngine::run_release(const std::string& version, const Manifest& manifest,
                                   const std::set<std::string>& except) {
  auto env = options_.service_env;
  env["UBOS_VERSION"] = version;
  supervisor_.load(manifest.services, releases_.release_dir(version), env);
  running_version_ = version;
  supervisor_.start_all(except);
}

void DeploymentEngine::run_all(const Operation& operation, const std::string& version,
                               const Manifest& manifest) {
  try {
    store_.erase(kStoppedKey);
  } catch (const StoreError& error) {
    // Running services come first. It is tried again before the operation ends.
    log::warn("deploy", "cannot forget which services were stopped", {{"error", error.what()}});
  }
  run_release(version, manifest, {});
  started_for_ = operation.op_id;
}

// A step is repeated when its end could not be stored, for example on a full
// disk. What already runs must then be left alone.
bool DeploymentEngine::in_place(const Operation& operation, const std::string& version) const {
  return started_for_ == operation.op_id && running_version_ == version &&
         releases_.current() == version;
}

void DeploymentEngine::switch_over(const Operation& operation, const Manifest& manifest) {
  if (in_place(operation, operation.version)) return;
  stop_services();
  checkpoint("stopped");
  if (operation.from_version != operation.version) {
    releases_.set_previous(operation.from_version);
    checkpoint("previous_set");
    releases_.set_current(operation.version);
  }
  checkpoint("switched");
  run_all(operation, operation.version, manifest);
}

DeploymentEngine::Gate DeploymentEngine::health_gate(const Manifest& manifest, Millis timeout,
                                                     std::string& reason,
                                                     const std::string& deployment_id) {
  std::set<std::string> critical;
  for (const auto& service : manifest.services) {
    if (service.critical) critical.insert(service.name);
  }
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  bool counting = false;
  TimePoint healthy_since{};
  std::map<std::string, pid_t> pids;
  while (true) {
    std::map<std::string, pid_t> now_pids;
    std::string waiting_for;
    for (const auto& service : supervisor_.snapshot()) {
      if (!critical.contains(service.name)) continue;
      if (service.state == ServiceState::kFailed) {
        reason = "critical service " + service.name + " failed: " + service.detail;
        return Gate::kFailed;
      }
      if (service.state == ServiceState::kHealthy) {
        now_pids[service.name] = service.pid;
      } else if (waiting_for.empty()) {
        waiting_for = service.name + " is " + to_string(service.state) +
                      (service.detail.empty() ? "" : " (" + service.detail + ")");
      }
    }
    const auto now = std::chrono::steady_clock::now();
    const bool healthy = now_pids.size() == critical.size();
    // A changed pid means a restart between two looks.
    if (healthy && (!counting || now_pids != pids)) healthy_since = now;
    counting = healthy;
    pids = std::move(now_pids);
    if (healthy && now - healthy_since >= options_.stable_for) return Gate::kHealthy;
    if (!healthy && now >= deadline) {
      reason = "critical service " + waiting_for + " after " + std::to_string(timeout.count()) +
               " ms";
      return Gate::kFailed;
    }
    if (aborted(deployment_id)) {
      reason = "cancelled by a rollback request";
      return Gate::kFailed;
    }
    pause(Millis(50));
  }
}

void DeploymentEngine::roll_back(Operation& operation, Millis health_timeout) {
  {
    const std::lock_guard lock(mutex_);
    abort_id_.clear();  // served by this rollback
  }
  const auto cause = operation.message;
  const auto target = operation.from_version;
  if (target.empty()) {
    stop_services();
    releases_.set_current("");
    advance(operation, pb::DEPLOY_FAILED,
            cause + "; there is no previous version, services are stopped");
    return;
  }
  if (target == operation.version) {
    advance(operation, pb::DEPLOY_FAILED,
            cause + "; the same version was running before, nothing to roll back to");
    return;
  }
  std::string reason;
  try {
    const auto manifest = releases_.load(target, trust_);
    if (!in_place(operation, target)) {
      stop_services();
      checkpoint("rollback_stopped");
      releases_.set_current(target);
      checkpoint("rollback_switched");
      try {
        releases_.set_previous(operation.prev_version == target ? "" : operation.prev_version);
      } catch (const std::exception& error) {
        // Matters for a later rollback only; the services come first.
        log::warn("deploy", "cannot restore `previous`", {{"error", error.what()}});
      }
      run_all(operation, target, manifest);
    }
    // The abort request that led here must not end this check too.
    if (health_gate(manifest, health_timeout, reason, "") == Gate::kHealthy) {
      store_.erase(kStoppedKey);
      if (!operation.rollback) prune();
      advance(operation, pb::DEPLOY_ROLLED_BACK, cause + "; version " + target + " is running");
      return;
    }
  } catch (const Interrupted&) {
    throw;
  } catch (const StoreError&) {
    throw;
  } catch (const std::exception& error) {
    reason = error.what();
  }
  advance(operation, pb::DEPLOY_FAILED, cause + "; rollback to " + target + " failed: " + reason);
}

// Old releases only cost space: failing to remove one must not undo an update.
void DeploymentEngine::prune() {
  try {
    releases_.prune();
  } catch (const std::exception& error) {
    log::warn("deploy", "cannot remove old releases", {{"error", error.what()}});
  }
}

// What a rollback of this deployment returns to: the running version, or, when
// an earlier attempt already installed this one, what was running before that.
std::string DeploymentEngine::version_before(const Operation& operation) const {
  auto current = releases_.current();
  if (current.empty() || current != operation.version) return current;
  const auto earlier = store_.latest_deploy(operation.deployment_id);
  std::error_code ignored;
  if (earlier && earlier->version == current && !earlier->from_version.empty() &&
      fs::is_directory(releases_.release_dir(earlier->from_version), ignored)) {
    return earlier->from_version;
  }
  return current;
}

pb::CommandUpdate DeploymentEngine::deploy(const pb::Command& command) {
  auto operation = begin(command, command.deploy().deployment_id(), false);
  run(operation, [&] { install_release(operation, command.deploy()); });
  return result(operation);
}

void DeploymentEngine::install_release(Operation& operation, const pb::Deploy& request) {
  const auto health_timeout = clamp_health_timeout(request.health_timeout_ms());
  Manifest manifest;
  try {
    if (!operation.terminal() && operation.phase != pb::DEPLOY_ROLLING_BACK) {
      if (operation.phase == pb::DEPLOY_VERIFYING) {
        // Shown to the server as soon as possible, but not yet trusted.
        const auto hint = nlohmann::json::parse(request.manifest(), nullptr, false);
        if (hint.is_object() && hint.contains("version") && hint["version"].is_string()) {
          operation.version = clean_text(hint["version"].get_ref<const std::string&>(), 32);
        }
        operation.from_version = version_before(operation);
        advance(operation, pb::DEPLOY_VERIFYING);
      }
      manifest = verify(request);
      operation.version = manifest.version;
    }
    while (!operation.terminal()) {
      if (operation.phase != pb::DEPLOY_ROLLING_BACK && aborted(operation.deployment_id) &&
          operation.phase < pb::DEPLOY_SWITCHING) {
        throw Aborted();
      }
      switch (operation.phase) {
        case pb::DEPLOY_VERIFYING: advance(operation, pb::DEPLOY_DOWNLOADING); break;
        case pb::DEPLOY_DOWNLOADING:
          download(operation, manifest);
          advance(operation, pb::DEPLOY_INSTALLING);
          break;
        case pb::DEPLOY_INSTALLING:
          install(operation, manifest, request);
          operation.from_version = version_before(operation);
          operation.prev_version = releases_.previous();
          advance(operation, pb::DEPLOY_SWITCHING);
          break;
        case pb::DEPLOY_SWITCHING:
          switch_over(operation, manifest);
          advance(operation, pb::DEPLOY_HEALTH_CHECK);
          break;
        case pb::DEPLOY_HEALTH_CHECK: {
          if (running_version_ != operation.version) {
            stop_services();
            run_all(operation, operation.version, manifest);
          }
          std::string reason;
          if (health_gate(manifest, health_timeout, reason, operation.deployment_id) ==
              Gate::kHealthy) {
            store_.erase(kStoppedKey);
            prune();
            advance(operation, pb::DEPLOY_SUCCEEDED, "version " + operation.version + " is running");
          } else {
            advance(operation, pb::DEPLOY_ROLLING_BACK, reason);
          }
          break;
        }
        case pb::DEPLOY_ROLLING_BACK: roll_back(operation, health_timeout); break;
        default: throw std::logic_error("unexpected deployment phase");
      }
    }
  } catch (const Rejected& error) {
    // Possible after the switch only when a key was withdrawn in between.
    if (operation.phase >= pb::DEPLOY_SWITCHING) {
      advance(operation, pb::DEPLOY_ROLLING_BACK, error.what());
      roll_back(operation, health_timeout);
    } else {
      advance(operation, pb::DEPLOY_REJECTED, error.what());
    }
  } catch (const Aborted&) {
    advance(operation,
            operation.from_version.empty() ? pb::DEPLOY_FAILED : pb::DEPLOY_ROLLED_BACK,
            "cancelled before the switch; the running version did not change");
  } catch (const Interrupted&) {
    throw;
  } catch (const StoreError&) {
    throw;
  } catch (const std::exception& error) {
    if (operation.phase == pb::DEPLOY_ROLLING_BACK) throw;
    if (operation.phase >= pb::DEPLOY_SWITCHING) {
      advance(operation, pb::DEPLOY_ROLLING_BACK, error.what());
      roll_back(operation, health_timeout);
    } else {
      advance(operation, pb::DEPLOY_FAILED,
              std::string(error.what()) + "; the running version did not change");
    }
  }
}

pb::CommandUpdate DeploymentEngine::rollback(const pb::Command& command) {
  auto operation = begin(command, command.rollback().deployment_id(), true);
  run(operation, [&] { return_to_previous(operation, command.rollback()); });
  return result(operation);
}

void DeploymentEngine::return_to_previous(Operation& operation, const pb::Rollback& request) {
  constexpr Millis kHealthTimeout{60000};
  if (operation.phase == pb::DEPLOY_VERIFYING) {
    const auto current = releases_.current();
    auto target = releases_.previous();
    operation.version = current;
    const auto deployment = store_.latest_deploy(request.deployment_id());
    if (deployment && deployment->version != current) {
      if (!deployment->from_version.empty() && deployment->from_version == current) {
        operation.from_version = current;
        advance(operation, pb::DEPLOY_ROLLED_BACK, "version " + current + " is already running");
      } else {
        advance(operation, pb::DEPLOY_FAILED,
                "the running version " + (current.empty() ? "(none)" : current) +
                    " was not installed by this deployment");
      }
      return;
    }
    if (deployment && !deployment->from_version.empty()) target = deployment->from_version;
    std::error_code ignored;
    if (current.empty() || target.empty() || target == current ||
        !fs::is_directory(releases_.release_dir(target), ignored)) {
      advance(operation, pb::DEPLOY_FAILED, "there is no previous version to return to");
      return;
    }
    operation.from_version = target;
    operation.prev_version = current;
    advance(operation, pb::DEPLOY_ROLLING_BACK,
            request.reason().empty() ? "rollback requested" : clean_text(request.reason(), 256));
  }
  if (!operation.terminal()) roll_back(operation, kHealthTimeout);
}

void DeploymentEngine::boot() {
  // Exactly the commands that will be executed again after this start.
  std::set<std::string> resumed;
  for (const auto& record : store_.unfinished_commands()) {
    resumed.insert(record.command.command_id());
  }
  bool pending = false;
  bool switching = false;
  for (auto& operation : store_.unfinished_operations()) {
    if (resumed.contains(operation.op_id)) {
      pending = true;
      switching = switching || operation.phase >= pb::DEPLOY_SWITCHING;
      continue;
    }
    log::warn("deploy", "closing an operation that no command will continue",
              {{"deployment_id", operation.deployment_id}, {"phase", phase_name(operation.phase)}});
    // The time stays: this is no news about a deployment that may have been
    // repeated since.
    operation.phase = pb::DEPLOY_FAILED;
    operation.message += (operation.message.empty() ? "" : "; ") + std::string("it did not end");
    try {
      store_.save_operation(operation);
    } catch (const StoreError& error) {
      log::error("deploy", "cannot close the operation", {{"error", error.what()}});
    }
  }
  if (switching) return;
  const auto version = releases_.current();
  // A partial download of an interrupted deployment is worth keeping.
  if (!pending) releases_.clean_staging();
  if (version.empty()) {
    log::info("deploy", "no release is installed");
    return;
  }
  run_release(version, releases_.load(version, trust_), operator_stopped(store_));
}

}  // namespace ubos
