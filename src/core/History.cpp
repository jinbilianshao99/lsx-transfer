#include "core/History.h"
#include "core/FilePath.h"
#include <sqlite3.h>

#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace lsx::transfer {
namespace {

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

void check(int code, sqlite3* db)
{
    if (code != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}

// 两个固定语句随连接缓存。调用方持有 Db::mutex，析构时无论读写是否
// 成功都结束当前执行并释放绑定值，不把游标/错误/文本带到下次操作。
class ScopedStatement {
public:
    ScopedStatement(sqlite3* db, Statement& cached, const char* sql)
    {
        if (!cached) {
            sqlite3_stmt* raw = nullptr;
            check(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr), db);
            cached.reset(raw);
        }
        stmt_ = cached.get();
    }
    ScopedStatement(const ScopedStatement&) = delete;
    ScopedStatement& operator=(const ScopedStatement&) = delete;
    ~ScopedStatement()
    {
        // sqlite3_reset 返回上一次 step 的结果，调用方已经检查过。
        sqlite3_reset(stmt_);
        sqlite3_clear_bindings(stmt_);
    }
    sqlite3_stmt* get() const { return stmt_; }

private:
    sqlite3_stmt* stmt_;
};

std::string text(sqlite3_stmt* stmt, int column)
{
    auto data = sqlite3_column_text(stmt, column);
    return data ? std::string(reinterpret_cast<const char*>(data), sqlite3_column_bytes(stmt, column)) :
                  std::string();
}

} // namespace

struct History::Db {
    using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
    sqlite3* open();
    std::filesystem::path path;
    Connection connection{nullptr, sqlite3_close};
    // 成员按声明逆序析构：先 finalize 语句，再关闭连接。
    Statement insert{nullptr, sqlite3_finalize};
    Statement recent{nullptr, sqlite3_finalize};
    mutable std::mutex mutex;
};

History::History(const std::filesystem::path& path, Deferred) : db_(std::make_unique<Db>())
{
    // 延迟的是打开，不是解析相对路径。保留 SQLite 的临时和内存库语义。
    db_->path = path.empty() || path == ":memory:" || path.is_absolute()
        ? path : std::filesystem::absolute(path);
}

History::History(const std::filesystem::path& path) : History(path, Deferred{})
{
    db_->open();
}

std::shared_ptr<History> History::lazy(const std::filesystem::path& path)
{
    return std::shared_ptr<History>(new History(path, Deferred{}));
}

// 构造期间或持有 mutex 时调用。初始化失败不保留半打开的连接。
sqlite3* History::Db::open()
{
    if (connection) return connection.get();
    if (!path.parent_path().empty()) std::filesystem::create_directories(ioPath(path.parent_path()));
    auto filename = path;
    const char* vfs = nullptr;
#ifdef _WIN32
    // 保留短路径、:memory: 等原有 SQLite 语义。为数据库旁的日志后缀预留空间。
    if (path != ":memory:" && std::filesystem::absolute(path).native().size() >= 240) {
        filename = ioPath(path);
        if (sqlite3_vfs_find("win32-longpath")) vfs = "win32-longpath";
    }
#endif
    sqlite3* raw = nullptr;
    const auto code = sqlite3_open_v2(filename.u8string().c_str(), &raw,
                                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                                      vfs);
    Connection opened(raw, sqlite3_close);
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
    connection = std::move(opened);
    return raw;
}

History::~History() = default;

void History::add(const TransferRecord& record)
{
    std::lock_guard<std::mutex> lock(db_->mutex);
    auto* db = db_->open();
    ScopedStatement stmt(db, db_->insert, R"SQL(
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
    if (limit == 0) return {};
    std::lock_guard<std::mutex> lock(db_->mutex);
    auto* db = db_->open();
    ScopedStatement stmt(db, db_->recent, R"SQL(
        SELECT id, direction, peer_name, peer_ip, file_count, total_bytes,
               status, error, started_at, finished_at
        FROM transfers ORDER BY started_at DESC, id DESC LIMIT ?
    )SQL");
    check(sqlite3_bind_int64(stmt.get(), 1, limit), db);
    std::vector<TransferRecord> records;
    int code;
    while ((code = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        // 仅为确有结果的常用首屏预留空间，不能按任意调用者的 limit 直接分配。
        if (records.empty()) records.reserve(std::min(limit, 100u));
        auto* row = stmt.get();
        auto& record = records.emplace_back();
        record.id = text(row, 0);
        record.direction = text(row, 1);
        record.peer_name = text(row, 2);
        record.peer_ip = text(row, 3);
        record.file_count = static_cast<std::size_t>(sqlite3_column_int64(row, 4));
        record.total_bytes = static_cast<std::uint64_t>(sqlite3_column_int64(row, 5));
        record.status = text(row, 6);
        record.error = text(row, 7);
        record.started_at = sqlite3_column_int64(row, 8);
        record.finished_at = sqlite3_column_int64(row, 9);
    }
    if (code != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
    return records;
}

} // namespace lsx::transfer
