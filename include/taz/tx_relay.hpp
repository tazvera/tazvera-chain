#pragma once
#include "taz/chain.hpp"
#include "taz/mempool.hpp"
#include "taz/net.hpp"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
namespace taz {
inline constexpr std::size_t kTxRelayMaxTransactions = 16;
inline constexpr std::size_t kTxRelayMaxBytes = kMaxTxRelayMessageBytes;
inline constexpr std::size_t kTxRelayMaxTransactionBytes = 8u * 1024u;
inline constexpr std::size_t kTxRelayRememberedIds = 4096;
inline constexpr std::size_t kTxRelayMaxOriginEntries = 65536;
inline constexpr std::size_t kTxRelayMaxTrackedPeers = 256;
struct TxRelayStats { std::size_t accepted{0}; std::size_t duplicates{0}; std::size_t rejected{0}; };
class TxRelayState {
public:
    bool was_seen(const Hash32& id) const;
    bool came_from(const Hash32& id, std::string_view peer_id) const;
    void remember(const Hash32& id, std::string peer_id);
    bool send_cursor(std::string_view peer_id, Hash32& id) const;
    void mark_sent(std::string peer_id, const Hash32& id);
private:
    // One state object belongs to the whole node, and the node has more than one thread now: the core applies
    // what peers send (remember), an outbound peer sends what the core applied (mark_sent, send_cursor,
    // came_from). The lock guards the maps below and nothing else; no method calls another under it, and no
    // caller holds anything else across it.
    mutable std::mutex mutex_;
    std::set<Hash32> seen_;
    std::map<Hash32, std::set<std::string>> origins_;
    std::deque<Hash32> order_;
    std::deque<std::pair<Hash32, std::string>> origin_order_;
    std::map<std::string, Hash32, std::less<>> send_cursors_;
};
std::vector<Transaction> filter_tx_relay_for_peer(const std::vector<Transaction>& pending,
                                                   const TxRelayState& state, std::string_view peer_id);
bool encode_tx_relay_batch(const std::vector<Transaction>& transactions, std::string& payload,
                           std::string* error = nullptr);
bool send_tx_relay_batch(Transport& transport, const std::vector<Transaction>& pending,
                         TxRelayState& state, std::string_view peer_id,
                         std::string* error = nullptr, Deadline deadline = no_deadline());

// The relay exchange, separated into the two units it is made of (node threading): the network read never
// touches the chain, the pool, or a lock; the chain work never touches the socket. receive_tx_relay_batch()
// below stays as the one-call combination both of them had before.
enum class TxRelayReadResult { Batch, Ignore, Failed };
// NETWORK READ: one wire message in, zero chain work done. Batch: a parsed batch is in `transactions` (items
// that could not be parsed are counted in `rejected` and left out). Ignore: nothing to apply — a message that
// is not a relay batch, or a peer that timed out or closed while answering (both harmless). Failed: a protocol
// failure, with *error set when given. Takes the socket and nothing else.
TxRelayReadResult read_tx_relay_batch(Transport& transport, std::vector<Transaction>& transactions,
                                      std::size_t& rejected, std::string* error = nullptr,
                                      Deadline deadline = no_deadline());
// CHAIN WORK: the parsed batch goes into the mempool under the locks, in the same order the chain/pool order
// demands. Takes the chain side and nothing else: no socket, no deadline.
void apply_tx_relay_batch(const Chain& chain, Mempool& pool, std::shared_mutex& chain_lock, std::mutex& pool_lock,
                          TxRelayState& state, std::string_view peer_id,
                          const std::vector<Transaction>& transactions, TxRelayStats& stats);

bool receive_tx_relay_batch(Transport& transport, const Chain& chain, Mempool& pool,
                            std::shared_mutex& chain_lock, std::mutex& pool_lock,
                            TxRelayState& state, std::string peer_id, TxRelayStats& stats,
                            std::string* error = nullptr, Deadline deadline = no_deadline());
} // namespace taz
