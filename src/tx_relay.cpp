#include "taz/tx_relay.hpp"
#include "taz/export.hpp"
#include "taz/persist.hpp"
#include <chrono>
#include <utility>
#include <algorithm>
namespace taz {
namespace {
void put_u16(std::string& out, std::uint16_t v) { out.push_back(static_cast<char>(v >> 8)); out.push_back(static_cast<char>(v)); }
void put_u32(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>(v >> 24)); out.push_back(static_cast<char>(v >> 16));
    out.push_back(static_cast<char>(v >> 8)); out.push_back(static_cast<char>(v));
}
std::uint16_t get_u16(std::string_view s, std::size_t p) {
    return static_cast<std::uint16_t>((static_cast<unsigned char>(s[p]) << 8) | static_cast<unsigned char>(s[p + 1]));
}
std::uint32_t get_u32(std::string_view s, std::size_t p) {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(s[p])) << 24) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(s[p + 1])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(s[p + 2])) << 8) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(s[p + 3]));
}
}
bool TxRelayState::was_seen(const Hash32& id) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return seen_.count(id) != 0;
}
bool TxRelayState::came_from(const Hash32& id, std::string_view peer_id) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = origins_.find(id);
    return it != origins_.end() && it->second.count(std::string(peer_id)) != 0;
}
void TxRelayState::remember(const Hash32& id, std::string peer_id) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (seen_.insert(id).second) {
        order_.push_back(id);
        while (order_.size() > kTxRelayRememberedIds) {
            seen_.erase(order_.front());
            order_.pop_front();
        }
    }
    auto& peers = origins_[id];
    if (peers.insert(peer_id).second) {
        origin_order_.emplace_back(id, std::move(peer_id));
        while (origin_order_.size() > kTxRelayMaxOriginEntries) {
            auto oldest = std::move(origin_order_.front());
            origin_order_.pop_front();
            auto it = origins_.find(oldest.first);
            if (it != origins_.end()) {
                it->second.erase(oldest.second);
                if (it->second.empty()) origins_.erase(it);
            }
        }
    }
}
bool TxRelayState::send_cursor(std::string_view peer_id, Hash32& id) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = send_cursors_.find(peer_id);
    if (it == send_cursors_.end()) return false;
    id = it->second;
    return true;
}
void TxRelayState::mark_sent(std::string peer_id, const Hash32& id) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!send_cursors_.count(peer_id) && send_cursors_.size() >= kTxRelayMaxTrackedPeers)
        send_cursors_.erase(send_cursors_.begin());
    send_cursors_[std::move(peer_id)] = id;
}
std::vector<Transaction> filter_tx_relay_for_peer(const std::vector<Transaction>& pending,
                                                   const TxRelayState& state, std::string_view peer_id) {
    std::vector<Transaction> out;
    if (pending.empty()) return out;
    std::size_t start = 0;
    Hash32 cursor{};
    if (state.send_cursor(peer_id, cursor)) {
        const auto it = std::find_if(pending.begin(), pending.end(), [&](const Transaction& tx) { return tx.txid() == cursor; });
        if (it != pending.end()) start = (static_cast<std::size_t>(it - pending.begin()) + 1) % pending.size();
    }
    std::size_t bytes = 6;
    // Rotate after the last successful batch. This prevents a 16-item cap from starving later pool entries.
    // Wrapping intentionally retransmits old entries eventually; the receiver's txid cache makes that safe.
    for (std::size_t offset = 0; offset < pending.size() && out.size() < kTxRelayMaxTransactions; ++offset) {
        const Transaction& tx = pending[(start + offset) % pending.size()];
        if (state.came_from(tx.txid(), peer_id)) continue;
        const std::string json = transaction_to_json(tx);
        if (json.empty() || json.size() > kTxRelayMaxTransactionBytes || bytes + 4 + json.size() > kTxRelayMaxBytes) continue;
        bytes += 4 + json.size();
        out.push_back(tx);
    }
    return out;
}
bool encode_tx_relay_batch(const std::vector<Transaction>& transactions, std::string& payload, std::string* error) {
    payload.clear();
    if (transactions.size() > kTxRelayMaxTransactions) {
        if (error) *error = "transaction relay batch exceeds the transaction count limit"; return false;
    }
    payload = "TXR1"; put_u16(payload, static_cast<std::uint16_t>(transactions.size()));
    for (const Transaction& tx : transactions) {
        const std::string json = transaction_to_json(tx);
        if (json.empty() || json.size() > kTxRelayMaxTransactionBytes || payload.size() + 4 + json.size() > kTxRelayMaxBytes) {
            if (error) *error = "transaction relay batch exceeds the byte limit"; payload.clear(); return false;
        }
        put_u32(payload, static_cast<std::uint32_t>(json.size())); payload += json;
    }
    return true;
}
bool send_tx_relay_batch(Transport& transport, const std::vector<Transaction>& pending,
                         TxRelayState& state, std::string_view peer_id, std::string* error, Deadline deadline) {
    const auto selected = filter_tx_relay_for_peer(pending, state, peer_id);
    std::string payload;
    if (!encode_tx_relay_batch(selected, payload, error)) return false;
    if (!send_message(transport, kMsgTxRelay, payload, error, deadline)) return false;
    if (!selected.empty()) state.mark_sent(std::string(peer_id), selected.back().txid());
    return true;
}
TxRelayReadResult read_tx_relay_batch(Transport& transport, std::vector<Transaction>& transactions,
                                      std::size_t& rejected, std::string* error, Deadline deadline) {
    transactions.clear();
    rejected = 0;
    // The network read: the socket and the parser, and nothing that belongs to the chain.
    if (deadline == no_deadline()) deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    std::uint8_t type = 0;
    std::string payload;
    std::string receive_error;
    std::string* receive_error_out = error ? error : &receive_error;
    if (!recv_message(transport, type, payload, receive_error_out, deadline)) {
        const std::string& why = *receive_error_out;
        if (why == "timed out waiting for the peer" ||
            why == "the connection closed while receiving" ||
            why == "the peer took longer than the time allowed for this exchange") return TxRelayReadResult::Ignore;
        return TxRelayReadResult::Failed;
    }
    if (type != kMsgTxRelay) return TxRelayReadResult::Ignore;
    if (payload.size() < 6 || payload.size() > kTxRelayMaxBytes || payload.compare(0, 4, "TXR1") != 0) {
        if (error) *error = "invalid transaction relay batch header or size"; return TxRelayReadResult::Failed;
    }
    const std::uint16_t count = get_u16(payload, 4);
    if (count > kTxRelayMaxTransactions) { if (error) *error = "transaction relay batch exceeds the transaction count limit"; return TxRelayReadResult::Failed; }
    transactions.reserve(count);
    std::size_t pos = 6;
    for (std::uint16_t i = 0; i < count; ++i) {
        if (payload.size() - pos < 4) { if (error) *error = "truncated transaction relay item length"; return TxRelayReadResult::Failed; }
        const std::uint32_t length = get_u32(payload, pos); pos += 4;
        if (length == 0 || length > kTxRelayMaxTransactionBytes || length > payload.size() - pos) {
            if (error) *error = "invalid transaction relay item length"; return TxRelayReadResult::Failed;
        }
        Transaction tx; std::string why;
        if (!parse_transaction_text(std::string_view(payload).substr(pos, length), tx, &why)) ++rejected;
        else transactions.push_back(std::move(tx));
        pos += length;
    }
    if (pos != payload.size()) { if (error) *error = "trailing bytes in transaction relay batch"; return TxRelayReadResult::Failed; }
    return TxRelayReadResult::Batch;
}

void apply_tx_relay_batch(const Chain& chain, Mempool& pool, std::shared_mutex& chain_lock, std::mutex& pool_lock,
                          TxRelayState& state, std::string_view peer_id,
                          const std::vector<Transaction>& transactions, TxRelayStats& stats) {
    // The chain work: the locks and the mempool, and no socket. Chain first, then pool: the order the rest of
    // the node uses, so the transactions are chosen against the state they will be applied to.
    std::shared_lock<std::shared_mutex> chain_guard(chain_lock);
    std::lock_guard<std::mutex> pool_guard(pool_lock);
    for (const Transaction& tx : transactions) {
        const Hash32 id = tx.txid();
        if (state.was_seen(id)) {
            state.remember(id, std::string(peer_id));
            ++stats.duplicates;
            continue;
        }
        std::string why; Reject reject = Reject::None;
        if (pool.submit(tx, chain.state(), chain.height(), &why, &reject)) {
            state.remember(id, std::string(peer_id)); ++stats.accepted;
        } else if (reject == Reject::Duplicate) {
            state.remember(id, std::string(peer_id)); ++stats.duplicates;
        } else ++stats.rejected;
    }
}

bool receive_tx_relay_batch(Transport& transport, const Chain& chain, Mempool& pool,
                            std::shared_mutex& chain_lock, std::mutex& pool_lock, TxRelayState& state,
                            std::string peer_id, TxRelayStats& stats, std::string* error, Deadline deadline) {
    // The one-call combination the callers and tests have always used: read the batch off the wire, then do the
    // chain work with it. The two halves are separate units now; this keeps their old behaviour exactly.
    stats = {};
    std::vector<Transaction> transactions;
    std::size_t rejected = 0;
    const TxRelayReadResult read = read_tx_relay_batch(transport, transactions, rejected, error, deadline);
    if (read == TxRelayReadResult::Failed) return false;
    if (read == TxRelayReadResult::Ignore) return true;
    stats.rejected += rejected;
    apply_tx_relay_batch(chain, pool, chain_lock, pool_lock, state, peer_id, transactions, stats);
    return true;
}
} // namespace taz
