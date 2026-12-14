#pragma once

#include "core/Protocol.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <utility>

namespace lsx::transfer::cli {

// Suppress repeated announcements, not updates. The same device may be
// reachable through more than one interface. Bound retained display state
// even when a long-running --discover sees many short-lived probe IDs.
class DiscoveryListing {
    using Clock = std::chrono::steady_clock;
    struct Entry {
        std::string name;
        std::uint16_t port;
        Clock::time_point seen;
    };
    std::map<std::pair<std::string, std::string>, Entry> entries_;

public:
    static constexpr std::size_t capacity = 512;

    bool update(const DeviceInfo& peer, Clock::time_point now = Clock::now())
    {
        const auto key = std::make_pair(peer.device_id, peer.ip);
        const auto match = entries_.find(key);
        if (match != entries_.end()) {
            auto& last = match->second;
            const bool changed = last.name != peer.name || last.port != peer.tcp_port ||
                                 now - last.seen > std::chrono::milliseconds(8500);
            last.seen = now;
            if (changed) {
                last.name = peer.name;
                last.port = peer.tcp_port;
            }
            return changed;
        }
        if (entries_.size() == capacity) {
            const auto oldest = std::min_element(entries_.begin(), entries_.end(),
                [](const auto& a, const auto& b) { return a.second.seen < b.second.seen; });
            entries_.erase(oldest);
        }
        entries_.emplace(key, Entry{peer.name, peer.tcp_port, now});
        return true;
    }
};

} // namespace lsx::transfer::cli
