#include "test_framework.h"
#include "core/Crypto.h"
#include "core/History.h"
#include "core/Settings.h"

using namespace lsx::transfer;
namespace fs = std::filesystem;

LSX_TEST(History, ReopenDatabaseAndSettings)
{
    const auto dir = fs::temp_directory_path() / fs::u8path("lsx-transfer 历史 " + randomId());
    struct Cleanup {
        fs::path path;
        ~Cleanup() { if (std::error_code ec; !fs::remove_all(path, ec) && ec) std::fprintf(stderr, "%s\n", ec.message().c_str()); }
    } cleanup{dir};
    Settings settings;
    settings.device = {randomId(), "电脑", "", 45679, 0};
    settings.transfer.key = randomBytes(32);
    settings.auto_accept = true;
    settings.destination = dir / fs::u8path("接收文件");
    settings.history_path = dir / "history.db";
    settings.save(dir / "settings.ini");
    const auto loaded = Settings::load(dir / "settings.ini");
    LSX_EXPECT_EQ(loaded.device.device_id, settings.device.device_id);
    LSX_EXPECT_EQ(loaded.device.name, settings.device.name);
    LSX_EXPECT_EQ(loaded.transfer.key, settings.transfer.key);
    LSX_EXPECT_TRUE(loaded.auto_accept);
    LSX_EXPECT_EQ(loaded.destination, settings.destination);

    const TransferRecord record{randomId(), "recv", "设备", "127.0.0.1", "ok", "", 2, 200, 1, 4, {}};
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
}
