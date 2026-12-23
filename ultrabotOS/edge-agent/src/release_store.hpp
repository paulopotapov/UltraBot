#pragma once

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "crypto.hpp"
#include "manifest.hpp"

namespace ubos {

struct SignedManifest {
  std::string manifest;  // the exact signed bytes
  std::string signature;
  std::string key_id;
};

// releases/<version>/, the `current` and `previous` links and staging/.
// Every change is a single rename, so a crash leaves the old or the new state.
class ReleaseStore {
 public:
  explicit ReleaseStore(std::filesystem::path state_dir);

  // Empty when the link is missing or does not name an installed release.
  [[nodiscard]] std::string current() const { return linked("current"); }
  [[nodiscard]] std::string previous() const { return linked("previous"); }
  [[nodiscard]] std::vector<std::string> installed() const;
  [[nodiscard]] std::filesystem::path release_dir(const std::string& version) const;
  [[nodiscard]] const std::filesystem::path& staging() const { return staging_; }

  // Reads the manifest stored with a release and verifies it again. Throws
  // std::runtime_error when it is missing, damaged or no longer trusted.
  [[nodiscard]] Manifest load(const std::string& version, const TrustStore& trust) const;
  [[nodiscard]] std::optional<SignedManifest> stored_manifest(const std::string& version) const;

  // Moves a staged tree to releases/<version>, replacing an older copy.
  void install(const std::filesystem::path& tree, const std::string& version,
               const SignedManifest& manifest);
  void set_current(const std::string& version) { point("current", version); }
  void set_previous(const std::string& version) { point("previous", version); }
  // Removes every release except `current`, `previous` and `keep`.
  std::vector<std::string> prune(const std::set<std::string>& keep = {});
  // Removes staged data except the partial download named `keep`.
  void clean_staging(const std::string& keep = "");

 private:
  [[nodiscard]] std::string linked(const char* name) const;
  void point(const char* name, const std::string& version);  // empty removes the link

  std::filesystem::path root_;
  std::filesystem::path releases_;
  std::filesystem::path staging_;
};

}  // namespace ubos
