#include "event_outbox.hpp"

#include <gtest/gtest.h>

#include "limits.hpp"
#include "support.hpp"

namespace ubos {
namespace {

class OutboxTest : public ::testing::Test {
 protected:
  static pb::DeviceEvent event(const std::string& message) {
    pb::DeviceEvent e;
    e.set_kind("service.unhealthy");
    e.set_message(message);
    return e;
  }
  test::TempDir dir;
  std::filesystem::path file = dir.path() / "agent.db";
  Store store{file};
};

TEST_F(OutboxTest, TextFromOutsideAlwaysArrives) {
  EventOutbox outbox(store, [] {});
  auto odd = event("bad \xFF byte");
  (*odd.mutable_attrs())["reason"] = "\xC3(";
  outbox.add(odd);
  outbox.add(event(std::string(1023, 'a') + "\xE2\x82\xAC"));  // cut inside the character
  outbox.flush();
  const auto events = store.events_after(0, 10);
  ASSERT_EQ(events.size(), 2U);
  EXPECT_EQ(events[0].event.message(), "bad ? byte");
  EXPECT_EQ(events[0].event.attrs().at("reason"), "?(");
  EXPECT_EQ(events[1].event.message(), std::string(1023, 'a'));
}

TEST_F(OutboxTest, EventsWaitWhileTheStoreFails) {
  EventOutbox outbox(store, [] {});
  {
    const test::DatabaseLock lock(file);
    outbox.add(event("first"));
    outbox.add(event("second"));
    std::this_thread::sleep_for(Millis(2500));  // longer than the busy timeout
    outbox.flush();                             // must not wait for ever
    EXPECT_EQ(store.event_count(), 0U);
  }
  ASSERT_TRUE(test::eventually([&] { return store.event_count() == 2; }));
  EXPECT_EQ(store.events_after(0, 10)[0].event.message(), "first");
}

TEST_F(OutboxTest, ShutdownDoesNotWaitForABrokenStore) {
  const test::DatabaseLock lock(file);
  const auto begin = std::chrono::steady_clock::now();
  {
    EventOutbox outbox(store, [] {});
    for (int i = 0; i < 50; ++i) outbox.add(event("lost"));
  }
  EXPECT_LT(std::chrono::steady_clock::now() - begin, Millis(10000));
}

}  // namespace
}  // namespace ubos
