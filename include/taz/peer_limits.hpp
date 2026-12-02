#pragma once

#include <chrono>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace taz {

// Bounded inbound connection-attempt accounting. Call allow() immediately after accept(),
// then record_result() after the bounded peer handshake/sync completes.
class PeerRateLimiter {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    struct Config {
        std::size_t max_attempts_per_window{12};
        std::chrono::seconds window{60};
        std::size_t failures_before_cooldown{3};
        std::chrono::seconds failure_cooldown{30};
        std::size_t max_tracked_sources{1024};
    };

    PeerRateLimiter() = default;
    explicit PeerRateLimiter(Config config);

    bool allow(std::string_view source, TimePoint now = Clock::now());
    void record_result(std::string_view source, bool success, TimePoint now = Clock::now());
    std::size_t tracked_sources() const noexcept { return entries_.size(); }

private:
    struct Entry {
        TimePoint window_started{};
        TimePoint blocked_until{};
        TimePoint last_seen{};
        std::size_t attempts{0};
        std::size_t consecutive_failures{0};
    };

    void prune(TimePoint now);
    Config config_;
    std::map<std::string, Entry, std::less<>> entries_;
};

}  // namespace taz
