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

// The device key and certificate in <state_dir>/identity (0700, files 0600).
class IdentityStore {
 public:
  explicit IdentityStore(const std::filesystem::path& state_dir);

  // Nothing when the device has to enroll (again); the reason is logged.
  [[nodiscard]] std::optional<Identity> load(const std::string& device_id) const;
  // Creates the key on first use. It never leaves this folder.
  std::string key();
  void save_certificate(const std::string& certificate_pem, const std::string& ca_pem);

 private:
  std::filesystem::path dir_;
};

struct EnrollmentResult {
  bool ok = false;
  bool refused = false;  // the server said no; another token is needed
  std::string message;
};

// One attempt: sends a certificate request for the local key together with the
// one-time token over server-authenticated TLS and stores the certificate.
EnrollmentResult enroll(const std::string& address, const std::string& server_name,
                        const std::string& ca_pem, const std::string& token,
                        const std::string& device_id, const pb::DeviceInfo& info,
                        IdentityStore& identity);

}  // namespace ubos
