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
        struct Restore {
            fs::path original = fs::current_path();
            ~Restore() { std::error_code ec; fs::current_path(original, ec); }
        } restore;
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
