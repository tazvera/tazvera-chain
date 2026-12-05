#pragma once
#include "taz/tx.hpp"
#include <vector>
namespace taz {
struct Block {
    std::uint32_t protocol_version{PROTOCOL_VERSION};
    std::string chain_id{CHAIN_ID};
    std::uint64_t height{0};
    Hash32 previous_hash{};
    std::int64_t timestamp{0};
    std::vector<Transaction> transactions;
    Hash32 state_root{};
    // v9: who made this block. Deliberately NOT part of hash(): adding it must not change a single existing
    // block hash, so a v8 chain keeps the exact hashes and state roots it had. The signature covers hash().
    Address producer{};
    PubKey producer_pubkey{};
    Signature producer_signature{};
    // Protocol 4 only. This is the parent block's certificate; the current block's own
    // certificate is carried by its child. Height 1 is anchored by the trusted genesis.
    std::uint32_t consensus_round{0};
    Hash32 validator_set_hash{};
    std::vector<std::uint8_t> last_commit_certificate;
    Hash32 hash() const;
};
}
