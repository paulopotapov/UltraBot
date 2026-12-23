#include "manifest.hpp"

#include <algorithm>
#include <charconv>
#include <nlohmann/json.hpp>

namespace ubos {
namespace {

using nlohmann::json;

const json& member(const json& object, const char* key) {
  const auto it = object.find(key);
  if (it == object.end()) throw ManifestError(std::string("missing field ") + key);
  return *it;
}

std::string text(const json& object, const char* key, std::size_t max = 256) {
  const auto& value = member(object, key);
  if (!value.is_string()) throw ManifestError(std::string("field is not text: ") + key);
  auto result = value.get<std::string>();
  if (result.size() > max || result.find('\0') != std::string::npos) {
    throw ManifestError(std::string("field is not acceptable: ") + key);
  }
  return result;
}

std::int64_t number(const json& object, const char* key, std::int64_t fallback, std::int64_t low,
                    std::int64_t high) {
  const auto it = object.find(key);
  if (it == object.end()) return fallback;
  if (!it->is_number_integer()) throw ManifestError(std::string("field is not an integer: ") + key);
  // Unsigned values beyond int64 would wrap in get<int64_t>().
  if (it->is_number_unsigned() && it->get<std::uint64_t>() > static_cast<std::uint64_t>(high)) {
    throw ManifestError(std::string("field is out of range: ") + key);
  }
  const auto value = it->get<std::int64_t>();
  if (value < low || value > high) {
    throw ManifestError(std::string("field is out of range: ") + key);
  }
  return value;
}

std::vector<std::string> texts(const json& object, const char* key, std::size_t max_items) {
  const auto it = object.find(key);
  if (it == object.end()) return {};
  if (!it->is_array() || it->size() > max_items) {
    throw ManifestError(std::string("field is not an acceptable list: ") + key);
  }
  std::vector<std::string> result;
  for (const auto& entry : *it) {
    if (!entry.is_string()) throw ManifestError(std::string("list entry is not text: ") + key);
    auto value = entry.get<std::string>();
    if (value.size() > 4096 || value.find('\0') != std::string::npos) {
      throw ManifestError(std::string("list entry is not acceptable: ") + key);
    }
    result.push_back(std::move(value));
  }
  return result;
}

json section(const json& object, const char* key) {
  const auto it = object.find(key);
  if (it == object.end()) return json::object();
  if (!it->is_object()) throw ManifestError(std::string("field is not an object: ") + key);
  return *it;
}

ServiceSpec parse_service(const json& object) {
  if (!object.is_object()) throw ManifestError("service is not an object");
  ServiceSpec spec;
  spec.name = text(object, "name");
  if (!valid_service_name(spec.name)) throw ManifestError("invalid service name");
  spec.exec = text(object, "exec", 512);
  if (!safe_relative_path(spec.exec)) throw ManifestError("invalid exec path of " + spec.name);
  spec.args = texts(object, "args", 64);
  spec.depends_on = texts(object, "depends_on", 32);
  const auto& critical = member(object, "critical");
  if (!critical.is_boolean()) throw ManifestError("critical is not a boolean");
  spec.critical = critical.get<bool>();

  const auto health = section(object, "health");
  spec.policy.health_interval = Millis(number(health, "interval_ms", 500, 50, 60000));
  spec.policy.health_timeout = Millis(number(health, "timeout_ms", 1000, 10, 60000));
  spec.policy.health_failures = static_cast<int>(number(health, "failures", 3, 1, 100));
  spec.policy.start_grace = Millis(number(health, "start_grace_ms", 5000, 0, 600000));
  const auto restart = section(object, "restart");
  spec.policy.max_restarts = static_cast<int>(number(restart, "max_restarts", 5, 0, 1000));
  spec.policy.restart_window = Millis(number(restart, "window_ms", 60000, 1000, 3600000));
  spec.policy.backoff_initial = Millis(number(restart, "backoff_initial_ms", 250, 1, 600000));
  spec.policy.backoff_max = Millis(number(restart, "backoff_max_ms", 8000, 1, 600000));
  if (spec.policy.backoff_initial > spec.policy.backoff_max) {
    throw ManifestError("backoff_initial_ms exceeds backoff_max_ms");
  }
  const auto limits = section(object, "limits");
  spec.memory_limit_bytes =
      static_cast<std::uint64_t>(number(limits, "memory_mb", 0, 0, 65536)) << 20U;
  spec.max_open_files = static_cast<std::uint64_t>(number(limits, "nofile", 0, 0, 65536));
  if (spec.max_open_files != 0 && spec.max_open_files < 16) {
    throw ManifestError("nofile is too small to start a process");
  }
  return spec;
}

}  // namespace

std::optional<SemVer> parse_version(std::string_view text) {
  SemVer version;
  int* const parts[] = {&version.major, &version.minor, &version.patch};
  for (int i = 0; i < 3; ++i) {
    const auto end = i < 2 ? text.find('.') : text.size();
    if (end == std::string_view::npos) return std::nullopt;
    const auto part = text.substr(0, end);
    if (part.empty() || part.size() > 9 || (part.size() > 1 && part.front() == '0') ||
        !std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; })) {
      return std::nullopt;
    }
    std::from_chars(part.data(), part.data() + part.size(), *parts[i]);
    text.remove_prefix(i < 2 ? end + 1 : end);
  }
  return version;
}

bool valid_service_name(std::string_view name) {
  return !name.empty() && name.size() <= 32 && name.front() >= 'a' && name.front() <= 'z' &&
         std::all_of(name.begin(), name.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
         });
}

bool safe_relative_path(std::string_view path) {
  if (path.empty() || path.size() > 512 || path.front() == '/') return false;
  if (std::any_of(path.begin(), path.end(), [](char c) {
        return static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == '\\';
      })) {
    return false;
  }
  while (true) {
    const auto end = path.find('/');
    const auto part = path.substr(0, end);
    if (part.empty() || part == "." || part == ".." || part.size() > 255) return false;
    if (end == std::string_view::npos) return true;
    path.remove_prefix(end + 1);
  }
}

Manifest parse_manifest(std::string_view text_view) {
  if (text_view.size() > (1U << 18U)) throw ManifestError("manifest is too large");
  const auto root = json::parse(text_view.begin(), text_view.end(), nullptr, false);
  if (root.is_discarded() || !root.is_object()) throw ManifestError("manifest is not a JSON object");
  if (number(root, "schema", 0, 0, 1000000) != 1) throw ManifestError("unsupported manifest schema");
  Manifest manifest;
  manifest.name = text(root, "name");
  if (!valid_service_name(manifest.name)) throw ManifestError("invalid release name");
  manifest.version = text(root, "version");
  if (!parse_version(manifest.version)) throw ManifestError("invalid version");
  manifest.arch = text(root, "arch");
  manifest.profiles = texts(root, "profiles", 32);
  manifest.min_agent_version = text(root, "min_agent_version");
  if (!parse_version(manifest.min_agent_version)) throw ManifestError("invalid min_agent_version");
  if (root.contains("notes")) manifest.notes = text(root, "notes", 65536);

  const auto artifact = section(root, "artifact");
  manifest.artifact_sha256 = text(artifact, "sha256");
  if (manifest.artifact_sha256.size() != 64 ||
      !std::all_of(manifest.artifact_sha256.begin(), manifest.artifact_sha256.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
      })) {
    throw ManifestError("invalid artifact sha256");
  }
  member(artifact, "size");
  manifest.artifact_size = static_cast<std::uint64_t>(
      number(artifact, "size", 0, 1, static_cast<std::int64_t>(kMaxArtifactBytes)));

  const auto& services = member(root, "services");
  if (!services.is_array() || services.empty() || services.size() > 32) {
    throw ManifestError("a release needs 1 to 32 services");
  }
  for (const auto& entry : services) manifest.services.push_back(parse_service(entry));
  try {
    manifest.services = dependency_order(std::move(manifest.services));
  } catch (const std::invalid_argument& error) {
    throw ManifestError(error.what());
  }
  return manifest;
}

std::string incompatibility(const Manifest& manifest, std::string_view arch,
                            std::string_view profile, std::string_view agent_version) {
  if (manifest.arch != arch) {
    return "release is built for " + manifest.arch + ", this device is " + std::string(arch);
  }
  if (std::find(manifest.profiles.begin(), manifest.profiles.end(), profile) ==
      manifest.profiles.end()) {
    return "release does not support profile " + std::string(profile);
  }
  const auto agent = parse_version(agent_version);
  const auto needed = parse_version(manifest.min_agent_version);
  if (!agent || !needed || *needed > *agent) {
    return "release needs agent " + manifest.min_agent_version + " or newer";
  }
  return "";
}

}  // namespace ubos
