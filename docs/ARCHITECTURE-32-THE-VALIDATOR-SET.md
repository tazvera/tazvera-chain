# Tazvera Chain — architecture, part 32 of 100: the validator set

This is the thirty-second of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 7 covered finality and the commit-certificate rules; part 8 the consensus
state machine; part 6 the genesis commitment and chain identity; part 12 persistence; and
part 13 the node program. This part is the room called "the validator set": the fixed
four-key manifest a protocol-4 chain starts with, its canonical bytes, and how its hash is
bound into genesis and carried by the chain file and the node CLI.

## What the validator set is

Protocol 4 begins with exactly four validators of equal power. The set is an explicit
genesis input, not a live or on-chain update: once installed it does not change, and there
is no validator-registration, delegation, slashing or rotation transaction. The manifest is
therefore part of the definition of the chain, like the two genesis balances and the
producer list.

| File | Lines | What it is |
|---|---|---|
| `include/taz/consensus_validator_set.hpp` | 42 | `ValidatorSetEntry`, `ValidatorSetManifest`, the count/size constants, validation, encode/decode and hash declarations |
| `src/consensus_validator_set.cpp` | 127 | validation rules, 246-byte canonical encoding, strict decoding, hash and commitment check |
| `include/taz/chain.hpp`, `src/chain.cpp` | — | `Chain::set_validator_set()`, protocol-4 block metadata, V5 genesis commitment, certified append |
| `src/persist.cpp`, `src/export.cpp` | — | `genesis_validators` in the chain file, writer and loader |
| `tools/taznode/main.cpp` | 1,834 | `--validators` on `--init-genesis`, protocol-4 load output, refusal of one-shot production |

The constants are fixed in the header:

| Constant | Value | Meaning |
|---|---|---|
| `kProtocol4ValidatorCount` | `4` | exact number of validators |
| `kValidatorSetEntrySize` | `60` bytes | `20` address + `32` public key + `8` voting power |
| `kValidatorSetEncodedSize` | `246` bytes | `6` header bytes + `4 * 60` |
| magic | `TVSE` | first four bytes of the encoding |
| version | `1` | encoding version byte |
| hash domain | `TAZVERA/CONSENSUS/VALIDATOR-SET/v1` | prefix of the manifest hash preimage |
| genesis domain | `TAZVERA-GENESIS-V5` | used when the validator-set hash is present |

## The manifest and its rules

`ValidatorSetManifest` holds a `std::vector<ValidatorSetEntry>`. Each entry has an
`Address`, a `PubKey` and a `std::uint64_t voting_power` that defaults to `1`.
`validate_validator_set(manifest, &why)` checks, in this order:

1. the vector has exactly four entries;
2. for each entry: the address is not all zero, the public key is not all zero,
   `address_from_pubkey(public_key) == address`, and `voting_power == 1`;
3. no two entries share an address, and no two share a public key.

The failure sentences are exact: `"protocol-4 genesis requires exactly four validators"`,
`"validator address must not be zero"`, `"validator public key must not be zero"`,
`"validator address does not match public key"`,
`"initial validator voting power must be exactly one"`, `"duplicate validator address"` and
`"duplicate validator public key"`. Validation never mutates the manifest.

## Canonical encoding and strict decoding

`encode_validator_set()` validates the manifest first, then copies the entries and sorts
them by address ascending, so the order a caller supplied cannot change the bytes. The
output is replaced only on success; a failed encode leaves any existing output vector
untouched. The encoded layout is:

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | magic `TVSE` |
| 4 | 1 | version `1` |
| 5 | 1 | validator count `4` |
| 6 | 60 | entry 0: 20-byte address, 32-byte public key, 8-byte little-endian voting power |
| 66 | 60 | entry 1 |
| 126 | 60 | entry 2 |
| 186 | 60 | entry 3 |
| 246 | — | end |

`decode_validator_set()` requires exactly 246 bytes and checks, in order: size, magic,
version, count, then parses the four entries and validates the resulting manifest. As a
final canonicality check it re-encodes the parsed manifest and requires byte-for-byte
equality with the input, so unsorted entries are refused even though the set's hash would
not depend on order. Its diagnostic sentences include `"validator set has wrong encoded
size"`, `"invalid validator set magic"`, `"unsupported validator set version"`,
`"validator set count must be exactly four"` and `"validator set encoding is not canonical"`.
A failed decode leaves the destination manifest unchanged.

## Hashing and the genesis commitment

`validator_set_hash(manifest)` returns the all-zero `Hash32` when the manifest is invalid.
For a valid manifest it returns:

    SHA-256("TAZVERA/CONSENSUS/VALIDATOR-SET/v1" || canonical 246 bytes)

`validate_validator_set_commitment(manifest, expected)` requires the computed hash to be
nonzero and equal to `expected`.

`Chain::genesis_commitment()` switches to the `TAZVERA-GENESIS-V5` domain whenever a
validator set is present. Its fixed-shape preimage is the two genesis accounts sorted by
address (address and 8-byte big-endian balance each), then the 4-byte big-endian producer
count (zero allowed), the producer addresses, the 4-byte big-endian slot length, and finally
the 32-byte validator-set hash. A protocol-3 chain has no validator-set hash and keeps its
previous V2, V3 or V4 commitment byte for byte, so adding a validator set changes the
genesis commitment and therefore the chain identity.

## Chain integration

`Chain::set_validator_set(manifest)` is the only way a set enters a `Chain`. It refuses:

- an uninitialized chain with `"genesis is not initialized"`;
- a chain that already has a block after genesis with
  `"the validator set can only be set before the first block"`;
- a second call with `"the validator set is already set and never changes"`;
- an invalid manifest with `"invalid validator set: <validator error>"`.

On success it stores the manifest, sets block 0's `protocol_version` to `4`, stores the
manifest hash in block 0's `validator_set_hash`, and recomputes block 0's `previous_hash`
from the new genesis commitment. `Chain::protocol4()` is simply whether `validators_` has a
value. A protocol-4 chain's blocks carry `protocol_version = 4` and the same
`validator_set_hash`; block validation and commit-certificate metadata are covered in
part 7. Ordinary `append_block()` refuses a protocol-4 block without a parent certificate
(`"a protocol-4 block needs a commit certificate for its parent: use append_block_certified"`),
and `truncate_to()` refuses to roll back below the finalized height.

## The chain file

The top-level `protocol_version` field of the chain file is still `PROTOCOL_VERSION` (`3`);
a protocol-4 file is recognized by its `genesis_validators` array and its protocol-4 block
metadata, not by that top-level field. `src/export.cpp` writes:

- `genesis_validators`: absent on a protocol-3 chain; on a protocol-4 chain, an array of the
  four public keys in the stored manifest order (the normal path has them sorted by address);
- block 0 with `protocol_version: 4` and its `validator_set_hash`, and every later block
  with protocol-4 metadata.

The loader accepts the optional `genesis_validators` key alongside `genesis_producers` and
`genesis_slot_seconds`. When present it requires exactly four 64-hex public keys, derives
each address from its public key, validates the manifest, and requires the entries to be in
strictly ascending address order. It calls `set_validator_set()` before comparing the
genesis commitment and before replaying any block, so the commitment covers the set and
every replayed block and certificate is checked against the right validators. Protocol-3
files have no such key and their commitment is unchanged. The loader still requires every
block's `protocol_version` to be `3` or `4`, and replays blocks through `accept_block()`,
which enforces the protocol-4 rules.

## Node CLI

`taznode --init-genesis ... --validators <k1,k2,k3,k4>` creates a protocol-4 chain. The
argument is exactly four comma-separated 64-hex public keys; order is irrelevant, no spaces
or empty entries are accepted, and the node sorts the entries by derived address before
validating and calling `set_validator_set()`. Duplicate keys, a zero key, wrong counts,
non-hex keys, a repeated `--validators` flag and `--validators` without `--init-genesis`
are usage errors: the node prints the reason and exits `2`, writing no chain file. The
creation line includes `validators=4`, and the genesis commitment printed is the V5 value.

Loading a protocol-4 chain prints the ordinary loaded line plus
`validators=4 finalized=<height>`. Wrong pins and unreadable files still fail at startup
with exit `3`. One-shot block production (`--transfer`, `--register-asset`,
`--transfer-asset`) and `--produce-every` are refused on a protocol-4 chain with exit `3`
and a message directing the operator to the validator consensus runtime; signing-only
commands (`--sign-*`) and read-only API mode are not one-shot production and are not refused
by that check. The serve-side consensus runtime is described in part 7 and part 13.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_consensus_validator_set.cpp` | four equal-power unique validators accepted; canonical order and deterministic hash; missing/extra/duplicate/unequal sets; zero keys, address-binding mismatch, power changes; commitment matches; malformed and non-canonical encodings; protocol-3 genesis contract unchanged |
| `tests/test_consensus_validator_set_atomicity.cpp` | failed encode/decode preserves existing output/destination; exact diagnostics for size, magic, version, count, non-canonical order, address mismatch, duplicate, power and missing validator; invalid hash is zero without mutating input; commitment rejects zero/wrong hash and accepts round-trip |
| `tests/test_chain_genesis_validators.cpp` | V5 commitment binds the validator set; different sets yield different genesis commitments; protocol-3 commitment unchanged; chain file `genesis_validators` round-trip; loader rejects malformed/non-ascending sets and rebuilds before replay |
| `tests/test_node_init_validators.cpp` | `--init-genesis --validators`; key order does not change the chain; `validators=4` on creation and load; bad argument cases exit `2` and write nothing; protocol-4 one-shot production and `--produce-every` exit `3` and leave the file untouched |

## Boundaries and observations

- **Four, equal, fixed.** The count is a compile-time constant, voting power must be exactly
  `1`, and there is no code path that changes a validator set after genesis. A protocol-4
  chain that needs a different validator set is a different chain with a different genesis
  commitment.
- **The manifest is hashed canonically, but `set_validator_set()` stores it as given.**
  The CLI and the chain-file loader sort or require ascending address order before calling
  it. A direct library caller that passes an unsorted manifest gets a chain whose stored
  order differs from the canonical encoding; certificate validation sorts its own copy, but
  other consensus consumers build key vectors in the stored order (see part 7).
- **Invalid manifests have a zero hash.** `validator_set_hash()` is total and returns a
  zero hash rather than throwing; callers that accept an expected hash must use
  `validate_validator_set_commitment()` or validate the manifest first, as the chain and
  genesis paths do.
- **The chain file's top-level protocol version did not move.** A reader that only checks
  the top-level field sees `3`; protocol 4 is carried by `genesis_validators` and the block
  metadata. This preserves the old file shape for protocol-3 chains.
- **One-shot signing/production is not consensus.** On a protocol-4 chain the node will not
  let a one-shot command or `--produce-every` append a block; blocks must come through the
  validator consensus runtime. Signing-only commands still emit a transaction JSON for
  submission, and the state-preview check is only a local validation, not finality.

The manifest rules, sizes, domain strings, failure sentences and CLI behaviour above are
taken from `include/taz/consensus_validator_set.hpp`, `src/consensus_validator_set.cpp`,
`src/chain.cpp`, `src/persist.cpp`, `src/export.cpp`, `tools/taznode/main.cpp` and the four
test files named in the table at this commit. Anything not exercised by those tests is
marked not verified rather than assumed.
