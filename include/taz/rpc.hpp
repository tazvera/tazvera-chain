#pragma once
#include "taz/chain.hpp"
#include "taz/mempool.hpp"
#include <cstddef>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace taz {

// JSON-RPC 2.0 bridge (POST /rpc). A thin layer over what the REST API already does, for wallets that speak JSON-RPC.
//   eth_chainId, eth_blockNumber, eth_getBalance      same meaning as on Ethereum: hex quantities, only "latest"
//   taz_sendTransaction, taz_getTransactionReceipt    this chain's own transaction (JSON + Ed25519), hex of its JSON
// eth_sendRawTransaction is deliberately NOT served: an Ethereum raw transaction is not a TAZVERA transaction.
inline constexpr std::size_t kApiMaxRpcBodyBytes = 64 * 1024;
inline constexpr std::size_t kRpcMaxBatch = 8;

struct RpcContext {
    const Chain& chain;
    Mempool* pool{nullptr};                 // null: a node that takes no transactions (reads still work)
    std::mutex* pool_mutex{nullptr};
    std::shared_mutex* chain_lock{nullptr}; // null: the chain does not change while this runs
};

// One HTTP body in, the text to answer with out. An empty result means "no answer" (a notification, or a batch of them).
std::string rpc_handle(std::string_view body, const RpcContext& context);

}  // namespace taz
