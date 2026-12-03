#include "taz/mempool.hpp"
#include <limits>

namespace taz {

bool Mempool::submit(const Transaction& tx, const State& state,
                     std::uint64_t current_height, std::string* error) {
    return submit(tx, state, current_height, error, nullptr);
}

bool Mempool::submit(const Transaction& tx, const State& state,
                     std::uint64_t current_height, std::string* error, Reject* why) {
    if (why) *why = Reject::Invalid;   // every refusal below is "the transaction is wrong" unless it says otherwise
    // A transaction can only be applied in the next block. There is no next
    // uint64_t height once the current height has reached its maximum.
    if (current_height == std::numeric_limits<std::uint64_t>::max()) {
        if (error) *error = "chain height exhausted";
        return false;
    }

    const std::uint64_t apply_h = current_height + 1;
    const Hash32 id = tx.txid();

    if (seen_.count(id)) {
        if (why) *why = Reject::Duplicate;
        if (error) *error = "duplicate transaction";
        return false;
    }
    if (txs_.size() >= max_capacity_) {
        if (why) *why = Reject::Full;
        if (error) *error = "mempool full";
        return false;
    }

    std::size_t from_count = 0;
    for (const auto& p : txs_) {
        if (p.from == tx.from) ++from_count;
    }
    if (from_count >= max_per_sender_) {
        if (why) *why = Reject::SenderLimit;
        if (error) *error = "too many pending txs from sender";
        return false;
    }
    if (tx.expiry_height != 0 && current_height > tx.expiry_height) {
        if (why) *why = Reject::Expired;
        if (error) *error = "transaction expired";
        return false;
    }

    State trial = state;
    trial.begin_block(apply_h);

    for (const auto& p : txs_) {
        const auto ar = trial.apply(p, apply_h);
        if (!ar.ok) continue;  // stale pool entries are skipped by selection too
    }

    const auto ar = trial.apply(tx, apply_h);
    if (!ar.ok) {
        if (error) *error = ar.error.empty() ? "transaction not applicable" : ar.error;
        return false;
    }

    txs_.push_back(tx);
    seen_.insert(id);
    if (why) *why = Reject::None;
    return true;
}

std::vector<Transaction> Mempool::select(const State& state,
                                         std::uint64_t current_height,
                                         std::size_t limit) const {
    std::vector<Transaction> out;

    // There is no representable next block height.
    if (current_height == std::numeric_limits<std::uint64_t>::max()) return out;

    State trial = state;
    const std::uint64_t apply_h = current_height + 1;
    trial.begin_block(apply_h);

    for (const auto& tx : txs_) {
        if (out.size() >= limit) break;
        if (tx.expiry_height != 0 && apply_h > tx.expiry_height) continue;

        const auto ar = trial.apply(tx, apply_h);
        if (!ar.ok) continue;
        out.push_back(tx);
    }
    return out;
}

Mempool::PendingInfo Mempool::pending_for(const Address& who, const State& state, std::uint64_t current_height) const {
    PendingInfo info;
    if (current_height == std::numeric_limits<std::uint64_t>::max()) { info.next_nonce = state.nonce(who); return info; }
    State trial = state;
    const std::uint64_t apply_h = current_height + 1;
    trial.begin_block(apply_h);
    for (const auto& tx : txs_) {
        if (tx.expiry_height != 0 && apply_h > tx.expiry_height) continue;
        if (!trial.apply(tx, apply_h).ok) continue;
        if (tx.from == who) ++info.pending;
    }
    info.next_nonce = trial.nonce(who);
    return info;
}

void Mempool::remove_included(const std::vector<Transaction>& included) {
    for (const auto& tx : included) seen_.erase(tx.txid());

    std::vector<Transaction> keep;
    keep.reserve(txs_.size());
    for (const auto& tx : txs_) {
        if (seen_.count(tx.txid())) keep.push_back(tx);
    }
    txs_.swap(keep);
}

std::size_t Mempool::resubmit(const std::vector<Transaction>& txs, const State& state, std::uint64_t current_height) {
    std::size_t back = 0;
    for (const auto& tx : txs) {
        std::string ignored;
        if (submit(tx, state, current_height, &ignored)) ++back;
    }
    return back;
}

void Mempool::drop_expired(std::uint64_t current_height) {
    std::vector<Transaction> keep;
    for (const auto& tx : txs_) {
        if (tx.expiry_height != 0 && current_height > tx.expiry_height) {
            seen_.erase(tx.txid());
            continue;
        }
        keep.push_back(tx);
    }
    txs_.swap(keep);
}

std::size_t Mempool::prune_stale(const State& state,
                                 std::uint64_t current_height) {
    // No next block exists at UINT64_MAX, so do not mutate the pool based on
    // an invented/wrapped height.
    if (current_height == std::numeric_limits<std::uint64_t>::max()) return 0;

    State trial = state;
    const std::uint64_t apply_h = current_height + 1;
    trial.begin_block(apply_h);

    std::vector<Transaction> keep;
    std::size_t removed = 0;
    for (const auto& tx : txs_) {
        const bool expired = tx.expiry_height != 0 && apply_h > tx.expiry_height;
        if (expired || !trial.apply(tx, apply_h).ok) {
            seen_.erase(tx.txid());
            ++removed;
            continue;
        }
        keep.push_back(tx);
    }
    txs_.swap(keep);
    return removed;
}

void Mempool::clear() {
    txs_.clear();
    seen_.clear();
}

}  // namespace taz
