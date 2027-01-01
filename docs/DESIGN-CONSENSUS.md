# Consensus and Finality Design

**Status (reviewed against main at 1f5b96d):** Protocol-4 certificate validation and chain-level finality enforcement are implemented in `Chain::accept_block` / `Chain::finalize_tip`. The durable safety store, consensus state machine, gossip support, and `ConsensusRuntime` are integrated into the `taznode --serve` path for protocol-4 validator nodes. This is a local development capability, not a public-network readiness claim.

**Runtime integration:** On a protocol-4 chain, `taznode --serve` identifies the local validator from `--identity`, loads its durable safety record, starts `ConsensusRuntime`, and services configured `--consensus-peer` connections. The serve loop advances consensus timers and exchanges proposals, votes, and certificates with authenticated peers. A node without a validator identity can sync but does not participate in consensus. The one-shot `--transfer` / `--produce-every` paths do not bypass consensus to create protocol-4 blocks.

**Evidence in main:** `tests/test_consensus_runtime.cpp` exercises the state machine, round changes, restart state, and proposer selection. `tests/test_node_consensus.cpp` exercises real node processes, validator finalization, and restart recovery. `docs/CHAIN-REQUIREMENTS.md` records the current evidence and remaining gaps. The separate Slice-8 fault-injection work is still open in PR #222; its delayed-validator scenario is reported as failing and must not be described as passed.

**Operational boundary:** Consensus mode currently refuses combination with TLS. Protocol-4 consensus blocks are empty; transaction inclusion in consensus blocks remains open. Deep multi-block fork reorganization is not implemented. A reproducible cross-machine validator run with consensus and TLS has not been established. Four local processes do not represent four independent administrative operators. Do not describe this prototype as a public testnet or mainnet.

**Safety distinction:** Certificate validation and finalized-chain enforcement are implemented in the chain acceptance path. Runtime orchestration now collects authenticated votes, applies proposer/round timeouts, persists local safety state before vote release, and submits certified blocks. These implementation facts do not establish resilience under every partition, delayed-message, hostile-peer, or cross-machine condition; those require the outstanding adversarial tests and operational evidence.

**Baseline reviewed:** `tools/taznode/main.cpp`, `src/consensus_runtime.cpp`, `src/consensus_safety.cpp`, `docs/CHAIN-REQUIREMENTS.md`, `docs/RUN-A-NODE.md`, and the consensus runtime/node tests.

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

The current block already has F7's producer and producer_signature; do not add a second producer identity field.

Protocol-4 block metadata and the certificate envelope are defined by Slice 3:

1. Existing header height: reuse the block's existing unsigned height; do not add a duplicate field.
2. consensus_round: unsigned round number in which this block was proposed. It is committed by the protocol-4 block hash.
3. validator_set_hash: Slice-2 commitment to the exact four genesis validators. It is committed by the protocol-4 block hash.
4. last_commit_certificate: bounded canonical bytes for the parent block's certificate. The block hash commits to a domain-separated hash of these bytes. Height 1 has no prior non-genesis block certificate and uses an empty value; later protocol-4 heights are expected to carry the certificate for height-1. The current block's own certificate is not embedded in its own hash (which would be circular); it is carried as the next block's last_commit_certificate.

Commit-certificate wire structure (Slice 3):

- Fixed 50-byte header: magic TVCC, wire version 1, vote count (3 or 4), height (u64 little-endian), round (u32 little-endian), and 32-byte block hash.
- Followed by exactly 3 or 4 fixed 234-byte Slice-1 vote envelopes. Maximum encoded size is 986 bytes; no trailing bytes or alternate encodings are accepted.
- Votes are sorted by canonical validator index (the validator manifest sorted by address). Each vote must be a non-nil PRECOMMIT for the certificate's exact height, round, and block hash. Every validator index is unique.
- For the fixed four-validator equal-power set, strictly more than two-thirds means 3 of 4. Validation checks the expected chain ID and genesis commitment, validator membership/address binding, and every Ed25519 signature. Two votes, duplicate validators, mixed height/round/target, nil/prevote messages, and altered signatures are rejected.

This slice defines the data structure, canonical encoding, block-hash commitment, and independent previous-certificate validation only. It does not activate or persist protocol-4 chains, enforce certificates during block acceptance, run proposal/prevote/precommit state transitions, or claim finality. Protocol 3 remains active; the protocol version is not bumped here.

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

**Chosen proposer rule (fixed):**

- Use the exact same four-validator set committed by protocol-4 genesis. Its canonical order is the Slice-2 manifest order (validators sorted by address); every node must use that order, never its local insertion order.
- First determine the round-0 proposer using the existing F7 rule, including its height-based turn and any valid timestamp-derived skipped slots. Do not replace or reinterpret F7.
- Map that F7 proposer identity to its zero-based index in the canonical validator list. Call this `base_index(height, F7_slot)`.
- For every round, calculate:

  `proposer_index(height, round) = (base_index(height, F7_slot) + round) % validator_count`

  The proposer is the validator at that index. The validator count is exactly four in protocol 4. The round-0 result is therefore exactly the existing F7 proposer; round 1 selects the next validator, round 2 the next, and so on, wrapping to index 0 after the final validator. Height affects the result through F7's existing `(height - 1) % producer_count` base turn; F7 slot skips are applied before the round offset.
- This is the equal-voting-power CometBFT proposer rotation profile selected for this fixed four-validator set. Do not add local randomness, wall-clock input, per-node preference, or a separate proposer choice. A validator-list change changes the genesis commitment and is not a runtime reorder.

**Deterministic examples (canonical list [A, B, C, D], no F7 slot skip):**

| Height | Round | Node 1 result | Node 2 result |
|---:|---:|---|---|
| 1 | 0 | A (index 0) | A (index 0) |
| 1 | 1 | B (index 1) | B (index 1) |
| 1 | 2 | C (index 2) | C (index 2) |
| 1 | 3 | D (index 3) | D (index 3) |
| 1 | 4 | A (wrap) | A (wrap) |
| 2 | 0 | B (index 1) | B (index 1) |
| 2 | 1 | C (index 2) | C (index 2) |

Changing the validator list to `[B, A, C, D]` changes height 1 / round 0 to B and changes the validator-set commitment. With a single F7 slot skip at height 1, round 0 advances from A to B and round 1 then selects C. Both simulated nodes must receive the same canonical manifest and F7 slot inputs and produce identical results.

**Chosen timeout rule (fixed):**

- Propose, prevote, and precommit each have an independent timeout with the same per-phase duration.
- The uncapped duration is `3 seconds × 2^round`. The per-phase hard maximum is **96 seconds**; therefore the exact function is:

  `timeout_seconds(round) = min(3 × 2^round, 96)`

- Values are: round 0 = 3s; round 1 = 6s; round 2 = 12s; round 3 = 24s; round 4 = 48s; round 5 and every later round = 96s. The cap is per phase, not a combined three-phase round budget.
- Implementations must saturate at 96 seconds before performing a potentially overflowing shift/multiplication. The round field remains bounded by the Slice-1 signed 32-bit round range; an out-of-range round is rejected, never wrapped.
- The 96-second cap is a deliberate bound: it preserves exact doubling through round 5 and prevents unbounded waits or arithmetic overflow. After reaching the cap, later rounds remain at 96 seconds.

**Pure calculation boundary:**

- These functions take explicit height, round, canonical validator list, and F7 round-0 selection inputs. They do not read the local clock, create blocks, sign/send votes, start timers, access peers, or mutate consensus state.
- F7 slot duration remains `4 × configured block interval`; consensus phase timeouts are separate and do not alter block timestamps.
- This slice does not implement timeout-driven round changes. It only defines deterministic values for a future state machine. Protocol-3 behavior and hashes remain unchanged; no protocol-version bump.

**Required tests:**

1. Run the same proposer calculation as two independent node instances with identical height, round, F7 selection, and validator manifest; assert identical validator identity and index.
2. Verify round 0 exactly preserves known F7 slot vectors, including skipped-slot vectors.
3. Verify the four-validator sequence advances one identity per round and wraps after D to A.
4. Verify changing height changes the base proposer; changing the validator manifest changes the selected identity/validator-set commitment.
5. Verify both nodes agree for all test vectors and do not use local wall-clock values.
6. Verify all three phase timeouts are 3, 6, 12, 24, 48, 96, 96 seconds for rounds 0–6; verify the 96-second cap for very large valid rounds and reject negative/out-of-range rounds without overflow.
7. Keep the existing F7 slot tests and all protocol-3 tests unchanged; do not add networking, block production, voting, or state-machine behavior.

### Slice 5 — consensus state machine and durable signing safety

**Implementation scope:** pure protocol-4 consensus state plus a per-validator durable signing guard. No networking, no block-acceptance/finality enforcement, no node wiring, no protocol-3 behavior change. Proposal/block validity is supplied by the existing caller; the state machine does not mutate the chain.

**State transitions:**

- `PROPOSE`: accept only the deterministic proposer index supplied by the Slice-4 proposer calculation. A proposal with an invalid proposer is rejected. A malformed/invalid block proposal is marked invalid and advances to `PREVOTE`; an unlocked validator may prevote NIL, while a locked validator must preserve its lock.
- `PREVOTE`: collect at most one signed PREVOTE per validator for the current height/round. Identical retransmission is idempotent; a conflicting second vote (including NIL versus non-NIL) is rejected. Three of four matching non-NIL PREVOTEs form a polka; three NIL PREVOTEs advance to `PRECOMMIT` with NIL.
- `PRECOMMIT`: a verified 3-of-4 non-NIL PREVOTE polka in the current round is itself sufficient to lock that block and precommit it, even if this validator's own PREVOTE was for a different block. Before that current-round polka exists, a validator already locked on A may PREVOTE a different proposal B only when B carries a verified prior-round polka with `valid_round >= locked_round`; otherwise it must preserve A (or prevote NIL if the proposal/block is invalid). Three of four matching non-NIL PRECOMMITs advance to `COMMIT`.
- `COMMIT`: terminal for this height. The next height may start only after commit; a timeout cannot move a committed height.
- **Timeout transitions:** propose timeout -> prevote; prevote timeout -> precommit/NIL; precommit timeout -> next round's propose. Rounds only increase. A new height starts at round 0. No local clock or timer is created here; the caller invokes the phase timeout event when its Slice-4 timer expires.

**Durable anti-double-sign record:**

- One record is bound to the chain ID, genesis commitment, local validator address/index, and the fixed canonical four-validator manifest.
- It stores height, round, the complete signed PREVOTE and PRECOMMIT envelopes (separately), locked block hash/round, valid block hash/round, verified-height-commit flag plus committed block hash/round, monotonically increasing record sequence, and SHA-256 checksum.
- At one (height, round), one PREVOTE and one PRECOMMIT are independently permitted. PREVOTE followed by PRECOMMIT is valid. A second different signed envelope for the same step is refused; exact retransmission is idempotent. NIL is stored as a real vote.
- Older heights/rounds are refused. Advancing a round clears only that round's vote slots and preserves the lock/valid state. Advancing height is exactly one step, starts at round 0, and is refused until `mark_height_committed` has durably verified a 3-of-4 non-NIL PRECOMMIT certificate for the previous height. The commit marker survives restart; the next height then resets the previous-height lock/valid state.
- The caller durably advances the record to the new height/round before signing. `persist_vote` refuses a local PREVOTE that conflicts with the lock unless a prior-round PREVOTE proof for that block is durably stored with `valid_round >= locked_round`. Once a current-round 3-of-4 PREVOTE polka is verified, `persist_prevote_proof` durably updates both valid-round and lock to that polka; a non-NIL PRECOMMIT must match that durable lock.
- Because this first durable format retains only the current-round signed vote envelopes, it will not count an untracked historical local signature: a prior-round proof used to authorize a conflicting local PREVOTE must be independently supported by the other three validators. This is deliberately fail-closed and can halt an unlock if one of those three is unavailable; it avoids accepting a stale/conflicting local signature after restart.

**Crash-safe write and recovery:**

- The record is encoded canonically with a versioned magic and checksum. Write to a unique temporary file, flush the file (`fsync` / `FlushFileBuffers`), atomically replace the record (`rename` / `MoveFileExW(...WRITE_THROUGH)`), then flush the parent directory on POSIX.
- An exclusive permanent sidecar lock serializes processes using the same validator record. Its durable marker makes a missing record after prior signing a fatal error rather than silently treating the validator as new.
- On restart, load the safety record and call `ConsensusStateMachine::restore(record)`. The state machine resumes in `COMMIT` only when the durable record contains a verified commit marker. `mark_height_committed` verifies the signed 3-of-4 PRECOMMIT certificate before writing that marker; this slice does not accept or validate the block itself.
- The in-memory record is updated only after the durable write succeeds. If any write/flush/replace step fails, the store becomes unusable until reload; the caller must not release the vote. The optional post-write fault hook exists only for deterministic failure testing; a reported failure still blocks release and forces reload. Truncated, checksum-invalid, wrong-chain, wrong-genesis, wrong-validator, or missing-after-initialization records fail closed.
- Call order is mandatory: `advance_to(height, round)`; if unlocking is needed, persist the prior-round proof with `persist_valid_round_proof`; check the state-machine vote decision; persist the signed vote with `persist_vote`; register it with `ConsensusStateMachine::observe_vote`; only after both persistence and state registration succeed may the caller release that vote. After a current-round polka, persist it with `persist_prevote_proof` before releasing the corresponding non-NIL PRECOMMIT. Before the next height, verify and persist its 3-of-4 PRECOMMIT certificate with `mark_height_committed`. A phase timeout cannot advance until the local vote for that phase is registered.

**Tests:** state transition path; invalid proposer/block; phase timeout and round progression; 3-of-4 PREVOTE/PRECOMMIT quorum; duplicate PREVOTE and PRECOMMIT; NIL-versus-block conflict; PREVOTE then PRECOMMIT; old height/round rejection; restart restores both votes, lock, valid-round proof and commit marker; valid-round-only unlock; next-height gate until commit; corrupt/truncated/missing-after-signing record; unavailable storage, post-write fault and exclusive-writer lock. Existing protocol-3 tests remain unchanged.

**Explicit non-goals:** no vote/proposal gossip, no peer handling, no node process integration, no block acceptance/finality enforcement, no protocol version bump, and no wallet or RPC changes. Those remain separate later slices.

### Slice 6 — finality enforcement on every block acceptance path

- Verify commit certificates before treating a block as committed/final, including normal receive, peer sync, replay/recovery, and local production paths. A protocol-3 tip/hash tie-break must never override protocol-4 finalized state.
- **Tests:** only a valid 3-of-4 certificate finalizes; no certificate, 2-of-4, wrong-block certificate, or invalid signer never finalizes; conflicting certified blocks at one height are rejected as a safety violation; sync/restart cannot bypass certificate checks; protocol-3 data is not silently treated as protocol-4 finality.

**Slice 6 implementation notes (this change).**

Where a block gets into a chain, and what now holds there:

| Path | Goes through | Protocol 4 rule |
|---|---|---|
| Peer sync (`taznode` receive) | `Chain::accept_block` | certificate for the parent required |
| Chain-file load / replay | `Chain::accept_block` | same (a file cannot be saved or reloaded without its set yet, see below) |
| Fork switch | `truncate_to` then `accept_block` | cannot cut below the finalized height; the replacement block carries its certificate |
| `truncate_to` rebuild | `accept_block` per block | every certificate re-verified on rebuild |
| Local production | `append_block_certified` → `accept_block` | held to the same rules; `append_block` / `append_block_signed` are refused on a protocol-4 chain |
| API, JSON-RPC, tx relay | none | they never make blocks, only touch the mempool |

- A chain is a protocol-4 chain when it has a validator set (`Chain::set_validator_set`, once, only at genesis). Without one nothing in this slice applies: protocol-3 verifying, producing, truncating and saving are unchanged.
- `Chain::finalized_height()`: the tip's parent (its certificate is inside the tip), or the tip itself after `finalize_tip(certificate)`. Genesis is 0. It never goes down.
- A block is "final" when a valid certificate for exactly that block exists. The tip is therefore one block behind until its child, or its certificate, arrives.
- **Not in this slice:** the validator set is not yet part of the genesis commitment, the chain file or the genesis loader, so a protocol-4 chain is built in memory only, and `save_chain_json` refuses it (fail closed) rather than write a file that would reload without checking certificates. `PROTOCOL_VERSION` stays 3. Binding the set into the genesis commitment (a new domain), the file format and the loader is a separate step that must come before any protocol-4 node runs for real. `fork.cpp`'s tie-break is not changed: a fork that would drop a final block is refused one level down, in `truncate_to`.

### Slice 7 — vote/certificate networking and node restart/rejoin

- Add bounded vote and certificate gossip, duplicate suppression, peer authentication binding, and safe restart/rejoin behavior. Networking must not be required to test the pure encoding from Slice 1.
- **Tests:** valid votes/certificates propagate between nodes; malformed/oversized traffic is rejected; duplicate gossip is harmless; disconnect/reconnect catches up without double-voting; stale or wrong-genesis peers cannot contribute votes; restart resumes from persisted safety state.

**Slice 7 implementation notes (this change).**

- Message types: `kMsgConsensusVote = 10` and `kMsgConsensusCertificate = 11`. Each logical message contains exactly one item: one vote or one certificate (a certificate contains 3 or 4 votes).
- Limits: vote exactly **234 bytes**; certificate **752–986 bytes**; existing complete wire-frame ceiling remains **64 KiB**. Consensus envelopes are single-frame only; chunked vote/certificate envelopes are rejected before body allocation. A protocol-4 gossip read skips non-gossip/unknown types, with at most **32 ignored messages** per read.
- Identity: the SENDER of a vote or certificate must be a member of the fixed validator set, proven by the authenticated peer key of the same connection. The vote's own signer need not be the sender (Slice 7b): a validator may relay another validator's vote, so gossip works on a network that is not a full mesh. Every vote's index, address and signature are verified against the set, and a vote is recorded in its signer's slot, never the sender's. A certificate may likewise be relayed by any authenticated member; every contained vote and signature is independently verified.
- Duplicate/loop protection: vote slot is (height, round, step, validator); an exact retransmission is duplicate, a different signed vote in that slot is rejected as equivocation. Certificate slot is (height, round, block hash); a different certified block at one height is rejected as a safety violation. The source peer is marked seen, and each message is forwarded to a target peer at most once. Cache limits: **4,096 votes**, **1,024 certificates**, and **64 authenticated validator public keys per message**. The loop guard stores public keys, not caller-supplied peer labels; callers seed the cache from the durable height and round, and advance these floors only after the safety store advances; pruned stale-height or stale-round votes cannot be reintroduced. A valid commit certificate for the current height is still accepted even if it was formed in an earlier round.
- Restart/rejoin: the existing `DurableSafetyStore` remains the authority. The gossip cache restores its height, round, and committed block hash from that record before reading the network. It rejects old-round votes and any certificate that conflicts with an already committed block, while still accepting a valid certificate for that same block from an earlier round. The test reloads the safety store, restores `ConsensusStateMachine`, and reconnects to receive current-round gossip again. Peer gossip is intentionally retransmitted after reconnect; the new process starts with a fresh dedup cache.
- **Scope adjustment and reason:** this adds a protocol-4-only gossip transport/API and two-endpoint socket tests, not a live `taznode` consensus loop. Slice 6 records that the validator set is not yet bound into genesis/chain-file loading and `taznode` does not configure protocol 4. Wiring gossip into a node before that trust anchor exists would let an operator-supplied set change across restart. The node-process integration is therefore deferred until validator-set genesis persistence is implemented. The legacy `recv_message` path, `PROTOCOL_VERSION`, and all protocol-3 behavior remain unchanged.

### Slice 8 — multi-process fault, partition, and recovery tests

- Run four validator processes on separate machines or isolated test environments using the same protocol-4 genesis. Exercise one faulty/unavailable validator, proposer silence, partitions, delayed/reordered messages, and restarts.
- **Tests:** three honest reachable validators can finalize despite one unavailable/faulty validator; two unavailable validators halt finality without conflicting commits; a silent round-0 proposer is bypassed by deterministic round change; partitions do not create two finalized blocks; after healing, nodes converge on the certified block; restart and replay preserve safety.
- **Exit condition:** all protocol-4 consensus, persistence, networking, fault-injection, sanitizer, and platform CI checks are green; independent review/audit and key-custody/operational drills are complete before public testnet.

**Global safety rule:** no slice may claim finality, accept an uncommitted protocol-4 block as finalized, or let a local longest-chain/tip-hash rule override a valid commit certificate. If quorum is unavailable, halt finality rather than weaken the threshold.

**Slice 6b (genesis binding).** The validator set is part of the genesis commitment (domain `TAZVERA-GENESIS-V5`) and of the chain file (`genesis_validators`, four keys in ascending address order). `Chain::set_validator_set` updates block 0; the loader rebuilds the set before comparing commitments and replaying blocks; `save_chain_json` writes protocol-4 chains. See OPEN-DECISIONS.md "Slice 6b".
