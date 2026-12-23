#include "store.hpp"

#include <sqlite3.h>
#include <sys/stat.h>

#include <system_error>

#include "json_log.hpp"
#include "ubos/clock.hpp"

namespace ubos {
namespace fs = std::filesystem;

pb::DeploymentUpdate Operation::update() const {
  pb::DeploymentUpdate update;
  update.set_deployment_id(deployment_id);
  update.set_phase(phase);
  update.set_version(version);
  update.set_message(message);
  update.set_at_ms(updated_ms);
  return update;
}

class Store::Statement {
 public:
  Statement(sqlite3* db, const char* sql) : db_(db) {
    if (sqlite3_prepare_v2(db, sql, -1, &statement_, nullptr) != SQLITE_OK) fail();
  }
  ~Statement() { sqlite3_finalize(statement_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  Statement& text(int index, const std::string& value) {
    check(sqlite3_bind_text64(statement_, index, value.data(), value.size(), copy(), SQLITE_UTF8));
    return *this;
  }
  Statement& blob(int index, const std::string& value) {
    check(sqlite3_bind_blob64(statement_, index, value.data(), value.size(), copy()));
    return *this;
  }
  Statement& integer(int index, std::int64_t value) {
    check(sqlite3_bind_int64(statement_, index, value));
    return *this;
  }
  // True when a row is available.
  bool step() {
    const int status = sqlite3_step(statement_);
    if (status == SQLITE_ROW) return true;
    if (status != SQLITE_DONE) fail();
    return false;
  }
  [[nodiscard]] std::string bytes(int column) const {
    const auto* data = static_cast<const char*>(sqlite3_column_blob(statement_, column));
    const auto size = static_cast<std::size_t>(sqlite3_column_bytes(statement_, column));
    return data == nullptr ? std::string() : std::string(data, size);
  }
  [[nodiscard]] std::int64_t integer(int column) const {
    return sqlite3_column_int64(statement_, column);
  }

 private:
  static sqlite3_destructor_type copy() {
    // SQLITE_TRANSIENT is a C-style cast of -1.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return reinterpret_cast<sqlite3_destructor_type>(static_cast<std::intptr_t>(-1));
  }
  void check(int status) const {
    if (status != SQLITE_OK) fail();
  }
  [[noreturn]] void fail() const { throw StoreError(sqlite3_errmsg(db_)); }

  sqlite3* db_;
  sqlite3_stmt* statement_ = nullptr;
};

namespace {

constexpr const char* kSchema = R"sql(
CREATE TABLE IF NOT EXISTS commands(
  id TEXT PRIMARY KEY, command BLOB NOT NULL, result BLOB NOT NULL,
  finished INTEGER NOT NULL, acknowledged INTEGER NOT NULL,
  expires_ms INTEGER NOT NULL, received_ms INTEGER NOT NULL) STRICT;
CREATE INDEX IF NOT EXISTS commands_open ON commands(finished, acknowledged);
CREATE TABLE IF NOT EXISTS events(
  sequence INTEGER PRIMARY KEY AUTOINCREMENT, id TEXT NOT NULL UNIQUE,
  info INTEGER NOT NULL, event BLOB NOT NULL) STRICT;
CREATE TABLE IF NOT EXISTS operations(
  sequence INTEGER PRIMARY KEY AUTOINCREMENT, op_id TEXT NOT NULL UNIQUE,
  deployment_id TEXT NOT NULL, rollback INTEGER NOT NULL, phase INTEGER NOT NULL,
  terminal INTEGER NOT NULL, version TEXT NOT NULL, from_version TEXT NOT NULL,
  prev_version TEXT NOT NULL, message TEXT NOT NULL, updated_ms INTEGER NOT NULL) STRICT;
CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL) STRICT;
PRAGMA user_version=1;
)sql";

}  // namespace

Store::Store(const fs::path& file, StoreLimits limits) : limits_(limits) {
  try {
    open(file);
  } catch (const StoreError& error) {
    close();
    if (!fs::exists(file)) throw;
    // A device that cannot read its own database must still come back online.
    const std::string aside = file.string() + ".damaged-" + std::to_string(wall_ms());
    log::error("store", "database is damaged, starting with an empty one",
               {{"error", error.what()}, {"moved_to", aside}});
    fs::rename(file, aside);
    std::error_code ignored;
    fs::remove(file.string() + "-wal", ignored);
    fs::remove(file.string() + "-shm", ignored);
    recreated_ = true;
    open(file);
  }
}

Store::~Store() { close(); }

void Store::close() {
  sqlite3_close_v2(db_);
  db_ = nullptr;
}

void Store::open(const fs::path& file) {
  if (sqlite3_open_v2(file.c_str(), &db_,
                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW,
                      nullptr) != SQLITE_OK) {
    throw StoreError(db_ == nullptr ? "out of memory" : sqlite3_errmsg(db_));
  }
  ::chmod(file.c_str(), 0600);
  sqlite3_busy_timeout(db_, 2000);
  execute("PRAGMA journal_mode=WAL");
  // FULL: a recorded command id must survive a power cut, or the command could
  // be executed twice.
  execute("PRAGMA synchronous=FULL");
  execute("PRAGMA journal_size_limit=4194304");
  {
    Statement check(db_, "PRAGMA quick_check(1)");
    if (!check.step() || check.bytes(0) != "ok") throw StoreError("integrity check failed");
  }
  {
    Statement version(db_, "PRAGMA user_version");
    if (version.step() && version.integer(0) > 1) {
      throw std::runtime_error("agent.db was written by a newer agent");
    }
  }
  execute(kSchema);
}

void Store::execute(const char* sql) {
  if (sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
    throw StoreError(sqlite3_errmsg(db_));
  }
}

bool Store::insert_command(const pb::Command& command, const pb::CommandUpdate& state) {
  const std::lock_guard lock(mutex_);
  Statement insert(db_,
                   "INSERT INTO commands VALUES(?1,?2,?3,?4,0,?5,?6) ON CONFLICT(id) DO NOTHING");
  insert.text(1, command.command_id())
      .blob(2, command.SerializeAsString())
      .blob(3, state.SerializeAsString())
      .integer(4, state.state() == pb::COMMAND_ACCEPTED ? 0 : 1)
      .integer(5, command.expires_at_ms())
      .integer(6, wall_ms())
      .step();
  const bool inserted = sqlite3_changes(db_) == 1;
  if (inserted) {
    // Only commands that are acknowledged and long expired are forgotten: the
    // server cannot make the agent run those again.
    Statement prune(db_,
                    "DELETE FROM commands WHERE finished=1 AND acknowledged=1 AND expires_ms>0 AND "
                    "expires_ms<?1 AND id NOT IN (SELECT id FROM commands ORDER BY received_ms "
                    "DESC LIMIT ?2)");
    prune.integer(1, wall_ms() - 3600000)
        .integer(2, static_cast<std::int64_t>(limits_.max_commands))
        .step();
  }
  return inserted;
}

std::optional<CommandRecord> Store::command(const std::string& id) {
  const std::lock_guard lock(mutex_);
  Statement query(db_, "SELECT command,result FROM commands WHERE id=?1");
  query.text(1, id);
  if (!query.step()) return std::nullopt;
  CommandRecord record;
  if (!record.command.ParseFromString(query.bytes(0)) ||
      !record.result.ParseFromString(query.bytes(1))) {
    throw StoreError("stored command is not readable");
  }
  return record;
}

void Store::finish_command(const pb::CommandUpdate& result) {
  const std::lock_guard lock(mutex_);
  Statement(db_, "UPDATE commands SET result=?2,finished=1,acknowledged=0 WHERE id=?1")
      .text(1, result.command_id())
      .blob(2, result.SerializeAsString())
      .step();
}

std::vector<CommandRecord> Store::unfinished_commands() {
  const std::lock_guard lock(mutex_);
  Statement query(db_, "SELECT command,result FROM commands WHERE finished=0 ORDER BY rowid");
  std::vector<CommandRecord> records;
  while (query.step()) {
    CommandRecord record;
    if (record.command.ParseFromString(query.bytes(0)) &&
        record.result.ParseFromString(query.bytes(1))) {
      records.push_back(std::move(record));
    }
  }
  return records;
}

std::vector<pb::CommandUpdate> Store::unacknowledged_results(std::size_t limit) {
  const std::lock_guard lock(mutex_);
  Statement query(db_,
                  "SELECT result FROM commands WHERE finished=1 AND acknowledged=0 "
                  "ORDER BY rowid LIMIT ?1");
  query.integer(1, static_cast<std::int64_t>(limit));
  std::vector<pb::CommandUpdate> results;
  while (query.step()) {
    pb::CommandUpdate update;
    if (update.ParseFromString(query.bytes(0))) results.push_back(std::move(update));
  }
  return results;
}

void Store::acknowledge_command(const std::string& id) {
  const std::lock_guard lock(mutex_);
  Statement(db_, "UPDATE commands SET acknowledged=1 WHERE id=?1 AND finished=1").text(1, id).step();
}

void Store::send_result_again(const std::string& id) {
  const std::lock_guard lock(mutex_);
  Statement(db_, "UPDATE commands SET acknowledged=0 WHERE id=?1 AND finished=1").text(1, id).step();
}

void Store::add_event(const pb::DeviceEvent& event) {
  const std::lock_guard lock(mutex_);
  Statement(db_, "INSERT OR IGNORE INTO events(id,info,event) VALUES(?1,?2,?3)")
      .text(1, event.event_id())
      .integer(2, event.severity() == "info" ? 1 : 0)
      .blob(3, event.SerializeAsString())
      .step();
  Statement count(db_, "SELECT count(*) FROM events");
  count.step();
  const auto excess = count.integer(0) - static_cast<std::int64_t>(limits_.max_events);
  if (excess <= 0) return;
  // Routine events go first, then the oldest of the rest.
  Statement(db_,
            "DELETE FROM events WHERE sequence IN "
            "(SELECT sequence FROM events ORDER BY info DESC, sequence LIMIT ?1)")
      .integer(1, excess)
      .step();
  const auto dropped = get_locked("dropped_events");
  set_locked("dropped_events",
             std::to_string((dropped ? std::stoll(*dropped) : 0) + excess));
}

std::vector<StoredEvent> Store::events_after(std::int64_t sequence, std::size_t limit) {
  const std::lock_guard lock(mutex_);
  Statement query(db_,
                  "SELECT sequence,event FROM events WHERE sequence>?1 ORDER BY sequence LIMIT ?2");
  query.integer(1, sequence).integer(2, static_cast<std::int64_t>(limit));
  std::vector<StoredEvent> events;
  while (query.step()) {
    StoredEvent stored;
    stored.sequence = query.integer(0);
    if (stored.event.ParseFromString(query.bytes(1))) events.push_back(std::move(stored));
  }
  return events;
}

void Store::acknowledge_events(const std::vector<std::string>& ids) {
  const std::lock_guard lock(mutex_);
  execute("BEGIN IMMEDIATE");
  try {
    for (const auto& id : ids) Statement(db_, "DELETE FROM events WHERE id=?1").text(1, id).step();
    execute("COMMIT");
  } catch (...) {
    sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    throw;
  }
}

std::size_t Store::event_count() {
  const std::lock_guard lock(mutex_);
  Statement count(db_, "SELECT count(*) FROM events");
  count.step();
  return static_cast<std::size_t>(count.integer(0));
}

std::int64_t Store::dropped_events() {
  const auto value = get("dropped_events");
  return value ? std::stoll(*value) : 0;
}

void Store::save_operation(const Operation& operation) {
  const std::lock_guard lock(mutex_);
  Statement(db_,
            "INSERT INTO operations(op_id,deployment_id,rollback,phase,terminal,version,"
            "from_version,prev_version,message,updated_ms) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10) "
            "ON CONFLICT(op_id) DO UPDATE SET phase=?4,terminal=?5,version=?6,from_version=?7,"
            "prev_version=?8,message=?9,updated_ms=?10")
      .text(1, operation.op_id)
      .text(2, operation.deployment_id)
      .integer(3, operation.rollback ? 1 : 0)
      .integer(4, operation.phase)
      .integer(5, operation.terminal() ? 1 : 0)
      .text(6, operation.version)
      .text(7, operation.from_version)
      .text(8, operation.prev_version)
      .text(9, operation.message)
      .integer(10, operation.updated_ms)
      .step();
  if (operation.terminal()) {
    execute(
        "DELETE FROM operations WHERE terminal=1 AND sequence NOT IN "
        "(SELECT sequence FROM operations ORDER BY sequence DESC LIMIT 200)");
  }
}

namespace {
constexpr const char* kOperationColumns =
    "SELECT op_id,deployment_id,rollback,phase,version,from_version,prev_version,message,"
    "updated_ms FROM operations ";

template <typename Row>
Operation read_operation(const Row& row) {
  Operation operation;
  operation.op_id = row.bytes(0);
  operation.deployment_id = row.bytes(1);
  operation.rollback = row.integer(2) != 0;
  operation.phase = static_cast<pb::DeploymentPhase>(row.integer(3));
  operation.version = row.bytes(4);
  operation.from_version = row.bytes(5);
  operation.prev_version = row.bytes(6);
  operation.message = row.bytes(7);
  operation.updated_ms = row.integer(8);
  return operation;
}
}  // namespace

std::optional<Operation> Store::operation(const std::string& op_id) {
  const std::lock_guard lock(mutex_);
  Statement query(db_, (std::string(kOperationColumns) + "WHERE op_id=?1").c_str());
  query.text(1, op_id);
  if (!query.step()) return std::nullopt;
  return read_operation(query);
}

std::optional<Operation> Store::unfinished_operation() {
  const std::lock_guard lock(mutex_);
  Statement query(
      db_, (std::string(kOperationColumns) + "WHERE terminal=0 ORDER BY sequence LIMIT 1").c_str());
  if (!query.step()) return std::nullopt;
  return read_operation(query);
}

std::optional<Operation> Store::latest_deploy(const std::string& deployment_id) {
  const std::lock_guard lock(mutex_);
  Statement query(db_, (std::string(kOperationColumns) +
                        "WHERE deployment_id=?1 AND rollback=0 ORDER BY sequence DESC LIMIT 1")
                           .c_str());
  query.text(1, deployment_id);
  if (!query.step()) return std::nullopt;
  return read_operation(query);
}

std::vector<pb::DeploymentUpdate> Store::finished_deployments(std::size_t limit) {
  const std::lock_guard lock(mutex_);
  Statement query(
      db_, (std::string(kOperationColumns) + "WHERE terminal=1 ORDER BY sequence DESC LIMIT ?1")
               .c_str());
  query.integer(1, static_cast<std::int64_t>(limit));
  std::vector<pb::DeploymentUpdate> updates;
  while (query.step()) updates.push_back(read_operation(query).update());
  // Oldest first, so that the last entry for a deployment is the current one.
  return {updates.rbegin(), updates.rend()};
}

void Store::set_locked(const std::string& key, const std::string& value) {
  Statement(db_, "INSERT INTO settings VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=?2")
      .text(1, key)
      .text(2, value)
      .step();
}

std::optional<std::string> Store::get_locked(const std::string& key) {
  Statement query(db_, "SELECT value FROM settings WHERE key=?1");
  query.text(1, key);
  if (!query.step()) return std::nullopt;
  return query.bytes(0);
}

void Store::set(const std::string& key, const std::string& value) {
  const std::lock_guard lock(mutex_);
  set_locked(key, value);
}

std::optional<std::string> Store::get(const std::string& key) {
  const std::lock_guard lock(mutex_);
  return get_locked(key);
}

void Store::erase(const std::string& key) {
  const std::lock_guard lock(mutex_);
  Statement(db_, "DELETE FROM settings WHERE key=?1").text(1, key).step();
}

}  // namespace ubos
