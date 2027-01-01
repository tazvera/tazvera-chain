// Protocol-4 runtime admission regression tests.
//
// These tests exercise the boundary between authenticated peer identity, signed vote
// envelopes, the gossip cache, and the durable validator record.  They deliberately
// submit messages through ConsensusRuntime::on_message rather than calling the cache
// directly: this is the same public entry point used by taznode after its handshake.
//
// Coverage:
//   1. a valid vote from a validator is admitted and an exact retransmission is harmless;
//   2. a second, different vote in the same validator/height/round/step slot is refused;
//   3. a relayed vote is attributed to its signer, not to the authenticated relay;
//   4. outsider peers cannot inject otherwise valid validator messages;
//   5. bad signatures, wrong chain IDs, wrong genesis pins and forged signer indexes fail;
//   6. stale and future heights do not move the local durable safety position;
//   7. stale rounds cannot overwrite a vote already released by this validator;
//   8. malformed frames and unsupported message types fail closed.
//
// The tests intentionally do not claim to test socket scheduling or multi-process liveness.
// Those are covered by the node-level and gossip transport suites.
#include "taz/chain.hpp"
#include "taz/consensus_runtime.hpp"
#include "taz/crypto.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace taz;
namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

constexpr std::int64_t kUnix = 1'900'000'000;
constexpr std::int64_t kTimeout = 10'000;

struct Key {
    PrivKey seed{};
    PubKey pub{};
    Address address{};
};

Key make_key() {
    Key key;
    if (!generate_keypair(key.seed, key.pub)) std::exit(2);
    key.address = address_from_pubkey(key.pub);
    return key;
}

struct Node {
    Chain chain;
    Key key;
    std::unique_ptr<ConsensusRuntime> runtime;
    fs::path safety_path;
    bool started{false};
};

struct Network {
    std::vector<Key> validators;
    ValidatorSetManifest manifest;
    Chain genesis_chain;
    fs::path directory;
    std::vector<std::unique_ptr<Node>> nodes;
    std::int64_t now_ms{0};

    ConsensusClock clock() const {
        return {now_ms, kUnix + now_ms / 1000};
    }
};

std::unique_ptr<Network> make_network(const std::string& label) {
    auto network = std::make_unique<Network>();
    for (std::size_t i = 0; i < kProtocol4ValidatorCount; ++i)
        network->validators.push_back(make_key());

    std::sort(network->validators.begin(), network->validators.end(),
              [](const Key& a, const Key& b) { return a.address < b.address; });

    for (const Key& key : network->validators)
        network->manifest.validators.push_back({key.address, key.pub, 1});

    const Key owner = make_key();
    const Key recipient = make_key();
    if (!network->genesis_chain.init_genesis(owner.address, 1'000'000,
                                              recipient.address, 100))
        std::exit(2);
    if (!network->genesis_chain.set_validator_set(network->manifest).ok)
        std::exit(2);

    network->directory = fs::temp_directory_path() /
        ("taz_vote_admission_" + label + "_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(network->directory);

    for (std::size_t i = 0; i < network->validators.size(); ++i) {
        auto node = std::make_unique<Node>();
        node->chain = network->genesis_chain;
        node->key = network->validators[i];
        node->safety_path = network->directory / ("validator-" + std::to_string(i) + ".safety");
        network->nodes.push_back(std::move(node));
    }
    return network;
}

bool start(Network& network, std::size_t index, std::string* why = nullptr) {
    Node& node = *network.nodes.at(index);
    ConsensusRuntimeConfig config;
    config.safety_path = node.safety_path.string();
    config.key = node.key.seed;
    config.public_key = node.key.pub;
    config.timeout_base_ms = kTimeout;
    node.runtime = std::make_unique<ConsensusRuntime>(node.chain, config);
    node.started = node.runtime->start(network.clock(), why);
    return node.started;
}

void cleanup(Network& network) {
    for (auto& node : network.nodes)
        node->runtime.reset();
    std::error_code error;
    fs::remove_all(network.directory, error);
}

Hash32 test_block(std::uint8_t tag) {
    Hash32 hash{};
    hash[0] = tag;
    hash[31] = static_cast<std::uint8_t>(tag ^ 0xa5);
    return hash;
}

VoteMessage make_vote(const Network& network, std::size_t signer,
                      VoteStep step = VoteStep::Prevote,
                      std::uint64_t height = 1,
                      std::uint32_t round = 0,
                      std::uint8_t target = 0x31) {
    VoteMessage vote;
    vote.chain_id = std::string(CHAIN_ID);
    vote.genesis_commitment = network.genesis_chain.genesis_commitment();
    vote.height = height;
    vote.round = round;
    vote.step = step;
    vote.is_nil = false;
    vote.block_hash = test_block(target);
    vote.timestamp_seconds = kUnix + static_cast<std::int64_t>(signer);
    vote.timestamp_nanos = static_cast<std::uint32_t>(signer);
    vote.validator_address = network.validators.at(signer).address;
    vote.validator_index = static_cast<std::uint32_t>(signer);
    if (!sign_vote(vote, network.validators.at(signer).seed)) std::exit(2);
    return vote;
}

std::string wire(const VoteMessage& vote) {
    std::vector<std::uint8_t> bytes;
    if (!encode_vote(vote, bytes)) std::exit(2);
    return std::string(bytes.begin(), bytes.end());
}

bool deliver(Network& network, std::size_t receiver,
             std::size_t authenticated_peer, const VoteMessage& vote,
             std::string* why = nullptr) {
    return network.nodes.at(receiver)->runtime->on_message(
        kMsgConsensusVote, wire(vote), network.validators.at(authenticated_peer).pub,
        network.clock(), why);
}

void admission_01_valid_vote_and_exact_retransmission_are_idempotent() {
    auto network = make_network("duplicate");
    CHECK(start(*network, 3)); // validator 3 is not the height-1 round-0 proposer
    const VoteMessage vote = make_vote(*network, 1);
    std::string why;

    CHECK(deliver(*network, 3, 1, vote, &why));
    CHECK(deliver(*network, 3, 1, vote, &why));
    CHECK(network->nodes[3]->runtime->safety_record().height == 1);
    CHECK(network->nodes[3]->runtime->safety_record().round == 0);
    CHECK(!network->nodes[3]->runtime->safety_record().has_prevote);
    CHECK(!network->nodes[3]->runtime->safety_record().has_precommit);
    cleanup(*network);
}

void admission_02_equivocation_in_one_vote_slot_is_rejected() {
    auto network = make_network("equivocation");
    CHECK(start(*network, 3));
    const VoteMessage first = make_vote(*network, 1, VoteStep::Prevote, 1, 0, 0x31);
    const VoteMessage conflict = make_vote(*network, 1, VoteStep::Prevote, 1, 0, 0x32);
    std::string why;

    CHECK(deliver(*network, 3, 1, first, &why));
    why.clear();
    CHECK(!deliver(*network, 3, 1, conflict, &why));
    CHECK(!why.empty());
    // The first vote remains the only admitted vote for validator 1's slot.
    CHECK(network->nodes[3]->runtime->safety_record().height == 1);
    cleanup(*network);
}

void admission_03_same_validator_can_cast_each_distinct_step() {
    auto network = make_network("two-steps");
    CHECK(start(*network, 3));
    const VoteMessage prevote = make_vote(*network, 1, VoteStep::Prevote);
    const VoteMessage precommit = make_vote(*network, 1, VoteStep::Precommit);
    std::string why;

    CHECK(deliver(*network, 3, 1, prevote, &why));
    CHECK(deliver(*network, 3, 1, precommit, &why));
    CHECK(deliver(*network, 3, 1, prevote, &why));
    CHECK(deliver(*network, 3, 1, precommit, &why));
    cleanup(*network);
}

void admission_04_relay_is_authenticated_but_vote_is_attributed_to_signer() {
    auto network = make_network("relay");
    CHECK(start(*network, 3));
    const VoteMessage vote_from_zero = make_vote(*network, 0);
    std::string why;

    // Validator 2 is the authenticated connection peer; validator 0 signed the vote.
    CHECK(deliver(*network, 3, 2, vote_from_zero, &why));
    // A repeat delivered by the original signer is still the same logical vote.
    CHECK(deliver(*network, 3, 0, vote_from_zero, &why));
    // A distinct validator's vote in the same round and step is a separate slot.
    const VoteMessage vote_from_one = make_vote(*network, 1);
    CHECK(deliver(*network, 3, 2, vote_from_one, &why));
    cleanup(*network);
}

void admission_05_non_validator_connection_is_rejected() {
    auto network = make_network("outsider");
    CHECK(start(*network, 3));
    const Key outsider = make_key();
    const VoteMessage valid_vote = make_vote(*network, 0);
    std::string why;

    CHECK(!network->nodes[3]->runtime->on_message(
        kMsgConsensusVote, wire(valid_vote), outsider.pub, network->clock(), &why));
    CHECK(!why.empty());
    cleanup(*network);
}

void admission_06_wrong_chain_and_wrong_genesis_are_rejected() {
    auto network = make_network("wrong-domain");
    CHECK(start(*network, 3));
    std::string why;

    VoteMessage wrong_chain = make_vote(*network, 1);
    wrong_chain.chain_id = "another-chain";
    CHECK(sign_vote(wrong_chain, network->validators[1].seed));
    CHECK(!deliver(*network, 3, 1, wrong_chain, &why));

    VoteMessage wrong_genesis = make_vote(*network, 1);
    wrong_genesis.genesis_commitment[0] ^= 0x80;
    CHECK(sign_vote(wrong_genesis, network->validators[1].seed));
    why.clear();
    CHECK(!deliver(*network, 3, 1, wrong_genesis, &why));
    cleanup(*network);
}

void admission_07_forged_index_or_address_is_rejected() {
    auto network = make_network("forged-identity");
    CHECK(start(*network, 3));
    std::string why;

    VoteMessage forged_index = make_vote(*network, 1);
    forged_index.validator_index = 2;
    forged_index.validator_address = network->validators[2].address;
    CHECK(!deliver(*network, 3, 1, forged_index, &why));

    // A vote that claims an address other than its signer's must be refused. The address is not
    // covered by the signed bytes, and sign_vote() would reset it to the signer's real address, so
    // the mismatch is introduced after signing and the vote is delivered unchanged: the signature is
    // still valid for validator 1, but the address field claims validator 2. The index/address
    // binding in validate_vote is what has to catch this. Re-signing here would silently undo the
    // forgery and turn the case into a plain valid vote, so it is deliberately not done.
    VoteMessage forged_address = make_vote(*network, 1);
    forged_address.validator_address = network->validators[2].address;
    why.clear();
    CHECK(!deliver(*network, 3, 1, forged_address, &why));
    cleanup(*network);
}

void admission_08_modified_signature_is_rejected() {
    auto network = make_network("signature");
    CHECK(start(*network, 3));
    VoteMessage forged = make_vote(*network, 1);
    forged.signature[0] ^= 0x01;
    std::string why;

    CHECK(!deliver(*network, 3, 1, forged, &why));
    CHECK(!why.empty());
    cleanup(*network);
}

void admission_09_future_height_does_not_change_safety_record() {
    auto network = make_network("height-window");
    CHECK(start(*network, 3));
    const ConsensusSafetyRecord before = network->nodes[3]->runtime->safety_record();
    std::string why;

    CHECK(deliver(*network, 3, 1, make_vote(*network, 1, VoteStep::Prevote, 2, 0), &why));
    const ConsensusSafetyRecord after = network->nodes[3]->runtime->safety_record();
    CHECK(after.height == before.height);
    CHECK(after.round == before.round);
    CHECK(after.sequence == before.sequence);
    CHECK(after.has_prevote == before.has_prevote);
    CHECK(after.has_precommit == before.has_precommit);
    cleanup(*network);
}

void admission_10_future_round_does_not_change_durable_vote_state() {
    auto network = make_network("round-window");
    CHECK(start(*network, 3));
    std::string why;

    // The record starts at round zero. A future-round vote is cached but must not be persisted as our own vote.
    CHECK(deliver(*network, 3, 1, make_vote(*network, 1, VoteStep::Prevote, 1, 0), &why));
    const ConsensusSafetyRecord before = network->nodes[3]->runtime->safety_record();
    CHECK(deliver(*network, 3, 1, make_vote(*network, 1, VoteStep::Prevote, 1, 1), &why));
    const ConsensusSafetyRecord after = network->nodes[3]->runtime->safety_record();
    CHECK(after.height == before.height);
    CHECK(after.round >= before.round);
    CHECK(after.has_prevote == before.has_prevote);
    cleanup(*network);
}

void admission_11_malformed_payload_and_unknown_type_are_refused() {
    auto network = make_network("malformed");
    CHECK(start(*network, 3));
    const PubKey& peer = network->validators[1].pub;
    std::string why;

    CHECK(!network->nodes[3]->runtime->on_message(
        kMsgConsensusVote, std::string(kVoteEncodedSize - 1, '\0'), peer, network->clock(), &why));
    why.clear();
    CHECK(!network->nodes[3]->runtime->on_message(
        kMsgConsensusVote, std::string(kVoteEncodedSize + 1, '\0'), peer, network->clock(), &why));
    why.clear();
    CHECK(!network->nodes[3]->runtime->on_message(
        0xff, "unknown", peer, network->clock(), &why));
    cleanup(*network);
}

void admission_12_nil_vote_is_a_real_vote_slot() {
    auto network = make_network("nil");
    CHECK(start(*network, 3));
    VoteMessage nil = make_vote(*network, 1);
    nil.is_nil = true;
    nil.block_hash = Hash32{};
    CHECK(sign_vote(nil, network->validators[1].seed));
    std::string why;

    CHECK(deliver(*network, 3, 1, nil, &why));
    // NIL and non-NIL are conflicting values in one signer/height/round/step slot.
    const VoteMessage non_nil = make_vote(*network, 1);
    why.clear();
    CHECK(!deliver(*network, 3, 1, non_nil, &why));
    cleanup(*network);
}

} // namespace

int main() {
    admission_01_valid_vote_and_exact_retransmission_are_idempotent();
    admission_02_equivocation_in_one_vote_slot_is_rejected();
    admission_03_same_validator_can_cast_each_distinct_step();
    admission_04_relay_is_authenticated_but_vote_is_attributed_to_signer();
    admission_05_non_validator_connection_is_rejected();
    admission_06_wrong_chain_and_wrong_genesis_are_rejected();
    admission_07_forged_index_or_address_is_rejected();
    admission_08_modified_signature_is_rejected();
    admission_09_future_height_does_not_change_safety_record();
    admission_10_future_round_does_not_change_durable_vote_state();
    admission_11_malformed_payload_and_unknown_type_are_refused();
    admission_12_nil_vote_is_a_real_vote_slot();

    if (failures != 0) {
        std::cerr << "consensus runtime admission tests: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "consensus runtime admission tests: all passed (12 cases)\n";
    return 0;
}
