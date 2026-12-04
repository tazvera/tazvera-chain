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

    // Outbound retry delay doubles after consecutive failures, caps at five minutes,
    // resets when the caller passes zero failures, and never shortens the base interval.
    {
        CHECK(outbound_retry_delay_seconds(1, 0) == 1);
        CHECK(outbound_retry_delay_seconds(1, 1) == 1);
        CHECK(outbound_retry_delay_seconds(1, 2) == 2);
        CHECK(outbound_retry_delay_seconds(1, 3) == 4);
        CHECK(outbound_retry_delay_seconds(1, 9) == 256);
        CHECK(outbound_retry_delay_seconds(1, 10) == 300);
        CHECK(outbound_retry_delay_seconds(1, 1000) == 300);
        CHECK(outbound_retry_delay_seconds(60, 1) == 60);
        CHECK(outbound_retry_delay_seconds(60, 2) == 120);
        CHECK(outbound_retry_delay_seconds(60, 3) == 240);
        CHECK(outbound_retry_delay_seconds(60, 4) == 300);
        CHECK(outbound_retry_delay_seconds(3600, 100) == 3600);
        CHECK(outbound_retry_delay_seconds(0, 5) == 0);
        CHECK(outbound_retry_delay_seconds(10, 5, 25) == 25);
    }

    // Authenticated identities receive an independent post-proof sync-attempt budget.
    {
        AuthenticatedPeerSyncLimiter::Config cfg;
        cfg.max_attempts_per_window = 2;
        cfg.window = 60s;
        AuthenticatedPeerSyncLimiter limits(cfg);
        CHECK(!limits.allow("", start));
        CHECK(limits.allow("peer-A", start));
        CHECK(limits.allow("peer-A", start + 1s));
        CHECK(!limits.allow("peer-A", start + 2s));
        CHECK(limits.allow("peer-B", start + 2s));
        CHECK(limits.allow("peer-A", start + 60s));
    }

    // Identity tracking is bounded; stale identities can be evicted for new peers.
    {
        AuthenticatedPeerSyncLimiter::Config cfg;
        cfg.max_attempts_per_window = 1;
        cfg.max_tracked_identities = 1;
        AuthenticatedPeerSyncLimiter limits(cfg);
        CHECK(limits.allow("peer-A", start));
        CHECK(!limits.allow("peer-A", start + 1s));
        CHECK(!limits.allow("peer-A", start + 30s));
        CHECK(!limits.allow("peer-B", start + 30s));
        CHECK(limits.allow("peer-B", start + 60s));
        CHECK(limits.tracked_identities() == 1);
    }

    // Aggregate work is shared by every peer handled by this node process.
    {
        GlobalSyncBudget::Config cfg;
        cfg.max_bytes_per_window = 10;
        cfg.max_blocks_per_window = 2;
        cfg.window = 60s;
        GlobalSyncBudget budget(cfg);
        CHECK(budget.consume(6, 1, start));
        CHECK(!budget.consume(5, 1, start + 1s)); // rejected charge is atomic
        CHECK(budget.used_bytes() == 6);
        CHECK(budget.used_blocks() == 1);
        CHECK(budget.consume(4, 1, start + 2s));
        CHECK(!budget.consume(0, 1, start + 3s));
        CHECK(budget.used_bytes() == 10);
        CHECK(budget.used_blocks() == 2);
        CHECK(budget.consume(10, 2, start + 60s)); // fixed window reset
        CHECK(budget.used_bytes() == 10);
        CHECK(budget.used_blocks() == 2);
    }

    // The production default is exactly 800 block-work units per 60-second window.
    // Reaching the cap is allowed; the next block is refused without increasing usage.
    {
        GlobalSyncBudget budget;
        for (std::size_t i = 0; i < 800; ++i)
            CHECK(budget.consume(0, 1, start));
        CHECK(budget.used_blocks() == 800);
        CHECK(!budget.consume(0, 1, start + 1s));
        CHECK(budget.used_blocks() == 800);
    }

    // A single oversized payload must not partially consume either counter.
    {
        GlobalSyncBudget::Config cfg;
        cfg.max_bytes_per_window = 8;
        cfg.max_blocks_per_window = 4;
        GlobalSyncBudget budget(cfg);
        CHECK(!budget.consume(9, 1, start));
        CHECK(budget.used_bytes() == 0);
        CHECK(budget.used_blocks() == 0);
        CHECK(budget.consume(8, 4, start + 1s));
        CHECK(!budget.consume(1, 1, start + 2s));
    }

    // Same-height fork validation charges the local prefix replay as work.
    {
        GlobalSyncBudget::Config cfg;
        cfg.max_bytes_per_window = 20;
        cfg.max_blocks_per_window = 10;
        GlobalSyncBudget budget(cfg);
        CHECK(budget.consume(5, 8, start));
        CHECK(!budget.consume(1, 3, start + 1s));
        CHECK(budget.used_bytes() == 5);
        CHECK(budget.used_blocks() == 8);
    }

    if (failures == 0) {
        std::cout << "peer rate-limit tests: all passed (10 cases)\n";
        return 0;
    }
    std::cerr << "peer rate-limit tests: " << failures << " failure(s)\n";
    return 1;
}