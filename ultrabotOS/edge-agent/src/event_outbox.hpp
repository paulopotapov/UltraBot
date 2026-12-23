#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#include "fleet.pb.h"
#include "store.hpp"
#include "ubos/supervisor.hpp"

namespace ubos {

// Takes events from any thread without blocking it on disk writes and stores
// them, in order, in the durable outbox. The in-memory queue is bounded; what
// does not fit is counted and logged.
class EventOutbox {
 public:
  EventOutbox(Store& store, std::function<void()> on_stored);
  ~EventOutbox();  // stores everything still queued
  EventOutbox(const EventOutbox&) = delete;
  EventOutbox& operator=(const EventOutbox&) = delete;

  // Fills in the event id and, when missing, the time.
  void add(pb::DeviceEvent event);
  void add(const SupervisorEvent& event);
  // Waits until everything added so far is stored.
  void flush();

 private:
  void run();

  static constexpr std::size_t kMaxQueued = 2048;
  Store& store_;
  std::function<void()> on_stored_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::condition_variable idle_;
  std::deque<pb::DeviceEvent> queue_;
  bool writing_ = false;
  bool quit_ = false;
  std::thread thread_;
};

}  // namespace ubos
