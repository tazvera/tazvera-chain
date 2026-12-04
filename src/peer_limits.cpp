#include "taz/peer_limits.hpp"

#include <algorithm>
#include <utility>

namespace taz {

std::uint64_t outbound_retry_delay_seconds(std::uint64_t base_seconds,
                                           std::uint64_t consecutive_failures,
                                           std::uint64_t max_seconds) noexcept {
    if (base_seconds == 0) return 0;
    if (consecutive_failures == 0) return base_seconds;

    // Never shorten the operator's requested polling interval. Saturate before multiplying
    // so even hostile/invalidly large counters cannot overflow the delay calculation.
    const std::uint64_t cap = std::max(base_seconds, max_seconds);
    std::uint64_t delay = base_seconds;
    for (std::uint64_t failure = 1; failure < consecutive_failures && delay < cap; ++failure) {
        if (delay > cap / 2) return cap;
        delay *= 2;
    }
    return std::min(delay, cap);
}

PeerRateLimiter::PeerRateLimiter(Config config) : config_(std::move(config)) {
    if (config_.max_attempts_per_window == 0) config_.max_attempts_per_window = 1;
    if (config_.window <= std::chrono::seconds::zero()) config_.window = std::chrono::seconds(1);
    if (config_.failures_before_cooldown == 0) config_.failures_before_cooldown = 1;
    if (config_.failure_cooldown < std::chrono::seconds::zero()) config_.failure_cooldown = std::chrono::seconds::zero();
    if (config_.max_tracked_sources == 0) config_.max_tracked_sources = 1;
}

void PeerRateLimiter::prune(TimePoint now) {
    const auto retention = std::max(config_.window, config_.failure_cooldown);
    for (auto it = entries_.begin(); it != entries_.end();) {
        const bool cooldown_over = it->second.blocked_until == TimePoint{} || it->second.blocked_until <= now;
        if (cooldown_over && now - it->second.last_seen >= retention)
            it = entries_.erase(it);
        else
            ++it;
    }
}

bool PeerRateLimiter::allow(std::string_view source, TimePoint now) {
    if (source.empty()) return false;
    auto it = entries_.find(source);
    if (it == entries_.end()) {
        prune(now);
        if (entries_.size() >= config_.max_tracked_sources) return false;
        Entry fresh;
        fresh.window_started = now;
        fresh.last_seen = now;
        it = entries_.emplace(std::string(source), fresh).first;
    }

    Entry& entry = it->second;
    if (entry.blocked_until != TimePoint{} && now < entry.blocked_until) return false;
    if (now - entry.window_started >= config_.window) {
        entry.window_started = now;
        entry.attempts = 0;
    }
    if (entry.attempts >= config_.max_attempts_per_window) return false;
    entry.last_seen = now;
    ++entry.attempts;
    return true;
}

void PeerRateLimiter::record_result(std::string_view source, bool success, TimePoint now) {
    const auto it = entries_.find(source);
    if (it == entries_.end()) return;
    Entry& entry = it->second;
    entry.last_seen = now;
    if (success) {
        entry.consecutive_failures = 0;
        entry.blocked_until = TimePoint{};
        return;
    }
    ++entry.consecutive_failures;
    if (entry.consecutive_failures >= config_.failures_before_cooldown) {
        entry.blocked_until = now + config_.failure_cooldown;
        entry.consecutive_failures = 0;
    }
}


AuthenticatedPeerSyncLimiter::AuthenticatedPeerSyncLimiter(Config config) : config_(std::move(config)) {
    if (config_.max_attempts_per_window == 0) config_.max_attempts_per_window = 1;
    if (config_.window <= std::chrono::seconds::zero()) config_.window = std::chrono::seconds(1);
    if (config_.max_tracked_identities == 0) config_.max_tracked_identities = 1;
}

void AuthenticatedPeerSyncLimiter::prune(TimePoint now) {
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (now - it->second.last_seen >= config_.window)
            it = entries_.erase(it);
        else
            ++it;
    }
}

bool AuthenticatedPeerSyncLimiter::allow(std::string_view identity, TimePoint now) {
    if (identity.empty()) return false;
    auto it = entries_.find(identity);
    if (it == entries_.end()) {
        prune(now);
        if (entries_.size() >= config_.max_tracked_identities) return false;
        Entry fresh;
        fresh.window_started = now;
        fresh.last_seen = now;
        it = entries_.emplace(std::string(identity), fresh).first;
    }

    Entry& entry = it->second;
    if (now - entry.window_started >= config_.window) {
        entry.window_started = now;
        entry.attempts = 0;
    }
    if (entry.attempts >= config_.max_attempts_per_window) return false;
    entry.last_seen = now;
    ++entry.attempts;
    return true;
}

GlobalSyncBudget::GlobalSyncBudget(Config config) : config_(std::move(config)) {
    if (config_.max_bytes_per_window == 0) config_.max_bytes_per_window = 1;
    if (config_.max_blocks_per_window == 0) config_.max_blocks_per_window = 1;
    if (config_.window <= std::chrono::seconds::zero()) config_.window = std::chrono::seconds(1);
}

void GlobalSyncBudget::reset_if_expired(TimePoint now) {
    if (!window_started_set_) {
        window_started_ = now;
        window_started_set_ = true;
        return;
    }
    if (now - window_started_ >= config_.window) {
        window_started_ = now;
        used_bytes_ = 0;
        used_blocks_ = 0;
    }
}

bool GlobalSyncBudget::consume(std::size_t bytes, std::size_t blocks, TimePoint now) {
    reset_if_expired(now);
    if (used_bytes_ > config_.max_bytes_per_window ||
        used_blocks_ > config_.max_blocks_per_window ||
        bytes > config_.max_bytes_per_window - used_bytes_ ||
        blocks > config_.max_blocks_per_window - used_blocks_)
        return false;
    used_bytes_ += bytes;
    used_blocks_ += blocks;
    return true;
}

}  // namespace taz