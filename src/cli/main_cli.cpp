#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/History.h"
#include "core/Settings.h"
#include "core/Transfer.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <csignal>
#include <iostream>
#include <mutex>
#include <set>
#include <stdexcept>

using namespace lsx::transfer;
namespace fs = std::filesystem;
namespace {

volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }

void waitForSignal()
{
    while (!interrupted) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

std::uint16_t parsePort(const std::string& text)
{
    std::size_t end = 0;
    const auto value = std::stoul(text, &end);
    if (end != text.size() || value == 0 || value > 65535)
        throw std::runtime_error("端口必须在 1–65535 之间");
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

int run(const std::vector<std::string>& args)
{
    const std::string command = args.empty() ? "--help" : args[0];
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
            "                 --listen [--accept] [DESTINATION]\n"
            "                 --send IP PORT FILE... | --clipboard IP PORT (UTF-8 stdin)\n";
        return 0;
    }

    if (command == "--discover") {
        if (args.size() > 3) throw std::runtime_error("--discover [NAME] [PORT]");
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        DeviceInfo self{randomId(), args.size() > 1 ? args[1] : hostName(), "",
                        static_cast<std::uint16_t>(args.size() > 2 ? parsePort(args[2]) : 45679), 0};
        std::set<std::string> seen;
        Discovery discovery;
        discovery.start(self, [&](const DeviceInfo& peer) {
            if (seen.insert(peer.device_id).second)
                std::cout << peer.name << " " << peer.ip << ":" << peer.tcp_port << std::endl;
        });
        waitForSignal();
        return 0;
    }

    const auto path = Settings::configPath();
    auto settings = Settings::load(path);
    if (command == "--generate-key" || command == "--set-key") {
        if (args.size() != 1) throw std::runtime_error("请通过标准输入提供共享密钥");
        if (command == "--generate-key") {
            settings.transfer.key = randomBytes(32);
        } else {
            std::string key;
            std::getline(std::cin, key);
            if (!key.empty() && key.back() == '\r') key.pop_back();
            settings.transfer.key = keyFromBase64(key);
        }
        settings.save(path);
        if (command == "--generate-key") std::cout << keyToBase64(settings.transfer.key) << '\n';
        return 0;
    }

    if (command != "--listen" && command != "--history" && command != "--send" &&
        command != "--clipboard") throw std::runtime_error("未知命令，使用 --help 查看用法");
    History history(settings.history_path);
    if (command == "--history") {
        if (args.size() != 1) throw std::runtime_error("--history 不接受参数");
        for (const auto& record : history.list()) {
            std::cout << record.started_at << '\t' << record.direction << '\t' << record.status << '\t'
                      << record.peer_name << '\t' << record.peer_ip << '\t' << record.file_count << '\t'
                      << record.total_bytes << '\t' << record.error << '\n';
        }
        return 0;
    }

    if (settings.transfer.key.empty())
        throw std::runtime_error("请先用 --generate-key 或 --set-key 配置共享密钥");
    std::mutex output;
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord& record, std::uint64_t progress) {
        std::lock_guard<std::mutex> lock(output);
        std::cerr << record.direction << ' ' << progress << '/' << record.total_bytes << '\n';
    };
    callbacks.finished = [&](const TransferRecord& record) {
        history.add(record);
        std::lock_guard<std::mutex> lock(output);
        std::cerr << record.direction << ' ' << record.status;
        if (!record.error.empty()) std::cerr << " " << record.error;
        std::cerr << '\n';
    };
    callbacks.clipboard = [&](const DeviceInfo&, const std::string& text) {
        std::lock_guard<std::mutex> lock(output);
        std::cout << text << std::endl;
    };
    callbacks.accept = [&](const ReceiveRequest&) { return settings.auto_accept; };

    if (command == "--listen") {
        bool hasDestination = false;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--accept") settings.auto_accept = true;
            else if (!hasDestination) {
                settings.destination = fs::u8path(args[i]);
                hasDestination = true;
            } else throw std::runtime_error("--listen [--accept] [DESTINATION]");
        }
        if (!settings.auto_accept)
            std::cerr << "自动接收已关闭。CLI 接收请显式指定 --accept 或设置 auto_accept。\n";
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        TransferManager receiver(settings.device, settings.transfer, callbacks);
        receiver.listen(settings.destination);
        Discovery discovery;
        discovery.start(settings.device, [](const DeviceInfo&) {});
        std::cout << "Listening " << receiver.port() << (receiver.weakListening() ? " TCP/UDT" : " TCP")
                  << std::endl;
        waitForSignal();
        return 0;
    }

    if ((command == "--send" && args.size() < 4) || (command == "--clipboard" && args.size() != 3))
        throw std::runtime_error("请指定对端 IPv4 和端口，发送文件时还需指定文件路径");
    DeviceInfo peer{"", args[1], args[1], parsePort(args[2]), 0};
    TransferManager sender(settings.device, settings.transfer, callbacks);
    if (command == "--send") {
        std::vector<fs::path> files;
        for (std::size_t i = 3; i < args.size(); ++i) files.push_back(fs::u8path(args[i]));
        return sender.sendFiles(peer, files).status == "ok" ? 0 : 1;
    }
    std::string text;
    text.resize(chunkSize + 1);
    std::cin.read(text.data(), text.size());
    text.resize(static_cast<std::size_t>(std::cin.gcount()));
    return sender.sendClipboard(peer, text).status == "ok" ? 0 : 1;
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
#endif
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i) {
#ifdef _WIN32
            args.push_back(fs::path(argv[i]).u8string());
#else
            args.emplace_back(argv[i]);
#endif
        }
        return run(args);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
