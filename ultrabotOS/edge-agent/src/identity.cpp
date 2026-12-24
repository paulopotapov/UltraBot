#include "identity.hpp"

#include <grpcpp/grpcpp.h>

#include <algorithm>
#include <ctime>

#include "crypto.hpp"
#include "fsutil.hpp"
#include "json_log.hpp"

namespace ubos {
namespace {
constexpr std::size_t kMaxPem = 65536;
}

IdentityStore::IdentityStore(const std::filesystem::path& state_dir)
    : dir_(state_dir / "identity") {
  ensure_directory(dir_, 0700);
}

std::optional<Identity> IdentityStore::load(const std::string& device_id) const {
  const auto file = dir_ / "device.pem";
  std::optional<std::string> key;
  std::optional<std::string> certificate;
  if (const auto both = try_read_file(file, kMaxPem)) {
    const auto at = std::min(both->find("-----BEGIN CERTIFICATE-----"), both->size());
    key = both->substr(0, at);
    certificate = both->substr(at);
  } else if (std::filesystem::exists(file)) {
    throw std::runtime_error("the device identity exists but cannot be read: " + file.string());
  } else {
    key = try_read_file(dir_ / "device.key", kMaxPem);
    certificate = try_read_file(dir_ / "device.crt", kMaxPem);
  }
  if (!key || !certificate) return std::nullopt;
  try {
    const auto info = check_certificate(*certificate, *key, "");
    if (info.common_name != device_id) {
      throw std::runtime_error("the certificate belongs to " + info.common_name);
    }
    if (info.not_after <= std::time(nullptr)) throw std::runtime_error("the certificate expired");
    return Identity{std::move(*key), std::move(*certificate), info.not_after};
  } catch (const std::runtime_error& error) {
    log::warn("identity", "stored identity is not usable, enrollment is needed",
              {{"error", error.what()}});
    return std::nullopt;
  }
}

void IdentityStore::save(const std::string& key_pem, const std::string& certificate_pem,
                         const std::string& ca_pem) {
  write_file_atomic(dir_ / "ca.crt", ca_pem, 0600);
  write_file_atomic(dir_ / "device.pem",
                    key_pem + (key_pem.ends_with('\n') ? "" : "\n") + certificate_pem, 0600);
  std::error_code ignored;
  for (const char* old : {"device.key", "device.crt"}) std::filesystem::remove(dir_ / old, ignored);
}

EnrollmentResult enroll(const std::string& address, const std::string& server_name,
                        const std::string& ca_pem, const std::string& token,
                        const std::string& device_id, const pb::DeviceInfo& info,
                        IdentityStore& identity) {
  const auto key = generate_device_key_pem();
  pb::EnrollRequest request;
  request.set_device_id(device_id);
  request.set_enrollment_token(token);
  request.set_csr_der(make_csr_der(key, device_id));
  *request.mutable_info() = info;

  grpc::SslCredentialsOptions tls;
  tls.pem_root_certs = ca_pem;
  grpc::ChannelArguments args;
  args.SetSslTargetNameOverride(server_name);
  args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
  const auto channel = grpc::CreateCustomChannel(address, grpc::SslCredentials(tls), args);
  const auto stub = pb::Enrollment::NewStub(channel);
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(10));
  pb::EnrollResponse response;
  const auto status = stub->Enroll(&context, request, &response);
  if (!status.ok()) {
    const auto code = status.error_code();
    const bool refused = code == grpc::StatusCode::PERMISSION_DENIED ||
                         code == grpc::StatusCode::UNAUTHENTICATED ||
                         code == grpc::StatusCode::INVALID_ARGUMENT ||
                         code == grpc::StatusCode::ALREADY_EXISTS ||
                         code == grpc::StatusCode::NOT_FOUND ||
                         code == grpc::StatusCode::FAILED_PRECONDITION;
    return {false, refused, status.error_message()};
  }
  try {
    const auto issued = check_certificate(response.certificate_pem(), key, response.ca_pem());
    if (issued.common_name != device_id) throw std::runtime_error("certificate for another device");
  } catch (const std::runtime_error& error) {
    return {false, true, std::string("the server issued an unusable certificate: ") + error.what()};
  }
  identity.save(key, response.certificate_pem(), response.ca_pem());
  return {true, false, "enrolled"};
}

}  // namespace ubos
