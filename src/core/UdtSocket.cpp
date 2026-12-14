#include "core/UdtSocket.h"

#include <thread>

namespace lsx::transfer {
namespace {
using Clock = std::chrono::steady_clock;

std::runtime_error udtError(const char* message)
{
    return std::runtime_error(std::string(message) + " · " + UDT::getlasterror().getErrorMessage());
}

template <class Type>
void setOption(UDTSOCKET handle, UDT::SOCKOPT option, const Type& value)
{
    if (UDT::setsockopt(handle, 0, option, &value, sizeof(value)) == UDT::ERROR)
        throw udtError("无法配置 HRUFT 弱网连接");
}

void checkWait(Clock::time_point deadline, const std::atomic<bool>* cancel)
{
    detail::checkIoCancellation(cancel);
    if (Clock::now() >= deadline) throw std::runtime_error("HRUFT 操作超时");
}

void pauseUntil(Clock::time_point deadline, std::chrono::milliseconds interval)
{
    const auto next = Clock::now() + interval;
    std::this_thread::sleep_until(next < deadline ? next : deadline);
}

bool retryIo()
{
    const auto error = UDT::getlasterror().getErrorCode();
    return error == CUDTException::EASYNCSND || error == CUDTException::EASYNCRCV ||
           error == CUDTException::ETIMEOUT;
}

sockaddr_in endpoint(std::uint16_t port)
{
    sockaddr_in result{};
    result.sin_family = AF_INET;
    result.sin_port = htons(port);
    result.sin_addr.s_addr = htonl(INADDR_ANY);
    return result;
}
} // namespace

UdtSocket::~UdtSocket()
{
    if (*this) UDT::close(handle_);
}

UdtSocket UdtSocket::create()
{
    initializeNetworking();
    static const struct Runtime {
        Runtime()
        {
            if (UDT::startup() == UDT::ERROR) throw udtError("UDT4 初始化失败");
        }
        ~Runtime() { UDT::cleanup(); }
    } runtime;
    UdtSocket socket(UDT::socket(AF_INET, SOCK_STREAM, 0));
    if (!socket) throw udtError("无法创建 HRUFT 弱网连接");

    // HRUFT 按同一 MSS 将接收窗口折算为 UDT 的包数。保留 UDT 拥塞控制。
    constexpr int mss = 1400;
    constexpr int window = 10 * 1024 * 1024;
    constexpr int payload = mss - 28;
    constexpr int flightPackets = (window + payload - 1) / payload;
    setOption(socket.handle_, UDT_MSS, mss);
    setOption(socket.handle_, UDT_FC, flightPackets);
    setOption(socket.handle_, UDT_SNDBUF, window);
    setOption(socket.handle_, UDT_RCVBUF, window);
    setOption(socket.handle_, UDT_REUSEADDR, true);
    setOption(socket.handle_, UDT_SNDSYN, false);
    setOption(socket.handle_, UDT_RCVSYN, false);
    const linger flush{1, 5};
    setOption(socket.handle_, UDT_LINGER, flush);
    return socket;
}

UdtSocket UdtSocket::connectTo(const DeviceInfo& peer, const std::atomic<bool>* cancel)
{
    detail::checkIoCancellation(cancel);
    auto socket = create();
    auto address = endpoint(peer.tcp_port);
    if (!peer.tcp_port || !detail::parsePeerAddress(peer.ip, address.sin_addr))
        throw std::runtime_error("请输入有效的 IPv4 地址和端口");
    detail::checkIoCancellation(cancel);
    const auto deadline = Clock::now() + std::chrono::seconds(6);
    if (UDT::connect(socket.handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == UDT::ERROR)
        throw udtError("无法连接 HRUFT 对端");
    for (;;) {
        const auto state = UDT::getsockstate(socket.handle_);
        detail::checkIoCancellation(cancel);
        if (state >= BROKEN || Clock::now() >= deadline)
            throw std::runtime_error("HRUFT 连接失败。请确认对端支持弱网模式且允许对应 UDP 端口。");
        if (state == CONNECTED) return socket;
        pauseUntil(deadline, std::chrono::milliseconds(12));
    }
}

UdtSocket UdtSocket::listener(std::uint16_t port, BindScope scope)
{
    auto socket = create();
    auto address = endpoint(port);
    if (scope == BindScope::Loopback) address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (UDT::bind(socket.handle_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == UDT::ERROR)
        throw udtError("无法绑定 HRUFT UDP 端口");

    // UDT4 可能按端口复用尚未回收的通道，并不核对绑定地址。
    // 先确认实际监听范围；不匹配时交给上层的监听重试机制。
    sockaddr_in bound{};
    int length = sizeof(bound);
    if (UDT::getsockname(socket.handle_, reinterpret_cast<sockaddr*>(&bound), &length) == UDT::ERROR)
        throw udtError("无法读取 HRUFT UDP 绑定地址");
    if (length != sizeof(bound) || !detail::matchesListener(address, bound))
        throw std::runtime_error("HRUFT UDP 实际绑定地址或端口与配置不一致");
    if (UDT::listen(socket.handle_, 12) == UDT::ERROR)
        throw udtError("无法监听 HRUFT UDP 端口");
    return socket;
}

UdtSocket UdtSocket::acceptOne(DeviceInfo& peer) const
{
    auto address = endpoint(0);
    int length = sizeof(address);
    UdtSocket socket(UDT::accept(handle_, reinterpret_cast<sockaddr*>(&address), &length));
    if (!socket) {
        if (!retryIo()) throw udtError("接受 HRUFT 连接失败");
        if (UDT::getsockstate(handle_) != LISTENING)
            throw std::runtime_error("HRUFT 监听已失效");
        return {};
    }
    char text[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &address.sin_addr, text, sizeof(text))) return {};
    peer.ip = text;
    return socket;
}

void UdtSocket::write(const Bytes& bytes, const std::atomic<bool>* cancel) const
{
    writeUntil(bytes, cancel, Clock::now() + std::chrono::seconds(90));
}

void UdtSocket::writeUntil(const Bytes& bytes, const std::atomic<bool>* cancel,
                           Clock::time_point deadline) const
{
    if (bytes.empty()) checkWait(deadline, cancel);
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        checkWait(deadline, cancel);
        const auto count = UDT::send(handle_, reinterpret_cast<const char*>(bytes.data() + offset),
                                     static_cast<int>(bytes.size() - offset), 0);
        if (count > 0) offset += static_cast<std::size_t>(count);
        else if (count < 0 && !retryIo()) throw udtError("HRUFT 发送失败");
        else pauseUntil(deadline, std::chrono::milliseconds(8));
    }
}

Bytes UdtSocket::read(std::size_t size, const std::atomic<bool>* cancel,
                      std::chrono::milliseconds timeout) const
{
    return readUntil(size, cancel, detail::readDeadline(timeout));
}

Bytes UdtSocket::readUntil(std::size_t size, const std::atomic<bool>* cancel,
                           Clock::time_point deadline) const
{
    checkWait(deadline, cancel);
    Bytes bytes(size);
    std::size_t offset = 0;
    while (offset < size) {
        checkWait(deadline, cancel);
        const auto count = UDT::recv(handle_, reinterpret_cast<char*>(bytes.data() + offset),
                                     static_cast<int>(size - offset), 0);
        if (count > 0) offset += static_cast<std::size_t>(count);
        else if (count == 0) throw std::runtime_error("HRUFT 对端已断开");
        else if (!retryIo()) throw udtError("HRUFT 接收失败");
        else pauseUntil(deadline, std::chrono::milliseconds(8));
    }
    return bytes;
}
} // namespace lsx::transfer
