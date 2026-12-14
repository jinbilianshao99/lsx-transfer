#include "core/TcpSocket.h"

#include <thread>

namespace lsx::transfer {
detail::TcpFault detail::classifyConnectError(int error)
{
#ifdef _WIN32
    if (error == WSAECONNREFUSED) return TcpFault::Refused;
    if (error == WSAETIMEDOUT) return TcpFault::Timeout;
    if (error == WSAEHOSTUNREACH || error == WSAENETUNREACH) return TcpFault::Unreachable;
#else
    if (error == ECONNREFUSED) return TcpFault::Refused;
    if (error == ETIMEDOUT) return TcpFault::Timeout;
    if (error == EHOSTUNREACH || error == ENETUNREACH) return TcpFault::Unreachable;
#endif
    return TcpFault::Other;
}

namespace {
[[noreturn]] void connectError(int error)
{
    using detail::TcpError;
    using detail::TcpFault;
    const auto fault = detail::classifyConnectError(error);
    switch (fault) {
    case TcpFault::Refused: throw TcpError(fault, "TCP 连接被拒绝");
    case TcpFault::Unreachable: throw TcpError(fault, "TCP 网络或主机不可达");
    case TcpFault::Timeout: throw TcpError(fault, "TCP 连接超时");
    default: throw TcpError(fault, "TCP 连接失败");
    }
}

constexpr auto ioTimeout = std::chrono::seconds(90);

void checkWait(std::chrono::steady_clock::time_point deadline, const std::atomic<bool>* cancel)
{
    detail::checkIoCancellation(cancel);
    if (std::chrono::steady_clock::now() >= deadline) throw detail::TcpError(detail::TcpFault::Timeout, "TCP 操作超时");
}
}

TcpSocket::TcpSocket(Handle handle) : TcpSocket()
{
    handle_ = handle;
    if (*this && !nonblocking()) throw std::runtime_error("无法设置 TCP 非阻塞模式");
}

TcpSocket TcpSocket::create()
{
    initializeNetworking();
    TcpSocket socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!socket) throw std::runtime_error("无法创建 TCP socket");
    return socket;
}

bool TcpSocket::nonblocking() const
{
#ifdef _WIN32
    unsigned long enabled = 1;
    return ioctlsocket(handle_, FIONBIO, &enabled) == 0;
#else
    const int flags = fcntl(handle_, F_GETFL);
    return flags >= 0 && fcntl(handle_, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

bool TcpSocket::retry()
{
#ifdef _WIN32
    const auto error = WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAEINTR || error == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == EINPROGRESS;
#endif
}

bool TcpSocket::wait(bool writing, int milliseconds) const
{
#ifdef _WIN32
    fd_set ready{}, failed{};
    FD_SET(handle_, &ready);
    FD_SET(handle_, &failed);
    timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
    const auto result = select(0, writing ? nullptr : &ready, writing ? &ready : nullptr,
                               &failed, &timeout);
#else
    pollfd fd{handle_, static_cast<short>(writing ? POLLOUT : POLLIN), 0};
    const auto result = poll(&fd, 1, milliseconds);
#endif
    if (result < 0 && !retry()) throw std::runtime_error("TCP socket 等待失败");
    return result > 0;
}

void TcpSocket::waitForIo(bool writing, Clock::time_point deadline,
                          const std::atomic<bool>* cancel) const
{
    for (;;) {
        detail::checkIoCancellation(cancel);
        const auto now = Clock::now();
        if (now >= deadline) throw detail::TcpError(detail::TcpFault::Timeout, "TCP 操作超时");
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count();
        // 无取消令牌时无须每秒唤醒 40 次；仍限制传给系统的整数时长。
        const int slice = cancel ? 25 : 60000;
        if (!wait(writing, left > slice ? slice : static_cast<int>(left))) continue;
        checkWait(deadline, cancel);
        return;
    }
}

TcpSocket TcpSocket::connectTo(const DeviceInfo& peer, const std::atomic<bool>* cancel)
{
    detail::checkIoCancellation(cancel);
    auto socket = create();
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(peer.tcp_port);
    if (!peer.tcp_port || !detail::parsePeerAddress(peer.ip, address.sin_addr))
        throw std::runtime_error("请输入有效的 IPv4 地址和端口");
    detail::checkIoCancellation(cancel);
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    if (::connect(socket.handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
#ifdef _WIN32
        const int initialError = WSAGetLastError();
#else
        const int initialError = errno;
#endif
        if (!retry()) connectError(initialError);
        socket.waitForIo(true, deadline, cancel);
        int error = 0;
        socklen_t size = sizeof(error);
        if (getsockopt(socket.handle_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0)
            throw detail::TcpError(detail::TcpFault::Other, "无法获取 TCP 连接状态");
        if (error != 0) connectError(error);
    }
    checkWait(deadline, cancel);
    return socket;
}

TcpSocket TcpSocket::listener(std::uint16_t port, BindScope scope)
{
    auto socket = create();
    const int enabled = 1;
#ifdef _WIN32
    constexpr auto option = SO_EXCLUSIVEADDRUSE;
#else
    constexpr auto option = SO_REUSEADDR;
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(scope == BindScope::Loopback ? INADDR_LOOPBACK : INADDR_ANY);
    if (setsockopt(socket.handle_, SOL_SOCKET, option, reinterpret_cast<const char*>(&enabled),
                   sizeof(enabled)) != 0 ||
        bind(socket.handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(socket.handle_, SOMAXCONN) != 0)
        throw std::runtime_error("无法监听 TCP 端口 " + std::to_string(port));
    return socket;
}

std::uint16_t TcpSocket::localPort() const
{
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    if (getsockname(handle_, reinterpret_cast<sockaddr*>(&address), &size) != 0)
        throw std::runtime_error("无法读取 TCP 监听端口");
    return ntohs(address.sin_port);
}

TcpSocket TcpSocket::acceptOne(DeviceInfo& peer, const std::atomic<bool>& stop) const
{
    if (stop) return {};
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    // 仅此路径手动设置非阻塞，失败只丢弃本次连接，不中断监听。
    TcpSocket connection;
    connection.handle_ = accept(handle_, reinterpret_cast<sockaddr*>(&address), &size);
    if (!connection) {
#ifdef _WIN32
        const int error = WSAGetLastError();
#else
        const int error = errno;
#endif
        const auto action = detail::classifyAcceptError(error);
        if (action == detail::AcceptError::Fatal)
            throw std::runtime_error("接受 TCP 连接失败，系统错误码 " + std::to_string(error));
        if (action == detail::AcceptError::Backoff)
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        return {};
    }
    if (stop || !connection.nonblocking()) return {};
    char text[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &address.sin_addr, text, sizeof(text))) return {};
    peer.ip = text;
    return connection;
}

void TcpSocket::write(const Bytes& bytes, const std::atomic<bool>* cancel) const
{
    writeUntil(bytes, cancel, Clock::now() + ioTimeout);
}

void TcpSocket::writeUntil(const Bytes& bytes, const std::atomic<bool>* cancel,
                           Clock::time_point deadline) const
{
#ifdef _WIN32
    constexpr int flags = 0;
#else
    constexpr int flags = MSG_NOSIGNAL;
#endif
    // 先直接尝试非阻塞 I/O，只在遇到背压时等待可写。
    checkWait(deadline, cancel);
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto sent = ::send(handle_, reinterpret_cast<const char*>(bytes.data() + offset),
                                 static_cast<int>(bytes.size() - offset), flags);
        if (sent > 0) {
            offset += static_cast<std::size_t>(sent);
            if (offset < bytes.size()) checkWait(deadline, cancel);
        } else if (sent == 0) throw std::runtime_error("对端已断开");
        else if (retry()) waitForIo(true, deadline, cancel);
        else throw std::runtime_error("TCP 发送失败");
    }
}

Bytes TcpSocket::read(std::size_t size, const std::atomic<bool>* cancel,
                      std::chrono::milliseconds timeout) const
{
    return readUntil(size, cancel, detail::readDeadline(timeout));
}

Bytes TcpSocket::readUntil(std::size_t size, const std::atomic<bool>* cancel,
                           Clock::time_point deadline) const
{
    checkWait(deadline, cancel);
    Bytes bytes(size);
    std::size_t offset = 0;
    while (offset < size) {
        checkWait(deadline, cancel);
        const auto received = recv(handle_, reinterpret_cast<char*>(bytes.data() + offset),
                                   static_cast<int>(size - offset), 0);
        if (received > 0) offset += static_cast<std::size_t>(received);
        else if (received == 0)
            throw detail::TcpError(offset == 0 ? detail::TcpFault::Closed : detail::TcpFault::Other,
                                   "对端已断开");
        else if (retry()) waitForIo(false, deadline, cancel);
        else throw std::runtime_error("TCP 接收失败");
    }
    return bytes;
}

} // namespace lsx::transfer
