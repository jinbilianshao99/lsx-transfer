#pragma once

#include "core/Protocol.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace lsx::transfer {

namespace detail { class DiscoveryTransport; }

class Discovery {
public:
    static constexpr std::uint16_t kDiscoveryPort = 45678;
    static constexpr const char* kMulticastGroup = "239.255.42.99";
    using Found = std::function<void(const DeviceInfo&)>;
    using TransportFactory = std::function<std::unique_ptr<detail::DiscoveryTransport>()>;

    struct Status {
        bool running = false;
        // 当前公告周期的网卡数、成功发送次数与失败次数（含入组/回调失败）。
        std::size_t interfaces = 0, sent = 0, failures = 0;
        std::string error;
    };

    Discovery() = default;
    explicit Discovery(TransportFactory factory) : factory_(std::move(factory)) {}
    ~Discovery();

    // 所有者线程串行 start/stop/析构。Found 在工作线程同步执行，不持锁；
    // 可 requestStop，不可 start 或销毁对象。只有所有者 stop 返回后才可释放回调资源。
    void start(const DeviceInfo& self, Found onFound);
    void requestStop() { stop_ = true; }
    void stop();
    bool running() const;
    Status status() const;
    // 已停止时应在所有者线程重启 start；announceNow 只唤起下一轮公告。
    void announceNow() { announce_ = true; }
    void probe(const std::string& ip);
    static std::vector<std::string> localAddresses();
    static bool isPeerAddress(const std::string& ip);

private:
    void run(detail::DiscoveryTransport& listener, const std::string& deviceId,
             const Bytes& identity, const Found& onFound);
    void publish(const Status& value);
    void finish(const std::string& reason = {});
    bool onWorker() const;

    TransportFactory factory_;
    std::atomic<bool> stop_{false}, announce_{false};
    std::thread worker_;
    mutable std::mutex statusMutex_;
    std::thread::id workerId_;
    Status status_;
    std::mutex probeMutex_;
    std::vector<std::uint32_t> probes_;
};

std::string hostName();

} // namespace lsx::transfer
