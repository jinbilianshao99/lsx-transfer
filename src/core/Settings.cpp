#include "core/Settings.h"
#include "core/Crypto.h"
#include "core/Discovery.h"
#include "Config/ConfigStore.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace lsx::transfer {
namespace fs = std::filesystem;
using LSX_LIB::Config::ConfigStore;

namespace {

fs::path environmentPath(const char* name)
{
#ifdef _WIN32
    const auto wide = fs::u8path(name).wstring();
    if (const auto* value = _wgetenv(wide.c_str())) return fs::path(value);
#else
    if (const auto* value = std::getenv(name)) return fs::u8path(value);
#endif
    return {};
}

fs::path expandedPath(const std::string& value)
{
    auto home = environmentPath(
#ifdef _WIN32
        "USERPROFILE"
#else
        "HOME"
#endif
    );
    if (home.empty()) home = fs::current_path();
    if (value == "~") return home;
    if (value.rfind("~/", 0) == 0 || value.rfind("~\\", 0) == 0)
        return home / fs::u8path(value.substr(2));
    return fs::u8path(value);
}

bool validValue(const std::string& value)
{
    return value.find_first_of("\r\n") == std::string::npos && value.find('\0') == std::string::npos;
}

std::string escapeConfigValue(const std::string& value)
{
    if (!validValue(value)) throw std::runtime_error("配置值不能包含换行或 NUL");
    for (std::size_t i = 1; i < value.size(); ++i) {
        if ((value[i] == ';' || value[i] == '#') &&
            (value[i - 1] == ' ' || value[i - 1] == '\t'))
            throw std::runtime_error("配置值不能包含空格后紧跟的 # 或 ;");
    }
    return value;
}

} // namespace

fs::path Settings::dataDirectory()
{
#ifdef _WIN32
    const auto base = environmentPath("APPDATA");
#else
    auto base = environmentPath("XDG_DATA_HOME");
    if (base.empty()) base = expandedPath("~/.local/share");
#endif
    return (base.empty() ? fs::current_path() : base) / "lsx-transfer";
}

fs::path Settings::configPath()
{
    const auto override = environmentPath("LSX_TRANSFER_CONFIG");
    return override.empty() ? dataDirectory() / "settings.ini" : override;
}

Settings Settings::load(const fs::path& path)
{
    Settings settings;
    settings.device.name = hostName();
    settings.device.tcp_port = 45679;
    settings.destination = dataDirectory() / "received";
    settings.history_path = dataDirectory() / "history.db";
    if (!fs::exists(path)) {
        settings.device.device_id = randomId();
        settings.save(path);
        return settings;
    }

    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("配置读取失败：" + path.u8string());
    const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    ConfigStore cfg;
    auto loaded = cfg.loadFromString(content);
    if (loaded.isErr()) throw std::runtime_error("配置读取失败：" + loaded.error());
    settings.device.device_id = cfg.getString("device", "id");
    settings.device.name = cfg.getString("device", "name", settings.device.name);
    const auto port = cfg.getInt("device", "tcp_port", 45679);
    const auto size = cfg.getInt("transfer", "chunk_size", chunkSize);
    const auto parallel = cfg.getInt("transfer", "max_parallel", 3);
    if (port < 1 || port > 65535 || size < 1 || size > static_cast<std::int64_t>(chunkSize) ||
        parallel < 1 || parallel > 32 || settings.device.name.empty() || settings.device.name.size() > 255 ||
        settings.device.device_id.size() > 64)
        throw std::runtime_error("设备名、端口、数据块大小或并发数无效");
    settings.device.tcp_port = static_cast<std::uint16_t>(port);
    settings.transfer.block_size = static_cast<std::size_t>(size);
    settings.transfer.max_parallel = static_cast<unsigned>(parallel);
    settings.auto_accept = cfg.getBool("transfer", "auto_accept", false);
    const auto compression = cfg.getString("transfer", "compression", "deflate");
    if (compression != "deflate" && compression != "gzip")
        throw std::runtime_error("压缩格式必须为 deflate 或 gzip");
    settings.transfer.gzip = compression == "gzip";
    const auto mode = cfg.getString("transfer", "transport", "tcp");
    if (mode != "tcp" && mode != "hruft") throw std::runtime_error("传输模式必须为 tcp 或 hruft");
    settings.transfer.transport = mode == "hruft" ? FileTransport::Hruft : FileTransport::Tcp;
    settings.transfer.encrypt = cfg.getBool("security", "require_encryption", true);
    const auto key = cfg.getString("security", "shared_key_b64");
    if (!key.empty()) settings.transfer.key = keyFromBase64(key);
    settings.destination = expandedPath(cfg.getString("transfer", "destination", settings.destination.u8string()));
    settings.history_path = expandedPath(cfg.getString("history", "db_path", settings.history_path.u8string()));
    if (settings.destination.empty() || settings.history_path.empty())
        throw std::runtime_error("接收目录与历史数据库路径不能为空");
    if (settings.device.device_id.empty()) {
        settings.device.device_id = randomId();
        settings.save(path);
    }
    return settings;
}

void Settings::save(const fs::path& path) const
{
    if (device.name.empty() || device.name.size() > 255 || !device.tcp_port ||
        device.device_id.empty() || device.device_id.size() > 64 ||
        destination.empty() || history_path.empty() ||
        (!transfer.key.empty() && transfer.key.size() != 32))
        throw std::runtime_error("设置值无效");

    ConfigStore cfg;
    cfg.set("device", "id", escapeConfigValue(device.device_id));
    cfg.set("device", "name", escapeConfigValue(device.name));
    cfg.set("device", "tcp_port", static_cast<std::int64_t>(device.tcp_port));
    cfg.set("transfer", "chunk_size", static_cast<std::int64_t>(transfer.block_size));
    cfg.set("transfer", "max_parallel", static_cast<std::int64_t>(transfer.max_parallel));
    cfg.set("transfer", "auto_accept", auto_accept);
    cfg.set("transfer", "transport", std::string(transfer.transport == FileTransport::Hruft ? "hruft" : "tcp"));
    cfg.set("transfer", "compression", std::string(transfer.gzip ? "gzip" : "deflate"));
    cfg.set("transfer", "destination", escapeConfigValue(destination.u8string()));
    cfg.set("security", "require_encryption", transfer.encrypt);
    cfg.set("security", "shared_key_b64", keyToBase64(transfer.key));
    cfg.set("history", "db_path", escapeConfigValue(history_path.u8string()));

    if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
    auto temporary = path;
    temporary += ".tmp-" + randomId();
    try {
        // 通过 filesystem 路径打开，确保 Windows 的中文路径走宽字符接口。
        std::ofstream file(temporary, std::ios::binary);
        if (!file) throw std::runtime_error("无法创建配置文件");
#ifndef _WIN32
        fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write);
#endif
        file << cfg.toString();
        file.close();
        if (!file) throw std::runtime_error("配置写入失败");
#ifdef _WIN32
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("替换配置文件失败");
#else
        fs::rename(temporary, path);
#endif
    } catch (...) {
        std::error_code error;
        fs::remove(temporary, error);
        if (error) throw std::runtime_error("清理临时配置失败：" + error.message());
        throw;
    }
}

} // namespace lsx::transfer
