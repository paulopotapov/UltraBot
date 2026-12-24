#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct evp_md_ctx_st;

namespace ubos {

class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;
  void update(std::string_view data);
  std::string hex();  // ends the computation

 private:
  evp_md_ctx_st* context_;
};

std::string sha256_hex(std::string_view data);
std::string sha256_file_hex(const std::filesystem::path& path);

// Strict: standard alphabet with padding; surrounding whitespace is allowed.
std::optional<std::string> base64_decode(std::string_view text);
std::string base64_encode(std::string_view data);

bool ed25519_verify(std::string_view raw_public_key, std::string_view message,
                    std::string_view signature);

std::string random_uuid();

// Device identity: ECDSA P-256.
std::string generate_device_key_pem();
std::string make_csr_der(const std::string& key_pem, const std::string& common_name);

struct CertificateInfo {
  std::string common_name;
  std::int64_t not_after = 0;  // Unix seconds
};
// Checks that the certificate belongs to the key and, when `ca_pem` is not
// empty, that the CA issued it. The dates are not checked: a device clock can be
// wrong, and the server judges them by its own. Throws std::runtime_error with the reason.
CertificateInfo check_certificate(const std::string& certificate_pem, const std::string& key_pem,
                                  const std::string& ca_pem);

// Release signing keys: <dir>/<key_id>.pub, base64 of the raw Ed25519 key.
class TrustStore {
 public:
  explicit TrustStore(std::filesystem::path dir);
  // Reads the folder on every call so that a rotated key takes effect at once.
  // False when verification fails for any reason; `error` says why.
  bool verify(const std::string& key_id, std::string_view message, std::string_view signature,
              std::string& error) const;

 private:
  std::filesystem::path dir_;
};

}  // namespace ubos
