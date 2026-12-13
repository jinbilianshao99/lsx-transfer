#pragma once

#include "core/Protocol.h"

namespace lsx::transfer::detail {

// IPv4 地址、广播地址为网络字节序，端口为主机字节序。
// 将系统调用与网卡选择/状态更新分开；测试实现不需要绑定端口或发送局域网报文。
struct DiscoveryInterface {
    std::uint32_t address;
    std::uint32_t broadcast;
    bool multicast;
};

class DiscoveryTransport {
public:
    virtual ~DiscoveryTransport() = default;
    virtual void listen() = 0;
    virtual std::vector<DiscoveryInterface> adapters() = 0;
    virtual bool membership(std::uint32_t address, bool join) = 0;
    virtual bool selectInterface(std::uint32_t address) = 0;
    virtual bool sendTo(const Bytes& message, std::uint32_t address, std::uint16_t port) = 0;
    // 0 表示本轮无数据，负数表示监听已不可用。
    virtual int receiveFrom(Bytes& buffer, std::uint32_t& address, std::uint16_t& port) = 0;
};

} // namespace lsx::transfer::detail
