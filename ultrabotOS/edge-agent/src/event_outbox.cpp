#include "event_outbox.hpp"

#include "crypto.hpp"
#include "json_log.hpp"
#include "ubos/text.hpp"

namespace ubos {

EventOutbox::EventOutbox(Store& store, std::function<void()> on_stored)
    : store_(store), on_stored_(std::move(on_stored)), thread_([this] { run(); }) {}

EventOutbox::~EventOutbox() {
  {
    const std::lock_guard lock(mutex_);
    quit_ = true;
  }
  wake_.notify_all();
  thread_.join();
}

void EventOutbox::add(pb::DeviceEvent event) {
  event.set_event_id(random_uuid());
  if (event.at_ms() == 0) event.set_at_ms(wall_ms());
  event.set_message(clean_text(event.message(), 1024));
  for (auto& entry : *event.mutable_attrs()) entry.second = clean_text(entry.second);
  log::write(event.severity() == "info" ? log::Level::kInfo : log::Level::kWarn, "event",
             event.kind(),
             {{"service", event.service()},
              {"experiment_id", event.experiment_id()},
              {"detail", event.message()},
              {"attrs", std::map<std::string, std::string>(event.attrs().begin(),
                                                           event.attrs().end())}});
  {
    const std::lock_guard lock(mutex_);
    if (queue_.size() >= kMaxQueued) {
      log::error("event", "event queue is full, event lost", {{"kind", event.kind()}});
      return;
    }
    queue_.push_back(std::move(event));
  }
  wake_.notify_all();
}

void EventOutbox::add(const SupervisorEvent& source) {
  pb::DeviceEvent event;
  event.set_kind(source.kind);
  event.set_severity(source.severity);
  event.set_service(source.service);
  event.set_experiment_id(source.experiment_id);
  event.set_message(source.message);
  event.set_at_ms(source.at_ms);
  for (const auto& [key, value] : source.attrs) (*event.mutable_attrs())[key] = value;
  add(std::move(event));
}

void EventOutbox::flush() {
  std::unique_lock lock(mutex_);
  idle_.wait(lock, [&] { return queue_.empty() || failing_; });
}

void EventOutbox::run() {
  std::unique_lock lock(mutex_);
  while (true) {
    wake_.wait(lock, [&] { return quit_ || !queue_.empty(); });
    if (queue_.empty()) return;
    // Stays queued until it is stored.
    const auto event = queue_.front();
    const bool failed_before = failing_;
    lock.unlock();
    std::string problem;
    try {
      store_.add_event(event);
      on_stored_();
    } catch (const StoreError& error) {
      problem = error.what();
      if (!failed_before) {
        log::error("event", "events cannot be stored, trying again",
                   {{"kind", event.kind()}, {"error", problem}});
      }
    }
    lock.lock();
    failing_ = !problem.empty();
    if (!failing_) queue_.pop_front();
    if (failing_ || queue_.empty()) idle_.notify_all();
    if (!failing_) continue;
    if (quit_) {
      log::error("event", "events lost at shutdown", {{"count", queue_.size()}});
      return;
    }
    wake_.wait_for(lock, kRetry, [&] { return quit_; });
  }
}

}  // namespace ubos
