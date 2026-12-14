#include "test_framework.h"
#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/FilePath.h"
#include "core/History.h"
#include "core/Settings.h"

#include <cstdlib>
#include <fstream>
#include <future>

using namespace lsx::transfer;
namespace fs = std::filesystem;

namespace {
struct Temporary {
    fs::path dir = fs::absolute(fs::temp_directory_path()) / fs::u8path("lsx-transfer 历史 " + randomId());
    fs::path config = dir / "settings.ini";
    ~Temporary()
    {
        std::error_code ec;
        fs::remove_all(ioPath(dir), ec);
        if (ec) std::fprintf(stderr, "%s\n", ec.message().c_str());
    }
    void write(const std::string& text) const
    {
        fs::create_directories(ioPath(dir));
        std::ofstream file(ioPath(config), std::ios::binary);
        file << text;
        file.close();
        LSX_EXPECT_TRUE(file.good());
    }
    std::string read() const
    {
        std::ifstream file(ioPath(config), std::ios::binary);
        LSX_EXPECT_TRUE(file.good());
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }
};

struct RestoreDirectory {
    fs::path original = fs::current_path();
    ~RestoreDirectory() { std::error_code ec; fs::current_path(original, ec); }
};

template<class Operation>
void expectError(const std::string& field, Operation operation)
{
    try {
        operation();
    } catch (const std::runtime_error& error) {
        LSX_EXPECT_TRUE(std::string(error.what()).find(field) != std::string::npos);
        return;
    }
    throw std::runtime_error("未拒绝错误设置：" + field);
}

TransferRecord sampleRecord()
{
    TransferRecord r;
    r.id = randomId();
    r.direction = "recv";
    r.peer_name = "设备";
    r.peer_ip = "127.0.0.1";
    r.status = "ok";
    r.file_count = 2;
    r.total_bytes = 200;
    r.started_at = 1;
    r.finished_at = 4;
    r.display_name = "报告.txt";
    return r;
}
} // namespace

LSX_TEST(History, ReopenDatabaseAndSettings)
{
    Temporary t;
    Settings settings;
    settings.device = {randomId(), "电脑", "", 45679, 0};
    settings.transfer.key = randomBytes(32);
    settings.auto_accept = true;
    settings.destination = t.dir / fs::u8path("接收文件");
    settings.history_path = t.dir / "history.db";
    settings.save(t.config);
    const auto loaded = Settings::load(t.config);
    LSX_EXPECT_EQ(loaded.device.device_id, settings.device.device_id);
    LSX_EXPECT_EQ(loaded.device.name, settings.device.name);
    LSX_EXPECT_EQ(loaded.transfer.key, settings.transfer.key);
    LSX_EXPECT_TRUE(loaded.auto_accept);
    LSX_EXPECT_EQ(loaded.destination, settings.destination);

    const auto record = sampleRecord();
    {
        History history(loaded.history_path);
        history.add(record);
    }
    History reopened(loaded.history_path);
    auto rows = reopened.list();
    LSX_EXPECT_EQ(rows.size(), 1u);
    LSX_EXPECT_EQ(rows[0].peer_name, record.peer_name);
    LSX_EXPECT_EQ(rows[0].finished_at, record.finished_at);
    LSX_EXPECT_EQ(rows[0].status, "ok");
    LSX_EXPECT_TRUE(rows[0].display_name.empty());
}

LSX_TEST(History, LazyOpenAndConcurrentSummary)
{
    Temporary t;
    auto history = History::lazy(t.dir / "deferred.db");
    LSX_EXPECT_TRUE(!fs::exists(ioPath(t.dir)));
    const auto add = [&] {
        for (int i = 0; i < 60; ++i) {
            auto record = sampleRecord();
            record.status = "committed_unconfirmed";
            history->add(record);
        }
    };
    auto worker = std::async(std::launch::async, add);
    add();
    worker.get();
    LSX_EXPECT_EQ(history->list(0).size(), 0u);
    LSX_EXPECT_EQ(history->list().size(), 100u);
    const auto rows = history->list(999);
    LSX_EXPECT_EQ(rows.size(), 120u);
    LSX_EXPECT_EQ(rows.front().status, "committed_unconfirmed");
}

LSX_TEST(Settings, MergeIndependentChangesAndRejectConflicts)
{
    Temporary t;
    t.write("[device]\nid=abc\n[plugin]\ncustom=keep\n");
    auto gui = Settings::load(t.config);
    auto cli = gui;
    cli.transfer.key = randomBytes(32);
    cli.save(t.config);
    gui.device.name = "新名称";
    gui.transfer.gzip = true;
    gui = gui.prepare(t.config);
    LSX_EXPECT_EQ(gui.transfer.key, cli.transfer.key);
    LSX_EXPECT_TRUE(!Settings::load(t.config).transfer.gzip);
    gui.save(t.config);
    cli.auto_accept = true;
    cli.save(t.config);
    LSX_EXPECT_EQ(cli.device.name, gui.device.name);
    const auto merged = Settings::load(t.config);
    LSX_EXPECT_TRUE(merged.transfer.gzip && merged.auto_accept);
    LSX_EXPECT_EQ(merged.transfer.key, cli.transfer.key);
    LSX_EXPECT_TRUE(t.read().find("keep") != std::string::npos);

    gui.device.name = "甲";
    cli.device.name = "乙";
    gui.save(t.config);
    const auto saved = t.read();
    expectError("设备名称", [&] { cli.prepare(t.config); });
    expectError("设备名称", [&] { cli.save(t.config); });
    LSX_EXPECT_EQ(t.read(), saved);
}

LSX_TEST(Settings, RejectChangeDuringListenerRestart)
{
    Temporary t;
    auto original = Settings::load(t.config);
    auto staged = original;
    staged.auto_accept = true;
    staged = staged.prepare(t.config);
    original.transfer.key = randomBytes(32);
    original.save(t.config);
    const auto saved = t.read();
    expectError("共享密钥", [&] { staged.save(t.config); });
    LSX_EXPECT_EQ(t.read(), saved);
    LSX_EXPECT_TRUE(!Settings::load(t.config).auto_accept);
}

LSX_TEST(Settings, ConcurrentFirstLoadAndWrite)
{
    Temporary t;
    auto first = std::async(std::launch::async, [&] { return Settings::load(t.config); });
    auto b = Settings::load(t.config);
    auto a = first.get();
    LSX_EXPECT_EQ(a.device.device_id, b.device.device_id);
    LSX_EXPECT_TRUE(!a.device.device_id.empty());
    a.transfer.gzip = true;
    b.auto_accept = true;
    auto writer = std::async(std::launch::async, [&] { a.save(t.config); });
    b.save(t.config);
    writer.get();
    const auto merged = Settings::load(t.config);
    LSX_EXPECT_TRUE(merged.transfer.gzip && merged.auto_accept);
}

LSX_TEST(Settings, ValidateBeforeReplacing)
{
    Temporary t;
    auto settings = Settings::load(t.config);
    settings.transfer.max_parallel = 1;
    settings.transfer.block_size = 1;
    settings.save(t.config);
    LSX_EXPECT_EQ(Settings::load(t.config).transfer.block_size, 1u);
    settings.transfer.block_size = chunkSize;
    settings.transfer.max_parallel = 32;
    settings.save(t.config);
    LSX_EXPECT_EQ(Settings::load(t.config).transfer.max_parallel, 32u);
    const auto saved = t.read();
    for (const auto value : {0u, 33u}) {
        auto next = settings;
        next.transfer.max_parallel = value;
        expectError("max_parallel", [&] { next.prepare(t.config); });
        expectError("max_parallel", [&] { next.save(t.config); });
    }
    for (const auto value : {std::size_t{0}, chunkSize + 1}) {
        auto next = settings;
        next.transfer.block_size = value;
        expectError("chunk_size", [&] { next.save(t.config); });
    }
    settings.destination = "bad\ndirectory";
    expectError("接收目录", [&] { settings.prepare(t.config); });
    LSX_EXPECT_EQ(t.read(), saved);
    t.write("[transfer]\nmax_parallel=33\n");
    expectError("max_parallel", [&] { Settings::load(t.config); });
    t.write("[transfer]\nchunk_size=-1\n");
    expectError("chunk_size", [&] { Settings::load(t.config); });
    t.write("[device]\ntcp_port=65536\n");
    expectError("tcp_port", [&] { Settings::load(t.config); });
}

LSX_TEST(Settings, LegacyDiscoveryPortOnly)
{
    Temporary t;
    auto settings = Settings::load(t.config);
    settings.device.tcp_port = Discovery::kDiscoveryPort;
    expectError("45678", [&] { settings.prepare(t.config); });
    expectError("45678", [&] { settings.save(t.config); });
    expectError("45678", [&] { settings.save(t.dir / "new.ini"); });
    t.write("[device]\ntcp_port=45678\n");
    auto legacy = Settings::load(t.config);
    legacy.device.name = "旧设备";
    legacy.save(t.config);
    LSX_EXPECT_EQ(Settings::load(t.config).device.tcp_port, Discovery::kDiscoveryPort);
    legacy.device.tcp_port = 45679;
    legacy.save(t.config);
    LSX_EXPECT_EQ(Settings::load(t.config).device.tcp_port, 45679);
}

LSX_TEST(Settings, RelativeToIniAndHome)
{
    Temporary t;
    t.write("[device]\nid=abc\n[transfer]\ndestination=received\n[history]\ndb_path=history.db\n");
    auto settings = Settings::load(t.config);
    LSX_EXPECT_EQ(settings.destination, t.dir / "received");
    LSX_EXPECT_EQ(settings.history_path, t.dir / "history.db");
    const auto other = t.dir / "different-cwd";
    fs::create_directories(other);
    {
        RestoreDirectory restore;
        fs::current_path(other);
        const auto reopened = Settings::load(t.config);
        LSX_EXPECT_EQ(settings.destination, reopened.destination);
        LSX_EXPECT_EQ(settings.history_path, reopened.history_path);
    }
#ifdef _WIN32
    const auto* home = _wgetenv(L"USERPROFILE");
#else
    const auto* home = std::getenv("HOME");
#endif
    if (home && *home) {
        settings.destination = "~/received";
        settings = settings.prepare(t.config);
        LSX_EXPECT_EQ(settings.destination, (fs::path(home) / "received").lexically_normal());
        settings.save(t.config);
        LSX_EXPECT_EQ(Settings::load(t.config).destination, settings.destination);
    }
}

#ifndef _WIN32
LSX_TEST(Settings, FollowDirectoryAliasBeforeParent)
{
    Temporary t;
    fs::create_directories(t.dir / "vol/sub");
    fs::create_directory_symlink(t.dir / "vol/sub", t.dir / "shortcut");
    const auto throughLink = t.dir / "shortcut/..";
    for (const auto& prefix : {std::string("shortcut/.."), throughLink.u8string()}) {
        t.write("[device]\nid=abc\n[transfer]\ndestination=" + prefix +
                "/inbox\n[history]\ndb_path=" + prefix + "/nested/trace.db\n");
        auto s = Settings::load(t.config);
        s.device.name = "测试";
        s.save(t.config);
        auto current = Settings::load(t.config);
        fs::create_directories(current.destination);
        History history(current.history_path);
        history.add(sampleRecord());
        LSX_EXPECT_TRUE(fs::equivalent(current.destination, t.dir / "vol/inbox"));
        LSX_EXPECT_TRUE(fs::equivalent(current.history_path, t.dir / "vol/nested/trace.db"));
        LSX_EXPECT_TRUE(!fs::exists(t.dir / "inbox"));
        LSX_EXPECT_TRUE(!fs::exists(t.dir / "nested"));
    }
    // A profile itself can be reached through the same directory alias.
    auto profile = Settings::load(throughLink / "settings.ini");
    LSX_EXPECT_TRUE(profile.device.device_id != "abc");
    LSX_EXPECT_TRUE(fs::is_regular_file(t.dir / "vol/settings.ini"));
}
#endif

LSX_TEST(Settings, RoundTripCommentCharacters)
{
    Temporary t;
    auto settings = Settings::load(t.config);
    settings.device.name = " 电脑 #1 ;测试 ";
    settings.destination = fs::u8path("资料 #1");
    settings.history_path = fs::u8path("资料 ;归档.db");
    settings = settings.prepare(t.config);
    settings.save(t.config);
    auto reopened = Settings::load(t.config);
    LSX_EXPECT_EQ(reopened.device.name, settings.device.name);
    LSX_EXPECT_EQ(reopened.destination, t.dir / fs::u8path("资料 #1"));
    LSX_EXPECT_EQ(reopened.history_path, t.dir / fs::u8path("资料 ;归档.db"));
    reopened.device.name = "YWJj";
    reopened.save(t.config);
    LSX_EXPECT_EQ(Settings::load(t.config).device.name, "YWJj");
    LSX_EXPECT_TRUE(t.read().find("name_encoding") == std::string::npos);
}

LSX_TEST(Settings, StaleEncodingMarkerRecovers)
{
    Temporary t;
    // A marker whose value was hand-edited away must not make every command fail.
    t.write("[device]\nid=abc\nname_encoding=base64\n");
    LSX_EXPECT_EQ(Settings::load(t.config).device.device_id, "abc");
    // A genuinely unknown encoding is still an error.
    t.write("[device]\nid=abc\nname=hello\nname_encoding=rot13\n");
    bool rejected = false;
    try {
        Settings::load(t.config);
    } catch (const std::exception&) {
        rejected = true;
    }
    LSX_EXPECT_TRUE(rejected);
}

LSX_TEST(History, DeepUnicodeConfigAndDatabase)
{
    Temporary t;
    auto folder = t.dir;
    while (folder.native().size() < 285)
        folder /= fs::u8path("深层目录-0123456789");
    const auto ini = folder / fs::u8path("设置.ini");
    auto settings = Settings::load(ini);
    settings.history_path = fs::u8path("记录.db");
    settings.device.name = "深层";
    settings.save(ini);
    const auto reopened = Settings::load(ini);
    LSX_EXPECT_EQ(reopened.device.name, "深层");
    LSX_EXPECT_EQ(reopened.history_path, folder / fs::u8path("记录.db"));
    const auto record = sampleRecord();
    { History history(reopened.history_path); history.add(record); }
    History history(reopened.history_path);
    const auto records = history.list();
    LSX_EXPECT_EQ(records.size(), 1u);
    LSX_EXPECT_EQ(records.front().id, record.id);
}

LSX_TEST(History, DeferredPathAndZeroLimit)
{
    Temporary t;
    const auto first = t.dir / "first";
    const auto other = t.dir / "other";
    fs::create_directories(first);
    fs::create_directories(other);
    RestoreDirectory restore;
    fs::current_path(first);
    auto history = History::lazy("history.db");
    fs::current_path(other);
    LSX_EXPECT_TRUE(history->list(0).empty());
    LSX_EXPECT_TRUE(!fs::exists(first / "history.db"));
    LSX_EXPECT_TRUE(!fs::exists(other / "history.db"));
    history->add(sampleRecord());
    LSX_EXPECT_TRUE(fs::exists(first / "history.db"));
    LSX_EXPECT_TRUE(!fs::exists(other / "history.db"));
    auto memory = History::lazy(":memory:");
    memory->add(sampleRecord());
    LSX_EXPECT_EQ(memory->list().size(), 1u);
}

LSX_TEST(History, ReuseAfterFailureAndAcrossConnections)
{
    Temporary t;
    History one(t.dir / "shared.db");
    History two(t.dir / "shared.db");
    auto record = sampleRecord();
    record.id = "a";
    record.error = "第一次写入";
    one.add(record);
    LSX_EXPECT_EQ(two.list(1).size(), 1u);
    bool duplicate = false;
    try { one.add(record); }
    catch (const std::runtime_error&) { duplicate = true; }
    LSX_EXPECT_TRUE(duplicate);
    record.id = "b";
    record.error.clear();
    record.peer_name = "第二个设备";
    one.add(record);
    auto page = two.list(10);
    LSX_EXPECT_EQ(page.size(), 2u);
    LSX_EXPECT_EQ(page.front().id, "b");
    LSX_EXPECT_EQ(page.front().peer_name, record.peer_name);
    LSX_EXPECT_TRUE(page.front().error.empty());
    LSX_EXPECT_EQ(page.back().error, "第一次写入");
    record.id = "c";
    two.add(record);
    const auto latest = one.list(1);
    LSX_EXPECT_EQ(latest.size(), 1u);
    LSX_EXPECT_EQ(latest.front().id, "c");
    LSX_EXPECT_EQ(two.list(1).size(), 1u);
}

LSX_TEST(Settings, RejectStaleDeviceIdentity)
{
    Temporary t;
    auto old = Settings::load(t.config);
    auto replacement = old;
    replacement.device.device_id = randomId();
    replacement.save(t.config);
    const auto preserved = t.read();
    old.auto_accept = true;
    expectError("设备 ID", [&] { old.prepare(t.config); });
    expectError("设备 ID", [&] { old.save(t.config); });
    LSX_EXPECT_EQ(t.read(), preserved);
    LSX_EXPECT_TRUE(!Settings::load(t.config).auto_accept);
}

LSX_TEST(Settings, BooleanValidationBeforeLegacyMigration)
{
    Temporary t;
    t.write("[transfer]\nauto_accept=yees\n");
    const auto previous = t.read();
    expectError("transfer.auto_accept", [&] { Settings::load(t.config); });
    LSX_EXPECT_EQ(t.read(), previous);
    t.write("[security]\nrequire_encryption=\n");
    const auto invalid = t.read();
    expectError("security.require_encryption", [&] { Settings::load(t.config); });
    LSX_EXPECT_EQ(t.read(), invalid);
    t.write("[transfer]\nauto_accept=YeS\n[security]\nrequire_encryption=Off\n");
    const auto migrated = Settings::load(t.config);
    LSX_EXPECT_TRUE(!migrated.device.device_id.empty());
    LSX_EXPECT_TRUE(migrated.auto_accept && !migrated.transfer.encrypt);
    const auto reopened = Settings::load(t.config);
    LSX_EXPECT_TRUE(reopened.auto_accept && !reopened.transfer.encrypt);
}

LSX_TEST(Settings, RequireWholeNumbersBeforeMigrationOrMerge)
{
    Temporary t;
    const auto invalid = [&](const char* section, const char* field, const char* value) {
        t.write(std::string("[") + section + "]\n" + field + "=" + value + "\n");
        const auto original = t.read();
        expectError(field, [&] { Settings::load(t.config); });
        LSX_EXPECT_EQ(t.read(), original);
    };
    invalid("device", "tcp_port", "45679x");
    invalid("transfer", "chunk_size", "64KB");
    invalid("transfer", "max_parallel", "3.5");
    invalid("transfer", "max_parallel", "");
    invalid("device", "tcp_port", "999999999999999999999");
    // 保留 liblsx 0.8 原有的合法进制、行尾注释以及缺项默认值。
    t.write("[device]\nid=device\ntcp_port=0x1234 ; hex\n[transfer]\nchunk_size=0100 # octal\n");
    auto settings = Settings::load(t.config);
    LSX_EXPECT_EQ(settings.device.tcp_port, 4660u);
    LSX_EXPECT_EQ(settings.transfer.block_size, 64u);
    LSX_EXPECT_EQ(settings.transfer.max_parallel, 3u);
    settings.device.name = "另一台设备";
    t.write("[device]\nid=device\ntcp_port=4660x\n");
    const auto original = t.read();
    expectError("tcp_port", [&] { settings.prepare(t.config); });
    expectError("tcp_port", [&] { settings.save(t.config); });
    LSX_EXPECT_EQ(t.read(), original);
}

LSX_TEST(Settings, ExplicitRepairPreservesConcurrentChanges)
{
    Temporary t;
    const std::string broken = "[device]\nid=desk\n[security]\nshared_key_b64 = damaged\n";
    const auto ours = randomBytes(32), other = randomBytes(32);
    t.write(broken);
    expectError("共享密钥", [&] {
        Settings::importKey(t.config, [&] {
            Settings::importKey(t.config, [&] { return other; });
            return ours;
        });
    });
    LSX_EXPECT_TRUE(Settings::load(t.config).transfer.key == other);
    t.write(broken);
    Settings::importKey(t.config, [&] {
        t.write(broken + "[transfer]\nmax_parallel=5\n");
        return ours;
    });
    const auto saved = Settings::load(t.config);
    LSX_EXPECT_TRUE(saved.transfer.key == ours);
    LSX_EXPECT_EQ(saved.transfer.max_parallel, 5u);

    t.write(broken);
    expectError("设备 ID", [&] {
        Settings::importKey(t.config, [&] {
            t.write("[device]\nid=changed\n[security]\nshared_key_b64 = damaged\n");
            return ours;
        });
    });
    LSX_EXPECT_TRUE(t.read().find("id=changed") != std::string::npos);
    LSX_EXPECT_TRUE(t.read().find("damaged") != std::string::npos);
    const auto ambiguous = broken + "shared_key_b64 = other\n";
    t.write(ambiguous);
    expectError("多个共享密钥", [&] { Settings::importKey(t.config, [&] { return ours; }); });
    LSX_EXPECT_TRUE(t.read() == ambiguous);
}

LSX_TEST(Settings, NoopRetainsTextAndRefreshesSnapshot)
{
    Temporary t;
    t.write("; 手工配置\n[device]\nid=test\nname=初始\n[history]\ndb_path=history.db\n");
    const auto original = t.read();
    auto settings = Settings::load(t.config);
    settings = settings.prepare(t.config);
    settings.save(t.config);
    LSX_EXPECT_EQ(t.read(), original);

    t.write("; 新注释\n[device]\nid=test\nname=另一实例\n[history]\ndb_path=history.db\n");
    const auto updated = t.read();
    settings.save(t.config);
    LSX_EXPECT_EQ(t.read(), updated);
    LSX_EXPECT_EQ(settings.device.name, "另一实例");
    // 新值已成为本对象的基准；接下来真实编辑该字段不应误报冲突。
    settings.device.name = "最终名称";
    settings.save(t.config);
    LSX_EXPECT_EQ(Settings::load(t.config).device.name, "最终名称");
}

LSX_TEST(History, RetryAfterUnavailableDirectory)
{
    Temporary t;
    t.write("not a directory");
    auto history = History::lazy(t.config / "history.db");
    const auto failed = sampleRecord();
    bool rejected = false;
    try { history->add(failed); }
    catch (const std::exception&) { rejected = true; }
    LSX_EXPECT_TRUE(rejected);
    LSX_EXPECT_EQ(t.read(), "not a directory");

    fs::rename(t.config, t.dir / "saved");
    const auto recovered = sampleRecord();
    history->add(recovered);
    const auto rows = history->list();
    LSX_EXPECT_EQ(rows.size(), 1u);
    LSX_EXPECT_EQ(rows.front().id, recovered.id);
}

LSX_TEST(Settings, Utf8BomAtFileStartOnly)
{
    Temporary t;
    const std::string bom = "\xef\xbb\xbf";
    const auto name = bom + "桌面";
    const auto original = bom + "[device]\r\nid=desk\r\nname=" + name + "\r\n[plugin]\r\ncustom=keep\r\n";
    t.write(original);
    auto s = Settings::load(t.config);
    LSX_EXPECT_EQ(s.device.name, name);
    s.save(t.config);
    LSX_EXPECT_EQ(t.read(), original); // unchanged settings must not even change CRLF

    s.auto_accept = true;
    s.save(t.config);
    const auto saved = t.read();
    LSX_EXPECT_TRUE(saved.rfind(bom + "[device]", 0) == 0);
    LSX_EXPECT_TRUE(saved.find("custom = keep") != std::string::npos);
    LSX_EXPECT_EQ(Settings::load(t.config).device.name, name);
    LSX_EXPECT_TRUE(Settings::load(t.config).auto_accept);

    t.write(bom + "[device]\nname=新设备\n");
    const auto migrated = Settings::load(t.config);
    LSX_EXPECT_TRUE(!migrated.device.device_id.empty());
    LSX_EXPECT_TRUE(t.read().rfind(bom, 0) == 0);
    LSX_EXPECT_EQ(Settings::load(t.config).device.device_id, migrated.device.device_id);

    const auto bad = bom + "[device]\ntcp_port=abc\n";
    t.write(bad);
    expectError("tcp_port", [&] { Settings::load(t.config); });
    LSX_EXPECT_EQ(t.read(), bad);
}
