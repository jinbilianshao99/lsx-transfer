#include "core/Network.h"
#include "core/Discovery.h"
#include "DataTransfer/UdpBroadcast.h"
#include "DataTransfer/UdpClient.h"

#include <chrono>
#include <iostream>
#include <memory>

namespace lsx::transfer {
namespace {

using LSX_LIB::DataTransfer::UdpBroadcast;
using LSX_LIB::DataTransfer::UdpClient;

class DiscoverySocket : public UdpBroadcast {
public:
    DiscoverySocket() : UdpBroadcast(Discovery::kDiscoveryPort) {}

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
            !setReceiveTimeout(500) || !setSendTimeout(500))
            throw std::runtime_error("无法绑定 UDP 发现端口");

        ip_mreq group{};
        inet_pton(AF_INET, Discovery::kMulticastGroup, &group.imr_multiaddr);
        group.imr_interface.s_addr = htonl(INADDR_ANY);
        if (setsockopt(sockfd, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                       reinterpret_cast<const char*>(&group), sizeof(group)) != 0)
            std::cerr << "加入 UDP 多播组失败，继续使用广播\n";
    }

    // 基类 receive 会丢弃远端地址，所以在同一个 socket 上保留 recvfrom 的来源信息。
    int receiveFrom(Bytes& buffer, sockaddr_in& source)
    {
        socklen_t length = sizeof(source);
        const auto count = recvfrom(sockfd, reinterpret_cast<char*>(buffer.data()),
                                    static_cast<int>(buffer.size()), 0,
                                    reinterpret_cast<sockaddr*>(&source), &length);
        if (count >= 0) return static_cast<int>(count);
#ifdef _WIN32
        const int error = WSAGetLastError();
        if (error == WSAETIMEDOUT || error == WSAEWOULDBLOCK || error == WSAEMSGSIZE) return 0;
#else
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
#endif
        return -1;
    }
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
        using Clock = std::chrono::steady_clock;
        try {
            UdpClient multicast(kMulticastGroup, kDiscoveryPort);
            const bool hasMulticast = multicast.create() && multicast.setSendTimeout(500);
            const auto announce = encodeFrame(MsgType::Announce, encode(self));
            const auto ack = encodeFrame(MsgType::AnnounceAck, encode(self));
            auto next = Clock::now();
            Bytes buffer(65536);
            while (!stop_) {
                if (announce_.exchange(false) || Clock::now() >= next) {
                    listener->send(announce.data(), announce.size());
                    if (hasMulticast) multicast.send(announce.data(), announce.size());
                    next = Clock::now() + std::chrono::seconds(2);
                }
                sockaddr_in source{};
                const int count = listener->receiveFrom(buffer, source);
                if (count == 0) continue;
                if (count < 0) throw std::runtime_error("UDP 发现接收失败");
                Frame frame;
                DeviceInfo peer;
                if (count > 512 || !decodeFrame(Bytes(buffer.begin(), buffer.begin() + count), frame) ||
                    (frame.type != MsgType::Announce && frame.type != MsgType::AnnounceAck) ||
                    !decode(frame.payload, peer) || peer.device_id == self.device_id) continue;
                char address[INET_ADDRSTRLEN]{};
                if (!inet_ntop(AF_INET, &source.sin_addr, address, sizeof(address))) continue;
                peer.ip = address;
                onFound(peer);
                if (frame.type == MsgType::Announce && hasMulticast) {
                    // 多播回复，同一主机上绑定发现端口的多个实例均可收到。
                    multicast.send(ack.data(), ack.size());
                }
            }
        } catch (const std::exception& error) {
            std::cerr << "设备发现停止：" << error.what() << '\n';
        }
    });
}

void Discovery::stop()
{
    stop_ = true;
    if (worker_.joinable()) worker_.join();
}

std::string hostName()
{
    initializeNetworking();
    char hostname[256]{};
    if (gethostname(hostname, sizeof(hostname) - 1) != 0) return "lsx-transfer";
    return hostname;
}

} // namespace lsx::transfer
