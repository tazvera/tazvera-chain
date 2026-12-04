# Consensus and Finality Design

**Status:** proposal for owner decisions; design only. No consensus code or tests are implemented by this document.

**Baseline reviewed:** docs/OPEN-DECISIONS.md, CORE_V9_DEVNET_DESIGN.md, docs/CHAIN-REQUIREMENTS.md, docs/DESIGN-F7-producer-slots.md, and the root OPEN-DECISIONS.md F7 section.

## 1. Chosen protocol: CometBFT/Tendermint-style BFT

Adopt the established **CometBFT (Tendermint) consensus model**, not a new protocol and not HotStuff.

Why:
- It is a documented, deployed BFT design with explicit proposal, prevote, precommit, locking, and round-change rules.
- Its two-vote-step flow is easier to specify and audit for this chain's current small, fixed validator set than introducing HotStuff's chained-QC/pipelining machinery.
- It maps cleanly onto the existing producer schedule: F7 chooses the normal proposer; CometBFT round changes replace a silent or faulty proposer without changing the validator set.
- It provides a precise commit certificate and a greater-than-two-thirds voting-power threshold. The implementation must follow the published CometBFT/Tendermint safety rules, including lock/unlock and valid-round handling; it must not implement only the message names or quorum count.

This is a **CometBFT-style protocol specification**, not a claim that CometBFT software is being embedded. Before implementation, compare the exact specification/version to upstream and record the reference in the implementation PR. No custom consensus variant is authorized.

## 2. Validators, proposers, votes, and finality

- The genesis validator set is explicit and immutable for this chain. Initially, reuse the F7 genesis producer addresses as validators, with equal voting power. A producer is also a validator; this avoids two competing identity registries in the first consensus release.
- At each height and round, exactly one validator is proposer. It sends a proposal containing one valid candidate block. Every validator independently checks parent, transactions, state root, producer identity/signature, timestamp rules, and consensus metadata before voting.
- Validators run the CometBFT sequence: **PROPOSE → PREVOTE → PRECOMMIT → COMMIT**. Votes are signed by the validator identity key and bound to chain ID, genesis commitment, height, round, step, and block hash (or nil).
- A block is **final** only after a valid commit certificate contains precommits for that exact block from **strictly more than two-thirds of total active voting power**. With equal weights, quorum is floor(2N/3)+1 votes. For four validators, that means 3 of 4.
- A proposer signature alone, a block merely received from a peer, a majority below threshold, or a local longest-chain/tip-hash choice is never finality.
- A validator must durably persist its last-vote/lock state before sending a vote. It must not vote for conflicting blocks contrary to CometBFT locking rules. Restart must restore this safety state before voting again.

Voting power is a genesis parameter. Initial recommendation: equal power only. Stake-weighted voting, delegation, staking, rewards, and slashing are out of scope until separately designed.

## 3. F7 producer slots and silent proposers

F7 remains the **normal proposer schedule**, not the finality mechanism.

- Keep F7's genesis-committed producer list and slot_seconds. Its timestamp-derived skipped-slot calculation selects the round-0 proposer for a height, using the existing F7 rule.
- If that proposer does not send a valid proposal before the consensus propose timeout, the height advances to round 1. The next proposer is selected deterministically by the CometBFT proposer-rotation rule over the same validator set. Each further timeout advances the round and proposer; no validator key is transferred and no process is started automatically.
- A valid proposal still needs the prevote/precommit quorum. F7 slot expiry alone never authorizes a block and never finalizes it.
- A proposer that is silent, proposes an invalid block, or equivocates is bypassed by round change. If enough validators remain online, the height can progress. If quorum cannot be reached, the chain safely stops finalizing; it must not fall back to F7-only acceptance or the current tip-hash tie-break.
- F7's first-block special case remains: its round-0 proposer is the first genesis producer. Consensus rounds can bypass that proposer only if remaining validators can form quorum.
- F7's relative-parent-timestamp slot rule and live future-timestamp bound remain part of proposal validation. Consensus round timeouts are separate local timers; nodes must not infer a vote or finality from wall-clock time.

The current F7 same-height lower-tip-hash rule is only a deterministic fork tie-break. Under protocol 4 it must not choose between conflicting blocks lacking a valid commit certificate. Only a valid commit certificate advances finalized state.

## 4. Block and wire-format changes; protocol version

The current block already has F7's producer and producer_signature; do not add a second producer identity field.

Proposed protocol-4 additions:

1. **Header consensus_round:** unsigned round number in which the proposal was made. It is included in the block hash and proposer signature.
2. **Header validator_set_hash:** commitment to the exact genesis validator addresses and voting powers. It is included in the block hash and checked against the active validator set.
3. **Commit certificate** (separate block-commit/envelope data, not recursively included in the block's own hash): height, round, block hash, validator-set hash, and unique validator precommit signatures. Each signature covers a domain-separated tuple containing chain ID, genesis commitment, height, round, step=PRECOMMIT, block hash, and validator-set hash. The certificate is persisted and gossiped with the committed block.

The block hash commits to proposal round and validator-set identity; the certificate proves quorum voted for that exact block. Duplicate votes, unknown validators, wrong steps, wrong heights/rounds, mismatched hashes, and insufficient voting power are rejected. Certificate encoding must be canonical and bounded.

**Version policy:**
- Keep existing protocol-3 devnet behavior unchanged. Do not silently reinterpret protocol-3 blocks as finalized.
- Set PROTOCOL_VERSION = 4 only in the implementation that introduces and enforces complete consensus rules, certificate validation, validator-set genesis commitment, persistence/wire changes, and tests together.
- Protocol-4 nodes must reject protocol-3 peers/chains for consensus operation, and protocol-3 nodes must reject protocol-4 genesis/protocol data. No mixed-version consensus.
- The version bump must happen before any public testnet. Do not bump the constant in this design-only change.

## 5. Existing devnet and genesis migration

**Recommendation: preserve today's protocol-3 devnet as-is; create a new protocol-4 genesis for the consensus devnet.**

Consensus requires a fixed validator set and a new genesis commitment. Reusing old history and merely switching finality at an activation height leaves unresolved questions about the initial validator set, old unfinalized forks, and the trust anchor. No in-place migration or implicit activation height is proposed.

The protocol-3 local devnet remains readable/runnable by protocol-3 software and keeps existing hashes. Protocol 4 starts at block 0 with a reproducible genesis manifest committing to chain ID, parameters, allocations, F7 producer/slot settings, validator addresses and voting powers, and consensus parameters. All protocol-4 nodes use the same independently published genesis hash. No automatic balance migration is assumed; whether balances are copied into the new genesis is an owner decision below.

## 6. Fault model, limits, and attack resistance

For N=3f+1 equal-power validators, commit threshold is 2f+1. The protocol is designed to tolerate up to **f Byzantine validators** for safety and, after the network becomes sufficiently synchronous, liveness.

Examples:
- 4 validators: quorum 3; tolerate 1 Byzantine validator.
- 7 validators: quorum 5; tolerate 2 Byzantine validators.
- 10 validators: quorum 7; tolerate 3 Byzantine validators.

If more than f validators are Byzantine, safety is no longer guaranteed. If fewer than quorum voting power is online/reachable, the chain stops finalizing rather than finalizing conflicting blocks. For four equal validators, two unavailable validators leave only two votes, so the chain halts. One unavailable validator can be tolerated if the other three communicate and validate.

With these assumptions, the protocol prevents:
- two conflicting blocks at the same height from both obtaining valid finality certificates;
- a single proposer or minority unilaterally finalizing a block;
- an uncommitted longest/heaviest-looking peer fork overriding a finalized block;
- replay of votes across chains, heights, rounds, or consensus steps, if every signed vote binds all those fields;
- a silent proposer permanently blocking a height while a quorum of other validators remains available.

It does **not** by itself prevent:
- censorship or selective transaction inclusion by a proposer/quorum;
- denial-of-service, network-wide outages, or indefinite partitions (these can halt progress);
- theft/compromise of validator keys, collusion by more than f voting power, or coercion of operators;
- software bugs shared by validators, bad genesis parameters, clock/network failures, or unsafe key backup;
- economic attacks, stake concentration, Sybil attacks outside genesis admission, or legal/operational failures.

This is a protocol fault-tolerance bound, not a production-security certification. External audit, key custody procedures, multi-machine tests, partition/restart drills, and monitoring remain mandatory before public testnet or real value.

## 7. Open questions requiring Dattu's decision

1. **Initial validator count and membership:** should the first consensus devnet use 4 independent validators (minimum practical set to tolerate one Byzantine validator), or another number? Who operates each validator, and must they be on separate machines/providers?
2. **Genesis allocations:** should the new protocol-4 genesis copy current devnet balances, start with fresh test balances, or use a separately approved allocation manifest? No automatic migration is proposed.
3. **F7 slot parameters and round timeouts:** keep slot_seconds = 4 × block interval as the round-0 schedule, and what propose/prevote/precommit timeout and timeout-increase policy should the first devnet use?
4. **Validator-set changes:** should the first protocol-4 release freeze the validator set permanently (requiring a new genesis to change it), or should a later, separately specified on-chain validator-set update mechanism be planned now?
5. **Voting power and economics:** approve equal voting power for every genesis validator with no staking/rewards/slashing in this phase, or require a different allocation rule before implementation?

## 8. Implementation boundary after approval

This document authorizes no code changes. After owner answers the open questions, implementation should be split into reviewable stages: (1) protocol specification and canonical vote/certificate encoding, (2) validator-set/genesis commitment and protocol-4 block metadata, (3) consensus state machine and durable vote-lock storage, (4) networking/gossip and restart/rejoin behavior, and (5) multi-process fault/partition tests. No stage may claim finality until commit-certificate verification is enforced on every block-acceptance and sync path.
