#include "taz/peer_limits.hpp"

#include <algorithm>
#include <utility>

namespace taz {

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

}  // namespace taz
