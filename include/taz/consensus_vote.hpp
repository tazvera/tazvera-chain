#pragma once

#include "taz/types.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace taz {

// CometBFT v0.40.0 SignedMsgType values.
enum class VoteStep : std::uint8_t {
    Prevote = 0x01,
    Precommit = 0x02,
};

inline constexpr std::size_t kMaxVoteChainIdBytes = 50;
inline constexpr std::size_t kVoteEncodedSize = 234;

// Slice-1 vote envelope only. It carries no commit certificate and makes no finality decision.
// The wire profile is fixed-width and canonical; its field semantics follow CometBFT v0.40.0
// Vote/CanonicalVote, with Tazvera's genesis commitment and 32-byte block-hash domain.
struct VoteMessage {
    std::string chain_id;
    Hash32 genesis_commitment{};
    std::uint64_t height{0};
    std::uint32_t round{0};
    VoteStep step{VoteStep::Prevote};
    bool is_nil{true};
    Hash32 block_hash{};
    std::int64_t timestamp_seconds{0};
    std::uint32_t timestamp_nanos{0};
    Address validator_address{};
    std::uint32_t validator_index{0};
    Signature signature{};
};

// Returns the deterministic Ed25519 signing bytes. Invalid field combinations return an empty vector.
std::vector<std::uint8_t> vote_sign_bytes(const VoteMessage& vote);

// Encodes/decodes exactly kVoteEncodedSize bytes. Decoding rejects non-canonical padding and values.
bool encode_vote(const VoteMessage& vote, std::vector<std::uint8_t>& out, std::string* why = nullptr);
bool decode_vote(std::span<const std::uint8_t> bytes, VoteMessage& out, std::string* why = nullptr);

// Uses the chain's existing Ed25519 seed/public-key implementation.
bool sign_vote(VoteMessage& vote, const PrivKey& private_seed);

// Checks structural validity, expected chain/genesis, membership in the supplied validator public-key
// set, validator-address binding, and the Ed25519 signature. It does not check consensus state or finality.
bool validate_vote(const VoteMessage& vote,
                   std::string_view expected_chain_id,
                   const Hash32& expected_genesis,
                   std::span<const PubKey> known_validators,
                   std::string* why = nullptr);

} // namespace taz
