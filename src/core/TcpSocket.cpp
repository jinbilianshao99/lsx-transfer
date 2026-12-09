#include "core/TcpSocket.h"

namespace lsx::transfer {
namespace {
constexpr auto ioTimeout = std::chrono::seconds(90);
}

TcpSocket TcpSocket::create()
{
    initializeNetworking();
    TcpSocket socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!socket) throw std::runtime_error("无法创建 TCP socket");
    socket.nonblocking();
    return socket;
}

void TcpSocket::nonblocking() const
{
#ifdef _WIN32
    unsigned long enabled = 1;
    const bool ok = ioctlsocket(handle_, FIONBIO, &enabled) == 0;
#else
    const bool ok = fcntl(handle_, F_SETFL, O_NONBLOCK) == 0;
#endif
    if (!ok) throw std::runtime_error("无法设置 TCP 非阻塞模式");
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
    while (Clock::now() < deadline) {
        if (cancel && *cancel) throw std::runtime_error("传输已取消");
        if (wait(writing, 100)) return;
    }
    throw std::runtime_error("TCP 操作超时");
}

TcpSocket TcpSocket::connectTo(const DeviceInfo& peer, const std::atomic<bool>* cancel)
{
    auto socket = create();
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(peer.tcp_port);
    if (!peer.tcp_port || inet_pton(AF_INET, peer.ip.c_str(), &address.sin_addr) != 1)
        throw std::runtime_error("请输入有效的 IPv4 地址和端口");
    if (::connect(socket.handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        if (!retry()) throw std::runtime_error("无法连接到 " + peer.ip);
        socket.waitForIo(true, Clock::now() + std::chrono::seconds(5), cancel);
        int error = 0;
        socklen_t size = sizeof(error);
        if (getsockopt(socket.handle_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0 ||
            error != 0) throw std::runtime_error("无法连接到 " + peer.ip);
    }
    return socket;
}

TcpSocket TcpSocket::listener(std::uint16_t port)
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
    address.sin_addr.s_addr = htonl(INADDR_ANY);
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
    if (stop || !wait(false, 100)) return {};
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    TcpSocket connection(accept(handle_, reinterpret_cast<sockaddr*>(&address), &size));
    if (!connection) {
        if (retry()) return {};
        throw std::runtime_error("接受 TCP 连接失败");
    }
    connection.nonblocking();
    char text[INET_ADDRSTRLEN]{};
    if (inet_ntop(AF_INET, &address.sin_addr, text, sizeof(text))) peer.ip = text;
    return connection;
}

void TcpSocket::write(const Bytes& bytes, const std::atomic<bool>* cancel) const
{
    const auto deadline = Clock::now() + ioTimeout;
#ifdef _WIN32
    constexpr int flags = 0;
#else
    constexpr int flags = MSG_NOSIGNAL;
#endif
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        waitForIo(true, deadline, cancel);
        const auto sent = ::send(handle_, reinterpret_cast<const char*>(bytes.data() + offset),
                                 static_cast<int>(bytes.size() - offset), flags);
        if (sent > 0) offset += static_cast<std::size_t>(sent);
        else if (sent == 0) throw std::runtime_error("对端已断开");
        else if (!retry()) throw std::runtime_error("TCP 发送失败");
    }
}

Bytes TcpSocket::read(std::size_t size, const std::atomic<bool>* cancel,
                      std::chrono::seconds timeout) const
{
    const auto deadline = Clock::now() + timeout;
    Bytes bytes(size);
    std::size_t offset = 0;
    while (offset < size) {
        waitForIo(false, deadline, cancel);
        const auto received = recv(handle_, reinterpret_cast<char*>(bytes.data() + offset),
                                   static_cast<int>(size - offset), 0);
        if (received > 0) offset += static_cast<std::size_t>(received);
        else if (received == 0) throw std::runtime_error("对端已断开");
        else if (!retry()) throw std::runtime_error("TCP 接收失败");
    }
    return bytes;
}

} // namespace lsx::transfer
