#include "core/Network.h"
#include "core/Discovery.h"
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
#include <iostream>
#include <memory>
#include <set>

namespace lsx::transfer {
namespace {
using LSX_LIB::DataTransfer::UdpBroadcast;
using Clock = std::chrono::steady_clock;

struct Interface {
    std::uint32_t address;
    std::uint32_t broadcast;
    bool multicast;
};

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

class DiscoverySocket : public UdpBroadcast {
public:
    DiscoverySocket() : UdpBroadcast(Discovery::kDiscoveryPort)
    {
        inet_pton(AF_INET, Discovery::kMulticastGroup, &group_);
    }

    void listen()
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

    void broadcast(const Bytes& message, const std::vector<Interface>& local)
    {
        std::set<std::uint32_t> broadcasted;
        std::set<std::uint32_t> current;
        for (const auto& adapter : local) {
            if (adapter.broadcast && broadcasted.insert(adapter.broadcast).second)
                sendTo(message, adapter.broadcast);
            if (!adapter.multicast || !current.insert(adapter.address).second) continue;
            if (joined_.count(adapter.address) == 0 && membership(adapter.address, IP_ADD_MEMBERSHIP))
                joined_.insert(adapter.address);
            in_addr outgoing{};
            outgoing.s_addr = adapter.address;
            if (setsockopt(sockfd, IPPROTO_IP, IP_MULTICAST_IF,
                           reinterpret_cast<const char*>(&outgoing), sizeof(outgoing)) == 0)
                sendTo(message, group_.s_addr);
        }
        for (auto it = joined_.begin(); it != joined_.end();) {
            if (current.count(*it)) ++it;
            else {
                membership(*it, IP_DROP_MEMBERSHIP);
                it = joined_.erase(it);
            }
        }
        sendTo(message, htonl(INADDR_BROADCAST));
    }

    void sendTo(const Bytes& message, std::uint32_t address,
                std::uint16_t port = Discovery::kDiscoveryPort)
    {
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_port = htons(port);
        endpoint.sin_addr.s_addr = address;
        // 网卡可能刚下线。其他网卡仍会继续发出发现报文。
        sendto(sockfd, reinterpret_cast<const char*>(message.data()), static_cast<int>(message.size()),
               0, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint));
    }

    int receiveFrom(Bytes& buffer, sockaddr_in& source)
    {
        socklen_t length = sizeof(source);
        const auto count = recvfrom(sockfd, reinterpret_cast<char*>(buffer.data()),
                                    static_cast<int>(buffer.size()), 0,
                                    reinterpret_cast<sockaddr*>(&source), &length);
        if (count >= 0) return static_cast<int>(count);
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
    bool membership(std::uint32_t address, int operation)
    {
        ip_mreq group{};
        group.imr_multiaddr = group_;
        group.imr_interface.s_addr = address;
        return setsockopt(sockfd, IPPROTO_IP, operation,
                          reinterpret_cast<const char*>(&group), sizeof(group)) == 0;
    }

    in_addr group_{};
    std::set<std::uint32_t> joined_;
};
} // namespace

Discovery::~Discovery() { stop(); }

void Discovery::start(const DeviceInfo& self, Found onFound)
{
    stop();
    initializeNetworking();
    auto listener = std::make_unique<DiscoverySocket>();
    listener->listen();
    stop_ = false;
    announce_ = true;
    worker_ = std::thread([this, self, onFound = std::move(onFound), listener = std::move(listener)] {
        try {
            const auto announcement = encodeFrame(MsgType::Announce, encode(self));
            const auto response = encodeFrame(MsgType::AnnounceAck, encode(self));
            auto next = Clock::now();
            Bytes buffer(65536);
            while (!stop_) {
                if (announce_.exchange(false) || Clock::now() >= next) {
                    listener->broadcast(announcement, interfaces());
                    next = Clock::now() + std::chrono::seconds(2);
                }
                std::vector<std::uint32_t> targets;
                {
                    std::lock_guard<std::mutex> lock(probeMutex_);
                    targets.swap(probes_);
                }
                for (const auto target : targets) listener->sendTo(announcement, target);

                sockaddr_in source{};
                const int count = listener->receiveFrom(buffer, source);
                if (count == 0) continue;
                if (count < 0) throw std::runtime_error("UDP 发现接收失败");
                Frame frame;
                DeviceInfo peer;
                if (count > 512 || !decodeFrame(Bytes(buffer.begin(), buffer.begin() + count), frame) ||
                    (frame.type != MsgType::Announce && frame.type != MsgType::AnnounceAck) ||
                    !decode(frame.payload, peer) || peer.device_id == self.device_id) continue;
                peer.ip = addressText(source.sin_addr.s_addr);
                if (peer.ip.empty()) continue;
                onFound(peer);
                if (frame.type == MsgType::Announce)
                    listener->sendTo(response, source.sin_addr.s_addr, ntohs(source.sin_port));
            }
        } catch (const std::exception& error) {
            std::cerr << "设备发现停止：" << error.what() << '\n';
        }
    });
}

void Discovery::probe(const std::string& ip)
{
    initializeNetworking();
    in_addr address{};
    if (inet_pton(AF_INET, ip.c_str(), &address) != 1) return;
    std::lock_guard<std::mutex> lock(probeMutex_);
    if (probes_.size() < 32) probes_.push_back(address.s_addr);
}

void Discovery::stop()
{
    stop_ = true;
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
