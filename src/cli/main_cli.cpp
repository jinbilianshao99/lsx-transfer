#include "DiscoveryRole.h"
#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/History.h"
#include "core/Settings.h"
#include "core/Transfer.h"

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>

using namespace lsx::transfer;
namespace fs = std::filesystem;
namespace {

volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }

void flushOutput(const char* message = "标准输出写入失败")
{
    std::cout.flush();
    if (!std::cout) throw std::runtime_error(message);
}

void writeClipboard(const std::string& text, bool framed)
{
    if (framed) {
        const auto size = static_cast<std::uint32_t>(text.size());
        const unsigned char prefix[] = {
            static_cast<unsigned char>(size >> 24), static_cast<unsigned char>(size >> 16),
            static_cast<unsigned char>(size >> 8), static_cast<unsigned char>(size)};
        std::cout.write(reinterpret_cast<const char*>(prefix), sizeof(prefix));
    }
    std::cout.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!framed) std::cout.put('\n');
    // The receiver sends Complete only after this callback returns successfully.
    flushOutput("剪贴板文本写入标准输出失败");
}

// A short iostream read can set eofbit for both EOF and an underlying read
// error. Only clean EOF may deliver a zero-length (or shorter) clipboard.
std::string readClipboard()
{
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1)
        throw std::runtime_error("无法设置标准输入为二进制模式");
#endif
    std::string text;
    char block[8192];
    while (text.size() <= chunkSize) {
        const auto requested = (std::min)(sizeof(block), chunkSize + 1 - text.size());
        const auto received = std::fread(block, 1, requested, stdin);
        if (std::ferror(stdin) || (received != requested && !std::feof(stdin)))
            throw std::runtime_error("读取剪贴板文本失败");
        text.append(block, received);
        if (received != requested) break;
    }
    return text;
}

// Only these fixed usage messages may bypass JSON-mode error redaction.
struct UsageError : std::runtime_error {
    explicit UsageError(const char* message) : std::runtime_error(message) {}
};

std::uint16_t parsePort(const std::string& text)
{
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos || text.size() > 5)
        throw UsageError("端口必须在 1–65535 之间");
    std::size_t end = 0;
    const auto value = std::stoul(text, &end);
    if (end != text.size() || value == 0 || value > 65535)
        throw UsageError("端口必须在 1–65535 之间");
    return static_cast<std::uint16_t>(value);
}

void selftest()
{
    const Offer offer{"selftest", {{"测试 文件", 1234, "abcd"}}, 1234};
    const auto payload = encode(offer);
    Frame frame;
    Offer decoded;
    if (!decodeFrame(encodeFrame(MsgType::Offer, payload), frame) ||
        !decode(frame.payload, decoded) || decoded.files.size() != 1 ||
        decoded.files.front().rel_path != offer.files.front().rel_path ||
        decoded.total_bytes != offer.total_bytes)
        throw std::runtime_error("协议往返失败");
    auto truncated = payload;
    truncated.pop_back();
    if (decode(truncated, decoded)) throw std::runtime_error("协议未拒绝截断数据");

    Bytes raw(8192, 0x41);
    const auto key = randomBytes(32);
    Chunk chunk;
    packChunk(chunk, raw, key, true);
    if (!chunk.compressed || !chunk.encrypted || unpackChunk(chunk, key, true) != raw)
        throw std::runtime_error("加密压缩往返失败");
    std::cout << "Self-test OK\n";
}

struct Arguments {
    bool accept = false, framed = false, no_discovery = false, loopback_only = false;
    fs::path destination;
    std::vector<fs::path> files;
    std::uint16_t port = 45679;
};

// Only one-shot senders own stdout in JSON mode. Keep all strings on an
// allowlist: error messages, transfer IDs, credentials and paths are private.
struct SendResult {
    bool json = false, clipboard = false;
    std::string_view status = "invalid_arguments";
    std::optional<std::size_t> file_count;
    std::optional<std::uint64_t> total_bytes;

    void parseFlag(std::vector<std::string>& args)
    {
        const auto end = std::find(args.begin(), args.end(), "--");
        const auto firstRemoved = std::remove(args.begin(), end, "--json");
        const auto count = end - firstRemoved;
        if (!count) return;
        args.erase(firstRemoved, end);
        if (args.empty() || (args.front() != "--send" && args.front() != "--clipboard"))
            throw std::runtime_error("--json 仅支持 --send 或 --clipboard，文件名请放在 -- 之后");
        json = true;
        clipboard = args.front() == "--clipboard";
        if (count != 1) throw UsageError("--json 只能指定一次");
    }

    int finish(const TransferRecord& record)
    {
        if (record.status == "ok") status = "ok";
        else if (record.status == "partial") status = "partial";
        else if (record.status == "unconfirmed") status = "unconfirmed";
        else status = "failed";
        // The CLI reads at most chunkSize+1 bytes. For a larger clipboard or
        // an incomplete file manifest there is no trustworthy total.
        if ((clipboard && record.clipboard && record.total_bytes <= chunkSize) ||
            (!clipboard && !record.transfer_id.empty()))
            total_bytes = record.total_bytes;
        return status == "ok" ? 0 : 1;
    }

    void print() const
    {
        const bool ok = status == "ok";
        const char* confirmation = ok ? "confirmed" : status == "unconfirmed" ? "unknown" : "none";
        std::cout << "{\"version\":1,\"kind\":\"" << (clipboard ? "clipboard" : "files")
                  << "\",\"ok\":" << (ok ? "true" : "false") << ",\"status\":\"" << status
                  << "\",\"confirmation\":\"" << confirmation << "\",\"file_count\":"
                  << (file_count ? std::to_string(*file_count) : "null") << ",\"total_bytes\":"
                  << (total_bytes ? std::to_string(*total_bytes) : "null") << "}\n";
    }
};

// Reject bad invocations before loading (and possibly creating) settings/history.
Arguments validate(const std::string& command, const std::vector<std::string>& args)
{
    Arguments result;
    if (command == "--listen") {
        bool options = true;
        for (std::size_t i = 1; i < args.size(); ++i) {
            const auto& value = args[i];
            if (options && value == "--") options = false;
            else if (options && value == "--accept" && !result.accept) result.accept = true;
            else if (options && value == "--framed" && !result.framed) result.framed = true;
            else if (options && value == "--no-discovery" && !result.no_discovery) result.no_discovery = true;
            else if (options && value == "--loopback-only" && !result.loopback_only) result.loopback_only = true;
            else if (value.empty() || (options && value.front() == '-') || !result.destination.empty())
                throw std::runtime_error("--listen [--accept] [--framed] [--no-discovery] [--loopback-only] [--] [DESTINATION]");
            else result.destination = fs::u8path(value);
        }
    } else if (command == "--send" || command == "--clipboard") {
        if (args.size() < 3 || (command == "--clipboard" && args.size() != 3) ||
            !Discovery::isPeerAddress(args[1]))
            throw UsageError("请指定有效的对端 IPv4 地址和端口");
        result.port = parsePort(args[2]);
        if (command == "--send") {
            const bool literal = args.size() > 3 && args[3] == "--";
            const std::size_t first = literal ? 4 : 3;
            if (args.size() == first || args.size() - first > maxFiles)
                throw UsageError("--send IP PORT [--json] [--] FILE...");
            result.files.reserve(args.size() - first);
            for (std::size_t i = first; i < args.size(); ++i) {
                if (args[i].empty() || (!literal && args[i].front() == '-'))
                    throw UsageError("文件名不能为空，以 - 开头的文件名请放在 -- 之后");
                result.files.push_back(fs::u8path(args[i]));
            }
        }
    } else if (command == "--discover") {
        if (args.size() > 3 || (args.size() > 1 &&
            (args[1].empty() || args[1].front() == '-' || args[1].size() > 255)))
            throw std::runtime_error("--discover [NAME] [PORT]");
        if (args.size() > 2) result.port = parsePort(args[2]);
    } else if (command == "--version" || command == "--help" || command == "-h" ||
               command == "--selftest" || command == "--generate-key" ||
               command == "--set-key" || command == "--history") {
        if (args.size() > 1) throw std::runtime_error(command + " 不接受参数，使用 --help 查看用法");
    } else throw std::runtime_error("未知命令，使用 --help 查看用法");
    return result;
}

int run(const std::vector<std::string>& args, SendResult& result)
{
    const std::string command = args.empty() ? "--help" : args[0];
    const auto options = validate(command, args);
    result.file_count = options.files.size();
    result.status = "preflight_error";
    if (command == "--version") {
        std::cout << "lsx-transfer " << LSX_TRANSFER_VERSION << '\n';
        return 0;
    }
    if (command == "--selftest") {
        selftest();
        return 0;
    }
    if (command == "--help" || command == "-h") {
        std::cout <<
            "lsx-transfer-cli --version | --selftest | --discover [NAME] [PORT]\n"
            "                 --generate-key | --set-key (stdin) | --history\n"
            "                 --listen [--accept] [--framed] [--no-discovery] [--loopback-only] [--] [DESTINATION]\n"
            "                 stdout: UTF-8 + LF; --framed: 4-byte big-endian length + UTF-8\n"
            "                 --send IP PORT [--json] [--] FILE... | --clipboard IP PORT [--json] (UTF-8 stdin)\n"
            "                 --json: one send result on stdout; diagnostics on stderr; do not auto-retry unconfirmed\n";
        return 0;
    }

    if (command == "--discover") {
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        DeviceInfo self{"probe-" + randomId(), args.size() > 1 ? args[1] : hostName(), "",
                        options.port, 0};
        std::set<std::string> seen;
        std::atomic<bool> outputFailed{false};
        Discovery discovery;
        discovery.start(self, [&](const DeviceInfo& peer) {
            if (seen.insert(peer.device_id).second) {
                std::cout << peer.name << " " << peer.ip << ":" << peer.tcp_port
                          << (isDiscoveryProbe(peer.device_id) ? " [仅发现]" : " [接收状态未验证]")
                          << std::endl;
                if (!std::cout) outputFailed = true;
            }
        });
        while (!interrupted && discovery.running() && !outputFailed)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (outputFailed) throw std::runtime_error("设备列表写入标准输出失败");
        if (!interrupted) throw std::runtime_error("设备发现停止：" + discovery.status().error);
        return 0;
    }

    const auto path = Settings::configPath();
    auto settings = Settings::load(path);
    if (command == "--generate-key" || command == "--set-key") {
        if (command == "--generate-key") {
            settings.transfer.key = randomBytes(32);
        } else {
            // A 32-byte key is 44 Base64 characters; allow CR before LF.
            // Preserve embedded NULs so the canonical decoder can reject them.
            char line[44 + 2];
            if (!std::cin.getline(line, sizeof(line)) || std::ferror(stdin))
                throw std::runtime_error("读取共享密钥失败，请输入 44 字符的标准 Base64");
            const auto length = std::cin.gcount() - (std::cin.eof() ? 0 : 1);
            std::string key(line, static_cast<std::size_t>(length));
            if (!key.empty() && key.back() == '\r') key.pop_back();
            settings.transfer.key = keyFromBase64(key);
        }
        settings.save(path);
        if (command == "--generate-key") {
            std::cout << keyToBase64(settings.transfer.key) << '\n';
            flushOutput("共享密钥已保存，但标准输出写入失败。请在同一配置的图形界面设置中显示或复制密钥。");
        }
        return 0;
    }

    if (command == "--send" && settings.transfer.transport == FileTransport::Hruft) {
        if (!hruftAvailable())
            throw std::runtime_error("当前构建未包含 HRUFT，请在设置中选择 TCP 或将 transport 改为 tcp");
        if (options.port == Discovery::kDiscoveryPort)
            throw std::runtime_error("UDP 45678 用于设备发现，请改用 TCP 或指定其他传输端口");
    }
    if (command != "--history" && settings.transfer.key.empty())
        throw std::runtime_error("请先用 --generate-key 或 --set-key 配置共享密钥");
    History history(settings.history_path);
    if (command == "--history") {
        for (const auto& record : history.list()) {
            std::cout << record.started_at << '\t' << record.direction << '\t' << record.status << '\t'
                      << record.peer_name << '\t' << record.peer_ip << '\t' << record.file_count << '\t'
                      << record.total_bytes << '\t' << record.error << '\n';
        }
        return 0;
    }

    std::mutex output;
    std::atomic<bool> outputFailed{false};
    TransferCallbacks callbacks;
    auto nextProgress = (std::chrono::steady_clock::time_point::min)();
    callbacks.progress = [&](const TransferRecord& record, std::uint64_t progress) {
        std::lock_guard<std::mutex> lock(output);
        // Scripts need a final result, not an unbuffered write for every ACK.
        // Keep the first and final samples and the legacy progress cadence.
        if (result.json && progress < record.total_bytes) {
            const auto now = std::chrono::steady_clock::now();
            if (now < nextProgress) return;
            nextProgress = now + std::chrono::milliseconds(100);
        }
        std::fprintf(stderr, "%s %llu/%llu\n", record.direction.c_str(),
                     static_cast<unsigned long long>(progress),
                     static_cast<unsigned long long>(record.total_bytes));
        std::fflush(stderr);
    };
    callbacks.finished = [&](const TransferRecord& record) {
        bool saved = true;
        try {
            history.add(record);
        } catch (...) {
            saved = false; // Persistence is separate from the peer's confirmation.
        }
        std::lock_guard<std::mutex> lock(output);
        std::cerr << record.direction << ' ' << record.status;
        if (!result.json && !record.error.empty()) std::cerr << " " << record.error;
        std::cerr << '\n';
        if (!saved) std::cerr << "历史记录写入失败，不影响上述传输结果\n";
    };
    callbacks.clipboard = [&](const DeviceInfo&, const std::string& text) {
        std::lock_guard<std::mutex> lock(output);
        try {
            writeClipboard(text, options.framed);
        } catch (...) {
            outputFailed = true;
            throw; // TransferManager catches this and rejects the pending clipboard.
        }
    };
    callbacks.accept = [&](const ReceiveRequest&) { return settings.auto_accept; };

    if (command == "--listen") {
        if (options.accept) settings.auto_accept = true;
        if (options.loopback_only) settings.transfer.loopback_only = true;
        if (!options.destination.empty()) settings.destination = options.destination;
#ifdef _WIN32
        if (_setmode(_fileno(stdout), _O_BINARY) == -1)
            throw std::runtime_error("无法设置标准输出为二进制模式");
#endif
        if (settings.device.tcp_port == Discovery::kDiscoveryPort)
            std::cerr << "端口 45678 已用于设备发现，本机仅接收 TCP，请在设置中更改传输端口。\n";
        if (!settings.auto_accept)
            std::cerr << "自动接收已关闭。CLI 接收请显式指定 --accept 或设置 auto_accept。\n";
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        TransferManager receiver(settings.device, settings.transfer, callbacks);
        receiver.listen(settings.destination);
        Discovery discovery;
        bool discovering = false;
        if (!options.no_discovery && !settings.transfer.loopback_only) {
            try {
                discovery.start(settings.device, [](const DeviceInfo&) {});
                discovering = true;
            } catch (const std::exception& error) {
                std::cerr << "设备发现不可用，仍可 IP 直连：" << error.what() << '\n';
            }
        }
        auto weak = receiver.weakListening();
        std::cerr << "Listening " << receiver.port() << (weak ? " TCP/UDT" : " TCP") << std::endl;
        while (!interrupted && receiver.listening() && !outputFailed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (discovering && !discovery.running()) {
                discovering = false;
                std::cerr << "设备发现停止，仍可 IP 直连：" << discovery.status().error << '\n';
            }
            if (const bool current = receiver.weakListening(); current != weak) {
                weak = current;
                std::cerr << (weak ? "UDT 已就绪\n" : "UDT 不可用\n");
            }
        }
        if (!interrupted && !outputFailed)
            throw std::runtime_error("TCP 监听停止：" + receiver.listenerError());
        discovery.stop();
        receiver.stop();
        if (outputFailed) throw std::runtime_error("剪贴板标准输出失败，监听已停止");
        return 0;
    }

    DeviceInfo peer{"", args[1], args[1], options.port, 0};
    TransferManager sender(settings.device, settings.transfer, callbacks);
    if (command == "--send")
        return result.finish(sender.sendFiles(peer, options.files));
    return result.finish(sender.sendClipboard(peer, readClipboard()));
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8);
#elif defined(SIGPIPE)
        std::signal(SIGPIPE, SIG_IGN); // Report broken stdout before acknowledging a transfer.
#endif
        std::cerr.tie(nullptr); // Background diagnostics must not flush a concurrent clipboard write.
        std::vector<std::string> args;
        if (argc > 1) args.reserve(static_cast<std::size_t>(argc - 1));
        for (int i = 1; i < argc; ++i) {
#ifdef _WIN32
            args.push_back(fs::path(argv[i]).u8string());
#else
            args.emplace_back(argv[i]);
#endif
        }
        SendResult result;
        int code = 1;
        try {
            result.parseFlag(args);
            code = run(args, result);
        } catch (const UsageError& error) {
            std::cerr << error.what() << '\n';
        } catch (const std::exception&) {
            if (!result.json) throw;
            std::cerr << (result.status == "invalid_arguments"
                         ? "发送参数无效，使用 --help 查看用法\n"
                         : "发送准备失败，请检查配置、共享密钥、传输模式和输入\n");
        }
        if (result.json) {
            result.print();
            flushOutput(code == 0 ? "传输已确认，但 JSON 写入失败，请勿重复发送"
                                  : "JSON 写入失败，请核实接收结果后再决定是否重试");
        } else flushOutput();
        return code;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
