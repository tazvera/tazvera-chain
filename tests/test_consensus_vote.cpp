#include "taz/consensus_vote.hpp"
#include "taz/crypto.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace taz;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

struct Validator {
    PrivKey private_seed{};
    PubKey public_key{};
    Address address{};
};

Validator make_validator() {
    Validator v;
    if (!generate_keypair(v.private_seed, v.public_key)) std::exit(2);
    v.address = address_from_pubkey(v.public_key);
    return v;
}

VoteMessage make_vote(const Validator& validator) {
    VoteMessage vote;
    vote.chain_id = std::string(CHAIN_ID);
    vote.genesis_commitment[0] = 0x42;
    vote.height = 7;
    vote.round = 2;
    vote.step = VoteStep::Prevote;
    vote.is_nil = false;
    vote.block_hash[0] = 0x91;
    vote.timestamp_seconds = 1796400000;
    vote.timestamp_nanos = 123456789;
    vote.validator_address = validator.address;
    return vote;
}

bool sign_test_vote(VoteMessage& vote, const Validator& validator) {
    return sign_vote(vote, validator.private_seed);
}

bool encode_ok(const VoteMessage& vote, std::vector<std::uint8_t>& bytes) {
    std::string why;
    return encode_vote(vote, bytes, &why);
}

void v01_fixed_wire_round_trip() {
    const Validator validator = make_validator();
    VoteMessage vote = make_vote(validator);
    CHECK(sign_test_vote(vote, validator));
    std::vector<std::uint8_t> bytes;
    CHECK(encode_ok(vote, bytes));
    CHECK(bytes.size() == kVoteEncodedSize);
    VoteMessage decoded;
    std::string why;
    CHECK(decode_vote(bytes, decoded, &why));
    CHECK(decoded.chain_id == vote.chain_id);
    CHECK(decoded.genesis_commitment == vote.genesis_commitment);
    CHECK(decoded.height == vote.height);
    CHECK(decoded.round == vote.round);
    CHECK(decoded.step == vote.step);
    CHECK(decoded.is_nil == vote.is_nil);
    CHECK(decoded.block_hash == vote.block_hash);
    CHECK(decoded.timestamp_seconds == vote.timestamp_seconds);
    CHECK(decoded.timestamp_nanos == vote.timestamp_nanos);
    CHECK(decoded.validator_address == vote.validator_address);
    CHECK(decoded.validator_index == vote.validator_index);
    CHECK(decoded.signature == vote.signature);
    CHECK(vote_sign_bytes(decoded) == vote_sign_bytes(vote));
}

void v02_sign_bytes_are_stable_and_signature_verifies() {
    const Validator validator = make_validator();
    VoteMessage vote = make_vote(validator);
    const auto first = vote_sign_bytes(vote);
    const auto second = vote_sign_bytes(vote);
    CHECK(!first.empty());
    CHECK(first == second);
    CHECK(sign_test_vote(vote, validator));
    VoteMessage signed_again = make_vote(validator);
    CHECK(sign_test_vote(signed_again, validator));
    CHECK(signed_again.signature == vote.signature); // Ed25519 signatures are deterministic for identical sign bytes

    const std::array<PubKey, 1> validators{validator.public_key};
    std::string why;
    CHECK(validate_vote(vote, CHAIN_ID, vote.genesis_commitment, validators, &why));

    VoteMessage precommit = make_vote(validator);
    precommit.step = VoteStep::Precommit;
    CHECK(sign_test_vote(precommit, validator));
    CHECK(validate_vote(precommit, CHAIN_ID, precommit.genesis_commitment, validators, &why));
}

void v03_any_signed_field_change_is_rejected() {
    const Validator validator = make_validator();
    const std::array<PubKey, 1> validators{validator.public_key};
    VoteMessage original = make_vote(validator);
    CHECK(sign_test_vote(original, validator));

    auto rejected = [&](VoteMessage changed) {
        std::string why;
        CHECK(!validate_vote(changed, CHAIN_ID, original.genesis_commitment, validators, &why));
    };

    VoteMessage changed = original; ++changed.height; rejected(changed);
    changed = original; ++changed.round; rejected(changed);
    changed = original; changed.timestamp_nanos++; rejected(changed);
    changed = original; changed.block_hash[0] ^= 1; rejected(changed);
    changed = original; changed.validator_address[0] ^= 1; rejected(changed);
    changed = original; ++changed.validator_index; rejected(changed);
    changed = original; changed.step = VoteStep::Precommit; rejected(changed);
    changed = original; changed.chain_id = "other-chain"; rejected(changed);
    changed = original; changed.genesis_commitment[0] ^= 1; rejected(changed);
    changed = original; changed.signature[0] ^= 1; rejected(changed);
}

void v04_context_and_known_validator_are_required() {
    const Validator validator = make_validator();
    const Validator stranger = make_validator();
    VoteMessage vote = make_vote(validator);
    CHECK(sign_test_vote(vote, validator));
    const std::array<PubKey, 1> validators{validator.public_key};
    const std::array<PubKey, 1> strangers{stranger.public_key};
    const std::array<PubKey, 2> both_validators{validator.public_key, stranger.public_key};
    std::string why;

    CHECK(validate_vote(vote, CHAIN_ID, vote.genesis_commitment, validators, &why));
    VoteMessage identity_changed = vote;
    identity_changed.validator_address = stranger.address;
    identity_changed.validator_index = 1;
    CHECK(vote_sign_bytes(identity_changed) == vote_sign_bytes(vote)); // CanonicalVote excludes signer metadata
    CHECK(!validate_vote(identity_changed, CHAIN_ID, vote.genesis_commitment, both_validators, &why));
    CHECK(!validate_vote(vote, "wrong-chain", vote.genesis_commitment, validators, &why));
    Hash32 wrong_genesis = vote.genesis_commitment;
    wrong_genesis[0] ^= 1;
    CHECK(!validate_vote(vote, CHAIN_ID, wrong_genesis, validators, &why));
    CHECK(!validate_vote(vote, CHAIN_ID, vote.genesis_commitment, strangers, &why));
    VoteMessage out_of_range = vote;
    out_of_range.validator_index = 1;
    CHECK(!validate_vote(out_of_range, CHAIN_ID, out_of_range.genesis_commitment, validators, &why));
    CHECK(!validate_vote(vote, CHAIN_ID, vote.genesis_commitment, std::span<const PubKey>{}, &why));
}

void v05_size_and_value_limits_are_enforced() {
    const Validator validator = make_validator();
    VoteMessage vote = make_vote(validator);
    std::vector<std::uint8_t> bytes;
    std::string why;

    CHECK(encode_vote(vote, bytes, &why));
    CHECK(bytes.size() == kVoteEncodedSize);
    CHECK(!decode_vote(std::span<const std::uint8_t>(bytes.data(), bytes.size() - 1), vote, &why));
    bytes.push_back(0);
    CHECK(!decode_vote(bytes, vote, &why));

    vote = make_vote(validator);
    vote.chain_id = std::string(kMaxVoteChainIdBytes, 'x');
    vote.height = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    vote.round = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());
    vote.timestamp_nanos = 999999999U;
    CHECK(encode_vote(vote, bytes, &why)); // inclusive upper bounds are valid

    vote = make_vote(validator);
    CHECK(encode_vote(vote, bytes, &why));
    bytes[6 + vote.chain_id.size()] = 0x01; // nonzero padding creates a second spelling
    VoteMessage decoded;
    CHECK(!decode_vote(bytes, decoded, &why));
    CHECK(encode_vote(vote, bytes, &why));
    bytes[0] ^= 0x01;
    CHECK(!decode_vote(bytes, decoded, &why));
    CHECK(encode_vote(vote, bytes, &why));
    bytes[4] = 2;
    CHECK(!decode_vote(bytes, decoded, &why));

    vote.chain_id = std::string(kMaxVoteChainIdBytes + 1, 'x');
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.chain_id.clear();
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.height = 0;
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.height = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1ULL;
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.round = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) + 1U;
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.validator_index = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) + 1U;
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.step = static_cast<VoteStep>(0x03);
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.timestamp_nanos = 1000000000U;
    CHECK(!encode_vote(vote, bytes, &why));
    vote = make_vote(validator); vote.is_nil = true;
    CHECK(!encode_vote(vote, bytes, &why)); // nil must not carry a block hash
    vote = make_vote(validator); vote.block_hash = Hash32{};
    CHECK(!encode_vote(vote, bytes, &why)); // non-nil must carry a nonzero block hash
}

void v06_nil_vote_has_one_canonical_representation() {
    const Validator validator = make_validator();
    VoteMessage vote = make_vote(validator);
    vote.is_nil = true;
    vote.block_hash = Hash32{};
    CHECK(sign_test_vote(vote, validator));
    std::vector<std::uint8_t> bytes;
    CHECK(encode_ok(vote, bytes));
    VoteMessage decoded;
    std::string why;
    CHECK(decode_vote(bytes, decoded, &why));
    CHECK(decoded.is_nil);
    CHECK(decoded.block_hash == Hash32{});
    const std::array<PubKey, 1> validators{validator.public_key};
    CHECK(validate_vote(decoded, CHAIN_ID, decoded.genesis_commitment, validators, &why));
}

} // namespace

int main() {
    v01_fixed_wire_round_trip();
    v02_sign_bytes_are_stable_and_signature_verifies();
    v03_any_signed_field_change_is_rejected();
    v04_context_and_known_validator_are_required();
    v05_size_and_value_limits_are_enforced();
    v06_nil_vote_has_one_canonical_representation();
    if (failures == 0) {
        std::cout << "consensus vote tests: all passed (6 cases)\n";
        return 0;
    }
    std::cerr << "consensus vote tests: " << failures << " failure(s)\n";
    return 1;
}
