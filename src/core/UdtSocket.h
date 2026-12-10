#pragma once

#include "core/Network.h"
#include "core/Protocol.h"

#include <udt.h>
#include <atomic>
#include <chrono>
#include <utility>

namespace lsx::transfer {

class UdtSocket {
public:
    UdtSocket() = default;
    explicit UdtSocket(UDTSOCKET handle) : handle_(handle) {}
    UdtSocket(UdtSocket&& other) noexcept
        : handle_(std::exchange(other.handle_, UDT::INVALID_SOCK)) {}
    UdtSocket& operator=(UdtSocket&& other) noexcept
    {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~UdtSocket();

    static UdtSocket connectTo(const DeviceInfo& peer, const std::atomic<bool>* cancel);
    static UdtSocket listener(std::uint16_t port);
    UdtSocket acceptOne(DeviceInfo& peer) const;
    void write(const Bytes& bytes, const std::atomic<bool>* cancel) const;
    Bytes read(std::size_t size, const std::atomic<bool>* cancel, std::chrono::seconds timeout) const;
    explicit operator bool() const { return handle_ != UDT::INVALID_SOCK; }

private:
    static UdtSocket create();
    UDTSOCKET handle_ = UDT::INVALID_SOCK;
};

} // namespace lsx::transfer
