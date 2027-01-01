# Tazvera Chain — architecture, part 9 of 100: safety

This is the ninth of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does
today, not a plan. Part 1 is the map; part 2 is the transaction; part 3 is the state;
part 4 is the block; part 5 is the chain file; part 6 is the chain object and fork
choice; part 7 is finality; part 8 is consensus; this part is the room called "safety".

"Safety" here means the local anti-double-sign guard of one validator: the durable
record that remembers what this validator has signed and locked, the file format that
stores it, the code that verifies proofs before changing it, and the ordering that
forces a vote or commit marker to reach disk before anything is released. The code is
`DurableSafetyStore` and `ConsensusSafetyRecord` in `consensus_safety.hpp` /
`consensus_safety.cpp`.

This is not the whole BFT safety story. Chain-level certificate enforcement and the
finality hooks belong to part 7; the round loop, proposer, timeouts, state machine
transitions and node wiring belong to part 8. This part describes the safety record and
store that those parts call, plus the parts of `ConsensusStateMachine::restore()` that
directly interpret the stored record. The scope is local development: a validator on
one machine with a local durable file, not a custody, key-management or slashing
system.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/consensus_safety.hpp` | `ConsensusSafetyRecord`, `DurableSafetyStore`, `ConsensusPhase`, `ConsensusStateSnapshot`, `ConsensusStateMachine` declarations |
| `src/consensus_safety.cpp` | record encode/decode, durable replace, sidecar lock, `DurableSafetyStore` operations, and the state machine |
| `src/consensus_runtime.cpp` | the caller that constructs the store, loads it, advances it, persists proofs/votes and marks heights committed |
| `tools/taznode/main.cpp` | chooses the safety path (`--consensus-state`, default `<chain file>.consensus`) and passes it to the runtime; part 8 covers the CLI |
| `tests/test_consensus_safety.cpp` | the store and state-machine tests (`s01`–`s13`, `sm01`–`sm04`) |
| `tests/test_consensus_runtime.cpp`, `tests/test_node_consensus.cpp` | integration tests that restart a validator and exercise a vote-persist failure |
| `docs/DESIGN-CONSENSUS.md` | Slice 5 design record for the durable anti-double-sign store |
| `OPEN-DECISIONS.md` | operational rule: the safety file must not be deleted while the chain lives |

Constants in `src/consensus_safety.cpp` and the headers it uses:

| Name | Value | Meaning |
|---|---|---|
| record magic | `TZSAFE6\0` (8 bytes) | first bytes of every encoded record |
| record version | `2` (`uint32` little-endian) | encoded record version |
| `kMaxRecordBytes` | `4096` | maximum record file/encoding size; a canonical record is at most 753 bytes with a 50-byte chain ID and both votes |
| `kMaxVoteChainIdBytes` | `50` | maximum chain-ID length, shared with vote encoding |
| `kVoteEncodedSize` | `234` | fixed size of each embedded signed vote |
| `kProtocol4ValidatorCount` | `4` | validator count in the set and in `kCommitCertificateQuorum` |
| `kCommitCertificateQuorum` | `3` | minimum votes in a proof or commit certificate |
| checksum | SHA-256, 32 bytes | covers every record byte before the checksum |
| lock file | `<safety path>.lock` | permanent sidecar lock; one byte `'1'` marks "initialized" |
| temporary file | `<safety path>.tmp.<steady_clock count>.<atomic sequence>` | unique file written and flushed before replacement |

The record checksum is an unkeyed SHA-256 integrity check over the encoded bytes. It
detects accidental corruption; it is not a signature, and it does not authenticate the
record against an attacker who can rewrite the file.

## The record and its invariants

`ConsensusSafetyRecord` is a plain struct. Its fields:

| Field | Meaning |
|---|---|
| `chain_id` | chain ID to which this record is bound |
| `genesis_commitment` | 32-byte genesis commitment to which this record is bound |
| `height`, `round` | the current consensus height and round |
| `has_prevote`, `prevote` | whether a local PREVOTE envelope is stored for this height/round, and the envelope |
| `has_precommit`, `precommit` | whether a local PRECOMMIT envelope is stored for this height/round, and the envelope |
| `has_locked_block`, `locked_block`, `locked_round` | durable lock state |
| `has_valid_block`, `valid_block`, `valid_round` | durable valid-round state (the latest proven block) |
| `height_committed`, `committed_block`, `commit_round` | whether a verified 3-or-4 PRECOMMIT certificate committed this height, and which block/round |
| `sequence` | monotonically increasing write sequence; `0` only in a fresh, never-written store; every successful on-disk record has a nonzero sequence |

The two vote steps are independent slots. At one `(height, round)` a validator may
store one PREVOTE and one PRECOMMIT; PREVOTE followed by PRECOMMIT is valid. Exact
retransmission of the same signed envelope is idempotent. A second, different signed
envelope in the same slot is refused. NIL is stored as a real vote, not as an absent
vote. Moving to a later round clears the two vote slots but keeps the lock and valid
state. Moving to the next height requires a committed previous height, starts at round
zero, and resets the previous height's votes, lock, valid state and commit marker.

The store adds checks beyond what the record struct can hold in memory:

- a stored PREVOTE must be for the record's height, round, local validator index,
  local validator address, chain ID and genesis commitment, and must be a valid signed
  `Prevote`;
- a stored PRECOMMIT has the same checks for `Precommit`, and a stored PRECOMMIT
  requires a stored PREVOTE;
- a non-NIL PRECOMMIT must match the stored locked block;
- a lock requires a valid state with `valid_round >= locked_round`;
- `locked_round <= round` and `valid_round <= round`;
- `height_committed` requires a nonzero committed block and `commit_round <= round`;
  an uncommitted record must have `commit_round == 0` and an all-zero committed block;
- height is in `1..INT64_MAX`, round is in `0..INT32_MAX`, sequence is nonzero.

There is no requirement that an unflagged lock or valid field has a zero hash/round;
the encoders write whatever the record holds there, and the decoders only check the
fields when the corresponding flag is true.

## `DurableSafetyStore`: interface and lifetime

```cpp
DurableSafetyStore(std::string path,
                   std::string chain_id,
                   Hash32 genesis_commitment,
                   Address local_validator,
                   std::uint32_t local_validator_index,
                   ValidatorSetManifest validator_set,
                   std::function<bool()> post_write_fault = {});
```

- The constructor only stores the path, binding values, validator set and optional
  fault-injection callback. It neither validates nor touches disk; the store is not
  usable until `load()` returns true.
- The store is non-copyable. It holds a `LockHandle` for the sidecar lock and releases
  the lock in its destructor.
- `post_write_fault` is a deterministic test seam. When set, it is called after a
  record has been durably replaced and before the lock marker is updated. If it returns
  false, the operation fails, the store marks itself unloaded, and the caller must not
  use the record until reload; the new record may already be on disk.
- `load(std::string* why = nullptr)` returns whether the store is usable.
- `record()` returns the in-memory `ConsensusSafetyRecord` (`const`).
- `loaded()` returns the `loaded_` flag.
- Public mutating methods: `advance_to`, `persist_valid_round_proof`, `persist_vote`,
  `persist_prevote_proof`, `mark_height_committed`.

All failures return false and, when `why` is non-null, write one of the exact error
strings quoted below.

### Sidecar lock and initialization marker

`LockHandle` opens `<path>.lock` and takes an exclusive non-blocking lock:

- POSIX: `open(..., O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW, 0600)` then
  `flock(fd, LOCK_EX|LOCK_NB)`. Failure returns
  `"another process holds this validator safety record lock"`.
- Windows: `CreateFileW` with read/write sharing, `OPEN_ALWAYS` and
  `FILE_FLAG_OPEN_REPARSE_POINT`, refuses reparse-point files, then
  `LockFileEx(LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY)` over the whole file.
  Failure uses the same error string.
- The lock file is permanent and is never deleted by the store. It also carries the
  initialization marker: after checking/creating the record, the store checks whether
  the lock file is size 0 (uninitialized), size 1 with byte `'1'` (initialized), or
  anything else (`"safety lock marker is corrupt"`). Writing the marker is one byte
  `'1'` followed by `fsync` (POSIX) or `FlushFileBuffers` (Windows); failure to write
  it on load is `"could not durably mark the safety record as initialized"`.

The marker prevents a missing safety file from being silently treated as a brand-new
validator after prior signing:

- If `<path>` does not exist and the marker is uninitialized, `load()` creates an empty
  in-memory record with the configured chain ID and genesis commitment, sequence 0,
  height 0, and returns true without writing the record yet.
- If `<path>` does not exist but the marker is initialized, `load()` fails with
  `"durable safety record is missing after prior signing"`.
- If `<path>` exists, `load()` reads and validates it, then marks the lock file
  initialized and installs the parsed record.

### `load()`

In order, `load()` does the following:

1. Sets `loaded_ = false`.
2. Rejects an empty path, empty chain ID or chain ID longer than 50 bytes with
   `"safety store path or chain ID is invalid"`.
3. Acquires the sidecar lock and checks the initialization marker.
4. Validates `validator_set_` with `validate_validator_set()` (the validator-set error
   is returned) and checks that `local_validator_index_ < validators.size()` and that
   `validator_set_.validators[local_validator_index_].address == local_validator_`;
   mismatch is `"local validator identity does not match the canonical validator set"`.
5. Inspects `<path>` with `symlink_status`. A status error other than "no such file"
   is `"could not inspect safety record path"`; a symlink is
   `"safety record path must not be a symlink"`.
6. If the file is absent, applies the marker rule above: uninitialized marker yields
   the empty record and `loaded_ = true`; initialized marker fails with the missing
   record error.
7. If present, reads the file with `read_file()`:
   - open failure: `"could not open safety record for reading"`;
   - negative size or size over 4096: `"safety record has an invalid file size"`;
   - short read: `"could not read complete safety record"`.
8. Decodes the bytes with `decode_record()` (below), marks the lock initialized
   (`"could not durably mark the safety record as initialized"` on failure), assigns
   the record and sets `loaded_ = true`.

`load()` validates the record against the chain ID, genesis commitment, local
validator address, local index and the canonical validator set passed to the
constructor. It does not call the runtime or parse blocks.

## Encoded record format

`encode_record` writes little-endian integers and raw fixed-size byte arrays in this
order:

| # | Field | Size / encoding |
|---|---|---|
| 1 | magic | 8 bytes `TZSAFE6\0` |
| 2 | version | `uint32` LE = `2` |
| 3 | chain ID length | `uint16` LE, `1..50` |
| 4 | chain ID | that many raw bytes |
| 5 | genesis commitment | 32 raw bytes |
| 6 | local validator address | 20 raw bytes |
| 7 | local validator index | `uint32` LE |
| 8 | height | `uint64` LE |
| 9 | round | `uint32` LE |
| 10 | has-prevote flag + optional PREVOTE | one byte `0` or `1`; if `1`, 234-byte canonical vote encoding |
| 11 | has-precommit flag + optional PRECOMMIT | one byte `0` or `1`; if `1`, 234-byte canonical vote encoding |
| 12 | has-locked flag + locked block + locked round | one byte `0`/`1`, 32 bytes, `uint32` LE |
| 13 | has-valid flag + valid block + valid round | one byte `0`/`1`, 32 bytes, `uint32` LE |
| 14 | height-committed flag + committed block + commit round | one byte `0`/`1`, 32 bytes, `uint32` LE |
| 15 | sequence | `uint64` LE |
| 16 | checksum | 32 bytes = SHA-256 over bytes 1 through 15 |

The timestamps, signatures and full vote fields of stored votes live inside each
234-byte vote envelope; part 7 defines that encoding.

`encode_record()` refuses:

- empty or over-50-byte chain ID: `"safety record chain ID length is invalid"`;
- `height_committed` with `commit_round > round` or an all-zero committed block:
  `"safety record commit marker is invalid"`;
- uncommitted state with nonzero `commit_round` or a nonzero committed block:
  `"uncommitted safety record contains commit data"`;
- an embedded vote that `encode_vote()` refuses (the vote's error is passed through) or
  whose encoding is not 234 bytes (returns false without a message);
- a final encoding over 4096 bytes: `"safety record exceeds its size limit"`.

`decode_record()` first rejects a byte span shorter than `8 + 4 + 32 + 20 + 4 + 8 + 4 +
32 = 112` bytes with `"safety record is truncated"`, and a span over 4096 bytes with
`"safety record exceeds its size limit"`. It then checks the magic
(`"safety record magic is invalid"`) and verifies that the SHA-256 of all bytes except
the last 32 equals the stored checksum (`"safety record checksum mismatch"`). After
that it parses, in order:

1. version must be `2`, chain-length must be `1..50`:
   `"safety record version or chain ID length is invalid"`;
2. chain-ID bytes must fit: `"safety record chain ID is truncated"`;
3. genesis, local address, local index, height and round must fit:
   `"safety record header is truncated"`;
4. chain ID and genesis must match the expected values:
   `"safety record belongs to a different chain or genesis"`;
5. local address and local index must match:
   `"safety record belongs to a different local validator"`;
6. each vote flag must be `0` or `1`, a present vote must have 234 bytes, and
   `decode_vote()` must accept it; any failure is normalized to
   `"safety record vote data is invalid or truncated"` except that `decode_vote()`'s
   own error is passed through when it fails on the vote bytes;
7. lock, valid and committed flags must be `0` or `1`: respectively
   `"safety record lock flag is invalid"`, `"safety record valid flag is invalid"`,
   `"safety record committed flag is invalid"`;
8. lock/valid/commit fixed data and the sequence must fit, and there must be no
   trailing bytes: `"safety record lock data is truncated"`,
   `"safety record valid-round data is truncated"`, `"safety record commit data is
   truncated"` (the last message is also used when bytes remain after the sequence);
9. sequence must be nonzero, height nonzero and at most `INT64_MAX`, round at most
   `INT32_MAX`: `"persisted safety record has an invalid sequence, height, or round"`;
10. the validator set must validate (its error is returned);
11. each stored vote must match the record's height and round, have the expected step,
    local validator index and local validator address, and pass `validate_vote()`
    against the set, chain ID and genesis: failure is
    `"persisted PREVOTE does not match its safety record"` or
    `"persisted PRECOMMIT does not match its safety record"`;
12. `has_precommit` requires `has_prevote`:
    `"persisted PRECOMMIT has no preceding PREVOTE"`;
13. a lock needs `locked_round <= round` and a nonzero hash:
    `"persisted lock round or block hash is invalid"`;
14. a valid state needs `valid_round <= round` and a nonzero hash:
    `"persisted valid round or block hash is invalid"`;
15. a lock requires a valid state and `valid_round >= locked_round`:
    `"persisted lock is missing a matching-or-newer valid-round state"`;
16. a non-NIL precommit must match the lock:
    `"persisted non-NIL PRECOMMIT does not match the durable lock"`;
17. committed marker consistency:
    `"persisted commit certificate marker is invalid"` for committed state with
    `commit_round > round` or zero block, and
    `"uncommitted safety record contains commit data"` for uncommitted state with any
    commit data.

The decoded record is returned only if all checks pass. A corrupt, truncated,
checksum-invalid, wrong-chain, wrong-genesis or wrong-validator record fails closed;
the store stays unloaded and refuses all writes.

## Durable replacement

`durable_replace(path, bytes, &why)` is the only way a successful record update
reaches disk. It builds a temporary path next to the target (the target path string
with `.tmp.<steady_clock count>.<atomic sequence>` appended) and writes the whole
encoded record to it.

POSIX path:

1. `open(temp, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW, 0600)`; failure:
   `"could not create temporary safety record"`.
2. write all bytes, retrying `EINTR`; short/zero write fails.
3. `fsync` the file and close it.
4. Any write/fsync/close failure removes the temporary file and fails with
   `"could not durably flush temporary safety record"`.
5. `rename(temp, target)`; failure removes the temporary file and fails with
   `"could not atomically replace safety record"`.
6. Open the parent directory `O_RDONLY|O_DIRECTORY|O_CLOEXEC`; failure is
   `"safety record replaced but parent directory could not be opened for fsync"`.
   `fsync` and close the directory; failure is
   `"safety record replaced but parent directory fsync failed"`.

Windows path:

1. `CreateFileW(temp, GENERIC_WRITE, 0, CREATE_NEW,
   FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH)`; failure:
   `"could not create temporary safety record"`.
2. write all bytes in chunks with `WriteFile`; empty write fails.
3. `FlushFileBuffers` the file and close the handle; any failure removes the temporary
   file and fails with `"could not durably flush temporary safety record"`.
4. `MoveFileExW(temp, target, MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)`;
   failure removes the temporary file and fails with
   `"could not atomically replace safety record"`. Windows has no parent-directory
   `fsync` step in this code.

`DurableSafetyStore` calls this helper for every mutating operation, then calls
`post_write_fault_` if configured, then marks the lock file initialized. If any of
those three steps fails, it sets `loaded_ = false` and returns the operation's
write-failure message. The in-memory record is updated only after all three succeed.
The messages are:

- `advance_to`, `persist_valid_round_proof`, `persist_prevote_proof`, `persist_vote`:
  `"durable safety write or post-write verification failed"`;
- `mark_height_committed`: `"durable commit marker write or post-write verification
  failed"`.

A failed write can leave a complete new record on disk while the store refuses further
use; a subsequent `load()` (or a restarted process) sees whichever complete record was
written. Writes are ordered by making the record durable before releasing any signed
vote or before claiming a commit in memory.

## `advance_to(height, round)`

Preconditions and behavior:

- The store must be loaded, else
  `"safety store must be loaded before advancing consensus position"`.
- `height` must be nonzero and at most `INT64_MAX`, and `round` at most `INT32_MAX`,
  else `"consensus height or round is outside the supported range"`.
- If the current record has height `0` (fresh store), the record's height and round
  are set to the supplied values. No requirement that height be `1` or round be `0`
  applies here; the runtime calls it with `chain.height() + 1, 0` after load.
- If `height == record.height`:
  - the same round returns true without writing or increasing the sequence;
  - if the height is already committed, any different round fails with
    `"a committed height cannot advance to another round"`;
  - a lower round fails with `"consensus round must advance monotonically"`;
  - a higher round updates `round` and clears `has_prevote`, `prevote`,
    `has_precommit` and `precommit`; lock, valid state and commit fields are left
    untouched. There is no limit of one round per call and no requirement that a vote
    exists in the current round.
- If `height == record.height + 1`:
  - the previous height must be committed, else
    `"the previous height must have a verified commit certificate before advancing"`;
  - the new round must be `0`, else `"a new height must begin at round zero"`;
  - the record is replaced by a fresh record with the same chain ID and genesis
    commitment, the new height and round `0`; its vote slots, lock, valid state and
    commit marker are empty.
- Any other height (lower, or higher than one step):
  `"consensus height cannot move backward or skip a height"`.
- If `sequence == UINT64_MAX`: `"safety record sequence is exhausted"`.
- On success the new record gets `sequence = old sequence + 1`, is encoded, durably
  replaced, fault-checked and marked initialized.

`advance_to` is a position/persistence operation, not a proof verifier. It refuses to
leave a committed height for another round and refuses to advance heights before the
commit marker exists, but it does not look at vote contents itself.

## `persist_valid_round_proof(proof)`

This method stores a prior-round non-NIL PREVOTE polka as the validator's valid block
and valid round. It changes only `has_valid_block`, `valid_block` and `valid_round`; it
does not change the lock. The current runtime does not call it (see the runtime call
ordering below), but the API and tests cover it.

Preconditions:

- Store loaded, else `"safety store must be loaded before recording a valid-round
  proof"`.
- An active, uncommitted height and `3` or `4` proof votes, else
  `"valid-round proof requires an active height and three or four votes"`.
- The first vote must be a non-NIL `Prevote` for the record's height, in a round
  strictly below `record.round`, for a nonzero block, else
  `"valid-round proof must be a prior-round non-NIL PREVOTE polka"`.
- Every proof vote must be a non-NIL `Prevote` for that same height, round and block,
  with a validator index `< 4`, else
  `"valid-round proof votes do not agree on one block and round"`; duplicate validator
  indices fail with `"valid-round proof contains a duplicate validator"`; each vote is
  validated with `validate_vote()` (its error is returned).
- At least three of the proof votes must come from validators other than the local
  one, even if the proof includes the local validator's vote (the record does not keep
  historical local signatures): otherwise `"valid-round proof must be supported by the
  three other validators"`.

State rules:

- If the record already has a valid block, a proof round lower than `valid_round` or
  the same round with a different block fails with
  `"valid-round state cannot move backward or conflict at the same round"`.
- The same valid round and same block are idempotent: returns true without writing or
  increasing the sequence.
- Otherwise the method sets the valid block to the proof block and the valid round to
  the proof round, increments the sequence and writes the record.

## `persist_vote(vote)`

This is the write-ahead guard for a local vote: the runtime signs first and calls
`persist_vote()` before registering or releasing the vote. A vote is accepted only if
it is a valid vote for this store's local validator and does not conflict with the
stored position, lock rules or previous vote slots.

Validation:

- Store loaded, else `"safety store must be loaded before signing"`.
- `validate_vote(vote, chain_id_, genesis_commitment_, public_keys, &why)` must pass;
  its error is returned.
- The vote's `validator_index` must equal `local_validator_index_` and its
  `validator_address` must equal `local_validator_`; otherwise
  `"vote signer is not this safety store's local validator"`.

Height and round movement in the candidate copy `next = record_`:

- Height `0` record: sets `height = vote.height` and `round = vote.round`. The vote
  itself is validated by `validate_vote()` (including its height/round bounds).
- `vote.height < next.height`: `"refusing to sign an old height"`.
- `vote.height > next.height`: only `next.height + 1` is allowed
  (`"height may advance only one step at a time"`); the previous height must be
  committed (`"the previous height must have a verified commit certificate before
  signing the next height"`); the new round must be `0`
  (`"a new height must begin at round zero"`); then the candidate record is reset for
  the new height, preserving chain ID and genesis commitment.
- Same height, `vote.round < next.round`: `"refusing to sign an old round"`.
- Same height, `vote.round > next.round`: a committed height cannot sign in a later
  round (`"a committed height cannot sign in a later round"`); otherwise updates
  `round` and clears the two vote slots (lock/valid state retained).
- Same height and round: the vote is placed in the PREVOTE or PRECOMMIT slot selected
  by `vote.step`.

Vote-slot rules, after height/round handling and using the selected `present`/`stored`
slot:

- If a vote is already stored in that slot, both envelopes are encoded; equal bytes
  return true immediately as an idempotent retransmission (no write, no sequence
  change). Different bytes fail with
  `"conflicting second vote for the same height, round, and step"`.
- If the candidate record is committed for this height, signing another vote fails with
  `"a committed height cannot sign another vote"`.
- If `vote.step == Prevote` and the candidate record has a lock:
  - a NIL prevote fails with
    `"a locked validator must PREVOTE its locked block, not NIL"`;
  - a non-NIL prevote for a block other than `locked_block` is allowed only when the
    record has a valid block equal to that vote's block, `valid_round >= locked_round`
    and `valid_round < vote.round` (the valid-round proof must be a prior-round polka
    at least as new as the lock); otherwise it fails with
    `"conflicting PREVOTE requires a durable prior-round POL at least as new as the
    lock"`.
- If `vote.step == Precommit` and the candidate record has no stored PREVOTE:
  `"PRECOMMIT cannot be persisted before this round's PREVOTE"`.
- If `vote.step == Precommit` and the vote is non-NIL, the record must have a lock and
  the vote block must equal `locked_block`, else
  `"non-NIL PRECOMMIT must match the durable locked block"`. A NIL precommit is not
  blocked by this check.

If all checks pass, the vote is placed in the selected slot, the sequence is
incremented (unless exhausted: `"safety record sequence is exhausted"`), the record is
encoded and durably written, and the in-memory record is replaced only on success.
Exact retransmission returns true before the committed-height "another vote" check, so
reloading a stored vote from the record is idempotent; a new vote at a committed height
still fails.

## `persist_prevote_proof(current_round_proof)`

This method records a current-round 3-or-4 non-NIL PREVOTE polka as both the valid
state and the lock. It is the operation the runtime uses before releasing a non-NIL
PRECOMMIT.

Preconditions:

- Store loaded, else
  `"safety store must be loaded before updating lock state"`.
- A committed height cannot accept this update:
  `"a committed height cannot accept another PREVOTE polka"`.
- Active height (`record.height != 0`) and `3` or `4` proof votes, else
  `"current PREVOTE polka requires an active height and three or four votes"`.
- The first vote must be non-NIL, step `Prevote`, height `record.height`, round equal
  to `record.round`, with a nonzero block, else
  `"current PREVOTE polka has the wrong height, round, or target"`.
- Every proof vote must be a non-NIL `Prevote` for that height, round and target with
  index `< 4`, else
  `"current PREVOTE polka votes do not agree on one block and round"`. Duplicates fail
  with `"current PREVOTE polka contains a duplicate validator"`. Each vote must pass
  `validate_vote()` (its error is returned).
- For the local signer, the proof must match the stored `record_.prevote` byte-for-byte
  when one exists. Either the local vote is present and matches, or there must be
  three votes from other validators; otherwise
  `"current polka requires three external votes if the local signature is absent or
  conflicts"`.

Conflict and idempotence rules:

- If the record has a valid state at this proof round for a different block:
  `"conflicting PREVOTE polkas at the same height and round"`.
- If the record has a lock at this proof round for a different block:
  `"conflicting lock certificate at the same height and round"`.
- If the lock already equals the proof target at this round and the valid state already
  equals the proof target at this round, return true without writing.
- Otherwise both the valid state and lock are set to the proof target and proof round,
  the sequence is incremented, and the record is written. A verified current-round
  polka can move the lock from an earlier round's block to this round's block; this is
  the rule that later turns into the durable lock that non-NIL precommits and further
  prevotes must respect.

## `mark_height_committed(commit_proof)`

This method verifies a 3-or-4 non-NIL PRECOMMIT certificate and durably sets the
height-committed marker. The runtime calls it before adding the block to the chain (and
the chain writes its file afterward), so a crash after this mark cannot lead to the
validator voting again at that height.

Preconditions and validations:

- Store loaded, else `"safety store must be loaded before recording commit"`.
- Active height, else `"there is no active height to commit"`.
- If the record is already committed at this height:
  - an empty proof returns true (idempotent acknowledgement);
  - otherwise it checks only the first proof vote: same height, same round as
    `record.commit_round` and same block as `record.committed_block` returns true;
    any other first vote fails with
    `"height is already committed to a different block or round"`.
- For an uncommitted height, the proof must have `3` or `4` votes, else
  `"commit certificate requires three or four PRECOMMIT votes"`.
- The first vote must be a non-NIL `Precommit` for `record.height`, a round at or below
  `record.round`, and a nonzero block, else
  `"commit certificate has the wrong height, round, or block"`.
- Every proof vote must be a non-NIL `Precommit` for that height, proof round, target
  and index `< 4`, else
  `"commit certificate votes do not agree on one block and round"`; duplicate indices
  fail with `"commit certificate contains a duplicate validator"`; each vote must pass
  `validate_vote()` (its error is returned).
- The local signer counts as matching only when the proof round equals `record.round`
  and the proof vote byte-matches the currently stored `record_.precommit`. Otherwise
  three external votes are required:
  `"commit certificate requires three external votes if the local signature is absent
  or untracked"`.

On success, `height_committed` becomes true, `committed_block` and `commit_round` are
set to the proof target and round, `round` itself is unchanged, the sequence is
incremented, and the record is written. The commit marker survives restart and gates
the next height in `advance_to()` and `persist_vote()`.

## How the runtime uses the store

The runtime is part 8's subject; this section lists only the safety-relevant calls and
their failure semantics in `src/consensus_runtime.cpp`:

- `init()` constructs `DurableSafetyStore(cfg.safety_path, chain_id, genesis,
  local_address, local_index, set)`, calls `load(&why)` and, if the loaded record has
  height `0`, calls `advance_to(chain.height() + 1, 0, &why)`. Failure fails `start()`.
- `cast_vote()` signs a vote, calls `persist_vote(vote, &why)`, and only then calls
  `machine->observe_vote(vote)` and `remember_vote(vote)` (which places it in the
  outbox). Sign failure or persist failure logs and sets `stopped = true`; a state
  machine refusal logs and returns false without stopping.
- In the Precommit step, when the state machine reports a current-round polka whose
  lock is not already the record's same lock at this round, the runtime collects the
  current-round non-NIL prevotes for the locked block and calls
  `persist_prevote_proof(proof, &why)`. Failure logs and sets `stopped = true`; on
  success `step()` returns true so the loop re-reads the updated record before casting
  the non-NIL precommit.
- In `reconcile()`, when the chain already contains the recorded height and no commit
  marker exists, the runtime obtains the commit certificate, advances the record to
  the certificate's round with `advance_to(h, cert.round)` if `cert.round > rec.round`,
  and calls `mark_height_committed(cert.votes)`. Failure logs and sets `stopped = true`.
  After the height is committed, `advance_to(h + 1, 0)` moves to the next height;
  failure logs and sets `stopped = true`.
- In `apply_commit()`, if the record is not already committed, it advances to the
  certificate round when higher and calls `mark_height_committed(cert.votes)` **before**
  changing the chain. Here a failure logs and returns false without setting `stopped`
  and without touching the chain; the pending certificate remains for a later retry.
- `rebuild_machine()` restores `ConsensusStateMachine` from `store->record()` and
  restores the gossip cache from the same record; failure sets `stopped`.
- Once a tip certificate is received or applied, the runtime may call
  `persist_chain`; the safety store itself does not call chain persistence.

`persist_valid_round_proof()` is not called anywhere in the runtime. The runtime's
`persist_prevote_proof()` updates both valid and lock state for the current round, and
the runtime relies on that plus the record's stored votes for restart.

The node integration in `taznode` chooses the safety path as `--consensus-state` or
`<chain file>.consensus` (part 8). `OPEN-DECISIONS.md` records the operational rule:
the safety file is the validator's anti-double-sign record and must never be deleted
while the chain lives; deleting it is not a recovery mechanism.

## How restore reads the record

`ConsensusStateMachine::restore()` is the offline consumer of a loaded record; part 8
describes the full state machine and its transitions. Its record-specific checks in
`src/consensus_safety.cpp` are:

- validator set keys must be present and the local index must be `< 4`:
  `"consensus state machine has an invalid validator set or local index"`;
- chain ID and genesis must match, `height != 0`, `sequence != 0`, height at most
  `INT64_MAX`, round at most `INT32_MAX`:
  `"durable consensus record belongs to a different chain or has invalid position"`;
- a stored prevote must be at the local index, pass `validate_vote()`, have step
  `Prevote` and the record's height/round:
  `"durable PREVOTE cannot restore the local consensus state"`;
- a stored precommit must be at the local index, pass `validate_vote()`, have step
  `Precommit`, the record's height/round, and a stored prevote:
  `"durable PRECOMMIT cannot restore the local consensus state"`;
- lock/valid consistency: no lock without valid state, `valid_round >= locked_round`,
  `locked_round <= round`, nonzero locked hash:
  `"durable lock and valid-round state are inconsistent"`;
- valid state: `valid_round <= round` and nonzero valid hash:
  `"durable valid block or round is invalid"`;
- non-NIL precommit must match the lock:
  `"durable non-NIL PRECOMMIT does not match the lock"`;
- commit marker consistency:
  `"durable commit marker is invalid"` for committed state with
  `commit_round > round` or zero committed block, and
  `"uncommitted state contains commit data"` for uncommitted state with commit fields.

A successful restore places the stored prevote/precommit in the current round's local
slots. Phase restoration is: `Commit` when the record is committed; otherwise
`Precommit` when a precommit is stored; otherwise `Precommit` (non-NIL) when a prevote
is stored with a lock at the current round; otherwise `Prevote` when a prevote or a
current-round lock exists; otherwise `Propose`. A stored non-NIL prevote also restores
the proposal fields to that block. Remote votes are not stored in the record and are
not restored. Part 8 has the full transition rules.

## Tests and status notes

`tests/test_consensus_safety.cpp` runs these cases; `main()` reports
`consensus safety tests: all passed (17 cases)`:

| Case | What it exercises |
|---|---|
| `s01_one_prevote_and_one_precommit_are_separate` | prevote stored, current-round polka proof stored, exact prevote retransmission leaves sequence unchanged, then precommit stored for the same height/round |
| `s02_conflicting_prevote_is_rejected_including_nil_conflict` | different block, same block with a different timestamp/signature, and NIL conflicts all refused after one prevote |
| `s03_conflicting_precommit_is_rejected` | second differently signed precommit refused after a valid prevote, polka and precommit |
| `s04_old_height_and_round_are_rejected_but_round_can_advance` | older height/round refused, round can advance, after commit the next height must start at round 0, old height refused at the new height |
| `s05_restart_restores_both_votes_and_lock_state` | reload restores prevote, precommit and lock; state machine restores `Precommit` and `may_precommit()` for the locked block; conflicting prevote refused after round advance |
| `s06_lock_cannot_change_without_a_new_valid_round_proof` | same-round conflicting polka refused; stale valid-round proof refused; proof whose local vote conflicts with stored vote refused (needs three external); fresh external prior-round proof proves the new block; new prevote allowed; current-round polka moves lock to new block; restore shows new precommit eligibility |
| `s07_truncated_or_corrupt_record_fails_closed` | record overwritten with `TVSAFE` fails load and leaves the store unable to sign |
| `s08_disk_write_failure_does_not_release_vote` | path in a missing directory fails load and signing, and no file appears |
| `s09_wrong_chain_or_genesis_record_is_rejected` | store bound to a different chain ID refuses the existing record |
| `s10_missing_record_after_prior_signing_fails_closed` | after a signed record exists, deleting the record while the `.lock` marker remains causes load and signing failure |
| `s11_two_process_instances_cannot_open_the_same_signer_record` | second store on the same safety path cannot load while the first holds the sidecar lock |
| `s12_postwrite_fault_never_releases_or_forgets_the_vote` | `post_write_fault` returning false fails `persist_vote`, marks the store unloaded, and after restart the written prevote is present and still blocks a conflicting vote |
| `s13_verified_commit_survives_restart_and_gates_next_height` | commit marker survives restart, state machine restores `Commit`, `start_height(9)` and `advance_to(9,0)` work, commit marker clears for the new height, old-height vote refused |
| `sm01_propose_prevote_precommit_commit_transitions` | state machine propose/prevote/precommit/commit path, idempotent vote retransmission, duplicate conflict refusal, next height after commit |
| `sm02_wrong_proposer_and_invalid_proposal_cannot_be_voted` | wrong proposer rejected; invalid proposal moves to prevote and permits only NIL prevote |
| `sm03_timeouts_advance_only_the_current_phase` | propose/prevote/precommit timeouts, local vote prerequisites, a decided NIL is not revised by a late polka, next height before commit refused |
| `sm04_current_polka_locks_and_prior_proof_controls_local_prevote` | current-round polka locks; stale `valid_round` cannot unlock; new current-round polka replaces the lock; local prevote permission follows the lock |

Integration coverage outside this file:

- `tests/test_consensus_runtime.cpp` exercises the store through the runtime: the
  restart sweep checks the safety position never moves backward and released votes are
  never replaced, and the vote-persist failure case replaces the safety destination with
  a directory, checks that no prevote enters the outbox and that the runtime stops.
  Its `main()` prints `all passed (6 cases)` while running seven test functions (part 8
  notes this).
- `tests/test_node_consensus.cpp` includes a POSIX-only restart case (`#ifndef _WIN32`)
  that kills a validator with `SIGKILL`, restarts it on the same files, and checks that
  it does not release conflicting votes and commits again.

Status notes in `docs/DESIGN-CONSENSUS.md` describe the store as a local development
capability, not a public-network readiness claim; `docs/CHAIN-REQUIREMENTS.md` records
that restart consensus is not fully proven and lists remaining gaps. Those notes were
measured at earlier commits and are repeated here rather than re-measured. The durable
safety record proves only what this validator signed and stored; it does not protect
keys at rest, does not prevent an operator from deleting or restoring files, and does
not replace the certificate and finality checks in part 7.
