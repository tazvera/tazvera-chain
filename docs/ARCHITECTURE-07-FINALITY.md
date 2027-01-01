# Tazvera Chain — architecture, part 7 of 100: finality

This is the seventh of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does
today, not a plan. Part 1 is the map; part 2 is the transaction; part 3 is the state;
part 4 is the block; part 5 is the chain file; part 6 is the chain object and fork
choice; this part is the room called "finality".

Finality here is the protocol-4 commit mechanism: a fixed set of four equal-power
validators signs votes, a quorum of three non-nil precommits for one block forms a
commit certificate, and the chain accepts a block only when it carries the certificate
of its parent. The machinery spans isolated encoding/validation modules, a durable
anti-double-sign record, an offline state machine, a gossip cache, a socket-free
`ConsensusRuntime`, the chain-side finality hooks, and the `taznode --serve` wiring.
The design target is a CometBFT-style BFT protocol (CometBFT v0.40.0 vote semantics),
but it is a local development capability, not a public-network readiness claim.

Part 6 covers `Chain`, fork choice and rollback, including where the finality hooks sit
on the chain object. This part covers the mechanics those hooks enforce: validator-set
validation, vote and certificate wire formats, the durable safety store and state
machine, the gossip layer, the runtime loop, the node integration, and the known gaps.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/consensus_vote.hpp`, `src/consensus_vote.cpp` | `VoteStep`, `VoteMessage`, `vote_sign_bytes()`, `encode_vote()`, `decode_vote()`, `sign_vote()`, `validate_vote()` |
| `include/taz/consensus_validator_set.hpp`, `src/consensus_validator_set.cpp` | `ValidatorSetEntry`, `ValidatorSetManifest`, `validate_validator_set()`, `encode_validator_set()`, `decode_validator_set()`, `validator_set_hash()`, `validate_validator_set_commitment()` |
| `include/taz/consensus_certificate.hpp`, `src/consensus_certificate.cpp` | `CommitCertificate`, quorum and size constants, `encode_commit_certificate()`, `decode_commit_certificate()`, `validate_commit_certificate()`, `validate_protocol4_block_metadata()` |
| `include/taz/consensus_safety.hpp`, `src/consensus_safety.cpp` | `ConsensusSafetyRecord`, `DurableSafetyStore`, `ConsensusPhase`, `ConsensusStateSnapshot`, `ConsensusStateMachine` |
| `include/taz/consensus_gossip.hpp`, `src/consensus_gossip.cpp` | `ConsensusGossipCache`, gossip limits, `send_consensus_vote()`, `send_consensus_certificate()`, `receive_consensus_gossip()` |
| `include/taz/consensus_runtime.hpp`, `src/consensus_runtime.cpp` | `ConsensusWireMessage`, `ConsensusClock`, `ConsensusRuntimeConfig`, `ConsensusRuntime` |
| `include/taz/chain.hpp`, `src/chain.cpp` | protocol-4 chain hooks: `protocol4()`, `validator_set()`, `finalized_height()`, `finalize_tip()`, `append_block_certified()`, protocol-4 checks in `verify()` and the finality guard in `truncate_to()` |
| `include/taz/block.hpp`, `src/block.cpp` | `consensus_round`, `validator_set_hash`, `last_commit_certificate` fields and their commitment in `Block::hash()` |
| `include/taz/net.hpp` | consensus message type numbers, frame and payload limits |
| `tools/taznode/main.cpp` | consensus CLI options, validator seat from `--identity`, safety-file path, serve-loop ticks and dials, consensus exchange after sync/relay, protocol-4 production refusals |
| `docs/DESIGN-CONSENSUS.md` | the design record, slices, operational boundary and open items |
| `tests/test_consensus_vote.cpp`, `tests/test_consensus_validator_set.cpp`, `tests/test_consensus_certificate.cpp`, `tests/test_consensus_safety.cpp`, `tests/test_consensus_gossip.cpp`, `tests/test_consensus_runtime.cpp`, `tests/test_chain_finality.cpp`, `tests/test_chain_p4_simulation.cpp`, `tests/test_chain_genesis_validators.cpp`, `tests/test_node_consensus.cpp` | the tests listed under "Tests" at the end |

Constants used by this part:

| Name | Value | Where used |
|---|---|---|
| `kProtocol4ValidatorCount` | `4` | fixed validator set; quorum, certificate and safety-vote limits |
| `kCommitCertificateQuorum` | `(2 * 4) / 3 + 1 = 3` | minimum matching precommits in a certificate or proof |
| voting power | `1` for every validator | `validate_validator_set()` requires exactly `1` |
| `kVoteEncodedSize` | `234` bytes | exact encoded vote size; also `kMaxConsensusVoteMessageBytes` |
| `kMaxVoteChainIdBytes` | `50` | maximum chain ID bytes in a vote, validator-set-safe safety record |
| `kValidatorSetEncodedSize` | `246` bytes (`6 + 4 * (20 + 32 + 8)`) | exact validator-set encoding |
| `kCommitCertificateHeaderSize` | `50` bytes (`4 + 1 + 1 + 8 + 4 + 32`) | certificate header |
| `kMinCommitCertificateEncodedSize` / `kMaxCommitCertificateEncodedSize` | `752` / `986` bytes (`50 + 3 * 234` .. `50 + 4 * 234`) | certificate bounds in code and gossip messages |
| vote magic / version | `TVOT` / `1` | vote wire header |
| certificate magic / version | `TVCC` / `1` | certificate wire header |
| validator-set magic / version | `TVSE` / `1` | validator-set encoding |
| vote signing domain | `TAZVERA/CONSENSUS/VOTE/v1` | prefix of `vote_sign_bytes()` |
| validator-set hash domain | `TAZVERA/CONSENSUS/VALIDATOR-SET/v1` | prefix of `validator_set_hash()` |
| last-certificate block-hash domain | `TAZVERA/CONSENSUS/LAST-COMMIT-CERT/v1` | prefix of the certificate hash committed in a protocol-4 block |
| `kMsgConsensusVote` / `kMsgConsensusCertificate` / `kMsgConsensusProposal` / `kMsgConsensusEnd` | `10` / `11` / `12` / `13` | network message types |
| `kMaxConsensusProposalBytes` | `1 MiB` (`1024 * 1024`) | one proposal block (export JSON) |
| `kMaxConsensusVotesPerMessage` / `kMaxConsensusCertificatesPerMessage` | `1` / `1` | one vote or one certificate per logical message; existing complete frame ceiling stays `64 KiB` |
| `kMaxRememberedConsensusVotes` / `kMaxRememberedCommitCertificates` | `4096` / `1024` | gossip deduplication cache limits |
| `kMaxGossipPeersPerMessage` | `64` | peer references stored per remembered vote/certificate |
| `kMaxIgnoredConsensusMessagesPerRead` | `32` | skipped/duplicate messages allowed while waiting for a new one |
| safety record magic / version | `TZSAFE6\0` / `2` | durable record header |
| safety record size limit | `4096` bytes | encoded record maximum |
| default consensus timeout | `3000` ms base | CLI default; phase timeout is `base * 2^min(round, 6)` |
| CLI timeout range | `100..60000` ms | accepted `--consensus-timeout-ms` |
| per-read outbox/body limits in runtime | `kMaxBodiesPerHeight = 16`, `kMaxVotesPerHeight = 512` | `ConsensusRuntime` internal bounds |
| node consensus exchange receive limit | `256` messages | `taznode` consensus exchange loop |
| node consensus tick / dial cadence | tick every `50` ms; dial a configured validator every `200` ms after success, `1000` ms after failure | serve loop |
| node consensus inbound rate limits | `600` attempts per 60-second window per source address and per proven key; IP failure cooldown after `50` failures | consensus-mode `PeerRateLimiter` / `AuthenticatedPeerSyncLimiter` |
| node consensus listener | backlog `16`, reuse-address requested | only when a consensus runtime is active |

## What finality means here

Protocol 4 exists only when `Chain::set_validator_set()` has installed a validator
manifest at genesis (part 6). On such a chain:

- A block is **final** when a valid commit certificate exists for exactly that block and
  height.
- A certificate is valid when it holds `3` or `4` distinct validator precommits for the
  same height, round and non-zero block hash, every vote is a non-nil `PRECOMMIT` with
  the expected chain ID and genesis commitment, and every Ed25519 signature verifies
  against the validator at that canonical index.
- A commit certificate is produced in `ConsensusStateMachine` from three matching
  non-nil precommits in one round, and is checked again by
  `validate_commit_certificate()` before it is used.
- A block at height `h >= 2` carries the commit certificate for height `h - 1` in its
  `last_commit_certificate` field; a height-1 block and genesis carry none. This makes
  every accepted block after height 1 prove finality of its parent.
- The tip's own certificate is not embedded in its block hash. It is supplied by
  `Chain::finalize_tip()` or found inside the tip's child block, and is held only in
  memory as `tip_certificate_`.

There are no weighted stakes, delegations, on-chain validator updates, slashing or
rewards. `validate_validator_set()` requires exactly four unique Ed25519 identities with
voting power `1`. The validator set is genesis input and cannot change later.

## Validator set: manifest, encoding and commitment

`ValidatorSetManifest` holds a vector of `ValidatorSetEntry { address, public_key,
voting_power }`. `validate_validator_set(manifest, &why)` checks, in order:

1. exactly `kProtocol4ValidatorCount` (`4`) validators;
2. for every entry: address is not all zero, public key is not all zero,
   `address_from_pubkey(public_key) == address`, and `voting_power == 1`;
3. every pair of entries has distinct addresses and distinct public keys.

Error strings are `"protocol-4 genesis requires exactly four validators"`,
`"validator address must not be zero"`, `"validator public key must not be zero"`,
`"validator address does not match public key"`,
`"initial validator voting power must be exactly one"`, `"duplicate validator address"`
and `"duplicate validator public key"`.

`encode_validator_set()` validates first, then copies the entries and **sorts by address
ascending**, so manifest insertion order cannot change the encoding. The fixed
246-byte layout is:

- bytes 0..3 magic `TVSE`;
- byte 4 version `1`;
- byte 5 validator count `4`;
- then four entries of 60 bytes each: 20-byte address, 32-byte public key, 8-byte
  little-endian `uint64_t` voting power.

`decode_validator_set()` requires exactly 246 bytes, checks magic, version and count,
parses four entries, validates the manifest, re-encodes it and requires byte-for-byte
equality with the input (so an unsorted or non-canonical encoding is refused). Its error
strings include `"validator set has wrong encoded size"`, `"invalid validator set
magic"`, `"unsupported validator set version"`, `"validator set count must be exactly
four"` and `"validator set encoding is not canonical"`.

`validator_set_hash(manifest)` returns all-zero bytes if the manifest is invalid.
Otherwise it returns `SHA-256("TAZVERA/CONSENSUS/VALIDATOR-SET/v1" || canonical 246
bytes)`. `validate_validator_set_commitment(manifest, expected)` requires the computed
hash to be nonzero and equal to `expected`. The set's hash is stored in block 0's
`validator_set_hash` and in every protocol-4 block, and the hash itself is covered by
the genesis V5 commitment (part 6).

The CLI's `--validators` sorting and the chain-file loader's ascending-order requirement
both put the manifest in address order before calling `Chain::set_validator_set()`.
`set_validator_set()` itself validates the manifest and stores it as given; certificate
validation sorts its own copy by address, while `ConsensusStateMachine`,
`DurableSafetyStore`, `ConsensusGossipCache` and the library build public-key vectors in
the manifest's stored order. A direct caller supplying an unsorted manifest to
`set_validator_set()` is therefore not normalised on that path (see "Observations").

## Vote message: fields, canonical bytes and signing

`VoteMessage` carries `chain_id`, `genesis_commitment`, `height` (`uint64_t`), `round`
(`uint32_t`), `step` (`VoteStep::Prevote = 0x01`, `VoteStep::Precommit = 0x02`), `is_nil`,
`block_hash`, `timestamp_seconds` (`int64_t`), `timestamp_nanos` (`uint32_t`),
`validator_address` (20 bytes), `validator_index` (`uint32_t`) and a 64-byte Ed25519
`signature`.

### Shape checks

`valid_shape()` (shared by signing, encoding and validation) refuses:

- empty chain ID, chain ID longer than 50 bytes, or a NUL byte inside it
  (`"chain ID length is outside 1..50 bytes"`, `"chain ID contains a NUL byte"`);
- height `0` or above `INT64_MAX` (`"height must be in 1..INT64_MAX"`);
- round above `INT32_MAX` (`"round must be in 0..INT32_MAX"`);
- a step other than prevote/precommit (`"step must be PREVOTE or PRECOMMIT"`);
- validator index above `INT32_MAX` (`"validator index must be in 0..INT32_MAX"`);
- nanos `>= 1,000,000,000` (`"timestamp nanoseconds must be below 1e9"`);
- a nil vote with a nonzero block hash (`"nil vote must have an all-zero block hash"`)
  or a non-nil vote with an all-zero block hash (`"non-nil vote must have a nonzero
  block hash"`);
- an all-zero validator address (`"validator address must not be all zero"`).

### Wire layout (`encode_vote` / `decode_vote`)

The encoded vote is exactly `kVoteEncodedSize = 234` bytes:

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | magic `TVOT` |
| 4 | 1 | wire version `1` |
| 5 | 1 | chain ID byte length |
| 6 | 50 | chain ID bytes, zero-padded to 50 |
| 56 | 32 | genesis commitment |
| 88 | 8 | height, little-endian `uint64_t` |
| 96 | 4 | round, little-endian `uint32_t` |
| 100 | 1 | step (`1` prevote, `2` precommit) |
| 101 | 1 | nil flag (`0` or `1`) |
| 102 | 32 | block hash |
| 134 | 8 | timestamp seconds, little-endian two's-complement `int64_t` |
| 142 | 4 | timestamp nanos, little-endian `uint32_t` |
| 146 | 20 | validator address |
| 166 | 4 | validator index, little-endian `uint32_t` |
| 170 | 64 | Ed25519 signature |

`decode_vote()` refuses any length other than 234 (`"vote must be exactly 234 bytes"`),
bad magic (`"bad vote magic"`), a bad version (`"unsupported vote wire version"`), an
invalid chain length (`"invalid chain ID length"`), nonzero padding after the chain ID
(`"non-canonical chain ID padding"`), a nil marker other than 0/1 (`"nil marker must be
0 or 1"`), any shape failure, and any byte sequence that does not re-encode identically
(`"vote encoding is not canonical"`).

### Signing bytes

`vote_sign_bytes(vote)` returns an empty vector for an invalid shape; otherwise the
preimage is, in order:

1. the literal domain `TAZVERA/CONSENSUS/VOTE/v1` (no length prefix);
2. the 32-byte genesis commitment;
3. one byte for the step (`1` or `2`);
4. height as 8-byte little-endian signed integer (`sfixed64` in the CometBFT comment);
5. round as 8-byte little-endian integer (the `uint32_t` widened to `int64_t`);
6. one byte nil flag (`0` or `1`);
7. the 32-byte block hash;
8. 8-byte little-endian timestamp seconds;
9. 4-byte little-endian timestamp nanos;
10. one byte chain-ID length;
11. the chain-ID bytes.

Validator address, validator index and signature are **not** in the signing bytes; they
are envelope metadata checked against the selected public key. This matches the
pinned CometBFT-style profile described in `docs/DESIGN-CONSENSUS.md` (domain-separated
CanonicalVote fields plus Tazvera genesis commitment and a hash-only block target), not
byte-for-byte upstream protobuf `VoteSignBytes`. `test_consensus_vote.cpp` asserts that
changing identity metadata alone leaves the signing bytes unchanged while validation
fails.

`sign_vote(vote, private_seed)` derives the public key, overwrites
`vote.validator_address` with `address_from_pubkey(public_key)`, builds the signing
bytes and produces the deterministic Ed25519 signature. It does not set
`validator_index`; the caller does.

### Validation

`validate_vote(vote, expected_chain_id, expected_genesis, known_validators, &why)`:

1. runs the shape checks;
2. requires `vote.chain_id == expected_chain_id` (`"wrong chain ID"`);
3. requires `vote.genesis_commitment == expected_genesis` (`"wrong genesis
   commitment"`);
4. requires `vote.validator_index < known_validators.size()` (`"validator index is
   outside the known validator set"`);
5. requires `address_from_pubkey(known_validators[vote.validator_index]) ==
   vote.validator_address` (`"validator address does not match the indexed validator"`);
6. requires the Ed25519 signature over `vote_sign_bytes()` to verify under
   `known_validators[vote.validator_index]` (`"invalid Ed25519 vote signature"`).

It checks only the envelope and membership; state-machine round, lock, nil and
duplicate rules are separate.

## Commit certificate: encoding, validation and block metadata

`CommitCertificate { height, round, block_hash, votes }` carries a header and three or
four votes. `validate_shape()` checks:

- height in `1..INT64_MAX` (`"certificate height must be in 1..INT64_MAX"`);
- round `<= INT32_MAX` (`"certificate round exceeds INT32_MAX"`);
- non-zero `block_hash` (`"certificate block hash must not be zero"`);
- vote count is `3` or `4` (`"certificate requires three or four votes for the fixed
  four-validator set"`).

It copies the votes and sorts them by `validator_index` ascending, then requires no
duplicate index, every vote to match the certificate's height, round and block hash,
every vote to be a non-nil `PRECOMMIT`, and every vote to encode as a valid vote.
Resulting errors include `"certificate contains a duplicate validator"`,
`"certificate votes have different heights"`, `"certificate votes have different
rounds"`, `"certificate contains a non-PRECOMMIT vote"`, `"certificate contains a nil
precommit"` and `"certificate votes target different block hashes"`.

### Encoding

`encode_commit_certificate()` writes a 50-byte header and then the sorted votes, each
234 bytes:

- bytes 0..3 magic `TVCC`;
- byte 4 version `1`;
- byte 5 vote count (`3` or `4`);
- bytes 6..13 height, little-endian `uint64_t`;
- bytes 14..17 round, little-endian `uint32_t`;
- bytes 18..49 block hash;
- bytes 50.. end: each vote in `encode_vote()` form, sorted by canonical validator
  index.

The encoded size is always `50 + count * 234`: `752` for three votes, `986` for four.
Encoding accepts unsorted input and sorts it; it does not verify signatures, chain ID
or genesis commitment, which is the job of `validate_commit_certificate()`.

`decode_commit_certificate()` requires a size within `752..986` (`"certificate size is
outside the fixed 3-or-4-vote bounds"`), checks magic (`"invalid commit-certificate
magic"`), version (`"unsupported commit-certificate version"`), count 3 or 4
(`"certificate vote count must be three or four"`), exact byte length for the count
(`"certificate byte length does not match its vote count"`), decodes each vote, requires
strictly increasing validator index (`"certificate votes are not in canonical
validator-index order"`), re-encodes and requires identical bytes (`"commit-certificate
encoding is not canonical"`), and validates the certificate shape.

### Certificate validation

`validate_commit_certificate(certificate, expected_chain_id, expected_genesis,
validator_set, &why)` validates the manifest first, validates the certificate shape,
then sorts a copy of the validator set by address to build the public-key array indexed
`0..3`. Each vote is passed through `validate_vote()` with that array. Thus a
certificate is accepted only when it has 3 or 4 unique indexed validators, every vote
is a matching non-nil precommit for the same height, round and nonzero hash, every
address matches its indexed public key, and every signature verifies under the expected
chain ID and genesis commitment.

### Protocol-4 block metadata

`validate_protocol4_block_metadata(block, expected_chain_id, expected_genesis,
validator_set, &why)` is called from `Chain::verify()` on every protocol-4 block. In
order it checks:

- `block.protocol_version == 4` (`"block metadata validation requires protocol 4"`);
- `block.chain_id == expected_chain_id` (`"block has wrong chain ID"`);
- `block.consensus_round <= INT32_MAX` (`"block consensus round exceeds INT32_MAX"`);
- the validator set is valid;
- `block.validator_set_hash == validator_set_hash(validator_set)` (`"block
  validator-set hash does not match the genesis validator set"`).

Then by height:

- **height 0 (genesis):** `previous_hash == expected_genesis` (`"protocol-4 genesis
  block does not carry the pinned genesis commitment"`), `consensus_round == 0`
  (`"protocol-4 genesis block round must be zero"`), empty certificate (`"genesis block
  must not carry a prior commit certificate"`).
- **height 1:** empty `last_commit_certificate` (`"height-1 block must not carry a
  prior commit certificate"`).
- **height >= 2:** non-empty certificate (`"block is missing its previous-height commit
  certificate"`), decodable, valid under `validate_commit_certificate()`, whose height is
  exactly `block.height - 1` (`"last commit certificate does not certify the parent
  height"`) and whose `block_hash` equals `block.previous_hash` (`"last commit
  certificate does not certify the parent block hash"`).

`Block::hash()` commits the protocol-4 fields only when `protocol_version == 4`:
`consensus_round` (4-byte little-endian), `validator_set_hash` (32 bytes), and a 32-byte
hash of the certificate bytes. The certificate hash is all-zero when
`last_commit_certificate` is empty; otherwise it is `SHA-256("TAZVERA/CONSENSUS/LAST-
COMMIT-CERT/v1" || certificate bytes)`. Protocol-3 block hashes are unchanged, and the
protocol-4 fields are inert there (the JSON exporter/parser also round-trips them, and
the chain-file parser rejects consensus metadata on a protocol-3 block).

## Chain-side finality hooks

These are the finality members on `Chain` (part 6 records their place in the chain API):

- `finalized_height()` returns `0` for a protocol-3 or empty chain. On a protocol-4
  chain it returns the tip height when `tip_certificate_` is set; otherwise it returns
  `tip - 1` when `tip >= 2` (the tip itself carries its parent's certificate), and `0`
  for heights 0 and 1.
- `finalize_tip(certificate)` refuses a protocol-3 chain (`"this is a protocol-3 chain:
  there is no finality to give"`), a chain with fewer than two blocks (`"genesis needs no
  certificate"`), a certificate for a different height (`"the certificate is for another
  height than the tip"`), a certificate for a different block hash (`"the certificate is
  for another block than the tip"`), and an invalid certificate (`"invalid certificate: "
  + why`). On success it stores the certificate in `tip_certificate_`.
- `accept_block()` and `commit_block()` clear `tip_certificate_` because the old tip
  certificate does not belong to a new tip.
- `truncate_to(height)` refuses on a protocol-4 chain to truncate below
  `finalized_height()` (`"cannot roll back below block <N>: it is final"`). A rebuild
  replays through `accept_block()` with `NO_TIMESTAMP_LIMIT`, so every certificate in
  the remaining prefix is re-verified.
- `append_block()` and `append_block_signed()` refuse any protocol-4 chain with `"a
  protocol-4 block needs a commit certificate for its parent: use
  append_block_certified"`. `append_block_certified()` refuses a protocol-3 chain (`"this
  is a protocol-3 chain: use append_block"`), prepares a block, fills protocol 4,
  `consensus_round`, `validator_set_hash` and `last_commit_certificate`, optionally
  enforces the producer signature when the chain has producers, and then passes the
  block through `accept_block()` — the same gate as a peer block.

`tip_certificate_` is not written to the chain file. After a save/load or a truncation
rebuild, the reloaded chain reports `finalized_height()` as the tip's parent until the
certificate is supplied again or the tip's child arrives; this known gap is pinned in
`tests/test_chain_p4_simulation.cpp`.

## Durable safety store

`DurableSafetyStore` is the per-validator anti-double-sign record. It is bound to one
chain ID, one genesis commitment, one local validator address/index and the fixed
validator manifest. Its constructor takes the record path, those bindings and an
optional `post_write_fault` callback used only for deterministic failure tests. The
store is non-copyable; a successful `persist_*` call has completed durable flush before
returning `true`, and callers must not release a vote before that success.

### Record contents

`ConsensusSafetyRecord` holds:

- `chain_id`, `genesis_commitment`;
- current `height`, `round`;
- separate `has_prevote` / `prevote` and `has_precommit` / `precommit` slots for the
  current height and round (both complete signed vote envelopes; nil is stored as a real
  vote);
- lock state: `has_locked_block`, `locked_block`, `locked_round`;
- valid-round state: `has_valid_block`, `valid_block`, `valid_round`;
- commit marker: `height_committed`, `committed_block`, `commit_round`;
- `sequence` (`uint64_t`), incremented on every successful durable change.

### Encoding, checksum and file handling

A record begins with the 8-byte magic `TZSAFE6\0` and 4-byte little-endian version `2`,
then a 2-byte chain-ID length and bytes, genesis commitment, local address, local
index, height, round, the two vote presence flags and envelopes, lock flag/block/round,
valid flag/block/round, commit flag/block/round, sequence, and a trailing 32-byte
SHA-256 checksum over all preceding bytes. The encoded record must not exceed 4096
bytes (`"safety record exceeds its size limit"`). Decoding checks truncation, magic,
checksum, version/chain-ID length, chain/genesis/local-validator binding, vote
envelopes, vote presence/order, lock and valid-round consistency, commit-marker
consistency, and a nonzero height and sequence. Error strings include `"safety record is
truncated"`, `"safety record magic is invalid"`, `"safety record checksum mismatch"`,
`"safety record belongs to a different chain or genesis"`, `"safety record belongs to a
different local validator"`, `"persisted PREVOTE does not match its safety record"`,
`"persisted PRECOMMIT has no preceding PREVOTE"`, `"persisted lock is missing a
matching-or-newer valid-round state"` and `"persisted non-NIL PRECOMMIT does not match
the durable lock"`.

The record path is rejected if it is a symlink (`"safety record path must not be a
symlink"`). A sidecar `<path>.lock` is opened and held with an exclusive non-blocking
OS lock: `flock(LOCK_EX | LOCK_NB)` on POSIX and
`LockFileEx(...LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY...)` on Windows. A
single byte marker `'1'` records that the store has been initialized; the marker is
durably written (`fsync` / `FlushFileBuffers`) on the first successful load/persist.
Failure to acquire the lock gives `"another process holds this validator safety record
lock"`; a marker of any size other than 0 or 1, or a byte other than `'1'`, gives
`"safety lock marker is corrupt"`. If the marker says initialized but the record file
is missing, `load()` fails closed with `"durable safety record is missing after prior
signing"` rather than treating the validator as new. A missing record with an
uninitialized marker is accepted as an empty record for later `advance_to()`.

Updates are written to a unique temporary file next to the record, flushed, then
atomically renamed over the record (`rename()` on POSIX with parent-directory fsync,
`MoveFileExW(...MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` on Windows), and
the lock marker is durably written. The in-memory record is replaced only after the
write, optional post-write fault check and marker write succeed. On any failure the
store sets `loaded_ = false` and returns `"durable safety write or post-write
verification failed"` (or the equivalent commit-marker message), so the caller must
reload and must not release the vote. A `post_write_fault` returning `false` triggers
the same path even if the bytes reached disk: on reload the just-written record is
present, which is exactly the fail-closed behaviour tested in `s12`.

### `load()`

1. Rejects empty path or invalid chain ID (`"safety store path or chain ID is
   invalid"`).
2. Acquires the sidecar lock and checks its marker.
3. Requires the manifest and the local address/index to match
   (`"local validator identity does not match the canonical validator set"`).
4. Checks the record path for a symlink.
5. If the record is absent: accepts an empty record only when the lock marker is not
   initialized; otherwise fails closed.
6. If present: reads at most 4096 bytes, decodes and validates the record, marks the
   lock initialized, and sets `loaded_ = true`.

### `advance_to(height, round)`

Requires a loaded store and ranges `height in 1..INT64_MAX`, `round <= INT32_MAX`
(`"consensus height or round is outside the supported range"`).

- First position (`record_.height == 0`): sets height and round.
- Same height, same round: returns `true` without writing.
- Same height, later round: refused if the height is already committed (`"a committed
  height cannot advance to another round"`); refuses backward rounds (`"consensus
  round must advance monotonically"`); otherwise moves the round and clears both vote
  slots (lock/valid state is preserved).
- Next height (`height == record_.height + 1`): requires the current height to be
  committed (`"the previous height must have a verified commit certificate before
  advancing"`) and the new round to be 0 (`"a new height must begin at round zero"`),
  then resets the record to the new height and round (clearing votes, lock, valid and
  commit state).
- Any other height: `"consensus height cannot move backward or skip a height"`.
- Sequence exhaustion is refused (`"safety record sequence is exhausted"`); each write
  increments `sequence` and persists the canonical record.

### `persist_valid_round_proof(proof)`

Records a prior-round non-nil prevote polka for the current height. Requires a loaded
store, an active uncommitted height, and 3 or 4 votes (`"valid-round proof requires an
active height and three or four votes"`). Every vote must be a matching non-nil
prevote for one block hash, the current height and one earlier round (`proof_round <
record_.round`), with unique valid validator indices and valid signatures. Because the
record stores no historical local signature, the proof must contain at least three
external (non-local) signers (`"valid-round proof must be supported by the three other
validators"`). The target must be nonzero and round/block must not move backward or
conflict with an existing valid-round entry. Re-recording the same valid block/round is
a no-op returning `true`; otherwise it updates `valid_block`/`valid_round` and writes
durably. It does not change the lock; a later `persist_prevote_proof()` does that.

### `persist_vote(vote)`

Requires a loaded store; validates the vote against chain ID, genesis commitment and
the validator set with `validate_vote()`, then requires signer and address to be the
local validator (`"vote signer is not this safety store's local validator"`). It then
handles position:

- First height (`record_.height == 0`): takes the vote's height/round.
- Older height: `"refusing to sign an old height"`.
- Next height: only exactly `record_.height + 1` (`"height may advance only one step at
  a time"`), only after the previous height is marked committed (`"the previous height
  must have a verified commit certificate before signing the next height"`), and only
  at round 0 (`"a new height must begin at round zero"`); otherwise it resets to that
  height/round.
- Same height: older round is refused (`"refusing to sign an old round"`); a later
  round is refused once committed (`"a committed height cannot sign in a later round"`)
  and otherwise clears both vote slots and moves the round.

For the selected step:

- If that step already holds a vote, an exact byte-identical retransmission returns
  `true` without a write; any different vote returns `"conflicting second vote for the
  same height, round, and step"`.
- Any vote after `height_committed` returns `"a committed height cannot sign another
  vote"`.
- A locked validator must prevote its locked block, never NIL (`"a locked validator must
  PREVOTE its locked block, not NIL"`). Prevoting a different block requires a stored
  valid-round state for exactly that block with `valid_round >= locked_round` and
  `valid_round < vote.round` (`"conflicting PREVOTE requires a durable prior-round POL
  at least as new as the lock"`).
- A precommit requires a prevote in the same round (`"PRECOMMIT cannot be persisted
  before this round's PREVOTE"`); a non-nil precommit must match the durable locked block
  (`"non-NIL PRECOMMIT must match the durable locked block"`).

On success the vote slot is filled, `sequence` incremented, and the record written
durably. The returned `true` is the caller's permission to release the vote.

### `persist_prevote_proof(current_round_proof)`

Records a current-round 3-or-4 non-nil prevote polka as both `valid_round` and lock.
Requires a loaded, uncommitted active height and 3 or 4 votes (`"current PREVOTE polka
requires an active height and three or four votes"`), all matching the record's height
and current round, one nonzero block hash, unique validator indices, and valid
signatures (`"current PREVOTE polka votes do not agree on one block and round"`,
`"current PREVOTE polka contains a duplicate validator"`). If the local vote is absent
from the proof or differs from the stored vote, the proof must contain three external
signers (`"current polka requires three external votes if the local signature is absent
or conflicts"`). It rejects a conflicting polka at the same round (`"conflicting
PREVOTE polkas at the same height and round"`, `"conflicting lock certificate at the
same height and round"`), returns `true` without writing if the same lock and valid
block/round are already stored, and otherwise moves both lock and valid block/round to
the polka and writes durably.

### `mark_height_committed(commit_proof)`

Requires a loaded store with an active height (`"there is no active height to commit"`).
If already committed, an empty proof or a proof whose first vote matches the stored
height, commit round and block returns `true` idempotently; a different target or round
returns `"height is already committed to a different block or round"`. Otherwise the
proof must contain 3 or 4 non-nil precommit votes for the record's height, one round
`<= record_.round`, one nonzero block hash, unique valid validator indices and valid
signatures. A missing or non-matching local vote requires three external signers
(`"commit certificate requires three external votes if the local signature is absent or
untracked"`). On success it sets `height_committed = true`, stores the block and commit
round, increments `sequence`, and writes durably (`"durable commit marker write or
post-write verification failed"` on failure). It does not accept or mutate a `Chain`.

## Consensus state machine

`ConsensusStateMachine` is an offline protocol-4 transition engine. It takes the chain
ID, genesis commitment, validator manifest and local validator index. It has no clock,
network, block acceptance or protocol-3 access. It holds a `ConsensusStateSnapshot`
(height, round, phase, proposal data, commit data, lock and valid-round state),
prevote/precommit slot maps per round (`std::array<std::optional<VoteMessage>, 4>`), and
an optional `proposal_valid_round_`.

Phases are `Propose -> Prevote -> Precommit -> Commit`. `start_height(height)` accepts
only height 1 for a fresh machine, or exactly `previous + 1` after a committed phase
(`"consensus height must advance exactly one step"`, `"next height cannot start before
the current height commits"`), and resets the snapshot to `Propose` at round 0.

### `accept_proposal(height, round, proposer_index, expected_proposer_index, block_hash, block_valid, valid_round)`

Requires `phase == Propose`, matching height and round (`"proposal does not match the
current PROPOSE state"`), a proposer index in range and equal to the expected proposer
(`"proposal was not sent by the deterministic proposer"`), and a nonzero block hash
(`"proposal block hash must not be zero"`). It records the proposal, sets
`proposal_valid` from the caller, and moves to `Prevote` (even when the proposal is
invalid, allowing a NIL prevote). If a `valid_round` is supplied, it is retained only
when the block is valid, `valid_round < round`, and
`has_prevote_quorum(valid_round, block_hash)` is true (stored valid block/round or at
least three non-nil prevotes for that hash in that round). It then re-evaluates current
round votes.

### `observe_vote(vote)`

Requires an active height and matching current height and round (`"vote is not for the
current height and round"`), then validates the vote against the chain ID, genesis and
validator set. A duplicate exact vote is idempotent; a different vote for the same
validator/round/step is `"validator sent conflicting votes for the same height, round,
and step"`. If the vote is local, its content must obey the local decision rules:

- local prevote must satisfy `may_prevote()` (non-nil) or `may_prevote_nil()`, else
  `"local PREVOTE violates the current proposal or lock"`;
- local precommit requires `precommit_decided`, the same nil/non-nil outcome and, for
  non-nil, the current locked block, else `"local PRECOMMIT violates the decided block
  or NIL outcome"`.

Storing the vote triggers `evaluate_current_round_votes()`.

### Vote quorums, locking and commit

`evaluate_current_round_votes()` counts votes in the current round:

- A 3-of-4 non-nil prevote polka enters `has_locked_block` / `locked_block` /
  `locked_round = round` and `has_valid_block` / `valid_block` / `valid_round = round`;
  if the local validator has prevoted and had not already decided, phase moves to
  `Precommit` with a non-nil decision for the locked block.
- A 3-of-4 nil prevote quorum moves to `Precommit` with a nil decision only if the
  validator has locally prevoted and had not decided; a late non-nil polka does not
  undo a decided NIL precommit.
- If the machine had already persisted a current-round valid+lock state and the local
  prevote is present, it moves from `Prevote` to `Precommit` with a non-nil decision.
- A 3-of-4 non-nil precommit quorum for one block in the current round moves to
  `Commit`, setting `committed_block` and `commit_round`.

`may_prevote(block_hash)` requires phase `Prevote`. Without a lock it allows only the
valid current proposal's block. With a lock it allows the locked block, or a different
proposal block when that proposal is valid and carries a valid-round proof at least as
new as `locked_round`. `may_prevote_nil()` allows NIL only in `Prevote` with no lock and
no valid proposal. `may_precommit(block_hash)` allows a non-nil precommit only in
`Precommit`, when `precommit_nil` is false and the block equals the locked block.

### Timeouts

`on_timeout()` advances only the current phase and refuses without an active height
(`"no active consensus height"`):

- `Propose -> Prevote` (invalidates proposal validity);
- `Prevote -> Precommit` with NIL, but only after the local prevote is recorded
  (`"local PREVOTE must be durably recorded before its phase timeout"`);
- `Precommit -> next round Propose`, but only after the local precommit is recorded
  (`"local PRECOMMIT must be durably recorded before advancing the round"`) and only if
  the round is not `INT32_MAX` (`"consensus round is exhausted"`). Entering a new round
  clears that round's prevotes/precommits and proposal state.
- `Commit` refuses any timeout (`"a committed height cannot advance by timeout"`).

### Restore

`restore(record)` checks the machine's validator set/local index
(`"consensus state machine has an invalid validator set or local index"`), chain ID/
genesis/height/sequence bounds (`"durable consensus record belongs to a different chain
or has invalid position"`), that stored votes match the local index, validate as votes,
match the record's height/round and step, that a precommit has a preceding prevote,
and that lock, valid-round, non-nil precommit and commit-marker relationships are
consistent. It then rebuilds the current-round slot maps from the record, restores
proposal/lock/valid fields, and derives the phase: `Commit` when committed, `Precommit`
when a precommit exists or a current-round lock/prevote condition says so, `Prevote`
when a prevote or current-round lock exists, otherwise `Propose`. A restored machine
does not restore historical round vote slots beyond the current round.

## Gossip cache and wire messages

### Wire message types and limits

`include/taz/net.hpp` defines:

- `kMsgConsensusVote = 10`, one canonical 234-byte vote;
- `kMsgConsensusCertificate = 11`, one 752..986-byte certificate;
- `kMsgConsensusProposal = 12`, one block in export JSON, at most `1 MiB`;
- `kMsgConsensusEnd = 13`, empty; ends one side's consensus batch on a connection.

The existing complete wire-frame ceiling (`64 KiB`) still applies, so a consensus
vote/certificate is a single frame and chunking is not used for these envelopes.
`kMaxConsensusVotesPerMessage = 1` and `kMaxConsensusCertificatesPerMessage = 1`.
`send_consensus_vote()` encodes the vote and rejects any size other than 234;
`send_consensus_certificate()` encodes the certificate and rejects sizes outside
752..986.

### Cache

`ConsensusGossipCache` is constructed from chain ID, genesis commitment and validator
manifest; it is valid only when the chain ID is nonempty, at most 50 bytes, and the
manifest validates. It keeps:

- `votes_`: key `(height, round, step, validator_index)` with a digest
  `SHA-256(encoded vote)` and a set of peer public keys that have supplied/relayed it;
- `certificates_`: key `(height, round, block_hash)` with a digest
  `SHA-256(encoded certificate)` and peer set;
- `certified_blocks_`: height -> certified block hash;
- a durable-position floor: `minimum_height_`, `minimum_round_`,
  `minimum_height_committed_`.

`accept_vote(vote, authenticated_peer, disposition, why)`:

1. requires a valid cache;
2. requires the authenticated peer's public key to be one of the four validators
   (`"authenticated peer is not in the protocol-4 validator set"`);
3. validates the vote against the set (`validate_vote()`) — the **vote signer** may be
   any validator, independent of the authenticated sender (relay is allowed);
4. computes the slot key and SHA-256 digest;
5. rejects stale votes below the floor: `vote.height < minimum_height_`, or equal height
   with committed floor or `vote.round < minimum_round_` (`"vote is stale or its height
   is already committed"`);
6. if the slot exists: a different digest is rejected as `"conflicting vote for the
   same height, round, step, and validator"`; the same digest records the peer and
   returns `Duplicate`;
7. otherwise enforces the 4096-entry cache limit (`"vote deduplication cache is full;
   advance after durable finality"`) and the 64-peer-per-message limit (`"vote relay
   peer-reference limit reached"`), stores the entry and returns `New`.

`accept_certificate()` has the same sender-authentication pattern (sender must be a
validator; relay is allowed) and calls `validate_commit_certificate()` on the whole
certificate. It rejects a height below the floor (`"stale certificate is below the
durable committed-height floor"`), rejects a certificate at a height already recorded
with a different `block_hash` (`"conflicting valid certificates for the same height:
safety violation"`), treats an existing same-key certificate as `Duplicate`, enforces
1024 certificates / 64 peer references, and records the block hash for its height. A
certificate from an earlier round is still accepted when it is otherwise valid (the
cache rejects conflicting blocks, not earlier rounds at the same block).

`should_forward_vote(vote, target_peer)` and
`should_forward_certificate(certificate, target_peer)` return `true` exactly once per
target validator peer: the target must be in the validator set, the message must match
the remembered digest, the target must not already be recorded, and adding it must stay
under 64 peer references. The authenticated source is inserted on accept, so a message
is never echoed to its sender and cannot circulate indefinitely.

### `restore_safety_record(record)`

Called after loading the durable safety store and again whenever the store floor
advances. It validates the record's chain/genesis binding, height and sequence bounds
(`"durable safety record does not match this gossip cache or has an invalid
position"`), checks commit-marker consistency (`"durable committed-block marker is
inconsistent"`), refuses moving the floor backward (`"durable safety record would move
the gossip cache backward"`), refuses a committed-block mismatch with a previously
observed certificate (`"durable safety record conflicts with a previously observed
certificate"`), and refuses a record that forgets an observed commit marker (`"durable
safety record lost an already observed commit marker"`). It then sets the floor and
prunes votes/certificates/certified blocks below it. When `height_committed` is set, it
records `committed_block` at the current height so a restarted cache cannot accept a
conflicting certificate for a height already committed.

### `receive_consensus_gossip()`

The dedicated reader loops over `recv_message()`:

- `kMsgConsensusVote`: requires exactly 234 bytes (`"vote message must be exactly 234
  bytes"`), decodes and feeds `accept_vote()`; a duplicate is skipped.
- `kMsgConsensusCertificate`: requires 752..986 bytes (`"certificate message must be
  752..986 bytes"`), decodes and feeds `accept_certificate()`; a duplicate is skipped.
- any other message type: silently skipped as unrelated/unknown.

If more than 32 messages are skipped as duplicates or unrelated/unknown before a new
item, the read fails with `"too many duplicate messages on the consensus gossip
stream"` or `"too many unrelated or unknown messages on the consensus gossip stream"`.
The legacy `recv_message()` path and protocol-3 call sites are unchanged.

## ConsensusRuntime: the socket-free loop

`ConsensusRuntime` drives one validator's protocol-4 loop without sockets, threads or a
clock of its own. The caller supplies `ConsensusClock { monotonic_ms, unix_seconds }`,
feeds network messages through `on_message(type, payload, authenticated_peer, clock)`,
advances timers through `tick(clock)`, and collects outgoing messages from `outbox()`.
`ConsensusRuntimeConfig` contains the safety path, the validator private seed and public
key, `timeout_base_ms` (default 3000), an optional `persist_chain` callback and an
optional log callback. The runtime refuses to start if the chain is not protocol 4,
the public key is not in the validator set, or the public/private key pair does not
match. Its public lookups are `height()`, `round()`, `phase()`, `safety_record()`,
`local_index()` and static `proposer_index(height, round)`.

### `proposer_index`

The source formula is:

`proposer_index(height, round) = (height - 1 + round) % 4`

For example, with address-sorted validators `[A, B, C, D]` and no slot input, height 1
round 0 is index 0, height 1 round 1 is index 1, height 2 round 0 is index 1, and so on.
The current function takes only height and round; it does **not** consult F7 producer
slots or timestamps, even though `docs/DESIGN-CONSENSUS.md` (Slice 4) describes
round 0 as the F7 proposer with slot skipping applied. The code's actual behavior is a
pure rotation (see "Observations").

### Initialization and chain/safety reconciliation

`start(clock, &why)`:

1. calls `init()`: checks protocol-4 chain and validator membership, builds
   `DurableSafetyStore` and `ConsensusGossipCache`, loads the safety store, and if the
   loaded record has height 0 initializes it via `advance_to(chain.height() + 1, 0)`;
2. runs the `reconcile()` loop up to 4096 times, then rebuilds the state machine if the
   safety height equals `chain.height() + 1`;
3. logs the starting position and runs `drive()` (up to 256 internal steps per call).

`reconcile()` aligns the durable record with the chain:

- If `chain.height() < record.height`: the block at the recorded height is not yet in
  the chain; if not aligned, it tries to rebuild the machine when the chain is exactly
  one behind the record; otherwise waits.
- If the block at `record.height` is already in the chain and the record is not marked
  committed:
  - when `h < chain.height()`, it reads the certificate for block `h` from block
    `h + 1`'s `last_commit_certificate`; if that cannot be decoded it logs and stops;
  - when `h == chain.height()`, it uses `last_cert` if `tip_cert_known()` matches the
    tip height and hash; otherwise it waits for a peer's certificate;
  - it moves the safety record's round forward if the certificate round is higher
    (`advance_to(h, cert.round)`), calls `mark_height_committed(cert.votes)`, calls
    `chain.finalize_tip(cert)` when `h == chain.height()` and saves `last_cert` on
    success, and returns `true` so the caller loops.
- Once committed, it calls `advance_to(h + 1, 0)`, resets height-local state, rebuilds
  the state machine and gossip-cache floor, and logs `"consensus: height <N> round 0
  started"`.
- `rebuild_machine()` creates a fresh `ConsensusStateMachine`, calls `restore()` with
  the safety record, restores the gossip cache floor from the same record, and
  remembers any stored local prevote/precommit in the runtime's `votes` map and gossip
  cache. A restore failure logs, sets `stopped = true` and leaves the runtime inactive
  for consensus until reload.

`drive()` loops `step()` until no immediate progress is made. `step()`:

1. if stopped, returns false; if `reconcile()` changed something returns true;
2. if not aligned, returns false; if `chain.height() + 1 != record.height`, drops
   alignment and returns false;
3. applies a pending certificate first (`apply_commit()`);
4. if the state machine's round is ahead of the safety record's round, persists
   `advance_to(height, round)`, restores the gossip cache floor, re-feeds current-round
   votes and returns true;
5. evaluates the phase timer and performs one phase action:
   - **Propose:** if local validator is proposer, `try_propose()`; otherwise
     `try_accept_proposal()`; on timeout calls `on_timeout()` and returns true.
   - **Prevote:** if no recorded local prevote, casts the decided prevote (proposal
     block, locked block, or NIL) only when the state machine permits it; on timeout
     calls `on_timeout()`.
   - **Precommit:** if a current-round non-nil polka exists and the durable lock does
     not yet match it, calls `persist_prevote_proof()` with the matching current-round
     prevotes and returns true (stopping the runtime on failure); otherwise, if no
     recorded precommit, casts a non-nil precommit for the locked block when permitted
     or a nil precommit; on timeout calls `on_timeout()`.
   - **Commit:** assembles a certificate from matching current-round precommits and
     applies it.

A stopped runtime (chain-persist failure, safety persistence failure, unreadable
embedded certificate, restore failure) returns no outbox messages and rejects further
messages with `"consensus is stopped after a safety persistence failure"`.

### Timers

A timer key is `(height, round, phase)`. When the key changes, the runtime sets a
deadline of `clock.monotonic_ms + phase_timeout(round)`, where
`phase_timeout(round) = timeout_base_ms * 2^min(round, 6)`. Once the monotonic clock
reaches the deadline, `timer_expired()` is true and the phase action calls
`on_timeout()`. Timeouts are local phase timers; no finality is inferred from wall
clock time. Unlike the Slice 4 design text's 96-second cap, the source caps the
exponent at 6 (so with the 3000 ms default, the largest factor is `64`, not an explicit
96-second cap; the CLI sets the base and the runtime doubles it per round capped at 6).

### Proposals

`try_propose()`:

- refuses to build a fresh block at height `>= 2` unless the tip certificate is known
  (`tip_cert_known()`);
- if the state machine has a valid block whose body is known, re-proposes that body
  with its `valid_round`;
- otherwise builds an **empty** block on a copy of the chain with
  `append_block_certified({}, stamp, round, certificate_bytes, nullptr, nullptr,
  max_ts())`, where the timestamp is `max(unix_seconds, tip_timestamp + 1)`; at height
  `>= 2` the bytes are the encoded `last_cert` (the tip's certificate);
- stores the body in `bodies`, records the local validator as its direct sender,
  calls the state machine's `accept_proposal()` with the deterministic proposer index,
  and logs the proposal.

`try_accept_proposal()` looks at the body directly sent by the current round's
proposer (`direct[proposer]`), checks `block.height == chain.height() + 1` and
`block.consensus_round <= round`, and calls the state machine's `accept_proposal()`
with `block_acceptable()` as `block_valid`. `block_acceptable()` is a trial
`accept_block(block, max_ts())` on a copy of the chain, where `max_ts()` is
`clock.unix_seconds + chain.max_future_seconds()`.

`on_proposal(payload, peer, why)` parses a block with `parse_block_text()`, requires
its height to equal the safety record's current height (otherwise it returns `true` and
ignores it), stores the body in `bodies` (capped at 16 distinct bodies per height), and
records it in `direct[sender]` only if it is newer (higher `consensus_round`) than that
sender's previous block. A validator's own relay of another's block lands in `bodies`
but not in the proposer's `direct` slot, so it does not count as that proposer's
proposal.

### Votes and certificates in messages

`on_message()` refuses messages before `start()` (`"consensus is not running"`), after
stopping, from a peer not in the validator set (`"the peer is not one of the chain's
validators"`), or with an unknown type (`"not a consensus message type"`). On success
it drives the state machine immediately.

`on_vote()` decodes the vote, ignores votes for another height or for an already
committed height or an older round (returning `true`), feeds the gossip cache, ignores
duplicates, enforces the 512-votes-per-height cap (`"too many votes for one height"`),
stores the vote by `(round, step, validator_index)`, and passes current-round votes to
the state machine (a machine refusal is logged but does not fail the message).

`on_certificate()` decodes and validates the certificate. There are two paths:

- If the certificate is for `record.height - 1` (a parent height) or equals the current
  chain tip height (`>= 1`), it is treated as the tip certificate: it must match the
  exact tip height and hash, must not already be known (`tip_cert_known()`), and is
  passed to `chain.finalize_tip()`. Failure is `"certificate for the tip refused: " +
  error`. On success `last_cert` is set and `persist_chain` is invoked (its error is
  ignored on this path) and the event is logged.
- Otherwise, if the certificate height differs from the record height, it is ignored;
  if the record is already committed and the chain has reached that height, it is
  ignored; otherwise it is fed to the gossip cache and stored as `pending_commit` (a
  duplicate is ignored only if a pending commit already exists).

### Committing and applying a block

`assemble_commit()` takes the state machine's committed block and round, collects
matching non-nil precommits in validator order, requires at least 3, validates the
assembled certificate with `validate_commit_certificate()` (failure logs `"assembled
certificate is invalid: ..."`), and stores it in `pending_commit`.

`apply_commit()` requires a pending certificate and the block body for its hash. It
requires the certificate height to be `chain.height() + 1`, the body height to match,
and the body hash to equal the certificate hash; otherwise it clears the pending
certificate. It checks `block_acceptable()`; if the block is not acceptable it logs
`"a certified block is not acceptable on this chain; refusing to apply it"` and clears
the pending certificate. It then:

1. if the safety record does not already mark the height committed, advances to the
   certificate's round if needed (`advance_to(cert.height, cert.round)`) and calls
   `mark_height_committed(cert.votes)`. The safety record is made committed **before**
   the chain changes;
2. calls `chain.accept_block(body, max_ts())`; a chain refusal logs and stops the
   runtime (`stopped = true`);
3. calls `chain.finalize_tip(cert)` and logs any error;
4. sets `last_cert = cert`, clears `pending_commit`, and calls `cfg.persist_chain()`;
   a persistence failure logs `"cannot write the chain: ..."` and stops the runtime;
5. logs the committed height, round, short block hash and finalized height.

### Outbox

`outbox()` returns, in this order:

1. proposal messages (`kMsgConsensusProposal`, block export JSON) for current-height
   bodies, with the current proposer's direct body first when aligned; each must fit
   `1 MiB`;
2. one vote message per remembered current-height vote (`kMsgConsensusVote`);
3. the pending commit certificate if present (`kMsgConsensusCertificate`);
4. the last tip certificate if present (`kMsgConsensusCertificate`).

A stopped or unstarted runtime returns an empty outbox. The outbox is the same for
every peer, so a reconnecting peer receives the current height's bodies, votes and
newest certificate. There is no separate outbox call for `kMsgConsensusEnd`; the node
adds that marker around its exchange.

## Node integration in `taznode`

### CLI flags and refusals

`tools/taznode/main.cpp` accepts:

- `--consensus-peer <IPv4>:<port>`, repeatable; the parse requires an IPv4 address and
  a valid port (`"--consensus-peer wants <IPv4 address>:<port>, not \"...\""`), and
  one connection carries both directions so the help text tells operators to list each
  pair on one side only.
- `--consensus-timeout-ms <n>`, accepted range `100..60000` (default `3000`;
  `"--consensus-timeout-ms was given twice"` for a second occurrence, and
  `"--consensus-timeout-ms must be between 100 and 60000"` for an out-of-range value).
- `--consensus-state <path>`, default `<chain file>.consensus` (second occurrence
  refused with `"--consensus-state was given twice"`).

Any of those options is refused unless all of these hold:

- `--serve` is present (`"--consensus-peer, --consensus-timeout-ms and --consensus-state
  only mean something with --serve"`);
- the chain is protocol 4 (`"the consensus options need a protocol-4 chain (one made
  with --validators); this chain has no validator set"`);
- TLS is not enabled (`"the consensus options cannot be combined with TLS yet"`);
- `--produce-every` is not used (`"--produce-every and the consensus options are
  different ways to make blocks; pick one"`).

On a protocol-4 chain, one-shot production (`--transfer`) and `--produce-every` are
refused with exit code 3 and the message that protocol-4 blocks must be produced
through the validator consensus runtime.

### Validator seat and startup

The seat comes only from `--identity`: the node loads the identity key and checks
whether its public key is one of the chain's four validators. If it is not a member:

- with any consensus flag, startup is refused (`"the consensus options need --identity
  with the key of one of the chain's validators"`);
- without consensus flags, the node prints a note that a protocol-4 node without a
  validator key syncs but takes no part in consensus.

If the key is a member, the node creates a `ConsensusRuntime` with the chain, safety
path, key pair, timeout base, a `persist_chain` callback that saves the chain file, and
a log callback that prefixes lines with `taznode: `. `ConsensusRuntime::start()` is
called during startup; failure prints `"taznode: cannot start consensus: ..."` and exits
3.

### Consensus exchange on a connection

After the normal hello/sync/relay exchange, when the connection is between the node and
a peer whose proven key is a validator (`consensus_peer = consensus &&
peer_key_proven && consensus->is_validator(peer_key)`), the node runs
`consensus_exchange()` after sync and tx relay:

- A 10-second phase deadline is used for sends and receives.
- Send side: every `outbox()` message is sent with `send_message()` using its type
  (`kMsgConsensusProposal`, `kMsgConsensusVote` or `kMsgConsensusCertificate`), then
  `kMsgConsensusEnd` with an empty payload.
- Receive side: up to `256` messages are read with `recv_message()`; `kMsgConsensusEnd`
  ends the receive; every other type is passed to `consensus->on_message(type, payload,
  peer_key, clock, &why)` under the chain write lock. A rejected message aborts the
  connection exchange; 256 messages without an end marker logs `"consensus peer sent too
  many messages"` and fails.
- The connector sends first then receives; the listener receives first then sends
  (`we_speak_first` picks the order). One connection carries both directions.

This exchange uses `recv_message` directly and the runtime's `on_message()`, not the
standalone `receive_consensus_gossip()` helper; the runtime itself calls the gossip
cache for deduplication.

### Serve loop timers, dials and limits

A consensus node:

- listens with backlog `16` and `reuse_address = true` (the comment notes this lets a
  restarted node bind the port its killed predecessor left; on Windows reuse-address is
  ignored by the platform layer according to the header comment);
- serves without a fixed peer count unless `--max-peers` says otherwise;
- uses dedicated inbound rate limiters: `600` attempts per 60-second window per source
  IP and per proven key, with IP cooldown after `50` failures (the generic peer
  limiter is not used for consensus nodes);
- ticks consensus from the serve loop: `next_consensus_tick` every `50` ms, and for
  each configured consensus peer dials when its turn arrives. A successful dial is
  followed by a `200` ms wait before redialing that peer; a failed dial waits `1000` ms.
  The dial uses a 3-second handle deadline and runs the normal `handle_peer()` flow,
  including sync/relay and then the consensus exchange. Consensus `tick()` is called
  under the chain write lock before and after the dial pass.

### Protocol-4 chain production

The node never calls `append_block_certified` directly to make blocks; the
`ConsensusRuntime` builds empty proposal blocks on a trial copy of the chain and only
commits them through the certificate/`accept_block()` path. The current runtime's
`try_propose()` calls `append_block_certified({}, ...)`, so **consensus blocks are
empty**: transactions are not included in protocol-4 consensus blocks in this code.
This is recorded as an open item in `docs/DESIGN-CONSENSUS.md` and
`docs/CHAIN-REQUIREMENTS.md`.

## Tests

| File | What it covers |
|---|---|
| `tests/test_consensus_vote.cpp` | `v01` fixed 234-byte vote round trip and all fields; `v02` stable deterministic signing bytes and Ed25519 signature verification; `v03` changing any signed field rejects the signature; `v04` chain ID, genesis commitment, indexed validator membership, address binding and empty validator set are required, and identity metadata is not in signing bytes; `v05` exact size, padding, bounds, nil/non-nil block-hash rules and canonical encode/decode are enforced; `v06` nil vote has one canonical representation |
| `tests/test_consensus_validator_set.cpp` | `v01` exactly four unique equal-power validators encode/decode/round-trip; `v02` order-independent canonical encoding and deterministic hash; `v03` missing/extra/duplicate/unequal-power sets rejected; `v04` zero keys, address mismatch and duplicate keys rejected; `v05` identity changes alter the hash and unequal power returns zero hash; `v06` commitment equality/nonzero check; `v07` truncated, bad magic/count/version, bad key and non-canonical order encodings rejected; `v08` protocol-3 genesis contract unchanged |
| `tests/test_consensus_certificate.cpp` | `c01` three signed precommits form a valid certificate and encode/decode; `c02` two votes are not a quorum; `c03` changed signature rejected; `c04` mixed heights/rounds rejected; `c05` duplicate validator rejected; `c06` only matching non-nil precommits allowed; `c07` bounded/canonical encoding, sorted vote order, trailing/size/magic rejection; `c08` protocol-4 block hash commits round/set/certificate fields, JSON round trip, metadata validation for genesis/height 1/parent certificate, wrong set hash/parent refused, and protocol-3 block hash unchanged |
| `tests/test_consensus_safety.cpp` | `s01` prevote and precommit are separately allowed; `s02` conflicting prevote (including nil vs non-nil and same-target different timestamp) rejected; `s03` conflicting precommit rejected; `s04` old height/round rejected with round advance allowed; `s05` restart restores votes/lock/state machine; `s06` lock cannot change without a newer valid-round proof, conflicting same-round polkas refused, current-round polka moves lock; `s07` truncated/corrupt record fails closed; `s08` disk write failure does not release a vote; `s09` wrong chain/genesis record rejected; `s10` missing record after signing + lock marker rejects; `s11` two store instances cannot open the same signer record; `s12` post-write fault blocks release/forgets nothing and reload sees the record; `s13` verified commit survives restart and gates next height; `sm01` propose/prevote/precommit/commit transitions and idempotent retransmission; `sm02` wrong proposer refused and invalid proposal still allows NIL prevote; `sm03` timeouts require local votes and a late polka cannot revise a NIL precommit; `sm04` current polka locks and prior proof controls local prevote |
| `tests/test_consensus_gossip.cpp` | `g01` vote and certificate pass between two authenticated endpoints; `g02` sender must be an authenticated validator and vote content must match the signer (relay of another validator's vote is allowed by `g10`); `g03` duplicate/looped gossip harmless, forwarding once per target and never to source; `g04` conflicting vote slot and conflicting certificate rejected; `g05` malformed/oversized network payloads rejected, including chunk/size boundaries; `g06` unknown message type silently skipped on the consensus stream; `g07` restart reloads safety position and rejoins without old-round votes; `g08` duplicate wire message skipped before the next new vote; `g09` committed block survives gossip-cache restart and conflicts with it refused; `g10` half-mesh A-B-C relays A's vote through B; `g11` sender that is not a validator refused |
| `tests/test_consensus_runtime.cpp` | four validators commit three heights with identical tips, no bad messages/ordering violations, safety record committed before chain file writes, finalized height >= 2; three of four with validator 0 never starting still commit through a round change (block 1 round >= 1); restart sweep kills/restarts a validator at many steps and asserts safety position never moves backward (height/round/sequence, released votes unchanged, commit marker preserved) and nodes agree; proposal counts only when sent by the proposer, a relayed block waits and times out to NIL prevote; refusals of outsider, garbage, unknown type, wrong-size vote/certificate, foreign-chain signed vote; vote-persist failure stops runtime and blocks further messages; stopped runtime has empty outbox and other validators continue |
| `tests/test_chain_finality.cpp` | protocol-3 behavior unchanged and protocol-4 hooks refused there; validator-set validation/set-once rules; block-by-block protocol-4 rules (height 1 no cert, height 2+ parent certificate required, wrong height/hash, 2-of-4, stranger votes, wrong validator, wrong chain, wrong set hash, protocol-3 block, trailing/flipped certificate bytes); `finalize_tip()` wrong height/block/quorum/stranger refused and valid success, new block clears tip certificate; truncation below final height refused, non-final tip truncatable, no-op at current height, final tip cannot roll back, sibling at final height refused; replay through `accept_block()` rechecks every certificate; local `append_block_certified()` held to the same gate; save/load protocol-4 chain preserves set/finality |
| `tests/test_chain_p4_simulation.cpp` | seeded protocol-4 chain simulation mixing honest certified blocks with adversarial blocks; after every step refused blocks leave height/tip/state root/finalized height unchanged, supply conserved, finalized height never decreases and trails tip by one (or equals tip after `finalize_tip`), follower reaches same tip/state, periodic save/load same chain, no cut below finalized height, and the known gap that a `finalize_tip`-finalized tip is in-memory only across reload |
| `tests/test_chain_genesis_validators.cpp` | V5 genesis commitment depends on validator set and differs from plain; block 0 protocol 4/set hash/commitment; deterministic; set only before first block; protocol-3 files have no `genesis_validators`; protocol-4 save/load round trip preserves set/commitment/tip/finality and continues certificate enforcement; pin works for protocol-4; tampering validators/keys/order/count/V5 commitment/missing certificate refused; adding validator set to protocol-3 file refused |
| `tests/test_node_consensus.cpp` | real `taznode` processes on a protocol-4 chain: four processes with one seat each through `--identity` vote, commit and agree on blocks; every block after height 1 carries a certificate; four validators pass handshake, exchange votes/precommits/partial certificates and reach height >= 3 with finalized height >= 2; restart on POSIX kills and restarts a process on the same files, requires it to resume at or after its prior height/round, never replace a released vote, receive its tip certificate and commit again; protocol-3 chain refuses consensus flags and a plain protocol-3 serve prints nothing about consensus |
| `tests/test_consensus_vote.cpp` etc. plus `docs/CHAIN-REQUIREMENTS.md` | Note that the project's requirements account records `tests/test_node_consensus_tests.cpp` as flaky and says restart consensus is not fully proven; treat that as a project status note rather than a claim that all process tests are stable on every run |

## Where finality meets the rest of the system

- **Block (part 4):** protocol-4 blocks carry `consensus_round`, `validator_set_hash`
  and `last_commit_certificate`; `Block::hash()` commits them under the protocol-4
  domain. Certificate JSON is opaque hex in the block export format and is parsed by
  the chain-file parser before chain replay.
- **Chain (part 6):** `Chain::verify()` calls
  `validate_protocol4_block_metadata()` before accepting any protocol-4 block.
  `finalized_height()`, `finalize_tip()`, `append_block_certified()` and the
  `truncate_to()` guard expose finality to fork choice, replay, persistence and the
  runtime. A chain without a validator set never enters these paths.
- **Chain file (part 5):** the file stores the validator manifest as
  `genesis_validators` in ascending address order and the protocol-4 metadata hashes;
  `load_chain_json()` rebuilds the manifest before comparing the V5 genesis commitment
  and replays blocks through `accept_block()`, so every certificate is re-verified on
  load. The tip's own certificate is not in the file (known gap).
- **Gossip/network (node/network parts):** message types 10–13 and their payload limits
  live in `net.hpp`; `send_message`/`recv_message` carry consensus payloads as ordinary
  framed messages, while the authenticated peer key from the hello handshake is the
  sender identity passed into the runtime and gossip cache.
- **Node loop:** `taznode --serve` ticks the runtime, dials configured consensus
  peers, and runs the consensus exchange after sync/relay. One-shot and
  `--produce-every` production are refused on protocol-4 chains so there is no
  unsigned path around certificates.
- **Design/status docs:** `docs/DESIGN-CONSENSUS.md` records the intended slices and
  operational boundaries; `docs/CHAIN-REQUIREMENTS.md` records which behaviors have
  named test evidence and which are still open or flaky.

## What this part does not cover

- Block fields, hashing and transaction serialization: part 4.
- Chain object internals, genesis creation, fork choice and rollback details: part 6.
- Chain-file JSON grammar, format versioning and loader/saver: part 5.
- Transaction signing and state rules: parts 2 and 3.
- General peer handshake, authentication, sync protocol, tx relay, HTTP API, TLS and
  the rest of the `taznode` CLI: the node/network parts.
- A full formal proof of BFT safety/liveness, multi-machine partition behavior and
  cross-machine consensus with TLS: not implemented or not verified here.

## Observations and known gaps (recorded without guessing intent)

- **Consensus is a local development capability.** `docs/DESIGN-CONSENSUS.md` states
  that consensus mode currently refuses TLS, protocol-4 consensus blocks are empty,
  deep multi-block fork reorganization is not implemented, a reproducible cross-machine
  validator run with consensus and TLS has not been established, and four local
  processes are not four independent administrative operators. These are status
  statements from the project's design document, not verified claims of this part.
- **Empty consensus blocks.** `ConsensusRuntime::try_propose()` calls
  `append_block_certified({}, ...)`, so no transactions enter protocol-4 blocks in the
  current runtime. `docs/CHAIN-REQUIREMENTS.md` lists transaction inclusion in consensus
  blocks as open.
- **Proposer rotation ignores F7 slots in the current code.** The implementation's
  `proposer_index(height, round)` is `(height - 1 + round) % 4` and does not take a
  timestamp or slot length. `docs/DESIGN-CONSENSUS.md` Slice 4 describes round 0 as the
  F7 producer with skipped slots applied; the source implementation reviewed for this
  part does not implement that input. The runtime's consensus tests exercise the pure
  rotation (no slot skip).
- **Timeout cap difference.** The design text describes `min(3s * 2^round, 96s)`.
  The runtime source computes `timeout_base_ms * 2^min(round, 6)` with the base from
  configuration (default 3000 ms, CLI range 100..60000), so with a non-default base the
  resulting maximum differs from a fixed 96 seconds; the code caps the exponent at 6
  rather than clamping to 96 seconds. The CLI help says "doubles each round" and does
  not state a 96-second cap.
- **Tip finality is in memory only.** `tip_certificate_` is not serialized into the
  chain file. After reload or `truncate_to()` rebuild, `finalized_height()` reports the
  tip's parent; the tip becomes final again only when its certificate is supplied by a
  peer (`on_certificate`) or its child block arrives. `tests/test_chain_p4_simulation.cpp`
  pins the reload gap, and `docs/CHAIN-REQUIREMENTS.md` lists persisting the finalized
  tip as owed.
- **Node restart coverage is split.** `tests/test_node_consensus.cpp` describes a
  POSIX-only restart case (it uses `#ifndef _WIN32` for kill/restart), and
  `docs/CHAIN-REQUIREMENTS.md` says `tests/test_node_consensus_tests.cpp` is still
  flaky and that restart consensus is not fully proven. The in-process restart sweep in
  `tests/test_consensus_runtime.cpp` runs on the test platform, but that is not the
  same as a real multi-process restart on all platforms.
- **Fault-injection slice not complete.** `docs/DESIGN-CONSENSUS.md` says Slice 8's
  delayed/faulty-validator suite (PR #222) is still open and reported as failing for
  the delayed-validator scenario; it must not be described as passed. Two validators
  unavailable halting finality, partitions and healing, delayed/reordered messages and
  separate-machine runs are listed as not yet written in `docs/CHAIN-REQUIREMENTS.md`.
- **Unsorted direct validator manifests.** `validate_validator_set()` accepts any
  order and canonical encoding sorts by address, and the CLI/loader pass manifests in
  ascending address order. `Chain::set_validator_set()` stores the manifest as given;
  the state machine, safety store and gossip cache index public keys in that stored
  order, while certificate validation sorts a copy. A direct library caller that
  installs an unsorted manifest and then uses validator indices from the canonical
  sorted order could therefore disagree with the state machine's index mapping; this
  path is not covered by the tests read for this part (not verified).
- **Gossip reader vs node exchange.** `receive_consensus_gossip()` is a dedicated
  bounded stream reader with ignored-message limits; `taznode`'s consensus exchange
  instead uses `recv_message()` directly and `ConsensusRuntime::on_message()` with a
  256-message receive bound. The latter is what real node consensus runs; the gossip
  helper's error strings and limits are exercised by `test_consensus_gossip.cpp`.
- **One connection, listed on one side.** The node help text says each consensus peer
  connection carries both directions and the pair should be listed on one side only;
  two nodes dialing each other at the same moment can wait on each other. This is an
  operational constraint recorded in the CLI help, not a test assertion in this part.
- **Rate limits and listener reuse.** Consensus nodes use backlog 16, requested
  `reuse_address`, and dedicated 600-attempt/60-second per-IP and per-key limits
  (`docs/CHAIN-REQUIREMENTS.md` mentions the separate bounded limits); the platform
  header notes reuse-address is ignored on Windows. Cross-machine exposure of these
  settings is not verified here.
- **F7 slot handling in the node.** Even though `--slot-seconds`/producers exist for
  protocol-4 chains and block acceptance still applies the F7 producer check when a
  producer set is present, the runtime's proposal path passes null producer keys to
  `append_block_certified()`, so a protocol-4 chain that also has producers would
  refuse the runtime's empty proposal (`"this chain has producers: the block must be
  signed"`). The tests reviewed build protocol-4 chains without a producer set; the
  combined producer + validator configuration is not exercised for consensus here (not
  verified).
- **Paper trail caveats.** `docs/DESIGN-CONSENSUS.md`'s status header says it was
  reviewed at `1f5b96d`; `docs/CHAIN-REQUIREMENTS.md`'s row statuses were measured at
  `6e7c2a7` and explicitly not re-measured for later commits. This document records the
  source and tests present on this branch at the time of writing; it does not claim a
  fresh pass of every test on the current `main`.
