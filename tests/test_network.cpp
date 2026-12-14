#include "cli/DiscoveryListing.h"
#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/DiscoveryTransport.h"
#include "core/TcpSocket.h"
#include "core/Transfer.h"
#include "test_framework.h"
#include "LoopbackUdpBlock.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <future>
#include <thread>

using namespace lsx::transfer;

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

template<class Predicate>
bool eventually(Predicate ready, std::chrono::milliseconds timeout = 2s)
{
    const auto deadline = Clock::now() + timeout;
    do {
        if (ready()) return true;
        std::this_thread::sleep_for(2ms);
    } while (Clock::now() < deadline);
    return false;
}

struct Scratch {
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("lsx-network-" + randomId());
    Scratch() { std::filesystem::create_directory(root); }
    ~Scratch()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

template<class Action>
std::string failure(Action action)
{
    try {
        action();
    } catch (const std::runtime_error& error) {
        return error.what();
    }
    return {};
}

struct FakeNetwork {
    enum Link { Offline, Partial, Online };
    std::atomic<Link> link{Online};
    std::atomic<unsigned> joins{0}, leaves{0}, messages{0};
    std::atomic<bool> receiveError{false}, bindError{false};
    std::function<void()> onSend;
};

const DeviceInfo self{"self", "Local", "127.0.0.1", 45679, 0};

class FakeDiscovery final : public detail::DiscoveryTransport {
public:
    explicit FakeDiscovery(FakeNetwork& state) : state_(state) {}

    void listen() override
    {
        if (state_.bindError) throw std::runtime_error("bind");
    }

    std::vector<detail::DiscoveryInterface> adapters() override
    {
        if (state_.link == FakeNetwork::Offline) return {};
        const auto shared = htonl(0x7f0000ff);
        return {{htonl(0x7f000001), shared, true}, {htonl(0x7f000002), shared, true}};
    }

    bool membership(std::uint32_t address, bool join) override
    {
        if (!join) ++state_.leaves;
        else ++state_.joins;
        return !join || state_.link != FakeNetwork::Partial || address != htonl(0x7f000001);
    }

    bool selectInterface(std::uint32_t address) override
    {
        return state_.link != FakeNetwork::Partial || address != htonl(0x7f000001);
    }

    bool sendTo(const Bytes&, std::uint32_t address, std::uint16_t) override
    {
        if (state_.onSend) state_.onSend();
        return state_.link != FakeNetwork::Partial || address != htonl(INADDR_BROADCAST);
    }

    int receiveFrom(Bytes& buffer, std::uint32_t& address, std::uint16_t& port) override
    {
        if (state_.receiveError) return -1;
        if (state_.messages == 0) {
            std::this_thread::sleep_for(1ms);
            return 0;
        }
        --state_.messages;
        address = htonl(INADDR_LOOPBACK);
        port = Discovery::kDiscoveryPort;
        const auto frame = encodeFrame(MsgType::AnnounceAck,
                                      encode(DeviceInfo{"peer", "Peer", "", 45679, 0}));
        std::copy(frame.begin(), frame.end(), buffer.begin());
        return static_cast<int>(frame.size());
    }

private:
    FakeNetwork& state_;
};
} // namespace

LSX_TEST(Network, CliDiscoveryRefreshesChangedEndpoints)
{
    cli::DiscoveryListing listing;
    const auto start = Clock::time_point{};
    DeviceInfo peer{"id", "Peer", "127.0.0.1", 45679, 0};
    LSX_EXPECT_TRUE(listing.update(peer, start));
    LSX_EXPECT_TRUE(!listing.update(peer, start + 1s));
    ++peer.tcp_port;
    LSX_EXPECT_TRUE(listing.update(peer, start + 2s));
    peer.name = "新名称";
    LSX_EXPECT_TRUE(listing.update(peer, start + 3s));
    auto second = peer;
    second.ip = "127.0.0.2";
    LSX_EXPECT_TRUE(listing.update(second, start + 4s));
    LSX_EXPECT_TRUE(!listing.update(peer, start + 5s));
    LSX_EXPECT_TRUE(!listing.update(second, start + 6s));
    LSX_EXPECT_TRUE(listing.update(peer, start + 14s));
    // At capacity the least recently seen entry goes, not the newest one.
    for (std::size_t i = 0; i < cli::DiscoveryListing::capacity - 1; ++i) {
        auto probe = peer;
        probe.device_id = std::to_string(i);
        LSX_EXPECT_TRUE(listing.update(probe, start + 14s));
    }
    LSX_EXPECT_TRUE(!listing.update(peer, start + 14s));
    LSX_EXPECT_TRUE(listing.update(second, start + 14s));
}

LSX_TEST(Network, ClassifiesAcceptErrors)
{
#ifdef _WIN32
    constexpr int drop = WSAECONNRESET, pressure = WSAENOBUFS, invalid = WSAENOTSOCK;
#else
    constexpr int drop = ECONNABORTED, pressure = EMFILE, invalid = EBADF;
#endif
    LSX_EXPECT_EQ(detail::classifyAcceptError(drop), detail::AcceptError::Retry);
    LSX_EXPECT_EQ(detail::classifyAcceptError(pressure), detail::AcceptError::Backoff);
    LSX_EXPECT_EQ(detail::classifyAcceptError(invalid), detail::AcceptError::Fatal);
}

LSX_TEST(Network, PreCancelledTcpDoesNotConnect)
{
    auto server = TcpSocket::listener(0, BindScope::Loopback);
    const DeviceInfo remote{"server", "Server", "127.0.0.1", server.localPort(), 0};
    std::atomic<bool> cancel{true}, stop{false};
    DeviceInfo peer;
    LSX_EXPECT_EQ(failure([&] { TcpSocket::connectTo(remote, &cancel); }), "传输已取消");
    // 客户端抛取消并不足以证明服务端未收到连接。
    for (int n = 0; n < 8; ++n) {
        LSX_EXPECT_TRUE(!server.acceptOne(peer, stop));
        std::this_thread::sleep_for(2ms);
    }
    cancel = false;
    const auto client = TcpSocket::connectTo(remote, &cancel);
    LSX_EXPECT_TRUE(eventually([&] { return bool(server.acceptOne(peer, stop)); }));
    LSX_EXPECT_EQ(peer.ip, "127.0.0.1");
    LSX_EXPECT_TRUE(!server.acceptOne(peer, stop));
}

LSX_TEST(Network, ListenerAddressContract)
{
    // 只比较本地结构，不实际绑定或探测任何接口。
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = htons(45679);
    auto all = local;
    all.sin_addr.s_addr = htonl(INADDR_ANY);
    LSX_EXPECT_TRUE(detail::matchesListener(local, local));
    LSX_EXPECT_TRUE(detail::matchesListener(all, all));
    LSX_EXPECT_TRUE(!detail::matchesListener(local, all));
    LSX_EXPECT_TRUE(!detail::matchesListener(all, local));

    auto assigned = local;
    assigned.sin_port = htons(49152);
    LSX_EXPECT_TRUE(!detail::matchesListener(local, assigned));
    local.sin_port = 0;
    LSX_EXPECT_TRUE(detail::matchesListener(local, assigned));
    LSX_EXPECT_TRUE(!detail::matchesListener(local, local));
    assigned.sin_family = AF_UNSPEC;
    LSX_EXPECT_TRUE(!detail::matchesListener(local, assigned));
}

LSX_TEST(Network, TcpSegmentsAndAbsoluteDeadline)
{
    auto server = TcpSocket::listener(0, BindScope::Loopback);
    const DeviceInfo remote{"server", "Server", "127.0.0.1", server.localPort(), 0};
    std::atomic<bool> stop{false};
    auto client = TcpSocket::connectTo(remote, nullptr);
    DeviceInfo peer;
    TcpSocket socket;
    LSX_EXPECT_TRUE(eventually([&] { socket = server.acceptOne(peer, stop); return bool(socket); }));
    const auto deadline = Clock::now() + 2s;
    client.writeUntil({1, 2}, nullptr, deadline);
    client.writeUntil({3, 4, 5}, nullptr, deadline);
    LSX_EXPECT_EQ(socket.readUntil(3, nullptr, deadline), Bytes({1, 2, 3}));
    // 已到期时即使数据已就绪，也不消耗后续字节。
    LSX_EXPECT_EQ(failure([&] { socket.readUntil(2, nullptr, Clock::now()); }), "TCP 操作超时");
    LSX_EXPECT_EQ(socket.readUntil(2, nullptr, deadline), Bytes({4, 5}));
    LSX_EXPECT_EQ(failure([&] { socket.read(1, nullptr, 10ms); }), "TCP 操作超时");
    socket.write({6}, nullptr);
    LSX_EXPECT_EQ(client.read(1, nullptr, 2s), Bytes({6}));
}

LSX_TEST(Network, DiscoveryRoutesAndRecovery)
{
    FakeNetwork state;
    state.link = FakeNetwork::Partial;
    Discovery discovery([&] { return std::make_unique<FakeDiscovery>(state); });
    discovery.start(self, {});
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().failures == 3; }));
    const auto partial = discovery.status();
    LSX_EXPECT_TRUE(partial.running && !partial.error.empty());
    LSX_EXPECT_EQ(partial.interfaces, 2u);
    LSX_EXPECT_EQ(partial.sent, 2u); // 同广播域去重，另一个出口仍然成功。
    state.link = FakeNetwork::Offline;
    discovery.announceNow();
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().interfaces == 0; }));
    LSX_EXPECT_EQ(state.leaves.load(), 1u);
    LSX_EXPECT_TRUE(!discovery.status().error.empty());
    state.link = FakeNetwork::Online;
    discovery.announceNow();
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().sent == 4; }));
    LSX_EXPECT_TRUE(discovery.status().error.empty());
    LSX_EXPECT_TRUE(state.joins >= 4);
    discovery.probe("127.0.0.1");
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().sent == 5; }));
    discovery.stop();
    LSX_EXPECT_TRUE(!discovery.running());
}

LSX_TEST(Network, DiscoveryFailureAndOwnerRestart)
{
    FakeNetwork state;
    Discovery discovery([&] { return std::make_unique<FakeDiscovery>(state); });
    state.bindError = true;
    LSX_EXPECT_EQ(failure([&] { discovery.start(self, {}); }), "bind");
    LSX_EXPECT_TRUE(!discovery.running());
    LSX_EXPECT_EQ(discovery.status().error, "bind");
    state.bindError = false;
    state.receiveError = true;
    discovery.start(self, {});
    LSX_EXPECT_TRUE(eventually([&] { return !discovery.running(); }));
    LSX_EXPECT_TRUE(!discovery.status().error.empty());
    state.receiveError = false;
    discovery.start(self, {});
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().sent > 0; }));
    LSX_EXPECT_TRUE(discovery.running() && discovery.status().error.empty());
    discovery.requestStop();
    discovery.stop();
    discovery.stop();
}

LSX_TEST(Network, DiscoveryCallbackCanRequestStop)
{
    FakeNetwork state;
    std::atomic<int> seen{0};
    std::atomic<bool> restartRejected{false};
    Discovery discovery([&] { return std::make_unique<FakeDiscovery>(state); });
    state.messages = 1;
    discovery.start(self, [&](const DeviceInfo& device) {
        if (device.ip != "127.0.0.1") return;
        if (++seen == 1) throw std::runtime_error("callback");
        try { discovery.start(self, {}); }
        catch (const std::logic_error&) { restartRejected = true; }
        discovery.stop(); // 回调内不会等待自身；所有者稍后回收。
    });
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().error.find("callback") != std::string::npos; }));
    LSX_EXPECT_TRUE(discovery.running());
    state.messages = 1;
    LSX_EXPECT_TRUE(eventually([&] { return !discovery.running(); }));
    discovery.stop();
    LSX_EXPECT_TRUE(restartRejected);
    LSX_EXPECT_EQ(seen.load(), 2);
}

LSX_TEST(Network, TcpCancellationBeforeAndDuringIo)
{
    auto server = TcpSocket::listener(0, BindScope::Loopback);
    const DeviceInfo remote{"server", "Server", "127.0.0.1", server.localPort(), 0};
    std::atomic<bool> cancel{false};
    auto client = TcpSocket::connectTo(remote, nullptr);
    DeviceInfo peer;
    TcpSocket socket;
    LSX_EXPECT_TRUE(eventually([&] { socket = server.acceptOne(peer, cancel); return bool(socket); }));

    client.write({7}, nullptr);
    cancel = true;
    LSX_EXPECT_EQ(failure([&] { socket.read(1, &cancel); }), "传输已取消");
    LSX_EXPECT_EQ(failure([&] { socket.read(0, &cancel); }), "传输已取消");
    LSX_EXPECT_EQ(failure([&] { client.write({}, &cancel); }), "传输已取消");
    LSX_EXPECT_EQ(failure([&] { client.write({8}, &cancel); }), "传输已取消");
    LSX_EXPECT_EQ(failure([&] { client.writeUntil({9}, nullptr, Clock::now()); }), "TCP 操作超时");
    cancel = false;
    LSX_EXPECT_EQ(socket.read(1, &cancel, 2s), Bytes({7}));

    auto interrupt = std::async(std::launch::async, [&] {
        std::this_thread::sleep_for(15ms);
        cancel = true;
    });
    const auto result = failure([&] { socket.read(1, &cancel, 2s); });
    interrupt.get();
    LSX_EXPECT_EQ(result, "传输已取消");
    cancel = false;
    client.write({10}, &cancel);
    LSX_EXPECT_EQ(socket.read(1, &cancel, 2s), Bytes({10}));
}

LSX_TEST(Network, DiscoveryCoalescesOnlyPendingProbes)
{
    FakeNetwork state;
    Discovery discovery([&] { return std::make_unique<FakeDiscovery>(state); });
    state.messages = 1;
    discovery.start(self, [&](const DeviceInfo&) {
        // 在工作线程的回调中排入同一批探测，无须依赖调度时序。
        for (int i = 0; i < 3; ++i) discovery.probe("127.0.0.1");
        discovery.probe("127.0.0.2");
    });
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().sent == 6; }));
    discovery.probe("127.0.0.1");
    LSX_EXPECT_TRUE(eventually([&] { return discovery.status().sent == 7; }));
    discovery.stop();
}

LSX_TEST(Network, DiscoveryStopsBetweenDestinations)
{
    FakeNetwork state;
    Discovery discovery([&] { return std::make_unique<FakeDiscovery>(state); });
    state.onSend = [&] { discovery.requestStop(); };
    discovery.start(self, {});
    LSX_EXPECT_TRUE(eventually([&] { return !discovery.running(); }));
    discovery.stop();
    LSX_EXPECT_EQ(discovery.status().sent, 1u);
    LSX_EXPECT_EQ(state.joins.load(), 0u);
}

LSX_TEST(Network, PeerAddressUsesWholeString)
{
    LSX_EXPECT_TRUE(Discovery::isPeerAddress("127.0.0.1"));
    LSX_EXPECT_TRUE(Discovery::isPeerAddress("192.168.0.1"));
    LSX_EXPECT_TRUE(!Discovery::isPeerAddress("0.0.0.0"));
    LSX_EXPECT_TRUE(!Discovery::isPeerAddress("224.0.0.1"));
    LSX_EXPECT_TRUE(!Discovery::isPeerAddress("255.255.255.255"));
    // 固定宽度字段读取时可能把尾部填充也带进 std::string。
    auto padded = self.ip;
    padded.resize(16, '\0');
    LSX_EXPECT_TRUE(!Discovery::isPeerAddress(padded));
}

LSX_TEST(Network, DiscoveryProbesOnlyPeerAddresses)
{
    // 只走内存传输。第一轮公告发四次，第二轮回调前只应多一次直连查询。
    FakeNetwork state;
    state.messages = 2;
    Discovery discovery([&] { return std::make_unique<FakeDiscovery>(state); });
    unsigned callbacks = 0;
    std::size_t sent = 0;
    discovery.start(self, [&](const DeviceInfo&) {
        if (++callbacks == 1) {
            discovery.probe("0.0.0.0");
            discovery.probe("224.0.0.1");
            discovery.probe("255.255.255.255");
            discovery.probe("127.0.0.1");
        } else {
            sent = discovery.status().sent;
            discovery.requestStop();
        }
    });
    LSX_EXPECT_TRUE(eventually([&] { return !discovery.running(); }));
    discovery.stop();
    LSX_EXPECT_EQ(callbacks, 2u);
    LSX_EXPECT_EQ(sent, 5u);
}

LSX_TEST(Network, TcpReadLargeTimeout)
{
    auto server = TcpSocket::listener(0, BindScope::Loopback);
    const DeviceInfo remote{"server", "Server", "127.0.0.1", server.localPort(), 0};
    std::atomic<bool> stop{false};
    auto client = TcpSocket::connectTo(remote, nullptr);
    DeviceInfo peer;
    TcpSocket socket;
    LSX_EXPECT_TRUE(eventually([&] { socket = server.acceptOne(peer, stop); return bool(socket); }));
    client.write({1, 2}, nullptr);
    LSX_EXPECT_EQ(failure([&] { socket.read(1, nullptr, 0ms); }), "TCP 操作超时");
    LSX_EXPECT_EQ(failure([&] { socket.read(1, nullptr, -1ms); }), "TCP 操作超时");
    LSX_EXPECT_EQ(socket.read(1, nullptr, (std::chrono::milliseconds::max)()), Bytes({1}));
    LSX_EXPECT_EQ(socket.read(1, nullptr, 2s), Bytes({2}));
}

LSX_TEST(Network, DistinguishesOperatingSystemConnectReasons)
{
    // Table-only check. Do not change routes, filters or probe an outside peer.
#ifdef _WIN32
    constexpr int refused = WSAECONNREFUSED, timeout = WSAETIMEDOUT;
    constexpr int host = WSAEHOSTUNREACH, net = WSAENETUNREACH, other = WSAEACCES;
#else
    constexpr int refused = ECONNREFUSED, timeout = ETIMEDOUT;
    constexpr int host = EHOSTUNREACH, net = ENETUNREACH, other = EACCES;
#endif
    LSX_EXPECT_EQ(detail::classifyConnectError(refused), detail::TcpFault::Refused);
    LSX_EXPECT_EQ(detail::classifyConnectError(timeout), detail::TcpFault::Timeout);
    LSX_EXPECT_EQ(detail::classifyConnectError(host), detail::TcpFault::Unreachable);
    LSX_EXPECT_EQ(detail::classifyConnectError(net), detail::TcpFault::Unreachable);
    LSX_EXPECT_EQ(detail::classifyConnectError(other), detail::TcpFault::Other);
}

LSX_TEST(Network, ConnectionCheckTargetsOneListenerAndCancels)
{
    std::atomic<bool> stop{false}, cancel{true};
    DeviceInfo accepted;
    auto server = TcpSocket::listener(0, BindScope::Loopback);
    DeviceInfo peer{"", "", "127.0.0.1", server.localPort(), 0};
    LSX_EXPECT_EQ(checkConnection(peer, &cancel).code, "cancelled");
    LSX_EXPECT_TRUE(!server.acceptOne(accepted, stop));
    cancel = false;
    auto check = std::async(std::launch::async, [&] { return checkConnection(peer, &cancel); });
    TcpSocket connection;
    LSX_EXPECT_TRUE(eventually([&] { connection = server.acceptOne(accepted, stop); return bool(connection); }));
    Frame first;
    LSX_EXPECT_TRUE(decodeFrame(connection.read(frameHeaderSize + 32, nullptr, 2s), first));
    LSX_EXPECT_EQ(first.type, MsgType::Hello);
    LSX_EXPECT_EQ(first.payload.size(), 32u);
    cancel = true;
    LSX_EXPECT_EQ(check.wait_for(2s), std::future_status::ready);
    const auto cancelled = check.get();
    LSX_EXPECT_TRUE(!cancelled.ok);
    LSX_EXPECT_EQ(cancelled.stage, "handshake");
    LSX_EXPECT_EQ(cancelled.code, "cancelled");
    LSX_EXPECT_TRUE(!server.acceptOne(accepted, stop));
}

LSX_TEST(Network, ConnectionCheckWaitsForActualChallenge)
{
    // A normal loopback socket accepts but never runs lsx-transfer.
    const auto server = TcpSocket::listener(0, BindScope::Loopback);
    const DeviceInfo peer{"", "", "127.0.0.1", server.localPort(), 0};
    std::atomic<bool> stop{false};
    for (const auto close : {true, false}) {
        auto check = std::async(std::launch::async, [&] { return checkConnection(peer); });
        TcpSocket connection;
        DeviceInfo accepted;
        LSX_EXPECT_TRUE(eventually([&] { connection = server.acceptOne(accepted, stop); return bool(connection); }));
        connection.read(frameHeaderSize + 32, nullptr, 2s);
        if (close) connection = TcpSocket{};
        LSX_EXPECT_EQ(check.wait_for(7s), std::future_status::ready);
        const auto result = check.get();
        LSX_EXPECT_TRUE(!result.ok);
        LSX_EXPECT_EQ(result.stage, "handshake");
        LSX_EXPECT_EQ(result.code, close ? "handshake_closed" : "timeout");
    }
}

LSX_TEST(Network, WeakListenerStopDuringConflict)
{
    Scratch scratch;
    test::LoopbackUdpBlock blocked;
    TransferOptions options;
    options.loopback_only = true;
    options.key = randomBytes(32);
    auto peer = self;
    peer.tcp_port = blocked.port;
    TransferManager receiver(peer, options);
    receiver.listen(scratch.root);
    LSX_EXPECT_TRUE(receiver.listening() && !receiver.weakListening());
    LSX_EXPECT_EQ(!receiver.weakListenerError().empty(), hruftAvailable());
    LSX_EXPECT_TRUE(receiver.listenerError().empty());
    for (int n = 0; n < 50; ++n) receiver.retryWeakListener();
    LSX_EXPECT_EQ(checkConnection(peer).code, "challenge_ok");
    const auto start = Clock::now();
    receiver.requestStop();
    receiver.stop();
    LSX_EXPECT_TRUE(Clock::now() - start < 1s);
    LSX_EXPECT_TRUE(!receiver.listening() && !receiver.weakListening());
    LSX_EXPECT_TRUE(receiver.weakListenerError().empty());
    blocked.release();
    receiver.retryWeakListener(); // never restart a stopped listener
    LSX_EXPECT_TRUE(!receiver.listening() && !receiver.weakListening());
}

#ifdef LSX_TRANSFER_WITH_UDT
LSX_TEST(Network, WeakListenerRecoversWithoutDroppingTcp)
{
    Scratch scratch;
    test::LoopbackUdpBlock blocked;
    const auto inbox = scratch.root / "recv";
    const auto tcpFile = scratch.root / "first.bin";
    const auto udpFile = scratch.root / "second.bin";
    std::ofstream(tcpFile, std::ios::binary) << "tcp-before-recovery";
    std::ofstream(udpFile, std::ios::binary) << "hruft-after-recovery";
    DeviceInfo target{"receiver", "Receiver", "127.0.0.1", blocked.port, 0};
    TransferOptions options;
    options.loopback_only = true;
    options.key = randomBytes(32);
    std::promise<void> offered, approve;
    auto approval = approve.get_future().share();
    TransferCallbacks callbacks;
    callbacks.accept = [&](const ReceiveRequest& request) {
        if (request.peer.device_id != self.device_id) return true;
        offered.set_value();
        return approval.wait_for(8s) == std::future_status::ready;
    };
    TransferManager receiver(target, options, callbacks), tcp(self, options);
    receiver.listen(inbox);
    LSX_EXPECT_TRUE(receiver.listening() && !receiver.weakListening());
    LSX_EXPECT_TRUE(!receiver.weakListenerError().empty());
    // The previous implementation stopped after six ~1s retries.
    std::this_thread::sleep_for(7400ms);
    LSX_EXPECT_TRUE(!receiver.weakListening() && !receiver.weakListenerError().empty());
    LSX_EXPECT_TRUE(checkConnection(target).ok);
    auto pending = std::async(std::launch::async, [&] { return tcp.sendFiles(target, {tcpFile}); });
    LSX_EXPECT_EQ(offered.get_future().wait_for(2s), std::future_status::ready);
    blocked.release();
    // No manual refresh or listener restart: keep a TCP offer open throughout.
    const auto recovered = eventually([&] { return receiver.weakListening(); }, 5s);
    approve.set_value();
    const auto first = pending.get();
    LSX_EXPECT_EQ(first.status, "ok");
    LSX_EXPECT_EQ(sha256File(tcpFile), sha256File(inbox / first.transfer_id / tcpFile.filename()));
    LSX_EXPECT_TRUE(recovered && receiver.weakListenerError().empty());
    LSX_EXPECT_TRUE(receiver.listening() && receiver.listenerError().empty());
    options.transport = FileTransport::Hruft;
    TransferManager weak({"weak", "HRUFT", "127.0.0.1", 45679, 0}, options);
    const auto second = weak.sendFiles(target, {udpFile});
    LSX_EXPECT_EQ(second.status, "ok");
    LSX_EXPECT_EQ(sha256File(udpFile), sha256File(inbox / second.transfer_id / udpFile.filename()));
}
#endif
