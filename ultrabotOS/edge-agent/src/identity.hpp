#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "fleet.grpc.pb.h"

namespace ubos {

namespace pb = ultrabotos::v1;

struct Identity {
  std::string key_pem;
  std::string certificate_pem;
  std::int64_t not_after = 0;
};

// The device key and certificate in <state_dir>/identity (0700, files 0600). Both are in one file, so
// that one always belongs to the other. Agents before 0.2 used device.key and device.crt.
class IdentityStore {
 public:
  explicit IdentityStore(const std::filesystem::path& state_dir);

  // Nothing when the device has to enroll (again); the reason is logged.
  [[nodiscard]] std::optional<Identity> load(const std::string& device_id) const;
  // Replaces an earlier identity in one step. The key never leaves this folder.
  void save(const std::string& key_pem, const std::string& certificate_pem,
            const std::string& ca_pem);

 private:
  std::filesystem::path dir_;
};

struct EnrollmentResult {
  bool ok = false;
  bool refused = false;  // the server said no; another token is needed
  std::string message;
};

// One attempt: sends a certificate request for a new key together with the
// one-time token over server-authenticated TLS and stores key and certificate.
// An earlier identity stays until then.
EnrollmentResult enroll(const std::string& address, const std::string& server_name,
                        const std::string& ca_pem, const std::string& token,
                        const std::string& device_id, const pb::DeviceInfo& info,
                        IdentityStore& identity);

}  // namespace ubos
