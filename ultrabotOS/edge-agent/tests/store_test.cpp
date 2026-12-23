#include "store.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <fstream>
#include <set>

#include "limits.hpp"
#include "support.hpp"

namespace ubos {
namespace {

pb::DeviceEvent event(const std::string& id, const std::string& severity = "info") {
  pb::DeviceEvent e;
  e.set_event_id(id);
  e.set_severity(severity);
  e.set_kind("service.exited");
  return e;
}
pb::Command command(const std::string& id, std::int64_t expires = 0) {
  pb::Command c;
  c.set_command_id(id);
  c.set_expires_at_ms(expires);
  c.mutable_get_logs()->set_service("svc");
  return c;
}
pb::CommandUpdate update(const std::string& id, pb::CommandState state,
                         const std::string& message = "") {
  pb::CommandUpdate u;
  u.set_command_id(id);
  u.set_state(state);
  u.set_message(message);
  return u;
}

class StoreTest : public ::testing::Test {
 protected:
  test::TempDir dir;
  std::filesystem::path file = dir.path() / "agent.db";
};

TEST_F(StoreTest, CommandIdIsRecordedOnce) {
  Store store(file);
  EXPECT_TRUE(store.insert_command(command("c1"), update("c1", pb::COMMAND_ACCEPTED)));
  EXPECT_FALSE(store.insert_command(command("c1"), update("c1", pb::COMMAND_REJECTED)));
  EXPECT_FALSE(store.command("c1")->finished());
  EXPECT_FALSE(store.command("c2").has_value());
  EXPECT_TRUE(store.unacknowledged_results(10).empty());
  store.finish_command(update("c1", pb::COMMAND_SUCCEEDED, "done"));
  EXPECT_EQ(store.command("c1")->result.message(), "done");
  ASSERT_EQ(store.unacknowledged_results(10).size(), 1U);
  store.acknowledge_command("c1");
  EXPECT_TRUE(store.unacknowledged_results(10).empty());
  store.send_result_again("c1");
  EXPECT_EQ(store.unacknowledged_results(10).size(), 1U);
}

TEST_F(StoreTest, SurvivesReopen) {
  {
    Store store(file);
    store.insert_command(command("c1"), update("c1", pb::COMMAND_ACCEPTED));
    store.add_event(event("e1"));
    store.set("k", "v");
    Operation op;
    op.op_id = "c1";
    op.deployment_id = "d1";
    op.phase = pb::DEPLOY_SWITCHING;
    op.from_version = "1.0.0";
    op.version = "1.1.0";
    op.prev_version = "0.9.0";
    store.save_operation(op);
  }
  Store store(file);
  EXPECT_FALSE(store.recreated());
  EXPECT_EQ(store.unfinished_commands().size(), 1U);
  EXPECT_EQ(store.event_count(), 1U);
  EXPECT_EQ(store.get("k"), "v");
  const auto unfinished = store.unfinished_operations();
  ASSERT_EQ(unfinished.size(), 1U);
  const auto& op = unfinished[0];
  EXPECT_EQ(op.phase, pb::DEPLOY_SWITCHING);
  EXPECT_EQ(op.from_version, "1.0.0");
  EXPECT_EQ(op.prev_version, "0.9.0");
  struct stat info {};
  ::stat(file.c_str(), &info);
  EXPECT_EQ(info.st_mode & 0777U, 0600U);
}

TEST_F(StoreTest, EventsKeepOrderUntilAcknowledged) {
  Store store(file);
  for (int i = 0; i < 10; ++i) store.add_event(event("e" + std::to_string(i)));
  store.add_event(event("e3"));  // same id: ignored
  auto events = store.events_after(0, 4);
  ASSERT_EQ(events.size(), 4U);
  EXPECT_EQ(events[3].event.event_id(), "e3");
  events = store.events_after(events[3].sequence, 100);
  ASSERT_EQ(events.size(), 6U);
  EXPECT_EQ(events[0].event.event_id(), "e4");
  store.acknowledge_events({"e0", "e9", "unknown"});
  EXPECT_EQ(store.event_count(), 8U);
}

TEST_F(StoreTest, OutboxIsBoundedAndKeepsImportantEvents) {
  Store store(file, {.max_events = 10});
  store.add_event(event("crit", "critical"));
  for (int i = 0; i < 30; ++i) store.add_event(event("i" + std::to_string(i)));
  store.add_event(event("warn", "warning"));
  EXPECT_EQ(store.event_count(), 10U);
  EXPECT_EQ(store.dropped_events(), 22);
  const auto events = store.events_after(0, 100);
  EXPECT_EQ(events.front().event.event_id(), "crit");
  EXPECT_EQ(events.back().event.event_id(), "warn");
  EXPECT_EQ(events[1].event.event_id(), "i22");
}

TEST_F(StoreTest, OnlySafeCommandsAreForgotten) {
  Store store(file, {.max_commands = 1});
  const auto long_ago = wall_ms() - 7200000;
  const auto finish = [&](const std::string& id, std::int64_t expires, bool acknowledged) {
    store.insert_command(command(id, expires), update(id, pb::COMMAND_ACCEPTED));
    store.finish_command(update(id, pb::COMMAND_SUCCEEDED));
    if (acknowledged) store.acknowledge_command(id);
  };
  finish("old", long_ago, true);
  finish("unacknowledged", long_ago, false);
  finish("valid", wall_ms() + 60000, true);
  finish("no-expiry", 0, true);
  finish("last", wall_ms() + 60000, true);
  EXPECT_FALSE(store.command("old").has_value());
  EXPECT_TRUE(store.command("unacknowledged").has_value());
  EXPECT_TRUE(store.command("valid").has_value());
  EXPECT_TRUE(store.command("no-expiry").has_value());
}

TEST_F(StoreTest, DamagedDatabaseIsReplaced) {
  { Store store(file); }
  std::filesystem::remove(file.string() + "-wal");
  std::ofstream(file, std::ios::binary | std::ios::trunc) << std::string(8192, 'x');
  Store store(file);
  EXPECT_TRUE(store.recreated());
  store.add_event(event("e1"));
  EXPECT_EQ(store.event_count(), 1U);
  int kept = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir.path())) {
    if (entry.path().string().find(".damaged-") != std::string::npos) ++kept;
  }
  EXPECT_EQ(kept, 1);
}

TEST_F(StoreTest, DamagedDatabaseIsMovedAsideWithItsWal) {
  std::ofstream(file) << std::string(8192, 'x');
  std::ofstream(file.string() + "-wal") << "commits";
  Store store(file);
  EXPECT_TRUE(store.recreated());
  bool kept = false;
  for (const auto& entry : std::filesystem::directory_iterator(dir.path())) {
    const auto name = entry.path().filename().string();
    if (name.starts_with("agent.db.damaged-") && name.ends_with("-wal")) {
      kept = test::file_content(entry.path()) == "commits";
    }
  }
  EXPECT_TRUE(kept);
}

// Problems that say nothing about the content of the file.
TEST_F(StoreTest, StorageErrorsDoNotReplaceTheDatabase) {
  const auto files = [&] {
    std::set<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path())) {
      names.insert(entry.path().filename().string());
    }
    return names;
  };
  { Store(file).insert_command(command("c1"), update("c1", pb::COMMAND_ACCEPTED)); }
  {
    const test::FileSizeLimit full_disk(0);
    EXPECT_THROW(Store store(file), StoreError);
  }
  {
    const test::DatabaseLock lock(file, true);
    EXPECT_THROW(Store store(file), StoreError);
  }
  for (const auto& name : files()) EXPECT_EQ(name.find("damaged"), std::string::npos) << name;
  Store store(file);
  EXPECT_FALSE(store.recreated());
  EXPECT_TRUE(store.command("c1").has_value());
}

TEST_F(StoreTest, OpeningAnIntactDatabaseDoesNotWrite) {
  Store first(file);
  first.insert_command(command("c1"), update("c1", pb::COMMAND_ACCEPTED));
  const test::DatabaseLock no_writes(file);
  Store store(file);
  EXPECT_FALSE(store.recreated());
  EXPECT_TRUE(store.command("c1").has_value());
}

TEST_F(StoreTest, UnreadableEntriesDoNotBlockTheOthers) {
  Store store(file);
  for (int i = 0; i < 64; ++i) {
    auto bad = event("bad" + std::to_string(i));
    bad.set_message("\xFF");
    store.add_event(bad);
    const auto id = "c" + std::to_string(i);
    store.insert_command(command(id), update(id, pb::COMMAND_ACCEPTED));
    store.finish_command(update(id, pb::COMMAND_FAILED, "\xFF"));
  }
  store.add_event(event("good"));
  store.insert_command(command("good"), update("good", pb::COMMAND_ACCEPTED));
  store.finish_command(update("good", pb::COMMAND_SUCCEEDED));
  const auto events = store.events_after(0, 64);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].event.event_id(), "good");
  EXPECT_EQ(store.event_count(), 1U);
  EXPECT_EQ(store.dropped_events(), 64);
  const auto results = store.unacknowledged_results(50);
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results[0].command_id(), "good");
}

TEST_F(StoreTest, FinishedDeploymentsAreOldestFirst) {
  Store store(file);
  for (int i = 0; i < 5; ++i) {
    Operation op;
    op.op_id = "op" + std::to_string(i);
    op.deployment_id = "d" + std::to_string(i);
    op.phase = pb::DEPLOY_SUCCEEDED;
    store.save_operation(op);
  }
  const auto updates = store.finished_deployments(3);
  ASSERT_EQ(updates.size(), 3U);
  EXPECT_EQ(updates[0].deployment_id(), "d2");
  EXPECT_EQ(updates[2].deployment_id(), "d4");
}

}  // namespace
}  // namespace ubos
