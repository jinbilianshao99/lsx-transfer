#include "core/Transfer.h"

#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/FilePath.h"
#include "core/ReceiveLock.h"
#include "core/TcpSocket.h"
#ifdef LSX_TRANSFER_WITH_UDT
#include "core/UdtSocket.h"
#endif
#include "Serialize/Serialize.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <thread>
#include <variant>

namespace lsx::transfer {
namespace fs = std::filesystem;
namespace {
constexpr std::size_t macSize = 32;
constexpr std::size_t nonceSize = 32;
constexpr auto handshakeTimeout = std::chrono::seconds(5);
#ifdef LSX_TRANSFER_WITH_UDT
using WireSocket = std::variant<TcpSocket, UdtSocket>;
#else
using WireSocket = std::variant<TcpSocket>;
#endif

class Channel {
public:
    Channel(WireSocket socket, const Bytes& key, bool sender, const std::atomic<bool>* cancel)
        : socket_(std::move(socket)), cancel_(cancel)
    {
        const auto nonce = randomBytes(nonceSize);
        Bytes transcript;
        if (sender) {
            rawSend(MsgType::Hello, nonce);
            auto reply = rawRead(nonceSize, handshakeTimeout);
            if (reply.type != MsgType::Challenge || reply.payload.size() != nonceSize)
                throw std::runtime_error("TCP 握手响应无效");
            transcript = nonce;
            transcript.insert(transcript.end(), reply.payload.begin(), reply.payload.end());
        } else {
            auto hello = rawRead(nonceSize, handshakeTimeout);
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

    void send(MsgType type, Bytes data = {})
    {
        if (data.size() > maxFrameSize - macSize) throw std::runtime_error("帧超过最大大小");
        const auto mac = tag(sendKey_, sent_++, type, data);
        data.insert(data.end(), mac.begin(), mac.end());
        rawSend(type, data);
    }

    Frame read(std::chrono::seconds timeout = std::chrono::seconds(90))
    {
        auto frame = rawRead(maxFrameSize, timeout);
        if (frame.payload.size() < macSize) throw std::runtime_error("认证帧长度无效");
        const Bytes observed(frame.payload.end() - macSize, frame.payload.end());
        frame.payload.resize(frame.payload.size() - macSize);
        const auto expected = tag(receiveKey_, received_++, frame.type, frame.payload);
        if (!verifyMac(expected, observed.data())) throw std::runtime_error("认证失败，请核对共享密钥");
        if (frame.type == MsgType::Error) throw std::runtime_error(
            std::string(frame.payload.begin(), frame.payload.end()));
        return frame;
    }

    Frame expect(MsgType type)
    {
        const auto timeout = type == MsgType::Hello ? handshakeTimeout : std::chrono::seconds(90);
        auto frame = read(timeout);
        while ((type == MsgType::OfferAck || type == MsgType::Complete) &&
               frame.type == MsgType::Verifying && frame.payload.empty())
            frame = read(timeout);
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
        auto message = encodeFrame(type, payload);
        for (unsigned i = 0; i < 8; ++i)
            message.push_back(static_cast<std::uint8_t>(sequence >> (i * 8)));
        return authenticate(key, message);
    }

    void rawSend(MsgType type, const Bytes& data)
    {
        const auto bytes = encodeFrame(type, data);
        std::visit([&](const auto& socket) { socket.write(bytes, cancel_); }, socket_);
    }

    Frame rawRead(std::size_t limit, std::chrono::seconds timeout)
    {
        Frame frame;
        std::uint32_t size = 0;
        const auto read = [&](std::size_t length) {
            return std::visit([&](const auto& socket) { return socket.read(length, cancel_, timeout); }, socket_);
        };
        if (!decodeHeader(read(frameHeaderSize), frame.type, size) || size > limit)
            throw std::runtime_error("传输帧头无效");
        frame.payload = read(size);
        return frame;
    }

    WireSocket socket_;
    const std::atomic<bool>* cancel_;
    Bytes sendKey_, receiveKey_;
    std::uint64_t sent_ = 0, received_ = 0;
};

std::string digestId(Offer offer, const std::string& sender)
{
    offer.transfer_id = sender;
    return sha256Text(encode(offer));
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

void validateManifest(const Offer& offer)
{
    if (offer.files.empty() || offer.files.size() > maxFiles)
        throw std::runtime_error("文件清单数量无效");
    std::set<std::string> names;
    std::uint64_t total = 0;
    for (const auto& file : offer.files) {
        if (!names.insert(normalizedFileName(file.rel_path)).second)
            throw std::runtime_error("文件清单含同名文件");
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

TransferRecord beginRecord(const DeviceInfo& peer, const char* direction)
{
    TransferRecord record;
    record.id = randomId();
    record.direction = direction;
    record.peer_name = peer.name;
    record.peer_ip = peer.ip;
    record.status = "failed";
    record.started_at = nowMs();
    return record;
}

void applyOffer(TransferRecord& record, const Offer& offer)
{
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
    } catch (const std::exception& error) {
        std::cerr << "传输结果回调失败：" << error.what() << '\n';
    }
}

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
            for (const auto& file : offer.files) verify(final_ / fs::u8path(file.rel_path), file);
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
        for (const auto& entry : offer_.files) {
            if (published_) {
                ack.offsets.push_back(entry.size);
                continue;
            }
            const auto path = stage_ / fs::u8path(entry.rel_path);
            const auto status = fs::symlink_status(path);
            if (status.type() == fs::file_type::not_found) {
                std::ofstream empty(path, std::ios::binary);
                if (!empty) throw std::runtime_error("无法创建接收文件");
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
            if (!output) throw std::runtime_error("无法打开接收文件");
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
                    fs::resize_file(path, offset);
                    throw std::runtime_error("接收文件写入失败");
                }
                offset += raw.size();
                processed += raw.size();
                channel.send(MsgType::ChunkAck, encode(ChunkAck{offset}));
                if (callbacks.progress) callbacks.progress(record, processed);
            }
            output.close();
            if (!output) throw std::runtime_error("接收文件关闭失败");
        }
    }

    void publish()
    {
        if (published_) return;
        for (const auto& entry : offer_.files) {
            auto path = stage_ / fs::u8path(entry.rel_path);
            checkRegular(path);
            if (fs::file_size(path) != entry.size || sha256File(path, onVerify_) != entry.sha256) {
                fs::resize_file(path, 0);
                throw std::runtime_error("接收文件 SHA256 不匹配，请重试：" + entry.rel_path);
            }
        }
        if (fs::exists(fs::symlink_status(final_))) throw std::runtime_error("目标目录已存在");
        fs::rename(stage_, final_);
    }

private:
    static void checkRegular(const fs::path& path)
    {
        if (!fs::is_regular_file(fs::symlink_status(path)) || fs::hard_link_count(path) != 1)
            throw std::runtime_error("接收文件路径无效");
    }

    void verify(const fs::path& path, const FileEntry& entry) const
    {
        checkRegular(path);
        if (fs::file_size(path) != entry.size || sha256File(path, onVerify_) != entry.sha256)
            throw std::runtime_error("同名目标文件已存在且内容不同");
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
        : self(std::move(device)), options(std::move(settings)), callbacks(std::move(events))
    {
        if (options.key.size() != 32 || options.block_size == 0 || options.block_size > chunkSize ||
            options.max_parallel == 0 || options.max_parallel > 32)
            throw std::runtime_error("传输配置无效，请设置 32 字节共享密钥");
    }

    void receive(WireSocket socket, DeviceInfo peer)
    {
        struct ActiveConnection {
            std::atomic<unsigned>& count;
            ~ActiveConnection() { --count; }
        };
        ++activeConnections;
        const ActiveConnection active{activeConnections};
        std::unique_ptr<Channel> channel;
        auto record = beginRecord(peer, "recv");
        bool authenticated = false;
        try {
            channel = std::make_unique<Channel>(std::move(socket), options.key, false, &stop);
            DeviceInfo identity;
            if (!decode(channel->expect(MsgType::Hello).payload, identity))
                throw std::runtime_error("对端身份无效");
            authenticated = true;
            peer.device_id = identity.device_id;
            peer.name = identity.name;
            record.peer_name = identity.name;
            channel->send(MsgType::Hello, encode(self));
            const auto request = channel->read();
            ReceiveRequest pending;
            pending.peer = peer;
            if (request.type == MsgType::Clipboard) {
                Chunk chunk;
                if (!request.payload.empty()) {
                    if (!decode(request.payload, chunk) || !chunk.transfer_id.empty() ||
                        !chunk.rel_path.empty() || chunk.offset != 0)
                        throw std::runtime_error("剪贴板数据无效");
                    pending.offer.total_bytes = chunk.raw_size;
                }
                pending.clipboard = true;
                applyOffer(record, pending.offer);
                if (!callbacks.clipboard || !callbacks.accept || !callbacks.accept(pending))
                    throw std::runtime_error("接收方拒绝剪贴板");
                checkCancelled(&stop);
                Bytes raw;
                if (!request.payload.empty()) raw = unpackChunk(chunk, channel->chunk_key, options.encrypt);
                callbacks.clipboard(peer, std::string(raw.begin(), raw.end()));
                channel->send(MsgType::Complete);
            } else {
                if (request.type != MsgType::Offer || !decode(request.payload, pending.offer))
                    throw std::runtime_error("文件清单无效");
                validateManifest(pending.offer);
                const auto& transferId = pending.offer.transfer_id;
                if (!isDigest(transferId) || transferId != digestId(pending.offer, peer.device_id))
                    throw std::runtime_error("传输标识无效");
                applyOffer(record, pending.offer);
                if (!callbacks.accept || !callbacks.accept(pending))
                    throw std::runtime_error("接收方拒绝文件");
                checkCancelled(&stop);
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
                channel->send(MsgType::OfferAck, encode(ack));
                files.receive(*channel, ack, options.encrypt, record, callbacks);
                channel->expectComplete();
                files.publish();
                record.status = "ok";
                channel->send(MsgType::Complete);
            }
            record.status = "ok";
        } catch (const std::exception& error) {
            record.error = error.what();
            if (channel && authenticated && record.status != "ok" && !stop) {
                try {
                    channel->send(MsgType::Error, Bytes(record.error.begin(), record.error.end()));
                } catch (const std::exception& notifyError) {
                    std::cerr << "无法通知对端：" << notifyError.what() << '\n';
                }
            }
            if (!authenticated && !stop) std::cerr << "拒绝传输连接：" << error.what() << '\n';
        }
        if (authenticated) notifyFinished(callbacks, record);
    }

    static WireSocket connect(const DeviceInfo& peer, FileTransport transport,
                              const std::atomic<bool>* cancel)
    {
        if (transport == FileTransport::Hruft) {
#ifdef LSX_TRANSFER_WITH_UDT
            return UdtSocket::connectTo(peer, cancel);
#else
            throw std::runtime_error("当前版本未包含 HRUFT 弱网传输");
#endif
        }
        return TcpSocket::connectTo(peer, cancel);
    }

    Channel open(const DeviceInfo& peer, FileTransport transport, const std::atomic<bool>* cancel) const
    {
        Channel channel(connect(peer, transport, cancel), options.key, true, cancel);
        channel.send(MsgType::Hello, encode(self));
        DeviceInfo remote;
        if (!decode(channel.expect(MsgType::Hello).payload, remote) ||
            (!peer.device_id.empty() && remote.device_id != peer.device_id))
            throw std::runtime_error("对端身份与所选设备不匹配");
        return channel;
    }

    void serve(TcpSocket listener
#ifdef LSX_TRANSFER_WITH_UDT
               , UdtSocket weakListener
#endif
    )
    {
        struct Worker { std::shared_ptr<std::atomic<bool>> done; std::thread thread; };
        std::vector<Worker> workers;
#ifdef LSX_TRANSFER_WITH_UDT
        // UDT4 关闭监听后会短时保留 UDP 端口，后台重试可避免阻塞界面。
        auto retryWeakAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        unsigned attempts = self.tcp_port == Discovery::kDiscoveryPort ? 0 : 6;
#endif
        workers.reserve(options.max_parallel);
        try {
            while (!stop) {
#ifdef LSX_TRANSFER_WITH_UDT
                if (!weakListener && attempts > 0 && std::chrono::steady_clock::now() >= retryWeakAt) {
                    --attempts;
                    retryWeakAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                    try {
                        weakListener = UdtSocket::listener(self.tcp_port);
                        weakReady = true;
                    } catch (const std::exception& error) {
                        if (attempts == 0) std::cerr << error.what() << '\n';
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
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    continue;
                }
                DeviceInfo peer;
                auto client = listener.acceptOne(peer, stop);
                WireSocket connection;
                if (client) connection = std::move(client);
#ifdef LSX_TRANSFER_WITH_UDT
                else if (weakListener) {
                    try {
                        auto weakClient = weakListener.acceptOne(peer);
                        if (!weakClient) continue;
                        connection = std::move(weakClient);
                    } catch (const std::exception& error) {
                        std::cerr << error.what() << '\n';
                        weakListener = UdtSocket{};
                        weakReady = false;
                        continue;
                    }
                }
#endif
                else continue;
                auto done = std::make_shared<std::atomic<bool>>(false);
                workers.push_back({done, std::thread([this, done, peer, connection = std::move(connection)]() mutable {
                    receive(std::move(connection), peer);
                    *done = true;
                })});
            }
        } catch (const std::exception& error) {
            std::cerr << "TCP 监听停止：" << error.what() << '\n';
            stop = true;
        }
        for (auto& worker : workers) worker.thread.join();
    }

    DeviceInfo self;
    TransferOptions options;
    TransferCallbacks callbacks;
    fs::path destination;
    std::atomic<bool> stop{false};
    std::atomic<unsigned> activeConnections{0};
    std::thread listener;
    std::atomic<bool> weakReady{false};
};

TransferManager::TransferManager(DeviceInfo identity, TransferOptions options, TransferCallbacks callbacks)
    : impl_(std::make_unique<Impl>(std::move(identity), std::move(options), std::move(callbacks))) {}

TransferManager::~TransferManager() { stop(); }

void TransferManager::listen(const fs::path& destination)
{
    stop();
    impl_->destination = ioPath(destination);
    fs::create_directories(impl_->destination);
    auto socket = TcpSocket::listener(impl_->self.tcp_port);
    impl_->self.tcp_port = socket.localPort();
    impl_->stop = false;
#ifdef LSX_TRANSFER_WITH_UDT
    UdtSocket weak;
    if (impl_->self.tcp_port != Discovery::kDiscoveryPort) {
        try {
            weak = UdtSocket::listener(impl_->self.tcp_port);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
        }
    }
    impl_->weakReady = static_cast<bool>(weak);
    impl_->listener = std::thread([this, socket = std::move(socket), weak = std::move(weak)]() mutable {
        impl_->serve(std::move(socket), std::move(weak));
    });
#else
    impl_->listener = std::thread([this, socket = std::move(socket)]() mutable {
        impl_->serve(std::move(socket));
    });
#endif
}

void TransferManager::stop()
{
    impl_->stop = true;
    if (impl_->listener.joinable()) impl_->listener.join();
    impl_->weakReady = false;
}

std::uint16_t TransferManager::port() const { return impl_->self.tcp_port; }
bool TransferManager::receiving() const { return impl_->activeConnections != 0; }
bool TransferManager::weakListening() const { return impl_->weakReady; }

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
    auto record = beginRecord(peer, "send");
    try {
        Offer offer;
        if (paths.empty() || paths.size() > maxFiles) throw std::runtime_error("请选择需要发送的文件");
        std::vector<fs::path> sources;
        sources.reserve(paths.size());
        for (const auto& original : paths) {
            checkCancelled(cancel);
            const auto& path = sources.emplace_back(ioPath(original));
            if (!fs::is_regular_file(path)) throw std::runtime_error("只能发送普通文件：" + path.u8string());
            FileEntry entry{path.filename().u8string(), fs::file_size(path),
                            sha256File(path, [cancel] { checkCancelled(cancel); })};
            if (entry.size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) -
                             offer.total_bytes) throw std::runtime_error("文件过大");
            offer.total_bytes += entry.size;
            offer.files.push_back(std::move(entry));
        }
        validateManifest(offer);
        offer.transfer_id = digestId(offer, impl_->self.device_id);
        applyOffer(record, offer);
        auto channel = impl_->open(peer, impl_->options.transport, cancel);
        channel.send(MsgType::Offer, encode(offer));
        OfferAck ack;
        if (!decode(channel.expect(MsgType::OfferAck).payload, ack) || ack.offsets.size() != paths.size())
            throw std::runtime_error("断点应答无效");
        std::uint64_t processed = 0;
        for (std::size_t i = 0; i < paths.size(); ++i) {
            if (ack.offsets[i] > offer.files[i].size) throw std::runtime_error("断点位置超出文件大小");
            processed += ack.offsets[i];
        }
        record.status = "partial";
        if (impl_->callbacks.progress) impl_->callbacks.progress(record, processed);
        for (std::size_t i = 0; i < paths.size(); ++i) {
            const auto& entry = offer.files[i];
            auto offset = ack.offsets[i];
            if (offset == entry.size) continue;
            std::ifstream file(sources[i], std::ios::binary);
            if (!file.seekg(static_cast<std::streamoff>(offset)))
                throw std::runtime_error("发送文件定位失败：" + paths[i].u8string());
            constexpr std::size_t weakWindow = 8;
            const auto chunksPerWindow = impl_->options.transport == FileTransport::Hruft ? weakWindow : 1;
            while (offset < entry.size) {
                std::array<std::uint64_t, weakWindow> offsets{};
                std::size_t count = 0;
                auto next = offset;
                while (count < chunksPerWindow && next < entry.size) {
                    checkCancelled(cancel);
                    Bytes raw(static_cast<std::size_t>(std::min<std::uint64_t>(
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
                for (std::size_t i = 0; i < count; ++i) {
                    ChunkAck confirmation;
                    if (!decode(channel.expect(MsgType::ChunkAck).payload, confirmation) ||
                        confirmation.next != offsets[i])
                        throw std::runtime_error("数据块应答位置不匹配");
                    processed += confirmation.next - offset;
                    offset = confirmation.next;
                    if (impl_->callbacks.progress) impl_->callbacks.progress(record, processed);
                }
            }
        }
        channel.send(MsgType::Complete);
        channel.expectComplete();
        record.status = "ok";
    } catch (const std::exception& error) {
        record.error = error.what();
    }
    notifyFinished(impl_->callbacks, record);
    return record;
}

TransferRecord TransferManager::sendClipboard(const DeviceInfo& peer, const std::string& text,
                                              const std::atomic<bool>* cancel) const
{
    auto record = beginRecord(peer, "send");
    record.total_bytes = text.size();
    try {
        if (text.size() > chunkSize) throw std::runtime_error("剪贴板文本超过 256 KiB");
        auto channel = impl_->open(peer, FileTransport::Tcp, cancel);
        Bytes payload;
        if (!text.empty()) {
            Chunk chunk;
            packChunk(chunk, Bytes(text.begin(), text.end()), channel.chunk_key, impl_->options.encrypt, impl_->options.gzip);
            payload = encode(chunk);
        }
        channel.send(MsgType::Clipboard, std::move(payload));
        channel.expectComplete();
        record.status = "ok";
        if (impl_->callbacks.progress) impl_->callbacks.progress(record, record.total_bytes);
    } catch (const std::exception& error) {
        record.error = error.what();
    }
    notifyFinished(impl_->callbacks, record);
    return record;
}

} // namespace lsx::transfer
