#include "archive.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <fstream>

#include "support.hpp"

namespace ubos {
namespace {

namespace fs = std::filesystem;
using test::TarEntry;

class ArchiveTest : public ::testing::Test {
 protected:
  void extract(const std::string& bytes, ArchiveLimits limits = {.max_unpacked_bytes = 1U << 20U}) {
    fs::remove_all(out);
    fs::create_directories(out);
    std::ofstream(file, std::ios::binary) << bytes;
    extract_archive(file, out, limits);
  }
  void rejects(const std::vector<TarEntry>& entries, const std::string& reason) {
    try {
      extract(test::make_tar_gz(entries));
      FAIL() << "accepted, expected: " << reason;
    } catch (const ArchiveError& error) {
      EXPECT_NE(std::string(error.what()).find(reason), std::string::npos) << error.what();
    }
    // Nothing may appear next to the destination.
    for (const auto& entry : fs::directory_iterator(dir.path())) {
      EXPECT_TRUE(entry.path() == out || entry.path() == file) << entry.path();
    }
  }
  test::TempDir dir;
  fs::path out = dir.path() / "out";
  fs::path file = dir.path() / "a.tar.gz";
};

TarEntry plain(std::string path, std::string content = "x", int mode = 0644) {
  return {.path = std::move(path), .content = std::move(content), .mode = mode, .link = ""};
}
TarEntry special(std::string path, char type, std::string link = "") {
  return {.path = std::move(path), .content = "", .type = type, .link = std::move(link)};
}

TEST_F(ArchiveTest, KeepsTheReservedSpaceFree) {
  const auto bytes = test::make_tar_gz({plain("a", std::string(1000, 'x'))});
  try {
    extract(bytes, {.max_unpacked_bytes = 1U << 20U, .keep_free_bytes = 1ULL << 60U});
    FAIL() << "unpacked into the reserve";
  } catch (const std::system_error& error) {
    EXPECT_EQ(error.code(), std::errc::no_space_on_device);
  }
  EXPECT_TRUE(fs::is_empty(out));
}

TEST_F(ArchiveTest, ExtractsAndSanitizesModes) {
  extract(test::make_tar_gz({special("./", 'd'), special("bin/", 'd'), plain("./bin/a", "one", 04777),
                             plain("deep/er/b", "two", 0600)}));
  EXPECT_EQ(test::file_content(out / "bin/a"), "one");
  EXPECT_EQ(test::file_content(out / "deep/er/b"), "two");
  struct stat info {};
  ::stat((out / "bin/a").c_str(), &info);
  EXPECT_EQ(info.st_mode & 07777U, 0755U);  // no setuid, not writable by others
  ::stat((out / "deep/er/b").c_str(), &info);
  EXPECT_EQ(info.st_mode & 07777U, 0644U);
  ::stat((out / "deep/er").c_str(), &info);
  EXPECT_EQ(info.st_mode & 07777U, 0755U);
}

TEST_F(ArchiveTest, RejectsPathTricks) {
  rejects({plain("../evil")}, "unsafe");
  rejects({plain("a/../../evil")}, "unsafe");
  rejects({plain("/etc/evil")}, "unsafe");
  rejects({plain("a//b")}, "unsafe");
  rejects({plain("..")}, "unsafe");
  rejects({plain(".ubos/manifest.json")}, "reserved");
  rejects({plain("./.ubos/key_id")}, "reserved");
}

TEST_F(ArchiveTest, RejectsEverythingButFilesAndFolders) {
  rejects({special("link", 's', "/etc/passwd")}, "not a plain");
  rejects({special("d", 's', "/tmp"), plain("d/evil")}, "not a plain");
  rejects({plain("a"), special("b", 'h', "a")}, "not a plain");
  rejects({special("null", 'c')}, "not a plain");
  rejects({special("pipe", 'p')}, "not a plain");
}

TEST_F(ArchiveTest, RejectsDuplicatesAndConflicts) {
  rejects({plain("a", "1"), plain("a", "2")}, "duplicate");
  rejects({plain("a"), plain("a/b")}, "both a file and a folder");
  rejects({plain("a"), special("a", 'd')}, "both a file and a folder");
}

TEST_F(ArchiveTest, EnforcesLimits) {
  EXPECT_THROW(extract(test::make_tar_gz({plain("a", std::string(600, 'x')),
                                          plain("b", std::string(600, 'x'))}),
                       {.max_unpacked_bytes = 1000}),
               ArchiveError);
  // Highly compressible content must be stopped by its unpacked size.
  EXPECT_THROW(extract(test::make_tar_gz({plain("zeros", std::string(5U << 20U, '\0'))})),
               ArchiveError);
  std::vector<TarEntry> many;
  for (int i = 0; i < 20; ++i) many.push_back(plain("f" + std::to_string(i)));
  EXPECT_THROW(extract(test::make_tar_gz(many), {.max_unpacked_bytes = 1000, .max_entries = 10}),
               ArchiveError);
}

TEST_F(ArchiveTest, RejectsDamagedInput) {
  const auto good = test::make_tar_gz({plain("a", std::string(5000, 'q'))});
  EXPECT_THROW(extract(""), ArchiveError);
  EXPECT_THROW(extract("this is not an archive at all, just some text"), ArchiveError);
  EXPECT_THROW(extract(good.substr(0, good.size() / 2)), ArchiveError);
  // libarchive does not check gzip's own checksum. Changed content is caught by
  // the signed SHA-256 before extraction, see the deployment tests.
}

}  // namespace
}  // namespace ubos
