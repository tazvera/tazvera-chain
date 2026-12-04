#include "taz/tx_relay.hpp"
#include "taz/export.hpp"
#include "taz/persist.hpp"
#include <chrono>
#include <utility>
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
bool TxRelayState::was_seen(const Hash32& id) const { return seen_.count(id) != 0; }
bool TxRelayState::came_from(const Hash32& id, std::string_view peer_id) const {
    const auto it = origins_.find(id);
    return it != origins_.end() && it->second.count(std::string(peer_id)) != 0;
}
void TxRelayState::remember(const Hash32& id, std::string peer_id) {
    if (seen_.count(id)) {
        auto it = origins_.find(id);
        if (it != origins_.end() && it->second.size() < kTxRelayMaxOriginsPerTransaction)
            it->second.insert(std::move(peer_id));
        return;
    }
    seen_.insert(id);
    origins_[id].insert(std::move(peer_id));
    order_.push_back(id);
    while (order_.size() > kTxRelayRememberedIds) {
        const Hash32 oldest = order_.front();
        order_.pop_front();
        seen_.erase(oldest);
        origins_.erase(oldest);
    }
}
std::vector<Transaction> filter_tx_relay_for_peer(const std::vector<Transaction>& pending,
                                                   const TxRelayState& state, std::string_view peer_id) {
    std::vector<Transaction> out; std::size_t bytes = 6;
    for (const Transaction& tx : pending) {
        if (out.size() >= kTxRelayMaxTransactions) break;
        if (state.came_from(tx.txid(), peer_id)) continue;
        const std::string json = transaction_to_json(tx);
        if (json.empty() || json.size() > kTxRelayMaxTransactionBytes || bytes + 4 + json.size() > kTxRelayMaxBytes) continue;
        bytes += 4 + json.size(); out.push_back(tx);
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
                         const TxRelayState& state, std::string_view peer_id, std::string* error, Deadline deadline) {
    const auto selected = filter_tx_relay_for_peer(pending, state, peer_id);
    std::string payload;
    if (!encode_tx_relay_batch(selected, payload, error)) return false;
    return send_message(transport, kMsgTxRelay, payload, error, deadline);
}
bool receive_tx_relay_batch(Transport& transport, const Chain& chain, Mempool& pool,
                            std::shared_mutex& chain_lock, std::mutex& pool_lock, TxRelayState& state,
                            std::string peer_id, TxRelayStats& stats, std::string* error, Deadline deadline) {
    stats = {};
    if (deadline == no_deadline()) deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    std::uint8_t type = 0;
    std::string payload;
    std::string receive_error;
    std::string* receive_error_out = error ? error : &receive_error;
    if (!recv_message(transport, type, payload, receive_error_out, deadline)) {
        const std::string& why = *receive_error_out;
        if (why == "timed out waiting for the peer" ||
            why == "the connection closed while receiving" ||
            why == "the peer took longer than the time allowed for this exchange") return true;
        return false;
    }
    if (type != kMsgTxRelay) return true;
    if (payload.size() < 6 || payload.size() > kTxRelayMaxBytes || payload.compare(0, 4, "TXR1") != 0) {
        if (error) *error = "invalid transaction relay batch header or size"; return false;
    }
    const std::uint16_t count = get_u16(payload, 4);
    if (count > kTxRelayMaxTransactions) { if (error) *error = "transaction relay batch exceeds the transaction count limit"; return false; }
    std::vector<Transaction> transactions; transactions.reserve(count);
    std::size_t pos = 6;
    for (std::uint16_t i = 0; i < count; ++i) {
        if (payload.size() - pos < 4) { if (error) *error = "truncated transaction relay item length"; return false; }
        const std::uint32_t length = get_u32(payload, pos); pos += 4;
        if (length == 0 || length > kTxRelayMaxTransactionBytes || length > payload.size() - pos) {
            if (error) *error = "invalid transaction relay item length"; return false;
        }
        Transaction tx; std::string why;
        if (!parse_transaction_text(std::string_view(payload).substr(pos, length), tx, &why)) ++stats.rejected;
        else transactions.push_back(std::move(tx));
        pos += length;
    }
    if (pos != payload.size()) { if (error) *error = "trailing bytes in transaction relay batch"; return false; }
    std::shared_lock<std::shared_mutex> chain_guard(chain_lock);
    std::lock_guard<std::mutex> pool_guard(pool_lock);
    for (const Transaction& tx : transactions) {
        const Hash32 id = tx.txid();
        if (state.was_seen(id)) {
            state.remember(id, peer_id);
            ++stats.duplicates;
            continue;
        }
        std::string why; Reject reject = Reject::None;
        if (pool.submit(tx, chain.state(), chain.height(), &why, &reject)) {
            state.remember(id, peer_id); ++stats.accepted;
        } else if (reject == Reject::Duplicate) {
            state.remember(id, peer_id); ++stats.duplicates;
        } else ++stats.rejected;
    }
    return true;
}
} // namespace taz
