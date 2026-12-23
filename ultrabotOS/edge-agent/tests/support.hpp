#pragma once

#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "fleet.pb.h"
#include "ubos/clock.hpp"

struct evp_pkey_st;

namespace ubos::test {

namespace pb = ultrabotos::v1;

class TempDir {
 public:
  TempDir();
  ~TempDir();
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

class SigningKey {
 public:
  SigningKey();
  ~SigningKey();
  SigningKey(const SigningKey&) = delete;
  SigningKey& operator=(const SigningKey&) = delete;
  [[nodiscard]] std::string public_key() const;
  [[nodiscard]] std::string id() const;
  [[nodiscard]] std::string sign(const std::string& message) const;
  void trust_in(const std::filesystem::path& dir) const;  // writes <id>.pub

 private:
  evp_pkey_st* key_;
};

struct TarEntry {
  std::string path;
  std::string content;
  int mode = 0644;
  char type = 'f';  // f file, d folder, s symlink, h hard link, c device, p fifo
  std::string link;
};
std::string make_tar_gz(const std::vector<TarEntry>& entries);
std::string file_content(const std::filesystem::path& path);

struct Release {
  std::string version;
  std::string manifest;
  std::string signature;
  std::string key_id;
  std::string artifact;
  std::string sha256;
};
// A service entry that runs the test service with short health intervals.
nlohmann::json test_service_entry(const std::string& name,
                                  const std::vector<std::string>& args = {},
                                  const std::vector<std::string>& deps = {},
                                  bool critical = true);
nlohmann::json test_manifest(const std::string& version, const nlohmann::json& services);
// Packs bin/svc, fills in the checksum and signs. `edit` may break the manifest.
Release make_release(const SigningKey& key, const std::string& version,
                     const nlohmann::json& services,
                     const std::function<void(nlohmann::json&)>& edit = nullptr);

pb::Command deploy_command(const Release& release, const std::string& id,
                           const std::string& deployment_id, std::int64_t health_ms = 4000);

bool eventually(const std::function<bool()>& condition, Millis timeout = Millis(10000));

}  // namespace ubos::test
