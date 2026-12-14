#pragma once
#include "core/Discovery.h"
#include "core/TcpSocket.h"

namespace lsx::transfer::test {

// Hold a UDP socket only, leaving the same local TCP port available for a listener.
// No datagrams are sent; avoid the discovery port even if chosen by the host.
class LoopbackUdpBlock {
public:
    LoopbackUdpBlock()
    {
        initializeNetworking();
        for (int i = 0; i < 16; ++i) {
            const auto tcp = TcpSocket::listener(0, BindScope::Loopback);
            port = tcp.localPort();
            if (port == Discovery::kDiscoveryPort) continue;
            handle_ = ::socket(AF_INET, SOCK_DGRAM, 0);
            if (handle_ == TcpSocket::invalid) break;
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = htons(port);
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (::bind(handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
                return;
            release();
        }
        throw std::runtime_error("无法预留测试用回环 UDP 端口");
    }
    LoopbackUdpBlock(const LoopbackUdpBlock&) = delete;
    LoopbackUdpBlock& operator=(const LoopbackUdpBlock&) = delete;
    ~LoopbackUdpBlock() { release(); }

    void release()
    {
        if (handle_ == TcpSocket::invalid) return;
#ifdef _WIN32
        ::closesocket(handle_);
#else
        ::close(handle_);
#endif
        handle_ = TcpSocket::invalid;
    }
    std::uint16_t port = 0;

private:
    TcpSocket::Handle handle_ = TcpSocket::invalid;
};

} // namespace lsx::transfer::test
