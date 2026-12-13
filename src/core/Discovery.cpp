#include "core/Network.h"
#include "core/Discovery.h"
#include "core/DiscoveryTransport.h"
#include "DataTransfer/UdpBroadcast.h"

#ifdef _WIN32
#include <iphlpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <memory>
#include <set>

namespace lsx::transfer {
namespace {
using LSX_LIB::DataTransfer::UdpBroadcast;
using Clock = std::chrono::steady_clock;

using Interface = detail::DiscoveryInterface;
using Transport = detail::DiscoveryTransport;

std::string addressText(std::uint32_t address)
{
    char text[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &address, text, sizeof(text))) return {};
    return text;
}

std::vector<Interface> interfaces()
{
    std::vector<Interface> result;
#ifdef _WIN32
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_DNS_SERVER |
                            GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG size = 15360;
    std::vector<std::max_align_t> storage;
    IP_ADAPTER_ADDRESSES* adapters = nullptr;
    ULONG status = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3 && status == ERROR_BUFFER_OVERFLOW; ++attempt) {
        storage.resize((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        status = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    }
    if (status != NO_ERROR) return result;
    for (auto* device = adapters; device; device = device->Next) {
        if (device->OperStatus != IfOperStatusUp || device->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        for (auto* unicast = device->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            if (!unicast->Address.lpSockaddr || unicast->Address.lpSockaddr->sa_family != AF_INET)
                continue;
            const auto address = reinterpret_cast<const sockaddr_in*>(
                unicast->Address.lpSockaddr)->sin_addr.s_addr;
            const auto prefix = unicast->OnLinkPrefixLength;
            const auto broadcast = prefix > 0 && prefix < 31 ?
                address | htonl(0xffffffffU >> prefix) : 0;
            if (address != 0)
                result.push_back({address, broadcast, (device->Flags & IP_ADAPTER_NO_MULTICAST) == 0});
        }
    }
#else
    ifaddrs* raw = nullptr;
    if (getifaddrs(&raw) != 0) return result;
    const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> owner(raw, freeifaddrs);
    for (auto* entry = raw; entry; entry = entry->ifa_next) {
        if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET ||
            !(entry->ifa_flags & IFF_UP) || (entry->ifa_flags & IFF_LOOPBACK)) continue;
        const auto address = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr)->sin_addr.s_addr;
        const auto broadcast = (entry->ifa_flags & IFF_BROADCAST) && entry->ifa_broadaddr ?
            reinterpret_cast<const sockaddr_in*>(entry->ifa_broadaddr)->sin_addr.s_addr : 0;
        if (address != 0) result.push_back({address, broadcast, (entry->ifa_flags & IFF_MULTICAST) != 0});
    }
#endif
    return result;
}

class DiscoverySocket final : public UdpBroadcast, public Transport {
public:
    DiscoverySocket() : UdpBroadcast(Discovery::kDiscoveryPort)
    {
        inet_pton(AF_INET, Discovery::kMulticastGroup, &group_);
    }

    void listen() override
    {
        const int reuse = 1;
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = htons(Discovery::kDiscoveryPort);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (!create() ||
            setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR,
                       reinterpret_cast<const char*>(&reuse), sizeof(reuse)) != 0 ||
            bind(sockfd, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0 ||
            !setReceiveTimeout(200) || !setSendTimeout(200))
            throw std::runtime_error("无法绑定 UDP 发现端口 45678");
    }

    std::vector<Interface> adapters() override { return interfaces(); }

    bool selectInterface(std::uint32_t address) override
    {
        in_addr outgoing{};
        outgoing.s_addr = address;
        return setsockopt(sockfd, IPPROTO_IP, IP_MULTICAST_IF,
                          reinterpret_cast<const char*>(&outgoing), sizeof(outgoing)) == 0;
    }

    bool sendTo(const Bytes& message, std::uint32_t address, std::uint16_t port) override
    {
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_port = htons(port);
        endpoint.sin_addr.s_addr = address;
        // 网卡可能刚下线。其他网卡仍会继续发出发现报文。
        const auto count = sendto(sockfd, reinterpret_cast<const char*>(message.data()),
                                  static_cast<int>(message.size()), 0,
                                  reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint));
        return count >= 0 && static_cast<std::size_t>(count) == message.size();
    }

    int receiveFrom(Bytes& buffer, std::uint32_t& address, std::uint16_t& port) override
    {
        sockaddr_in source{};
        socklen_t length = sizeof(source);
        const auto count = recvfrom(sockfd, reinterpret_cast<char*>(buffer.data()),
                                    static_cast<int>(buffer.size()), 0,
                                    reinterpret_cast<sockaddr*>(&source), &length);
        if (count >= 0) {
            address = source.sin_addr.s_addr;
            port = ntohs(source.sin_port);
            return static_cast<int>(count);
        }
#ifdef _WIN32
        const int error = WSAGetLastError();
        if (error == WSAETIMEDOUT || error == WSAEWOULDBLOCK || error == WSAEMSGSIZE ||
            error == WSAECONNRESET) return 0;
#else
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ECONNREFUSED) return 0;
#endif
        return -1;
    }

private:
    bool membership(std::uint32_t address, bool join) override
    {
        const int operation = join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP;
        ip_mreq group{};
        group.imr_multiaddr = group_;
        group.imr_interface.s_addr = address;
        return setsockopt(sockfd, IPPROTO_IP, operation,
                          reinterpret_cast<const char*>(&group), sizeof(group)) == 0;
    }

    in_addr group_{};
};

void fail(Discovery::Status& status, const std::string& reason)
{
    ++status.failures;
    status.error = reason;
}

void sendPacket(Transport& socket, Discovery::Status& status, const Bytes& bytes,
                std::uint32_t address, std::uint16_t port = Discovery::kDiscoveryPort)
{
    if (socket.sendTo(bytes, address, port)) ++status.sent;
    else fail(status, "发现报文发送失败：" + addressText(address));
}

Discovery::Status broadcast(Transport& socket, const Bytes& announcement,
                            std::set<std::uint32_t>& joined, const std::atomic<bool>& stop)
{
    Discovery::Status status;
    status.running = true;
    const auto local = socket.adapters();
    status.interfaces = local.size();
    if (local.empty()) fail(status, "未找到可用的 IPv4 局域网网卡");
    std::set<std::uint32_t> broadcasted, current;
    in_addr group{};
    inet_pton(AF_INET, Discovery::kMulticastGroup, &group);
    for (const auto& adapter : local) {
        if (stop) return status;
        if (adapter.broadcast && broadcasted.insert(adapter.broadcast).second)
            sendPacket(socket, status, announcement, adapter.broadcast);
        // 单次发送可能等待系统超时；停机后不要再开始下一项网络操作。
        if (stop) return status;
        if (!adapter.multicast || !current.insert(adapter.address).second) continue;
        if (!joined.count(adapter.address)) {
            if (socket.membership(adapter.address, true)) joined.insert(adapter.address);
            else fail(status, "发现组播入组失败：" + addressText(adapter.address));
        }
        if (stop) return status;
        if (socket.selectInterface(adapter.address)) {
            if (!stop) sendPacket(socket, status, announcement, group.s_addr);
        } else fail(status, "发现组播出口选择失败：" + addressText(adapter.address));
    }
    for (auto it = joined.begin(); it != joined.end();) {
        if (stop) return status;
        if (current.count(*it)) ++it;
        else {
            if (!socket.membership(*it, false))
                fail(status, "发现组播退组失败：" + addressText(*it));
            it = joined.erase(it);
        }
    }
    if (!stop && !broadcasted.count(htonl(INADDR_BROADCAST)))
        sendPacket(socket, status, announcement, htonl(INADDR_BROADCAST));
    return status;
}
} // namespace

Discovery::~Discovery() { stop(); }

bool Discovery::running() const
{
    std::lock_guard<std::mutex> lock(statusMutex_);
    return status_.running;
}

Discovery::Status Discovery::status() const
{
    std::lock_guard<std::mutex> lock(statusMutex_);
    return status_;
}

bool Discovery::onWorker() const
{
    std::lock_guard<std::mutex> lock(statusMutex_);
    return workerId_ == std::this_thread::get_id();
}

void Discovery::publish(const Status& value)
{
    std::lock_guard<std::mutex> lock(statusMutex_);
    status_ = value;
}

void Discovery::finish(const std::string& reason)
{
    std::lock_guard<std::mutex> lock(statusMutex_);
    workerId_ = {};
    status_.running = false;
    if (!reason.empty()) fail(status_, reason);
}

void Discovery::start(const DeviceInfo& self, Found onFound)
{
    if (onWorker()) throw std::logic_error("发现回调内不能重启发现服务");
    stop();
    publish({});
    try {
        initializeNetworking();
        const auto identity = encode(self);
        auto listener = factory_ ? factory_() : std::make_unique<DiscoverySocket>();
        if (!listener) throw std::runtime_error("无法创建设备发现服务");
        listener->listen();
        stop_ = false;
        announce_ = true;
        Status initial;
        initial.running = true;
        publish(initial);
        worker_ = std::thread([this, deviceId = self.device_id, onFound = std::move(onFound),
                               listener = std::move(listener), identity] {
            {
                std::lock_guard<std::mutex> lock(statusMutex_);
                workerId_ = std::this_thread::get_id();
            }
            try {
                run(*listener, deviceId, identity, onFound);
                finish();
            } catch (const std::exception& error) {
                finish(error.what());
            } catch (...) {
                finish("设备发现异常停止");
            }
        });
    } catch (const std::exception& error) {
        finish(error.what());
        throw;
    }
}

void Discovery::run(Transport& listener, const std::string& deviceId,
                    const Bytes& identity, const Found& onFound)
{
    const auto announcement = encodeFrame(MsgType::Announce, identity);
    const auto response = encodeFrame(MsgType::AnnounceAck, identity);
    auto next = Clock::now();
    Bytes buffer(65536);
    Status cycle;
    std::set<std::uint32_t> joined;
    while (!stop_) {
        if (announce_.exchange(false) || Clock::now() >= next) {
            cycle = broadcast(listener, announcement, joined, stop_);
            publish(cycle);
            next = Clock::now() + std::chrono::seconds(2);
        }
        std::vector<std::uint32_t> targets;
        {
            std::lock_guard<std::mutex> lock(probeMutex_);
            targets.swap(probes_);
        }
        for (const auto target : targets) {
            if (stop_) break;
            sendPacket(listener, cycle, announcement, target);
        }
        if (!targets.empty()) publish(cycle);
        if (stop_) break;

        std::uint32_t source = 0;
        std::uint16_t port = 0;
        const int count = listener.receiveFrom(buffer, source, port);
        if (stop_) break;
        if (count == 0) continue;
        if (count < 0) throw std::runtime_error("UDP 发现接收失败");
        Frame frame;
        DeviceInfo peer;
        if (count > 512 || !decodeFrame(Bytes(buffer.begin(), buffer.begin() + count), frame) ||
            (frame.type != MsgType::Announce && frame.type != MsgType::AnnounceAck) ||
            !decode(frame.payload, peer) || peer.device_id == deviceId) continue;
        peer.ip = addressText(source);
        if (peer.ip.empty()) continue;
        const auto failuresBefore = cycle.failures;
        try {
            if (onFound) onFound(peer);
        } catch (const std::exception& error) {
            fail(cycle, std::string("设备发现回调失败：") + error.what());
        } catch (...) {
            fail(cycle, "设备发现回调失败");
        }
        if (!stop_ && frame.type == MsgType::Announce) {
            sendPacket(listener, cycle, response, source, port);
            publish(cycle);
        } else if (cycle.failures != failuresBefore) {
            publish(cycle);
        }
    }
}

void Discovery::probe(const std::string& ip)
{
    initializeNetworking();
    in_addr address{};
    if (inet_pton(AF_INET, ip.c_str(), &address) != 1) return;
    std::lock_guard<std::mutex> lock(probeMutex_);
    // 同一批次只保留一次探测，避免重复刷新挤掉其他待发现设备。
    if (!stop_ && probes_.size() < 32 &&
        std::find(probes_.begin(), probes_.end(), address.s_addr) == probes_.end())
        probes_.push_back(address.s_addr);
}

void Discovery::stop()
{
    requestStop();
    if (onWorker()) return;  // 回调只发出停止请求，所有者负责 join。
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(probeMutex_);
    probes_.clear();
}

std::vector<std::string> Discovery::localAddresses()
{
    initializeNetworking();
    std::set<std::string> unique;
    for (const auto& adapter : interfaces()) {
        const auto text = addressText(adapter.address);
        if (!text.empty()) unique.insert(text);
    }
    return {unique.begin(), unique.end()};
}

bool Discovery::isPeerAddress(const std::string& ip)
{
    initializeNetworking();
    in_addr address{};
    if (inet_pton(AF_INET, ip.c_str(), &address) != 1) return false;
    const auto host = ntohl(address.s_addr);
    const auto prefix = host >> 24;
    return prefix > 0 && prefix < 224;
}

std::string hostName()
{
    initializeNetworking();
    char hostname[256]{};
    if (gethostname(hostname, sizeof(hostname) - 1) != 0) return "lsx-transfer";
    return hostname;
}
} // namespace lsx::transfer
