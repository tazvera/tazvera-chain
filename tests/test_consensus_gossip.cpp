#include "taz/consensus_gossip.hpp"
#include "taz/consensus_safety.hpp"
#include "taz/crypto.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace taz;
namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

struct Key { PrivKey seed{}; PubKey pub{}; Address address{}; };
struct TestSet { ValidatorSetManifest manifest; std::vector<Key> keys; };

Hash32 genesis() { Hash32 h{}; h[0] = 0x47; h[31] = 0x91; return h; }
Hash32 block_hash(std::uint8_t n) { Hash32 h{}; h[0] = n; h[31] = static_cast<std::uint8_t>(n ^ 0xa5); return h; }

TestSet make_set() {
    TestSet set;
    for (std::size_t i = 0; i < kProtocol4ValidatorCount; ++i) {
        Key key;
        if (!generate_keypair(key.seed, key.pub)) std::exit(2);
        key.address = address_from_pubkey(key.pub);
        set.keys.push_back(key);
    }
    std::sort(set.keys.begin(), set.keys.end(), [](const Key& a, const Key& b) { return a.address < b.address; });
    for (const auto& key : set.keys) set.manifest.validators.push_back({key.address, key.pub, 1});
    return set;
}

VoteMessage make_vote(const TestSet& set, std::size_t index, VoteStep step,
                      std::uint64_t height = 7, std::uint32_t round = 2,
                      std::uint8_t target = 0x51) {
    VoteMessage vote;
    vote.chain_id = std::string(CHAIN_ID);
    vote.genesis_commitment = genesis();
    vote.height = height;
    vote.round = round;
    vote.step = step;
    vote.is_nil = false;
    vote.block_hash = block_hash(target);
    vote.timestamp_seconds = 1796500000 + static_cast<std::int64_t>(index);
    vote.timestamp_nanos = static_cast<std::uint32_t>(index);
    vote.validator_address = set.keys[index].address;
    vote.validator_index = static_cast<std::uint32_t>(index);
    if (!sign_vote(vote, set.keys[index].seed)) std::exit(2);
    return vote;
}

CommitCertificate make_certificate(const TestSet& set, std::uint64_t height = 7,
                                    std::uint32_t round = 2, std::uint8_t target = 0x51) {
    CommitCertificate certificate;
    certificate.height = height;
    certificate.round = round;
    certificate.block_hash = block_hash(target);
    for (std::size_t i = 0; i < kCommitCertificateQuorum; ++i)
        certificate.votes.push_back(make_vote(set, i, VoteStep::Precommit, height, round, target));
    return certificate;
}

bool connected_pair(Listener& listener, Socket& server, Socket& client, std::string& why) {
    if (!listen_loopback(0, listener, &why)) return false;
    if (!connect_loopback(listener.port, client, &why)) return false;
    if (!accept_one(listener.socket, server, &why)) return false;
    return true;
}

std::string raw_frame(std::uint8_t type, std::string_view payload) {
    const auto n = static_cast<std::uint32_t>(payload.size());
    std::string out;
    out.push_back(static_cast<char>((n >> 24) & 0xff));
    out.push_back(static_cast<char>((n >> 16) & 0xff));
    out.push_back(static_cast<char>((n >> 8) & 0xff));
    out.push_back(static_cast<char>(n & 0xff));
    out.push_back(static_cast<char>(type));
    out.append(payload.data(), payload.size());
    return out;
}

void g01_vote_and_certificate_reach_two_authenticated_nodes() {
    auto set = make_set();
    Listener listener; Socket server, client; std::string why;
    CHECK(connected_pair(listener, server, client, why));
    if (!server.valid() || !client.valid()) return;
    PlainTransport sender(client), receiver(server);
    ConsensusGossipCache node_b(std::string(CHAIN_ID), genesis(), set.manifest);
    ConsensusGossipCache node_a(std::string(CHAIN_ID), genesis(), set.manifest);

    const VoteMessage vote = make_vote(set, 0, VoteStep::Prevote);
    CHECK(send_consensus_vote(sender, vote, &why));
    ConsensusGossipMessage received;
    GossipDisposition disposition = GossipDisposition::Rejected;
    CHECK(receive_consensus_gossip(receiver, set.keys[0].pub,
                                   node_b, received, disposition, &why));
    CHECK(received.kind == ConsensusGossipKind::Vote);
    CHECK(received.vote.validator_address == set.keys[0].address);
    CHECK(disposition == GossipDisposition::New);

    const CommitCertificate certificate = make_certificate(set);
    CHECK(send_consensus_certificate(receiver, certificate, &why));
    CHECK(receive_consensus_gossip(sender, set.keys[1].pub,
                                   node_a, received, disposition, &why));
    CHECK(received.kind == ConsensusGossipKind::Certificate);
    CHECK(received.certificate.height == certificate.height);
    CHECK(received.certificate.block_hash == certificate.block_hash);
    CHECK(disposition == GossipDisposition::New);
}

void g02_vote_must_match_authenticated_validator_identity() {
    auto set = make_set();
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    const VoteMessage vote = make_vote(set, 0, VoteStep::Prevote);
    GossipDisposition disposition = GossipDisposition::Rejected;
    std::string why;
    // Slice 7b: a vote is authenticated by its own signature, so a validator may RELAY another validator's vote.
    // (This line used to assert that a vote whose signer is not the sending peer is refused; that was the full-mesh-only rule.)
    // What must still fail: a vote whose own checks fail, whatever peer carries it.
    VoteMessage wrong_genesis = vote;
    wrong_genesis.genesis_commitment[0] ^= 0x01;
    CHECK(sign_vote(wrong_genesis, set.keys[0].seed));
    CHECK(!cache.accept_vote(wrong_genesis, set.keys[0].pub, disposition, &why));
    CHECK(cache.accept_vote(vote, set.keys[0].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
    VoteMessage forged_index = vote;   // claims to be validator 1 but carries validator 0's signature
    forged_index.validator_index = 1;
    forged_index.validator_address = set.keys[1].address;
    CHECK(!cache.accept_vote(forged_index, set.keys[1].pub, disposition, &why));
    CHECK(!cache.accept_vote(forged_index, set.keys[0].pub, disposition, &why));
}

void g03_duplicate_and_looped_gossip_is_harmless() {
    auto set = make_set();
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    const VoteMessage vote = make_vote(set, 0, VoteStep::Prevote);
    GossipDisposition disposition = GossipDisposition::Rejected;
    std::string why;
    CHECK(cache.accept_vote(vote, set.keys[0].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
    CHECK(!cache.should_forward_vote(vote, set.keys[0].pub)); // never echo to the source
    CHECK(cache.should_forward_vote(vote, set.keys[1].pub));
    CHECK(!cache.should_forward_vote(vote, set.keys[1].pub)); // never send twice to one peer
    CHECK(cache.accept_vote(vote, set.keys[0].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::Duplicate);
    CHECK(!cache.should_forward_vote(vote, set.keys[0].pub));

    const CommitCertificate certificate = make_certificate(set);
    CHECK(cache.accept_certificate(certificate, set.keys[1].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
    CHECK(!cache.should_forward_certificate(certificate, set.keys[1].pub));
    CHECK(cache.should_forward_certificate(certificate, set.keys[2].pub));
    CHECK(!cache.should_forward_certificate(certificate, set.keys[2].pub));
    CHECK(cache.accept_certificate(certificate, set.keys[1].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::Duplicate);

    ConsensusSafetyRecord floor;
    floor.chain_id = std::string(CHAIN_ID);
    floor.genesis_commitment = genesis();
    floor.height = 8;
    floor.round = 0;
    floor.sequence = 1;
    CHECK(cache.restore_safety_record(floor, &why));
    CHECK(!cache.accept_vote(vote, set.keys[0].pub, disposition, &why));
    CHECK(!cache.accept_certificate(certificate, set.keys[1].pub, disposition, &why));
}

void g04_conflicting_vote_slot_and_conflicting_certificate_are_rejected() {
    auto set = make_set();
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    GossipDisposition disposition = GossipDisposition::Rejected;
    std::string why;
    const VoteMessage first = make_vote(set, 0, VoteStep::Prevote, 7, 2, 0x51);
    const VoteMessage conflict = make_vote(set, 0, VoteStep::Prevote, 7, 2, 0x52);
    CHECK(cache.accept_vote(first, set.keys[0].pub, disposition, &why));
    CHECK(!cache.accept_vote(conflict, set.keys[0].pub, disposition, &why));

    const CommitCertificate certificate = make_certificate(set, 7, 2, 0x51);
    const CommitCertificate conflicting_certificate = make_certificate(set, 7, 2, 0x52);
    CHECK(cache.accept_certificate(certificate, set.keys[1].pub, disposition, &why));
    CHECK(!cache.accept_certificate(conflicting_certificate, set.keys[1].pub, disposition, &why));
}

void g05_malformed_and_oversized_network_payloads_are_rejected() {
    auto set = make_set();
    Listener listener; Socket server, client; std::string why;
    CHECK(connected_pair(listener, server, client, why));
    if (!server.valid() || !client.valid()) return;
    PlainTransport receiver(server);
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    ConsensusGossipMessage received;
    GossipDisposition disposition = GossipDisposition::Rejected;

    CHECK(send_all(client, raw_frame(kMsgConsensusVote, std::string(kMaxConsensusVoteMessageBytes, 'x')), &why));
    CHECK(!receive_consensus_gossip(receiver, set.keys[0].pub,
                                    cache, received, disposition, &why));

    why.clear();
    CHECK(send_all(client, raw_frame(kMsgConsensusVote, std::string(kMaxConsensusVoteMessageBytes + 1, 'x')), &why));
    CHECK(!receive_consensus_gossip(receiver, set.keys[0].pub,
                                    cache, received, disposition, &why));

    Listener cert_listener; Socket cert_server, cert_client; why.clear();
    CHECK(connected_pair(cert_listener, cert_server, cert_client, why));
    if (!cert_server.valid() || !cert_client.valid()) return;
    PlainTransport cert_receiver(cert_server);
    ConsensusGossipCache cert_cache(std::string(CHAIN_ID), genesis(), set.manifest);
    CHECK(send_all(cert_client, raw_frame(kMsgConsensusCertificate,
                                          std::string(kMaxConsensusCertificateMessageBytes + 1, 'x')), &why));
    CHECK(!receive_consensus_gossip(cert_receiver, set.keys[0].pub,
                                    cert_cache, received, disposition, &why));
}

void g06_unknown_message_type_is_silently_skipped_on_consensus_stream() {
    auto set = make_set();
    Listener listener; Socket server, client; std::string why;
    CHECK(connected_pair(listener, server, client, why));
    if (!server.valid() || !client.valid()) return;
    PlainTransport sender(client), receiver(server);
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    const VoteMessage vote = make_vote(set, 0, VoteStep::Prevote);
    CHECK(send_all(client, raw_frame(200, "future-message"), &why));
    CHECK(send_consensus_vote(sender, vote, &why));
    ConsensusGossipMessage received;
    GossipDisposition disposition = GossipDisposition::Rejected;
    CHECK(receive_consensus_gossip(receiver, set.keys[0].pub,
                                   cache, received, disposition, &why));
    CHECK(received.kind == ConsensusGossipKind::Vote);
    CHECK(disposition == GossipDisposition::New);
}

void g09_committed_block_survives_gossip_cache_restart() {
    auto set = make_set();
    ConsensusSafetyRecord record;
    record.chain_id = std::string(CHAIN_ID);
    record.genesis_commitment = genesis();
    record.height = 8;
    record.round = 4;
    record.height_committed = true;
    record.committed_block = block_hash(0x52);
    record.commit_round = 3;
    record.sequence = 9;

    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    std::string why;
    CHECK(cache.restore_safety_record(record, &why));

    GossipDisposition disposition = GossipDisposition::Rejected;
    const CommitCertificate same_block = make_certificate(set, 8, 3, 0x52);
    const CommitCertificate conflicting_block = make_certificate(set, 8, 3, 0x53);
    CHECK(cache.accept_certificate(same_block, set.keys[1].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
    CHECK(!cache.accept_certificate(conflicting_block, set.keys[1].pub, disposition, &why));
    CHECK(!cache.accept_vote(make_vote(set, 0, VoteStep::Prevote, 8, 4),
                             set.keys[0].pub, disposition, &why));
}

void g08_duplicate_wire_message_is_skipped_before_next_new_vote() {
    auto set = make_set();
    Listener listener; Socket server, client; std::string why;
    CHECK(connected_pair(listener, server, client, why));
    if (!server.valid() || !client.valid()) return;
    PlainTransport sender(client), receiver(server);
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    const VoteMessage first = make_vote(set, 0, VoteStep::Prevote);
    const VoteMessage next = make_vote(set, 0, VoteStep::Precommit);
    CHECK(send_consensus_vote(sender, first, &why));
    CHECK(send_consensus_vote(sender, first, &why)); // retransmission is not delivered twice
    CHECK(send_consensus_vote(sender, next, &why));
    ConsensusGossipMessage received;
    GossipDisposition disposition = GossipDisposition::Rejected;
    CHECK(receive_consensus_gossip(receiver, set.keys[0].pub,
                                   cache, received, disposition, &why));
    CHECK(received.vote.validator_index == 0);
    CHECK(receive_consensus_gossip(receiver, set.keys[0].pub,
                                   cache, received, disposition, &why));
    CHECK(received.vote.validator_index == 0);
    CHECK(received.vote.step == VoteStep::Precommit);
    CHECK(disposition == GossipDisposition::New);

    const CommitCertificate first_certificate = make_certificate(set, 7, 2, 0x51);
    const CommitCertificate next_certificate = make_certificate(set, 8, 0, 0x52);
    CHECK(send_consensus_certificate(sender, first_certificate, &why));
    CHECK(send_consensus_certificate(sender, first_certificate, &why)); // duplicate certificate is dropped
    CHECK(send_consensus_certificate(sender, next_certificate, &why));
    CHECK(receive_consensus_gossip(receiver, set.keys[0].pub,
                                   cache, received, disposition, &why));
    CHECK(received.kind == ConsensusGossipKind::Certificate);
    CHECK(received.certificate.height == 7);
    CHECK(receive_consensus_gossip(receiver, set.keys[0].pub,
                                   cache, received, disposition, &why));
    CHECK(received.kind == ConsensusGossipKind::Certificate);
    CHECK(received.certificate.height == 8);
}

void g07_restart_reloads_safety_position_and_rejoins_without_old_round() {
    auto set = make_set();
    const auto directory = fs::temp_directory_path() /
        ("taz_consensus_gossip_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(directory);
    const auto path = directory / "validator.safety";
    const VoteMessage local_vote = make_vote(set, 0, VoteStep::Prevote, 8, 4);

    {
        DurableSafetyStore store(path.string(), std::string(CHAIN_ID), genesis(),
                                 set.keys[0].address, 0, set.manifest);
        CHECK(store.load());
        CHECK(store.advance_to(8, 4));
        CHECK(store.persist_vote(local_vote));
    }
    {
        DurableSafetyStore restarted(path.string(), std::string(CHAIN_ID), genesis(),
                                     set.keys[0].address, 0, set.manifest);
        CHECK(restarted.load());
        CHECK(restarted.record().height == 8);
        CHECK(restarted.record().round == 4);
        CHECK(restarted.record().has_prevote);
        CHECK(!restarted.advance_to(8, 3));
        CHECK(!restarted.persist_vote(make_vote(set, 0, VoteStep::Prevote, 8, 3)));

        ConsensusStateMachine machine(std::string(CHAIN_ID), genesis(), set.manifest, 0);
        CHECK(machine.restore(restarted.record()));
        CHECK(machine.state().height == 8);
        CHECK(machine.state().round == 4);

        Listener listener; Socket server, client; std::string why;
        CHECK(connected_pair(listener, server, client, why));
        if (server.valid() && client.valid()) {
            PlainTransport sender(client), receiver(server);
            ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
            CHECK(cache.restore_safety_record(restarted.record(), &why)); // seed floors from durable state
            GossipDisposition stale_disposition = GossipDisposition::Rejected;
            CHECK(!cache.accept_vote(make_vote(set, 1, VoteStep::Prevote, 8, 3),
                                     set.keys[1].pub, stale_disposition, &why));
            CHECK(send_consensus_vote(sender, make_vote(set, 1, VoteStep::Prevote, 8, 4), &why));
            ConsensusGossipMessage received;
            GossipDisposition disposition = GossipDisposition::Rejected;
            CHECK(receive_consensus_gossip(receiver, set.keys[1].pub,
                                           cache, received, disposition, &why));
            CHECK(received.vote.height == 8 && received.vote.round == 4);
            CHECK(disposition == GossipDisposition::New);
        }
    }
    std::error_code ignored;
    fs::remove_all(directory, ignored);
}

// Slice 7b: half mesh A - B - C (validators 0, 1, 2; A and C are not connected). B relays A's vote to C.
void g10_half_mesh_relays_a_vote_through_a_middle_validator() {
    auto set = make_set();
    ConsensusGossipCache cache_b(std::string(CHAIN_ID), genesis(), set.manifest);
    ConsensusGossipCache cache_c(std::string(CHAIN_ID), genesis(), set.manifest);
    const VoteMessage vote_a = make_vote(set, 0, VoteStep::Prevote);
    GossipDisposition disposition = GossipDisposition::Rejected;
    std::string why;
    // B hears A's vote from A, and must pass it on to C but never back to A
    CHECK(cache_b.accept_vote(vote_a, set.keys[0].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
    CHECK(!cache_b.should_forward_vote(vote_a, set.keys[0].pub));
    CHECK(cache_b.should_forward_vote(vote_a, set.keys[2].pub));
    CHECK(!cache_b.should_forward_vote(vote_a, set.keys[2].pub));   // once per target

    // over a real loopback connection B -> C; C knows the sender is validator B (index 1), the vote is A's
    Listener listener; Socket server, client;
    CHECK(connected_pair(listener, server, client, why));
    if (!server.valid() || !client.valid()) return;
    PlainTransport sender(client), receiver(server);
    CHECK(send_consensus_vote(sender, vote_a, &why));
    ConsensusGossipMessage received;
    CHECK(receive_consensus_gossip(receiver, set.keys[1].pub, cache_c, received, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
    CHECK(received.kind == ConsensusGossipKind::Vote);
    CHECK(received.vote.validator_index == 0 && received.vote.validator_address == set.keys[0].address);

    // it was recorded in A's slot, not B's: the same vote arriving again, from B or later from A, is a duplicate...
    CHECK(cache_c.accept_vote(vote_a, set.keys[1].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::Duplicate);
    CHECK(cache_c.accept_vote(vote_a, set.keys[0].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::Duplicate);
    // ...B's own vote for the same height/round/step is a different slot, so it is new and not a conflict
    CHECK(cache_c.accept_vote(make_vote(set, 1, VoteStep::Prevote), set.keys[1].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
    // a different vote by A in A's slot is still equivocation, however it reaches C
    CHECK(!cache_c.accept_vote(make_vote(set, 0, VoteStep::Prevote, 7, 2, 0x77), set.keys[1].pub, disposition, &why));
    // C does not send A's vote back to B, its source
    CHECK(!cache_c.should_forward_vote(vote_a, set.keys[1].pub));
}

// Slice 7b: the sender must still be a validator, proven by the handshake key the caller passes in.
void g12_gossip_safety_floor_rejects_rollback_atomically() {
    auto set = make_set();
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    GossipDisposition disposition = GossipDisposition::Rejected;
    std::string why;

    const VoteMessage old_vote = make_vote(set, 0, VoteStep::Prevote, 8, 3);
    const VoteMessage current_vote = make_vote(set, 1, VoteStep::Prevote, 8, 4);
    CHECK(cache.accept_vote(make_vote(set, 2, VoteStep::Prevote, 7, 9),
                            set.keys[2].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);

    ConsensusSafetyRecord floor;
    floor.chain_id = std::string(CHAIN_ID);
    floor.genesis_commitment = genesis();
    floor.height = 8;
    floor.round = 4;
    floor.sequence = 10;
    CHECK(cache.restore_safety_record(floor, &why));

    // A stale snapshot at the same height must not lower the round floor.
    ConsensusSafetyRecord rollback = floor;
    rollback.round = 3;
    rollback.sequence = 11;
    CHECK(!cache.restore_safety_record(rollback, &why));
    CHECK(!cache.accept_vote(old_vote, set.keys[0].pub, disposition, &why));
    CHECK(cache.accept_vote(current_vote, set.keys[1].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);

    // Nor may a snapshot from an older height replace the already-restored floor.
    ConsensusSafetyRecord older = floor;
    older.height = 7;
    older.round = 99;
    older.sequence = 12;
    CHECK(!cache.restore_safety_record(older, &why));
    CHECK(!cache.accept_vote(make_vote(set, 3, VoteStep::Prevote, 8, 3),
                             set.keys[3].pub, disposition, &why));
    CHECK(cache.accept_vote(make_vote(set, 3, VoteStep::Prevote, 8, 4),
                            set.keys[3].pub, disposition, &why));
}

void g11_sender_that_is_not_a_validator_is_refused() {
    auto set = make_set();
    Key stranger;
    if (!generate_keypair(stranger.seed, stranger.pub)) std::exit(2);
    ConsensusGossipCache cache(std::string(CHAIN_ID), genesis(), set.manifest);
    const VoteMessage vote = make_vote(set, 0, VoteStep::Prevote);   // a perfectly valid vote of validator 0
    GossipDisposition disposition = GossipDisposition::Rejected;
    std::string why;
    CHECK(!cache.accept_vote(vote, stranger.pub, disposition, &why));
    CHECK(disposition == GossipDisposition::Rejected);
    CHECK(!cache.accept_certificate(make_certificate(set), stranger.pub, disposition, &why));
    CHECK(!cache.should_forward_vote(vote, stranger.pub));
    CHECK(!cache.should_forward_certificate(make_certificate(set), stranger.pub));

    Listener listener; Socket server, client;
    CHECK(connected_pair(listener, server, client, why));
    if (!server.valid() || !client.valid()) return;
    PlainTransport sender(client), receiver(server);
    CHECK(send_consensus_vote(sender, vote, &why));
    ConsensusGossipMessage received;
    CHECK(!receive_consensus_gossip(receiver, stranger.pub, cache, received, disposition, &why));
    // nothing was recorded: the same vote from a real validator is still new
    CHECK(cache.accept_vote(vote, set.keys[1].pub, disposition, &why));
    CHECK(disposition == GossipDisposition::New);
}

} // namespace

int main() {
    std::string error;
    if (!net_startup(&error)) { std::cerr << "net_startup failed: " << error << "\n"; return 1; }
    g01_vote_and_certificate_reach_two_authenticated_nodes();
    g02_vote_must_match_authenticated_validator_identity();
    g03_duplicate_and_looped_gossip_is_harmless();
    g04_conflicting_vote_slot_and_conflicting_certificate_are_rejected();
    g05_malformed_and_oversized_network_payloads_are_rejected();
    g06_unknown_message_type_is_silently_skipped_on_consensus_stream();
    g07_restart_reloads_safety_position_and_rejoins_without_old_round();
    g08_duplicate_wire_message_is_skipped_before_next_new_vote();
    g09_committed_block_survives_gossip_cache_restart();
    g10_half_mesh_relays_a_vote_through_a_middle_validator();
    g11_sender_that_is_not_a_validator_is_refused();
    g12_gossip_safety_floor_rejects_rollback_atomically();
    net_cleanup();
    if (failures == 0) { std::cout << "consensus gossip tests: all passed (12 cases)\n"; return 0; }
    std::cerr << "consensus gossip tests: " << failures << " failure(s)\n";
    return 1;
}
