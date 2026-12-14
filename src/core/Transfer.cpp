#include "core/Transfer.h"

#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/DiagnosticDetail.h"
#include "core/FilePath.h"
#include "core/ReceiveLock.h"
#include "core/TcpSocket.h"
#ifdef LSX_TRANSFER_WITH_UDT
#include "core/UdtSocket.h"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <variant>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace lsx::transfer {
namespace fs = std::filesystem;
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t macSize = frameTagSize;
constexpr auto frameTimeout = std::chrono::seconds(90);
constexpr std::size_t maxWindow = 8;
using detail::nonceSize;
using detail::handshakeTimeout;
using detail::PeerRejected;

#ifdef LSX_TRANSFER_WITH_UDT
using WireSocket = std::variant<TcpSocket, UdtSocket>;
#else
using WireSocket = std::variant<TcpSocket>;
#endif

// A normal anonymous probe ends after Challenge, before sending a single
// byte of the authenticated identity frame. A partial frame is still an error.
struct EndOfProbe {};

struct MacMismatch : std::runtime_error {
    MacMismatch() : std::runtime_error("认证失败，请核对共享密钥") {}
};

class Channel {
public:
    Channel(WireSocket socket, const Bytes& key, bool sender, const std::atomic<bool>* cancel)
        : socket_(std::move(socket)), cancel_(cancel)
    {
        const auto nonce = randomBytes(nonceSize);
        Bytes transcript;
        if (sender) {
            rawSend(MsgType::Hello, nonce);
            auto reply = rawRead(nonceSize, handshakeDeadline_);
            if (reply.type != MsgType::Challenge || reply.payload.size() != nonceSize)
                throw std::runtime_error("TCP 握手响应无效");
            transcript = nonce;
            transcript.insert(transcript.end(), reply.payload.begin(), reply.payload.end());
        } else {
            auto hello = rawRead(nonceSize, handshakeDeadline_);
            if (hello.type != MsgType::Hello || hello.payload.size() != nonceSize)
                throw std::runtime_error("TCP 握手请求无效");
            rawSend(MsgType::Challenge, nonce);
            transcript = std::move(hello.payload);
            transcript.insert(transcript.end(), nonce.begin(), nonce.end());
        }
        const std::string label = "lsx-transfer session v1";
        transcript.insert(transcript.end(), label.begin(), label.end());
        transcript.push_back(1);
        const auto outbound = authenticate(key, transcript);
        transcript.back() = 2;
        const auto inbound = authenticate(key, transcript);
        sendKey_ = sender ? outbound : inbound;
        receiveKey_ = sender ? inbound : outbound;
        transcript.back() = 3;
        chunk_key = authenticate(key, transcript);
    }

    void send(MsgType type, const Bytes& data = {})
    {
        if (data.size() > maxFrameSize - macSize) throw std::runtime_error("帧超过最大大小");
        const auto mac = tag(sendKey_, sent_++, type, data);
        rawSend(type, data, &mac);
    }

    Frame read(Clock::time_point deadline = Clock::now() + frameTimeout)
    {
        auto frame = rawRead(maxFrameSize, deadline);
        if (frame.payload.size() < macSize) throw std::runtime_error("认证帧长度无效");
        std::array<std::uint8_t, macSize> observed;
        std::copy_n(frame.payload.end() - macSize, macSize, observed.begin());
        frame.payload.resize(frame.payload.size() - macSize);
        const auto expected = tag(receiveKey_, received_++, frame.type, frame.payload);
        if (!verifyMac(expected, observed.data())) throw MacMismatch();
        if (frame.type == MsgType::Error) throw PeerRejected(peerErrorText(frame.payload));
        return frame;
    }

    Frame expect(MsgType type)
    {
        auto frame = type == MsgType::Hello ? read(handshakeDeadline_) : read();
        while ((type == MsgType::OfferAck || type == MsgType::Complete) &&
               frame.type == MsgType::Verifying && frame.payload.empty())
            frame = read(); // 验证进度重新开始空闲计时。
        if (frame.type != type) throw std::runtime_error("收到意外的消息类型");
        return frame;
    }

    void expectComplete()
    {
        if (!expect(MsgType::Complete).payload.empty())
            throw std::runtime_error("完成消息无效");
    }

    Bytes chunk_key;

private:
    static Bytes tag(const Bytes& key, std::uint64_t sequence, MsgType type, const Bytes& payload)
    {
        return authenticate(key, frameMacInput(type, payload, sequence));
    }

    void rawSend(MsgType type, const Bytes& data, const Bytes* mac = nullptr)
    {
        const auto bytes = mac ? encodeTaggedFrame(type, data, *mac) : encodeFrame(type, data);
        const auto deadline = type == MsgType::Hello || type == MsgType::Challenge
                            ? handshakeDeadline_ : Clock::now() + frameTimeout;
        std::visit([&](const auto& socket) { socket.writeUntil(bytes, cancel_, deadline); }, socket_);
    }

    Frame rawRead(std::size_t limit, Clock::time_point deadline)
    {
        Frame frame;
        std::uint32_t size = 0;
        const auto read = [&](std::size_t length) {
            return std::visit([&](const auto& socket) { return socket.readUntil(length, cancel_, deadline); }, socket_);
        };
        Bytes header;
        try {
            header = read(frameHeaderSize);
        } catch (const detail::TcpError& error) {
            if (error.fault == detail::TcpFault::Closed && limit == maxFrameSize &&
                sent_ == 0 && received_ == 0)
                throw EndOfProbe{};
            throw;
        }
        if (!decodeHeader(header, frame.type, size) || size > limit)
            throw std::runtime_error("传输帧头无效");
        frame.payload = read(size);
        return frame;
    }

    // 从连接建好起，随机数交换和带认证的身份帧共用一个握手期限。
    const Clock::time_point handshakeDeadline_ = Clock::now() + handshakeTimeout;
    WireSocket socket_;
    const std::atomic<bool>* cancel_;
    Bytes sendKey_, receiveKey_;
    std::uint64_t sent_ = 0, received_ = 0;
};

std::string digestId(const Offer& offer, const std::string& sender)
{
    return sha256Text(encodeOfferWithId(offer, sender));
}

bool isDigest(const std::string& text)
{
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string normalizedFileName(const std::string& name)
{
    if (name.empty() || name.size() > 1024 || name == "." || name == ".." ||
        name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("/\\:*?\"<>|") != std::string::npos)
        throw std::runtime_error("文件名无效：" + name);
    auto lower = name;
    for (auto& character : lower) {
        if (static_cast<unsigned char>(character) < 32) throw std::runtime_error("文件名含控制字符");
        if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
    }
    auto stem = lower.substr(0, lower.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" || stem == "conin$" || stem == "conout$" ||
        (stem.size() == 4 && (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt") &&
         stem[3] >= '0' && stem[3] <= '9'))
        throw std::runtime_error("文件名为系统保留名称：" + name);
#ifdef _WIN32
    const auto wide = fs::u8path(lower).wstring();
    const auto size = static_cast<int>(wide.size());
    const int needed = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, wide.data(), size,
                                     nullptr, 0, nullptr, nullptr, 0);
    if (needed <= 0) throw std::runtime_error("文件名编码无效：" + name);
    std::wstring folded(needed, L'\0');
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, wide.data(), size,
                      folded.data(), needed, nullptr, nullptr, 0) != needed)
        throw std::runtime_error("文件名大小写转换失败：" + name);
    return fs::path(folded).u8string();
#else
    return lower;
#endif
}

void validateFileNames(const Offer& offer)
{
    if (offer.files.empty() || offer.files.size() > maxFiles)
        throw std::runtime_error("文件清单数量无效");
    std::set<std::string> names;
    for (const auto& file : offer.files) {
        if (!names.insert(normalizedFileName(file.rel_path)).second)
            throw std::runtime_error("文件清单含同名文件，请先重命名或分批发送");
    }
}

Offer prepareSelection(const std::vector<fs::path>& paths)
{
    if (paths.empty() || paths.size() > maxFiles) throw std::runtime_error("请选择需要发送的文件");
    Offer offer;
    offer.files.reserve(paths.size());
    for (const auto& path : paths)
        offer.files.push_back({ioPath(path).filename().u8string(), 0, {}});
    validateFileNames(offer);
    checkOfferBudget(offer.files);
    return offer;
}

void validateFileData(const Offer& offer)
{
    std::uint64_t total = 0;
    for (const auto& file : offer.files) {
        if (!isDigest(file.sha256) ||
            file.size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - total)
            throw std::runtime_error("清单大小或 SHA256 无效");
        total += file.size;
    }
    if (total != offer.total_bytes) throw std::runtime_error("清单总大小不匹配");
}

void checkCancelled(const std::atomic<bool>* cancel)
{
    if (cancel && *cancel) throw std::runtime_error("传输已取消");
}

void checkDestination(const DeviceInfo& peer)
{
    if (!peer.tcp_port || !Discovery::isPeerAddress(peer.ip))
        throw std::runtime_error("请输入有效的 IPv4 地址和端口");
}

void beginRecord(TransferRecord& record, const DeviceInfo& peer, const char* direction)
{
    record.direction = direction;
    record.peer_name = peer.name;
    record.peer_ip = peer.ip;
    record.status = "failed";
    record.started_at = nowMs();
    record.id = randomId();
}

void applyOffer(TransferRecord& record, const Offer& offer)
{
    record.transfer_id = offer.transfer_id;
    record.file_count = offer.files.size();
    record.total_bytes = offer.total_bytes;
    if (!offer.files.empty()) record.display_name = offer.files.front().rel_path;
}

void notifyFinished(const TransferCallbacks& callbacks, TransferRecord& record)
{
    record.finished_at = nowMs();
    if (!callbacks.finished) return;
    try {
        callbacks.finished(record);
    } catch (...) {
        std::fputs("传输结果回调失败\n", stderr);
    }
}

// 明确拒绝和丢失最终回复不同；后者不代表对端没有完成本地应用。
void awaitCommit(Channel& channel, TransferRecord& record)
{
    try {
        channel.expectComplete();
    } catch (const PeerRejected&) {
        throw;
    } catch (...) {
        record.status = "unconfirmed";
        throw;
    }
    record.status = "ok";
}

// 不同时长期持有最多 10000 个文件句柄。摘要和发送分阶段打开路径，
// 每次越过阶段边界时检查身份、大小和写入时间；这不是强一致快照。
struct SourceFile {
    fs::path path;
    std::uintmax_t size;
    fs::file_time_type modified;
    std::pair<std::uint64_t, std::uint64_t> identity;

    static std::pair<std::uint64_t, std::uint64_t> identify(const fs::path& path)
    {
#ifdef _WIN32
        const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION info{};
            const auto ok = GetFileInformationByHandle(handle, &info);
            CloseHandle(handle);
            if (ok) return {info.dwVolumeSerialNumber,
                (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow};
        }
#else
        struct stat info{};
        if (::stat(path.c_str(), &info) == 0) return {info.st_dev, info.st_ino};
#endif
        throw std::runtime_error("无法读取源文件标识：" + path.u8string());
    }

    explicit SourceFile(fs::path resolved)
        : path(std::move(resolved)), size(fs::file_size(path)),
          modified(fs::last_write_time(path)), identity(identify(path)) {}

    // 大文件若持续增长，在读完整个文件之前就中止；避免每块都访问元数据。
    void checkPeriodically(Clock::time_point& next) const
    {
        const auto now = Clock::now();
        if (now < next) return;
        check();
        next = now + std::chrono::seconds(1);
    }

    void check() const
    {
        if (size != fs::file_size(path) || modified != fs::last_write_time(path) ||
            identity != identify(path))
            throw std::runtime_error("源文件已改变，请待写入完成后重新发送：" + path.u8string());
    }
};

// 目录只在清单内所有文件校验通过后一次性发布。
class IncomingFiles {
public:
    IncomingFiles(const fs::path& root, const Offer& offer, std::function<void()> onVerify)
        : offer_(offer), stage_(root / (".partial-" + offer.transfer_id)),
          final_(root / offer.transfer_id), lock_(lockPath(root, offer.transfer_id)),
          onVerify_(std::move(onVerify))
    {
        if (fs::exists(fs::symlink_status(final_))) {
            if (!fs::is_directory(fs::symlink_status(final_)))
                throw std::runtime_error("目标路径已被占用");
            published_ = true;
            return;
        }
        if (fs::symlink_status(stage_).type() == fs::file_type::not_found)
            fs::create_directory(stage_);
        if (!fs::is_directory(fs::symlink_status(stage_)))
            throw std::runtime_error("接收暂存目录无效");
#ifndef _WIN32
        fs::permissions(stage_, fs::perms::owner_all, fs::perm_options::replace);
#endif
    }

    OfferAck offsets()
    {
        OfferAck ack;
        ack.offsets.reserve(offer_.files.size());
        for (const auto& entry : offer_.files) {
            // 创建文件、读取元数据和空文件校验都可能没有 SHA 数据块回调。
            onVerify_();
            if (published_) {
                checkPublishedPath(entry);
                ack.offsets.push_back(entry.size);
                continue;
            }
            const auto path = stage_ / fs::u8path(entry.rel_path);
            const auto status = fs::symlink_status(path);
            if (status.type() == fs::file_type::not_found) {
                std::ofstream empty(path, std::ios::binary);
                if (!empty) throw detail::ReceiveFileError("无法创建接收文件");
                empty.close();
                if (!empty) throw detail::ReceiveFileError("接收文件关闭失败");
                ack.offsets.push_back(0);
                continue;
            }
            checkRegular(path);
            auto size = fs::file_size(path);
            if (size > entry.size || (size == entry.size && sha256File(path, onVerify_) != entry.sha256)) {
                fs::resize_file(path, 0);
                size = 0;
            }
            ack.offsets.push_back(size);
        }
        return ack;
    }

    void receive(Channel& channel, const OfferAck& ack, bool encrypt, TransferRecord& record,
                 const TransferCallbacks& callbacks)
    {
        std::uint64_t processed = 0;
        for (auto offset : ack.offsets) processed += offset;
        if (callbacks.progress) callbacks.progress(record, processed);
        for (std::size_t i = 0; i < offer_.files.size(); ++i) {
            const auto& entry = offer_.files[i];
            auto offset = ack.offsets[i];
            if (offset == entry.size) continue;
            const auto path = stage_ / fs::u8path(entry.rel_path);
            std::ofstream output(path, std::ios::binary | std::ios::app);
            if (!output) throw detail::ReceiveFileError("无法打开接收文件");
            while (offset < entry.size) {
                Chunk chunk;
                if (!decode(channel.expect(MsgType::DataChunk).payload, chunk) ||
                    chunk.transfer_id != offer_.transfer_id || chunk.rel_path != entry.rel_path ||
                    chunk.offset != offset || chunk.raw_size > entry.size - offset)
                    throw std::runtime_error("数据块与接收清单不匹配");
                auto raw = unpackChunk(chunk, channel.chunk_key, encrypt);
                output.write(reinterpret_cast<const char*>(raw.data()), raw.size());
                output.flush();
                if (!output) {
                    output.close();
                    std::error_code ec;
                    fs::resize_file(path, offset, ec);
                    if (ec) throw detail::ReceiveFileError("接收文件写入失败，无法恢复已确认长度");
                    throw detail::ReceiveFileError("接收文件写入失败");
                }
                offset += raw.size();
                processed += raw.size();
                channel.send(MsgType::ChunkAck, encode(ChunkAck{offset}));
                if (callbacks.progress) callbacks.progress(record, processed);
            }
            output.close();
            if (!output) throw detail::ReceiveFileError("接收文件关闭失败");
        }
    }

    void publish()
    {
        if (published_) {
            // 偏移应答不是交付证明。已有文件可能在握手或进度回调期间被编辑；
            // 把完整摘要校验放到收到 Complete 后，只读核对，不截断用户文件。
            if (!fs::is_directory(fs::symlink_status(final_)))
                throw detail::PublishedConflict();
            for (const auto& entry : offer_.files) {
                onVerify_();
                if (sha256File(checkPublishedPath(entry), onVerify_) != entry.sha256)
                    throw detail::PublishedConflict();
            }
            return;
        }
        for (const auto& entry : offer_.files) {
            onVerify_();
            auto path = stage_ / fs::u8path(entry.rel_path);
            checkRegular(path);
            if (fs::file_size(path) != entry.size || sha256File(path, onVerify_) != entry.sha256) {
                fs::resize_file(path, 0);
                throw std::runtime_error("接收文件 SHA256 不匹配，请重试：" + entry.rel_path);
            }
        }
        // 校验的是清单，重命名的却是整个目录。发布前再次核对实际内容；
        // 若有同步工具等留下的条目则保留现场，不删除它们或改动已发布目录。
        std::set<std::string> missing;
        for (const auto& file : offer_.files) missing.insert(file.rel_path);
        for (const auto& item : fs::directory_iterator(stage_)) {
            onVerify_();
            if (!missing.erase(item.path().filename().u8string()))
                throw std::runtime_error("暂存目录有清单外的条目，已保留目录，请检查后重试");
            checkRegular(item.path());
        }
        if (!missing.empty()) throw std::runtime_error("暂存目录缺少清单文件，请重试");
        if (fs::exists(fs::symlink_status(final_))) throw std::runtime_error("目标目录已存在");
        onVerify_();
        fs::rename(stage_, final_);
    }

private:
    static void checkRegular(const fs::path& path)
    {
        if (!fs::is_regular_file(fs::symlink_status(path)) || fs::hard_link_count(path) != 1)
            throw std::runtime_error("接收文件路径无效");
    }

    fs::path checkPublishedPath(const FileEntry& entry) const
    {
        const auto path = final_ / fs::u8path(entry.rel_path);
        if (!fs::is_regular_file(fs::symlink_status(path)) || fs::hard_link_count(path) != 1 ||
            fs::file_size(path) != entry.size)
            throw detail::PublishedConflict();
        return path;
    }

    static fs::path lockPath(const fs::path& root, const std::string& id)
    {
        const auto directory = root / ".lsx-transfer-locks";
        fs::create_directory(directory);
        if (!fs::is_directory(fs::symlink_status(directory)))
            throw std::runtime_error("接收批次锁目录无效");
        return directory / id;
    }

    const Offer& offer_;
    fs::path stage_, final_;
    ReceiveLock lock_;
    std::function<void()> onVerify_;
    bool published_ = false;
};

} // namespace

struct TransferManager::Impl {
    Impl(DeviceInfo device, TransferOptions settings, TransferCallbacks events)
        : self(std::move(device)), boundPort(self.tcp_port), options(std::move(settings)),
          callbacks(std::move(events))
    {
        if (options.key.size() != 32 || options.block_size == 0 || options.block_size > chunkSize ||
            options.max_parallel == 0 || options.max_parallel > 32)
            throw std::runtime_error("传输配置无效，请设置 32 字节共享密钥");
        if (options.tcp_window == 0 || options.tcp_window > maxWindow)
            throw std::runtime_error("TCP 发送窗口必须为 1 至 8 块");
    }

    BindScope bindScope() const
    {
        return options.loopback_only ? BindScope::Loopback : BindScope::All;
    }

    DeviceInfo identity() const
    {
        auto result = self;
        result.tcp_port = boundPort;
        return result;
    }

    void notifyAuthFailure()
    {
        {
            std::lock_guard<std::mutex> guard(authMutex);
            const auto now = Clock::now();
            if (now < nextNotice) return;
            nextNotice = now + std::chrono::seconds(15);
        }
        // No reply to the remote, no peer identity in this local notification.
        if (!callbacks.authFailure) {
            std::fputs("拒绝传输连接：认证失败，请核对共享密钥\n", stderr);
            return;
        }
        try {
            callbacks.authFailure({false, "auth", "auth_failed", "接收端未通过身份帧的认证校验",
                "请双方私下核对共享密钥和版本。密钥不同或报文异常均可能导致认证失败。"});
        } catch (...) {
            std::fputs("认证提示回调失败\n", stderr);
        }
    }

    void receive(WireSocket socket, DeviceInfo peer)
    {
        std::unique_ptr<Channel> channel;
        TransferRecord record;
        bool authenticated = false;
        bool committed = false;
        detail::FailureContext context{"handshake", !std::holds_alternative<TcpSocket>(socket)};
        try {
            beginRecord(record, peer, "recv");
            channel = std::make_unique<Channel>(std::move(socket), options.key, false, &stop);
            context.stage = "auth";
            DeviceInfo remote;
            if (!decode(channel->expect(MsgType::Hello).payload, remote))
                throw std::runtime_error("对端身份无效");
            authenticated = true;
            // 监听端口来自认证身份，IP 则始终取自实际连接。
            remote.ip = std::move(peer.ip);
            peer = std::move(remote);
            record.peer_name = peer.name;
            channel->send(MsgType::Hello, encode(identity()));
            context.stage = "offer";
            const auto request = channel->read();
            ReceiveRequest pending;
            pending.peer = peer;
            if (request.type == MsgType::Clipboard) {
                record.clipboard = true;
                Chunk chunk;
                if (!request.payload.empty()) {
                    if (!decode(request.payload, chunk) || !chunk.transfer_id.empty() ||
                        !chunk.rel_path.empty() || chunk.offset != 0)
                        throw std::runtime_error("剪贴板数据无效");
                    if (options.encrypt && !chunk.encrypted)
                        throw std::runtime_error("对端未启用加密");
                    pending.offer.total_bytes = chunk.raw_size;
                }
                pending.clipboard = true;
                applyOffer(record, pending.offer);
                if (!callbacks.clipboard || !callbacks.accept || !callbacks.accept(pending))
                    throw std::runtime_error("接收方拒绝剪贴板");
                checkCancelled(&stop);
                context.stage = "transfer";
                Bytes raw;
                if (!request.payload.empty()) raw = unpackChunk(chunk, channel->chunk_key, options.encrypt);
                callbacks.clipboard(peer, std::string(raw.begin(), raw.end()));
            } else {
                if (request.type != MsgType::Offer || !decode(request.payload, pending.offer))
                    throw std::runtime_error("文件清单无效");
                validateFileNames(pending.offer);
                validateFileData(pending.offer);
                const auto& transferId = pending.offer.transfer_id;
                if (!isDigest(transferId) || transferId != digestId(pending.offer, peer.device_id))
                    throw std::runtime_error("传输标识无效");
                applyOffer(record, pending.offer);
                if (!callbacks.accept || !callbacks.accept(pending))
                    throw std::runtime_error("接收方拒绝文件");
                checkCancelled(&stop);
                context.stage = "storage";
                fs::create_directories(destination);
                auto nextUpdate = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                IncomingFiles files(destination, pending.offer, [&] {
                    checkCancelled(&stop);
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= nextUpdate) {
                        channel->send(MsgType::Verifying);
                        nextUpdate = now + std::chrono::seconds(5);
                    }
                });
                const auto ack = files.offsets();
                record.status = "partial";
                context.stage = "transfer";
                channel->send(MsgType::OfferAck, encode(ack));
                files.receive(*channel, ack, options.encrypt, record, callbacks);
                context.stage = "commit";
                channel->expectComplete();
                files.publish();
            }
            // 先记录本地提交，再发送完成通知；通知失败不能改称交付失败。
            context.stage = "commit";
            committed = true;
            channel->send(MsgType::Complete);
            record.status = "ok";
        } catch (const EndOfProbe&) {
            return;
        } catch (...) {
            if (committed) record.status = "committed_unconfirmed";
            try {
                throw;
            } catch (const std::exception& error) {
                record.error = error.what();
                // No stage is open on a read-only comparison with a published
                // batch. A mismatch cannot be resumed by sending more data.
                if (!committed && dynamic_cast<const detail::PublishedConflict*>(&error))
                    record.status = "failed";
                if (authenticated) record.diagnostic = context.describe(record, error);
                else if (dynamic_cast<const MacMismatch*>(&error)) {
                    if (!stop) notifyAuthFailure();
                    return;
                }
            } catch (...) {
                record.error = "接收处理发生未知异常";
            }
            if (channel && authenticated && !committed && !stop) {
                try {
                    channel->send(MsgType::Error, peerErrorPayload(record.error));
                } catch (...) {
                    std::fputs("无法通知对端\n", stderr);
                }
            }
            if (!authenticated && !stop)
                std::fprintf(stderr, "拒绝传输连接：%s\n", record.error.c_str());
        }
        if (authenticated) notifyFinished(callbacks, record);
    }

    static WireSocket connect(const DeviceInfo& peer, FileTransport transport,
                              const std::atomic<bool>* cancel)
    {
        checkCancelled(cancel);
        if (transport == FileTransport::Hruft) {
#ifdef LSX_TRANSFER_WITH_UDT
            return UdtSocket::connectTo(peer, cancel);
#else
            throw std::runtime_error("当前版本未包含 HRUFT 弱网传输");
#endif
        }
        return TcpSocket::connectTo(peer, cancel);
    }

    Channel open(const DeviceInfo& peer, FileTransport transport, const std::atomic<bool>* cancel,
                 TransferRecord& record, detail::FailureContext& context) const
    {
        context.stage = "connect";
        auto socket = connect(peer, transport, cancel);
        context.stage = "handshake";
        Channel channel(std::move(socket), options.key, true, cancel);
        context.stage = "auth";
        channel.send(MsgType::Hello, encode(identity()));
        DeviceInfo remote;
        if (!decode(channel.expect(MsgType::Hello).payload, remote) ||
            (!peer.device_id.empty() && remote.device_id != peer.device_id))
            throw std::runtime_error("对端身份与所选设备不匹配");
        // 直连时界面和 CLI 的目标名称仅是占位符。通过身份核对后，历史记录
        // 使用握手名称；IP 仍是本次实际连接的地址，不采信公告中的地址。
        record.peer_name = std::move(remote.name);
        context.stage = "offer";
        return channel;
    }

    void setFailure(std::exception_ptr error)
    {
        std::lock_guard<std::mutex> lock(errorMutex);
        failure = std::move(error);
        if (!failure) weakError.clear();
    }

#ifdef LSX_TRANSFER_WITH_UDT
    // UDP 失败并不代表 TCP 监听中止。每次降级只打印一次，同时保留最新原因供界面查询。
    void weakUnavailable(const std::exception& error)
    {
        bool first;
        {
            std::lock_guard<std::mutex> lock(errorMutex);
            first = weakError.empty();
            weakError = error.what();
            weakReady = false;
        }
        if (first)
            std::fprintf(stderr, "HRUFT 暂不可用，将自动重试；仍可使用 TCP：%s\n", error.what());
    }

    UdtSocket openWeakListener()
    {
        try {
            auto socket = UdtSocket::listener(boundPort, bindScope());
            std::lock_guard<std::mutex> lock(errorMutex);
            weakError.clear();
            weakReady = true;
            return socket;
        } catch (const std::exception& error) {
            weakUnavailable(error);
            return {};
        }
    }
#endif

    void stopAndWait()
    {
        stop = true;
        if (listener.joinable()) listener.join();
    }

    // 不在监听器错误时取消已建立的连接；仅显式停止才设置 stop。
    void serve(TcpSocket tcp
#ifdef LSX_TRANSFER_WITH_UDT
               , UdtSocket weak
#endif
    ) noexcept
    {
        struct Worker { std::shared_ptr<std::atomic<bool>> done; std::thread thread; };
        std::vector<Worker> workers;
        try {
            workers.reserve(options.max_parallel);
#ifdef LSX_TRANSFER_WITH_UDT
            // UDT4 关闭后会短时保留端口。先按原节奏重试六次，之后按 2、4、4… 秒
            // 持续尝试。仅在接收循环检查时钟，不阻塞 TCP、在途任务或停机回收。
            const bool allowWeak = boundPort != Discovery::kDiscoveryPort;
            auto earliest = Clock::now() + std::chrono::seconds(1);
            auto retryAt = earliest;
            constexpr std::array<unsigned, 8> delays{1, 1, 1, 1, 1, 1, 2, 4};
            std::size_t step = 0;
            bool preferWeak = false;
#endif
            while (!stop) {
#ifdef LSX_TRANSFER_WITH_UDT
                if (!weak && allowWeak && Clock::now() >= earliest &&
                    (retryRequested || Clock::now() >= retryAt)) {
                    retryRequested = false;
                    weak = openWeakListener();
                    if (!weak) {
                        if (step + 1 < delays.size()) ++step;
                        const auto now = Clock::now();
                        earliest = now + std::chrono::seconds(1);
                        retryAt = now + std::chrono::seconds(delays[step]);
                    }
                }
#endif
                for (auto it = workers.begin(); it != workers.end();) {
                    if (!*it->done) {
                        ++it;
                        continue;
                    }
                    it->thread.join();
                    it = workers.erase(it);
                }
                if (workers.size() >= options.max_parallel) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
                DeviceInfo peer;
                std::optional<WireSocket> connection;
#ifdef LSX_TRANSFER_WITH_UDT
                auto tryWeak = [&] {
                    if (!weak) return;
                    try {
                        auto client = weak.acceptOne(peer);
                        if (client) connection.emplace(std::move(client));
                    } catch (const std::exception& error) {
                        weakUnavailable(error);
                        weak = UdtSocket{};
                        step = 0;
                        retryAt = earliest = Clock::now() + std::chrono::seconds(1);
                    }
                };
                if (preferWeak) tryWeak();
#endif
                if (!connection) {
                    auto client = tcp.acceptOne(peer, stop);
                    if (client) connection.emplace(std::move(client));
                }
#ifdef LSX_TRANSFER_WITH_UDT
                if (!connection && !preferWeak) tryWeak();
                if (connection) preferWeak = std::holds_alternative<TcpSocket>(*connection);
#endif
                if (!connection) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
                if (stop) break;
                auto done = std::make_shared<std::atomic<bool>>(false);
                workers.push_back({done, {}});
                ++activeConnections;
                try {
                    workers.back().thread = std::thread(
                        [this, done, peer = std::move(peer), socket = std::move(*connection)]() mutable noexcept {
                            workerOwner = this;
                            struct Completion {
                                Impl& owner;
                                std::atomic<bool>& done;
                                ~Completion() { --owner.activeConnections; done = true; }
                            } completion{*this, *done};
                            try {
                                receive(std::move(socket), std::move(peer));
                            } catch (...) {
                                std::fputs("接收工作线程发生异常，已关闭本次连接\n", stderr);
                            }
                        });
                } catch (...) {
                    --activeConnections;
                    workers.pop_back();
                    std::fputs("无法创建接收工作线程，稍后重试\n", stderr);
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
        } catch (...) {
            if (!stop) setFailure(std::current_exception());
        }
        running = false;
        weakReady = false;
        tcp = TcpSocket{};
#ifdef LSX_TRANSFER_WITH_UDT
        weak = UdtSocket{};
#endif
        for (auto& worker : workers) worker.thread.join();
    }

    const DeviceInfo self;
    std::atomic<std::uint16_t> boundPort;
    TransferOptions options;
    TransferCallbacks callbacks;
    fs::path destination;
    std::atomic<bool> stop{true};
    std::atomic<unsigned> activeConnections{0};
    std::atomic<bool> running{false}, weakReady{false};
    std::atomic<bool> retryRequested{false};
    std::string weakError;
    std::mutex lifecycle, errorMutex, authMutex;
    Clock::time_point nextNotice = (Clock::time_point::min)();
    std::exception_ptr failure;
    std::thread listener;
    inline static thread_local Impl* workerOwner = nullptr;
};

TransferManager::TransferManager(DeviceInfo identity, TransferOptions options, TransferCallbacks callbacks)
    : impl_(std::make_unique<Impl>(std::move(identity), std::move(options), std::move(callbacks))) {}

TransferManager::~TransferManager() { stop(); }

void TransferManager::listen(const fs::path& destination, bool delayCreate)
{
    if (Impl::workerOwner == impl_.get())
        throw std::logic_error("请在接收回调外重新启动监听");
    std::lock_guard<std::mutex> lock(impl_->lifecycle);
    impl_->stopAndWait();
    impl_->setFailure(nullptr);
    try {
        if (destination.empty()) throw std::runtime_error("接收目录不能为空");
        impl_->destination = ioPath(destination);
        if (impl_->destination.is_relative())
            impl_->destination = fs::absolute(impl_->destination); // 延迟创建也须固定监听时的目录。
        auto socket = TcpSocket::listener(impl_->boundPort, impl_->bindScope());
        impl_->boundPort = socket.localPort();
        checkWireIdentity(impl_->identity());
        if (!delayCreate) fs::create_directories(impl_->destination);
        else if (fs::exists(impl_->destination) && !fs::is_directory(impl_->destination))
            throw std::runtime_error("接收目录无效");
        impl_->stop = false;
#ifdef LSX_TRANSFER_WITH_UDT
        UdtSocket weak;
        impl_->retryRequested = false;
        if (impl_->boundPort != Discovery::kDiscoveryPort) weak = impl_->openWeakListener();
        impl_->running = true;
        impl_->listener = std::thread(&Impl::serve, impl_.get(), std::move(socket), std::move(weak));
#else
        impl_->running = true;
        impl_->listener = std::thread(&Impl::serve, impl_.get(), std::move(socket));
#endif
    } catch (...) {
        impl_->setFailure(std::current_exception());
        impl_->stop = true;
        impl_->running = false;
        impl_->weakReady = false;
        throw;
    }
}

void TransferManager::requestStop() noexcept { impl_->stop = true; }

void TransferManager::stop()
{
    if (Impl::workerOwner == impl_.get()) {
        requestStop();
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->lifecycle);
    impl_->stopAndWait();
}

std::string TransferManager::listenerError() const
{
    std::lock_guard<std::mutex> lock(impl_->errorMutex);
    if (!impl_->failure) return {};
    try {
        std::rethrow_exception(impl_->failure);
    } catch (const std::exception& error) {
        return error.what();
    } catch (...) {
        return "监听线程发生未知异常";
    }
}

std::uint16_t TransferManager::port() const { return impl_->boundPort; }
bool TransferManager::receiving() const { return impl_->activeConnections != 0; }
bool TransferManager::listening() const { return impl_->running && !impl_->stop; }
bool TransferManager::weakListening() const { return listening() && impl_->weakReady; }

std::string TransferManager::weakListenerError() const
{
    std::lock_guard<std::mutex> lock(impl_->errorMutex);
    return listening() && !impl_->weakReady ? impl_->weakError : std::string{};
}

void TransferManager::retryWeakListener() noexcept
{
    if (hruftAvailable() && listening() && !impl_->weakReady && port() != Discovery::kDiscoveryPort)
        impl_->retryRequested = true;
}

void checkFileSelection(const std::vector<fs::path>& paths)
{
    (void)prepareSelection(paths);
}

bool hruftAvailable()
{
#ifdef LSX_TRANSFER_WITH_UDT
    return true;
#else
    return false;
#endif
}

TransferRecord TransferManager::sendFiles(const DeviceInfo& peer, const std::vector<fs::path>& paths,
                                          const std::atomic<bool>* cancel) const
{
    TransferRecord record;
    detail::FailureContext context{"prepare", impl_->options.transport == FileTransport::Hruft};
    try {
        beginRecord(record, peer, "send");
        record.target_port = peer.tcp_port;
        record.transport = impl_->options.transport;
        record.file_count = paths.size();
        if (!paths.empty()) record.display_name = paths.front().filename().u8string();
        checkCancelled(cancel);
        checkWireIdentity(impl_->identity());
        if (impl_->options.transport == FileTransport::Hruft) {
            if (!hruftAvailable())
                throw std::runtime_error("当前版本未包含 HRUFT 弱网传输");
            if (peer.tcp_port == Discovery::kDiscoveryPort)
                throw std::runtime_error("UDP 45678 用于设备发现，请改用 TCP 或指定其他传输端口");
        }
        auto offer = prepareSelection(paths);
        context.stage = "target";
        checkDestination(peer);
        context.stage = "prepare";
        fs::path sourceBase;
        std::vector<SourceFile> sources;
        sources.reserve(paths.size());
        for (std::size_t i = 0; i < paths.size(); ++i) {
            const auto& original = paths[i];
            checkCancelled(cancel);
            // 同一批次共用首次解析的工作目录；后续回调即使改变进程目录，
            // 也不会重新解释相对路径。保留 .. 和符号链接的操作系统语义。
            auto resolved = ioPath(original);
            if (resolved.is_relative()) {
                if (sourceBase.empty()) sourceBase = fs::current_path();
                resolved = sourceBase / resolved;
            }
            if (!fs::is_regular_file(resolved))
                throw std::runtime_error("只能发送普通文件：" + original.u8string());
            const auto& source = sources.emplace_back(std::move(resolved));
            if (source.size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) -
                              offer.total_bytes) throw std::runtime_error("文件过大");
            offer.total_bytes += source.size;
            offer.files[i].size = source.size;
        }
        for (std::size_t i = 0; i < sources.size(); ++i) {
            checkCancelled(cancel);
            sources[i].check();
            auto nextCheck = Clock::now() + std::chrono::seconds(1);
            offer.files[i].sha256 = sha256File(sources[i].path, [&] {
                checkCancelled(cancel);
                sources[i].checkPeriodically(nextCheck);
            });
            sources[i].check();
        }
        validateFileData(offer);
        offer.transfer_id = digestId(offer, impl_->self.device_id);
        applyOffer(record, offer);
        auto channel = impl_->open(peer, impl_->options.transport, cancel, record, context);
        channel.send(MsgType::Offer, encode(offer));
        OfferAck ack;
        if (!decode(channel.expect(MsgType::OfferAck).payload, ack) || ack.offsets.size() != paths.size())
            throw std::runtime_error("断点应答无效");
        std::uint64_t processed = 0;
        for (std::size_t i = 0; i < paths.size(); ++i) {
            if (ack.offsets[i] > offer.files[i].size) throw std::runtime_error("断点位置超出文件大小");
            processed += ack.offsets[i];
        }
        context.stage = "transfer";
        record.status = "partial";
        const auto progress = [&] {
            if (impl_->callbacks.progress) impl_->callbacks.progress(record, processed);
            checkCancelled(cancel); // 回调中的取消先于下一次源文件访问。
        };
        progress();
        // V1 has no encryption-policy negotiation. When sending plaintext,
        // wait for the authenticated ACK (or refusal) on the first actual
        // block before pipelining more. Empty and fully resumed files do not
        // count. Encrypted sends and all later windows keep their usual depth.
        bool waitForPolicy = !impl_->options.encrypt;
        Bytes raw; // 复用本次发送的读取缓冲，短块只改变有效长度。
        for (std::size_t i = 0; i < paths.size(); ++i) {
            const auto& entry = offer.files[i];
            auto offset = ack.offsets[i];
            if (offset == entry.size) continue;
            sources[i].check();
            std::ifstream file(sources[i].path, std::ios::binary);
            if (!file.seekg(static_cast<std::streamoff>(offset)))
                throw std::runtime_error("发送文件定位失败：" + paths[i].u8string());
            auto nextCheck = Clock::now() + std::chrono::seconds(1);
            const auto chunksPerWindow = impl_->options.transport == FileTransport::Hruft
                                       ? maxWindow : impl_->options.tcp_window;
            while (offset < entry.size) {
                std::array<std::uint64_t, maxWindow> offsets{};
                std::size_t count = 0;
                auto next = offset;
                const auto window = waitForPolicy ? 1u : chunksPerWindow;
                while (count < window && next < entry.size) {
                    checkCancelled(cancel);
                    sources[i].checkPeriodically(nextCheck);
                    raw.resize(static_cast<std::size_t>(std::min<std::uint64_t>(
                        entry.size - next, impl_->options.block_size)));
                    if (!file.read(reinterpret_cast<char*>(raw.data()), raw.size()))
                        throw std::runtime_error("发送文件读取失败：" + paths[i].u8string());
                    Chunk chunk;
                    chunk.transfer_id = offer.transfer_id;
                    chunk.rel_path = entry.rel_path;
                    chunk.offset = next;
                    packChunk(chunk, raw, channel.chunk_key, impl_->options.encrypt, impl_->options.gzip);
                    channel.send(MsgType::DataChunk, encode(chunk));
                    next += raw.size();
                    offsets[count++] = next;
                }
                for (std::size_t j = 0; j < count; ++j) {
                    ChunkAck confirmation;
                    if (!decode(channel.expect(MsgType::ChunkAck).payload, confirmation) ||
                        confirmation.next != offsets[j])
                        throw std::runtime_error("数据块应答位置不匹配");
                    waitForPolicy = false;
                    processed += confirmation.next - offset;
                    offset = confirmation.next;
                    progress();
                }
            }
            sources[i].check();
        }
        for (const auto& source : sources) {
            checkCancelled(cancel);
            source.check(); // 包括空文件、已续传完毕以及在发送后续文件时被更改的源文件
        }
        context.stage = "commit";
        channel.send(MsgType::Complete);
        awaitCommit(channel, record);
    } catch (const std::exception& error) {
        record.error = error.what();
        record.diagnostic = context.describe(record, error);
    } catch (...) {
        record.error = "文件发送处理发生未知异常";
    }
    if (record.status.empty()) record.status = "failed";
    notifyFinished(impl_->callbacks, record);
    return record;
}

TransferRecord TransferManager::sendClipboard(const DeviceInfo& peer, const std::string& text,
                                              const std::atomic<bool>* cancel) const
{
    TransferRecord record;
    detail::FailureContext context;
    try {
        beginRecord(record, peer, "send");
        record.target_port = peer.tcp_port;
        record.transport = FileTransport::Tcp;
        record.clipboard = true;
        record.total_bytes = text.size();
        checkCancelled(cancel);
        checkWireIdentity(impl_->identity());
        if (text.size() > chunkSize) throw std::runtime_error("剪贴板文本超过 256 KiB");
        context.stage = "target";
        checkDestination(peer);
        context.stage = "prepare";
        auto channel = impl_->open(peer, FileTransport::Tcp, cancel, record, context);
        Bytes payload;
        if (!text.empty()) {
            Chunk chunk;
            packChunk(chunk, Bytes(text.begin(), text.end()), channel.chunk_key, impl_->options.encrypt, impl_->options.gzip);
            payload = encode(chunk);
        }
        channel.send(MsgType::Clipboard, payload);
        awaitCommit(channel, record);
        if (impl_->callbacks.progress) {
            try {
                impl_->callbacks.progress(record, record.total_bytes);
            } catch (...) {
                std::fputs("剪贴板完成进度回调失败\n", stderr);
            }
        }
    } catch (const std::exception& error) {
        record.error = error.what();
        record.diagnostic = context.describe(record, error);
    } catch (...) {
        record.error = "剪贴板发送处理发生未知异常";
    }
    if (record.status.empty()) record.status = "failed";
    notifyFinished(impl_->callbacks, record);
    return record;
}

} // namespace lsx::transfer
