#pragma once

#include "core/Protocol.h"

#include <atomic>
#include <functional>
#include <thread>

namespace lsx::transfer {

class Discovery {
public:
    static constexpr std::uint16_t kDiscoveryPort = 45678;
    static constexpr const char* kMulticastGroup = "239.255.42.99";
    using Found = std::function<void(const DeviceInfo&)>;

    ~Discovery();
    void start(const DeviceInfo& self, Found onFound);
    void announceNow() { announce_ = true; }
    void stop();

private:
    std::atomic<bool> stop_{false}, announce_{false};
    std::thread worker_;
};

std::string hostName();

} // namespace lsx::transfer
