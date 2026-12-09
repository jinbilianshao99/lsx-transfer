#pragma once

#include "core/Network.h"
#include "core/Protocol.h"

#include <atomic>
#include <chrono>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#endif

namespace lsx::transfer {

class TcpSocket {
public:
#ifdef _WIN32
    using Handle = SOCKET;
    static constexpr Handle invalid = INVALID_SOCKET;
#else
    using Handle = int;
    static constexpr Handle invalid = -1;
#endif

    TcpSocket() = default;
    explicit TcpSocket(Handle handle) : handle_(handle) {}
    TcpSocket(TcpSocket&& other) noexcept : handle_(std::exchange(other.handle_, invalid)) {}
    TcpSocket& operator=(TcpSocket&& other) noexcept
    {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~TcpSocket()
    {
        if (handle_ == invalid) return;
#ifdef _WIN32
        closesocket(handle_);
#else
        close(handle_);
#endif
    }

    static TcpSocket connectTo(const DeviceInfo& peer, const std::atomic<bool>* cancel);
    static TcpSocket listener(std::uint16_t port);
    TcpSocket acceptOne(DeviceInfo& peer, const std::atomic<bool>& stop) const;
    std::uint16_t localPort() const;
    void write(const Bytes& bytes, const std::atomic<bool>* cancel) const;
    Bytes read(std::size_t size, const std::atomic<bool>* cancel,
               std::chrono::seconds timeout = std::chrono::seconds(90)) const;
    explicit operator bool() const { return handle_ != invalid; }

private:
    using Clock = std::chrono::steady_clock;
    static TcpSocket create();
    void nonblocking() const;
    bool wait(bool writing, int milliseconds) const;
    void waitForIo(bool writing, Clock::time_point deadline, const std::atomic<bool>* cancel) const;
    static bool retry();
    Handle handle_ = invalid;
};

} // namespace lsx::transfer
