#include "core/Settings.h"
#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/FilePath.h"
#include "Config/ConfigStore.h"
#include "Crypto/Hash.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace lsx::transfer {
namespace fs = std::filesystem;
using LSX_LIB::Config::ConfigStore;
namespace crypto = LSX_LIB::Crypto;

namespace {

// 锁的是固定的旁文件，不能锁会被原子替换的 INI，也不能在解锁时删除旁文件。
class ConfigLock {
public:
    explicit ConfigLock(fs::path path)
    {
        fs::create_directories(ioPath(path.parent_path()));
        path += ".lock";
#ifdef _WIN32
        const auto native = ioPath(path);
#else
        fd_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) throw std::runtime_error("无法打开配置锁");
#endif
        for (unsigned i = 0; i < 50; ++i) {
#ifdef _WIN32
            handle_ = CreateFileW(native.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (handle_ != INVALID_HANDLE_VALUE) return;
            if (GetLastError() != ERROR_SHARING_VIOLATION) throw std::runtime_error("无法打开配置锁");
#else
            if (::flock(fd_, LOCK_EX | LOCK_NB) == 0) return;
            if (errno != EWOULDBLOCK && errno != EINTR) break;
#endif
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
#ifndef _WIN32
        ::close(fd_);
#endif
        throw std::runtime_error("配置正忙，请稍后再试");
    }
    ConfigLock(const ConfigLock&) = delete;
    ConfigLock& operator=(const ConfigLock&) = delete;
    ~ConfigLock()
    {
#ifdef _WIN32
        CloseHandle(handle_);
#else
        ::close(fd_);
#endif
    }
private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};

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
    if (value != "~" && value.rfind("~/", 0) != 0 && value.rfind("~\\", 0) != 0)
        return fs::u8path(value);
    auto home = environmentPath(
#ifdef _WIN32
        "USERPROFILE"
#else
        "HOME"
#endif
    );
    if (home.empty()) throw std::runtime_error("无法展开 ~，请设置用户主目录");
    return value == "~" ? home : home / fs::u8path(value.substr(2)).relative_path();
}

void checkText(const std::string& text, const char* field)
{
    if (text.empty() || text.find_first_of("\r\n\0", 0, 3) != std::string::npos)
        throw std::runtime_error(std::string(field) + " 不能为空或包含换行、NUL");
}

// POSIX 必须由系统逐段解析：若 shortcut 指向 vol/sub，shortcut/.. 是 vol，
// 不是 shortcut 所在的目录。和 --listen 保持一致，不提前解析不存在的末级目录。
// Windows 的扩展长路径交给文件 API 前仍须消除 . 和 ..（见 ioPath）。
fs::path anchoredPath(const fs::path& path)
{
#ifdef _WIN32
    return fs::absolute(path).lexically_normal();
#else
    return fs::absolute(path);
#endif
}

fs::path configLocation(const fs::path& path)
{
    checkText(path.u8string(), "配置路径");
    return anchoredPath(path);
}

fs::path resolve(const fs::path& path, const fs::path& directory, const char* field)
{
    const auto value = path.u8string();
    checkText(value, field);
    const auto expanded = expandedPath(value);
    if (expanded.has_root_name() && !expanded.is_absolute())
        throw std::runtime_error(std::string(field) + " 请提供完整的盘符路径");
    return anchoredPath(directory / expanded);
}

void checkNumbers(std::uint64_t port, std::uint64_t size, std::uint64_t parallel)
{
    if (port < 1 || port > 65535) throw std::runtime_error("tcp_port 必须在 1–65535 之间");
    if (size < 1 || size > chunkSize)
        throw std::runtime_error("chunk_size 必须在 1–" + std::to_string(chunkSize) + " 之间");
    if (parallel < 1 || parallel > 32) throw std::runtime_error("max_parallel 必须在 1–32 之间");
}

void normalize(Settings& s, const fs::path& directory)
{
    checkText(s.device.name, "设备名称");
    if (s.device.name.size() > 255) throw std::runtime_error("设备名称不能超过 255 字节");
    if (!s.device.device_id.empty()) checkText(s.device.device_id, "设备 ID");
    if (s.device.device_id.size() > 64) throw std::runtime_error("设备 ID 不能超过 64 字节");
    checkNumbers(s.device.tcp_port, s.transfer.block_size, s.transfer.max_parallel);
    if (!s.transfer.key.empty() && s.transfer.key.size() != 32)
        throw std::runtime_error("共享密钥必须为 32 字节");
    if (s.transfer.transport != FileTransport::Tcp && s.transfer.transport != FileTransport::Hruft)
        throw std::runtime_error("传输模式必须为 tcp 或 hruft");
    s.destination = resolve(s.destination, directory, "接收目录");
    if (s.history_path != ":memory:")
        s.history_path = resolve(s.history_path, directory, "历史数据库路径");
}

// 旧版 ConfigStore 不支持带引号的行内注释转义。只为必要的值增加
// 明确的编码标志，避免把原本就像 Base64 的普通路径误解码。
void setText(ConfigStore& cfg, const std::string& section, const std::string& key,
             const std::string& value)
{
    checkText(value, key.c_str());
    const auto space = [](unsigned char c) { return std::isspace(c) != 0; };
    bool encode = value.rfind("@lsx:\"", 0) == 0 || space(value.front()) || space(value.back());
    for (std::size_t i = 1; !encode && i < value.size(); ++i)
        encode = (value[i] == '#' || value[i] == ';') && space(value[i - 1]);
    if (encode) {
        cfg.set(section, key, crypto::base64Encode(value));
        cfg.set(section, key + "_encoding", std::string("base64"));
    } else {
        cfg.set(section, key, value);
        cfg.remove(section, key + "_encoding");
    }
}

std::string getText(const ConfigStore& cfg, const std::string& section, const std::string& key,
                    const std::string& fallback = {})
{
    const auto value = cfg.getString(section, key, fallback);
    // A leftover marker without its value (hand-edited or truncated config) must not be fatal.
    if (!cfg.has(section, key)) return fallback;
    const auto encoding = cfg.getString(section, key + "_encoding");
    if (encoding.empty()) return value;
    if (encoding == "base64") {
        const auto bytes = crypto::base64Decode(value);
        const std::string decoded(bytes.begin(), bytes.end());
        if (!decoded.empty() && crypto::base64Encode(decoded) == value) return decoded;
    }
    throw std::runtime_error(section + "." + key + " 编码无效");
}

// 只识别文件头的 UTF-8 BOM。保留磁盘的编码习惯，不改动值中的 U+FEFF。
constexpr char utf8Bom[] = "\xef\xbb\xbf";
struct Ini {
    ConfigStore values;
    bool withBom = false;
};

Settings readCurrent(const fs::path& path, Ini& ini, std::string* keyImportText = nullptr)
{
    auto& cfg = ini.values;
    Settings s;
    const auto filePath = ioPath(path);
    if (fs::exists(filePath)) {
        std::ifstream file(filePath, std::ios::binary);
        if (!file) throw std::runtime_error("配置读取失败：" + path.u8string());
        std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        ini.withBom = content.rfind(utf8Bom, 0) == 0;
        if (ini.withBom) content.erase(0, sizeof(utf8Bom) - 1);
        auto loaded = cfg.loadFromString(content);
        if (loaded.isErr()) throw std::runtime_error("配置读取失败：" + loaded.error());
        if (keyImportText) *keyImportText = std::move(content);
    }

    s.device.device_id = getText(cfg, "device", "id");
    s.device.name = getText(cfg, "device", "name", cfg.has("device", "name") ? std::string{} : hostName());
    // liblsx 0.8 的 getInt 接受数字前缀。保留原有进制规则，但不能把
    // “64KB”当成 64 字节，更不能在首次补全设备 ID 时把它悄悄写回。
    const auto number = [&](const char* section, const char* key, std::int64_t initial) -> std::int64_t {
        if (!cfg.has(section, key)) return initial;
        const auto text = cfg.getString(section, key);
        try {
            std::size_t end = 0;
            const auto value = std::stoll(text, &end, 0);
            if (end == text.size()) return value;
        } catch (const std::logic_error&) {
            // std::stoll 对空值、无法转换和溢出抛出 invalid_argument 或 out_of_range。
        }
        throw std::runtime_error(std::string(section) + "." + key + " 必须为整数");
    };
    const auto port = number("device", "tcp_port", 45679);
    const auto size = number("transfer", "chunk_size", chunkSize);
    const auto parallel = number("transfer", "max_parallel", 3);
    checkNumbers(port, size, parallel);
    s.device.tcp_port = static_cast<std::uint16_t>(port);
    s.transfer.block_size = static_cast<std::size_t>(size);
    s.transfer.max_parallel = static_cast<unsigned>(parallel);
    // ConfigStore 对非法值同样返回传入的默认值。两种默认值都能得到
    // 同一结果才算有效，保留其全部合法布尔别名及大小写处理。
    const auto boolean = [&](const char* section, const char* key, bool fallback) {
        if (!cfg.has(section, key)) return fallback;
        const bool value = cfg.getBool(section, key, false);
        if (value != cfg.getBool(section, key, true))
            throw std::runtime_error(std::string(section) + "." + key + " 必须为布尔值（true 或 false）");
        return value;
    };
    s.auto_accept = boolean("transfer", "auto_accept", false);
    const auto compression = cfg.getString("transfer", "compression", "deflate");
    if (compression != "deflate" && compression != "gzip")
        throw std::runtime_error("压缩格式必须为 deflate 或 gzip");
    s.transfer.gzip = compression == "gzip";
    const auto mode = cfg.getString("transfer", "transport", "tcp");
    if (mode != "tcp" && mode != "hruft") throw std::runtime_error("传输模式必须为 tcp 或 hruft");
    s.transfer.transport = mode == "hruft" ? FileTransport::Hruft : FileTransport::Tcp;
    s.transfer.encrypt = boolean("security", "require_encryption", true);
    const auto key = cfg.getString("security", "shared_key_b64");
    if (!key.empty() && !keyImportText) {
        try { s.transfer.key = keyFromBase64(key); }
        catch (const std::runtime_error&) { throw Settings::InvalidStoredKey(); }
    }
    const auto directory = Settings::dataDirectory();
    s.destination = fs::u8path(getText(cfg, "transfer", "destination", (directory / "received").u8string()));
    s.history_path = fs::u8path(getText(cfg, "history", "db_path", (directory / "history.db").u8string()));
    normalize(s, path.parent_path());
    return s;
}

std::string serialize(const Settings& s, Ini& ini)
{
    auto& cfg = ini.values;
    setText(cfg, "device", "id", s.device.device_id);
    setText(cfg, "device", "name", s.device.name);
    cfg.set("device", "tcp_port", static_cast<std::int64_t>(s.device.tcp_port));
    cfg.set("transfer", "chunk_size", static_cast<std::int64_t>(s.transfer.block_size));
    cfg.set("transfer", "max_parallel", static_cast<std::int64_t>(s.transfer.max_parallel));
    cfg.set("transfer", "auto_accept", s.auto_accept);
    cfg.set("transfer", "transport", std::string(s.transfer.transport == FileTransport::Hruft ? "hruft" : "tcp"));
    cfg.set("transfer", "compression", std::string(s.transfer.gzip ? "gzip" : "deflate"));
    setText(cfg, "transfer", "destination", s.destination.u8string());
    cfg.set("security", "require_encryption", s.transfer.encrypt);
    cfg.set("security", "shared_key_b64", keyToBase64(s.transfer.key));
    setText(cfg, "history", "db_path", s.history_path.u8string());
    auto content = cfg.toString();
    if (ini.withBom) content.insert(0, utf8Bom);
    return content;
}

// 仅替换已有的密钥值，不让 ConfigStore 重新排版用户的注释、CRLF 和未知节。
// 原文已经过 ConfigStore 校验，候选文本还要再次交给同一解析器确认。
std::string withImportedKey(std::string text, const Ini& ini, const std::string& encoded)
{
    const auto previous = ini.values.getString("security", "shared_key_b64");
    const auto token = [](std::string_view part) {
        while (!part.empty() && std::isspace(static_cast<unsigned char>(part.front()))) part.remove_prefix(1);
        while (!part.empty() && std::isspace(static_cast<unsigned char>(part.back()))) part.remove_suffix(1);
        std::string lower(part);
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return lower;
    };
    bool security = false;
    std::size_t offset = std::string::npos;
    for (std::size_t pos = 0; pos < text.size();) {
        const auto end = text.find('\n', pos);
        const auto line = std::string_view(text).substr(pos, end - pos);
        const auto trimmed = token(line);
        if (!trimmed.empty() && trimmed.front() == '[' && trimmed.back() == ']') {
            security = token(std::string_view(trimmed).substr(1, trimmed.size() - 2)) == "security";
        } else if (security) {
            const auto eq = line.find('=');
            if (eq != std::string::npos && token(line.substr(0, eq)) == "shared_key_b64") {
                if (offset != std::string::npos)
                    throw std::runtime_error("配置包含多个共享密钥字段，请先核对配置");
                auto first = eq + 1;
                while (first < line.size() && line[first] != '\r' &&
                       std::isspace(static_cast<unsigned char>(line[first]))) ++first;
                offset = pos + first;
            }
        }
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    if (offset == std::string::npos || text.compare(offset, previous.size(), previous) != 0)
        throw std::runtime_error("无法确认共享密钥字段位置，请先核对配置");
    text.replace(offset, previous.size(), encoded);
    ConfigStore verify;
    if (verify.loadFromString(text).isErr() || verify.getString("security", "shared_key_b64") != encoded)
        throw std::runtime_error("无法验证导入后的共享密钥");
    if (ini.withBom) text.insert(0, utf8Bom);
    return text;
}

void replaceConfig(const fs::path& path, const std::string& content)
{
    auto temporary = ioPath(path);
    temporary += ".tmp-" + randomId();
    try {
        std::ofstream file(temporary, std::ios::binary);
        if (!file) throw std::runtime_error("无法创建配置文件");
#ifndef _WIN32
        fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write);
#endif
        file << content;
        file.close();
        if (!file) throw std::runtime_error("配置写入失败");
#ifdef _WIN32
        if (!MoveFileExW(temporary.c_str(), ioPath(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("替换配置文件失败");
#else
        fs::rename(temporary, path);
#endif
    } catch (...) {
        // Report the real failure; a cleanup problem must not mask it, but the leftover
        // temporary file contains the shared key and should not vanish silently either.
        std::error_code error;
        fs::remove(temporary, error);
        if (error)
            std::fprintf(stderr, "清理临时配置失败：%s（%s）\n", error.message().c_str(),
                         temporary.u8string().c_str());
        throw;
    }
}

// 返回合并后是否还有相对磁盘的实际改动。设备 ID 变更意味着配置身份已切换，
// 不应将原设备的未保存设置（例如自动接收）套用到新设备。
bool merge(Settings& s, const Settings& before, const Settings& current, bool prepared)
{
    if (before.device.device_id != current.device.device_id)
        throw std::runtime_error("设备 ID 已更换，请重新加载设置");
    bool changed = false;
    const auto field = [&](auto& value, const auto& base, const auto& disk, const char* name) {
        if (disk == value) return;
        if (disk == base) {
            changed = true;
            return;
        }
        if (prepared || value != base)
            throw std::runtime_error(std::string(name) + " 已被修改，请重新加载设置");
        value = disk;
    };
    field(s.device.device_id, before.device.device_id, current.device.device_id, "设备 ID");
    field(s.device.name, before.device.name, current.device.name, "设备名称");
    field(s.device.tcp_port, before.device.tcp_port, current.device.tcp_port, "传输端口");
    field(s.transfer.key, before.transfer.key, current.transfer.key, "共享密钥");
    field(s.transfer.block_size, before.transfer.block_size, current.transfer.block_size, "chunk_size");
    field(s.transfer.max_parallel, before.transfer.max_parallel, current.transfer.max_parallel, "max_parallel");
    field(s.transfer.transport, before.transfer.transport, current.transfer.transport, "传输模式");
    field(s.transfer.encrypt, before.transfer.encrypt, current.transfer.encrypt, "加密");
    field(s.transfer.gzip, before.transfer.gzip, current.transfer.gzip, "压缩");
    field(s.auto_accept, before.auto_accept, current.auto_accept, "自动接收");
    field(s.destination, before.destination, current.destination, "接收目录");
    field(s.history_path, before.history_path, current.history_path, "历史数据库路径");
    return changed;
}

} // namespace

fs::path Settings::dataDirectory()
{
#ifdef _WIN32
    const auto base = environmentPath("APPDATA");
#else
    auto base = environmentPath("XDG_DATA_HOME");
    if (base.empty()) {
        base = environmentPath("HOME");
        if (base.empty()) base = fs::current_path();
        base /= ".local/share";
    }
#endif
    return fs::absolute((base.empty() ? fs::current_path() : base) / "lsx-transfer");
}

fs::path Settings::configPath()
{
    const auto override = environmentPath("LSX_TRANSFER_CONFIG");
    return override.empty() ? dataDirectory() / "settings.ini" : configLocation(override);
}

Settings Settings::load(const fs::path& path)
{
    const auto file = configLocation(path);
    Ini cfg;
    auto s = readCurrent(file, cfg);
    if (s.device.device_id.empty()) {
        ConfigLock lock(file);
        // 首次创建和补全旧版 ID 都需要在锁内重读，另一进程可能已完成初始化。
        Ini latest;
        s = readCurrent(file, latest);
        if (s.device.device_id.empty()) {
            s.device.device_id = randomId();
            replaceConfig(file, serialize(s, latest));
        }
    }
    s.source_ = file;
    s.baseline_ = std::make_shared<Settings>(s);
    return s;
}

void Settings::importKey(const fs::path& path, const std::function<Bytes()>& readKey)
{
    const auto file = configLocation(path);
    const bool existed = fs::exists(ioPath(file));
    Ini snapshot;
    std::string text;
    const auto before = readCurrent(file, snapshot, &text);
    const auto requested = readKey(); // stdin may block; never wait while holding the lock
    if (requested.size() != 32) throw std::runtime_error("共享密钥必须为 32 字节");
    const auto encoded = keyToBase64(requested);

    ConfigLock lock(file);
    if (existed != fs::exists(ioPath(file)))
        throw std::runtime_error("配置已被创建或删除，请先重新加载设置");
    Ini latest;
    auto current = readCurrent(file, latest, &text);
    if (before.device.device_id != current.device.device_id)
        throw std::runtime_error("设备 ID 已更换，请重新加载设置");
    const auto old = snapshot.values.getString("security", "shared_key_b64");
    const auto now = latest.values.getString("security", "shared_key_b64");
    if (now == encoded) return;
    if (now != old)
        throw std::runtime_error("共享密钥已被其他实例修改，本次指定的密钥未保存，请核对后重试");
    if (latest.values.has("security", "shared_key_b64")) {
        replaceConfig(file, withImportedKey(std::move(text), latest, encoded));
    } else {
        if (current.device.device_id.empty()) current.device.device_id = randomId();
        current.transfer.key = requested;
        replaceConfig(file, serialize(current, latest));
    }
}

Settings Settings::reconcile(const fs::path& path, bool commit) const
{
    const auto file = configLocation(path);
    auto next = *this;
    normalize(next, file.parent_path());
    checkText(next.device.device_id, "设备 ID");
    ConfigLock lock(file);
    Ini cfg;
    const bool exists = fs::exists(ioPath(file));
    const bool tracked = source_ == file && baseline_;
    if (exists != tracked)
        throw std::runtime_error("配置已被创建或删除，请先重新加载设置");

    next.baseline_.reset();
    next.source_ = file;
    next.prepared_ = !commit;
    bool changed = !exists;
    if (exists) {
        const auto current = readCurrent(file, cfg);
        if (current.device.device_id.empty()) throw std::runtime_error("设备 ID 缺失，请重新加载设置");
        changed = merge(next, *baseline_, current, prepared_);
        if (!commit) next.baseline_ = std::make_shared<Settings>(current);
    }
    if (next.device.tcp_port == Discovery::kDiscoveryPort &&
        (!tracked || baseline_->device.tcp_port != Discovery::kDiscoveryPort))
        throw std::runtime_error("45678 留给设备发现，请选择其他传输端口");

    // 仍在锁内完成了最新快照校验。无有效改动时无需重写 INI，
    // 同时保留手工注释、原有路径写法以及文件的最后修改时间。
    if (commit) next.baseline_ = std::make_shared<Settings>(next);
    if (changed) {
        const auto content = serialize(next, cfg);
        if (commit) replaceConfig(file, content);
    }
    return next;
}

Settings Settings::prepare(const fs::path& path) const
{
    return reconcile(path, false);
}

void Settings::save(const fs::path& path)
{
    *this = reconcile(path, true);
}

void Settings::save(const fs::path& path) const
{
    reconcile(path, true);
}

} // namespace lsx::transfer
