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

namespace detail {
// The OS code must be read before cleanup or formatting. Do not infer refusal
// or a missing route from a timeout, a reset, or an arbitrary peer message.
enum class TcpFault { Refused, Unreachable, Timeout, Closed, Other };
TcpFault classifyConnectError(int error);
struct TcpError : std::runtime_error {
    TcpFault fault;
    TcpError(TcpFault value, const char* text) : std::runtime_error(text), fault(value) {}
};
} // namespace detail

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
    // 接管句柄并切换到非阻塞模式，保证直接尝试收发也能遵守截止时间。
    explicit TcpSocket(Handle handle);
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
    static TcpSocket listener(std::uint16_t port, BindScope scope = BindScope::All);
    // 非阻塞；无连接或单条连接失败时返回空，资源压力时短暂退避。
    TcpSocket acceptOne(DeviceInfo& peer, const std::atomic<bool>& stop) const;
    std::uint16_t localPort() const;
    void write(const Bytes& bytes, const std::atomic<bool>* cancel) const;
    Bytes read(std::size_t size, const std::atomic<bool>* cancel,
               std::chrono::milliseconds timeout = std::chrono::seconds(90)) const;
    // 上层可以让同一帧的多次读写共用截止点，避免分段后重新计时。
    void writeUntil(const Bytes& bytes, const std::atomic<bool>* cancel,
                    std::chrono::steady_clock::time_point deadline) const;
    Bytes readUntil(std::size_t size, const std::atomic<bool>* cancel,
                    std::chrono::steady_clock::time_point deadline) const;
    explicit operator bool() const { return handle_ != invalid; }

private:
    using Clock = std::chrono::steady_clock;
    static TcpSocket create();
    bool nonblocking() const;
    bool wait(bool writing, int milliseconds) const;
    void waitForIo(bool writing, Clock::time_point deadline, const std::atomic<bool>* cancel) const;
    static bool retry();
    Handle handle_ = invalid;
};

} // namespace lsx::transfer
