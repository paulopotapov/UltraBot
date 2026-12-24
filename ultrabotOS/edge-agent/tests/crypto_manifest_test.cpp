#include <gtest/gtest.h>
#include <sys/stat.h>

#include <fstream>

#include "config.hpp"
#include "crypto.hpp"
#include "manifest.hpp"
#include "support.hpp"

namespace ubos {
namespace {

using nlohmann::json;
using test::SigningKey;
using test::TempDir;
using test::test_manifest;
using test::test_service_entry;

TEST(Crypto, KnownSha256) {
  EXPECT_EQ(sha256_hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(Crypto, Base64IsStrict) {
  EXPECT_EQ(base64_decode("aGk="), "hi");
  EXPECT_EQ(base64_decode(" aGk=\n"), "hi");
  EXPECT_EQ(base64_decode(base64_encode(std::string("\0\xff\x01", 3))), std::string("\0\xff\x01", 3));
  for (const auto* bad : {"", "a", "aGk", "aG k", "=aGk", "a===", "aGk-", "aG=k"}) {
    EXPECT_FALSE(base64_decode(bad).has_value()) << bad;
  }
}

// RFC 8032, section 7.1, test 2.
TEST(Crypto, Ed25519KnownVector) {
  const auto unhex = [](std::string_view hex) {
    std::string out;
    for (std::size_t i = 0; i < hex.size(); i += 2) {
      out += static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16));
    }
    return out;
  };
  const auto key = unhex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
  const auto signature = unhex(
      "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
      "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
  EXPECT_TRUE(ed25519_verify(key, "\x72", signature));
  EXPECT_FALSE(ed25519_verify(key, "\x73", signature));
  EXPECT_FALSE(ed25519_verify(key, "\x72", signature.substr(1)));
  EXPECT_FALSE(ed25519_verify("", "\x72", signature));
}

TEST(Crypto, UuidForm) {
  const auto id = random_uuid();
  ASSERT_EQ(id.size(), 36U);
  EXPECT_EQ(id[8], '-');
  EXPECT_EQ(id[13], '-');
  EXPECT_EQ(id[14], '4');
  EXPECT_EQ(id[18], '-');
  EXPECT_EQ(id[23], '-');
  EXPECT_NE(id, random_uuid());
}

TEST(Crypto, DeviceKeyAndRequest) {
  const auto key = generate_device_key_pem();
  EXPECT_NE(key.find("BEGIN PRIVATE KEY"), std::string::npos);
  EXPECT_GT(make_csr_der(key, "ubot-001").size(), 100U);
  EXPECT_THROW(make_csr_der("nonsense", "ubot-001"), std::runtime_error);
  EXPECT_THROW(check_certificate("nonsense", key, ""), std::runtime_error);
}

TEST(Trust, AcceptsOnlyKnownKeysAndExactBytes) {
  const TempDir dir;
  const SigningKey good;
  const SigningKey other;
  good.trust_in(dir.path());
  const TrustStore trust(dir.path());
  std::string error;
  const std::string message = R"({"a":1})";
  EXPECT_TRUE(trust.verify(good.id(), message, good.sign(message), error)) << error;
  EXPECT_FALSE(trust.verify(good.id(), message + " ", good.sign(message), error));
  EXPECT_FALSE(trust.verify(good.id(), message, other.sign(message), error));
  EXPECT_FALSE(trust.verify(other.id(), message, other.sign(message), error));
  EXPECT_NE(error.find("not trusted"), std::string::npos);
  EXPECT_FALSE(trust.verify("../" + good.id().substr(3), message, good.sign(message), error));
  EXPECT_FALSE(trust.verify("", message, good.sign(message), error));
}

TEST(Trust, RejectsKeyFileUnderAnotherName) {
  const TempDir dir;
  const SigningKey good;
  const SigningKey attacker;
  // The attacker's key placed under the id of a trusted key.
  std::ofstream(dir.path() / (good.id() + ".pub")) << base64_encode(attacker.public_key());
  std::string error;
  EXPECT_FALSE(TrustStore(dir.path()).verify(good.id(), "m", attacker.sign("m"), error));
  EXPECT_NE(error.find("damaged"), std::string::npos);
}

TEST(Version, StrictParsing) {
  EXPECT_EQ(parse_version("1.20.3"), (SemVer{1, 20, 3}));
  EXPECT_LT(*parse_version("1.9.0"), *parse_version("1.10.0"));
  for (const auto* bad : {"", "1", "1.2", "1.2.3.4", "01.2.3", "1.2.3-rc1", "v1.2.3", "1..3", "1.2.",
                          " 1.2.3", "1.2.-3", "9999999999.0.0", "../1.0"}) {
    EXPECT_FALSE(parse_version(bad).has_value()) << bad;
  }
}

TEST(Paths, OnlyPlainRelativePaths) {
  for (const auto* good : {"a", "bin/x", "a/b/c.txt", "..a/b", "a..b"}) {
    EXPECT_TRUE(safe_relative_path(good)) << good;
  }
  for (const auto* bad : {"", "/", "/a", "..", "../a", "a/..", "a/../b", "a//b", "./a", "a/", "a\\b",
                          "a\nb"}) {
    EXPECT_FALSE(safe_relative_path(bad)) << bad;
  }
}

json valid() {
  return test_manifest("1.0.0", json::array({test_service_entry("nav-core", {}, {"sensor-sim"}),
                                             test_service_entry("sensor-sim")}));
}

TEST(ManifestTest, ParsesTheContractExample) {
  const std::string text =
      R"({"schema":1,"name":"ultrabot-stack","version":"1.0.0","arch":"x86_64",)"
      R"("profiles":["ultrabot-virtual"],"min_agent_version":"0.1.0",)"
      R"("artifact":{"sha256":")" +
      std::string(64, 'a') +
      R"(","size":123},"created_at":"2026-01-01T00:00:00Z","notes":"",)"
      R"("services":[{"name":"sensor-sim","exec":"bin/sensor-sim","args":[],"depends_on":[],"critical":true,)"
      R"("health":{"interval_ms":500,"timeout_ms":1000,"failures":3,"start_grace_ms":5000},)"
      R"("restart":{"max_restarts":5,"window_ms":60000,"backoff_initial_ms":250,"backoff_max_ms":8000},)"
      R"("limits":{"memory_mb":128,"nofile":256}}]})";
  const auto manifest = parse_manifest(text);
  EXPECT_EQ(manifest.version, "1.0.0");
  EXPECT_EQ(manifest.artifact_size, 123U);
  ASSERT_EQ(manifest.services.size(), 1U);
  const auto& service = manifest.services[0];
  EXPECT_EQ(service.exec, "bin/sensor-sim");
  EXPECT_TRUE(service.critical);
  EXPECT_EQ(service.policy.health_interval, Millis(500));
  EXPECT_EQ(service.policy.max_restarts, 5);
  EXPECT_EQ(service.policy.backoff_max, Millis(8000));
  EXPECT_EQ(service.memory_limit_bytes, 128ULL << 20U);
  EXPECT_EQ(service.max_open_files, 256U);
}

TEST(ManifestTest, OrdersServices) {
  const auto manifest = parse_manifest(valid().dump());
  EXPECT_EQ(manifest.services[0].name, "sensor-sim");
  EXPECT_EQ(manifest.services[1].name, "nav-core");
}

TEST(ManifestTest, RejectsBadContent) {
  const std::vector<std::pair<const char*, std::function<void(json&)>>> cases{
      {"schema", [](json& m) { m["schema"] = 2; }},
      {"no schema", [](json& m) { m.erase("schema"); }},
      {"version", [](json& m) { m["version"] = "1.0"; }},
      {"version path", [](json& m) { m["version"] = "../../etc"; }},
      {"version type", [](json& m) { m["version"] = 1; }},
      {"name", [](json& m) { m["name"] = "Bad Name"; }},
      {"sha", [](json& m) { m["artifact"]["sha256"] = "abc"; }},
      {"sha case", [](json& m) { m["artifact"]["sha256"] = std::string(64, 'A'); }},
      {"size zero", [](json& m) { m["artifact"]["size"] = 0; }},
      {"size negative", [](json& m) { m["artifact"]["size"] = -5; }},
      {"size huge", [](json& m) { m["artifact"]["size"] = kMaxArtifactBytes + 1; }},
      {"size wraps", [](json& m) { m["artifact"]["size"] = 18446744073709551615ULL; }},
      {"size float", [](json& m) { m["artifact"]["size"] = 1.5; }},
      {"no services", [](json& m) { m["services"] = json::array(); }},
      {"exec escape", [](json& m) { m["services"][0]["exec"] = "../../bin/sh"; }},
      {"exec absolute", [](json& m) { m["services"][0]["exec"] = "/bin/sh"; }},
      {"service name", [](json& m) { m["services"][0]["name"] = "a/b"; }},
      {"duplicate", [](json& m) { m["services"][0]["name"] = "sensor-sim"; }},
      {"cycle", [](json& m) { m["services"][1]["depends_on"] = {"nav-core"}; }},
      {"unknown dep", [](json& m) { m["services"][1]["depends_on"] = {"ghost"}; }},
      {"critical", [](json& m) { m["services"][0]["critical"] = "yes"; }},
      {"interval", [](json& m) { m["services"][0]["health"]["interval_ms"] = 0; }},
      {"health type", [](json& m) { m["services"][0]["health"] = 5; }},
      {"backoff", [](json& m) { m["services"][0]["restart"]["backoff_initial_ms"] = 9000; }},
      {"arg nul", [](json& m) { m["services"][0]["args"] = {std::string("a\0b", 3)}; }},
      {"nofile", [](json& m) { m["services"][0]["limits"]["nofile"] = 3; }}};
  for (const auto& [name, edit] : cases) {
    auto manifest = valid();
    edit(manifest);
    EXPECT_THROW(parse_manifest(manifest.dump()), ManifestError) << name;
  }
  EXPECT_THROW(parse_manifest("not json"), ManifestError);
  EXPECT_THROW(parse_manifest("[]"), ManifestError);
  EXPECT_THROW(parse_manifest(std::string(300000, ' ')), ManifestError);
}

// fleet-server/internal/release/release_test.go uses the same cases.
TEST(ManifestTest, SharedLimits) {
  std::ifstream file(UBOS_TEST_MANIFEST_LIMITS);
  const auto shared = json::parse(file);
  EXPECT_NO_THROW(parse_manifest(shared.at("base").dump()));
  EXPECT_GE(shared.at("cases").size(), 50U);
  for (const auto& entry : shared.at("cases")) {
    auto changed = shared.at("base");
    const json::json_pointer at(entry.at("at").get<std::string>());
    ASSERT_TRUE(changed.contains(at)) << at.to_string();
    if (entry.contains("remove")) {
      changed.at(at.parent_pointer()).erase(at.back());
    } else {
      changed.at(at) = entry.at("value");
    }
    bool accepted = true;
    try {
      parse_manifest(changed.dump());
    } catch (const ManifestError&) {
      accepted = false;
    }
    EXPECT_EQ(accepted, entry.at("robot").get<bool>()) << entry.dump().substr(0, 200);
  }
}

TEST(ManifestTest, Compatibility) {
  const auto manifest = parse_manifest(valid().dump());
  EXPECT_EQ(incompatibility(manifest, manifest.arch, "ultrabot-virtual", "0.1.0"), "");
  EXPECT_NE(incompatibility(manifest, "riscv64", "ultrabot-virtual", "0.1.0"), "");
  EXPECT_NE(incompatibility(manifest, manifest.arch, "other", "0.1.0"), "");
  EXPECT_NE(incompatibility(manifest, manifest.arch, "ultrabot-virtual", "0.0.9"), "");
  EXPECT_EQ(incompatibility(manifest, manifest.arch, "ultrabot-virtual", "0.10.0"), "");
}

json config_json() {
  return {{"device_id", "ubot-001"},
          {"profile", "ultrabot-virtual"},
          {"virtual", true},
          {"enroll_addr", "server:7443"},
          {"fleet_addr", "server:7444"},
          {"server_name", "server"},
          {"ca_file", "/etc/ultrabotos/ca.crt"},
          {"enrollment_token_file", "/etc/ultrabotos/enrollment-token"},
          {"service_user", "ubos-svc"},
          {"log_level", "info"}};
}

TEST(ConfigTest, ParsesAndRejects) {
  const auto config = parse_config(config_json().dump());
  EXPECT_EQ(config.device_id, "ubot-001");
  EXPECT_TRUE(config.is_virtual);
  EXPECT_EQ(config.state_dir, "/var/lib/ultrabotos");
  const std::vector<std::function<void(json&)>> cases{
      [](json& c) { c.erase("virtual"); },       [](json& c) { c["virtual"] = "true"; },
      [](json& c) { c["device_id"] = "A"; },     [](json& c) { c["device_id"] = "-abc"; },
      [](json& c) { c.erase("fleet_addr"); },    [](json& c) { c["server_name"] = ""; },
      [](json& c) { c["state_dir"] = "state"; }, [](json& c) { c["profile"] = 3; }};
  for (const auto& edit : cases) {
    auto broken = config_json();
    edit(broken);
    EXPECT_THROW(parse_config(broken.dump()), std::runtime_error) << broken.dump();
  }
  EXPECT_THROW(parse_config("{"), std::runtime_error);
}

}  // namespace
}  // namespace ubos
