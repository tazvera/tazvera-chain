#pragma once

// Protocol-4 consensus loop, without sockets.
//
// This class drives ConsensusStateMachine, DurableSafetyStore, ConsensusGossipCache and a Chain for ONE validator.
// It has no network, thread or clock of its own: the caller hands it messages (on_message) and the time (tick) and
// collects what to send (outbox). That keeps every rule testable in-process, and taznode only has to move bytes.
//
// What it does, in order of importance:
//  - A vote is never released before DurableSafetyStore::persist_vote() has succeeded, and a vote already in the
//    record is re-sent as it is, never signed again. After a restart the node resumes at the recorded height and round
//    and never goes back to an older one.
//  - A block is committed only with a valid commit certificate (>2/3 precommits) and the block body whose hash it names.
//    The safety record is marked committed BEFORE the chain changes, so a crash in between can only lose work, never
//    vote twice for a height.
//  - Messages are accepted only from a validator that proved its key on the connection (the caller passes that key).
//    A vote may be relayed by another validator; a proposal counts as the proposal only when the proposer itself sent it
//    (proposals are not signed yet; see OPEN-DECISIONS.md).

#include "taz/chain.hpp"
#include "taz/consensus_certificate.hpp"
#include "taz/consensus_gossip.hpp"
#include "taz/consensus_safety.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace taz {

struct ConsensusWireMessage {
    std::uint8_t type{0};     // kMsgConsensusProposal, kMsgConsensusVote or kMsgConsensusCertificate
    std::string payload;
};

struct ConsensusClock {
    std::int64_t monotonic_ms{0};   // for timeouts; only differences matter
    std::int64_t unix_seconds{0};   // for block and vote timestamps
};

struct ConsensusRuntimeConfig {
    std::string safety_path;                       // the durable anti-double-sign record
    PrivKey key{};                                 // this validator's signing seed (from --identity / --key-file only)
    PubKey public_key{};
    std::int64_t timeout_base_ms{3000};            // phase timeout = base * 2^round (round capped at 6)
    std::function<bool(std::string*)> persist_chain;   // called after the chain changed; false stops consensus
    std::function<void(const std::string&)> log;       // one line per decision
};

class ConsensusRuntime {
public:
    ConsensusRuntime(Chain& chain, ConsensusRuntimeConfig config);
    ~ConsensusRuntime();
    ConsensusRuntime(const ConsensusRuntime&) = delete;
    ConsensusRuntime& operator=(const ConsensusRuntime&) = delete;

    // Loads the safety record, aligns it with the chain and resumes. False when this key is not in the chain's validator
    // set, the chain is not protocol 4, or the record is corrupt or belongs to another chain.
    bool start(const ConsensusClock& clock, std::string* why = nullptr);
    void tick(const ConsensusClock& clock);
    // Returns false when the peer misbehaved (bad encoding, not a validator, wrong chain, conflicting data). A message
    // that is merely old or already known returns true.
    bool on_message(std::uint8_t type, const std::string& payload, const PubKey& authenticated_peer,
                    const ConsensusClock& clock, std::string* why = nullptr);
    // What to tell a peer that just connected: the block bodies and votes of the current height, and the newest
    // certificate. Bounded, and the same for every peer, so a restarted peer is brought up to date.
    std::vector<ConsensusWireMessage> outbox() const;

    bool is_validator(const PubKey& key) const;
    bool active() const noexcept { return started_; }
    std::uint64_t height() const;
    std::uint32_t round() const;
    ConsensusPhase phase() const;
    const ConsensusSafetyRecord& safety_record() const;
    std::uint32_t local_index() const noexcept { return local_index_; }
    // Deterministic rotation over the address-sorted set: (height - 1 + round) mod 4.
    static std::uint32_t proposer_index(std::uint64_t height, std::uint32_t round) noexcept;

private:
    using VoteKey = std::tuple<std::uint32_t, std::uint8_t, std::uint32_t>;   // round, step, validator index
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool started_{false};
    std::uint32_t local_index_{0};
};

}  // namespace taz
