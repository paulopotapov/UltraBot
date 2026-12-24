#include "session.hpp"

#include <algorithm>
#include <ctime>
#include <random>
#include <thread>

#include "json_log.hpp"

namespace ubos {
namespace {

Millis full_jitter(Millis ceiling) {
  thread_local std::mt19937_64 engine{std::random_device{}()};
  return Millis(std::uniform_int_distribution<Millis::rep>(0, ceiling.count())(engine));
}

// Time since boot including suspension, unaffected by changes of the clock.
std::int64_t boot_ms() {
  timespec now{};
  ::clock_gettime(CLOCK_BOOTTIME, &now);
  return std::int64_t{now.tv_sec} * 1000 + now.tv_nsec / 1000000;
}

bool permanent(grpc::StatusCode code) {
  switch (code) {
    case grpc::StatusCode::NOT_FOUND:
    case grpc::StatusCode::PERMISSION_DENIED:
    case grpc::StatusCode::UNAUTHENTICATED:
    case grpc::StatusCode::INVALID_ARGUMENT:
    case grpc::StatusCode::FAILED_PRECONDITION:
    case grpc::StatusCode::OUT_OF_RANGE:
    case grpc::StatusCode::UNIMPLEMENTED: return true;
    default: return false;
  }
}

std::shared_ptr<grpc::Channel> open_channel(const SessionOptions& options,
                                            const Identity& identity) {
  grpc::SslCredentialsOptions tls;
  tls.pem_root_certs = options.ca_pem;
  tls.pem_private_key = identity.key_pem;
  tls.pem_cert_chain = identity.certificate_pem;
  grpc::ChannelArguments args;
  args.SetSslTargetNameOverride(options.server_name);
  args.SetInt(GRPC_ARG_KEEPALIVE_TIME_MS, 2000);
  args.SetInt(GRPC_ARG_KEEPALIVE_TIMEOUT_MS, 2000);
  args.SetInt(GRPC_ARG_KEEPALIVE_PERMIT_WITHOUT_CALLS, 1);
  args.SetInt(GRPC_ARG_HTTP2_MAX_PINGS_WITHOUT_DATA, 0);
  // Backoff is ours alone: no shared connection state between attempts.
  args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
  return grpc::CreateCustomChannel(options.address, grpc::SslCredentials(tls), args);
}

}  // namespace

Session::Session(SessionOptions options, Store& store, Callbacks callbacks)
    : options_(std::move(options)), store_(store), callbacks_(std::move(callbacks)) {}

void Session::stop() {
  {
    const std::lock_guard lock(mutex_);
    stopping_ = true;
    for (auto* context : cancellable_) context->TryCancel();
  }
  wake_.notify_all();
}

bool Session::sleep(Millis duration) {
  std::unique_lock lock(mutex_);
  return !wake_.wait_for(lock, duration, [&] { return stopping_; });
}

Session::End Session::run(const Identity& identity) {
  int failures = 0;
  while (identity.not_after > std::time(nullptr)) {
    {
      const std::lock_guard lock(mutex_);
      if (stopping_) return End::kStopped;
    }
    ++attempts_;
    std::string problem;
    bool refused = false;
    const bool had_session = connect_once(identity, problem, refused);
    if (had_session) {
      failures = 0;
      attempts_ = 0;
      lost_at_ = std::chrono::steady_clock::now();
    }
    const auto ceiling =
        std::min(options_.backoff_max, options_.backoff_initial * (1 << std::min(failures, 10)));
    ++failures;
    const auto delay = full_jitter(ceiling);
    {
      const std::lock_guard lock(mutex_);
      if (stopping_) return End::kStopped;
    }
    if (refused) {
      log::warn("session", "refused by the server", {{"reason", problem}});
      return End::kRefused;
    }
    log::warn("session", had_session ? "connection lost" : "connection failed",
              {{"reason", problem}, {"retry_ms", delay.count()}, {"failures", failures}});
    if (!sleep(delay)) return End::kStopped;
  }
  log::warn("session", "the device certificate has expired");
  return End::kExpired;
}

bool Session::connect_once(const Identity& identity, std::string& problem, bool& refused) {
  const auto channel = open_channel(options_, identity);
  const auto deadline = std::chrono::steady_clock::now() + options_.connect_timeout;
  while (!channel->WaitForConnected(std::chrono::system_clock::now() + Millis(100))) {
    const bool failed = channel->GetState(false) == GRPC_CHANNEL_TRANSIENT_FAILURE;
    const std::lock_guard lock(mutex_);
    if (stopping_ || failed || std::chrono::steady_clock::now() >= deadline) {
      problem = failed ? "server not reachable or TLS handshake refused" : "connect timed out";
      return false;
    }
  }
  const std::shared_ptr<pb::Fleet::Stub> stub = pb::Fleet::NewStub(channel);
  grpc::ClientContext context;
  {
    const std::lock_guard lock(mutex_);
    if (stopping_) return false;
    cancellable_.insert(&context);
    broken_ = false;
    welcomed_ = false;
    outbox_dirty_ = true;
    transient_.clear();
    telemetry_.reset();
    heartbeats_.clear();
    rtt_us_ = 0;
    unreported_rtt_us_ = 0;
    server_ahead_ms_.reset();
    event_cursor_ = 0;
    events_in_flight_.clear();
    results_in_flight_.clear();
    last_received_ = std::chrono::steady_clock::now();
  }
  const auto stream = stub->Connect(&context);
  std::thread writer;
  bool established = false;
  bool closed = true;  // by the server or the network, which then says why
  try {
    pb::AgentMessage hello;
    *hello.mutable_hello() = callbacks_.hello();
    pb::ServerMessage message;
    if (write(*stream, hello)) {
      writer = std::thread([&] { write_loop(*stream, context); });
      while (stream->Read(&message)) {
        {
          const std::lock_guard lock(mutex_);
          last_received_ = std::chrono::steady_clock::now();
        }
        if (established) {
          handle(message);
          continue;
        }
        if (!message.has_welcome()) {
          problem = "the server did not start with a welcome";
          closed = false;
          break;
        }
        begin_session(stub, message);
        established = true;
      }
    }
  } catch (const std::exception& error) {
    // From a callback, for example a storage error. It ends this connection,
    // not the agent.
    problem = error.what();
    closed = false;
  }
  {
    const std::lock_guard lock(mutex_);
    broken_ = true;
    welcomed_ = false;
    stub_.reset();
  }
  wake_.notify_all();
  if (!closed) context.TryCancel();  // would hide the reason otherwise
  if (writer.joinable()) writer.join();
  const auto status = stream->Finish();
  {
    const std::lock_guard lock(mutex_);
    cancellable_.erase(&context);
  }
  refused = status.error_code() == grpc::StatusCode::PERMISSION_DENIED;
  if (problem.empty()) {
    problem = status.ok() ? "the server closed the stream" : status.error_message();
  }
  return established;
}

void Session::begin_session(const std::shared_ptr<pb::Fleet::Stub>& stub,
                            const pb::ServerMessage& message) {
  const auto& welcome = message.welcome();
  {
    const std::lock_guard lock(mutex_);
    welcomed_ = true;
    stub_ = stub;
    if (message.sent_at_ms() > 0) server_ahead_ms_ = message.sent_at_ms() - boot_ms();
    if (welcome.heartbeat_interval_ms() > 0) {
      heartbeat_interval_ =
          Millis(std::clamp<std::int64_t>(welcome.heartbeat_interval_ms(), 100, 60000));
    }
  }
  wake_.notify_all();
  log::info("session", "connected", {{"attempts", attempts_}});
  callbacks_.welcome(welcome);
  if (lost_at_) {
    callbacks_.reconnected(
        std::chrono::duration_cast<Millis>(std::chrono::steady_clock::now() - *lost_at_),
        attempts_);
    lost_at_.reset();
  }
  if (const auto update = callbacks_.active_deployment()) send_deployment_update(*update);
}

bool Session::write(Stream& stream, pb::AgentMessage& message) {
  {
    const std::lock_guard lock(mutex_);
    message.set_seq(next_seq_++);
    if (message.has_heartbeat()) {
      heartbeats_[message.seq()] = std::chrono::steady_clock::now();
      while (heartbeats_.size() > 32) heartbeats_.erase(heartbeats_.begin());
    }
  }
  message.set_sent_at_ms(wall_ms());
  return stream.Write(message);
}

void Session::write_loop(Stream& stream, grpc::ClientContext& context) {
  const auto welcome_deadline = std::chrono::steady_clock::now() + options_.connect_timeout;
  auto next_heartbeat = std::chrono::steady_clock::now();
  auto next_outbox_check = next_heartbeat;
  bool ok = true;
  std::unique_lock lock(mutex_);
  while (!broken_ && !stopping_) {
    const auto now = std::chrono::steady_clock::now();
    if ((!welcomed_ && now >= welcome_deadline) || now - last_received_ >= options_.silence_limit) {
      log::warn("session", "the server does not answer, closing the connection");
      break;
    }
    if (!welcomed_) {
      wake_.wait_for(lock, Millis(100));
      continue;
    }
    std::deque<pb::AgentMessage> batch;
    if (now >= next_heartbeat) {
      pb::AgentMessage message;
      message.mutable_heartbeat()->set_last_rtt_us(std::exchange(unreported_rtt_us_, 0));
      batch.push_back(std::move(message));
      // No catching up after a stall: the next one is due a full interval later.
      next_heartbeat = now + heartbeat_interval_;
    }
    while (!transient_.empty()) {
      batch.push_back(std::move(transient_.front()));
      transient_.pop_front();
    }
    if (telemetry_) {
      pb::AgentMessage message;
      *message.mutable_telemetry() = std::move(*telemetry_);
      telemetry_.reset();
      batch.push_back(std::move(message));
    }
    const bool outbox = std::exchange(outbox_dirty_, false) || now >= next_outbox_check;
    if (batch.empty() && !outbox) {
      wake_.wait_until(lock, std::min(next_heartbeat, next_outbox_check));
      continue;
    }
    lock.unlock();
    ok = std::all_of(batch.begin(), batch.end(),
                     [&](auto& message) { return write(stream, message); });
    if (ok && outbox) {
      ok = write_outbox(stream);
      next_outbox_check = std::chrono::steady_clock::now() + Millis(1000);
    }
    lock.lock();
    if (!ok) break;
  }
  const bool closed = broken_ || !ok;
  lock.unlock();
  // Ends the blocking Read of the other thread. It returns by itself when the
  // stream has ended.
  if (!closed) context.TryCancel();
}

bool Session::write_outbox(Stream& stream) {
  const auto now = std::chrono::steady_clock::now();
  try {
    for (const auto& result : store_.unacknowledged_results(50)) {
      {
        const std::lock_guard lock(mutex_);
        auto& sent = results_in_flight_[result.command_id()];
        if (sent != TimePoint{} && now - sent < options_.resend_after) continue;
        sent = now;
      }
      pb::AgentMessage message;
      *message.mutable_command_update() = result;
      if (!write(stream, message)) return false;
    }
    std::int64_t cursor = 0;
    std::size_t room = 0;
    {
      const std::lock_guard lock(mutex_);
      const bool overdue = std::any_of(
          events_in_flight_.begin(), events_in_flight_.end(),
          [&](const auto& entry) { return now - entry.second >= options_.resend_after; });
      if (overdue) {
        events_in_flight_.clear();
        event_cursor_ = 0;
      }
      cursor = event_cursor_;
      room = kEventWindow - std::min(kEventWindow, events_in_flight_.size());
    }
    if (room == 0) return true;
    for (const auto& stored : store_.events_after(cursor, room)) {
      {
        const std::lock_guard lock(mutex_);
        events_in_flight_[stored.event.event_id()] = now;
        event_cursor_ = stored.sequence;
      }
      pb::AgentMessage message;
      *message.mutable_event() = stored.event;
      if (!write(stream, message)) return false;
    }
  } catch (const StoreError& error) {
    log::error("session", "cannot read the outbox", {{"error", error.what()}});
  }
  return true;
}

void Session::handle(const pb::ServerMessage& message) {
  try {
    switch (message.body_case()) {
      case pb::ServerMessage::kHeartbeatAck: {
        const std::lock_guard lock(mutex_);
        const auto sent = heartbeats_.find(message.heartbeat_ack().heartbeat_seq());
        if (sent == heartbeats_.end()) return;
        rtt_us_ = std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - sent->second)
                      .count();
        unreported_rtt_us_ = rtt_us_;
        // A quick answer tells the server's time well; a delayed one does not.
        if (rtt_us_ < 1000000 && message.sent_at_ms() > 0) {
          server_ahead_ms_ = message.sent_at_ms() - boot_ms();
        }
        heartbeats_.erase(heartbeats_.begin(), std::next(sent));
        return;
      }
      case pb::ServerMessage::kCommand: callbacks_.command(message.command()); return;
      case pb::ServerMessage::kCommandUpdateAck: {
        const auto& ack = message.command_update_ack();
        // The acknowledgement of ACCEPTED says nothing about the result.
        if (ack.state() == pb::COMMAND_ACCEPTED ||
            ack.state() == pb::COMMAND_STATE_UNSPECIFIED) {
          return;
        }
        store_.acknowledge_command(ack.command_id());
        const std::lock_guard lock(mutex_);
        results_in_flight_.erase(ack.command_id());
        return;
      }
      case pb::ServerMessage::kEventAck: {
        const auto& ids = message.event_ack().event_ids();
        store_.acknowledge_events({ids.begin(), ids.end()});
        {
          const std::lock_guard lock(mutex_);
          for (const auto& id : ids) events_in_flight_.erase(id);
          outbox_dirty_ = true;  // room for more
        }
        wake_.notify_all();
        return;
      }
      default: return;
    }
  } catch (const StoreError& error) {
    log::error("session", "cannot store a server message", {{"error", error.what()}});
  }
}

void Session::queue_transient(pb::AgentMessage message) {
  {
    const std::lock_guard lock(mutex_);
    // Without a stream the next Hello carries the state. Between Hello and
    // Welcome it does not: what happens then is kept until the Welcome.
    if (broken_) return;
    if (transient_.size() >= kMaxTransient) transient_.pop_front();
    transient_.push_back(std::move(message));
  }
  wake_.notify_all();
}

void Session::send_command_update(const pb::CommandUpdate& update) {
  pb::AgentMessage message;
  *message.mutable_command_update() = update;
  queue_transient(std::move(message));
}

void Session::send_deployment_update(const pb::DeploymentUpdate& update) {
  pb::AgentMessage message;
  *message.mutable_deployment_update() = update;
  queue_transient(std::move(message));
}

void Session::send_inventory(pb::Inventory inventory) {
  pb::AgentMessage message;
  *message.mutable_inventory() = std::move(inventory);
  queue_transient(std::move(message));
}

void Session::offer_telemetry(pb::Telemetry telemetry) {
  {
    const std::lock_guard lock(mutex_);
    if (!welcomed_) return;
    telemetry_ = std::move(telemetry);
  }
  wake_.notify_all();
}

void Session::outbox_changed() {
  {
    const std::lock_guard lock(mutex_);
    outbox_dirty_ = true;
  }
  wake_.notify_all();
}

bool Session::connected() const {
  const std::lock_guard lock(mutex_);
  return welcomed_;
}

std::int64_t Session::last_rtt_us() const {
  const std::lock_guard lock(mutex_);
  return welcomed_ ? rtt_us_ : 0;
}

std::int64_t Session::server_now_ms() const {
  const std::lock_guard lock(mutex_);
  return server_ahead_ms_ ? boot_ms() + *server_ahead_ms_ : wall_ms();
}

bool Session::drain(Millis timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (connected()) {
    if (store_.event_count() == 0 && store_.unacknowledged_results(1).empty()) return true;
    if (std::chrono::steady_clock::now() >= deadline || !sleep(Millis(20))) return false;
  }
  return false;
}

FetchResult Session::fetch(const std::string& sha256, std::uint64_t offset,
                           const std::string& deployment_id, const std::stop_token& stop,
                           const std::function<bool(std::uint64_t, std::string_view)>& sink) {
  grpc::ClientContext context;
  std::shared_ptr<pb::Fleet::Stub> stub;
  {
    const std::lock_guard lock(mutex_);
    if (stopping_ || !stub_) return {FetchResult::Status::kRetry, "not connected"};
    stub = stub_;
    cancellable_.insert(&context);
  }
  struct Unregister {
    Session& session;
    grpc::ClientContext& context;
    ~Unregister() {
      const std::lock_guard lock(session.mutex_);
      session.cancellable_.erase(&context);
    }
  } const unregister{*this, context};
  const std::stop_callback cancel(stop, [&] { context.TryCancel(); });

  // Bounds a stalled transfer; the caller resumes at the reached offset.
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(120));
  pb::FetchArtifactRequest request;
  request.set_sha256(sha256);
  request.set_offset(offset);
  request.set_deployment_id(deployment_id);
  const auto reader = stub->FetchArtifact(&context, request);
  pb::ArtifactChunk chunk;
  while (reader->Read(&chunk)) {
    if (!sink(chunk.offset(), chunk.data())) {
      context.TryCancel();
      while (reader->Read(&chunk)) {
      }
      break;
    }
  }
  const auto status = reader->Finish();
  if (status.ok()) return {FetchResult::Status::kOk, "the server ended the transfer"};
  return {permanent(status.error_code()) ? FetchResult::Status::kPermanent
                                         : FetchResult::Status::kRetry,
          status.error_message()};
}

}  // namespace ubos
