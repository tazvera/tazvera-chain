#include "taz/consensus_certificate.hpp"
#include "taz/consensus_validator_set.hpp"
#include "taz/block.hpp"
#include "taz/export.hpp"
#include "taz/persist.hpp"
#include "taz/crypto.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace taz;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

struct Key {
    PrivKey seed{};
    PubKey public_key{};
    Address address{};
};

Key make_key() {
    Key key;
    if (!generate_keypair(key.seed, key.public_key)) std::exit(2);
    key.address = address_from_pubkey(key.public_key);
    return key;
}

struct TestSet {
    ValidatorSetManifest manifest;
    std::vector<Key> keys_by_index;
};

TestSet make_test_set() {
    std::vector<Key> keys;
    for (std::size_t i = 0; i < kProtocol4ValidatorCount; ++i) keys.push_back(make_key());
    std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) { return a.address < b.address; });
    TestSet result;
    result.keys_by_index = keys;
    for (const Key& key : keys) result.manifest.validators.push_back({key.address, key.public_key, 1});
    return result;
}

Hash32 test_genesis() {
    Hash32 genesis{};
    genesis[0] = 0x42;
    return genesis;
}

Hash32 test_block_hash() {
    Hash32 hash{};
    hash[0] = 0x91;
    return hash;
}

VoteMessage make_precommit(const TestSet& set, std::size_t index,
                           std::uint64_t height = 12, std::uint32_t round = 3,
                           Hash32 block_hash = test_block_hash()) {
    VoteMessage vote;
    vote.chain_id = std::string(CHAIN_ID);
    vote.genesis_commitment = test_genesis();
    vote.height = height;
    vote.round = round;
    vote.step = VoteStep::Precommit;
    vote.is_nil = false;
    vote.block_hash = block_hash;
    vote.timestamp_seconds = 1796400000 + static_cast<std::int64_t>(index);
    vote.timestamp_nanos = static_cast<std::uint32_t>(index);
    vote.validator_address = set.keys_by_index[index].address;
    vote.validator_index = static_cast<std::uint32_t>(index);
    if (!sign_vote(vote, set.keys_by_index[index].seed)) std::exit(2);
    return vote;
}

CommitCertificate make_certificate(const TestSet& set) {
    CommitCertificate cert;
    cert.height = 12;
    cert.round = 3;
    cert.block_hash = test_block_hash();
    for (std::size_t i = 0; i < 3; ++i) cert.votes.push_back(make_precommit(set, i));
    return cert;
}

void c01_three_of_four_signed_precommits_form_valid_certificate() {
    const TestSet set = make_test_set();
    const CommitCertificate cert = make_certificate(set);
    std::string why;
    CHECK(validate_commit_certificate(cert, CHAIN_ID, test_genesis(), set.manifest, &why));

    std::vector<std::uint8_t> encoded;
    CHECK(encode_commit_certificate(cert, encoded, &why));
    CHECK(encoded.size() == kCommitCertificateHeaderSize + 3 * kVoteEncodedSize);
    CommitCertificate decoded;
    CHECK(decode_commit_certificate(encoded, decoded, &why));
    CHECK(decoded.height == cert.height);
    CHECK(decoded.round == cert.round);
    CHECK(decoded.block_hash == cert.block_hash);
    CHECK(decoded.votes.size() == 3);
    CHECK(validate_commit_certificate(decoded, CHAIN_ID, test_genesis(), set.manifest, &why));
}

void c02_two_votes_are_not_a_quorum() {
    const TestSet set = make_test_set();
    CommitCertificate cert = make_certificate(set);
    cert.votes.pop_back();
    std::string why;
    CHECK(!validate_commit_certificate(cert, CHAIN_ID, test_genesis(), set.manifest, &why));
    std::vector<std::uint8_t> encoded;
    CHECK(!encode_commit_certificate(cert, encoded, &why));
}

void c03_changed_signature_is_rejected() {
    const TestSet set = make_test_set();
    CommitCertificate cert = make_certificate(set);
    cert.votes[1].signature[0] ^= 0x01;
    std::string why;
    CHECK(!validate_commit_certificate(cert, CHAIN_ID, test_genesis(), set.manifest, &why));
}

void c04_mixed_heights_and_rounds_are_rejected() {
    const TestSet set = make_test_set();
    CommitCertificate mixed_height = make_certificate(set);
    mixed_height.votes[2] = make_precommit(set, 2, mixed_height.height + 1, mixed_height.round);
    std::string why;
    CHECK(!validate_commit_certificate(mixed_height, CHAIN_ID, test_genesis(), set.manifest, &why));

    CommitCertificate mixed_round = make_certificate(set);
    mixed_round.votes[2] = make_precommit(set, 2, mixed_round.height, mixed_round.round + 1);
    CHECK(!validate_commit_certificate(mixed_round, CHAIN_ID, test_genesis(), set.manifest, &why));
}

void c05_duplicate_validator_is_rejected() {
    const TestSet set = make_test_set();
    CommitCertificate cert = make_certificate(set);
    cert.votes[2] = cert.votes[0];
    std::string why;
    CHECK(!validate_commit_certificate(cert, CHAIN_ID, test_genesis(), set.manifest, &why));
    std::vector<std::uint8_t> encoded;
    CHECK(!encode_commit_certificate(cert, encoded, &why));
}

void c06_only_non_nil_precommits_for_one_block_are_allowed() {
    const TestSet set = make_test_set();
    CommitCertificate wrong_step = make_certificate(set);
    wrong_step.votes[1].step = VoteStep::Prevote;
    CHECK(!validate_commit_certificate(wrong_step, CHAIN_ID, test_genesis(), set.manifest));

    CommitCertificate nil_vote = make_certificate(set);
    nil_vote.votes[1].is_nil = true;
    nil_vote.votes[1].block_hash = Hash32{};
    CHECK(!validate_commit_certificate(nil_vote, CHAIN_ID, test_genesis(), set.manifest));

    CommitCertificate wrong_target = make_certificate(set);
    wrong_target.votes[1] = make_precommit(set, 1, wrong_target.height, wrong_target.round, Hash32{0x77});
    CHECK(!validate_commit_certificate(wrong_target, CHAIN_ID, test_genesis(), set.manifest));
}

void c07_certificate_encoding_is_bounded_and_canonical() {
    const TestSet set = make_test_set();
    CommitCertificate cert = make_certificate(set);
    std::reverse(cert.votes.begin(), cert.votes.end());
    std::vector<std::uint8_t> encoded;
    std::string why;
    CHECK(encode_commit_certificate(cert, encoded, &why));
    CommitCertificate decoded;
    CHECK(decode_commit_certificate(encoded, decoded, &why));
    CHECK(decoded.votes[0].validator_index < decoded.votes[1].validator_index);
    CHECK(decoded.votes[1].validator_index < decoded.votes[2].validator_index);
    CHECK(!decode_commit_certificate(std::span<const std::uint8_t>(encoded).first(encoded.size() - 1), decoded, &why));
    auto trailing = encoded;
    trailing.push_back(0);
    CHECK(!decode_commit_certificate(trailing, decoded, &why));
    auto bad_magic = encoded;
    bad_magic[0] ^= 1;
    CHECK(!decode_commit_certificate(bad_magic, decoded, &why));
}

void c08_protocol_four_block_hash_commits_only_its_consensus_fields() {
    const TestSet set = make_test_set();
    CommitCertificate previous;
    previous.height = 1;
    previous.round = 0;
    previous.block_hash[0] = 0x31;
    for (std::size_t i = 0; i < 3; ++i)
        previous.votes.push_back(make_precommit(set, i, previous.height, previous.round, previous.block_hash));
    std::vector<std::uint8_t> certificate_bytes;
    CHECK(encode_commit_certificate(previous, certificate_bytes));

    Block block;
    block.protocol_version = 4;
    block.chain_id = std::string(CHAIN_ID);
    block.height = 2;
    block.previous_hash = previous.block_hash;
    block.consensus_round = 3;
    block.validator_set_hash = validator_set_hash(set.manifest);
    block.last_commit_certificate = certificate_bytes;
    std::string why;
    CHECK(validate_protocol4_block_metadata(block, CHAIN_ID, test_genesis(), set.manifest, &why));
    const Hash32 original = block.hash();

    Block changed = block;
    ++changed.consensus_round;
    CHECK(changed.hash() != original);
    changed = block;
    changed.validator_set_hash[0] ^= 1;
    CHECK(changed.hash() != original);
    changed = block;
    changed.last_commit_certificate.push_back(0x01);
    CHECK(changed.hash() != original);

    // The block-by-block JSON wire representation round-trips the three protocol-4 fields.
    Block decoded;
    CHECK(parse_block_text(block_to_json(block), decoded, &why));
    CHECK(decoded.hash() == block.hash());
    CHECK(decoded.consensus_round == block.consensus_round);
    CHECK(decoded.validator_set_hash == block.validator_set_hash);
    CHECK(decoded.last_commit_certificate == block.last_commit_certificate);

    std::string missing_metadata = block_to_json(block);
    const std::size_t round_pos = missing_metadata.find("consensus_round");
    CHECK(round_pos != std::string::npos);
    if (round_pos != std::string::npos) {
        const std::size_t line_start = missing_metadata.rfind('\\n', round_pos);
        const std::size_t line_end = missing_metadata.find('\\n', round_pos);
        if (line_start != std::string::npos && line_end != std::string::npos)
            missing_metadata.erase(line_start + 1, line_end - line_start - 1);
    }
    CHECK(!parse_block_text(missing_metadata, decoded, &why));

    Block wrong_parent = block;
    wrong_parent.previous_hash[0] ^= 1;
    CHECK(!validate_protocol4_block_metadata(wrong_parent, CHAIN_ID, test_genesis(), set.manifest, &why));
    Block wrong_set = block;
    wrong_set.validator_set_hash[0] ^= 1;
    CHECK(!validate_protocol4_block_metadata(wrong_set, CHAIN_ID, test_genesis(), set.manifest, &why));

    Block genesis;
    genesis.protocol_version = 4;
    genesis.chain_id = std::string(CHAIN_ID);
    genesis.height = 0;
    genesis.previous_hash = test_genesis();
    genesis.validator_set_hash = validator_set_hash(set.manifest);
    CHECK(validate_protocol4_block_metadata(genesis, CHAIN_ID, test_genesis(), set.manifest, &why));
    genesis.previous_hash[0] ^= 1;
    CHECK(!validate_protocol4_block_metadata(genesis, CHAIN_ID, test_genesis(), set.manifest, &why));

    // These protocol-4 fields are inert on protocol 3, preserving every legacy block hash.
    Block legacy;
    legacy.protocol_version = 3;
    legacy.height = 9;
    const Hash32 legacy_hash = legacy.hash();
    legacy.consensus_round = 99;
    legacy.validator_set_hash[0] = 0xff;
    legacy.last_commit_certificate = {1, 2, 3};
    CHECK(legacy.hash() == legacy_hash);
    static_assert(PROTOCOL_VERSION == 3);
}

} // namespace

int main() {
    c01_three_of_four_signed_precommits_form_valid_certificate();
    c02_two_votes_are_not_a_quorum();
    c03_changed_signature_is_rejected();
    c04_mixed_heights_and_rounds_are_rejected();
    c05_duplicate_validator_is_rejected();
    c06_only_non_nil_precommits_for_one_block_are_allowed();
    c07_certificate_encoding_is_bounded_and_canonical();
    c08_protocol_four_block_hash_commits_only_its_consensus_fields();
    if (failures == 0) {
        std::cout << "consensus certificate tests: all passed (8 cases)\n";
        return 0;
    }
    std::cerr << "consensus certificate tests: " << failures << " failure(s)\n";
    return 1;
}
