#include "core/History.h"
#include <sqlite3.h>

#include <mutex>
#include <stdexcept>

namespace lsx::transfer {
namespace {

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

void check(int code, sqlite3* db)
{
    if (code != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}

Statement prepare(sqlite3* db, const char* sql)
{
    sqlite3_stmt* raw = nullptr;
    check(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr), db);
    return Statement(raw, sqlite3_finalize);
}

std::string text(sqlite3_stmt* stmt, int column)
{
    auto data = sqlite3_column_text(stmt, column);
    return data ? std::string(reinterpret_cast<const char*>(data), sqlite3_column_bytes(stmt, column)) :
                  std::string();
}

} // namespace

struct History::Db {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection{nullptr, sqlite3_close};
    mutable std::mutex mutex;
};

History::History(const std::filesystem::path& path) : db_(std::make_unique<Db>())
{
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    sqlite3* raw = nullptr;
    const auto code = sqlite3_open_v2(path.u8string().c_str(), &raw,
                                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                                      nullptr);
    db_->connection.reset(raw);
    if (!raw) throw std::runtime_error("无法打开历史数据库");
    check(code, raw);
    check(sqlite3_busy_timeout(raw, 5000), raw);
    check(sqlite3_exec(raw, R"SQL(
        CREATE TABLE IF NOT EXISTS transfers (
            id TEXT PRIMARY KEY, direction TEXT NOT NULL, peer_name TEXT, peer_ip TEXT,
            file_count INTEGER, total_bytes INTEGER, status TEXT, error TEXT,
            started_at INTEGER, finished_at INTEGER
        );
        CREATE INDEX IF NOT EXISTS idx_transfers_time ON transfers(started_at DESC);
    )SQL", nullptr, nullptr, nullptr), raw);
}

History::~History() = default;

void History::add(const TransferRecord& record)
{
    std::lock_guard<std::mutex> lock(db_->mutex);
    auto* db = db_->connection.get();
    auto stmt = prepare(db, R"SQL(
        INSERT INTO transfers (id, direction, peer_name, peer_ip, file_count, total_bytes,
                               status, error, started_at, finished_at)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
    )SQL");
    const auto bindText = [&](int index, const std::string& value) {
        check(sqlite3_bind_text(stmt.get(), index, value.data(), static_cast<int>(value.size()),
                               SQLITE_TRANSIENT), db);
    };
    bindText(1, record.id);
    bindText(2, record.direction);
    bindText(3, record.peer_name);
    bindText(4, record.peer_ip);
    check(sqlite3_bind_int64(stmt.get(), 5, static_cast<sqlite3_int64>(record.file_count)), db);
    check(sqlite3_bind_int64(stmt.get(), 6, static_cast<sqlite3_int64>(record.total_bytes)), db);
    bindText(7, record.status);
    bindText(8, record.error);
    check(sqlite3_bind_int64(stmt.get(), 9, record.started_at), db);
    check(sqlite3_bind_int64(stmt.get(), 10, record.finished_at), db);
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
}

std::vector<TransferRecord> History::list(unsigned limit) const
{
    std::lock_guard<std::mutex> lock(db_->mutex);
    auto* db = db_->connection.get();
    auto stmt = prepare(db, R"SQL(
        SELECT id, direction, peer_name, peer_ip, file_count, total_bytes,
               status, error, started_at, finished_at
        FROM transfers ORDER BY started_at DESC, id DESC LIMIT ?
    )SQL");
    check(sqlite3_bind_int64(stmt.get(), 1, limit), db);
    std::vector<TransferRecord> records;
    int code;
    while ((code = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        auto* row = stmt.get();
        records.push_back({text(row, 0), text(row, 1), text(row, 2), text(row, 3),
                           text(row, 6), text(row, 7),
                           static_cast<std::size_t>(sqlite3_column_int64(row, 4)),
                           static_cast<std::uint64_t>(sqlite3_column_int64(row, 5)),
                           sqlite3_column_int64(row, 8), sqlite3_column_int64(row, 9), {}});
    }
    if (code != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
    return records;
}

} // namespace lsx::transfer
