#pragma once

#include "taz/consensus_validator_set.hpp"
#include "taz/consensus_vote.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace taz {

// Local anti-double-sign state for one validator. The two vote steps are stored independently:
// PREVOTE followed by PRECOMMIT at the same height/round is valid.
struct ConsensusSafetyRecord {
    std::string chain_id;
    Hash32 genesis_commitment{};
    std::uint64_t height{0};
    std::uint32_t round{0};
    bool has_prevote{false};
    VoteMessage prevote{};
    bool has_precommit{false};
    VoteMessage precommit{};
    bool has_locked_block{false};
    Hash32 locked_block{};
    std::uint32_t locked_round{0};
    bool has_valid_block{false};
    Hash32 valid_block{};
    std::uint32_t valid_round{0};
    bool height_committed{false};
    Hash32 committed_block{};
    std::uint32_t commit_round{0};
    std::uint64_t sequence{0};
};

// A single-validator durable signing guard. Every successful persist_vote() has completed the
// platform's durable file flush before returning true. Callers must not release the vote before
// this method succeeds. Corrupt, truncated, wrong-chain, or wrong-validator records fail closed.
class DurableSafetyStore {
public:
    ~DurableSafetyStore();
    DurableSafetyStore(const DurableSafetyStore&) = delete;
    DurableSafetyStore& operator=(const DurableSafetyStore&) = delete;
    // post_write_fault is an optional deterministic fault-injection seam; returning false makes
    // the store unusable until reload, even if the just-written record is already on disk.
    DurableSafetyStore(std::string path,
                       std::string chain_id,
                       Hash32 genesis_commitment,
                       Address local_validator,
                       std::uint32_t local_validator_index,
                       ValidatorSetManifest validator_set,
                       std::function<bool()> post_write_fault = {});

    bool load(std::string* why = nullptr);
    // Persist a strictly forward consensus position before proposal/vote decisions are released.
    bool advance_to(std::uint64_t height, std::uint32_t round, std::string* why = nullptr);
    // Prior-round proof must be independently supported by all three non-local validators.
    bool persist_valid_round_proof(std::span<const VoteMessage> proof, std::string* why = nullptr);
    bool persist_vote(const VoteMessage& vote, std::string* why = nullptr);

    // A lock/valid update requires a verified >2/3 PREVOTE proof (3 of the fixed 4 validators).
    // Unlocking a different locked block is permitted only when valid_round >= locked_round.
    bool persist_prevote_proof(std::span<const VoteMessage> current_round_proof,
                               std::string* why = nullptr);
    bool mark_height_committed(std::span<const VoteMessage> commit_proof,
                               std::string* why = nullptr);

    const ConsensusSafetyRecord& record() const noexcept { return record_; }
    bool loaded() const noexcept { return loaded_; }

private:
    struct LockHandle;
    std::unique_ptr<LockHandle> lock_;
    std::string path_;
    std::string chain_id_;
    Hash32 genesis_commitment_{};
    Address local_validator_{};
    std::uint32_t local_validator_index_{0};
    ValidatorSetManifest validator_set_;
    std::function<bool()> post_write_fault_;
    ConsensusSafetyRecord record_{};
    bool loaded_{false};
};


enum class ConsensusPhase : std::uint8_t { Propose, Prevote, Precommit, Commit };

struct ConsensusStateSnapshot {
    std::uint64_t height{0};
    std::uint32_t round{0};
    ConsensusPhase phase{ConsensusPhase::Propose};
    bool has_proposal{false};
    Hash32 proposal_block{};
    bool proposal_valid{false};
    bool precommit_nil{true};
    bool precommit_decided{false};
    bool has_committed_block{false};
    Hash32 committed_block{};
    std::uint32_t commit_round{0};
    bool has_locked_block{false};
    Hash32 locked_block{};
    std::uint32_t locked_round{0};
    bool has_valid_block{false};
    Hash32 valid_block{};
    std::uint32_t valid_round{0};
};

// Offline protocol-4 transition engine. Proposal/block validity is supplied by the caller;
// proposer identity is checked against the deterministic Slice-4 result supplied by the caller.
// It never accesses peers, clocks, block acceptance, or protocol-3 state.
class ConsensusStateMachine {
public:
    ConsensusStateMachine(std::string chain_id,
                          Hash32 genesis_commitment,
                          ValidatorSetManifest validator_set,
                          std::uint32_t local_validator_index);

    bool restore(const ConsensusSafetyRecord& record, std::string* why = nullptr);
    bool start_height(std::uint64_t height, std::string* why = nullptr);
    bool accept_proposal(std::uint64_t height,
                         std::uint32_t round,
                         std::uint32_t proposer_index,
                         std::uint32_t expected_proposer_index,
                         const Hash32& block_hash,
                         bool block_valid,
                         std::optional<std::uint32_t> valid_round = std::nullopt,
                         std::string* why = nullptr);
    bool observe_vote(const VoteMessage& vote, std::string* why = nullptr);
    bool on_timeout(std::string* why = nullptr);

    const ConsensusStateSnapshot& state() const noexcept { return state_; }
    bool may_prevote(const Hash32& block_hash) const noexcept;
    bool may_prevote_nil() const noexcept;
    bool may_precommit(const Hash32& block_hash) const noexcept;

private:
    using VoteSlots = std::array<std::optional<VoteMessage>, kProtocol4ValidatorCount>;
    bool has_prevote_quorum(std::uint32_t round, const Hash32& block_hash) const;
    void evaluate_current_round_votes();
    void enter_round(std::uint32_t round);

    std::string chain_id_;
    Hash32 genesis_commitment_{};
    ValidatorSetManifest validator_set_;
    std::uint32_t local_validator_index_{0};
    std::vector<PubKey> validator_keys_;
    ConsensusStateSnapshot state_{};
    std::map<std::uint32_t, VoteSlots> prevotes_;
    std::map<std::uint32_t, VoteSlots> precommits_;
    std::optional<std::uint32_t> proposal_valid_round_;
};

} // namespace taz
