#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace taz {

// Delay before the next outbound --peer poll after a consecutive failed round.
// The first failure waits base_seconds; later failures double up to max_seconds.
// A base interval above the cap is preserved. A zero base returns zero.
std::uint64_t outbound_retry_delay_seconds(std::uint64_t base_seconds,
                                           std::uint64_t consecutive_failures,
                                           std::uint64_t max_seconds = 300) noexcept;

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


// Post-authentication sync-attempt budget. Anonymous peers remain covered by the source-IP limiter.
class AuthenticatedPeerSyncLimiter {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    struct Config {
        std::size_t max_attempts_per_window{4};
        std::chrono::seconds window{60};
        std::size_t max_tracked_identities{1024};
    };

    AuthenticatedPeerSyncLimiter() = default;
    explicit AuthenticatedPeerSyncLimiter(Config config);

    bool allow(std::string_view identity, TimePoint now = Clock::now());
    std::size_t tracked_identities() const noexcept { return entries_.size(); }

private:
    struct Entry {
        TimePoint window_started{};
        TimePoint last_seen{};
        std::size_t attempts{0};
    };

    void prune(TimePoint now);
    Config config_;
    std::map<std::string, Entry, std::less<>> entries_;
};

}  // namespace taz