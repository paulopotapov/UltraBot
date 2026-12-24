#include "fake_fleet.hpp"

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <stdexcept>
#include <thread>

namespace ubos::test {
namespace {

std::string bio_text(BIO* bio) {
  char* data = nullptr;
  const auto size = BIO_get_mem_data(bio, &data);
  std::string text(data, static_cast<std::size_t>(size));
  BIO_free(bio);
  return text;
}

std::string certificate_text(X509* certificate) {
  BIO* bio = BIO_new(BIO_s_mem());
  PEM_write_bio_X509(bio, certificate);
  return bio_text(bio);
}

void add_extension(X509* certificate, X509* issuer, int nid, const char* value) {
  X509V3_CTX context;
  X509V3_set_ctx(&context, issuer, certificate, nullptr, nullptr, 0);
  X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, &context, nid, value);
  if (extension == nullptr) throw std::runtime_error("extension");
  X509_add_ext(certificate, extension, -1);
  X509_EXTENSION_free(extension);
}

X509* new_certificate(const std::string& cn, EVP_PKEY* subject_key, int lifetime_s,
                      int starts_in_s = -60) {
  static std::atomic<long> serial{1000};
  X509* certificate = X509_new();
  X509_set_version(certificate, X509_VERSION_3);
  ASN1_INTEGER_set(X509_get_serialNumber(certificate), ++serial);
  X509_gmtime_adj(X509_getm_notBefore(certificate), starts_in_s);
  X509_gmtime_adj(X509_getm_notAfter(certificate), lifetime_s);
  X509_set_pubkey(certificate, subject_key);
  X509_NAME_add_entry_by_txt(X509_get_subject_name(certificate), "CN", MBSTRING_ASC,
                             reinterpret_cast<const unsigned char*>(cn.c_str()), -1, -1, 0);
  return certificate;
}

}  // namespace

struct TestCa::Impl {
  EVP_PKEY* key = nullptr;
  X509* certificate = nullptr;
};

TestCa::TestCa(const std::string& name) : impl_(std::make_unique<Impl>()) {
  impl_->key = EVP_EC_gen("P-256");
  impl_->certificate = new_certificate(name, impl_->key, 86400);
  X509_set_issuer_name(impl_->certificate, X509_get_subject_name(impl_->certificate));
  add_extension(impl_->certificate, impl_->certificate, NID_basic_constraints, "critical,CA:TRUE");
  add_extension(impl_->certificate, impl_->certificate, NID_key_usage,
                "critical,keyCertSign,cRLSign");
  X509_sign(impl_->certificate, impl_->key, EVP_sha256());
}
TestCa::~TestCa() {
  X509_free(impl_->certificate);
  EVP_PKEY_free(impl_->key);
}
std::string TestCa::certificate_pem() const { return certificate_text(impl_->certificate); }

std::string TestCa::sign_csr(const std::string& csr_der, const std::string& expected_cn,
                             int lifetime_s, int starts_in_s) const {
  const auto* data = reinterpret_cast<const unsigned char*>(csr_der.data());
  X509_REQ* request = d2i_X509_REQ(nullptr, &data, static_cast<long>(csr_der.size()));
  if (request == nullptr) return "";
  EVP_PKEY* key = X509_REQ_get0_pubkey(request);
  char cn[128] = "";
  X509_NAME_get_text_by_NID(X509_REQ_get_subject_name(request), NID_commonName, cn, sizeof cn);
  std::string pem;
  // The proof of possession: the request is signed with the device's key.
  if (key != nullptr && X509_REQ_verify(request, key) == 1 && expected_cn == cn &&
      EVP_PKEY_get_bits(key) == 256) {
    X509* certificate = new_certificate(cn, key, lifetime_s, starts_in_s);
    X509_set_issuer_name(certificate, X509_get_subject_name(impl_->certificate));
    add_extension(certificate, impl_->certificate, NID_ext_key_usage, "clientAuth");
    X509_sign(certificate, impl_->key, EVP_sha256());
    pem = certificate_text(certificate);
    X509_free(certificate);
  }
  X509_REQ_free(request);
  return pem;
}

TestCa::Pair TestCa::issue_server(const std::string& host) const {
  EVP_PKEY* key = EVP_EC_gen("P-256");
  X509* certificate = new_certificate(host, key, 86400);
  X509_set_issuer_name(certificate, X509_get_subject_name(impl_->certificate));
  add_extension(certificate, impl_->certificate, NID_subject_alt_name, ("DNS:" + host).c_str());
  add_extension(certificate, impl_->certificate, NID_ext_key_usage, "serverAuth");
  X509_sign(certificate, impl_->key, EVP_sha256());
  Pair pair;
  pair.certificate_pem = certificate_text(certificate);
  BIO* bio = BIO_new(BIO_s_mem());
  PEM_write_bio_PKCS8PrivateKey(bio, key, nullptr, nullptr, 0, nullptr, nullptr);
  pair.key_pem = bio_text(bio);
  X509_free(certificate);
  EVP_PKEY_free(key);
  return pair;
}

FakeFleet::FakeFleet() : server_pair_(ca_.issue_server("server")) { start(); }
FakeFleet::~FakeFleet() { stop(); }

void FakeFleet::start() {
  const auto build = [&](grpc::Service* service, int& port, bool mutual) {
    grpc::SslServerCredentialsOptions tls(
        mutual ? GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY
               : GRPC_SSL_DONT_REQUEST_CLIENT_CERTIFICATE);
    tls.pem_root_certs = ca_.certificate_pem();
    tls.pem_key_cert_pairs.push_back({server_pair_.key_pem, server_pair_.certificate_pem});
    grpc::ServerBuilder builder;
    builder.AddListeningPort("127.0.0.1:" + std::to_string(port), grpc::SslServerCredentials(tls),
                             &port);
    builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_PERMIT_WITHOUT_CALLS, 1);
    builder.AddChannelArgument(GRPC_ARG_HTTP2_MIN_RECV_PING_INTERVAL_WITHOUT_DATA_MS, 1000);
    builder.RegisterService(service);
    auto server = builder.BuildAndStart();
    if (!server || port == 0) throw std::runtime_error("cannot start the fake server");
    return server;
  };
  // Each RPC service must live on its own listener.
  enroll_server_ = build(static_cast<pb::Enrollment::Service*>(this), enroll_port_, false);
  fleet_server_ = build(static_cast<pb::Fleet::Service*>(this), fleet_port_, true);
}

void FakeFleet::stop() {
  for (auto* server : {&enroll_server_, &fleet_server_}) {
    if (!*server) continue;
    (*server)->Shutdown(std::chrono::system_clock::now());
    (*server)->Wait();
    server->reset();
  }
}

void FakeFleet::add_token(const std::string& token) {
  const std::lock_guard lock(mutex_);
  tokens_.insert(token);
}
void FakeFleet::add_artifact(const Release& release) {
  const std::lock_guard lock(mutex_);
  artifacts_[release.sha256] = release.artifact;
}

grpc::Status FakeFleet::Enroll(grpc::ServerContext*, const pb::EnrollRequest* request,
                               pb::EnrollResponse* response) {
  {
    const std::lock_guard lock(mutex_);
    if (tokens_.erase(request->enrollment_token()) == 0) {
      ++refused_enrollments;
      return {grpc::StatusCode::PERMISSION_DENIED, "unknown or used token"};
    }
  }
  const auto certificate = ca_.sign_csr(request->csr_der(), request->device_id());
  if (certificate.empty()) return {grpc::StatusCode::INVALID_ARGUMENT, "bad request"};
  response->set_certificate_pem(certificate);
  response->set_ca_pem(ca_.certificate_pem());
  ++enrollments;
  admit = true;
  return grpc::Status::OK;
}

void FakeFleet::write(Stream* stream, pb::ServerMessage message) {
  const std::lock_guard lock(write_mutex_);
  message.set_sent_at_ms(wall_ms() + clock_ahead_ms);
  stream->Write(message);
}

grpc::Status FakeFleet::Connect(grpc::ServerContext* context, Stream* stream) {
  if (!admit) {
    ++refused_sessions;
    return {grpc::StatusCode::PERMISSION_DENIED, "device is revoked"};
  }
  pb::AgentMessage message;
  if (!stream->Read(&message) || !message.has_hello()) {
    return {grpc::StatusCode::FAILED_PRECONDITION, "hello expected"};
  }
  if (welcome_delay_ms > 0) {
    ++hellos_waiting;
    std::this_thread::sleep_for(Millis(welcome_delay_ms.load()));
  }
  pb::ServerMessage welcome;
  welcome.mutable_welcome()->set_heartbeat_interval_ms(200);
  welcome.mutable_welcome()->set_telemetry_interval_ms(500);
  write(stream, welcome);
  {
    const std::lock_guard lock(mutex_);
    const auto names = context->auth_context()->FindPropertyValues("x509_common_name");
    peer_cn_ = names.empty() ? "" : std::string(names[0].data(), names[0].size());
    messages_.push_back(message);
    session_ = stream;
  }
  changed_.notify_all();
  while (stream->Read(&message)) {
    {
      const std::lock_guard lock(mutex_);
      messages_.push_back(message);
    }
    changed_.notify_all();
    pb::ServerMessage answer;
    if (message.has_heartbeat()) {
      if (!answer_heartbeats) continue;
      answer.mutable_heartbeat_ack()->set_heartbeat_seq(message.seq());
    } else if (message.has_event() && acknowledge) {
      answer.mutable_event_ack()->add_event_ids(message.event().event_id());
    } else if (message.has_command_update() && acknowledge) {
      answer.mutable_command_update_ack()->set_command_id(message.command_update().command_id());
      answer.mutable_command_update_ack()->set_state(message.command_update().state());
    } else {
      continue;
    }
    write(stream, answer);
  }
  const std::lock_guard lock(mutex_);
  if (session_ == stream) session_ = nullptr;
  return grpc::Status::OK;
}

grpc::Status FakeFleet::FetchArtifact(grpc::ServerContext* context,
                                      const pb::FetchArtifactRequest* request,
                                      grpc::ServerWriter<pb::ArtifactChunk>* writer) {
  std::string data;
  {
    const std::lock_guard lock(mutex_);
    const auto it = artifacts_.find(request->sha256());
    if (it == artifacts_.end()) return {grpc::StatusCode::NOT_FOUND, "no such artifact"};
    data = it->second;
  }
  if (corrupt) data[data.size() / 2] = static_cast<char>(data[data.size() / 2] ^ 0xFF);
  if (stall) ++stalled;
  while (stall && !context->IsCancelled()) std::this_thread::sleep_for(Millis(10));
  for (auto offset = request->offset(); offset < data.size(); offset += 4096) {
    pb::ArtifactChunk chunk;
    chunk.set_offset(offset);
    chunk.set_data(data.substr(offset, 4096));
    if (!writer->Write(chunk)) break;
    if (chunk_delay_ms > 0) std::this_thread::sleep_for(Millis(chunk_delay_ms.load()));
  }
  return grpc::Status::OK;
}

bool FakeFleet::send(const pb::Command& command) {
  // Held during the write: the stream must not end in between.
  const std::lock_guard lock(mutex_);
  if (session_ == nullptr) return false;
  pb::ServerMessage message;
  *message.mutable_command() = command;
  write(session_, message);
  return true;
}

std::optional<pb::AgentMessage> FakeFleet::wait_for(
    const std::function<bool(const pb::AgentMessage&)>& match, Millis timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  std::unique_lock lock(mutex_);
  std::size_t next = 0;
  while (true) {
    for (next = std::min(next, messages_.size()); next < messages_.size(); ++next) {
      if (match(messages_[next])) return messages_[next];
    }
    if (changed_.wait_until(lock, deadline) == std::cv_status::timeout) return std::nullopt;
  }
}

std::optional<pb::DeviceEvent> FakeFleet::wait_event(const std::string& kind, Millis timeout) {
  const auto message =
      wait_for([&](const auto& m) { return m.has_event() && m.event().kind() == kind; }, timeout);
  if (!message) return std::nullopt;
  return message->event();
}

std::optional<pb::CommandUpdate> FakeFleet::wait_result(const std::string& command_id,
                                                        Millis timeout) {
  const auto message = wait_for(
      [&](const auto& m) {
        return m.has_command_update() && m.command_update().command_id() == command_id &&
               m.command_update().state() != pb::COMMAND_ACCEPTED;
      },
      timeout);
  if (!message) return std::nullopt;
  return message->command_update();
}

bool FakeFleet::wait_phase(const std::string& deployment_id, pb::DeploymentPhase phase,
                           Millis timeout) {
  return wait_for(
             [&](const auto& m) {
               return m.has_deployment_update() &&
                      m.deployment_update().deployment_id() == deployment_id &&
                      m.deployment_update().phase() == phase;
             },
             timeout)
      .has_value();
}

int FakeFleet::count(const std::function<bool(const pb::AgentMessage&)>& match) {
  const std::lock_guard lock(mutex_);
  return static_cast<int>(std::count_if(messages_.begin(), messages_.end(), match));
}

void FakeFleet::forget_messages() {
  const std::lock_guard lock(mutex_);
  messages_.clear();
}

bool FakeFleet::wait_session(Millis timeout) {
  return eventually(
      [&] {
        const std::lock_guard lock(mutex_);
        return session_ != nullptr;
      },
      timeout);
}

std::string FakeFleet::last_peer_cn() {
  const std::lock_guard lock(mutex_);
  return peer_cn_;
}

}  // namespace ubos::test
