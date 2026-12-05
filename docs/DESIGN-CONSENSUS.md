# Consensus and Finality Design

**Status:** Slice 1 vote messages and Slice 2 fixed validator manifest are merged. Slice 3 certificate structure and protocol-4 block metadata are in PR #164. No consensus state machine or finality enforcement exists; a structurally valid certificate is not itself an activation or finality claim.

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

- The protocol-4 genesis contains exactly four validator identities, initially mapped to the four F7 genesis producer addresses. They have equal voting power and are four separately running validator instances on four separate machines. Initially, the owner operates all four machines; later, trusted independent operators may be added only through a newly approved protocol-4 genesis. A producer is also a validator; this avoids two competing identity registries in the first consensus release.
- Important fault-domain qualification: four machines provide process/machine separation, but while one owner controls all four, they are not four independent administrative or trust domains. A compromise of that owner's credentials, keys, or control plane can affect all four. The one-fault tolerance claim assumes at most one validator is Byzantine/unavailable and the remaining three can communicate; it does not protect against a common-owner compromise.
- At each height and round, exactly one validator is proposer. It sends a proposal containing one valid candidate block. Every validator independently checks parent, transactions, state root, producer identity/signature, timestamp rules, and consensus metadata before voting.
- Validators run the CometBFT sequence: **PROPOSE → PREVOTE → PRECOMMIT → COMMIT**. Votes are signed by the validator identity key and bound to chain ID, genesis commitment, height, round, step, and block hash (or nil).
- A block is **final** only after a valid commit certificate contains precommits for that exact block from **strictly more than two-thirds of total active voting power**. With equal weights, quorum is floor(2N/3)+1 votes. For four validators, that means 3 of 4.
- A proposer signature alone, a block merely received from a peer, a majority below threshold, or a local longest-chain/tip-hash choice is never finality.
- A validator must durably persist its last-vote/lock state before sending a vote. It must not vote for conflicting blocks contrary to CometBFT locking rules. Restart must restore this safety state before voting again.

Voting power is a genesis parameter. Initial recommendation: equal power only. Stake-weighted voting, delegation, staking, rewards, and slashing are out of scope until separately designed.

## 3. F7 producer slots and silent proposers

F7 remains the **normal proposer schedule**, not the finality mechanism.

- Keep F7's genesis-committed producer list and timestamp-derived skipped-slot calculation. Set the F7 slot duration to **4 × the configured block interval**; this selects the round-0 proposer for a height using the existing F7 rule.
- Set each of the propose, prevote, and precommit timeouts to **3 seconds in round 0**. On each round increase, double each phase timeout: `timeout(round) = 3 seconds × 2^round`. These local consensus timers are distinct from the F7 slot duration and do not change block timestamps.
- If that proposer does not send a valid proposal before the consensus propose timeout, the height advances to round 1. The next proposer is selected deterministically by the CometBFT proposer-rotation rule over the same validator set. Each further timeout advances the round and proposer; no validator key is transferred and no process is started automatically.
- A valid proposal still needs the prevote/precommit quorum. F7 slot expiry alone never authorizes a block and never finalizes it.
- A proposer that is silent, proposes an invalid block, or equivocates is bypassed by round change. If enough validators remain online, the height can progress. If quorum cannot be reached, the chain safely stops finalizing; it must not fall back to F7-only acceptance or the current tip-hash tie-break.
- F7's first-block special case remains: its round-0 proposer is the first genesis producer. Consensus rounds can bypass that proposer only if remaining validators can form quorum.
- F7's relative-parent-timestamp slot rule and live future-timestamp bound remain part of proposal validation. Consensus round timeouts are separate local timers; nodes must not infer a vote or finality from wall-clock time.

The current F7 same-height lower-tip-hash rule is only a deterministic fork tie-break. Under protocol 4 it must not choose between conflicting blocks lacking a valid commit certificate. Only a valid commit certificate advances finalized state.

## 4. Block and wire-format changes; protocol version

The current block already has F7's producer and Protocol-4 block metadata and the certificate envelope are defined by Slice 3:

1. Existing header height: reuse the block's existing unsigned height; do not add a duplicate field.
2. consensus_round: unsigned round number in which this block was proposed. It is committed by the protocol-4 block hash.
3. validator_set_hash: Slice-2 commitment to the exact four genesis validators. It is committed by the protocol-4 block hash.
4. last_commit_certificate: bounded canonical bytes for the parent block's certificate. The block hash commits to a domain-separated hash of these bytes. Height 1 has no prior non-genesis block certificate and uses an empty value; later protocol-4 heights are expected to carry the certificate for height-1. The current block's own certificate is not embedded in its own hash (which would be circular); it is carried as the next block's last_commit_certificate.

Commit-certificate wire structure (Slice 3):

- Fixed 50-byte header: magic TVCC, wire version 1, vote count (3 or 4), height (u64 little-endian), round (u32 little-endian), and 32-byte block hash.
- Followed by exactly 3 or 4 fixed 234-byte Slice-1 vote envelopes. Maximum encoded size is 986 bytes; no trailing bytes or alternate encodings are accepted.
- Votes are sorted by canonical validator index (the validator manifest sorted by address). Each vote must be a non-nil PRECOMMIT for the certificate's exact height, round, and block hash. Every validator index is unique.
- For the fixed four-validator equal-power set, strictly more than two-thirds means 3 of 4. Validation checks the expected chain ID and genesis commitment, validator membership/address binding, and every Ed25519 signature. Two votes, duplicate validators, mixed height/round/target, nil/prevote messages, and altered signatures are rejected.

This slice defines the data structure, canonical encoding, block-hash commitment, and independent previous-certificate validation only. It does not activate or persist protocol-4 chains, enforce certificates during block acceptance, run proposal/prevote/precommit state transitions, or claim finality. Protocol 3 remains active; the protocol version is not bumped here. Protocol-3 block hashes ignore these new fields and remain byte-for-byte unchanged. are rejected. Certificate encoding must be canonical and bounded.

**Version policy:**
- Keep existing protocol-3 devnet behavior unchanged. Do not silently reinterpret protocol-3 blocks as finalized.
- Set PROTOCOL_VERSION = 4 only in the implementation that introduces and enforces complete consensus rules, certificate validation, validator-set genesis commitment, persistence/wire changes, and tests together.
- Protocol-4 nodes must reject protocol-3 peers/chains for consensus operation, and protocol-3 nodes must reject protocol-4 genesis/protocol data. No mixed-version consensus.
- The version bump must happen before any public testnet. Do not bump the constant in this design-only change.

## 5. Existing devnet and genesis migration

**Decided: preserve today's protocol-3 devnet as-is; create a new protocol-4 genesis for the consensus devnet, with fresh test allocations.**

Consensus requires a fixed validator set and a new genesis commitment. Reusing old history and merely switching finality at an activation height leaves unresolved questions about the initial validator set, old unfinalized forks, and the trust anchor. No in-place migration or implicit activation height is proposed.

The protocol-3 local devnet remains readable/runnable by protocol-3 software and keeps existing hashes. Protocol 4 starts at block 0 with a reproducible genesis manifest committing to chain ID, parameters, a clean new test allocation set, F7 producer/slot settings, the four validator addresses and voting powers, and consensus parameters. All protocol-4 nodes use the same independently published genesis hash. Old protocol-3 devnet balances are not copied; there is no automatic migration.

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

## 7. Owner decisions (decided)

The five design questions are closed by the owner's decisions below. These choices are the baseline for the implementation plan; changing them requires a new explicit owner decision.

1. **Validators — decided: four.** Use four validator instances on four separate machines, initially all operated by the owner. This is the minimum set chosen to tolerate one Byzantine or unavailable validator while the other three can communicate and form quorum. Later, trusted operators may be added, but the validator set is fixed in the first protocol-4 genesis. Four machines under one owner's control are machine/process-separated, not four independent administrative trust domains; a common-owner compromise remains a correlated risk.
   - **Alternatives not selected:** fewer than four validators would not meet the chosen one-fault tolerance; a larger initial set was not selected because the first protocol-4 devnet is intentionally small. Starting with four independently owned operators was deferred; trusted outside operators may join in a later newly generated genesis.
2. **Genesis allocations — decided: fresh test balances.** Protocol 4 gets a new genesis at height 0 with a clean, explicitly reviewed test allocation manifest. Do not copy protocol-3 devnet balances and do not perform automatic migration.
   - **Alternatives not selected:** copying old balances or migrating them automatically was rejected to keep the new genesis and trust anchor unambiguous. Any future allocation change must be an explicit genesis-manifest change.
3. **F7 slot and consensus timeouts — decided.** F7 slot duration is **4 × the configured block interval**. The propose, prevote, and precommit timeouts are each **3 seconds in round 0**; each phase timeout doubles on every round: `timeout(round) = 3 seconds × 2^round`.
   - **Alternatives not selected:** no different slot multiplier, longer initial phase timeout, or fixed/non-growing timeout schedule is selected for this first devnet. The F7 slot schedule remains distinct from the per-round consensus timers.
4. **Validator-set changes — decided: frozen for protocol 4.** The four-validator set is fixed in the protocol-4 genesis. Changing membership or voting power requires a new genesis. There is no on-chain validator-set update mechanism in this phase.
   - **Alternative not selected:** an on-chain validator-set change mechanism is deferred; it would add governance, authorization, transition, and safety rules outside the first consensus milestone.
5. **Voting power and economics — decided: equal power, no economics.** Every validator has equal voting power. Staking, delegation, rewards, and slashing/penalties are out of scope for this phase.
   - **Alternatives not selected:** stake-weighted or delegated voting and economic incentives/penalties are deferred; they are not needed for the fixed four-validator test network and would introduce additional attack and accounting surfaces.

For four equal validators, a commit requires **3 of 4** precommit votes (strictly more than two-thirds). If two validators are unavailable or cannot communicate, finality halts safely.

## 8. Implementation plan in slices

**Approval gate:** this is a plan only. Do not start consensus implementation until the owner explicitly approves the plan. Keep each slice on its own fresh branch/PR, add failing tests before the implementation fix, do not weaken existing tests, and require green CI before merging or starting the next slice. This documentation task does not touch `src/`, `tests/`, `include/taz/net.hpp` (or `net.hpp`), or any `taznode` file. Future implementation PRs must declare their exact file scope and receive separate approval before touching protected node/network files; tests for an approved slice must be added in that slice's test scope.

Before Slice 1, record the exact upstream CometBFT/Tendermint specification and version whose safety rules will be followed. Do not invent a custom lock/unlock or valid-round protocol.

### Pinned upstream consensus reference for Slice 1

**Reference:** **CometBFT v0.40.0** (release tag `v0.40.0`, 27 July 2026). Slice 1 follows the vote semantics and validation constraints from that release's `proto/tendermint/types/types.proto`, `spec/consensus/signing.md`, and `spec/core/encoding.md`. The reference is pinned; do not silently track `main` or a later release.

**Compatibility profile for this chain:** use the upstream `Vote` / `CanonicalVote` field meanings, signed-message values (`PREVOTE=0x01`, `PRECOMMIT=0x02`), positive height, non-negative round, validator address (20 bytes), validator index (zero-based `int32`), nil-or-valid block target, fixed-width signed 64-bit height/round in canonical signing order, timestamp, chain-ID binding, and the existing Ed25519 primitive already used by Tazvera. As in CometBFT, validator address/index are carried in the vote envelope and checked against the selected public key; they are not part of CanonicalVote signing bytes. Tazvera adds a 32-byte genesis commitment to the signed domain and uses a hash-only block target because the current chain has no CometBFT part-set structure. Therefore the signature bytes are a **Tazvera domain-separated CanonicalVote profile**, not byte-for-byte CometBFT `VoteSignBytes`; the fixed 234-byte Tazvera envelope is also not CometBFT wire-compatible. The canonical sign field order is type, height, round, nil/hash target, timestamp, chain ID, with the genesis commitment bound before those fields. No CometBFT library or protobuf dependency is added. The implementation must not invent new consensus state-machine rules in Slice 1.

### Slice 1 — canonical vote message format and standalone validation

**Completed in PR #161.** The isolated vote module implements the vote data type, canonical bounded encoding/decoding, signing bytes, and pure validation helpers. It does not add a running consensus state machine, networking, block acceptance, or finality.

- Vote fields: chain ID, genesis commitment, height, round, step (PREVOTE or PRECOMMIT), block hash or explicit nil target, validator identity, and signature. The exact signed domain must be unambiguous and domain-separated.
- Validation checks: canonical encoding; maximum message size; valid field ranges; supported step; correct chain/genesis domain; known validator identity; signature correctness; and rejection of malformed, truncated, non-canonical, or trailing-byte encodings.
- **Tests:** round-trip canonical encode/decode; stable signing bytes; valid signature accepted; altered field/signature rejected; wrong chain ID/genesis rejected; invalid height/round/step rejected; nil vote encoded distinctly from a block hash; unknown validator rejected; duplicate/extra/trailing fields rejected; truncated and over-limit messages rejected. Tests must run without peers, clocks, block production, or a live node.
- **Exit condition:** pure vote-message tests and relevant existing CI are green; no finality claim is possible from this slice.

### Slice 2 — fixed validator set and genesis commitment

**Implementation under review in PR #162.** This slice defines the manifest and commitment primitive only; it does not yet connect that commitment to protocol-4 block/genesis loading or enable consensus.

- The manifest contains exactly four unique validator addresses and Ed25519 public keys, each with voting power exactly 1. Each address must match its public key.
- Canonical encoding is fixed-size, versioned, and sorted by validator address. The validator-set hash is SHA-256 over the canonical bytes with the dedicated `TAZVERA/CONSENSUS/VALIDATOR-SET/v1` domain.
- The set is immutable for this protocol-4 genesis; no runtime update operation is provided.
- **Tests:** deterministic manifest/hash across repeated runs; order-independent canonical encoding; encode/decode round-trip; exactly four unique validators accepted; missing/duplicate/extra validators and unequal power rejected; invalid keys and address mismatch rejected; malformed/truncated/oversized encodings rejected; identity changes alter the commitment; unequal voting power is rejected; commitment mismatch rejected; protocol-3 genesis remains unchanged.
- **Not yet included:** no protocol-version bump, no protocol-4 genesis loader or block metadata integration, no validator-set persistence/networking, and no finality claim. These belong to later separately scoped slices.

### Slice 3 — protocol-4 block metadata and commit-certificate format

- Add the specified `consensus_round` and `validator_set_hash` commitments and define a separate canonical, bounded commit-certificate envelope containing height, round, block hash, validator-set hash, and unique PRECOMMIT signatures.
- **Tests:** block hash/signature commits to both metadata fields; certificate round-trip; 3-of-4 valid precommits accepted; 2-of-4 rejected; duplicate/unknown signer, wrong step/height/round/hash/set, invalid signature, non-canonical and oversized certificate rejected; certificate cannot be replayed across chain IDs or genesis commitments.

### Slice 4 — deterministic proposer rotation and timeout calculation

- Preserve F7's round-0 proposer selection and apply the chosen CometBFT proposer rotation for later rounds over the same four validators. Implement pure timeout calculation: 3 seconds × 2^round independently for propose, prevote, and precommit.
- **Tests:** known F7 slot vectors still select the same round-0 proposer; round rotation is deterministic across nodes and wraps correctly; same round gives the same proposer; timeout values are 3, 6, 12, 24 seconds for rounds 0–3; overflow is safely bounded/rejected; slot duration equals four block intervals; changing local wall clock alone never creates a vote or commit.

### Slice 5 — consensus state machine and durable safety state

- Implement the protocol's proposal/prevote/precommit/commit transitions, timeout-driven round changes, and upstream-compliant lock, unlock, and valid-round rules. Persist last-vote and lock state durably before emitting a vote; restore it before the node may vote after restart.
- **Tests:** transition/state-table tests; invalid or conflicting votes do not advance state; lock prevents unsafe conflicting precommit; valid-round unlock behavior matches the pinned upstream specification; restart restores last-vote/lock; crash between persistence and send cannot cause a conflicting second vote; repeated messages are idempotent.

### Slice 6 — finality enforcement on every block acceptance path

- Verify commit certificates before treating a block as committed/final, including normal receive, peer sync, replay/recovery, and local production paths. A protocol-3 tip/hash tie-break must never override protocol-4 finalized state.
- **Tests:** only a valid 3-of-4 certificate finalizes; no certificate, 2-of-4, wrong-block certificate, or invalid signer never finalizes; conflicting certified blocks at one height are rejected as a safety violation; sync/restart cannot bypass certificate checks; protocol-3 data is not silently treated as protocol-4 finality.

### Slice 7 — vote/certificate networking and node restart/rejoin

- Add bounded vote and certificate gossip, duplicate suppression, peer authentication binding, and safe restart/rejoin behavior. Networking must not be required to test the pure encoding from Slice 1.
- **Tests:** valid votes/certificates propagate between nodes; malformed/oversized traffic is rejected; duplicate gossip is harmless; disconnect/reconnect catches up without double-voting; stale or wrong-genesis peers cannot contribute votes; restart resumes from persisted safety state.

### Slice 8 — multi-process fault, partition, and recovery tests

- Run four validator processes on separate machines or isolated test environments using the same protocol-4 genesis. Exercise one faulty/unavailable validator, proposer silence, partitions, delayed/reordered messages, and restarts.
- **Tests:** three honest reachable validators can finalize despite one unavailable/faulty validator; two unavailable validators halt finality without conflicting commits; a silent round-0 proposer is bypassed by deterministic round change; partitions do not create two finalized blocks; after healing, nodes converge on the certified block; restart and replay preserve safety.
- **Exit condition:** all protocol-4 consensus, persistence, networking, fault-injection, sanitizer, and platform CI checks are green; independent review/audit and key-custody/operational drills are complete before public testnet.

**Global safety rule:** no slice may claim finality, accept an uncommitted protocol-4 block as finalized, or let a local longest-chain/tip-hash rule override a valid commit certificate. If quorum is unavailable, halt finality rather than weaken the threshold.
