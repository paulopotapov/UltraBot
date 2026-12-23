#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ubos/service_spec.hpp"

namespace ubos {

inline constexpr std::uint64_t kMaxArtifactBytes = 64ULL << 20U;
inline constexpr std::uint64_t kMaxUnpackedBytes = 256ULL << 20U;

struct SemVer {
  int major = 0;
  int minor = 0;
  int patch = 0;
  auto operator<=>(const SemVer&) const = default;
};
// Strict MAJOR.MINOR.PATCH without leading zeros.
std::optional<SemVer> parse_version(std::string_view text);
bool valid_service_name(std::string_view name);
// A relative path without empty, "." or ".." components.
bool safe_relative_path(std::string_view path);

struct Manifest {
  std::string name;
  std::string version;
  std::string arch;
  std::vector<std::string> profiles;
  std::string min_agent_version;
  std::string artifact_sha256;
  std::uint64_t artifact_size = 0;
  std::string notes;
  std::vector<ServiceSpec> services;  // in dependency order
};

class ManifestError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Throws ManifestError. Call only after the signature over `json` was verified.
Manifest parse_manifest(std::string_view json);

// Empty when the release can run here, otherwise the reason.
std::string incompatibility(const Manifest& manifest, std::string_view arch,
                            std::string_view profile, std::string_view agent_version);

}  // namespace ubos
