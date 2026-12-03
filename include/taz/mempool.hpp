#pragma once
#include "taz/state.hpp"
#include "taz/tx.hpp"
#include <cstddef>
#include <set>
#include <string>
#include <vector>

namespace taz {

// Local transaction queue for block building. Not a network gossip protocol.
// Why submit() said no, for callers that must answer differently (the HTTP API maps these to status codes).
enum class Reject { None, Invalid, Duplicate, Full, SenderLimit, Expired };

class Mempool {
public:
    explicit Mempool(std::size_t max_capacity = 10'000,
                     std::size_t max_per_sender = 64)
        : max_capacity_(max_capacity), max_per_sender_(max_per_sender) {}

    // Validate shape/signature/nonce/balance against `state` after applying
    // already-pooled txs in order. Rejects duplicates and capacity limits.
    bool submit(const Transaction& tx, const State& state, std::uint64_t current_height,
                std::string* error = nullptr);

    // The same, and says in *why* what kind of refusal it was (Invalid = the transaction itself is wrong:
    // signature, nonce, balance, fee, chain id, shape; the others are about the pool, not the transaction).
    bool submit(const Transaction& tx, const State& state, std::uint64_t current_height,
                std::string* error, Reject* why);

    // Transactions that still apply cleanly, in pool order, up to `limit`.
    std::vector<Transaction> select(const State& state, std::uint64_t current_height,
                                    std::size_t limit) const;

    // What a wallet needs before signing: how many transactions from `who` are waiting, and the nonce the next one
    // must carry (the account's nonce after every pending transaction that still applies has been applied, in pool order).
    struct PendingInfo { std::size_t pending{0}; std::uint64_t next_nonce{0}; };
    PendingInfo pending_for(const Address& who, const State& state, std::uint64_t current_height) const;

    void remove_included(const std::vector<Transaction>& included);
    void drop_expired(std::uint64_t current_height);
    // Remove entries that can no longer apply (their nonce was used by another transaction, the balance is gone,
    // a guardian vote came too late ...). Call after every accepted block so dead entries cannot fill the pool.
    // Returns how many were removed.
    std::size_t prune_stale(const State& state, std::uint64_t current_height);
    // Transactions of a block that lost a fork: each goes back through submit() against the new chain's state, in order, so
    // only the ones that still apply (and are not duplicates) are kept. Returns how many were put back.
    std::size_t resubmit(const std::vector<Transaction>& txs, const State& state, std::uint64_t current_height);
    void clear();
    std::size_t size() const noexcept { return txs_.size(); }

    // Compatibility aliases used by older notes
    bool add(const Transaction& tx, const State& state, std::uint64_t height, std::string* err = nullptr) {
        return submit(tx, state, height, err);
    }
    std::vector<Transaction> get_pending(std::size_t limit) const {
        // Without state, only return a prefix (caller should prefer select).
        if (limit >= txs_.size()) return txs_;
        return std::vector<Transaction>(txs_.begin(), txs_.begin() + static_cast<std::ptrdiff_t>(limit));
    }

private:
    std::vector<Transaction> txs_;
    std::set<Hash32> seen_;
    std::size_t max_capacity_;
    std::size_t max_per_sender_;
};

}  // namespace taz
