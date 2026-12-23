#include "support.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <openssl/evp.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>

#include "crypto.hpp"

namespace ubos::test {
namespace fs = std::filesystem;

TempDir::TempDir() {
  auto pattern = (fs::temp_directory_path() / "ubos-agent-XXXXXX").string();
  if (::mkdtemp(pattern.data()) == nullptr) throw std::runtime_error("mkdtemp");
  path_ = pattern;
}
TempDir::~TempDir() {
  std::error_code ignored;
  fs::remove_all(path_, ignored);
}

SigningKey::SigningKey() : key_(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519")) {
  if (key_ == nullptr) throw std::runtime_error("keygen");
}
SigningKey::~SigningKey() { EVP_PKEY_free(key_); }
std::string SigningKey::public_key() const {
  std::string raw(32, '\0');
  std::size_t size = raw.size();
  EVP_PKEY_get_raw_public_key(key_, reinterpret_cast<unsigned char*>(raw.data()), &size);
  return raw;
}
std::string SigningKey::id() const { return sha256_hex(public_key()).substr(0, 16); }
std::string SigningKey::sign(const std::string& message) const {
  std::string signature(64, '\0');
  std::size_t size = signature.size();
  EVP_MD_CTX* context = EVP_MD_CTX_new();
  EVP_DigestSignInit(context, nullptr, nullptr, nullptr, key_);
  EVP_DigestSign(context, reinterpret_cast<unsigned char*>(signature.data()), &size,
                 reinterpret_cast<const unsigned char*>(message.data()), message.size());
  EVP_MD_CTX_free(context);
  return signature;
}
void SigningKey::trust_in(const fs::path& dir) const {
  fs::create_directories(dir);
  std::ofstream(dir / (id() + ".pub")) << base64_encode(public_key()) << "\n";
}

std::string make_tar_gz(const std::vector<TarEntry>& entries) {
  std::string out(1U << 20U, '\0');
  for (const auto& entry : entries) out.resize(out.size() + entry.content.size() + 4096);
  std::size_t used = 0;
  struct archive* a = archive_write_new();
  archive_write_add_filter_gzip(a);
  // The same content must always give the same bytes.
  archive_write_set_filter_option(a, "gzip", "timestamp", nullptr);
  archive_write_set_format_pax_restricted(a);
  archive_write_open_memory(a, out.data(), out.size(), &used);
  for (const auto& entry : entries) {
    struct archive_entry* e = archive_entry_new();
    archive_entry_set_pathname(e, entry.path.c_str());
    archive_entry_set_perm(e, static_cast<mode_t>(entry.mode));
    switch (entry.type) {
      case 'd': archive_entry_set_filetype(e, AE_IFDIR); break;
      case 's':
        archive_entry_set_filetype(e, AE_IFLNK);
        archive_entry_set_symlink(e, entry.link.c_str());
        break;
      case 'h':
        archive_entry_set_filetype(e, AE_IFREG);
        archive_entry_set_hardlink(e, entry.link.c_str());
        break;
      case 'c':
        archive_entry_set_filetype(e, AE_IFCHR);
        archive_entry_set_rdevmajor(e, 1);
        archive_entry_set_rdevminor(e, 3);
        break;
      case 'p': archive_entry_set_filetype(e, AE_IFIFO); break;
      default: archive_entry_set_filetype(e, AE_IFREG); break;
    }
    archive_entry_set_size(
        e, entry.type == 'f' ? static_cast<la_int64_t>(entry.content.size()) : 0);
    if (archive_write_header(a, e) != ARCHIVE_OK) throw std::runtime_error("tar header");
    if (entry.type == 'f') archive_write_data(a, entry.content.data(), entry.content.size());
    archive_entry_free(e);
  }
  archive_write_close(a);
  archive_write_free(a);
  out.resize(used);
  return out;
}

std::string file_content(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

nlohmann::json test_service_entry(const std::string& name, const std::vector<std::string>& args,
                                  const std::vector<std::string>& deps, bool critical) {
  return {{"name", name},
          {"exec", "bin/svc"},
          {"args", args},
          {"depends_on", deps},
          {"critical", critical},
          {"health",
           {{"interval_ms", 50}, {"timeout_ms", 300}, {"failures", 3}, {"start_grace_ms", 1000}}},
          {"restart",
           {{"max_restarts", 3},
            {"window_ms", 60000},
            {"backoff_initial_ms", 20},
            {"backoff_max_ms", 100}}},
          {"limits", {{"memory_mb", 128}, {"nofile", 256}}}};
}

nlohmann::json test_manifest(const std::string& version, const nlohmann::json& services) {
  utsname system{};
  ::uname(&system);
  return {{"schema", 1},
          {"name", "ultrabot-stack"},
          {"version", version},
          {"arch", system.machine},
          {"profiles", {"ultrabot-virtual"}},
          {"min_agent_version", "0.1.0"},
          {"artifact", {{"sha256", std::string(64, '0')}, {"size", 1}}},
          {"created_at", "2026-01-01T00:00:00Z"},
          {"notes", ""},
          {"services", services}};
}

Release make_release(const SigningKey& key, const std::string& version,
                     const nlohmann::json& services,
                     const std::function<void(nlohmann::json&)>& edit) {
  Release release;
  release.version = version;
  release.artifact = make_tar_gz({{.path = "bin", .content = "", .mode = 0755, .type = 'd', .link = ""},
                                  {.path = "bin/svc",
                                   .content = file_content(UBOS_TEST_SERVICE),
                                   .mode = 0755,
                                   .link = ""},
                                  {.path = "VERSION", .content = version, .link = ""}});
  release.sha256 = sha256_hex(release.artifact);
  auto manifest = test_manifest(version, services);
  manifest["artifact"] = {{"sha256", release.sha256}, {"size", release.artifact.size()}};
  if (edit) edit(manifest);
  release.manifest = manifest.dump();
  release.signature = key.sign(release.manifest);
  release.key_id = key.id();
  return release;
}

pb::Command deploy_command(const Release& release, const std::string& id,
                           const std::string& deployment_id, std::int64_t health_ms) {
  pb::Command command;
  command.set_command_id(id);
  auto& deploy = *command.mutable_deploy();
  deploy.set_deployment_id(deployment_id);
  deploy.set_manifest(release.manifest);
  deploy.set_signature(release.signature);
  deploy.set_key_id(release.key_id);
  deploy.set_health_timeout_ms(health_ms);
  return command;
}

bool eventually(const std::function<bool()>& condition, Millis timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!condition()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(Millis(5));
  }
  return true;
}

}  // namespace ubos::test
