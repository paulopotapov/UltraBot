#include "release_store.hpp"

#include <fcntl.h>
#include <stdio.h>  // renameat2
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <system_error>

#include "fsutil.hpp"

namespace ubos {
namespace fs = std::filesystem;
namespace {
constexpr std::size_t kMaxManifestBytes = 1U << 18U;
}

ReleaseStore::ReleaseStore(fs::path state_dir)
    : root_(std::move(state_dir)), releases_(root_ / "releases"), staging_(root_ / "staging") {
  ensure_directory(releases_, 0755);
  ensure_directory(staging_, 0700);
}

fs::path ReleaseStore::release_dir(const std::string& version) const {
  if (!parse_version(version)) throw std::invalid_argument("invalid version");
  return releases_ / version;
}

std::string ReleaseStore::linked(const char* name) const {
  std::error_code error;
  const auto target = fs::read_symlink(root_ / name, error);
  if (error) return "";
  auto version = target.filename().string();
  if (target.parent_path() != "releases" || !parse_version(version) ||
      !fs::is_directory(releases_ / version, error)) {
    return "";
  }
  return version;
}

std::vector<std::string> ReleaseStore::installed() const {
  std::vector<std::string> versions;
  std::error_code error;
  for (fs::directory_iterator it(releases_, error), end; !error && it != end;
       it.increment(error)) {
    if (parse_version(it->path().filename().string())) {
      versions.push_back(it->path().filename().string());
    }
  }
  std::sort(versions.begin(), versions.end(), [](const auto& a, const auto& b) {
    return *parse_version(a) < *parse_version(b);
  });
  return versions;
}

std::optional<SignedManifest> ReleaseStore::stored_manifest(const std::string& version) const {
  const auto dir = release_dir(version) / ".ubos";
  auto manifest = try_read_file(dir / "manifest.json", kMaxManifestBytes);
  auto signature = try_read_file(dir / "manifest.sig", 1024);
  auto key_id = try_read_file(dir / "key_id", 64);
  if (!manifest || !signature || !key_id) return std::nullopt;
  return SignedManifest{std::move(*manifest), std::move(*signature), std::move(*key_id)};
}

Manifest ReleaseStore::load(const std::string& version, const TrustStore& trust) const {
  const auto stored = stored_manifest(version);
  if (!stored) throw std::runtime_error("release " + version + " is incomplete");
  std::string error;
  if (!trust.verify(stored->key_id, stored->manifest, stored->signature, error)) {
    throw std::runtime_error("release " + version + ": " + error);
  }
  auto manifest = parse_manifest(stored->manifest);
  if (manifest.version != version) {
    throw std::runtime_error("release folder " + version + " holds version " + manifest.version);
  }
  return manifest;
}

void ReleaseStore::install(const fs::path& tree, const std::string& version,
                           const SignedManifest& manifest) {
  ensure_directory(tree / ".ubos", 0755);
  write_file_atomic(tree / ".ubos/manifest.json", manifest.manifest, 0644);
  write_file_atomic(tree / ".ubos/manifest.sig", manifest.signature, 0644);
  write_file_atomic(tree / ".ubos/key_id", manifest.key_id, 0644);
  fsync_tree(tree);
  const auto target = release_dir(version);
  if (::rename(tree.c_str(), target.c_str()) != 0) {
    if (errno != ENOTEMPTY && errno != EEXIST) {
      throw std::system_error(errno, std::generic_category(), "install " + version);
    }
    if (::renameat2(AT_FDCWD, tree.c_str(), AT_FDCWD, target.c_str(), RENAME_EXCHANGE) != 0) {
      throw std::system_error(errno, std::generic_category(), "replace " + version);
    }
    fs::remove_all(tree);
  }
  fsync_path(releases_);
}

void ReleaseStore::point(const char* name, const std::string& version) {
  if (!version.empty() && linked(name) == version) {
    // Nothing to write, so this also works on a disk that refuses writes.
    fsync_path(root_);
    return;
  }
  if (version.empty()) {
    if (::unlink((root_ / name).c_str()) != 0 && errno != ENOENT) {
      throw std::system_error(errno, std::generic_category(), std::string("remove ") + name);
    }
    fsync_path(root_);
    return;
  }
  if (!fs::is_directory(release_dir(version))) {
    throw std::runtime_error("release " + version + " is not installed");
  }
  switch_symlink(root_ / name, fs::path("releases") / version);
}

std::vector<std::string> ReleaseStore::prune(const std::set<std::string>& keep) {
  std::vector<std::string> removed;
  const auto active = current();
  const auto fallback = previous();
  for (const auto& version : installed()) {
    if (version == active || version == fallback || keep.contains(version)) continue;
    // Rename first: a release folder is either complete or not there.
    const auto trash = staging_ / ("trash-" + version);
    std::error_code ignored;
    fs::remove_all(trash, ignored);
    fs::rename(releases_ / version, trash);
    fs::remove_all(trash);
    removed.push_back(version);
  }
  if (!removed.empty()) fsync_path(releases_);
  return removed;
}

void ReleaseStore::clean_staging(const std::string& keep) {
  std::vector<fs::path> victims;
  for (const auto& entry : fs::directory_iterator(staging_)) {
    if (keep.empty() || entry.path().filename() != keep) victims.push_back(entry.path());
  }
  for (const auto& victim : victims) fs::remove_all(victim);
}

}  // namespace ubos
