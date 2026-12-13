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
#include <stdexcept>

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

inline void checkIoCancellation(const std::atomic<bool>* cancel)
{
    if (cancel && *cancel) throw std::runtime_error("传输已取消");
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
