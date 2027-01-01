# Tazvera Chain — architecture, part 6 of 100: chain and fork choice

This is the sixth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not
a plan. Part 1 is the map; part 2 is the transaction; part 3 is the state; part 4 is the
block; part 5 is the chain file; this part is the room called "chain and fork choice".

`Chain` is the in-memory chain object. It owns the vector of accepted blocks, the two
genesis accounts, the optional producer list and slot length, the optional protocol-4
validator set, the optional tip certificate, and the current `State`. It creates genesis,
enforces the producer/validator manifest, appends locally produced blocks, verifies and
accepts blocks produced elsewhere, decides between two competing chains, and rolls a chain
back to an earlier height so a fork choice can be acted on. The type is in
`include/taz/chain.hpp`; the implementation is `src/chain.cpp`; the comparison rule is
`choose_chain()` in `include/taz/fork.hpp` and `src/fork.cpp`; the node's use of both is in
`tools/taznode/main.cpp`.

The rule in `include/taz/fork.hpp` is stated plainly: the tie-break is deterministic, **not
consensus**. It makes two nodes that see the same pair of chains pick the same one; it gives
no security and no finality, and the code comments say calling it consensus would be a lie.
Protocol-4 certificates and finality checks are wired into `Chain`, but their mechanics and
voting rules belong to part 7; this part covers only where the chain object stores and
exposes them, and how they constrain rollback.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/chain.hpp` | `ChainResult`, `NO_TIMESTAMP_LIMIT`, `MIN_SLOT_SECONDS`, `MAX_SLOT_SECONDS`, the four `genesis_commitment_of()` overloads, and the complete `Chain` API and fields |
| `src/chain.cpp` | genesis creation, `genesis_commitment()`, `expected_producer()`, `max_future_seconds()`, `prepare_block()` / `commit_block()`, `append_block()`, `append_block_signed()`, `append_block_certified()`, `validate_block()`, `accept_block()`, `set_producers()`, `adopt_producer_set()`, `set_validator_set()`, `truncate_to()`, `finalized_height()`, `finalize_tip()` |
| `include/taz/fork.hpp`, `src/fork.cpp` | `ForkChoice`, `ForkDecision`, `choose_chain()` |
| `include/taz/block.hpp`, `src/block.cpp` | `Block` fields and `hash()`; the block rules themselves are part 4 |
| `include/taz/state.hpp`, `src/state.cpp` | `State`, `begin_block()` and `apply()`; the state rules are part 3 |
| `include/taz/types.hpp` | `Amount`, `Hash32`, `Address`, `PubKey`, `PrivKey`, `Signature`, `PROTOCOL_VERSION`, `CHAIN_ID`, `MAX_BLOCK_TXS` |
| `include/taz/consensus_validator_set.hpp`, `src/consensus_validator_set.cpp` | `ValidatorSetManifest`, `validate_validator_set()`, `validator_set_hash()` |
| `include/taz/consensus_certificate.hpp`, `src/consensus_certificate.cpp` | `CommitCertificate`, `validate_protocol4_block_metadata()`, `validate_commit_certificate()` |
| `tools/taznode/main.cpp` | peer sync, the equal-height fork exchange, candidate construction by `truncate_to()`, `choose_chain()`, persistence of the winner, and re-submission of the abandoned block's transactions |
| `tests/test_fork.cpp`, `tests/test_core.cpp`, `tests/test_producer.cpp`, `tests/test_producer_slots.cpp`, `tests/test_chain_finality.cpp`, `tests/test_chain_p4_simulation.cpp`, `tests/test_chain_genesis_validators.cpp`, `tests/test_hardening91.cpp`, `tests/test_peer_limits.cpp` | the tests listed under "Tests" at the end |

Constants used by this part:

| Name | Value | Where used |
|---|---|---|
| `PROTOCOL_VERSION` | `3` | `Block` default protocol; a chain with no validator set accepts only protocol-3 blocks; the value hashed into every genesis commitment |
| `CHAIN_ID` | `"tazvera-local-prototype-v1"` | `Block` default chain ID; checked by `verify()`; hashed into the genesis commitment; part of the block-signing message |
| `NO_TIMESTAMP_LIMIT` | `INT64_MAX` | default `max_timestamp` for production and acceptance; used by `truncate_to()` replay so history has no wall-clock bound |
| `MIN_SLOT_SECONDS` / `MAX_SLOT_SECONDS` | `4` / `86400` | allowed nonzero producer-slot length |
| `MAX_BLOCK_TXS` | `7000` | checked in `Chain::execute()` |
| producer count | `1..64` | hard-coded in `set_producers()` / `adopt_producer_set()`; the zero address and duplicates are refused |
| future drift | `120` s without slots; `min(120, slot_seconds / 4)` with slots | `Chain::max_future_seconds()`, used by callers to compute the `max_timestamp` bound |
| empty-chain height | `0` | `Chain::height()` returns `0` when `blocks_` is empty |
| empty genesis commitment | 32 zero bytes | `Chain::genesis_commitment()` returns `Hash32{}` when fewer or more than two genesis balances are recorded |

## The chain object

`Chain` holds:

- `blocks_`: block 0 (genesis) and every accepted block in height order;
- `genesis_balances_`: both genesis accounts and their balances, in the order given to
  `init_genesis()`, including a zero balance;
- `producers_`: the ordered producer list (empty means the chain does not use producer
  signatures);
- `slot_seconds_`: `0` for pure height round robin, otherwise the slot length declared at
  genesis;
- `validators_`: an optional `ValidatorSetManifest`. Its presence is what makes the chain a
  protocol-4 chain (`protocol4()` returns `validators_.has_value()`, `validator_set()`
  returns a pointer or `nullptr`);
- `tip_certificate_`: an optional `CommitCertificate` for the current tip, set only by
  `finalize_tip()` and held in memory;
- `state_`: the state at the tip.

Accessors return read-only views: `blocks()`, `state()`, `genesis_balances()`, `producers()`,
`height()`, `slot_seconds()`. `height()` is `blocks_.empty() ? 0 : blocks_.back().height`.

`Chain` has no cached chain hash and no separate history table. The tip hash is recomputed
by `Block::hash()` from the tip block; block links are the `previous_hash` fields.

## Genesis creation and the commitment

### The three `init_genesis()` overloads

1. **Two accounts only.** `init_genesis(first, first_balance, second, second_balance)`:
   - refuses if `blocks_` is not empty or `first == second`;
   - refuses if `second_balance > max(Amount) - first_balance` (the two balances must fit
     together in `uint64_t`, not merely each separately; the exact `uint64_t` maximum is
     legal);
   - builds `genesis_state` with `set_balance()` for both addresses (a zero balance is
     recorded in `genesis_balances_` even though the state treats a zero-balance account as
     absent);
   - creates block 0 with `height = 0`, `timestamp = 0`, `state_root = genesis_state`,
     and `previous_hash = genesis_commitment_of(first, ..., second, ...)` under domain
     `TAZVERA-GENESIS-V2`;
   - records both balances in `genesis_balances_` in call order;
   - leaves block 0's default `protocol_version = 3` and `chain_id = CHAIN_ID`.
   No `slot_seconds_` or `validators_` is set.

2. **With producers.**
   `init_genesis(first, first_balance, second, second_balance, producers)`:
   - an **empty** producer list delegates to the two-account overload, so the commitment is
     byte-for-byte the V2 value;
   - a non-empty list checks `!blocks_.empty() || first == second`, the balance overflow,
     then calls `set_producers(std::move(producers))` (which validates non-empty,
     at most 64, non-zero, distinct), then builds state and block 0 with
     `previous_hash = genesis_commitment_of(..., producers_)` under `TAZVERA-GENESIS-V3`.
   The checks run before state/block assignment, so a refused genesis leaves `blocks_` empty
   and `producers_` unchanged.

3. **With producers and slots.**
   `init_genesis(first, first_balance, second, second_balance, producers, slot_seconds)`:
   - if `slot_seconds != 0`, refuses when `slot_seconds < MIN_SLOT_SECONDS`,
     `slot_seconds > MAX_SLOT_SECONDS`, or `producers` is empty;
   - calls the producer overload, which handles `slot_seconds == 0` (including an empty
     producer list) exactly as V2 or V3;
   - sets `slot_seconds_` and recomputes block 0's `previous_hash = genesis_commitment()`,
     which now selects domain `TAZVERA-GENESIS-V4` because `slot_seconds != 0` and the
     producer list is non-empty.

A refused genesis leaves the object with no blocks and no accounts (tested in
`test_core.cpp` for duplicate addresses, overflow and a second genesis call, and in
`test_producer_slots.cpp` for out-of-range slots and slots without producers).

### `genesis_commitment()` and the four domains

`Chain::genesis_commitment()` returns 32 zero bytes if `genesis_balances_.size() != 2`.
Otherwise it calls the widest `genesis_commitment_of()` overload with both recorded
balances, `producers_`, `slot_seconds_`, and, when `validators_` is set, the
`validator_set_hash(*validators_)`; otherwise `std::nullopt`.

The hashed byte layout of `genesis_commitment_of()` is:

1. Domain string, chosen in this order:
   - `validator_set_hash` present -> `TAZVERA-GENESIS-V5` (regardless of producers/slots);
   - else `slot_seconds != 0` and producers non-empty -> `TAZVERA-GENESIS-V4`;
   - else producers empty -> `TAZVERA-GENESIS-V2`;
   - else -> `TAZVERA-GENESIS-V3`.
2. `CHAIN_ID` bytes, then one `0x00` byte.
3. `PROTOCOL_VERSION` as a 4-byte big-endian integer.
4. The two accounts sorted by address ascending (so call order cannot matter): each 20-byte
   address followed by its 8-byte big-endian balance. Zero balances are included.
5. Extra fields by domain:
   - V2: nothing;
   - V3: 4-byte big-endian producer count, then each 20-byte producer address in list order
     (order is the round-robin schedule and therefore matters);
   - V4: the V3 producer block, then the 4-byte big-endian `slot_seconds` (nonzero);
   - V5: a fixed-shape tail — 4-byte big-endian producer count (`0` is allowed), the
     producers in order, 4-byte big-endian `slot_seconds` (`0` means off), then the 32-byte
     validator-set hash. The V5 layout is always fixed-shape even when there are no
     producers or slots.
6. `SHA-256` of all the bytes.

Block 0 stores the commitment in its `previous_hash` field (genesis has no predecessor).
Because block hashes include `previous_hash`, the commitment is covered by block 0's hash
and inherited by every later block through the chain of hashes. The known-answer tests in
`test_producer_slots.cpp` (`t00_known_answers`) compute V2, V3 and V4 by hand and compare;
`test_chain_genesis_validators.cpp` checks that V5 changes when the validator set changes
and agrees with block 0's `previous_hash`.

## Manifest mutation: producers, slots and validators

### `set_producers(producers)`

Allowed only once and only before the first non-genesis block. Checks, in order:

1. `producers_` already non-empty -> `"the producer set is already set"`;
2. `blocks_.size() > 1` -> `"the producer set must be set before the first block"`;
3. empty list -> `"the producer set cannot be empty"`;
4. more than 64 entries -> `"too many producers"`;
5. zero address -> `"a producer cannot be the zero address"` (checked against every entry);
6. duplicate address -> `"the same producer is listed twice"`.

On success it stores the list. If the chain already has exactly block 0 and both genesis
balances recorded, it recomputes `blocks_[0].previous_hash = genesis_commitment()` so block
0 commits the new producer list. This is the path `init_genesis()` uses for the producer
overload, and the path `t01_set_producers_rules` / `t02_round_robin` use after a plain
genesis.

### `set_validator_set(manifest)`

Allowed only once, only while the chain has exactly block 0. Checks, in order:

1. empty chain -> `"genesis is not initialized"`;
2. `blocks_.size() != 1` -> `"the validator set can only be set before the first block"`;
3. already set -> `"the validator set is already set and never changes"`;
4. `validate_validator_set(manifest, &why)` fails -> `"invalid validator set: " + why`.

On success it stores `validators_`, sets block 0's `protocol_version = 4` and
`validator_set_hash = validator_set_hash(manifest)`, and recomputes block 0's
`previous_hash = genesis_commitment()`, which now uses `TAZVERA-GENESIS-V5`. There is no
later update path; the set is genesis input, not on-chain governance.

### `adopt_producer_set(producers)`

A loader-style path that derives a producer set from blocks already in the chain. It
refuses if `producers_` is already set, if the list size is not `1..64` (`"bad producer set
size"`), on the zero address, and on duplicates. It then checks every non-genesis block:
block at height `h` must have `b.producer == producers[(h - 1) % producers.size()]`, else
`"a block names a producer the round robin does not expect"`. Only then does it assign
`producers_`. It does not rewrite block 0's `previous_hash`.

In the code read for this part, `adopt_producer_set()` has no callers in production code or
tests (only declaration, definition and documentation references), so its behaviour is
recorded from the source and not exercised here.

## Producer schedule, slots and the signing message

### Which producer may make a block

`producer_index(height, parent_ts, ts, slot_seconds, n)` returns:

- `skips = 0`; if `slot_seconds != 0`, `height > 1`, and `ts > parent_ts`, then
  `skips = (uint64_t(ts) - uint64_t(parent_ts)) / slot_seconds` (unsigned arithmetic, so
  the difference is exact across the signed range);
- index `((height - 1) % n + skips % n) % n`.

Consequences:

- With no slots (`slot_seconds == 0`), it is pure round robin by height: block 1 is
  `producers[0]`, block `h` is `producers[(h - 1) % n]`, independent of timestamps.
- With slots, each full slot elapsed between the parent's timestamp and the candidate
  block's timestamp moves the turn forward by one producer, starting from the height-based
  index.
- Height 1 never skips: genesis is stamped `0`, there is no real parent time, and the code
  guards `height > 1`. `expected_producer()` at height 1 is always `producers[0]` even for a
  huge requested timestamp (`t03_schedule`).
- A candidate timestamp not strictly greater than the parent contributes zero skips (and is
  refused later by the timestamp rule anyway).

`expected_producer(timestamp)` returns the zero address if `producers_` is empty;
otherwise it sets `parent` to the tip timestamp (`0` if no blocks) and indexes using
`height() + 1` and the current chain's `slot_seconds_` and producer count.

`max_future_seconds()` returns `120` without slots, otherwise
`min<std::int64_t>(120, slot_seconds_ / 4)`. Because the minimum slot is 4, the allowance is
always at least one second with slots. Callers pass `now + max_future_seconds()` as
`max_timestamp`; the chain itself stays deterministic and never reads a clock.

### Producer signatures

If `producers_` is empty, a block must have all three producer fields zero
(`producer`, `producer_pubkey`, `producer_signature`); a block claiming a producer is
refused with `"this chain has no producer set, so a block must not claim a producer"`.

If `producers_` is non-empty, `verify()` checks:

1. `block.producer` equals the producer expected for the block's height and timestamp;
2. `address_from_pubkey(block.producer_pubkey) == block.producer`;
3. `block.producer_signature` verifies over `block_signable(block.chain_id, block.height,
   block.hash())`.

`block_signable()` in `src/chain.cpp` builds the domain string `TAZVERA-BLOCK-SIG-V2`, the
chain ID bytes, one `0x00` byte, the height as 8-byte big-endian, and the 32-byte block hash.
The signing message therefore binds the signature to the chain ID, the height and the block
hash directly. Producer fields are deliberately not part of `Block::hash()`, so adding them
did not change earlier block hashes.

## Building, verifying and accepting blocks

This is the chain-side workflow; block shape and hashing are part 4. The exact order here
matters because it determines which error a caller sees and whether state was touched.

### Local production

`prepare_block(transactions, timestamp, max_timestamp, out, next_state)` is `const` and does
not mutate the chain:

1. refuses an empty chain with `"genesis is not initialized"`;
2. refuses when the tip height is `UINT64_MAX` (`"chain height exhausted"`, to prevent wrap);
3. checks the timestamp with `check_timestamp()`: must be strictly greater than the tip
   timestamp (`"block timestamp must be strictly greater than the previous block"`) and at
   most `max_timestamp` (`"block timestamp is too far in the future"`);
4. copies `state_` into a candidate state;
5. calls `execute()` for height `tip + 1`: refuses more than `MAX_BLOCK_TXS`
   (`"too many transactions in block"`), calls `candidate.begin_block(height)` once, then
   applies each transaction in order; a failure becomes `"tx <i>: <state error>"`;
6. fills the block's `height`, `previous_hash = tip.hash()`, `timestamp`, `transactions`
   and `state_root`; the block keeps default `protocol_version` and `chain_id` unless the
   caller sets them;
7. returns the prepared block and candidate state. A failure leaves `state_` and `blocks_`
   untouched.

`commit_block(block, next_state)` moves the state, pushes the block, and resets
`tip_certificate_` (it belonged to the old tip).

- `append_block(txs, ts, max_ts)` refuses any protocol-4 chain with `"a protocol-4 block
  needs a commit certificate for its parent: use append_block_certified"`, otherwise
  prepares and commits.
- `append_block_signed(txs, ts, producer_key, producer_pubkey, max_ts)` refuses protocol-4
  chains with the same message, refuses chains with no producer set (`"this chain has no
  producer set"`), and checks the key's address against `expected_producer(ts)` (`"this key
  is not the producer expected for the next height and time"`). It then prepares the block,
  fills the producer fields, signs the block hash with `block_signable()`, refuses a failed
  signature (`"the block could not be signed"`), and only then commits. There is no ordering
  in which a block is committed but unsigned.
- `append_block_certified(txs, ts, round, last_commit_certificate, producer_key,
  producer_pubkey, max_ts)` refuses a protocol-3 chain (`"this is a protocol-3 chain: use
  append_block"`), prepares the block, sets `protocol_version = 4`, `consensus_round`,
  `validator_set_hash`, and `last_commit_certificate` to the supplied bytes. If the chain has
  producers, both key pointers are required (`"this chain has producers: the block must be
  signed"`), the key must match `expected_producer(ts)` (`"this key is not the producer
  expected for the next height and time"`), and the block is signed. The finished block is
  then passed through `accept_block()` with the same `max_timestamp`; it is held to the same
  rules as a block from a peer. A refused block leaves the chain unchanged.

### Verification and acceptance

`verify(block, max_timestamp, candidate)` is `const` and performs the checks in this order:

1. non-empty chain (`"genesis is not initialized"`);
2. tip height not exhausted (`"chain height exhausted"`);
3. protocol version: a chain with a validator set requires `block.protocol_version == 4`
   (`"a protocol-4 chain accepts protocol-4 blocks only"`); otherwise the block must equal
   `PROTOCOL_VERSION` (`"unsupported block protocol version"`);
4. `block.chain_id == CHAIN_ID` (`"block has wrong chain ID"`);
5. `block.height == tip.height + 1` (`"unexpected block height"`);
6. `block.previous_hash == tip.hash()` (`"previous hash does not match chain tip"`);
7. on a protocol-4 chain, `validate_protocol4_block_metadata(block, CHAIN_ID,
   genesis_commitment(), *validators_, &why)`; failure is `"protocol-4 block: " + why`;
8. producer rules as described above;
9. timestamp strictly greater than the tip and at most `max_timestamp`;
10. copies `state_` into `candidate`, runs `execute(block.transactions, block.height,
    candidate)`, and requires `block.state_root == candidate.state_root()`
    (`"state root mismatch"`).

`validate_block()` calls `verify()` and discards the candidate: it never changes the chain.
`accept_block()` calls `verify()`, then moves the candidate state in, pushes the block, and
resets `tip_certificate_`. On any failure `accept_block()` leaves height, blocks, state root
and tip certificate unchanged (`test_core.cpp` attacks the claimed state root, previous
hash, height, timestamp, chain ID, protocol version, transaction fields, signature,
transactions list and duplicate acceptance; `test_chain_finality.cpp` does the same for
protocol-4 metadata and certificates).

Note that `verify()` does not re-hash a `Block` object (the struct has no hash field to
compare). Blocks received over the network or read from a file pass `parse_block()` /
`parse_block_text()` first, which recomputes and checks the block hash and txids; that is
covered in parts 4 and 5.

## Fork choice: `choose_chain()`

`choose_chain(const Chain& mine, const Chain& theirs)` returns a `ForkDecision { choice,
reason }`. The rule is evaluated in this exact order:

1. **Either chain empty.** If `mine.blocks().empty() || theirs.blocks().empty()`:
   `KeepMine`, reason `"one of the chains is empty"`. This check runs before genesis
   comparison.
2. **Different genesis.** If `mine.genesis_commitment() != theirs.genesis_commitment()`:
   `DifferentChain`, reason `"different genesis commitment"`.
3. **Different heights.** Higher wins:
   - `theirs.height() > mine.height()` -> `TakeTheirs`, `"the peer's chain is longer"`;
   - `theirs.height() < mine.height()` -> `KeepMine`, `"our chain is longer"`.
4. **Equal height, same tip hash.** `mine_tip == theirs_tip` -> `SameChain`, `"same height
   and same tip block"`.
5. **Equal height, different tip.** Compare the two 32-byte tip block hashes
   lexicographically (`std::lexicographical_compare` on the byte arrays, so the smaller
   byte string sorts first):
   - their tip sorts first -> `TakeTheirs`, `"same height, the peer's tip sorts first"`;
   - otherwise -> `KeepMine`, `"same height, our tip sorts first"`.

The comparison uses the tip block hash, **not** the state root and not the chain length
alone. Two histories can end in the same state (for example the same transfer at different
timestamps); those are different chains with different tip hashes and are not reported as
`SameChain` (`f07` in `test_fork.cpp`). The choice is symmetric: if node A evaluates
`(A,B)` and node B evaluates `(B,A)`, exactly one direction says `KeepMine` and the other
`TakeTheirs`, unless the chains are identical or unrelated. The tests assert this
symmetry both for plain chains and for slot-schedule competing tips.

`choose_chain()` only decides; it does not move state, truncate anything, or validate the
losing or winning blocks beyond genesis commitment and heights. The caller is responsible
for building a valid candidate and applying the decision. In the code's own words, this is
an agreement tie-break, not consensus: on a chain without producers, anyone can grind a
valid block with a smaller hash and replace the previous block.

## Rollback: `truncate_to(height)`

`truncate_to(height)` drops every block above `height` and rebuilds the chain and state from
genesis. It is deliberately the slow, obviously-correct path (no snapshots). It returns
`ChainResult{true,{}}` on success and leaves the chain unchanged on any failure. Checks and
steps in order:

1. empty chain -> `"the chain is empty"`;
2. `height > this->height()` -> `"truncate_to cannot grow a chain"`;
3. `height == this->height()` -> success, no-op; state, blocks and `tip_certificate_` are
   not touched;
4. if the chain has a validator set and `height < finalized_height()` ->
   `"cannot roll back below block <N>: it is final"`, where `<N>` is `finalized_height()`;
5. if `genesis_balances_.size() != 2` -> `"cannot rebuild: the genesis accounts were not
   recorded"`;
6. constructs a fresh `Chain` and calls `init_genesis(b[0].address, b[0].balance,
   b[1].address, b[1].balance, producers_, slot_seconds_)` with the recorded accounts in
   recorded order, the current producer list and the current slot length; failure is
   `"cannot rebuild: the genesis block was refused"`;
7. if the chain has a validator set, calls `fresh.set_validator_set(*validators_)`; failure
   is `"cannot rebuild: " + set.error`;
8. replays blocks `1..height` in order with
   `fresh.accept_block(blocks_[h], NO_TIMESTAMP_LIMIT)`; the first failure is
   `"cannot rebuild: " + accept.error`;
9. assigns `*this = std::move(fresh)` and returns success.

What survives and what is recomputed:

- The producer list, slot length and validator set are preserved (and a protocol-4 chain's
  replay still enforces its certificates, so a truncation that would require dropping
  certificate-checked history fails unless the remaining prefix is itself valid).
- State is recomputed from genesis by replaying the remaining blocks; there is no external
  snapshot. Replay uses `NO_TIMESTAMP_LIMIT`, so historical timestamps no longer have to be
  near any wall clock.
- `tip_certificate_` is dropped whenever a rebuild happens; the fresh chain has no tip
  certificate. On a protocol-4 chain, `finalized_height()` after a truncation is recomputed
  from the remaining tip (the parent of the new tip, or the tip itself only if
  `finalize_tip()` is called again).
- The failure of a rebuild leaves the original chain untouched because the work happens in
  a local `fresh` object.

`f05` and `f06` in `test_fork.cpp` check rebuilding state exactly (balance, nonce, tip hash),
edge cases (same height allowed, growing refused, height 0 allowed), and producer
preservation. `test_producer_slots.cpp` (`t11_truncate_keeps_slots`) checks slot length and
the expected producer after truncation. `test_chain_finality.cpp` checks the finality guard
and replay checks in the truncated prefix.

## Protocol-4 hooks on the chain

The full finality and certificate model belongs to part 7; this part records only the
members and guards that live on `Chain` and affect fork/fork rollback:

- `protocol4()` / `validator_set()`: the chain is protocol 4 exactly when a validator set
  is present.
- `finalized_height()`: returns `0` for a protocol-3 chain or an empty chain; for a
  protocol-4 chain it returns the tip height when `tip_certificate_` is set (after a
  successful `finalize_tip()` for the exact tip), otherwise `tip - 1` when `tip >= 2`, and
  `0` for heights 0 and 1. This is because a block at height 2 or higher carries its
  parent's commit certificate; the tip's own certificate is only known when explicitly
  supplied.
- `finalize_tip(certificate)`: refuses on a protocol-3 chain (`"this is a protocol-3 chain:
  there is no finality to give"`), with fewer than two blocks (`"genesis needs no
  certificate"`), when `certificate.height != tip.height` (`"the certificate is for another
  height than the tip"`), when `certificate.block_hash != tip.hash()` (`"the certificate is
  for another block than the tip"`), and on `validate_commit_certificate(certificate,
  CHAIN_ID, genesis_commitment(), *validators_, &why)` failure (`"invalid certificate: " +
  why`); on success it stores the certificate as `tip_certificate_`.
- Any append (`commit_block`, `accept_block`) clears `tip_certificate_`: a new tip is not
  final until its own certificate arrives.
- `truncate_to()` refuses to go below `finalized_height()` on a protocol-4 chain, as listed
  above.
- `append_block_certified()` and the protocol-4 checks in `verify()` are the gate through
  which local production, peer blocks and replay all pass.

`tip_certificate_` is in-memory only: it is not written to the chain file (part 5) and is
lost on save/load or on a rebuild. After a reload the tip is final again only when its
child block arrives or the certificate is supplied again. `test_chain_p4_simulation.cpp`
pins this known gap: after save/load, `finalized_height()` is the tip's parent rather than
the tip.

## How the node uses fork choice

In `tools/taznode/main.cpp`, after the hello exchange:

- If `theirs.best_height == chain.height()` and the tip hashes agree, the node reports it is
  already in sync and sends nothing. (The comparison is height plus tip hash, not state
  root, for the same reason as `choose_chain()`.)
- If the local chain is ahead, it sends blocks; if the peer is ahead, it receives blocks.
  Those paths are part of node/network documentation.
- If the heights are equal and the tips differ, the node enters the fork exchange:
  1. At height 0 it writes `"the peer disagrees at genesis; refusing to continue"` and
     returns false; it never calls `truncate_to(-1)`/underflows.
  2. Under one 60-second `Deadline`, both sides send `kMsgWant` with the height in decimal,
     receive the peer's `kMsgWant`, send their tip block JSON (`block_to_json`) in
     `kMsgBlocks`, and receive the peer's reply. `kMsgNoBlock` means the peer claims no
     block at this height: the node prints `"the peer has no block at height <N>; keeping
     our chain"` and treats the round as successful. Any other message type is an error.
  3. Before parsing the peer tip, the node charges the global sync budget with
     `payload.size()` bytes and `chain.height()` fork-replay block units
     (`global_sync_budget.consume(...)`). If the budget refuses, it prints a refusal and
     returns false.
  4. It parses the peer block with `parse_block_text(payload, theirs_tip, &why)`, the same
     strict parser used for disk and sync; failure prints `"the peer's tip block cannot be
     read: ..."` and returns false.
  5. It copies the local chain into `candidate` and calls `candidate.truncate_to(chain.height()
     - 1)`; failure prints `"cannot step back to compare chains: ..."` and returns false.
     Then it calls `candidate.accept_block(theirs_tip, now_seconds() +
     candidate.max_future_seconds())`. If the peer tip does not attach to the local
     history, the node prints `"refusing unrepaired deep fork: cannot attach peer tip to
     our history: <error>"` and returns false. This is the explicit refusal of forks this
     node cannot resolve, not a silent keep-mine success.
  6. It calls `choose_chain(chain, candidate)`. If the decision is not `TakeTheirs`, it
     prints `"fork at height <N> resolved: <reason>, keeping our chain"` and continues.
  7. On `TakeTheirs`, it writes `candidate` to the chain file with `save_chain_json()`; a
     write failure prints an error and exits the process with code 3 before replacing the
     in-memory chain. It saves the old tip's transactions as `abandoned`, replaces `chain`
     under the chain lock with `candidate`, prunes the mempool, and re-submits the abandoned
     transactions through `pool.resubmit(...)` against the new chain state and height,
     printing how many returned to the pool. It then prints that the fork was resolved by
     taking the peer's chain with the new tip hash and continues relaying/consensus.

Consequences recorded by the code and its documentation:

- The node can resolve only a **same-height, one-block** difference whose peer tip
  attaches directly to the local chain at `height - 1`. There is no common-ancestor search
  and no multi-block reorganization. `README.md` says forks deeper than one block are not
  resolved; `OPEN-DECISIONS.md` lists common-ancestor reorganization as a separate future
  PR.
- `tests/test_hardening91.cpp` (`f5_deep_fork_must_not_return_success`) builds local and
  remote chains of the same height that diverge earlier (depth 2, 3 and 10), runs the real
  node processes against each other, and checks the client returns non-zero, prints
  `"cannot attach peer tip"`, the server reports `"refused one connection"` and not
  `"served 1 of 1"`, and neither chain file changes height.
- `tests/test_peer_limits.cpp` checks that the same-height fork validation charges the
  local prefix replay against the global sync budget.

## Tests

| File | What it covers |
|---|---|
| `tests/test_fork.cpp` | `f01` different genesis -> `DifferentChain` in both directions; `f02` longer chain wins in both directions (`TakeTheirs`/`KeepMine`); `f03` identical chains -> `SameChain`; `f04` same height, same genesis, different tips -> both sides agree on the winner; `f05` `truncate_to()` rebuilds state exactly (balance, nonce, tip hash), same-height no-op, growing refused, height 0 keeps genesis; `f06` truncation keeps the producer list; `f07` same state-from-different-history is not `SameChain` and still chooses symmetrically |
| `tests/test_core.cpp` | signatures and basic transfer; rejections; expiry; genesis receiver overflow and total-supply overflow (both plain and producer overloads, exact `uint64_t` maximum legal, refused genesis leaves object reusable/unchanged); atomic block failure (partial tx failure leaves height and state untouched); timestamp strictness and future bound; `MAX_BLOCK_TXS`; canonical state/zero balance; block hash commitments; `validate_block()` does not commit, `accept_block()` commits and all attack mutations leave chain unchanged, duplicate acceptance refused |
| `tests/test_producer.cpp` | `t01` producer set rules (empty, zero, duplicate, already set); `t02` round-robin producer and public key per height; `t03` wrong producer key refused without commit; `t04` block claiming a producer on a chain with no producer set refused; `t05` tampered signature refused; `t06` producer chain export/load round trip and rebuild; `t07` v8 chain unchanged; `t08` restart keeps producers; `t09` commitment commits the producer list; `t10` tampered producer list refused; `t11` signature bound to height; `t12` public key must hash to producer address |
| `tests/test_producer_slots.cpp` | `t00` by-hand known answers for V2/V3/V4 and account-order independence; `t01` slot 0 equals legacy round robin/commitment, `max_future_seconds() == 120`, huge timestamp gap changes nothing; `t02` slot commitment changes with slot, range 4..86400 accepted and 1/3/86401/4000000000 refused, slots require producers, block 0 carries commitment; `t03` schedule (wrap, boundaries, height 1 never skips); `t04` accept/refuse by slot and wrong producer, failed accept changes nothing, local signer refuses wrong turn; `t05` exact slot boundary; `t06` after a skip the height-based turn continues; `t07` extremes near `INT64_MAX` and min/max slots; `t08` live future drift (quarter slot) and replay without clock; `t09` two competing tips both valid alone, never in one chain, `choose_chain()` symmetric and loser can truncate and accept winner; `t10` save/load keeps slot length and commitment; `t11` truncate keeps slots and expected producer; `t12` property test; `t13` boundary matrix |
| `tests/test_chain_finality.cpp` | protocol-3 unchanged (no finality, protocol-4 blocks refused, truncation allowed, `finalize_tip`/`append_block_certified` refuse); `set_validator_set` validates manifest, once, before first block; block-by-block protocol-4 rules (height 1 no cert, height 2+ parent certificate required, wrong height/hash, 2-of-4, stranger votes, wrong validator, wrong chain, wrong set hash, protocol-3 block, trailing/flipped certificate bytes, refused leaves chain unchanged); `finalize_tip` wrong height/block/quorum/stranger and success, new block clears tip certificate; truncating below final height refused, non-final tip truncatable, cutting nothing okay, final tip cannot roll back, sibling at final height refused; replay through `accept_block()` checks every block/certificate; local `append_block_certified()` held to same gate; save/load protocol-4 chain preserves set and finality |
| `tests/test_chain_p4_simulation.cpp` | seeded protocol-4 simulation mixing honest certified blocks and adversarial blocks; after every step a refused block leaves height/tip/state root/finalized height unchanged; supply conserved; finalized height never decreases and trails tip by one (or equals tip after `finalize_tip()`); follower receiving only accepted blocks reaches same tip/state; periodic save/load same chain; pinned known gap that a tip made final by `finalize_tip()` is final only in memory across reload; no cut below finalized height possible |
| `tests/test_chain_genesis_validators.cpp` | V5 commitment depends on validator set, differs from plain; block 0 protocol 4, set hash, `previous_hash`; deterministic; set only before first block; protocol-3 files have no `genesis_validators`; protocol-4 save/load round trip with same set/commitment/tip/finality and continued certificate enforcement; pin works for protocol-4; tampering one validator, removing/swapping/reordering/duplicating/non-hex/three/five keys, wrong V5 commitment, missing certificate field all refused; adding a validator set to a protocol-3 file refused |
| `tests/test_hardening91.cpp` | `f5_deep_fork_must_not_return_success`: same-height local/remote chains diverging at depth 2, 3 and 10; real node client fails with non-zero and `"cannot attach peer tip"`; server refuses the connection and does not claim successful service; chain files unchanged |
| `tests/test_peer_limits.cpp` | global sync budget accounting, including charging local prefix replay as work for same-height fork validation |
| `tests/test_node_producer_slots.cpp`, `tests/test_node_init_producers.cpp`, `tests/test_node_init_validators.cpp`, `tests/test_persist.cpp`, `tests/test_startup.cpp`, `tests/test_security82.cpp` | process-level slot producing and CLI creation of producer/validator chains; chain-file round trips and pins for the genesis manifest. File-format details are part 5 |

## Where chain and fork choice meet the rest of the system

- **Block and transaction:** `Chain::verify()` is the single gate that applies block rules
  from part 4 (version, chain ID, height, link, state root, protocol-4 metadata) and runs
  transactions through the state rules of part 3 (part 2 covers transaction signing).
- **Chain file:** `save_chain_json()` serializes the chain's blocks and genesis manifest;
  loading rebuilds genesis via `init_genesis()` / `set_validator_set()` and replays blocks
  through `accept_block()`, so the same `Chain` rules decide whether a file is valid (part
  5). `tip_certificate_` is not part of the file.
- **Consensus and finality:** protocol-4 blocks require the parent certificate checked by
  `validate_protocol4_block_metadata()`; `finalize_tip()` and `finalized_height()` are
  chain-side hooks for the consensus runtime and vote/certificate machinery in part 7.
- **Node sync:** `choose_chain()` and `truncate_to()` are the decision and the rollback that
  implement same-height fork resolution in `tools/taznode/main.cpp`; deeper forks are
  explicitly refused, not resolved.

## What this part does not cover

- Transaction fields, signing bytes and txid internals: part 2.
- State accounts, holds, guardians, recovery, assets, `begin_block()`, `apply()` and the
  state-root byte layout: part 3.
- Block shape, `Block::hash()` preimage, transaction serialization inside a block,
  `MAX_BLOCK_TXS` parsing and block timestamp semantics as a block rule: part 4.
- Chain-file JSON grammar, format labels, loader/saver, startup pins: part 5.
- Consensus rounds, vote messages, validator-set validation rules, commit-certificate
  encoding/threshold and the consensus runtime: part 7 and the consensus/safety parts.
- Node serving, block-by-block sync protocol, mempool details, HTTP API, RPC, TLS and the
  full `taznode` CLI: the node/network parts.
- The consensus safety record file (`chain_file + ".consensus"`): its own part.

Observations from the code read for this part, recorded without guessing intent:

- `adopt_producer_set()` has no callers in current production code or tests that were read
  for this part; its checks are recorded from `src/chain.cpp` only and are not exercised
  here.
- `set_producers()` can be called on an empty chain before `init_genesis()` (it only checks
  `blocks_.size() > 1` and `!producers_.empty()`). If it is called that way and then the
  plain two-account `init_genesis()` is used, `producers_` stays set while block 0's
  `previous_hash` is computed without producers, so `genesis_commitment()` later uses
  domain V3 and disagrees with block 0. The ordering is not covered by the tests read for
  this part (not verified).
- `choose_chain()` checks for an empty chain before comparing genesis commitments. Two
  empty chains return `KeepMine` with `"one of the chains is empty"`, not `SameChain`, and
  an empty chain against any other returns `KeepMine` even if the genesis commitments
  differ. The tests in `test_fork.cpp` call it only with initialized chains; empty-input
  behaviour is not separately tested here (recorded from source, not verified by test).
- `genesis_commitment()` returns the zero hash for an uninitialized or partially
  constructed chain (`genesis_balances_.size() != 2`). `choose_chain()` compares that value
  like any other commitment.
- `tip_certificate_` is in-memory only. It is cleared on every append and lost on
  `truncate_to()` rebuild and on save/load; the reloaded protocol-4 chain reports
  `finalized_height()` as the tip's parent until the tip's child or the certificate
  arrives. This is pinned as a known gap in `tests/test_chain_p4_simulation.cpp` and noted
  in the header comment of `finalize_tip()`.
- `truncate_to()` rebuilds through `init_genesis(..., producers_, slot_seconds_)` and
  `set_validator_set()`, then replays with `NO_TIMESTAMP_LIMIT`. If the recorded genesis
  accounts are missing or the producer/validator state cannot be recreated, the error is
  prefixed `"cannot rebuild: "` and the original chain is left unchanged.
- The code comments and `README.md` are explicit that `choose_chain()` is a deterministic
  tie-break only, not consensus and not safe against an adversary who can choose block
  hashes; equal-height fork resolution in the node covers only a one-block difference, and
  deeper forks cause an explicit non-zero failure rather than a reorganization.
