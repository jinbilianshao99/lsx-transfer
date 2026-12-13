#include "core/Discovery.h"
#include "core/DiscoveryTransport.h"
#include "core/TcpSocket.h"
#include "test_framework.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <thread>

using namespace lsx::transfer;

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

template<class Predicate>
bool eventually(Predicate ready)
{
    const auto deadline = Clock::now() + 2s;
    do {
        if (ready()) return true;
        std::this_thread::sleep_for(2ms);
    } while (Clock::now() < deadline);
    return false;
}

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
