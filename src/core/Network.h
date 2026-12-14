#pragma once

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>

namespace lsx::transfer {

enum class BindScope { All, Loopback };

inline void initializeNetworking()
{
#ifdef _WIN32
    static const struct Winsock {
        Winsock()
        {
            WSADATA data{};
            if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
                throw std::runtime_error("Winsock 初始化失败");
        }
        ~Winsock() { WSACleanup(); }
    } socketRuntime;
#endif
}

namespace detail {

// 直连、探测和传输采用相同的 IPv4 目标规则。仅校验地址本身，不推断路由或子网。
// inet_pton 只读取第一个 NUL 以前的部分，不接受只解析了前缀的 std::string。
inline bool parsePeerAddress(const std::string& ip, in_addr& address)
{
    in_addr parsed{};
    if (ip.find('\0') != std::string::npos || inet_pton(AF_INET, ip.c_str(), &parsed) != 1)
        return false;
    const auto prefix = ntohl(parsed.s_addr) >> 24;
    if (prefix == 0 || prefix >= 224) return false;
    address = parsed;
    return true;
}

// 大正数超时只延长等待。先判断毫秒能否转换为时钟刻度，再检查相加，
// 避免 milliseconds::max() 等长等待溢出为已经过去的时间点。
inline std::chrono::steady_clock::time_point readDeadline(std::chrono::milliseconds timeout)
{
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::milliseconds;
    const auto now = Clock::now();
    if (timeout <= Ms::zero()) return now;
    constexpr auto last = (Clock::time_point::max)();
    if (timeout > std::chrono::duration_cast<Ms>(last.time_since_epoch())) return last;
    const auto wait = std::chrono::ceil<Clock::duration>(timeout);
    return now > last - wait ? last : now + wait;
}

inline void checkIoCancellation(const std::atomic<bool>* cancel)
{
    if (cancel && *cancel) throw std::runtime_error("传输已取消");
}

// 端口 0 允许系统分配实际端口；INADDR_ANY 则必须确实绑定所有接口。
inline bool matchesListener(const sockaddr_in& requested, const sockaddr_in& bound)
{
    return requested.sin_family == AF_INET && bound.sin_family == AF_INET &&
           requested.sin_addr.s_addr == bound.sin_addr.s_addr && bound.sin_port != 0 &&
           (requested.sin_port == 0 || requested.sin_port == bound.sin_port);
}

// 失败可能只涉及队列中一条连接；仅监听描述符本身不可用时才让上层重建。
enum class AcceptError { Retry, Backoff, Fatal };

inline AcceptError classifyAcceptError(int error)
{
#ifdef _WIN32
    if (error == WSAEWOULDBLOCK || error == WSAEINTR || error == WSAEINPROGRESS ||
        error == WSAECONNRESET || error == WSAECONNABORTED || error == WSAETIMEDOUT)
        return AcceptError::Retry;
    if (error == WSAEMFILE || error == WSAENOBUFS) return AcceptError::Backoff;
#else
    if (error == EAGAIN || error == EWOULDBLOCK || error == EINTR || error == EINPROGRESS ||
        error == ECONNABORTED || error == ECONNRESET || error == ETIMEDOUT ||
        error == EPROTO || error == ENETDOWN || error == ENETUNREACH ||
        error == EHOSTUNREACH || error == ENOPROTOOPT || error == EPERM)
        return AcceptError::Retry;
#ifdef __linux__
    // Linux accept(2) 还可能直接转交新连接的网络错误。
    if (error == EHOSTDOWN || error == ENONET || error == EOPNOTSUPP)
        return AcceptError::Retry;
#endif
    if (error == EMFILE || error == ENFILE || error == ENOBUFS || error == ENOMEM)
        return AcceptError::Backoff;
#endif
    return AcceptError::Fatal;
}

} // namespace detail
} // namespace lsx::transfer
