#include "taz/peer_limits.hpp"

#include <chrono>
#include <iostream>
#include <string>

using namespace taz;
using namespace std::chrono_literals;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

int main() {
    using Clock = PeerRateLimiter::Clock;
    const auto start = Clock::time_point{} + 100s;

    // Per-source attempt window; another source has an independent budget.
    {
        PeerRateLimiter::Config cfg;
        cfg.max_attempts_per_window = 2;
        cfg.window = 60s;
        PeerRateLimiter limits(cfg);
        CHECK(limits.allow("192.0.2.1", start));
        CHECK(limits.allow("192.0.2.1", start + 1s));
        CHECK(!limits.allow("192.0.2.1", start + 2s));
        CHECK(limits.allow("192.0.2.2", start + 2s));
        CHECK(limits.allow("192.0.2.1", start + 60s));
    }

    // Three failed exchanges trigger a fixed cooldown; a successful exchange clears the failure streak.
    {
        PeerRateLimiter::Config cfg;
        cfg.max_attempts_per_window = 20;
        cfg.failures_before_cooldown = 3;
        cfg.failure_cooldown = 30s;
        PeerRateLimiter limits(cfg);
        for (int i = 0; i < 2; ++i) {
            CHECK(limits.allow("198.51.100.7", start + i * 1s));
            limits.record_result("198.51.100.7", false, start + i * 1s);
        }
        CHECK(limits.allow("198.51.100.7", start + 2s));
        limits.record_result("198.51.100.7", true, start + 2s);
        CHECK(limits.allow("198.51.100.7", start + 3s));
        limits.record_result("198.51.100.7", false, start + 3s);
        CHECK(limits.allow("198.51.100.7", start + 4s));
        limits.record_result("198.51.100.7", false, start + 4s);
        CHECK(limits.allow("198.51.100.7", start + 5s));
        limits.record_result("198.51.100.7", false, start + 5s);
        CHECK(!limits.allow("198.51.100.7", start + 6s));
        CHECK(!limits.allow("198.51.100.7", start + 34s));
        CHECK(limits.allow("198.51.100.7", start + 35s));
    }

    // Empty source IDs and the source table are both bounded.
    {
        PeerRateLimiter::Config cfg;
        cfg.max_tracked_sources = 1;
        PeerRateLimiter limits(cfg);
        CHECK(!limits.allow("", start));
        CHECK(limits.allow("203.0.113.1", start));
        CHECK(!limits.allow("203.0.113.2", start + 1s));
        CHECK(limits.allow("203.0.113.2", start + 60s));
        CHECK(limits.tracked_sources() == 1);
    }

    if (failures == 0) {
        std::cout << "peer rate-limit tests: all passed (3 cases)\n";
        return 0;
    }
    std::cerr << "peer rate-limit tests: " << failures << " failure(s)\n";
    return 1;
}
