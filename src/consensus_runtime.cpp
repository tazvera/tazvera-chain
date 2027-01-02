// Protocol-4 consensus loop for one validator. See include/taz/consensus_runtime.hpp for the rules it keeps.
#include "taz/consensus_runtime.hpp"

#include "taz/crypto.hpp"
#include "taz/export.hpp"
#include "taz/persist.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <utility>

namespace taz {

namespace {
constexpr std::size_t kMaxBodiesPerHeight = 16;
constexpr std::size_t kMaxVotesPerHeight = 512;

bool fail(std::string* why, std::string text) {
    if (why) *why = std::move(text);
    return false;
}

std::string short_hex(const Hash32& h) { return to_hex(std::span<const std::uint8_t>(h.data(), 6)); }
}  // namespace

struct ConsensusRuntime::Impl {
    Chain& chain;
    ConsensusRuntimeConfig cfg;
    std::string chain_id;
    Hash32 genesis{};
    ValidatorSetManifest set;
    Address local_address{};
    std::uint32_t local_index{0};
    std::unique_ptr<DurableSafetyStore> store;
    std::unique_ptr<ConsensusStateMachine> machine;
    std::unique_ptr<ConsensusGossipCache> cache;
    ConsensusClock clock{};

    bool aligned{false};                                  // the state machine stands at chain height + 1
    std::map<ConsensusRuntime::VoteKey, VoteMessage> votes;   // every vote of the current height we know, our own included
    std::map<Hash32, Block> bodies;                       // block bodies offered for the current height
    std::map<std::uint32_t, Hash32> direct;               // validator index -> newest body that validator itself sent us
    std::optional<CommitCertificate> pending_commit;      // a certificate for the current height, waiting for its body
    std::optional<CommitCertificate> last_cert;           // the certificate of the chain tip, when we have it
    std::tuple<std::uint64_t, std::uint32_t, int> timer_key{0, 0, -1};
    std::int64_t timer_deadline_ms{0};
    bool stopped{false};                                  // persist failed: this node must not go on

    Impl(Chain& c, ConsensusRuntimeConfig config) : chain(c), cfg(std::move(config)) {}

    void log(const std::string& line) const { if (cfg.log) cfg.log(line); }

    // ---- setup ----
    bool init(std::string* why) {
        const ValidatorSetManifest* chain_set = chain.validator_set();
        if (!chain.protocol4() || chain_set == nullptr) return fail(why, "the chain is not a protocol-4 chain (it has no validator set)");
        set = *chain_set;
        chain_id = std::string(CHAIN_ID);
        genesis = chain.genesis_commitment();
        local_address = address_from_pubkey(cfg.public_key);
        bool found = false;
        for (std::size_t i = 0; i < set.validators.size(); ++i)
            if (set.validators[i].public_key == cfg.public_key) { local_index = static_cast<std::uint32_t>(i); found = true; }
        if (!found) return fail(why, "this node's key is not one of the chain's validators");
        PubKey derived{};
        if (!public_from_private(cfg.key, derived) || derived != cfg.public_key)
            return fail(why, "the validator key is inconsistent: the public key does not belong to the private seed");
        store = std::make_unique<DurableSafetyStore>(cfg.safety_path, chain_id, genesis, local_address, local_index, set);
        cache = std::make_unique<ConsensusGossipCache>(chain_id, genesis, set);
        if (!store->load(why)) return false;
        if (store->record().height == 0 && !store->advance_to(chain.height() + 1, 0, why)) return false;
        return true;
    }

    // ---- helpers ----
    bool is_validator(const PubKey& key) const {
        for (const auto& v : set.validators) if (v.public_key == key) return true;
        return false;
    }
    std::int64_t max_ts() const { return clock.unix_seconds + chain.max_future_seconds(); }

    bool block_acceptable(const Block& block) const {
        if (block.height != chain.height() + 1) return false;
        Chain trial = chain;
        return trial.accept_block(block, max_ts()).ok;
    }

    bool tip_cert_known() const {
        return last_cert && !chain.blocks().empty() && last_cert->height == chain.height() &&
               last_cert->block_hash == chain.blocks().back().hash();
    }

    void reset_height_state() {
        votes.clear();
        bodies.clear();
        direct.clear();
        pending_commit.reset();
        timer_key = {0, 0, -1};
    }

    void rebuild_machine() {
        machine = std::make_unique<ConsensusStateMachine>(chain_id, genesis, set, local_index);
        std::string why;
        if (!machine->restore(store->record(), &why)) {
            log("consensus: cannot restore the state machine from the safety record: " + why);
            stopped = true;
            aligned = false;
            return;
        }
        std::string cache_why;
        if (!cache->restore_safety_record(store->record(), &cache_why)) {
            log("consensus: cannot restore the gossip cache: " + cache_why);
            stopped = true;
            aligned = false;
            return;
        }
        aligned = true;
        const ConsensusSafetyRecord& rec = store->record();
        // Our own released votes are part of what we tell peers and of what the state machine already holds.
        if (rec.has_prevote) remember_vote(rec.prevote);
        if (rec.has_precommit) remember_vote(rec.precommit);
    }

    void remember_vote(const VoteMessage& vote) {
        const ConsensusRuntime::VoteKey key{vote.round, static_cast<std::uint8_t>(vote.step), vote.validator_index};
        if (votes.size() < kMaxVotesPerHeight || votes.count(key)) votes[key] = vote;
        GossipDisposition disposition{};
        std::string ignored;
        (void)cache->accept_vote(vote, cfg.public_key, disposition, &ignored);
    }

    void rebuild_machine_if_ready() {
        const ConsensusSafetyRecord& rec = store->record();
        if (chain.height() + 1 == rec.height) { reset_height_state(); rebuild_machine(); }
    }

    // ---- alignment of the safety record with the chain ----
    // Returns true when it changed something (the caller loops).
    bool reconcile() {
        if (stopped) return false;
        const ConsensusSafetyRecord& rec = store->record();
        if (chain.height() < rec.height) {
            // The block of the recorded height is not in the chain yet. Normal: consensus is deciding it now (or, after
            // a restart in the middle of a commit, sync is bringing it).
            if (!aligned) rebuild_machine_if_ready();
            return false;
        }
        // The block at rec.height is in the chain, so that height is decided.
        const std::uint64_t h = rec.height;
        if (!rec.height_committed) {
            CommitCertificate cert;
            if (h < chain.height()) {
                // The certificate of block h is inside block h+1.
                const Block& child = chain.blocks()[static_cast<std::size_t>(h + 1)];
                if (!decode_commit_certificate(child.last_commit_certificate, cert, nullptr)) {
                    log("consensus: the certificate inside block " + std::to_string(h + 1) + " cannot be read");
                    stopped = true;
                    return false;
                }
            } else if (tip_cert_known()) {
                cert = *last_cert;
            } else {
                aligned = false;     // the tip is in the chain but nothing proves it final yet: wait for a peer's certificate
                return false;
            }
            std::string why;
            if (cert.round > rec.round && !store->advance_to(h, cert.round, &why)) {
                log("consensus: cannot move the safety record to the certificate's round: " + why);
                stopped = true;
                return false;
            }
            if (!store->mark_height_committed(cert.votes, &why)) {
                log("consensus: the safety record refused the commit of height " + std::to_string(h) + ": " + why);
                stopped = true;
                return false;
            }
            if (h == chain.height()) {
                const ChainResult fin = chain.finalize_tip(cert);
                if (fin.ok) last_cert = cert;
            }
            return true;
        }
        std::string why;
        if (!store->advance_to(h + 1, 0, &why)) {
            log("consensus: cannot move to height " + std::to_string(h + 1) + ": " + why);
            stopped = true;
            return false;
        }
        reset_height_state();
        rebuild_machine();
        log("consensus: height " + std::to_string(h + 1) + " round 0 started");
        return true;
    }

    // ---- timers ----
    std::int64_t phase_timeout(std::uint32_t round) const {
        return cfg.timeout_base_ms * (std::int64_t{1} << std::min<std::uint32_t>(round, 6));
    }
    bool timer_expired(const ConsensusStateSnapshot& st) {
        const std::tuple<std::uint64_t, std::uint32_t, int> key{st.height, st.round, static_cast<int>(st.phase)};
        if (key != timer_key) {
            timer_key = key;
            timer_deadline_ms = clock.monotonic_ms + phase_timeout(st.round);
            return false;
        }
        return clock.monotonic_ms >= timer_deadline_ms;
    }

    // ---- votes ----
    bool cast_vote(VoteStep step, bool nil, const Hash32& block) {
        const ConsensusStateSnapshot& st = machine->state();
        VoteMessage vote;
        vote.chain_id = chain_id;
        vote.genesis_commitment = genesis;
        vote.height = st.height;
        vote.round = st.round;
        vote.step = step;
        vote.is_nil = nil;
        vote.block_hash = nil ? Hash32{} : block;
        vote.timestamp_seconds = clock.unix_seconds;
        vote.timestamp_nanos = 0;
        vote.validator_address = local_address;
        vote.validator_index = local_index;
        if (!sign_vote(vote, cfg.key)) { log("consensus: cannot sign a vote"); stopped = true; return false; }
        std::string why;
        // The vote is released only after the durable record has it.
        if (!store->persist_vote(vote, &why)) {
            log("consensus: the safety record refused our vote: " + why);
            stopped = true;
            return false;
        }
        if (!machine->observe_vote(vote, &why)) {
            log("consensus: the state machine refused our own vote: " + why);
            return false;
        }
        remember_vote(vote);
        log(std::string("consensus: ") + (step == VoteStep::Prevote ? "prevote " : "precommit ") +
            (nil ? std::string("nil") : short_hex(block)) + " height=" + std::to_string(vote.height) + " round=" + std::to_string(vote.round));
        return true;
    }

    // The votes of one round and step for one target (or nil), in validator order.
    std::vector<VoteMessage> votes_for(std::uint32_t round, VoteStep step, bool nil, const Hash32& block) const {
        std::vector<VoteMessage> out;
        for (std::uint32_t i = 0; i < kProtocol4ValidatorCount; ++i) {
            const auto it = votes.find(ConsensusRuntime::VoteKey{round, static_cast<std::uint8_t>(step), i});
            if (it == votes.end()) continue;
            if (it->second.is_nil != nil) continue;
            if (!nil && it->second.block_hash != block) continue;
            out.push_back(it->second);
        }
        return out;
    }

    void feed_round_votes() {
        const std::uint32_t round = machine->state().round;
        std::vector<VoteMessage> mine;
        for (const auto& [key, vote] : votes)
            if (std::get<0>(key) == round && vote.height == machine->state().height) mine.push_back(vote);
        for (const VoteMessage& v : mine) {
            std::string why;
            (void)machine->observe_vote(v, &why);   // a vote that is already in, or that conflicts, changes nothing
        }
    }

    // ---- proposals ----
    bool try_propose() {
        const ConsensusStateSnapshot& st = machine->state();
        const std::uint64_t h = st.height;
        if (h >= 2 && !tip_cert_known()) return false;     // the parent's certificate is needed inside the block
        Block block;
        std::optional<std::uint32_t> valid_round;
        const auto valid = st.has_valid_block ? bodies.find(st.valid_block) : bodies.end();
        if (valid != bodies.end()) {
            block = valid->second;                           // the block most of the network already prevoted: propose it again
            valid_round = st.valid_round;
        } else {
            std::vector<std::uint8_t> cert_bytes;
            if (h >= 2 && !encode_commit_certificate(*last_cert, cert_bytes, nullptr)) return false;
            const std::int64_t tip_time = chain.blocks().back().timestamp;
            const std::int64_t stamp = clock.unix_seconds > tip_time ? clock.unix_seconds : tip_time + 1;
            Chain trial = chain;
            const ChainResult made = trial.append_block_certified({}, stamp, st.round, cert_bytes, nullptr, nullptr, max_ts());
            if (!made.ok) { log("consensus: cannot build a block: " + made.error); return false; }
            block = trial.blocks().back();
        }
        const Hash32 hash = block.hash();
        bodies[hash] = block;
        direct[local_index] = hash;
        std::string why;
        if (!machine->accept_proposal(h, st.round, local_index, ConsensusRuntime::proposer_index(h, st.round), hash, true, valid_round, &why)) {
            log("consensus: our own proposal was refused: " + why);
            return false;
        }
        log("consensus: proposed " + short_hex(hash) + " height=" + std::to_string(h) + " round=" + std::to_string(st.round));
        return true;
    }

    bool try_accept_proposal() {
        const ConsensusStateSnapshot& st = machine->state();
        const std::uint32_t proposer = ConsensusRuntime::proposer_index(st.height, st.round);
        const auto d = direct.find(proposer);
        if (d == direct.end()) return false;
        const auto b = bodies.find(d->second);
        if (b == bodies.end()) return false;
        const Hash32 hash = b->first;
        const bool acceptable = block_acceptable(b->second);
        // An acceptable block that is neither for the current round nor this node's own valid or
        // locked block is a stale offer: the sender forwarded an older block (it relays what it has
        // seen), seen before this round's real proposal arrives. Taking it would leave PROPOSE on a
        // block the proposer may never re-offer while the proposer moves on to its own current block,
        // so the prevotes split and no polka forms - the height stalls. Leave PROPOSE open instead:
        // this round's actual proposal can still be taken when it arrives, or the phase times out to
        // NIL exactly as it does for a dead proposer. A node still follows its own valid or locked
        // block across rounds - that is the lock and re-convergence rule, unchanged.
        const bool current_round = (b->second.consensus_round == st.round);
        const bool own_block = (st.has_valid_block && st.valid_block == hash) ||
                               (st.has_locked_block && st.locked_block == hash);
        if (acceptable && !current_round && !own_block) return false;
        const bool valid = acceptable && b->second.consensus_round <= st.round;
        std::optional<std::uint32_t> valid_round;
        if (st.has_valid_block && st.valid_block == hash && st.valid_round < st.round) valid_round = st.valid_round;
        std::string why;
        if (!machine->accept_proposal(st.height, st.round, proposer, proposer, hash, valid, valid_round, &why)) {
            log("consensus: proposal refused: " + why);
            return false;
        }
        log("consensus: proposal " + short_hex(hash) + (valid ? "" : " (invalid)") + " from validator " + std::to_string(proposer) +
            " height=" + std::to_string(st.height) + " round=" + std::to_string(st.round));
        return true;
    }

    // ---- commit ----
    bool assemble_commit() {
        const ConsensusStateSnapshot& st = machine->state();
        CommitCertificate cert;
        cert.height = st.height;
        cert.round = st.commit_round;
        cert.block_hash = st.committed_block;
        cert.votes = votes_for(st.commit_round, VoteStep::Precommit, false, st.committed_block);
        if (cert.votes.size() < kCommitCertificateQuorum) return false;
        std::string why;
        if (!validate_commit_certificate(cert, chain_id, genesis, set, &why)) {
            log("consensus: assembled certificate is invalid: " + why);
            return false;
        }
        pending_commit = cert;
        return true;
    }

    bool apply_commit() {
        if (!pending_commit) return false;
        const CommitCertificate cert = *pending_commit;
        const auto b = bodies.find(cert.block_hash);
        if (b == bodies.end()) return false;                 // the certificate is here, the block is not: wait for it
        const Block body = b->second;
        if (cert.height != chain.height() + 1 || body.height != cert.height || body.hash() != cert.block_hash) {
            pending_commit.reset();
            return false;
        }
        if (!block_acceptable(body)) {
            log("consensus: a certified block is not acceptable on this chain; refusing to apply it");
            pending_commit.reset();
            return false;
        }
        std::string why;
        if (!store->record().height_committed) {
            if (cert.round > store->record().round && !store->advance_to(cert.height, cert.round, &why)) {
                log("consensus: cannot move to the certificate's round: " + why);
                stopped = true;
                return false;
            }
            // Durable first: a crash after this line and before the chain is written can only lose work; it cannot let
            // this node vote again at this height.
            if (!store->mark_height_committed(cert.votes, &why)) {
                log("consensus: the safety record refused the commit: " + why);
                stopped = true;
                return false;
            }
        }
        const ChainResult added = chain.accept_block(body, max_ts());
        if (!added.ok) {
            log("consensus: chain refused the committed block: " + added.error);
            stopped = true;
            return false;
        }
        const ChainResult fin = chain.finalize_tip(cert);
        if (!fin.ok) log("consensus: finalize_tip: " + fin.error);
        last_cert = cert;
        pending_commit.reset();
        if (cfg.persist_chain) {
            std::string perr;
            if (!cfg.persist_chain(&perr)) {
                log("consensus: cannot write the chain: " + perr);
                stopped = true;
                return false;
            }
        }
        log("consensus: committed height=" + std::to_string(cert.height) + " round=" + std::to_string(cert.round) +
            " block=" + short_hex(cert.block_hash) + " finalized=" + std::to_string(chain.finalized_height()));
        return true;
    }

    // ---- one step of the loop ----
    bool step() {
        if (stopped) return false;
        if (reconcile()) return true;
        if (!aligned) return false;
        if (chain.height() + 1 != store->record().height) { aligned = false; return false; }
        const ConsensusStateSnapshot st = machine->state();     // a copy: the machine changes below
        const ConsensusSafetyRecord& rec = store->record();

        if (pending_commit && apply_commit()) return true;

        if (st.round > rec.round) {
            std::string why;
            if (!store->advance_to(st.height, st.round, &why)) {
                log("consensus: cannot advance the safety record to round " + std::to_string(st.round) + ": " + why);
                stopped = true;
                return false;
            }
            std::string cache_why;
            (void)cache->restore_safety_record(store->record(), &cache_why);
            feed_round_votes();
            log("consensus: round " + std::to_string(st.round) + " started at height " + std::to_string(st.height));
            return true;
        }

        const bool expired = timer_expired(st);
        std::string why;
        switch (st.phase) {
        case ConsensusPhase::Propose: {
            const std::uint32_t proposer = ConsensusRuntime::proposer_index(st.height, st.round);
            if (proposer == local_index) {
                if (try_propose()) return true;
            } else if (try_accept_proposal()) {
                return true;
            }
            if (expired) { (void)machine->on_timeout(&why); log("consensus: propose timeout, round " + std::to_string(st.round)); return true; }
            return false;
        }
        case ConsensusPhase::Prevote: {
            if (!rec.has_prevote) {
                if (st.has_proposal && machine->may_prevote(st.proposal_block)) return cast_vote(VoteStep::Prevote, false, st.proposal_block);
                if (st.has_locked_block && machine->may_prevote(st.locked_block)) return cast_vote(VoteStep::Prevote, false, st.locked_block);
                if (machine->may_prevote_nil()) return cast_vote(VoteStep::Prevote, true, Hash32{});
                return false;
            }
            if (expired) { (void)machine->on_timeout(&why); log("consensus: prevote timeout, round " + std::to_string(st.round)); return true; }
            return false;
        }
        case ConsensusPhase::Precommit: {
            const bool polka = st.has_locked_block && st.locked_round == st.round && !st.precommit_nil;
            if (polka && !(rec.has_locked_block && rec.locked_block == st.locked_block && rec.locked_round == st.round)) {
                const std::vector<VoteMessage> proof = votes_for(st.round, VoteStep::Prevote, false, st.locked_block);
                if (!store->persist_prevote_proof(proof, &why)) {
                    log("consensus: the safety record refused the prevote proof: " + why);
                    stopped = true;
                    return false;
                }
                return true;
            }
            if (!rec.has_precommit) {
                if (polka && machine->may_precommit(st.locked_block)) return cast_vote(VoteStep::Precommit, false, st.locked_block);
                if (st.precommit_nil) return cast_vote(VoteStep::Precommit, true, Hash32{});
                return false;
            }
            if (expired) { (void)machine->on_timeout(&why); log("consensus: precommit timeout, next round"); return true; }
            return false;
        }
        case ConsensusPhase::Commit:
            if (!pending_commit && !assemble_commit()) return false;
            return apply_commit();
        }
        return false;
    }

    void drive() {
        for (int i = 0; i < 256; ++i)
            if (!step()) break;
    }

    // ---- messages ----
    bool on_vote(const std::string& payload, const PubKey& peer, std::string* why) {
        std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
        VoteMessage vote;
        if (!decode_vote(bytes, vote, why)) return false;
        const ConsensusSafetyRecord& rec = store->record();
        // Old or future heights, and rounds below ours, are not errors: peers re-send what they have.
        if (vote.height != rec.height) return true;
        if (rec.height_committed || vote.round < rec.round) return true;
        GossipDisposition disposition{};
        if (!cache->accept_vote(vote, peer, disposition, why)) return false;
        if (disposition == GossipDisposition::Duplicate) return true;
        if (votes.size() >= kMaxVotesPerHeight) return fail(why, "too many votes for one height");
        const ConsensusRuntime::VoteKey key{vote.round, static_cast<std::uint8_t>(vote.step), vote.validator_index};
        votes[key] = vote;
        if (aligned && vote.round == machine->state().round) {
            std::string ignored;
            if (!machine->observe_vote(vote, &ignored)) log("consensus: vote not used: " + ignored);
        }
        log("consensus: received " + std::string(vote.step == VoteStep::Prevote ? "prevote" : "precommit") + " from validator " +
            std::to_string(vote.validator_index) + " height=" + std::to_string(vote.height) + " round=" + std::to_string(vote.round));
        return true;
    }

    bool on_certificate(const std::string& payload, const PubKey& peer, std::string* why) {
        std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
        CommitCertificate cert;
        if (!decode_commit_certificate(bytes, cert, why)) return false;
        if (!validate_commit_certificate(cert, chain_id, genesis, set, why)) return false;
        const ConsensusSafetyRecord& rec = store->record();
        if (cert.height + 1 == rec.height || (cert.height == chain.height() && chain.height() >= 1)) {
            // The certificate of the chain tip: it makes the tip final. It is checked against the exact tip block.
            if (cert.height != chain.height() || chain.blocks().empty() || cert.block_hash != chain.blocks().back().hash()) return true;
            if (tip_cert_known()) return true;
            const ChainResult fin = chain.finalize_tip(cert);
            if (!fin.ok) return fail(why, "certificate for the tip refused: " + fin.error);
            last_cert = cert;
            if (cfg.persist_chain) {
                std::string e;
                if (!cfg.persist_chain(&e)) {
                    log("consensus: cannot persist the chain after receiving its tip certificate: " + e);
                    stopped = true;
                    return fail(why, "consensus stopped after chain persistence failure");
                }
            }
            log("consensus: received certificate for the tip, height=" + std::to_string(cert.height) + " finalized=" + std::to_string(chain.finalized_height()));
            return true;
        }
        if (cert.height != rec.height) return true;           // older or newer: block sync's business
        if (rec.height_committed && chain.height() >= rec.height) return true;
        GossipDisposition disposition{};
        if (!cache->accept_certificate(cert, peer, disposition, why)) return false;
        if (disposition == GossipDisposition::Duplicate && pending_commit) return true;
        pending_commit = cert;
        log("consensus: received certificate height=" + std::to_string(cert.height) + " round=" + std::to_string(cert.round) +
            " block=" + short_hex(cert.block_hash));
        return true;
    }

    bool on_proposal(const std::string& payload, const PubKey& peer, std::string* why) {
        if (payload.size() > kMaxConsensusProposalBytes) return fail(why, "proposal is larger than the limit");
        Block block;
        if (!parse_block_text(payload, block, why)) return false;
        if (block.height != store->record().height) return true;   // not for this height
        std::uint32_t sender = 0;
        for (std::uint32_t i = 0; i < set.validators.size(); ++i) if (set.validators[i].public_key == peer) sender = i;
        const Hash32 hash = block.hash();
        if (!bodies.count(hash)) {
            if (bodies.size() >= kMaxBodiesPerHeight) return fail(why, "too many block bodies for one height");
            bodies[hash] = block;
        }
        // The block the sender itself offers; its newest (highest round) one counts as its proposal.
        const auto existing = direct.find(sender);
        if (existing == direct.end() || bodies.at(existing->second).consensus_round < block.consensus_round) direct[sender] = hash;
        log("consensus: received block " + short_hex(hash) + " from validator " + std::to_string(sender) + " height=" + std::to_string(block.height));
        return true;
    }
};

ConsensusRuntime::ConsensusRuntime(Chain& chain, ConsensusRuntimeConfig config)
    : impl_(std::make_unique<Impl>(chain, std::move(config))) {}
ConsensusRuntime::~ConsensusRuntime() = default;

bool ConsensusRuntime::start(const ConsensusClock& clock, std::string* why) {
    started_ = false;
    impl_->clock = clock;
    if (!impl_->init(why)) return false;
    local_index_ = impl_->local_index;
    started_ = true;
    for (int i = 0; i < 4096 && impl_->reconcile(); ++i) {}
    impl_->rebuild_machine_if_ready();
    const ConsensusSafetyRecord& rec = impl_->store->record();
    impl_->log("consensus: started as validator " + std::to_string(local_index_) + " at height=" + std::to_string(rec.height) +
               " round=" + std::to_string(rec.round) + (rec.has_prevote ? " (prevote recorded)" : "") + (rec.has_precommit ? " (precommit recorded)" : "") +
               " chain_height=" + std::to_string(impl_->chain.height()));
    impl_->drive();
    return true;
}

void ConsensusRuntime::tick(const ConsensusClock& clock) {
    if (!started_) return;
    impl_->clock = clock;
    impl_->drive();
}

bool ConsensusRuntime::on_message(std::uint8_t type, const std::string& payload, const PubKey& peer, const ConsensusClock& clock,
                                  std::string* why) {
    if (!started_) return fail(why, "consensus is not running");
    if (impl_->stopped) return fail(why, "consensus is stopped after a safety persistence failure");
    impl_->clock = clock;
    if (!impl_->is_validator(peer)) return fail(why, "the peer is not one of the chain's validators");
    bool ok = false;
    switch (type) {
    case kMsgConsensusVote: ok = impl_->on_vote(payload, peer, why); break;
    case kMsgConsensusCertificate: ok = impl_->on_certificate(payload, peer, why); break;
    case kMsgConsensusProposal: ok = impl_->on_proposal(payload, peer, why); break;
    default: return fail(why, "not a consensus message type");
    }
    if (ok) impl_->drive();
    return ok;
}

std::vector<ConsensusWireMessage> ConsensusRuntime::outbox() const {
    std::vector<ConsensusWireMessage> out;
    if (!started_ || impl_->stopped) return out;
    const Impl& d = *impl_;
    // The block the current proposer offered first, then the rest.
    std::vector<Hash32> order;
    if (d.aligned) {
        const auto first = d.direct.find(proposer_index(d.machine->state().height, d.machine->state().round));
        if (first != d.direct.end()) order.push_back(first->second);
    }
    for (const auto& [hash, block] : d.bodies) { (void)block; if (std::find(order.begin(), order.end(), hash) == order.end()) order.push_back(hash); }
    for (const Hash32& hash : order) {
        const auto it = d.bodies.find(hash);
        if (it == d.bodies.end()) continue;
        std::string text = block_to_json(it->second);
        if (text.size() > kMaxConsensusProposalBytes) continue;
        out.push_back({kMsgConsensusProposal, std::move(text)});
    }
    for (const auto& [key, vote] : d.votes) {
        (void)key;
        std::vector<std::uint8_t> bytes;
        if (encode_vote(vote, bytes, nullptr)) out.push_back({kMsgConsensusVote, std::string(bytes.begin(), bytes.end())});
    }
    auto push_cert = [&](const CommitCertificate& cert) {
        std::vector<std::uint8_t> bytes;
        if (encode_commit_certificate(cert, bytes, nullptr)) out.push_back({kMsgConsensusCertificate, std::string(bytes.begin(), bytes.end())});
    };
    if (d.pending_commit) push_cert(*d.pending_commit);
    if (d.last_cert) push_cert(*d.last_cert);
    return out;
}

bool ConsensusRuntime::is_validator(const PubKey& key) const { return impl_->is_validator(key); }
std::uint64_t ConsensusRuntime::height() const { return started_ ? impl_->store->record().height : 0; }
std::uint32_t ConsensusRuntime::round() const { return started_ ? impl_->store->record().round : 0; }
ConsensusPhase ConsensusRuntime::phase() const {
    return started_ && impl_->aligned ? impl_->machine->state().phase : ConsensusPhase::Propose;
}
const ConsensusSafetyRecord& ConsensusRuntime::safety_record() const {
    static const ConsensusSafetyRecord empty{};
    return started_ ? impl_->store->record() : empty;
}
std::uint32_t ConsensusRuntime::proposer_index(std::uint64_t height, std::uint32_t round) noexcept {
    return static_cast<std::uint32_t>((height - 1 + round) % kProtocol4ValidatorCount);
}

}  // namespace taz
