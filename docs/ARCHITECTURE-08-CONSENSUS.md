# Tazvera Chain — architecture, part 8 of 100: consensus

This is the eighth of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does
today, not a plan. Part 1 is the map; part 2 is the transaction; part 3 is the state;
part 4 is the block; part 5 is the chain file; part 6 is the chain object and fork
choice; part 7 is finality; this part is the room called "consensus".

Consensus here is the protocol-4 loop that turns signed votes into the commit
certificates finality checks: who proposes, when validators prevote and precommit,
how a round advances on timeout, how a certificate is assembled and applied, and how
`taznode --serve` moves those messages between validators. It is a fixed four-validator,
equal-power, CometBFT-style protocol. Part 7 describes the wire formats, validator-set
commitment, durable safety record format and gossip cache; this part describes the
state machine and runtime that drive them and the node wiring that carries them.

This is a local development capability. It is not a public-network readiness claim;
the design document's operational boundary and the known gaps below apply.

## Files and responsibilities

| File | What it holds | Role in this part |
|---|---|---|
| `include/taz/consensus_runtime.hpp`, `src/consensus_runtime.cpp` | `ConsensusWireMessage`, `ConsensusClock`, `ConsensusRuntimeConfig`, `ConsensusRuntime` | The socket-free consensus loop for one validator: drives the state machine, safety store, gossip cache and `Chain`. |
| `include/taz/consensus_safety.hpp`, `src/consensus_safety.cpp` | `ConsensusPhase`, `ConsensusStateSnapshot`, `ConsensusStateMachine`; also `DurableSafetyStore` | The offline phase/transition engine and the durable anti-double-sign store the runtime persists through. |
| `include/taz/consensus_vote.hpp`, `src/consensus_vote.cpp` | `VoteStep`, `VoteMessage`, signing/encoding/validation | The signed vote primitive; the runtime creates and signs every local vote through it. |
| `include/taz/consensus_validator_set.hpp`, `src/consensus_validator_set.cpp` | `ValidatorSetManifest`, validation, canonical encoding, hash | The fixed four-validator set; index order comes from the manifest held by the chain. |
| `include/taz/consensus_certificate.hpp`, `src/consensus_certificate.cpp` | `CommitCertificate`, quorum/size constants, validation, block metadata check | The 3-of-4 precommit certificate the runtime assembles and applies. |
| `include/taz/consensus_gossip.hpp`, `src/consensus_gossip.cpp` | `ConsensusGossipCache`, limits, send/receive helpers | Runtime uses the cache to accept/validate/deduplicate votes and certificates and to restore its floor from the safety record. |
| `include/taz/chain.hpp`, `src/chain.cpp` | `protocol4()`, `validator_set()`, `append_block_certified()`, `accept_block()`, `finalize_tip()`, `finalized_height()`, `truncate_to()` | The chain-side hooks the runtime reads and calls on every proposal and commit. |
| `include/taz/block.hpp`, `src/block.cpp` | protocol-4 block fields and hash | A proposal carries `consensus_round`, `validator_set_hash` and the parent's `last_commit_certificate`. |
| `include/taz/net.hpp`, `src/net.cpp` | message types 10–13, payload limits, framing/chunking | Transports proposals, votes, certificates and the consensus end marker. |
| `tools/taznode/main.cpp` | `--consensus-*` options, validator seat from `--identity`, serve-loop tick/dial/exchange, chain saving | The only production caller of `ConsensusRuntime`. |
| `docs/DESIGN-CONSENSUS.md`, root `OPEN-DECISIONS.md`, `docs/CHAIN-REQUIREMENTS.md` | design slices, decisions and status notes | Record the intended protocol and the open gaps; this document describes the source and tests present on this branch. |
| `tests/test_consensus_runtime.cpp`, `tests/test_node_consensus.cpp`, `tests/test_consensus_safety.cpp`, `tests/test_consensus_gossip.cpp`, `tests/test_consensus_vote.cpp`, `tests/test_consensus_certificate.cpp`, `tests/test_consensus_validator_set.cpp`, `tests/test_chain_finality.cpp`, `tests/test_chain_p4_simulation.cpp`, `tests/test_chain_genesis_validators.cpp` | tests | Evidence listed under "Tests" at the end. |

Constants used by this part (detailed byte layouts and the safety-record encoding are
in part 7):

| Name | Value | Where it matters here |
|---|---|---|
| `kProtocol4ValidatorCount` | `4` | fixed validator count; proposer rotation modulo 4 |
| `kCommitCertificateQuorum` | `3` | prevote/precommit quorum and certificate threshold |
| voting power | `1` each | fixed by `validate_validator_set()` |
| `kMsgConsensusVote` / `kMsgConsensusCertificate` / `kMsgConsensusProposal` / `kMsgConsensusEnd` | `10` / `11` / `12` / `13` | network message types used by the node exchange |
| `kMaxConsensusVoteMessageBytes` | `234` | exact vote payload; vote must be one frame |
| `kMinConsensusCertificateMessageBytes` / `kMaxConsensusCertificateMessageBytes` | `752` / `986` | certificate payload bounds; certificate must be one frame |
| `kMaxConsensusProposalBytes` | `1048576` (1 MiB) | one proposal block in export JSON; checked by runtime and node; larger proposal payloads are not framed by consensus limits and are refused on receipt |
| `kMaxPayloadBytes` / `kMaxWireMessageBytes` | `8 MiB` / `64 KiB` | existing framing limits; proposals over the single-frame ceiling use `kMsgChunk`, while votes/certificates must not be chunked |
| `kMaxBodiesPerHeight` | `16` | runtime cap on distinct proposal bodies for the current height |
| `kMaxVotesPerHeight` | `512` | runtime cap on rememberable votes for the current height |
| `kMaxRememberedConsensusVotes` / `kMaxRememberedCommitCertificates` | `4096` / `1024` | gossip cache capacity |
| `kMaxGossipPeersPerMessage` / `kMaxIgnoredConsensusMessagesPerRead` | `64` / `32` | cache peer-reference cap and gossip reader skip cap |
| `timeout_base_ms` default | `3000` ms | `ConsensusRuntimeConfig`, overridden by `--consensus-timeout-ms` |
| CLI timeout range | `100..60000` ms | accepted `--consensus-timeout-ms` |
| phase timeout formula | `base * 2^min(round, 6)` ms | runtime timer; see timeout gap below |
| `drive()` cap | `256` steps | runtime loop bound per `start`/`tick`/`on_message` |
| `start()` reconcile cap | `4096` iterations | runtime alignment loop bound |
| default safety record path | `<chain file>.consensus` | node default for `--consensus-state` |
| node consensus tick | every `50` ms | serve-loop timer |
| node consensus dial cadence | `200` ms after a completed attempt, `1000` ms after a failed attempt | per configured `--consensus-peer` |
| node consensus exchange receive cap / deadline | `256` messages / `10` seconds | one exchange after sync/relay |
| node consensus listener | backlog `16`, reuse-address requested | only when a consensus runtime is active; reuse is ignored on Windows |
| node consensus limits | `600` attempts per 60-second window per source IP and per proven key; IP failure cooldown after `50` failures | consensus node replaces the ordinary peer rate limiter |

## One height, end to end

- **Preconditions.** Consensus runs only on a protocol-4 chain (a chain with
  `Chain::validator_set()` installed at genesis), only for a node whose `--identity`
  public key is one of the four validators, and only in `taznode --serve`. The local
  index is the position of that key in the manifest stored by the chain; the local
  address is derived from the key. The chain ID used in votes is the compile-time
  `CHAIN_ID`, and the genesis commitment is `chain.genesis_commitment()`.
- **Start.** `ConsensusRuntime::start()` loads the safety record. If the record's
  height is 0, the store advances it to `chain.height() + 1` at round 0. Otherwise the
  runtime reconciles the recorded height with the chain (below) and rebuilds a
  `ConsensusStateMachine` from the durable record. A fresh height always starts in
  `Propose` at round 0.
- **Proposer.** For height `h >= 1` and round `r`, the proposer index is
  `(h - 1 + r) % 4` over the manifest's validator order. The state machine does not
  compute this; the caller passes both the claimed proposer index and the expected
  index, and the machine requires them to match.
- **Proposal.** A proposer builds a block only on a copy of the chain: it calls
  `trial.append_block_certified({}, stamp, round, parent_cert_bytes, nullptr, nullptr,
  max_ts())` with an empty transaction list, `stamp = max(clock.unix_seconds, tip_time
  + 1)`, and for `h >= 2` the encoded `last_cert` certificate of the current tip. It
  requires `tip_cert_known()` for `h >= 2`; otherwise it does not propose. If the state
  machine already holds a valid block whose body is in the runtime's body map, the
  proposer re-offers that exact body instead of building a new one and passes
  `valid_round = state.valid_round`.
- **Receiving proposals.** An authenticated validator may send a proposal block for
  the current recorded height. The body is stored in a bounded map (at most 16 distinct
  hashes per height). The sender's `direct` entry records the newest body that sender
  itself offered (strictly higher `consensus_round` replaces it). Only the current
  round's deterministic proposer's `direct` body is considered the proposal; a block
  relayed by another validator is stored data, not a proposal. A proposal is valid here
  when its height is `chain.height() + 1`, a trial `accept_block()` on a copy of the
  chain succeeds with the current future-timestamp bound, and its `consensus_round <=
  current round`.
- **Phase flow.** `Propose -> Prevote -> Precommit -> Commit` for the current height
  and round. Three of four matching non-nil prevotes form a polka, set the valid block
  and lock, and move the round to non-nil `Precommit`; three nil prevotes move to nil
  `Precommit`; three matching non-nil precommits move to `Commit`. Timeouts move
  `Propose -> Prevote`, `Prevote -> Precommit (nil)` and `Precommit -> next round
  Propose`; a committed height cannot time out.
- **Persistence before release.** Before any local vote is put in the outbox, the
  runtime signs it, calls `DurableSafetyStore::persist_vote()` and only then registers
  it with the state machine and remembers it for outbox. A failed persist stops the
  runtime.
- **Commit.** In `Commit`, the runtime gathers the 3 or 4 non-nil precommits for the
  committed block and round from its vote map, validates the assembled
  `CommitCertificate`, and applies it: it checks the body is present, matches height
  and hash, and passes a trial `accept_block()`; it advances the safety record's round
  if needed and calls `mark_height_committed()` **before** changing the chain; then it
  calls `chain.accept_block()` and `chain.finalize_tip()`, records `last_cert =
  cert`, calls `cfg.persist_chain`, and logs the committed height/round/block/finalized
  height.
- **Next height.** Once the safety record is marked committed and the chain contains
  the committed block, the next loop iteration advances the safety record to
  `record.height + 1` at round 0, clears the per-height runtime state, rebuilds the
  state machine and starts `Propose`.

Round skipping is not implemented: a validator behind a higher round catches up by its
own phase timeouts, not by adopting higher-round votes. A locked block is re-offered by
its body, but the proposal message does not carry `valid_round`; a receiver derives it
from its own state.

## `ConsensusStateMachine`: offline transition rules

### State carried

`ConsensusStateSnapshot` has `height`, `round`, `phase`, proposal fields
(`has_proposal`, `proposal_block`, `proposal_valid`), nil-precommit fields
(`precommit_nil`, `precommit_decided`), committed block fields (`has_committed_block`,
`committed_block`, `commit_round`), lock fields (`has_locked_block`, `locked_block`,
`locked_round`), and valid-round fields (`has_valid_block`, `valid_block`,
`valid_round`). Internally the machine also holds `prevotes_` and `precommits_` maps
from round to four validator slots, and an optional `proposal_valid_round_`.

The constructor stores the chain ID, genesis commitment, validator set and local index.
It derives `validator_keys_` from the manifest only when `validate_validator_set()`
passes; otherwise it remains empty and every operation that needs keys fails.

### `restore(record)`

`restore()` rejects a record unless:

- the validator set has exactly four keys and the local index is `< 4`;
- `record.chain_id == chain_id_`, `record.genesis_commitment ==
  genesis_commitment_`, `record.height != 0`, `record.sequence != 0`, height fits
  `int64_t` and round fits `int32_t`;
- if a prevote is stored: it is at the local index, validates against the set/chain/
  genesis, and has step `Prevote`, matching height and round;
- if a precommit is stored: same checks for step `Precommit`, and a prevote must be
  stored too; a non-nil precommit must match a stored lock;
- lock/valid fields are consistent: no lock without valid state, `valid_round >=
  locked_round`, `locked_round <= round`, nonzero locked/valid block hashes, and
  `valid_round <= round`;
- commit marker fields are consistent: when `height_committed`, `commit_round <=
  round` and `committed_block` is nonzero; when not committed, `commit_round == 0` and
  `committed_block` is all zero.

The corresponding error strings are `"durable consensus record belongs to a different
chain or has invalid position"`, `"durable PREVOTE cannot restore the local consensus
state"`, `"durable PRECOMMIT cannot restore the local consensus state"`, `"durable lock
and valid-round state are inconsistent"`, `"durable valid block or round is invalid"`,
`"durable non-NIL PRECOMMIT does not match the lock"`, `"durable commit marker is
invalid"`, `"uncommitted state contains commit data"`, and `"consensus state machine has
an invalid validator set or local index"`.

On success it rebuilds the snapshot and the local vote slots from the record:

- phase `Commit` if `height_committed` (with `precommit_decided=true`, committed
  block/round set, `precommit_nil` if the stored precommit was nil);
- else phase `Precommit` if a precommit is stored;
- else phase `Precommit` (non-nil) if a prevote is stored, a lock is present, and
  `locked_round == round`; this is the restored current-round polka case;
- else phase `Prevote` if a prevote is stored or a current-round lock is present;
- else phase `Propose`.

A stored non-nil prevote also restores `has_proposal=true`, `proposal_block` equal to
that hash, and `proposal_valid=true`; if the stored valid block matches that hash and
`valid_round < round`, `proposal_valid_round_` is restored too. Remote votes are not in
the record and are not restored.

### `start_height(height)`

Accepts `height >= 1`; if the machine already has a height, the new height must be
exactly `state.height + 1` and the current phase must be `Commit`. Otherwise it fails
with `"consensus height must advance exactly one step"`, `"next height cannot start
before the current height commits"`, or the invalid-set error above. On success it
resets the snapshot to that height, round 0, `Propose`, and clears vote maps and
`proposal_valid_round_`. The runtime does not call `start_height()`; it rebuilds a
fresh machine from the restored safety record after the record advances.

### `accept_proposal(height, round, proposer_index, expected_proposer_index, block_hash, block_valid, valid_round)`

Requires phase `Propose`, matching height and round, `proposer_index < 4` and equal to
the expected index, and a nonzero block hash. Errors: `"proposal does not match the
current PROPOSE state"`, `"proposal was not sent by the deterministic proposer"`,
`"proposal block hash must not be zero"`.

It records `has_proposal`, `proposal_block`, `proposal_valid`, then moves to `Prevote`
with `precommit_nil=true` and `precommit_decided=false`. It stores
`proposal_valid_round_` only when `block_valid`, a supplied `valid_round` is present,
that round is strictly less than the current round, and `has_prevote_quorum(valid_round,
block_hash)` is true. `has_prevote_quorum()` is true when the state's own valid block
already equals this block at that round, or when at least three non-nil prevotes for
that round and block are stored. It then calls `evaluate_current_round_votes()`.

### `observe_vote(vote)`

Requires an active height, the vote's height and round equal the machine's, and
`validate_vote()` against the local set/chain/genesis; failures use the validator's
error messages or `"vote is not for the current height and round"`. It selects the
prevote or precommit table by `vote.step`. If a slot for that validator already holds
a vote, re-encoding both votes is compared: identical bytes return true (idempotent
retransmission); different bytes fail with `"validator sent conflicting votes for the
same height, round, and step"`.

For a local vote it enforces the decision predicates before storing: a local prevote
must satisfy `may_prevote_nil()` (for nil) or `may_prevote(hash)` (for a block), else
`"local PREVOTE violates the current proposal or lock"`; a local precommit must find
`precommit_decided`, the same nil flag, and for non-nil the locked block, else `"local
PRECOMMIT violates the decided block or NIL outcome"`. It stores the vote and calls
`evaluate_current_round_votes()`.

### `evaluate_current_round_votes()`

Works on the current round's prevote and precommit tables:

1. If the phase is `Prevote`, the local slot has a prevote, and the state already has
   both a valid block and a lock at the current round (`valid_round == locked_round ==
   round`), it moves to `Precommit` with `precommit_nil=false` and
   `precommit_decided=true`.
2. If the phase is `Prevote` or `Precommit`, it looks at current-round prevotes:
   - if three nil prevotes are present, that branch is taken: a `Prevote` phase moves
     to `Precommit` with `precommit_nil=true` and `precommit_decided=true` only if no
     decision was made yet and the local prevote is recorded, and the non-nil polka
     scan below is skipped for this call;
   - otherwise it scans slots in validator-index order for the first non-nil block with
     three matching prevotes. If found, it sets `has_valid_block`/`valid_block`/
     `valid_round=round` and `has_locked_block`/`locked_block`/`locked_round=round`
     unconditionally; if no decision was made yet and the local prevote is recorded, it
     moves to `Precommit` with `precommit_nil=false` and `precommit_decided=true`. The
     lock/valid fields are updated even before the local prevote is recorded and even
     after a decision is already made; that does not change an existing nil decision.
3. If the phase is `Precommit`, it scans current-round precommits for three matching
   non-nil votes; the first such block moves to `Commit` with `has_committed_block`,
   `committed_block` and `commit_round = round`.

Once `precommit_decided` is true, a later polka cannot change a nil precommit decision.

### `on_timeout()`

- `Propose`: moves to `Prevote`, sets `proposal_valid=false` (keeping proposal fields
  as they are), `precommit_nil=true`, and calls `evaluate_current_round_votes()`.
- `Prevote`: requires the local prevote for the current round to be recorded (otherwise
  `"local PREVOTE must be durably recorded before its phase timeout"`); moves to
  `Precommit` with `precommit_nil=true`, `precommit_decided=true`, then evaluates.
- `Precommit`: requires the local precommit for the current round (otherwise `"local
  PRECOMMIT must be durably recorded before advancing the round"`); refuses at round
  `INT32_MAX` with `"consensus round is exhausted"`; otherwise calls `enter_round(round
  + 1)`. `enter_round()` sets the new round, clears both vote maps, clears proposal
  fields and `proposal_valid_round_`, and returns to `Propose`; lock and valid fields
  are retained across rounds.
- `Commit`: fails with `"a committed height cannot advance by timeout"`.
- height 0 fails with `"no active consensus height"`.

### Decision predicates

- `may_prevote(hash)`: only in `Prevote`. With a lock: if there is a valid proposal for
  a different block and its stored `proposal_valid_round_ >= locked_round`, only that
  proposal block may be prevoted; otherwise only the locked block may be prevoted. With
  no lock: only a valid proposal matching `hash`.
- `may_prevote_nil()`: only in `Prevote`, with no lock, and with no proposal or an
  invalid proposal.
- `may_precommit(hash)`: only in `Precommit`, not on a nil decision, with a lock, and
  only for the locked block.

## `ConsensusRuntime`: the socket-free loop

### Interface, configuration and clock

`ConsensusWireMessage { type, payload }` carries a message type (proposal, vote or
certificate) and its bytes/text. `ConsensusClock { monotonic_ms, unix_seconds }`
supplies monotonic time for timers and wall time for block/vote timestamps.
`ConsensusRuntimeConfig` holds `safety_path`, the signing `PrivKey` and `PubKey`,
`timeout_base_ms` (default 3000), an optional `persist_chain(std::string*)` callback
that returns false to stop consensus, and an optional `log(const std::string&)`
callback.

The runtime has no sockets, threads or clock of its own. The caller supplies
messages, time and a way to save the chain. `ConsensusRuntime` is non-copyable and
pimpl-backed. Its public methods are `start`, `tick`, `on_message`, `outbox`,
`is_validator`, `active`, `height`, `round`, `phase`, `safety_record`, `local_index`,
and static `proposer_index(height, round)` (`(height - 1 + round) % 4`).

Internal state in `Impl`:

- the chain reference, config, copied chain ID/genesis/validator set, local address and
  index;
- `DurableSafetyStore`, `ConsensusStateMachine`, `ConsensusGossipCache`, current
  `ConsensusClock`;
- `aligned`: whether the state machine stands at `chain.height() + 1`;
- `votes`: map `(round, step, validator index) -> VoteMessage` for the current recorded
  height, including the local votes and every received vote;
- `bodies`: map `block hash -> Block` for the current recorded height (cap 16);
- `direct`: map validator index -> newest body that validator itself sent (highest
  `consensus_round`, first one wins ties);
- `pending_commit`: a certificate for the current recorded height waiting for its body;
- `last_cert`: the certificate of the chain tip when known;
- timer key `(height, round, phase)`, deadline in monotonic milliseconds, and
  `stopped`.

### `init()` and `start()`

`init()` checks, with these exact error strings:

- `"the chain is not a protocol-4 chain (it has no validator set)"` if `!chain.protocol4()`
  or `chain.validator_set()` is null;
- `"this node's key is not one of the chain's validators"` if no manifest entry has
  `cfg.public_key`;
- `"the validator key is inconsistent: the public key does not belong to the private
  seed"` if `public_from_private(cfg.key)` is not `cfg.public_key`.

It then constructs `DurableSafetyStore(cfg.safety_path, chain_id, genesis,
local_address, local_index, set)` and `ConsensusGossipCache(chain_id, genesis, set)`,
calls `store->load()` (returning false on a load error), and if the loaded record has
height 0 advances it to `chain.height() + 1`, round 0.

`start(clock)` sets `started_` true only after `init()` succeeds, runs
`reconcile()` in a loop capped at 4096 changes, calls `rebuild_machine_if_ready()`,
logs `consensus: started as validator N at height=H round=R` with optional
` (prevote recorded)` / ` (precommit recorded)` fields and `chain_height=`, and calls
`drive()`. It returns `false` for the init/load checks above; a state-machine or gossip
restore failure during later alignment sets `stopped` and leaves `start()` returning
true (the runtime then refuses messages and its outbox is empty).

### Alignment with the chain (`reconcile()`)

The safety record and the chain can differ after a crash, a sync, or a peer committing
a height this node had not yet applied:

- If `chain.height() < record.height`, the recorded block is not in the chain yet. The
  runtime calls `rebuild_machine_if_ready()` when the chain reaches `record.height - 1`;
  otherwise it waits.
- Once the block at `record.height` is in the chain, the height is decided. If
  `record.height_committed` is false, the runtime obtains the certificate:
  - if `record.height < chain.height()`, it decodes the certificate from block
    `record.height + 1`'s `last_commit_certificate`; failure logs and stops;
  - else if `tip_cert_known()` (a `last_cert` matching the exact chain tip hash), it
    uses that;
  - else it clears `aligned` and waits for a peer's tip certificate.
  It advances the safety record's round to `cert.round` if the certificate round is
  higher, calls `mark_height_committed(cert.votes)` (failure logs/stops), and if
  `record.height == chain.height()` calls `chain.finalize_tip(cert)` (on success
  stores `last_cert = cert`; a failure is ignored without logging or stopping). It
  returns true so the caller loops.
- If `record.height_committed` is true, it calls `store->advance_to(record.height + 1,
  0)`, resets per-height runtime state, rebuilds the machine, logs `consensus: height H
  round 0 started`, and returns true. Failure logs/stops.

`rebuild_machine()` constructs a fresh `ConsensusStateMachine(chain_id, genesis, set,
local_index)`, calls `restore(store->record())`, then
`cache->restore_safety_record(store->record())`; either failure logs, sets
`stopped=true` and `aligned=false`. On success it sets `aligned=true` and calls
`remember_vote()` for the record's stored local prevote and precommit (which also
feeds them into the gossip cache).

### Timers

`timer_expired(state)` keys a timer on `(height, round, phase)`. The first time a key
is seen it sets `timer_deadline_ms = clock.monotonic_ms + phase_timeout(round)` and
returns false; later calls return whether `clock.monotonic_ms >= deadline`.
`phase_timeout(round) = timeout_base_ms * (1 << min(round, 6))`. The timer is not
persisted; after a restart it starts fresh for the restored phase/height/round. A
phase, round or height change produces a new key and therefore a new deadline.

### `step()` and `drive()`

`drive()` runs `step()` at most 256 times and stops at the first false return.
`step()` returns true only when it changed something (so the loop continues). In
order, `step()`:

1. returns false if `stopped`;
2. runs `reconcile()` and returns true if it changed anything;
3. returns false if not `aligned`;
4. clears `aligned` and returns false if `chain.height() + 1 != record.height`;
5. snapshots the state machine (`st`) and safety record (`rec`);
6. applies `pending_commit` if present and `apply_commit()` succeeds;
7. if `st.round > rec.round`, calls `store->advance_to(st.height, st.round)`, restores
   the gossip cache floor from the new record (ignoring its error return), feeds
   current-round votes from the runtime's `votes` map back into the state machine, logs
   `consensus: round R started at height H`, and returns true; a store failure logs and
   stops;
8. computes `expired = timer_expired(st)`;
9. switches on `st.phase`.

Phase behavior in `step()`:

- **`Propose`**: if the local index is the deterministic proposer, calls `try_propose()`
  (returns true on success); otherwise calls `try_accept_proposal()` (returns true on
  success). If neither changed anything and the timer expired, calls
  `machine->on_timeout()` and logs `consensus: propose timeout, round R`, returning
  true.
- **`Prevote`**: if the safety record has no local prevote, tries in order: a valid
  proposal (`st.has_proposal && may_prevote(st.proposal_block)`), the locked block
  (`st.has_locked_block && may_prevote(st.locked_block)`), or nil
  (`may_prevote_nil()`), casting the first one that applies. If none applies, it
  returns false without timing out. Once a local prevote exists, an expired timer calls
  `on_timeout()` and returns true.
- **`Precommit`**: computes `polka = st.has_locked_block && st.locked_round ==
  st.round && !st.precommit_nil`. If `polka` is true but the durable record does not
  already hold the same lock at this round, it collects the current-round non-nil
  prevotes for `st.locked_block` from the runtime vote map, calls
  `store->persist_prevote_proof(proof)` (failure logs/stops), and returns true to loop.
  If the record has no local precommit, it casts the non-nil precommit when `polka &&
  may_precommit(st.locked_block)`, otherwise casts a nil precommit when
  `st.precommit_nil` is true; if neither applies it returns false. Once a local
  precommit exists, an expired timer calls `on_timeout()` (advancing to the next round)
  and returns true.
- **`Commit`**: if there is no `pending_commit`, calls `assemble_commit()`; if that
  succeeds or a certificate was already pending, calls `apply_commit()` and returns its
  result.

`try_propose()`:

- refuses before building when `h >= 2 && !tip_cert_known()` (returns false);
- if the state machine has a valid block whose body is in `bodies`, reuses that body
  and sets `valid_round = st.valid_round`; otherwise builds an empty block on a trial
  copy with `append_block_certified({}, stamp, st.round, cert_bytes, nullptr, nullptr,
  max_ts())`, where `cert_bytes` is the encoded `last_cert` for `h >= 2`, and
  `max_ts() = clock.unix_seconds + chain.max_future_seconds()`. A build failure logs
  `consensus: cannot build a block: <error>` and returns false;
- stores the body in `bodies`, sets `direct[local_index] = hash`, calls
  `machine->accept_proposal(h, st.round, local_index, proposer_index(h, st.round),
  hash, true, valid_round)`; if that call refuses, it logs `consensus: our own
  proposal was refused: <why>` and returns false while leaving the body and `direct`
  entry stored; otherwise it logs `consensus: proposed <short hash> height=...
  round=...` and returns true. An `encode_commit_certificate()` failure for `h >= 2`
  returns false silently.

`try_accept_proposal()`:

- looks up `direct[proposer_index(st.height, st.round)]` and its body; returns false if
  either is absent;
- computes `valid = block_acceptable(body) && body.consensus_round <= st.round`, where
  `block_acceptable()` first requires `block.height == chain.height() + 1` and then
  tests `accept_block(block, max_ts())` on a copy of the chain;
- derives `valid_round` only when `st.has_valid_block && st.valid_block == hash &&
  st.valid_round < st.round` (then it passes `st.valid_round`);
- calls `machine->accept_proposal(st.height, st.round, proposer, proposer, hash, valid,
  valid_round)`; logs either `consensus: proposal <short hash> from validator N
  height=H round=R` or with ` (invalid)` after the hash; a refusal logs `consensus:
  proposal refused: <why>`.

`cast_vote(step, nil, block)`:

- builds a `VoteMessage` with the chain ID, genesis commitment, current height/round,
  step, nil flag, zero hash for nil or the given block, `clock.unix_seconds` and
  `timestamp_nanos = 0`, local address and index;
- signs it with `sign_vote()`; failure logs `consensus: cannot sign a vote` and stops;
- calls `store->persist_vote(vote)` before anything else; failure logs `consensus: the
  safety record refused our vote: <why>` and stops (the vote is never released);
- calls `machine->observe_vote(vote)` (failure logs `consensus: the state machine
  refused our own vote: <why>` and returns false without stopping);
- calls `remember_vote(vote)` and logs `consensus: prevote|precommit <nil or short
  hash> height=H round=R`.

`remember_vote()` stores the vote in `votes` unless the 512 cap is reached for a new
key, and calls `cache->accept_vote(vote, cfg.public_key, ...)`; its result is ignored
after the cache validates the already local vote. `feed_round_votes()` feeds all votes
in `votes` for the machine's current height/round back through `machine->observe_vote()`
and ignores failures (already-known or conflicting votes change nothing).

### Commit assembly and application

`assemble_commit()` creates a `CommitCertificate` for `st.height`, `st.commit_round`
and `st.committed_block`, fills `votes` with the runtime's non-nil precommits for that
round and block in validator index order (`votes_for()`), requires at least
`kCommitCertificateQuorum` votes (fewer returns false silently), validates it with
`validate_commit_certificate()` (failure logs `consensus: assembled certificate is
invalid: <why>` and returns false), and stores it in `pending_commit`. Neither failure
leaves a pending certificate.

`apply_commit()` requires a pending certificate and its body in `bodies`. It checks
`cert.height == chain.height() + 1`, `body.height == cert.height` and `body.hash() ==
cert.block_hash`; mismatch clears `pending_commit` and returns false. It tests
`block_acceptable(body)`; an unacceptable certified block logs `consensus: a certified
block is not acceptable on this chain; refusing to apply it`, clears the pending
certificate and returns false. If the safety record is not already committed for this
height, it advances the record's round to `cert.round` when the certificate round is
higher, then calls `mark_height_committed(cert.votes)`; failures log and return false
without touching the chain. Then:

1. `chain.accept_block(body, max_ts())`; failure logs `consensus: chain refused the
   committed block: <error>` and stops;
2. `chain.finalize_tip(cert)`; failure logs `consensus: finalize_tip: <error>` (does not
   stop);
3. `last_cert = cert`, clears `pending_commit`;
4. calls `cfg.persist_chain` if provided; failure logs `consensus: cannot write the
   chain: <error>` and stops;
5. logs `consensus: committed height=H round=R block=<short hash> finalized=F` and
   returns true.

If the safety record already says this height is committed (for example from an
earlier crash between the record write and the chain write), the mark step is skipped
and the block is still accepted and finalized.

### Message handlers and `outbox()`

`on_message(type, payload, authenticated_peer, clock, why)`:

- refuses when `!started` (`"consensus is not running"`) or `stopped` (`"consensus is
  stopped after a safety persistence failure"`);
- requires `is_validator(peer)` else `"the peer is not one of the chain's validators"`;
- dispatches only vote, certificate and proposal, else `"not a consensus message
  type"`;
- on a handler success calls `drive()`. A message that is merely old, duplicate or not
  for this height returns true; a malformed, conflicting or non-validator message
  returns false.

`on_vote()` decodes the vote, returns true for a different height, a committed record,
or a round below the record's round. It then calls `cache->accept_vote(vote, peer, ...)`
(which validates the sender is a validator, the vote signature/content, stale floors
and duplicate/conflict rules); errors return false. A duplicate returns true. A new
vote is refused with `"too many votes for one height"` if `votes` is at the 512 cap;
otherwise stored under `(round, step, validator_index)`. If `aligned` and the vote's
round is the machine's current round, it is passed to `machine->observe_vote()`; a
rejection is logged as `consensus: vote not used: <why>` but the message still returns
true.

`on_certificate()` decodes and fully validates the certificate against the chain ID,
genesis and validator set. It then handles two cases:

- **Tip certificate:** if `cert.height + 1 == rec.height` or (`cert.height ==
  chain.height()` and `chain.height() >= 1`), it checks the certificate names the exact
  current chain tip (otherwise returns true); if the tip certificate is already known,
  returns true; otherwise calls `chain.finalize_tip(cert)` (failure returns false with
  `"certificate for the tip refused: <error>"`), stores `last_cert`, optionally calls
  `cfg.persist_chain` (the return value is ignored on this path), logs `consensus:
  received certificate for the tip, height=H finalized=F`, and returns true.
- **Current-height certificate:** a certificate for another height returns true. If
  the record already says committed and the chain already has that height, returns
  true. Otherwise it calls `cache->accept_certificate(cert, peer, ...)`; a duplicate
  with a pending certificate returns true; otherwise stores it as `pending_commit` and
  logs the received certificate's height/round/block.

`on_proposal()` refuses a payload larger than `kMaxConsensusProposalBytes`
(`"proposal is larger than the limit"`), parses the block with `parse_block_text()`
(failure returns false), and returns true if `block.height != record.height`. It finds
the sender's validator index by matching the authenticated peer key against the set,
computes the block hash, stores the body if new (refusing a 17th distinct body with
`"too many block bodies for one height"`), and updates `direct[sender]` only when the
sender has no direct body yet or the existing body's `consensus_round` is strictly
lower than this block's. It logs the received block and returns true.

`outbox()` returns an empty vector when not started or stopped. Otherwise it returns,
for the same set every time:

1. proposal messages for every body whose `block_to_json()` text is at most
   `kMaxConsensusProposalBytes`, with the current proposer's `direct` body first (when
   aligned) and the remaining `bodies` after it;
2. vote messages for every vote in `votes` whose encoding succeeds;
3. a certificate message for `pending_commit` if present, then for `last_cert` if
   present.

The runtime does not call `should_forward_vote()` or `should_forward_certificate()`;
`taznode` sends this whole outbox to each connected validator peer after sync/relay.

### Public status

`started_` is set once `start()` passes init. `height()`/`round()` return the safety
record's values when started, else 0. `phase()` returns the state machine's phase when
started and aligned, else `Propose`. `safety_record()` returns the live record when
started, else an empty static record. `active()` returns `started_` (not whether the
runtime has stopped on a fault); `is_validator()` checks the set. A stopped runtime has
`active() == true` but returns no outbox messages and refuses `on_message`.

## Node integration in `taznode`

### Options and validation

| Option | Rule |
|---|---|
| `--consensus-peer <ipv4>:<port>` | repeatable; validated by `is_ipv4_address()` and port parsing; each becomes an outbound dial target |
| `--consensus-timeout-ms <n>` | at most once; decimal amount `100..60000`; default `3000` |
| `--consensus-state <path>` | at most once; default `<chain file>.consensus` |

Any of the three sets `consensus_flags`. When set, all of these checks apply, each a
usage error (exit 2):

- `--serve` must be present (`"--consensus-peer, --consensus-timeout-ms and
  --consensus-state only mean something with --serve"`);
- the chain must be protocol 4 (`"the consensus options need a protocol-4 chain (one
  made with --validators); this chain has no validator set"`);
- TLS must be off (`"the consensus options cannot be combined with TLS yet"`);
- `--produce-every` must be off (`"--produce-every and the consensus options are
  different ways to make blocks; pick one"`);
- each peer spec must parse as `<IPv4 address>:<port>`; each timeout in range.

Separately, on every protocol-4 chain, one-shot production and `--produce-every` are
refused before mode dispatch (exit 3) with `"protocol-4 blocks must be produced through
the validator consensus runtime; one-shot production and --produce-every are refused"`.
Protocol-3 serve behavior is unchanged and prints nothing about consensus.

### Validator seat and runtime creation

Before the network starts, `--identity` is read and its key consistency checked.
For a protocol-4 chain with `--serve`:

- if the identity public key is not one of the chain's validators:
  - with consensus flags, usage error `"the consensus options need --identity with the
    key of one of the chain's validators"` (exit 2);
  - without them, stderr note `taznode: note: this is a protocol-4 chain and this node
    has no validator key (--identity); it syncs but takes no part in consensus`;
- if the identity key is a validator (whether or not consensus flags were given), the
  node creates a `ConsensusRuntime` with:
  - `safety_path` = `--consensus-state` or `chain_file + ".consensus"`;
  - `key`/`public_key` from `--identity` (`--key-file` is not used for consensus);
  - `timeout_base_ms` = parsed timeout or 3000;
  - `persist_chain` = `save_chain_json(chain, chain_file, error)`;
  - `log` = stdout lines prefixed `taznode: `.
  Calls `start(consensus_clock(), &why)`; a failure prints `taznode: cannot start
  consensus: <why>` and exits 3. The clock is
  `{steady_clock milliseconds since epoch, now_seconds()}`.

The root `OPEN-DECISIONS.md` states that the safety file is the validator's
anti-double-sign record and must not be deleted while the chain lives.

### Serve loop: ticking, dialing, listening

When a consensus runtime exists:

- the listener uses backlog 16 and requests reuse-address (ignored on Windows);
- unless `--max-peers` is given, the node stays unlimited (same as a block-producing
  node);
- each serve-loop wait also wakes for `next_consensus_tick`; a tick calls
  `consensus->tick(clock)` under the exclusive chain lock;
- the loop then tries each configured `--consensus-peer` whose `next_dial` time is due:
  `connect_to(address, port, socket)`, wrap in `PlainTransport`, call `handle_peer(
  transport, true, now + 3 seconds, address)`, then set `next_dial = now +
  (dial_ok ? 200 ms : 1000 ms)`, and call `consensus->tick(clock)` again under the
  exclusive chain lock;
- after each tick pass, `next_consensus_tick = now + 50 ms`;
- the serve loop is single-threaded for chain writes: a peer exchange runs to
  completion before the next tick, so long exchanges delay consensus ticks.

Inbound connections pass the inbound authentication deadline (`now + 10 seconds`), and
if the node has a consensus runtime it uses dedicated limiters: `PeerRateLimiter` with
600 attempts per window and 50 failures before cooldown for source IPs, and
`AuthenticatedPeerSyncLimiter` with 600 attempts per window for proven keys. A peer is
a consensus peer only when `consensus` exists, its identity key was proven on this
connection, and the key is one of the validators. Only such a peer gets the consensus
exchange and only such a peer's messages are passed to `consensus->on_message()`.

### Consensus exchange after sync/relay

`handle_peer()` performs the authenticated hello/auth handshake, then block sync, then
`relay_transactions()`, which calls `relay_transactions_only()` (transaction relay)
followed by `consensus_exchange()`. The safe-sync paths (already in sync, send blocks,
receive blocks, fork resolution) all end through `relay_transactions()`, so a
validator-to-validator connection always reaches the consensus exchange once per
connection exchange.

`consensus_exchange()`:

- does nothing if the peer is not a consensus peer;
- uses one 10-second deadline for the exchange;
- sends every `consensus->outbox()` message with `send_message()`, then an empty
  `kMsgConsensusEnd`;
- receives up to 256 messages: `kMsgConsensusEnd` ends the batch; any other message is
  passed to `consensus->on_message(type, payload, peer_key, consensus_clock(), &why)`
  under the exclusive chain lock; a refusal prints `taznode: consensus message
  refused: <why>` and fails the connection; a 257th message prints `consensus peer sent
  too many messages` and fails;
- the connector (`we_speak_first`) sends first then receives; the accepter receives
  first then sends. This lets either side deliver what it has without waiting for the
  other to send first.

If the connection never reaches consensus (non-validator peer, no proven identity, or
protocol-3), the exchange is skipped and the ordinary sync/relay behavior remains.

## Tests

| File | What it covers |
|---|---|
| `tests/test_consensus_runtime.cpp` | seven in-process test functions over four simulated validators, each with its own chain and safety file, exchanging `outbox()` bytes through `on_message()`. 1) all four commit three heights with identical tips, no refused messages, no `persist_chain` before the safety record says committed, `finalized_height() >= 2`, safety height >= 3. 2) validator 0 never starts (it is height 1 round 0 proposer); validators 1–3 still commit height 3 and agree, with block 1's `consensus_round >= 1`. 3) restart sweep kills/restarts a validator at many cut points: the safety position `(height, round, sequence)` never goes backward, a released prevote/precommit is never replaced, a committed marker is preserved, and the network reaches height 4 agreeing. 4) a proposal counts only from the proposer itself; a relayed block is stored but a validator waits for timeout and prevotes nil. 5) refusals: outsider sender, garbage vote/proposal/certificate bytes, unknown message type, and a correctly signed vote for another chain. 6) a vote-persist failure (safety destination replaced by a directory) leaves no prevote in outbox and stops the runtime (`on_message` then reports `stopped after a safety persistence failure`); the stopped runtime has an empty outbox and the other validators progress. `main()` runs the seven functions but prints `all passed (6 cases)`. |
| `tests/test_consensus_safety.cpp` | `s01`–`s13` cover the durable store (separate prevote/precommit, conflicting replay, old height/round, restart restore, lock/unlock proof, corrupt/truncated/wrong-chain/wrong-validator/missing record, write failure/post-write fault, two instances, commit restart and next-height gate). `sm01`–`sm04` cover this part's state machine: propose/prevote/precommit/commit transitions and idempotent retransmission; wrong proposer and invalid proposal; timeout advancement requiring local vote and late polka not revising a nil decision; current-round polka lock and prior valid-round proof controlling local prevote. |
| `tests/test_node_consensus.cpp` | real `taznode` processes: 1) four processes on one protocol-4 chain, each given its seat only through `--identity`, each dialing the later validators with `--consensus-timeout-ms 1000`, all reach height >= 3, log received prevotes and precommits from peers and `peer identity=`, load chain files with `finalized_height() >= 2`, non-empty certificates from height 2, and agree on hashes 1..common. 2) POSIX-only restart (`#ifndef _WIN32`): kill node 3 with SIGKILL after height 2, restart on the same files, require start position `(height, round)` at or after its prior position, require it to commit again above its previous highest height, log receipt of a tip certificate, never release two different votes for the same step/height/round across the kill, and agree with node 0 on hashes. 3) protocol-3 unchanged: consensus flags are refused (exit 2) and file unchanged; plain protocol-3 serve exits 0 and its log contains no `consensus`. |
| `tests/test_consensus_gossip.cpp` | `g01`–`g11` cover the gossip cache used by the runtime: authenticated validator sender, vote content/signer mismatch, relay of another validator's vote, duplicate/loop suppression, conflicting vote/certificate rejection, malformed/oversized payloads, chunk rejection, unknown message skipping, safety-record floor/restart, duplicate skip limit, committed-block survival, half-mesh relay and non-validator refusal. The dedicated `receive_consensus_gossip()` reader is tested here; `taznode` uses `recv_message()` directly with its own exchange loop. |
| `tests/test_consensus_vote.cpp`, `tests/test_consensus_validator_set.cpp`, `tests/test_consensus_certificate.cpp` | primitive validation, signing bytes, encodings and block metadata (listed in detail in part 7): vote round-trip/signing/field binding/canonical bounds/nil canonical form; four-validator set encode/decode/hash/order/commitment; certificate quorum/duplicates/mixed fields/canonical bounds/block hash metadata. |
| `tests/test_chain_finality.cpp`, `tests/test_chain_p4_simulation.cpp`, `tests/test_chain_genesis_validators.cpp` | chain acceptance and finality hooks the runtime calls: protocol-3 unchanged, validator-set rules, parent-certificate gate, `finalize_tip` and truncation guards, replay/load checking, cached protocol-4 chain simulation with adversarial blocks and periodic save/load (including the known in-memory tip-certificate reload gap), genesis commitment/file round trip and tamper refusal. |

The project's own status notes add two caveats: `docs/DESIGN-CONSENSUS.md` says the
Slice-8 delayed-validator fault-injection work (PR #222) is open and reported failing,
and `docs/CHAIN-REQUIREMENTS.md` records `tests/test_node_consensus_tests.cpp` (the
file in this tree is `tests/test_node_consensus.cpp`) as still flaky and says consensus
under restart is not fully proven; those notes were measured at earlier commits and are
reported here rather than re-measured.

## Where consensus meets the rest of the system

- **Finality primitives (part 7):** vote/certificate encoding and validation,
  validator-set hash, durable safety record format and gossip cache details are defined
  there. The runtime consumes them through the public APIs; for example it never
  constructs or reads safety-record bytes itself, and it relies on `persist_vote()`,
  `persist_prevote_proof()`, `mark_height_committed()` and `advance_to()` for its
  ordering guarantees.
- **Block and chain (parts 4 and 6):** a proposal is built on a trial copy through
  `append_block_certified()`, then accepted through the same `accept_block()` checks as
  any peer block. `finalize_tip()` records the tip's own certificate in memory; the
  nested-parent certificate is in the next block's `last_commit_certificate`.
- **Chain file (part 5):** `persist_chain` calls `save_chain_json()` after a commit and
  after a received tip certificate. The chain file stores the validator manifest and
  protocol-4 metadata, but not the tip's own certificate; the runtime's `last_cert` is
  memory only.
- **Network (node/network parts):** consensus uses message types 10–13 over the
  existing framed transport. Votes and certificates are single-frame and size checked
  in `net.cpp`; proposals are export-JSON blocks capped at 1 MiB by the runtime and can
  use the existing chunked framing when larger than one frame. The authenticated peer
  key from the connection handshake is the sender identity passed to the runtime.
- **Node loop:** `taznode --serve` owns the only production integration: seat from
  `--identity`, safety file next to the chain file by default, 50 ms ticks, outbound
  validator dials, exchange after sync/relay, and dedicated rate limits/listener
  settings. One-shot and `--produce-every` block production are refused on protocol-4
  chains.
- **Persistence and API:** `taznode`'s mempool and `POST /tx` are not wired into
  consensus blocks; protocol-4 consensus blocks are empty. A consensus-mode `--serve`
  node also cannot start the HTTP API in this build: `--api` with `--serve` requires
  `--produce-every`, and protocol-4 production is refused.
- **Status/design notes:** `docs/DESIGN-CONSENSUS.md` records the intended CometBFT
  v0.40.0 semantics, slices and operational boundary; root `OPEN-DECISIONS.md` records
  the decisions taken for the node loop; `docs/CHAIN-REQUIREMENTS.md` records evidence
  and open rows.

## What this part does not cover

- Byte layouts, magic/version fields, signing-byte construction, validator-set
  encoding/hash details, certificate encoding details, safety-record binary layout and
  checksum, and gossip-cache internals: part 7.
- Transaction shape/signing/state rules: parts 2 and 3.
- Block fields/hash/size limits: part 4.
- Chain-file grammar/loader/saver details: part 5.
- Chain object internals, fork choice and rollback: part 6.
- General peer handshake, TLS, sync framing, tx relay, HTTP API and the rest of the
  `taznode` CLI: the node/network parts.
- A formal safety/liveness proof, cross-machine consensus, partition behavior, or
  TLS-enabled consensus: not implemented or not verified here.

## Observations and known gaps (recorded without guessing intent)

- **Local development capability, not public readiness.** `docs/DESIGN-CONSENSUS.md`
  states consensus mode refuses TLS, protocol-4 consensus blocks are empty, deep
  multi-block fork reorganization is not implemented, a reproducible cross-machine
  validator run with consensus and TLS has not been established, four local processes
  are not four independent administrative operators, and the prototype must not be
  described as a public testnet or mainnet. Those are status statements from the
  project's design document.
- **Empty consensus blocks.** `try_propose()` calls
  `append_block_certified({}, ...)` with an empty transaction list and no producer key.
  `docs/CHAIN-REQUIREMENTS.md` lists mempool transactions inside consensus blocks as
  open and states a consensus node does not take transactions.
- **Proposer rotation is not the F7 slot rule.** Source `proposer_index()` is
  `(height - 1 + round) % 4`; it has no timestamp/slot input and no skipped-slot
  calculation. `docs/DESIGN-CONSENSUS.md` Slice 4 describes an F7 round-0 base with
  skipped slots then a round offset; root `OPEN-DECISIONS.md` records the implemented
  rule as a simple rotation and says replacing it is open. Round skipping is also not
  implemented: a lagging validator advances rounds only by its own timeouts.
- **Combined producers and validators are not verified here.** If a protocol-4 chain
  also has a producer list, `append_block_certified()` refuses null producer keys with
  `"this chain has producers: the block must be signed"`. The runtime's proposal path
  passes nullptr for both producer keys, so a chain with both a validator set and
  producers would fail to build proposals; the tests reviewed build protocol-4 chains
  without producers. This combination is not verified.
- **Timeout formula differs from the design text.** Source computes
  `timeout_base_ms * 2^min(round, 6)` without a 96-second cap. With the default base
  3000 ms the per-phase values are 3, 6, 12, 24, 48, 96, then 192 seconds for round 6
  and later; with a non-default base (CLI allows 100..60000) the maximum is
  `64 * base`. `docs/DESIGN-CONSENSUS.md` Slice 4 specifies `min(3 * 2^round, 96)`
  seconds, which is 96 seconds from round 5 onward. The implementation caps the
  exponent, not the duration.
- **Proposals are unsigned and `valid_round` is not on the wire.** The runtime header
  says proposals are not signed yet (see `OPEN-DECISIONS.md`), and root
  `OPEN-DECISIONS.md` says a proposal counts only when the proposer itself sent it and
  signed proposals are open. A proposal message carries only the block export JSON;
  the receiver derives `valid_round` from its own state (valid block hash and
  `valid_round < round`). A relayed block is stored in `bodies` but not treated as the
  proposer's proposal.
- **Tip finality is still held in memory.** `tip_certificate_` in `Chain` and
  `last_cert` in the runtime are not in the chain file. Root `OPEN-DECISIONS.md`
  describes the runtime closing the restart gap at run time: a restarted validator
  receives its tip's certificate from peers, calls `finalize_tip()`, and until then
  does not propose at height >= 2 because `try_propose()` requires `tip_cert_known()`.
  Storing the tip certificate in the file remains an open option. Also, the
  tip-certificate path in `on_certificate()` calls `cfg.persist_chain` but ignores its
  return value, while the commit path stops the runtime on a persist failure.
- **Restart coverage is split.** `tests/test_node_consensus.cpp` wraps its restart test
  in `#ifndef _WIN32`; the in-process restart sweep in
  `tests/test_consensus_runtime.cpp` runs on the test platform. `docs/CHAIN-REQUIREMENTS.md`
  records the real-process test as flaky and restart consensus as not fully proven at
  its measured commit; that is not re-measured here.
- **Fault-injection and partition work is open.** `docs/DESIGN-CONSENSUS.md` reports
  Slice 8's delayed/faulty-validator suite (PR #222) as open and its delayed-validator
  scenario as failing, not passed. Two unavailable validators halting finality,
  partitions and healing, delayed/reordered messages, and separate-machine runs are
  listed as not yet written in `docs/CHAIN-REQUIREMENTS.md`; only one silent validator
  (in-process) and round change are tested.
- **Gossip forwarding is not what the node uses.** `ConsensusRuntime` uses the gossip
  cache for validation/dedup and floor restoration; `outbox()` returns all current
  bodies, votes and certificates and `taznode` sends that whole batch to each validator
  peer. The cache's `should_forward_*` helpers and the dedicated
  `receive_consensus_gossip()` reader are covered by `test_consensus_gossip.cpp` but are
  not called from the runtime/node exchange.
- **Remote votes are not persisted.** `DurableSafetyStore` stores the local prevote and
  precommit, lock/valid state and commit marker; the state machine restores only those
  local votes plus lock/valid/commit fields. Other validators' current votes are
  repopulated from peers' outbox messages after reconnect.
- **One connection carries both directions.** The node help text and root
  `OPEN-DECISIONS.md` say each consensus connection carries both directions and each
  pair should be listed on one side only; two validators dialing each other at the same
  moment wait on each other up to the 3-second dial deadline. This is an operational
  constraint, not a test assertion in this part.
- **Listener reuse and dedicated limits.** The consensus node requests listener
  reuse-address (ignored on Windows), uses backlog 16, and replaces the ordinary peer
  rate limiter with 600-attempt/60-second budgets per source/IP and proven key with a
  50-failure IP cooldown. The node tests exercise the localhost path; wider exposure is
  not verified here.
- **Paper-trail caveats.** `docs/DESIGN-CONSENSUS.md`'s status header says it was
  reviewed at `1f5b96d`; `docs/CHAIN-REQUIREMENTS.md` statuses were measured at
  `6e7c2a7`; root `OPEN-DECISIONS.md` records decisions at the time of the consensus
  loop. This document records the source and tests present on this branch; it does not
  claim a fresh pass of every test on current `main`.
