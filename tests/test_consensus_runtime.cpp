// In-process tests of the protocol-4 consensus loop: four validators, each with its own chain, safety file and
// ConsensusRuntime, exchanging exactly the bytes the network would (outbox() -> on_message()).
//
//   1. four validators commit three heights; every chain ends on the same tip; the safety record says "committed"
//      before the chain file changes
//   2. one validator never starts: the other three still commit, through a round change where it was the proposer
//   3. restart sweep: one validator is killed and restarted at many different moments; its safety record never goes back
//      (height, round, sequence), a vote it released is never replaced by another, and the network still agrees
//   4. a proposal counts only when the proposer itself sent it
//   5. what is refused: a peer that is not a validator, garbage, a vote for another chain
// TAZ_TEST_LOG=1 prints every decision of every validator.
#include "taz/chain.hpp"
#include "taz/consensus_runtime.hpp"
#include "taz/crypto.hpp"
#include "taz/export.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"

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

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

namespace {

constexpr std::int64_t kBaseUnix = 1'900'000'000;
constexpr std::int64_t kTimeoutMs = 1000;

struct Key { PrivKey seed{}; PubKey pub{}; Address address{}; };
Key make_key() { Key k; if (!generate_keypair(k.seed, k.pub)) std::exit(2); k.address = address_from_pubkey(k.pub); return k; }

struct Node {
    Chain chain;
    std::unique_ptr<ConsensusRuntime> rt;
    Key key;
    std::string chain_path, safety_path;
    bool up = false;
    bool fail_chain_persist = false;
    std::uint64_t saved_height = 0;   // chain height at the last write to the chain file
};

struct Net {
    std::vector<Key> keys;     // sorted by address: keys[i] is validator index i
    ValidatorSetManifest manifest;
    Chain base;
    fs::path dir;
    std::vector<std::unique_ptr<Node>> nodes;
    std::int64_t ms = 0;
    int bad_messages = 0;
    int order_violations = 0;   // a new block written to the chain file while the safety record did not yet say "committed"
    ConsensusClock clock() const { return {ms, kBaseUnix + ms / 1000}; }
};

std::unique_ptr<Net> make_net(const std::string& name) {
    auto net = std::make_unique<Net>();
    for (int i = 0; i < 4; ++i) net->keys.push_back(make_key());
    std::sort(net->keys.begin(), net->keys.end(), [](const Key& a, const Key& b) { return a.address < b.address; });
    for (const Key& k : net->keys) net->manifest.validators.push_back({k.address, k.pub, 1});
    const Key owner = make_key(), other = make_key();
    if (!net->base.init_genesis(owner.address, 1'000'000, other.address, 1'000)) std::exit(2);
    if (!net->base.set_validator_set(net->manifest).ok) std::exit(2);
    net->dir = fs::temp_directory_path() /
               ("taz_cons_rt_" + name + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(net->dir);
    for (std::size_t i = 0; i < 4; ++i) {
        auto node = std::make_unique<Node>();
        node->chain = net->base;
        node->key = net->keys[i];
        node->chain_path = (net->dir / ("chain" + std::to_string(i) + ".json")).string();
        node->safety_path = (net->dir / ("safety" + std::to_string(i) + ".bin")).string();
        net->nodes.push_back(std::move(node));
    }
    return net;
}

bool start_node(Net& net, std::size_t i, std::string* why = nullptr) {
    Node& n = *net.nodes[i];
    ConsensusRuntimeConfig cfg;
    cfg.safety_path = n.safety_path;
    cfg.key = n.key.seed;
    cfg.public_key = n.key.pub;
    cfg.timeout_base_ms = kTimeoutMs;
    if (std::getenv("TAZ_TEST_LOG")) cfg.log = [i](const std::string& line) { std::cerr << "[" << i << "] " << line << "\n"; };
    Node* self = &n;
    Net* world = &net;
    cfg.persist_chain = [self, world](std::string* e) {
        if (self->fail_chain_persist) {
            if (e) *e = "injected chain persistence failure";
            return false;
        }
        // A new block is going to the chain file: the record must already say that height is committed (durable first).
        if (self->rt && self->chain.height() > self->saved_height && self->chain.height() == self->rt->safety_record().height &&
            !self->rt->safety_record().height_committed)
            ++world->order_violations;
        self->saved_height = self->chain.height();
        if (self->fail_chain_persist) {
            if (e) *e = "simulated chain persistence failure";
            return false;
        }
        return save_chain_json(self->chain, self->chain_path, e);
    };
    n.rt = std::make_unique<ConsensusRuntime>(n.chain, cfg);
    n.up = n.rt->start(net.clock(), why);
    return n.up;
}

// Power loss: the runtime is gone, the chain comes back from its file, exactly as taznode would load it.
void kill_node(Net& net, std::size_t i) {
    Node& n = *net.nodes[i];
    n.rt.reset();
    n.up = false;
    if (fs::exists(n.chain_path)) {
        Chain loaded;
        std::string why;
        if (!load_chain_json(n.chain_path, loaded, &why)) { std::cerr << "reload failed: " << why << "\n"; std::exit(2); }
        n.chain = std::move(loaded);
        n.saved_height = n.chain.height();
    } else {
        n.chain = net.base;
        n.saved_height = 0;
    }
}

// What block sync does before the consensus exchange on a real connection: the node that is ahead sends the blocks.
void sync_blocks(Chain& from, Chain& to) {
    while (to.height() < from.height()) {
        const Block& next = from.blocks()[static_cast<std::size_t>(to.height() + 1)];
        if (!to.accept_block(next).ok) break;
    }
}

void exchange(Net& net, std::size_t a, std::size_t b) {
    Node& na = *net.nodes[a];
    Node& nb = *net.nodes[b];
    if (!na.up || !nb.up) return;
    sync_blocks(na.chain, nb.chain);
    sync_blocks(nb.chain, na.chain);
    na.saved_height = na.chain.height();   // taznode saves the chain after a sync; this stand-in keeps the same count
    nb.saved_height = nb.chain.height();
    for (const ConsensusWireMessage& m : na.rt->outbox()) {
        std::string why;
        if (!nb.rt->on_message(m.type, m.payload, na.key.pub, net.clock(), &why)) {
            std::cerr << "message from " << a << " to " << b << " refused: " << why << "\n";
            ++net.bad_messages;
        }
    }
}

void step(Net& net) {
    net.ms += 100;
    for (auto& n : net.nodes) if (n->up) n->rt->tick(net.clock());
    for (int pass = 0; pass < 2; ++pass)
        for (std::size_t a = 0; a < 4; ++a)
            for (std::size_t b = 0; b < 4; ++b)
                if (a != b) exchange(net, a, b);
}

bool all_up_reached(const Net& net, std::uint64_t height) {
    for (const auto& n : net.nodes) if (n->up && n->chain.height() < height) return false;
    return true;
}

bool agree(const Net& net) {
    const Node* first = nullptr;
    for (const auto& n : net.nodes) {
        if (!n->up) continue;
        if (!first) { first = n.get(); continue; }
        const std::uint64_t h = std::min(first->chain.height(), n->chain.height());
        if (first->chain.blocks()[static_cast<std::size_t>(h)].hash() != n->chain.blocks()[static_cast<std::size_t>(h)].hash()) return false;
    }
    return true;
}

// The runtimes hold the safety files open (Windows will not delete an open file): close them first, and never throw.
void cleanup(Net& net) {
    for (auto& n : net.nodes) n->rt.reset();
    std::error_code ec;
    fs::remove_all(net.dir, ec);
}

std::vector<std::uint8_t> vote_bytes(const VoteMessage& v) { std::vector<std::uint8_t> out; encode_vote(v, out); return out; }

// --- 1 ---------------------------------------------------------------------------------------------------------------
void test_four_validators_commit() {
    auto net = make_net("happy");
    for (std::size_t i = 0; i < 4; ++i) CHECK(start_node(*net, i));
    int steps = 0;
    while (!all_up_reached(*net, 3) && steps++ < 600) step(*net);
    CHECK(all_up_reached(*net, 3));
    CHECK(agree(*net));
    CHECK(net->bad_messages == 0);
    CHECK(net->order_violations == 0);
    for (const auto& n : net->nodes) {
        CHECK(n->chain.finalized_height() >= 2);                  // the tip's parent is final through the certificate in the tip
        CHECK(n->rt->safety_record().height >= 3);
    }
    cleanup(*net);
}

// --- 2 ---------------------------------------------------------------------------------------------------------------
void test_three_of_four_with_round_change() {
    auto net = make_net("three");
    for (std::size_t i = 1; i < 4; ++i) CHECK(start_node(*net, i));   // validator 0 never starts; it is the proposer at height 1 round 0
    int steps = 0;
    while (!all_up_reached(*net, 3) && steps++ < 2000) step(*net);
    CHECK(all_up_reached(*net, 3));
    CHECK(agree(*net));
    CHECK(net->bad_messages == 0);
    // Height 1 round 0 belongs to validator 0, which is silent, so height 1 was decided in a later round.
    const Block& b1 = net->nodes[1]->chain.blocks()[1];
    CHECK(b1.consensus_round >= 1);
    cleanup(*net);
}

// --- 3 ---------------------------------------------------------------------------------------------------------------
struct Position { std::uint64_t height = 0; std::uint32_t round = 0; std::uint64_t sequence = 0; bool has_prevote = false, has_precommit = false;
                  std::vector<std::uint8_t> prevote, precommit; bool committed = false; };
Position snapshot(const ConsensusSafetyRecord& r) {
    Position p; p.height = r.height; p.round = r.round; p.sequence = r.sequence; p.committed = r.height_committed;
    p.has_prevote = r.has_prevote; p.has_precommit = r.has_precommit;
    if (r.has_prevote) p.prevote = vote_bytes(r.prevote);
    if (r.has_precommit) p.precommit = vote_bytes(r.precommit);
    return p;
}
// True when `now` is the same place as `before` or later, and a vote that was already released is still the same vote.
bool never_back(const Position& before, const Position& now) {
    if (now.height < before.height) return false;
    if (now.height == before.height) {
        if (now.round < before.round) return false;
        if (now.sequence < before.sequence) return false;
        if (now.round == before.round) {
            if (before.has_prevote && (!now.has_prevote || now.prevote != before.prevote)) return false;
            if (before.has_precommit && (!now.has_precommit || now.precommit != before.precommit)) return false;
            if (before.committed && !now.committed) return false;
        }
    }
    return true;
}

void restart_run(std::size_t victim, int cut, int down_steps) {
    auto net = make_net("restart");
    for (std::size_t i = 0; i < 4; ++i) CHECK(start_node(*net, i));
    Position last = snapshot(net->nodes[victim]->rt->safety_record());
    int steps = 0;
    bool restarted = false;
    int restart_at = -1;
    while (steps++ < 2500) {
        step(*net);
        if (net->nodes[victim]->up) {
            const Position now = snapshot(net->nodes[victim]->rt->safety_record());
            CHECK(never_back(last, now));
            last = now;
        }
        if (steps == cut) { kill_node(*net, victim); restart_at = steps + down_steps; }
        if (!restarted && restart_at >= 0 && steps == restart_at) {
            std::string why;
            CHECK(start_node(*net, victim, &why));
            restarted = true;
            // The record that came back is the one that was there: nothing older, no vote replaced.
            CHECK(never_back(last, snapshot(net->nodes[victim]->rt->safety_record())));
            last = snapshot(net->nodes[victim]->rt->safety_record());
        }
        if (restarted && all_up_reached(*net, 4)) break;
    }
    CHECK(restarted || cut >= steps);
    CHECK(all_up_reached(*net, 4));
    CHECK(agree(*net));
    CHECK(net->bad_messages == 0);
    cleanup(*net);
}

void test_restart_sweep() {
#ifdef TAZ_SANITIZED_BUILD
    const int step_by = 20;
#else
    const int step_by = 7;
#endif
    for (int cut = 1; cut <= 60; cut += step_by) restart_run(2, cut, 4);               // a quick restart
    for (int cut = 2; cut <= 60; cut += 3 * step_by + 10) restart_run(0, cut, 40);     // a long outage of the first proposer
    restart_run(3, 25, 0);                                                             // restart in the same instant
}

// --- 4 ---------------------------------------------------------------------------------------------------------------
void test_proposal_only_from_the_proposer() {
    for (int from_proposer = 0; from_proposer < 2; ++from_proposer) {
        auto net = make_net(from_proposer ? "prop_ok" : "prop_relay");
        CHECK(start_node(*net, 0));          // validator 0 proposes height 1 round 0
        CHECK(start_node(*net, 3));
        net->ms += 100;
        net->nodes[0]->rt->tick(net->clock());   // validator 0 makes its proposal; nothing is delivered by itself
        std::string body;
        for (const ConsensusWireMessage& m : net->nodes[0]->rt->outbox())
            if (m.type == kMsgConsensusProposal) body = m.payload;
        CHECK(!body.empty());
        // validator 3 hears the block either from validator 0 (the proposer) or from validator 1 (a validator, not the proposer)
        const PubKey& sender = from_proposer ? net->keys[0].pub : net->keys[1].pub;
        std::string why;
        CHECK(net->nodes[3]->rt->on_message(kMsgConsensusProposal, body, sender, net->clock(), &why));
        for (int i = 0; i < 6; ++i) { net->ms += 100; net->nodes[3]->rt->tick(net->clock()); }   // well short of the 1000 ms timeout
        const ConsensusSafetyRecord early = net->nodes[3]->rt->safety_record();
        if (from_proposer) {
            CHECK(early.has_prevote && !early.prevote.is_nil);   // voted for the block at once
        } else {
            CHECK(!early.has_prevote);                           // a relayed block is not a proposal: it waits for the timeout
            for (int i = 0; i < 6; ++i) { net->ms += 100; net->nodes[3]->rt->tick(net->clock()); }   // now past the timeout
            const ConsensusSafetyRecord late = net->nodes[3]->rt->safety_record();
            CHECK(late.round == 0 && late.has_prevote && late.prevote.is_nil);   // and then a NIL prevote, not a vote for the relayed block
        }
        cleanup(*net);
    }
}

// --- 5 ---------------------------------------------------------------------------------------------------------------
void test_runtime_stops_when_vote_cannot_be_persisted() {
    auto net = make_net("vote_persist_failure");
    CHECK(start_node(*net, 0)); // validator 0 proposes height 1, round 0
    CHECK(start_node(*net, 3)); // validator 3 waits for the proposal

    // Advance the proposer clock so the runtime emits its initial proposal before inspecting the outbox.
    net->ms += 100;
    net->nodes[0]->rt->tick(net->clock());

    std::string proposal_payload;
    for (const ConsensusWireMessage& message : net->nodes[0]->rt->outbox())
        if (message.type == kMsgConsensusProposal) proposal_payload = message.payload;
    CHECK(!proposal_payload.empty());

    // Keep the safety-store lock, but make its destination impossible to replace. This forces the
    // next durable vote write to fail without relying on OS-specific permission behavior.
    Node& receiver = *net->nodes[3];
    std::error_code ec;
    fs::remove(receiver.safety_path, ec);
    CHECK(!ec);
    fs::create_directory(receiver.safety_path, ec);
    CHECK(!ec);

    std::string why;
    CHECK(receiver.rt->on_message(kMsgConsensusProposal, proposal_payload,
                                  net->keys[0].pub, net->clock(), &why));
    CHECK(!receiver.rt->safety_record().has_prevote);
    why.clear();
    CHECK(!receiver.rt->on_message(kMsgConsensusProposal, proposal_payload,
                                  net->keys[0].pub, net->clock(), &why));
    CHECK(why.find("stopped after a safety persistence failure") != std::string::npos);
    cleanup(*net);
}

void test_runtime_stops_when_commit_record_cannot_be_persisted() {
    auto net = make_net("commit_record_persist_failure");
    for (std::size_t i = 0; i < 3; ++i) CHECK(start_node(*net, i));

    int steps = 0;
    std::string proposal_payload;
    std::string certificate_payload;
    while ((net->nodes[0]->chain.height() < 1 || proposal_payload.empty() || certificate_payload.empty()) &&
           steps++ < 1000) {
        net->ms += 100;
        for (auto& node : net->nodes)
            if (node->up) node->rt->tick(net->clock());

        // Capture messages before exchange() consumes the proposer's outbox.
        for (const ConsensusWireMessage& message : net->nodes[0]->rt->outbox()) {
            if (message.type == kMsgConsensusProposal && proposal_payload.empty())
                proposal_payload = message.payload;
            if (message.type == kMsgConsensusCertificate && certificate_payload.empty())
                certificate_payload = message.payload;
        }
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t a = 0; a < 4; ++a)
                for (std::size_t b = 0; b < 4; ++b)
                    if (a != b) exchange(*net, a, b);
    }
    CHECK(net->nodes[0]->chain.height() >= 1);
    CHECK(!proposal_payload.empty());
    CHECK(!certificate_payload.empty());

    Node& receiver = *net->nodes[3];
    CHECK(start_node(*net, 3));
    std::string why;
    CHECK(receiver.rt->on_message(kMsgConsensusProposal, proposal_payload,
                                  net->keys[0].pub, net->clock(), &why));
    CHECK(receiver.rt->safety_record().has_prevote);

    // Make the safety-record destination unreplaceable after startup. The valid commit certificate
    // will reach mark_height_committed(), where durable persistence must succeed before chain mutation.
    std::error_code ec;
    fs::remove(receiver.safety_path, ec);
    CHECK(!ec);
    fs::create_directory(receiver.safety_path, ec);
    CHECK(!ec);

    why.clear();
    CHECK(receiver.rt->on_message(kMsgConsensusCertificate, certificate_payload,
                                  net->keys[0].pub, net->clock(), &why));
    CHECK(receiver.chain.height() == 0);
    CHECK(!receiver.rt->safety_record().height_committed);
    why.clear();
    CHECK(!receiver.rt->on_message(kMsgConsensusProposal, proposal_payload,
                                   net->keys[0].pub, net->clock(), &why));
    CHECK(why.find("stopped after a safety persistence failure") != std::string::npos);
    cleanup(*net);
}

void test_runtime_stops_when_committed_chain_cannot_be_persisted() {
    auto net = make_net("chain_persist_failure");
    for (std::size_t i = 0; i < 3; ++i) CHECK(start_node(*net, i));

    int steps = 0;
    std::string proposal_payload;
    std::string certificate_payload;
    while ((net->nodes[0]->chain.height() < 1 || proposal_payload.empty() || certificate_payload.empty()) &&
           steps++ < 1000) {
        net->ms += 100;
        for (auto& node : net->nodes)
            if (node->up) node->rt->tick(net->clock());

        // Capture messages before exchange() consumes the proposer's outbox.
        for (const ConsensusWireMessage& message : net->nodes[0]->rt->outbox()) {
            if (message.type == kMsgConsensusProposal && proposal_payload.empty())
                proposal_payload = message.payload;
            if (message.type == kMsgConsensusCertificate && certificate_payload.empty())
                certificate_payload = message.payload;
        }
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t a = 0; a < 4; ++a)
                for (std::size_t b = 0; b < 4; ++b)
                    if (a != b) exchange(*net, a, b);
    }
    CHECK(net->nodes[0]->chain.height() >= 1);
    CHECK(!proposal_payload.empty());
    CHECK(!certificate_payload.empty());

    Node& receiver = *net->nodes[3];
    CHECK(start_node(*net, 3));
    std::string why;
    CHECK(receiver.rt->on_message(kMsgConsensusProposal, proposal_payload,
                                  net->keys[0].pub, net->clock(), &why));
    CHECK(receiver.rt->safety_record().has_prevote);

    receiver.fail_chain_persist = true;
    why.clear();
    CHECK(receiver.rt->on_message(kMsgConsensusCertificate, certificate_payload,
                                  net->keys[0].pub, net->clock(), &why));

    // The safety marker is durable and the in-memory chain has the block, but the chain file is still old.
    CHECK(receiver.rt->safety_record().height_committed);
    CHECK(receiver.chain.height() == 1);
    CHECK(receiver.saved_height == 0);

    why.clear();
    CHECK(!receiver.rt->on_message(kMsgConsensusProposal, proposal_payload,
                                   net->keys[0].pub, net->clock(), &why));
    CHECK(why.find("stopped after a safety persistence failure") != std::string::npos);
    cleanup(*net);
}

void test_restart_recovers_after_committed_chain_persist_failure() {
    auto net = make_net("restart_chain_persist_failure");
    for (std::size_t i = 0; i < 3; ++i) CHECK(start_node(*net, i));

    int steps = 0;
    std::string proposal_payload;
    std::string certificate_payload;
    while ((net->nodes[0]->chain.height() < 1 || proposal_payload.empty() || certificate_payload.empty()) &&
           steps++ < 1000) {
        net->ms += 100;
        for (auto& node : net->nodes)
            if (node->up) node->rt->tick(net->clock());

        // Capture messages before exchange() consumes the proposer's outbox.
        for (const ConsensusWireMessage& message : net->nodes[0]->rt->outbox()) {
            if (message.type == kMsgConsensusProposal && proposal_payload.empty())
                proposal_payload = message.payload;
            if (message.type == kMsgConsensusCertificate && certificate_payload.empty())
                certificate_payload = message.payload;
        }
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t a = 0; a < 4; ++a)
                for (std::size_t b = 0; b < 4; ++b)
                    if (a != b) exchange(*net, a, b);
    }
    CHECK(net->nodes[0]->chain.height() >= 1);
    CHECK(!proposal_payload.empty());
    CHECK(!certificate_payload.empty());

    Node& receiver = *net->nodes[3];
    CHECK(start_node(*net, 3));
    std::string why;
    CHECK(receiver.rt->on_message(kMsgConsensusProposal, proposal_payload,
                                  net->keys[0].pub, net->clock(), &why));
    receiver.fail_chain_persist = true;
    CHECK(receiver.rt->on_message(kMsgConsensusCertificate, certificate_payload,
                                  net->keys[0].pub, net->clock(), &why));
    CHECK(receiver.rt->safety_record().height == 1);
    CHECK(receiver.rt->safety_record().height_committed);
    CHECK(receiver.chain.height() == 1);
    CHECK(receiver.saved_height == 0);

    // Simulate power loss: the committed safety record survived, but the old chain file did not advance.
    kill_node(*net, 3);
    CHECK(receiver.chain.height() == 0);
    CHECK(start_node(*net, 3, &why));
    CHECK(receiver.rt->safety_record().height == 1);
    CHECK(receiver.rt->safety_record().height_committed);

    // Sync restores the committed block; reconciliation must advance to the next height without
    // releasing another vote for the already committed height.
    sync_blocks(net->nodes[0]->chain, receiver.chain);
    // The peer may have advanced beyond height 1 while this validator was down. Catch-up must
    // restore the peer's current tip, not assume the network is still exactly at height 1.
    CHECK(receiver.chain.height() >= 1);
    CHECK(receiver.chain.height() == net->nodes[0]->chain.height());
    for (int i = 0; i < 5; ++i) {
        net->ms += 100;
        receiver.rt->tick(net->clock());
    }
    CHECK(receiver.chain.height() == net->nodes[0]->chain.height());
    CHECK(receiver.rt->safety_record().height >= 2);
    CHECK(!receiver.rt->safety_record().height_committed);
    cleanup(*net);
}

void test_runtime_stops_when_tip_certificate_persist_fails() {
    auto net = make_net("tip_certificate_persist_failure");
    for (std::size_t i = 0; i < 3; ++i) CHECK(start_node(*net, i));

    int steps = 0;
    while (net->nodes[0]->chain.height() < 1 && steps++ < 1000) step(*net);
    CHECK(net->nodes[0]->chain.height() >= 1);

    std::string certificate_payload;
    for (const ConsensusWireMessage& message : net->nodes[0]->rt->outbox())
        if (message.type == kMsgConsensusCertificate) certificate_payload = message.payload;
    CHECK(!certificate_payload.empty());

    // This node already has the certified tip from block sync, but has not yet persisted its tip certificate.
    Node& receiver = *net->nodes[3];
    receiver.chain = net->nodes[0]->chain;
    CHECK(start_node(*net, 3));
    CHECK(receiver.rt->safety_record().height == receiver.chain.height() + 1);
    receiver.fail_chain_persist = true;

    std::string why;
    CHECK(!receiver.rt->on_message(kMsgConsensusCertificate, certificate_payload,
                                   net->keys[0].pub, net->clock(), &why));
    CHECK(why.find("chain persistence failure") != std::string::npos);

    // Once the tip-certificate write fails, the runtime must not keep accepting consensus traffic.
    why.clear();
    CHECK(!receiver.rt->on_message(kMsgConsensusProposal, "{}", net->keys[0].pub,
                                   net->clock(), &why));
    CHECK(why.find("stopped after a safety persistence failure") != std::string::npos);
    cleanup(*net);
}

void test_runtime_stops_when_round_advance_cannot_be_persisted() {
    auto net = make_net("round_advance_persist_failure");
    CHECK(start_node(*net, 3)); // validator 3 is not the height-1, round-0 proposer

    Node& node = *net->nodes[3];
    CHECK(node.rt->safety_record().round == 0);

    // Force the next durable round update to fail after the proposal timeout.
    std::error_code ec;
    fs::remove(node.safety_path, ec);
    CHECK(!ec);
    fs::create_directory(node.safety_path, ec);
    CHECK(!ec);

    net->ms += kTimeoutMs + 100;
    node.rt->tick(net->clock());

    CHECK(node.rt->safety_record().round == 0);
    std::string why;
    CHECK(!node.rt->on_message(99, "ignored", net->keys[0].pub, net->clock(), &why));
    CHECK(why.find("stopped after a safety persistence failure") != std::string::npos);
    cleanup(*net);
}

void test_refusals() {
    auto net = make_net("refuse");
    for (std::size_t i = 0; i < 4; ++i) CHECK(start_node(*net, i));
    step(*net);
    // a genuine vote of validator 1 relayed by an outsider is refused
    const Key outsider = make_key();
    ConsensusRuntime& rt = *net->nodes[2]->rt;
    std::string vote_payload;
    for (int i = 0; i < 40 && vote_payload.empty(); ++i) {
        step(*net);
        for (const ConsensusWireMessage& m : net->nodes[1]->rt->outbox())
            if (m.type == kMsgConsensusVote) vote_payload = m.payload;
    }
    CHECK(!vote_payload.empty());
    std::string why;
    CHECK(!rt.on_message(kMsgConsensusVote, vote_payload, outsider.pub, net->clock(), &why));
    CHECK(!why.empty());
    CHECK(!rt.is_validator(outsider.pub));
    CHECK(rt.is_validator(net->keys[1].pub));
    // garbage of the right size, and garbage that is not a block
    CHECK(!rt.on_message(kMsgConsensusVote, std::string(kMaxConsensusVoteMessageBytes, '\0'), net->keys[1].pub, net->clock(), &why));
    CHECK(!rt.on_message(kMsgConsensusProposal, "{not a block", net->keys[1].pub, net->clock(), &why));
    CHECK(!rt.on_message(kMsgConsensusCertificate, std::string(800, '\x01'), net->keys[1].pub, net->clock(), &why));
    CHECK(!rt.on_message(99, "x", net->keys[1].pub, net->clock(), &why));
    // a correctly signed vote for another chain
    VoteMessage foreign;
    foreign.chain_id = "other-chain";
    foreign.genesis_commitment = net->base.genesis_commitment();
    foreign.height = rt.height(); foreign.round = 0; foreign.step = VoteStep::Prevote; foreign.is_nil = true;
    foreign.timestamp_seconds = kBaseUnix;
    foreign.validator_address = net->keys[1].address; foreign.validator_index = 1;
    CHECK(sign_vote(foreign, net->keys[1].seed));
    std::vector<std::uint8_t> bytes = vote_bytes(foreign);
    if (!bytes.empty())
        CHECK(!rt.on_message(kMsgConsensusVote, std::string(bytes.begin(), bytes.end()), net->keys[1].pub, net->clock(), &why));
    cleanup(*net);
}


void test_stopped_runtime_has_no_outbox_messages() {
    auto net = make_net("stopped_outbox");
    for (std::size_t i = 0; i < 4; ++i) CHECK(start_node(*net, i));
    net->nodes[0]->fail_chain_persist = true;

    int steps = 0;
    while (net->nodes[0]->chain.height() == 0 && steps++ < 500) step(*net);
    CHECK(net->nodes[0]->chain.height() >= 1);
    CHECK(net->nodes[0]->rt->active());
    CHECK(net->nodes[0]->rt->outbox().empty());

    // The other validators must continue to make progress despite this node stopping.
    CHECK(net->nodes[1]->chain.height() >= 1 || net->nodes[2]->chain.height() >= 1 ||
          net->nodes[3]->chain.height() >= 1);
    cleanup(*net);
}

// fix/consensus-reproposal regression: a stale offer from the current proposer must not consume
// the Propose phase. Validator 3 walks alone through the round-0 timeouts to round 1, then the
// round-1 proposer first hands it a stale round-0 block. With the fix that offer is refused and
// PROPOSE stays open, so the round's real proposal is still taken; without the fix the stale block
// is accepted, PROPOSE moves onto it, and the real proposal is then refused as out of phase. The
// phase check right after the stale offer is what fails without the fix.
void test_stale_proposal_does_not_consume_propose() {
    auto net = make_net("stale_propose");
    CHECK(start_node(*net, 3));                 // validator 3: receiver, not the round-0 proposer
    Node& R = *net->nodes[3];
    // Validator 3 is alone: height-1 round 0 has no proposal (its proposer, validator 0, is
    // absent), so the Propose/Prevote/Precommit timeouts walk it on to round 1.
    int guard = 0;
    while (R.rt->safety_record().round < 1 && guard++ < 12) { net->ms += kTimeoutMs + 100; R.rt->tick(net->clock()); }
    const std::uint32_t round = R.rt->safety_record().round;
    CHECK(round == 1);
    // A stale round-0 block and the current round block, both height 1, on a throwaway chain.
    auto height1 = [&](std::uint32_t r) {
        Chain trial = net->base;
        // Timestamp it the way the runtime does, so block_acceptable()'s max_ts() (clock + the
        // chain's future window) accepts it: too far ahead and the offer is not "acceptable".
        const std::int64_t tip_time = trial.blocks().empty() ? 0 : trial.blocks().back().timestamp;
        const std::int64_t unix_now = kBaseUnix + net->ms / 1000;
        const std::int64_t stamp = unix_now > tip_time ? unix_now : tip_time + 1;
        const ChainResult made = trial.append_block_certified({}, stamp, r, {}, nullptr, nullptr, stamp + 1000000);
        if (!made.ok) std::exit(2);
        return trial.blocks().back();
    };
    const Block stale = height1(0);
    const Block current = height1(round);
    const std::uint32_t proposer = round % 4;   // proposer_index(1, round) = (1-1+round)%4
    std::string why;
    // The stale offer arrives first: with the fix it is refused and PROPOSE stays open.
    CHECK(R.rt->on_message(kMsgConsensusProposal, block_to_json(stale), net->keys[proposer].pub, net->clock(), &why));
    CHECK(R.rt->phase() == ConsensusPhase::Propose);
    // The round's real proposal then arrives and is taken.
    CHECK(R.rt->on_message(kMsgConsensusProposal, block_to_json(current), net->keys[proposer].pub, net->clock(), &why));
    CHECK(R.rt->phase() == ConsensusPhase::Prevote);
    cleanup(*net);
}

}  // namespace

int main() {
    test_stale_proposal_does_not_consume_propose();
    test_four_validators_commit();
    test_three_of_four_with_round_change();
    test_proposal_only_from_the_proposer();
    test_refusals();
    test_runtime_stops_when_vote_cannot_be_persisted();
    test_runtime_stops_when_commit_record_cannot_be_persisted();
    test_runtime_stops_when_round_advance_cannot_be_persisted();
    test_runtime_stops_when_tip_certificate_persist_fails();
    test_runtime_stops_when_committed_chain_cannot_be_persisted();
    test_restart_recovers_after_committed_chain_persist_failure();
    test_restart_sweep();
    test_stopped_runtime_has_no_outbox_messages();
    if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
    std::cout << "consensus runtime tests: all passed (13 cases)\n";
    return 0;
}
