# Tazvera Chain — architecture, part 4 of 100: the block

This is the fourth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not
a plan. Part 1 is the map; part 2 is the transaction; part 3 is the state; this part is the
room called "block".

A block is the record that links a chain together. It says which height it belongs to, which
block came before it, what time it carries, which transactions it contains, which state root
it claims, and, on some chains, who produced it and which consensus data it carries. The
type lives in `include/taz/block.hpp`; its hash is computed in `src/block.cpp`; construction,
verification, timestamps and acceptance live in `include/taz/chain.hpp` and `src/chain.cpp`.
The block is serialized by `src/export.cpp` and read back by `src/persist.cpp`.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/block.hpp` | `struct Block`: all fields and `hash()` |
| `src/block.cpp` | `Block::hash()`: the domain-separated SHA-256 preimage |
| `include/taz/chain.hpp`, `src/chain.cpp` | genesis block creation, local block preparation and signing, timestamp checks, `validate_block()` / `accept_block()`, protocol-4 and producer checks, `MAX_BLOCK_TXS` enforcement |
| `include/taz/consensus_certificate.hpp`, `src/consensus_certificate.cpp` | `validate_protocol4_block_metadata()` and commit-certificate validation |
| `include/taz/tx.hpp`, `src/tx.cpp` | `Transaction::txid()`, the value a block hash commits to for each transaction; part 2 describes the transaction |
| `include/taz/types.hpp` | `PROTOCOL_VERSION`, `CHAIN_ID`, `MAX_BLOCK_TXS`, the byte-array types |
| `src/export.cpp` | `block_to_json()`: one block in the export/wire JSON shape |
| `src/persist.cpp` | `parse_block()` and `parse_block_text()`: strict JSON parsing and block hash verification |
| `include/taz/net.hpp`, `src/net.cpp` | network payload caps (`kMaxPayloadBytes`) and framing |
| `include/taz/consensus_runtime.hpp`, `src/consensus_runtime.cpp` | protocol-4 proposal blocks; the proposal payload cap |
| `tools/taznode/main.cpp` | local timestamps, producing one block or one every N seconds |
| `tests/test_*.cpp`, `tests/fuzz/fuzz_load_chain.cpp` | the tests listed under "Tests" at the end |

Constants that shape a block:

| Name | Value | Used for |
|---|---|---|
| `PROTOCOL_VERSION` | `3` | default block/tx protocol; a chain without a validator set accepts only protocol 3 blocks; a chain with a validator set accepts only protocol 4 blocks |
| `CHAIN_ID` | `"tazvera-local-prototype-v1"` | the chain ID stored in and hashed by every block |
| `MAX_BLOCK_TXS` | `7000` | largest transaction count in one block, checked in `Chain::execute()` and in `parse_block()` |
| `NO_TIMESTAMP_LIMIT` | `INT64_MAX` | default `max_timestamp` argument to `append_block*()` / `validate_block()` / `accept_block()` |
| `MIN_SLOT_SECONDS` / `MAX_SLOT_SECONDS` | `4` / `86400` | allowed `slot_seconds` range when a chain declares producer slots |
| `kMaxPayloadBytes` | `8 * 1024 * 1024` (8 MiB) | largest reassembled logical network message, including a `kMsgBlocks` block payload |
| `kMaxConsensusProposalBytes` | `1024 * 1024` (1 MiB) | largest protocol-4 proposal payload in `ConsensusRuntime` |
| parse limit | `32 * 1024 * 1024` bytes | largest JSON text `parse_block_text()` will parse |
| parse node limit | `1,500,000` JSON values | `Parser` limit inside `parse_block_text()` |

`Block` uses the fixed-width types from `include/taz/types.hpp`: `Address` is 20 bytes,
`Hash32` is 32 bytes, `PubKey` is 32 bytes, `Signature` is 64 bytes, `Amount` is
`std::uint64_t`. All integers written into the block hash are big-endian.

## Every field

The default `Block` has `protocol_version = PROTOCOL_VERSION` (3), `chain_id = CHAIN_ID`,
`height = 0`, `timestamp = 0`, all hashes and keys zero, an empty transaction list, an empty
`last_commit_certificate`, and `consensus_round = 0`.

| Field | Type | Default | In `hash()`? | Meaning |
|---|---|---|---|---|
| `protocol_version` | `std::uint32_t` | `PROTOCOL_VERSION` (3) | yes | 3 for a protocol-3 chain, 4 for a protocol-4 chain |
| `chain_id` | `std::string` | `CHAIN_ID` | yes, with a 4-byte length prefix | chain name |
| `height` | `std::uint64_t` | `0` | yes | block number; genesis is 0 |
| `previous_hash` | `Hash32` | zero | yes | hash of the parent block; in block 0 it is the genesis commitment, not a parent hash |
| `timestamp` | `std::int64_t` | `0` | yes, cast to `std::uint64_t` | block time in seconds, interpreted by `Chain` as strictly increasing |
| `transactions` | `std::vector<Transaction>` | empty | yes, as the ordered list of 32-byte `txid()` values | transactions executed in this block |
| `state_root` | `Hash32` | zero | yes | claimed state root after executing the block |
| `producer` | `Address` | zero | no | v9 producer address; zero when the chain has no producers or the block is unsigned |
| `producer_pubkey` | `PubKey` | zero | no | producer's Ed25519 public key |
| `producer_signature` | `Signature` | zero | no | Ed25519 signature over the block-signing message below |
| `consensus_round` | `std::uint32_t` | `0` | only when `protocol_version == 4` | protocol-4 consensus round; must be at most `INT32_MAX` on a protocol-4 chain |
| `validator_set_hash` | `Hash32` | zero | only when `protocol_version == 4` | protocol-4 validator-set commitment |
| `last_commit_certificate` | `std::vector<std::uint8_t>` | empty | only when `protocol_version == 4`, as a domain-separated SHA-256 digest | encoded commit certificate for the parent block |

The producer fields are deliberately outside `Block::hash()`: adding producer signatures in
v9 was required not to change any earlier block hash. The protocol-4 fields are also inert
outside protocol 4: `src/block.cpp` appends them to the hash preimage only when
`protocol_version == 4`, and `tests/test_consensus_certificate.cpp` asserts that changing all
three on a protocol-3 block leaves its hash unchanged. On the JSON path, `parse_block()`
refuses protocol-4 metadata keys on a protocol-3 block.

`include/taz/block.hpp` itself only includes `include/taz/tx.hpp`. `src/block.cpp` includes
the crypto header for `sha256()`. The rules about which block is allowed live in
`src/chain.cpp`, `src/consensus_certificate.cpp`, `src/persist.cpp` and `src/export.cpp`, not
in the struct.

## The genesis block

`Chain::init_genesis()` builds block 0 directly; it is not prepared by `prepare_block()` and
does not pass through `accept_block()`. The fields are:

- `protocol_version = PROTOCOL_VERSION` (3) initially; `set_validator_set()` later changes
  it to 4 on a protocol-4 chain.
- `chain_id = CHAIN_ID` (default).
- `height = 0`.
- `timestamp = 0`.
- `transactions` empty.
- `state_root = genesis_state.state_root()` for a `State` holding the two genesis balances.
- `previous_hash = genesis_commitment_of(...)` instead of a parent hash. The commitment
  covers the two genesis accounts (sorted by address, zero balances included), the chain
  ID, the protocol version, and, depending on the chain, the producer list, slot length and
  validator-set hash. Its exact domains are `TAZVERA-GENESIS-V2` (no producers, slots or
  validator set), `V3` (producers), `V4` (producers with slots) and `V5` (validator set).
- `producer`, `producer_pubkey`, `producer_signature` are all zero.
- `consensus_round = 0`, `validator_set_hash` zero, `last_commit_certificate` empty.

Calling `set_producers()` before the first non-genesis block recomputes block 0's
`previous_hash` as the new genesis commitment. `set_validator_set()` (allowed only while the
chain contains just block 0, and once) sets block 0's `protocol_version = 4` and
`validator_set_hash = validator_set_hash(manifest)`, and recomputes `previous_hash` as the
V5 commitment. `init_genesis()` with a `slot_seconds` argument sets the slot length and
likewise recomputes block 0's `previous_hash`. These changes change block 0's `hash()`.

The loader has its own extra checks for block 0 (exact fields, genesis state root, commitment,
empty transactions, timestamp 0); they are part of the chain-file rules in part 5.

## Building and committing a block locally

There are three local append entry points. They all start with
`Chain::prepare_block()`, which:

1. refuses if the chain has no genesis (`"genesis is not initialized"`) or if the tip height
   is `UINT64_MAX` (`"chain height exhausted"`);
2. checks the timestamp with `check_timestamp(timestamp, max_timestamp)`;
3. copies `state_` into a local `State candidate`;
4. calls `execute(transactions, tip.height + 1, candidate)`, which enforces `MAX_BLOCK_TXS`,
   calls `candidate.begin_block(next_height)`, then applies each transaction in order;
5. builds a default `Block` and sets `height = next_height`,
   `previous_hash = tip.hash()`, `timestamp`, `transactions`, and
   `state_root = candidate.state_root()`;
6. returns the block and the candidate state without changing the chain.

A freshly prepared block therefore has the default `protocol_version` (3), default
`chain_id`, and zero producer and consensus fields.

The three append functions differ in what they add before committing:

- `Chain::append_block(transactions, timestamp, max_timestamp)` — refuses if the chain has a
  validator set (`"a protocol-4 block needs a commit certificate for its parent: use
  append_block_certified"`). Calls `prepare_block()`, then `commit_block()`. The resulting
  block has zero producer fields.
- `Chain::append_block_signed(transactions, timestamp, producer_key, producer_pubkey,
  max_timestamp)` — refuses if the chain has a validator set; refuses if the chain has no
  producer set (`"this chain has no producer set"`); requires
  `address_from_pubkey(producer_pubkey) == expected_producer(timestamp)`; calls
  `prepare_block()`, sets `producer` and `producer_pubkey`, signs the block-signing message
  with `producer_key` into `producer_signature`, and only then calls `commit_block()`. A
  failed signature returns an error before the chain is changed.
- `Chain::append_block_certified(transactions, timestamp, consensus_round,
  last_commit_certificate, producer_key, producer_pubkey, max_timestamp)` — refuses if the
  chain has no validator set (`"this is a protocol-3 chain: use append_block"`). Calls
  `prepare_block()`, then sets `protocol_version = 4`, `consensus_round`,
  `validator_set_hash = validator_set_hash(*validators_)`, and
  `last_commit_certificate`. If the chain has producers, both key pointers are required, the
  public key's address must equal `expected_producer(timestamp)`, the producer fields are
  set, and the block is signed with `block_signable(chain_id, height, hash())`; if the chain
  has no producers, the producer fields stay zero. Finally it calls
  `accept_block(block, max_timestamp)`, so the locally made protocol-4 block is re-executed
  and re-checked through the same gate as a block from a peer.

`commit_block()` moves the next state into `state_`, appends the block to `blocks_`, and
clears any stored tip certificate (it belonged to the old tip). `prepare_block()` and
`verify()` both work on a copy of the state, so a rejected block leaves the live state and
the block list untouched.

## `Block::hash()`

`Block::hash()` returns a `Hash32` (32 bytes) computed as SHA-256 over this exact preimage,
with no separators other than those shown:

```
raw  "TAZVERA-BLOCK-V1"                 16 ASCII bytes, no length prefix, no NUL
u32  protocol_version                   big-endian
u32  chain_id length in bytes           big-endian (static_cast<std::uint32_t>(size))
raw  chain_id bytes                     raw bytes, no terminator
u64  height                             big-endian
raw  previous_hash                      32 bytes
u64  static_cast<uint64_t>(timestamp)   big-endian; negative int64 becomes its modulo-2^64 pattern
u64  transactions.size()                big-endian
for each transaction in vector order:
     raw  tx.txid()                     32 bytes each, no transaction length or separator
raw  state_root                         32 bytes
if protocol_version == 4:
     u32  consensus_round               big-endian
     raw  validator_set_hash            32 bytes
     raw  last_commit_hash              32 bytes (see below)
```

`last_commit_hash` is 32 zero bytes when `last_commit_certificate` is empty. When it is not
empty:

```
last_commit_hash = SHA-256("TAZVERA/CONSENSUS/LAST-COMMIT-CERT/v1" || last_commit_certificate)
```

The domain `"TAZVERA/CONSENSUS/LAST-COMMIT-CERT/v1"` is raw ASCII with no length prefix. The
certificate's encoded bytes are appended raw. The outer block hash then includes the
resulting 32-byte digest, not the certificate bytes directly.

Consequences of this layout, all visible in the code:

- The transaction list is committed only through the ordered 32-byte `txid()` values.
  `txid()` in `src/tx.cpp` is `SHA-256(signable_bytes() || signature)` (part 2). Changing any
  signed transaction field or its signature changes its txid, and therefore the block hash.
  Changing the order of two transactions changes the preimage even if the set is the same.
- `producer`, `producer_pubkey` and `producer_signature` are never bytes of the preimage.
- `consensus_round`, `validator_set_hash` and `last_commit_certificate` are absent from the
  preimage unless `protocol_version` is exactly 4. A protocol-3 block with non-zero values
  in those fields still hashes as if they were absent; the JSON parser rejects such a block,
  while the in-memory `Block` struct and `Block::hash()` do not.
- Whether `chain_id` or a certificate is long is not checked in `Block::hash()`; it simply
  hashes the bytes. `put_string()` casts the string size to `uint32_t` for the length field.
- The timestamp is hashed through `static_cast<std::uint64_t>`; for a negative `int64_t`
  this is the two's-complement 64-bit pattern. The chain's timestamp rule (below) rejects
  non-positive timestamps after genesis, but `Block::hash()` itself defines the cast.
- There is no block byte-size field and no proof-of-work or nonce. The hash is a plain
  deterministic commitment to the fields above.

`tests/test_core.cpp` checks that changing the timestamp, transactions, state root,
previous hash, height, chain ID, protocol version or a transaction signature changes the
hash, and that hashing is deterministic. `tests/test_consensus_certificate.cpp` checks that
changing any protocol-4 consensus field changes a protocol-4 hash and leaves a protocol-3
hash unchanged.

### Producer signing bytes are separate from the block hash

The producer signature is not inside the block hash (that would be circular). It signs:

```
raw  "TAZVERA-BLOCK-SIG-V2"              domain, raw ASCII, no length prefix
raw  chain_id bytes                      raw bytes, no length prefix
u8   0x00                                single separator byte
u64  height                              big-endian
raw  block.hash()                        32 bytes
```

This construction is in `block_signable()` in `src/chain.cpp`. `tests/test_producer_slots.cpp`
repeats it independently to build test blocks. Because the chain ID, height and block hash
are all covered, moving one block's signature to another height or another chain does not
verify.

## Protocol 4 block fields and metadata

A chain becomes protocol 4 only through `set_validator_set()` before the first non-genesis
block. On such a chain `Chain::verify()` requires `block.protocol_version == 4`; on a chain
without a validator set it requires `block.protocol_version == PROTOCOL_VERSION` (3). A
protocol-4 block is checked by `validate_protocol4_block_metadata(block, CHAIN_ID,
genesis_commitment(), validator_set, &why)` in `src/consensus_certificate.cpp`:

- `block.protocol_version` must be 4 and `block.chain_id` must equal the expected chain ID
  (both are also checked by `Chain::verify()` before this call).
- `block.consensus_round` must be at most `INT32_MAX`.
- The validator set manifest itself must pass `validate_validator_set()`.
- `block.validator_set_hash` must equal `validator_set_hash(manifest)`.
- At height 0: `block.previous_hash` must equal the expected genesis commitment,
  `consensus_round` must be 0, and `last_commit_certificate` must be empty.
- At height 1: `last_commit_certificate` must be empty. (This function does not impose an
  additional round value at height 1 beyond the `INT32_MAX` check.)
- At height 2 and above: `last_commit_certificate` must be non-empty; it must decode with
  `decode_commit_certificate()`; `validate_commit_certificate()` must accept it against the
  chain ID, genesis commitment and validator set; the certificate's `height` must equal
  `block.height - 1`; and its `block_hash` must equal `block.previous_hash`. In other words,
  the child block carries the commit certificate for its parent, not for itself.

The certificate encoding, quorum rules and vote signatures are consensus topics covered in
their own part; this part only records where a block carries the certificate and what the
block metadata check requires. `tests/test_consensus_certificate.cpp` checks protocol-4
metadata validation, certificate-parent matching and JSON round trips;
`tests/test_chain_finality.cpp` and `tests/test_chain_p4_simulation.cpp` check the gate
through `accept_block()`.

## Verification and acceptance

`Chain::validate_block(block, max_timestamp)` runs `verify()` on a temporary candidate state
and does not change the chain. `Chain::accept_block(block, max_timestamp)` runs the same
`verify()` and, only if it succeeds, moves the candidate state into `state_`, appends the
block to `blocks_`, and clears the stored tip certificate.

The checks in `Chain::verify()`, in code order, are:

1. The chain must have a genesis block, and the tip height must not be `UINT64_MAX`
   (`"chain height exhausted"`).
2. Protocol version: if the chain has a validator set, `block.protocol_version` must be 4
   (`"a protocol-4 chain accepts protocol-4 blocks only"`); otherwise it must equal
   `PROTOCOL_VERSION` (3) (`"unsupported block protocol version"`).
3. `block.chain_id` must equal `CHAIN_ID` (`"block has wrong chain ID"`).
4. `block.height` must equal `tip.height + 1` (`"unexpected block height"`).
5. `block.previous_hash` must equal `tip.hash()` (`"previous hash does not match chain tip"`).
6. On a protocol-4 chain, `validate_protocol4_block_metadata()` must pass; its failure is
   returned as `"protocol-4 block: " + why`.
7. Producer rules, below.
8. `check_timestamp(block.timestamp, max_timestamp)` must pass.
9. `candidate = state_`, then `execute(block.transactions, block.height, candidate)` must
   pass. `execute()` enforces `transactions.size() <= MAX_BLOCK_TXS` with `"too many
   transactions in block"`, calls `candidate.begin_block(block.height)`, then applies each
   transaction in order; the first failure returns `"tx <index>: <apply error>"`.
10. `block.state_root` must equal `candidate.state_root()` (`"state root mismatch"`).

Producer rules in step 7:

- If `producers_` is empty, the chain does not use producer signatures and the block must
  have `producer == Address{}`, `producer_pubkey == PubKey{}` and
  `producer_signature == Signature{}`; otherwise the block is refused with `"this chain has
  no producer set, so a block must not claim a producer"`.
- If `producers_` is non-empty, the block's expected producer is
  `producers_[producer_index(block.height, tip.timestamp, block.timestamp, slot_seconds_,
  producers_.size())]`. The block's `producer` must equal that address (`"block is not signed
  by the producer expected for this height and time"`),
  `address_from_pubkey(block.producer_pubkey)` must equal `block.producer` (`"the block
  public key does not match its producer address"`), and `verify(block.producer_pubkey,
  block_signable(block.chain_id, block.height, block.hash()),
  block.producer_signature)` must hold (`"block signature does not verify"`).

The producer index is computed by `producer_index()` in `src/chain.cpp`:

```
skips = 0
if slot_seconds != 0 and height > 1 and ts > parent_ts:
    skips = (uint64_t(ts) - uint64_t(parent_ts)) / slot_seconds
index = ((height - 1) % n + skips % n) % n
```

With `slot_seconds == 0` this is the plain round robin: height 1 is producer 0, height 2 is
producer 1, and so on. With slots enabled, each full slot elapsed between the parent block's
timestamp and this block's timestamp skips one producer; height 1 never skips because genesis
has no real parent time (it is stamped 0). `set_producers()` accepts 1 to 64 non-zero,
distinct addresses and only before the first non-genesis block. `adopt_producer_set()` is a
separate `Chain` method that adopts a set after checking the blocks' round-robin names; the
chain-file loader instead reads `genesis_producers` from the genesis manifest and replays
the blocks through `accept_block()`.

A failed check returns a `ChainResult { ok = false, error = ... }` and changes nothing.
`tests/test_core.cpp` attacks a valid next block by mutating the state root, previous hash,
height, timestamp, chain ID, protocol version, a transaction field, a signature, and the
transaction list, and checks the chain height and state root do not move. The node sync path
also checks that a refused block leaves the local chain unchanged.

## Timestamps

`timestamp` is signed 64-bit seconds (`std::int64_t`). The chain itself has no wall clock:
`Chain` only compares the candidate timestamp with the tip and with a caller-supplied upper
bound. `check_timestamp(timestamp, max_timestamp)` in `src/chain.cpp` returns:

- `"block timestamp must be strictly greater than the previous block"` when
  `timestamp <= tip.timestamp`;
- `"block timestamp is too far in the future"` when `timestamp > max_timestamp`.

The default `max_timestamp` for every append/validate/accept API is `NO_TIMESTAMP_LIMIT`
(`INT64_MAX`), so a library caller that supplies no bound only gets the strictly-increasing
rule. `tests/test_core.cpp` checks that against genesis (timestamp 0): timestamp 0 and -5 are
refused, 10 is accepted, then 10 and 9 are refused; with `max_timestamp = 50`, 100 is refused
and 50 is accepted exactly. `tests/test_hardening91.cpp` records that the library itself
accepts a block stamped `INT64_MAX` when no clock bound is supplied; the node protects
itself by passing a bound.

The node (`tools/taznode/main.cpp`) supplies the bound:

- `max_future_seconds()` in `src/chain.cpp` returns `120` when `slot_seconds_ == 0`, and
  `min(120, slot_seconds_ / 4)` when slots are enabled.
- `now` is the wall clock in seconds.
- If `tip.timestamp >= now + max_future_seconds()`, the node refuses to produce on top of
  that tip (`"the chain's tip timestamp (...) is beyond this clock; refusing to extend a
  chain that cannot be extended"` or, in the produce-every loop, logs that it is waiting).
- Otherwise it stamps `now` when `now > tip.timestamp`, and `tip.timestamp + 1` when the tip
  is at or ahead of the clock, so two blocks made in one clock second still strictly
  increase. It passes `max_timestamp = now + max_future_seconds()` to the chain.
- `tests/test_node_produce_every.cpp` checks that a tip 60 seconds ahead is stepped past
  (`block 2.timestamp == tip + 1`) and a tip 500 seconds ahead is not extended.

Because genesis is stamped 0 and every later block must be strictly greater than its parent,
a block accepted on a normal chain has a positive timestamp. The hash still defines what a
negative timestamp would do through the `uint64_t` cast described above.

Timestamps matter to producer slots as well as to validation: with slots enabled, the
timestamp selects which producer's turn is open (the `skips` formula above), and the same
timestamp is part of the signed block hash. `tests/test_producer_slots.cpp` checks the slot
boundaries, wraparound, early-skip refusal and the future allowance.

## Size limits and the block's JSON shape

There is no byte-length field in `Block` and no byte-size check inside `Block::hash()` or
`Chain::execute()` beyond the transaction count. The limits are layered:

1. **Transaction count — 7000.** `Chain::execute()` rejects
   `transactions.size() > MAX_BLOCK_TXS` with `"too many transactions in block"` before
   `begin_block()` runs. This applies to `append_block()`, `append_block_signed()`,
   `append_block_certified()` (through both prepare and accept), `validate_block()` and
   `accept_block()`. `parse_block()` independently rejects a JSON block with more than
   `MAX_BLOCK_TXS` transactions (`"<where> has too many transactions"`). `tests/test_core.cpp`
   checks 7001 identical transactions are refused before the chain grows. The constant is
   7000 in `include/taz/types.hpp`; comments in `src/persist.cpp` still say 10000, but the
   enforced value is the constant 7000.
2. **Block JSON text — 32 MiB and 1.5 million JSON nodes.** `parse_block_text()` rejects
   empty text and text larger than `32 * 1024 * 1024` bytes (`"the block message is larger
   than a block can be"`), and parses with `Parser(text, 1'500'000)`. It calls the same
   `parse_block()` the chain-file loader uses, trying the layout with a veto field first and
   then without it.
3. **Network logical message — 8 MiB.** `kMaxPayloadBytes` in `include/taz/net.hpp` is
   `8 * 1024 * 1024`. `send_message()` refuses a payload larger than this (including a
   block payload on `kMsgBlocks`), and `recv_message()` refuses an announced or assembled
   message larger than this. Wire frames are at most `kMaxWireMessageBytes` (64 KiB); the
   chunk-count check uses `kMaxStreamBytes` (32 MiB) as its bound, and the assembled logical
   payload is separately capped at `kMaxPayloadBytes` (8 MiB). `tests/test_net.cpp` sends a
   message of exactly `kMaxPayloadBytes` and refuses `kMaxPayloadBytes + 1`;
   `tests/test_hardening91.cpp` does the same for the block sync message.
4. **Protocol-4 consensus proposal — 1 MiB.** `kMaxConsensusProposalBytes` is
   `1024 * 1024`. `ConsensusRuntime` checks it when emitting proposals (`text.size() >
   kMaxConsensusProposalBytes` skips sending) and in `on_proposal()` (`"proposal is larger
   than the limit"`). The network layer separately caps the message at `kMaxPayloadBytes`.
5. **Node production check.** The one-shot production path in `tools/taznode/main.cpp`
   checks `block_to_json(chain.blocks().back()).size() > kMaxPayloadBytes` after appending
   and reports a block larger than one sync message; its error path attempts to reload the
   chain from `to_json(chain)`. The `--produce-every` loop does not perform this
   post-append JSON-size check. Whether the one-shot failure path actually removes the
   just-appended block is not verified by this part; the code being read serializes the
   already-appended chain.

The tests measure the current transaction shape rather than deriving a byte bound in the
block code. `tests/test_hardening91.cpp` fills `MAX_BLOCK_TXS` copies of a maximum-shaped
`SetGuardians` transaction (five guardians, veto, new owner, all 64-bit fields at maximum)
into a `Block`, converts it with `block_to_json()`, asserts the JSON is `<= kMaxPayloadBytes`,
and parses and hashes it back. `tests/test_bigblock.cpp` builds a block of 5000 real signed
transfers, puts it through `block_to_json()` / `parse_block_text()` and a peer's
`accept_block()`, and checks the JSON fits in 8 MiB. These assertions apply to the shapes the
tests build; they are not a proof in `Block::hash()` or `Chain::execute()` about arbitrary
hand-built `Transaction` values beyond what `validate_tx_shape()` accepts.

### Serialized block JSON

`block_to_json()` in `src/export.cpp` writes a block with indentation and every number as a
decimal string. Its required keys are `height`, `protocol_version`, `chain_id`,
`previous_hash`, `timestamp`, `state_root`, `hash`, and `transactions`. It writes producer
fields only when `producer != Address{}` in the writer: `producer`, `producer_pubkey`,
`producer_signature`. It writes `consensus_round`, `validator_set_hash` and
`last_commit_certificate` only when `protocol_version == 4`. `timestamp` is written as a
signed decimal string (`snum`); all hashes and byte arrays are lowercase hex. The `hash`
field is the result of `Block::hash()`; it is not an input to the hash but the parser
requires it and recomputes it to detect tampering.

`parse_block()` in `src/persist.cpp` is strict:

- It accepts only the listed block keys plus the optional producer and consensus metadata
  keys; unknown or missing keys are refused. Numbers must be canonical decimal strings.
- `protocol_version` must be `PROTOCOL_VERSION` (3) or `4`; other values are refused.
- On protocol 4, all three of `consensus_round`, `validator_set_hash` and
  `last_commit_certificate` are required; `consensus_round` must fit in `uint32_t`; at
  height 0 or 1 the certificate must be empty; at height 2 and above the certificate must
  decode and name the parent height (`height - 1`) and parent hash (`previous_hash`).
- On protocol 3, the presence of any of those three keys is refused.
- Producer keys are either all absent or `producer` is present together with both
  `producer_pubkey` and `producer_signature`; a key or signature without a producer is
  refused.
- Transactions are parsed with the transaction rules from part 2 and may number at most
  `MAX_BLOCK_TXS`.
- The `hash` field must equal the recomputed `Block::hash()` (`"<where>: block hash does
  not match the block contents (data was changed)"`).

`tests/test_export.cpp` checks that every block of a chain round-trips through
`block_to_json()` / `parse_block_text()` with the same hash, state root and previous hash,
and that empty, truncated and malformed JSON is refused. `tests/test_persist.cpp` additionally
checks that tampering with a hash, state root, previous hash, height, chain ID, protocol
version, timestamp or transaction data is refused by the loader. The full chain-file format
and load rules are part 5.

## Where blocks meet the rest of the system

- **State:** `Chain::execute()` runs `begin_block()` then `apply()` per transaction on a
  copied `State`; the resulting `state_root()` must equal the block's `state_root`. Part 3
  describes the execution rules and state root layout.
- **Transactions:** a block serializes transactions in order and hashes their 32-byte
  `txid()` values; `validate_tx_shape()` and signature checks run during `State::apply()`
  (part 2).
- **Fork choice:** `src/fork.cpp` compares chain length first, then the tip block hash; it
  does not use the state root as a chain identity because two histories can reach the same
  state. `tests/test_fork.cpp` checks that the same transfer at two timestamps produces the
  same state root but different block hashes.
- **Protocol 4 finality:** a block from height 2 carries its parent's commit certificate;
  `Chain::validate_protocol4_block_metadata()` enforces that, and `Chain::accept_block()`
  stores the block only after the same check as every other block. `truncate_to()` replays
  blocks through `accept_block()`.
- **Persistence and export:** `to_json()` writes `blocks` using `block_to_json()`;
  `load_chain_json()` parses each block with `parse_block()` and replays heights through
  `accept_block()`. The chain file specification is part 5.
- **Network and consensus:** block sync sends `block_to_json()` on `kMsgBlocks`;
  protocol-4 proposals send the same JSON on `kMsgConsensusProposal` and are capped at
  1 MiB by the consensus runtime.

## Tests

Block behavior is covered by these files under `tests/`:

| File | What it covers |
|---|---|
| `tests/test_core.cpp` | genesis duplicate refusal; timestamp strictness and `max_timestamp`; `MAX_BLOCK_TXS + 1` refusal; block hash sensitivity and determinism; `validate_block()` / `accept_block()` attack cases and atomicity |
| `tests/test_bigblock.cpp` | 5000 real signed transfers in one block survive `block_to_json()`, `parse_block_text()` and a peer's `accept_block()` within 8 MiB |
| `tests/test_hardening91.cpp` | worst-case 7000-transaction block JSON <= 8 MiB, parse and hash round trip; oversize network frame refusal; 150-transfer and 5300-transfer sync; future-dated block refusal by node (`N1`) |
| `tests/test_consensus_certificate.cpp` | protocol-4 fields change a protocol-4 block hash; protocol-3 hash ignores them; metadata validation for genesis/height 1/parent certificate; JSON round trip and missing metadata refusal |
| `tests/test_chain_finality.cpp` | protocol-4 block gate: protocol version, validator-set hash, chain ID, parent certificate height/hash, quorum and signature checks, atomic refusal, local `append_block_certified()` |
| `tests/test_chain_p4_simulation.cpp` | repeated protocol-4 block production/acceptance and mutation refusal across a simulated chain |
| `tests/test_chain_genesis_validators.cpp` | protocol-4 genesis block fields (`protocol_version`, `validator_set_hash`, `previous_hash`), protocol-3 files unchanged, save/load of protocol-4 blocks |
| `tests/test_producer.cpp` | producer round robin, wrong key refusal, no-producer chains refuse producer fields, signature tampering, signature bound to height, wrong producer public key, v8 chain hashes unchanged, producer save/load |
| `tests/test_producer_slots.cpp` | slot skip formula and boundaries, height 1 no skip, future drift allowance, competing tips, slot persistence and truncate |
| `tests/test_export.cpp` | block JSON round trip, malformed/truncated block refusal, hash included in export |
| `tests/test_persist.cpp` | strict JSON, block hash/timestamp/state-root/previous-hash tampering refused, replay and block removal/swap/duplicate refusal, genesis checks |
| `tests/test_net.cpp` | `kMaxPayloadBytes` exact acceptance and +1 refusal, framing limits |
| `tests/test_node_produce_every.cpp` | live node timestamps strictly increasing, stepping past a slightly future tip, refusing to extend a far-future tip, signed production |
| `tests/test_fork.cpp` | timestamp changes block hash while state root stays equal; identical replay keeps hashes |
| `tests/fuzz/fuzz_load_chain.cpp` | loaded chains replay and preserve state root/consistency (block parsing through chain load) |

The exact field names, domain strings, byte layout, validation order and constants above
are taken from `include/taz/block.hpp`, `src/block.cpp`, `src/chain.cpp`,
`src/consensus_certificate.cpp`, `src/persist.cpp`, `src/export.cpp`, `include/taz/net.hpp`
and `include/taz/types.hpp` at this commit. Anything not exercised by the named tests is not
verified by this part.

## What this part does not cover

- Transaction fields, signing bytes and `txid()` internals: part 2.
- State, `begin_block()`, `apply()` and `state_root()` byte layout: part 3.
- The full chain-file format, save/load rules and genesis pinning: part 5.
- Fork choice, finality, consensus votes/certificates, gossip and networking: their own parts.
- The node CLI, HTTP API and explorer mirror: their own parts.

Two observations from the code read for this part, recorded without guessing intent:

- A protocol-3 block constructed in memory with non-zero protocol-4 metadata hashes as if
  that metadata were absent (tested in `tests/test_consensus_certificate.cpp`), while the
  JSON parser refuses such metadata; `Chain::verify()` itself does not separately test those
  three fields on a protocol-3 in-memory block.
- The stale comment in `src/persist.cpp` says `MAX_BLOCK_TXS = 10000`, while the enforced
  constant in `include/taz/types.hpp` is 7000; the tests use the constant.
