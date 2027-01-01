# Tazvera Chain — architecture, part 12 of 100: persistence

This is the twelfth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not
a plan. Part 1 is the map; part 5 covers the chain file's JSON format, grammar and loader;
this part is the room called "persistence".

Persistence is the rule that nothing the node will rely on after a restart exists only in
memory. Three artifacts carry state across a process boundary, each with its own writer,
lock and failure rule:

| Artifact | File | Format | Written by |
|---|---|---|---|
| Chain | the `--chain` path (JSON) | `to_json(chain)` (part 5) | `save_chain_json()` in `src/persist.cpp` |
| Node key | the `--key-file` / `--identity` / `--new-key` path | two lines of 64 hex | `write_new_key_file()` in `tools/taznode/main.cpp` |
| Consensus safety record | `--consensus-state`, default `<chain file>.consensus` | fixed binary record with SHA-256 | `DurableSafetyStore` in `src/consensus_safety.cpp` |

The chain file is the public ledger. The key file holds the private seed and its public key.
The safety record is the validator's local anti-double-sign memory. The chain file's JSON
layout, strict parser, replay checks and `LoadOptions` are part 5; this part covers how the
three artifacts are created, locked, flushed, replaced, read back and wired into `taznode`.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/persist.hpp` | `LoadOptions`, `save_chain_json()`, `load_chain_json()`, `load_chain_json_text()`, `parse_block_text()`, `parse_transaction_text()`, `testing::persist_stop_before_rename` |
| `src/persist.cpp` | strict JSON parser, `WriterLock`, stale-temp sweep, read-back and atomic replace, `load_document()`, `load_chain_json()` |
| `include/taz/startup.hpp`, `src/startup.cpp` | `StartupConfig`, `StartupResult`, `load_chain_at_startup()`: fail-closed genesis pin |
| `include/taz/consensus_safety.hpp` | `ConsensusSafetyRecord`, `DurableSafetyStore`, `ConsensusStateMachine` |
| `src/consensus_safety.cpp` | record encoding/decoding, checksum, `LockHandle`, `durable_replace()`, store operations, state-machine restore |
| `src/consensus_runtime.cpp` | constructs `DurableSafetyStore`, orders safety writes before votes/commits, calls the node's chain-save callback |
| `tools/taznode/main.cpp` | key creation/reading (`write_new_key_file()`, `read_key_file()`, `kMaxKeyFileBytes`), startup load, every chain-save call site, `--consensus-state` |
| `src/export_demo.cpp` | separate demo tool: writes generated demo chain JSON directly with `std::ofstream`, no lock or atomic replace |
| `tests/test_persist.cpp`, `tests/test_startup.cpp`, `tests/test_consensus_safety.cpp`, `tests/test_node_key_file.cpp`, `tests/test_consensus_runtime.cpp`, `tests/test_node_consensus.cpp` | persistence tests listed at the end |

Constants and limits enforced in this code:

| Name | Value | Where |
|---|---|---|
| chain writer lock retry for exclusive create | up to 10 s, 1 ms sleeps | `save_chain_json()` when `refuse_if_exists = true` |
| stale chain temp age | older than 1 hour | `sweep_stale_temp_files()` |
| chain temp name | `<path>.tmp.<pid>.<atomic counter>` | `save_chain_json()` |
| Windows replace retries | 10 attempts, sleep `10 * (attempt + 1)` ms | `save_chain_json()` on access/sharing/lock errors |
| chain reader limit | `LoadOptions::max_file_bytes = 64 MiB` by default | `load_chain_json()` (and part 5) |
| key file max size | `kMaxKeyFileBytes = 4096` bytes | `read_key_file()` |
| new key file length | 130 bytes (`64 hex + '\n'` twice) | `--new-key` output / `test_node_key_file` |
| key file POSIX mode | `0600`, created with `O_EXCL` | `write_new_key_file()` |
| safety magic | `"TZSAFE6\0"` (8 bytes) | `src/consensus_safety.cpp` |
| safety record version | `2` (`u32` little-endian) | `encode_record()` / `decode_record()` |
| safety record max size | `kMaxRecordBytes = 4096` bytes | read, decode and encode |
| safety vote size inside record | `234` bytes each (`kVoteEncodedSize`) | `consensus_vote.hpp` |
| safety chain ID max | `50` bytes (`kMaxVoteChainIdBytes`) | encode/decode |
| safety lock marker | 0 bytes = uninitialized, 1 byte `'1'` = initialized | `<safety path>.lock` |
| safety sequence | starts at 1, incremented per durable change, 0 rejected on decode | `DurableSafetyStore` |

## Chain file: durable save and the writer lock

The chain file format and loader are described in part 5. The persistence mechanics in
`src/persist.cpp` are:

- **Writer lock.** Every save takes an exclusive sidecar lock on `<path>.lock`. The lock
  file is opened/created and locked non-blocking: `flock(fd, LOCK_EX | LOCK_NB)` on POSIX
  (`open(O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0644)`), and `CreateFileW(OPEN_ALWAYS,
  share read/write)` plus `LockFileEx(EXCLUSIVE | FAIL_IMMEDIATELY)` on Windows. The lock
  file is permanent: it is never unlinked or renamed. The lock is advisory and only
  coordinates writers using `save_chain_json()`; readers take no lock. A busy lock fails
  immediately with an error that includes a warning about `NFS/SMB` and other network
  filesystems. Exclusive creation retries a busy lock for up to 10 seconds in 1 ms sleeps
  so the losing creator can report the authoritative refusal; once the lock is held it
  checks whether the target exists and fails with `"the chain file already exists; refusing
  to overwrite it (creation is exclusive)"` if it does. Ordinary saves do not retry.
- **Stale temporary sweep.** Before writing, `sweep_stale_temp_files()` scans the target's
  directory (or `.`) for regular files whose name starts with the target file name plus
  `.tmp.` and whose modification time is older than one hour, and removes them. It is
  best-effort and `noexcept`: it never fails the save, does not follow symlinks, never
  touches the `.lock` file or other prefixes, and builds UTF-8 paths so non-ASCII names work
  on Windows. Younger temp files are left alone because another process may still be
  writing them.
- **Write and verify.** The chain text is `to_json(chain)`. It is written to a unique
  temporary file `<path>.tmp.<pid>.<counter>` created exclusively (`O_CREAT | O_EXCL` with
  mode `0644` on POSIX; `CREATE_NEW` on Windows). The write loop handles short writes and
  `EINTR`; the file is flushed with `fsync` on POSIX or `FlushFileBuffers` on Windows (in
  1 MiB chunks) and closed. The temporary file is then read back and compared byte-for-byte
  with the written text; a mismatch deletes it and fails with `"the temporary file does not
  match what was written"`.
- **Crash seam.** If `testing::persist_stop_before_rename` is true (test only), the save
  stops after flush/read-back and before the rename, returning false with `"stopped before
  rename (test)"` and deliberately leaving the complete temp file behind. `t07_atomic_save`
  uses this to simulate a crash at the worst moment.
- **Atomic replace.** On POSIX the temp file is renamed over the target with
  `std::filesystem::rename`, then the parent directory is opened with `O_DIRECTORY` and
  `fsync`ed; failure to open or sync the directory is ignored on this path. On Windows the
  replace is `MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`, retried up
  to 10 times with `10 * (attempt + 1)` ms sleeps for `ERROR_ACCESS_DENIED`,
  `ERROR_SHARING_VIOLATION` or `ERROR_LOCK_VIOLATION` (an indexer or antivirus may briefly
  hold the file). On replace failure the temp file is removed and the last error is
  reported.
- **Cleanup.** An exception handler removes the temp file if its name was chosen; the
  function returns false and sets `*error` rather than throwing for ordinary filesystem
  failures (tested by `t16_save_never_throws`). A failed save leaves the previous target
  file intact and leaves no `.tmp.` file behind; the `.lock` file stays.
- **Exclusive creation.** `save_chain_json(chain, path, error, true)` is the creation path
  used by `--init-genesis`: under the lock it refuses an existing path, including one
  created by a concurrent creator. `t20_exclusive_create_race` runs two threads and checks
  exactly one wins and the later ordinary overwrite succeeds.

The reading path in `load_chain_json()` (part 5) refuses non-regular or unreadable paths
(`"not a readable regular file: <path>"`), checks the size against `max_file_bytes` before
reading (`"the file is larger than the allowed size"`), reads the whole file and verifies
the read, then delegates to `load_chain_json_text()`. Reading holds no writer lock: a reader
sees either the old complete file or the new complete file because the writer replaces by
rename. On any failure the target `Chain` passed by the caller is left untouched.

`load_chain_json()` is the import path: with no pin it accepts any internally consistent
chain, including one an attacker built. The startup path in `src/startup.cpp` is the
fail-closed one.

## Startup pin

`load_chain_at_startup(const StartupConfig&, Chain& out, std::string* error)` wraps the
loader for programs that start and join a chain:

1. If `cfg.trusted_genesis` is empty, refuse immediately with
   `"refusing to start: no trusted genesis commitment is configured"`.
2. If `cfg.chain_file` is empty, refuse with
   `"refusing to start: no chain file is configured"`.
3. Set `LoadOptions::require_genesis_pin = true` and
   `LoadOptions::expected_genesis_commitment = cfg.trusted_genesis`, then call
   `load_chain_json()`. Any failure is returned as
   `"cannot load <chain_file>: <loader_error>"`.
4. Return `StartupResult{true, {}}` on success; on failure `out` is untouched.

`trusted_genesis` is documented as coming from outside the file (release note, signed tag,
operator configuration), never from the file being checked. `load_chain_json()`'s own pin
fields remain optional (`require_genesis_pin` defaults to false), so library tools and old
callers are unchanged; the node requires `--expect-genesis` before loading (`tools/taznode/main.cpp`).

## Node key files

A key file is two lines: the 64-character hex private seed followed by the 64-character hex
public key, 130 bytes including newlines. The path is used by `--new-key`, `--key-file`
(for producer ticks and one-shot transactions) and `--identity` (for peer identity and
validator consensus). The crypto layer does not derive a public key from a seed in this
path, so both lines are stored and the node verifies later that they belong together.

- **Creating with `--new-key`.** `--new-key <path>` generates a key pair, writes the file
  and stops; it cannot be combined with other actions. The node prints the address and
  refuses to print the seed. It first checks the path with
  `std::filesystem::symlink_status` and refuses any existing entry, including a dangling
  symlink, with `"the key file already exists; refusing to overwrite it"`. On POSIX
  `write_new_key_file()` creates the file with
  `O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC` and mode `0600` from the first
  byte, writes all bytes, calls `fsync`, and unlinks the file if writing or closing fails;
  creation errors are `"cannot create the key file"` / `"cannot write the key file"`. On
  Windows it checks `std::ifstream(path)` for existence and then writes with `std::ofstream`
  (no `fsync`); the existence check and create are not one atomic operation, so a race
  between two creators is not closed on Windows in this function (the earlier node-level
  existence check is also non-atomic).
- **Reading with `read_key_file()`.** The file size is checked first; a file larger than
  `kMaxKeyFileBytes` (4096) is refused with `"the key file is too large to be a key file"`.
  On POSIX, if `stat()` succeeds and any group or other permission bits are set
  (`st_mode & (S_IRWXG | S_IRWXO) != 0`), the node prints
  `"taznode: warning: the key file <path> is readable by other users; run: chmod 600 <path>"`
  and continues; the warning never prints the seed. The file is opened as text and the first
  two lines are read. Each line is trimmed of leading/trailing spaces, tabs and trailing
  `\r`. Both remaining strings must be exactly 64 hex characters (upper or lower case);
  otherwise the error is `"the key file needs 64 hex characters on each of two lines"`.
  Bytes are decoded into `PrivKey` and `PubKey`; the temporary seed vector is wiped with
  `secure_wipe()` and the seed hex string is overwritten with NULs. Missing or unreadable
  files fail with `"cannot open the key file"`.
- **Use.** The node verifies consistency when signing: `sign_transaction()` signs and then
  verifies with the stored public key, returning `"the key file is inconsistent: that
  public key does not belong to that seed"` on mismatch. For consensus, `ConsensusRuntime`
  also checks `public_from_private(key) == public_key`. `--sign-transfer`, `--sign-asset-transfer`
  and `--sign-accept-veto` only sign and print; they do not write the chain file.

## Durable consensus safety store

`DurableSafetyStore` in `include/taz/consensus_safety.hpp` / `src/consensus_safety.cpp` is
the single-validator local anti-double-sign record. It is separate from the chain file and
has its own binary format, lock, checksum and write ordering. `ConsensusRuntime` constructs
one per validator with `safety_path` (node default `<chain file>.consensus`, overridden by
`--consensus-state <path>`), `CHAIN_ID`, the chain's genesis commitment, the local
validator's address and canonical index in the validator set, and the validator set manifest.

### Record format

All integers are little-endian and all byte arrays are raw bytes. `encode_record()` writes,
in order:

1. magic `"TZSAFE6\0"` (8 bytes);
2. version `u32 = 2`;
3. chain ID length `u16` (1..50) followed by the chain ID bytes;
4. `genesis_commitment` (32 bytes);
5. local validator `address` (20 bytes);
6. local validator `index` (`u32`);
7. `height` (`u64`) and `round` (`u32`);
8. prevote presence flag (0/1); if present, the 234-byte encoded vote;
9. precommit presence flag (0/1); if present, the 234-byte encoded vote;
10. lock flag (0/1), `locked_block` (32 bytes), `locked_round` (`u32`);
11. valid-round flag (0/1), `valid_block` (32 bytes), `valid_round` (`u32`);
12. committed flag (0/1), `committed_block` (32 bytes), `commit_round` (`u32`);
13. `sequence` (`u64`);
14. SHA-256 of all preceding bytes (32 bytes).

The encoder refuses chain IDs outside 1..50 bytes, a committed record with a nonzero
commit block or `commit_round > round`, an uncommitted record carrying commit data, and
any record larger than `kMaxRecordBytes`. On disk the record is one small file (normally
well under 1 KiB) and the reader rejects oversized files before loading them.

### Loading and fail-closed checks

`DurableSafetyStore::load(why)` is all-or-nothing; any failure leaves `loaded_ = false` and
the store refuses every subsequent operation until a successful load:

- The path or chain ID must be non-empty and the chain ID at most 50 bytes
  (`"safety store path or chain ID is invalid"`).
- Acquire the sidecar `<safety path>.lock` exclusively; failure is
  `"another process holds this validator safety record lock"`. On POSIX the lock file is
  opened `O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW` with mode `0600` and locked with
  `flock(LOCK_EX | LOCK_NB)`; on Windows `CreateFileW` with `FILE_FLAG_OPEN_REPARSE_POINT`
  and share read/write, rejects reparse points, and uses `LockFileEx(EXCLUSIVE |
  FAIL_IMMEDIATELY)`. The lock is held for the lifetime of the store and released by the
  destructor. A second store in the same or another process fails to load while the first
  holds it.
- Check the lock marker: a zero-length lock file means uninitialized; a one-byte file
  containing `'1'` means initialized; any other size/content fails with
  `"safety lock marker is corrupt"`.
- Validate the validator set and check that the local index exists and its address matches
  the passed local address (`"local validator identity does not match the canonical validator set"`).
- Inspect the record path with `symlink_status`; a symlink is refused with
  `"safety record path must not be a symlink"`. Other inspection errors fail with
  `"could not inspect safety record path"`.
- If the record file does not exist: refuse with
  `"durable safety record is missing after prior signing"` when the lock marker says
  initialized; otherwise initialize an empty in-memory record with this chain ID and genesis
  commitment and succeed (no file is written yet, and the marker is not set by this step).
- If the record exists: read it (`"could not open safety record for reading"`,
  `"safety record has an invalid file size"`, `"could not read complete safety record"`),
  decode and verify it, then write and `fsync` the `'1'` marker if it was not set. A valid
  existing record always marks the lock initialized before returning success.

`decode_record()` verifies, in order: minimum size, maximum size, magic, and SHA-256
checksum over the payload (`"safety record checksum mismatch"`); version `2` and chain ID
length; chain ID and genesis equal the expected values (`"safety record belongs to a
different chain or genesis"`); local address and index match
(`"safety record belongs to a different local validator"`); both vote flags are 0/1 and
present votes decode as canonical 234-byte votes; every present vote's height, round, step,
validator index, address and signature validate against the expected chain, genesis and
validator set (`"persisted PREVOTE does not match its safety record"`,
`"persisted PRECOMMIT does not match its safety record"`, `"persisted PRECOMMIT has no
preceding PREVOTE"`); lock/valid block hashes are non-zero and their rounds do not exceed
the current round (`"persisted lock round or block hash is invalid"`,
`"persisted valid round or block hash is invalid"`); a lock requires a valid-round state at
the same or newer round (`"persisted lock is missing a matching-or-newer valid-round
state"`); a non-NIL precommit matches the durable lock (`"persisted non-NIL PRECOMMIT does
not match the durable lock"`); sequence is nonzero, height is nonzero and at most
`INT64_MAX`, and round is at most `INT32_MAX`; and commit flags/data agree. All failures
return false with the message in `*why`.

### Store operations and write ordering

Once loaded, the store exposes:

- `advance_to(height, round)`: moves the consensus position forward; height can stay the
  same while the round increases, a new height must be exactly the previous height + 1 at
  round 0 and only after the previous height was marked committed, and a committed height
  cannot move to another round. Same height/round is a no-op returning true.
- `persist_valid_round_proof(proof)`: records a prior-round non-NIL PREVOTE proof supported
  by all three non-local validators (or more), allowing a locked validator to unlock at a
  newer round.
- `persist_vote(vote)`: records the local validator's PREVOTE or PRECOMMIT before it is
  released; enforces one vote per height/round/step, same-height/round step order
  (PREVOTE then PRECOMMIT), lock rules, and that a non-NIL precommit matches the lock.
  Exact retransmission of the already-recorded vote returns true without rewriting.
- `persist_prevote_proof(current_round_proof)`: records the current-round PREVOTE polka
  that updates the lock; requires three or four valid PREVOTE votes (including the local
  vote unless three external validators sign) and refuses conflicting polkas at the same
  height/round or a lock moving backward.
- `mark_height_committed(commit_proof)`: records the verified commit certificate for the
  active height; requires three or four PRECOMMIT votes, matching height/round/block,
  and (when the local signature is absent or untracked) three external votes.

Each mutating operation validates the request, copies the record, increments `sequence`
(refusing overflow with `"safety record sequence is exhausted"`), encodes it, and calls
`durable_replace()`. If the replace fails, or the optional test seam `post_write_fault_`
returns false, or updating the lock marker fails, the store sets `loaded_ = false` and
returns false with `"durable safety write or post-write verification failed"` (the commit
marker path reports `"durable commit marker write or post-write verification failed"`).
It does not advance its in-memory record in that case, and it will not accept further
operations until reload. This is what keeps a failed disk write from releasing a vote:
`tests/test_consensus_runtime.cpp` records a vote failure and asserts the runtime stops
with `"stopped after a safety persistence failure"` and stops producing outbox messages.

`durable_replace()` writes the new record to
`<path>.tmp.<steady_clock_count>.<atomic sequence>`, created exclusively. POSIX uses
`O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW`, mode `0600`, a write loop that
retries `EINTR`, `fsync`, `close`, `rename` over the target, then opens the parent directory
with `O_DIRECTORY` and `fsync`s it. Windows uses `CreateFileW` with `CREATE_NEW` and
`FILE_FLAG_WRITE_THROUGH`, writes in chunks, `FlushFileBuffers`, closes, and
`MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`. Errors are reported as
`"could not create temporary safety record"`,
`"could not durably flush temporary safety record"`, or
`"could not atomically replace safety record"`; on POSIX, if the rename succeeded but the
parent directory could not be opened or synced, the message says so explicitly
(`"safety record replaced but parent directory could not be opened for fsync"` /
`"... fsync failed"`). The temporary file is removed on failure before the rename.

Unlike the chain writer, the safety store does not run a stale-temp sweep; temporary files
left by a crash are simply ignored on load because the record path itself is fixed. No test
for safety temp cleanup was found in the tests read for this part.

### Restoring consensus state

`ConsensusStateMachine::restore(record)` in `src/consensus_safety.cpp` validates a decoded
record again before restoring in-memory phase, proposal, votes, lock and commit state
(errors include `"durable consensus record belongs to a different chain or has invalid
position"`, `"durable PREVOTE cannot restore the local consensus state"`,
`"durable PRECOMMIT cannot restore the local consensus state"`,
`"durable lock and valid-round state are inconsistent"`, and
`"durable commit marker is invalid"`). `ConsensusRuntime::init()` loads the store, advances
an empty record to `chain.height() + 1` at round 0 if needed, then restores the state
machine and gossip cache from the stored record. Startup reconciles the record against the
chain: if the chain already contains the recorded height it marks the height committed from
the certificate in the next block (or the known tip certificate), advances to the next
height, and rebuilds; if the chain is behind it waits for sync/consensus. `ConsensusRuntime::start()`
returns false if the safety store cannot load or the initial advance fails, and the node
exits with code 3.

## Where the node persists

`tools/taznode/main.cpp` is the only caller that wires these artifacts into a running node:

- **Chain creation.** `--init-genesis` builds a fresh chain and calls
  `save_chain_json(fresh, chain_file, &save_err, true)` (exclusive creation). On failure it
  prints `"taznode: cannot write <chain file>: <error>"` and exits 3. It prints the new
  genesis commitment; later starts must pass that value to `--expect-genesis`.
- **Startup load.** Loading requires `--expect-genesis <64 hex>`; missing or malformed pin
  is a usage error (exit 2). The node builds `StartupConfig{chain_file, pin}` and calls
  `load_chain_at_startup()`; refusal exits 3 and leaves any existing chain in memory
  unchanged. `--init-genesis` and loading are mutually exclusive as CLI actions.
- **Consensus wiring.** For a protocol-4 chain served with `--serve` and a validator
  `--identity`, the node sets `ccfg.safety_path` to `--consensus-state` if given, else
  `chain_file + ".consensus"`, sets `ccfg.persist_chain` to
  `save_chain_json(chain, chain_file, e)`, constructs `ConsensusRuntime`, and starts it;
  a start failure exits 3. Consensus flags without a validator identity or without
  `--serve` are refused as usage errors.
- **Consensus commit order.** In `ConsensusRuntime`, a committed block's safety record is
  written first (`mark_height_committed` before `chain.accept_block()`/`finalize_tip()`),
  then `persist_chain()` saves the chain. A chain-save failure marks consensus stopped and
  reports `"consensus: cannot write the chain: ..."`; the safety record still records the
  commit, so a restart cannot sign the height again. `reconcile()` similarly persists the
  commit marker from a certificate before finalizing/advancing.
- **Peer sync.** After accepting any blocks from a peer the node calls
  `save_chain_json(chain, chain_file, &save_err)` even if the batch stopped in the middle.
  On failure it prints `"taznode: cannot write <chain file>: <error> - stopping rather than
  running ahead of the file"` and calls `std::exit(3)`.
- **Fork choice.** When `choose_chain()` selects `TakeTheirs`, the candidate chain is
  saved to the chain file before the in-memory chain is replaced; a save failure exits 3
  with the same "stopping rather than running ahead" message. The old chain is not
  truncated or replaced until the candidate save succeeds.
- **Producer ticks and one-shot transactions.** A block produced by `--produce-every` is
  saved before the next tick; failure prints the error and returns 3 (after
  `net_cleanup()`). A one-shot `--transfer`, `--register-asset` or `--transfer-asset`
  append is saved and only then printed; a save failure returns 3. `--sign-*` modes do not
  write the chain file; `--sign-only` previews state on a disposable copy.
- **Key file uses.** `--produce-every` and `--identity` call `read_key_file()` at startup;
  one-shot transaction commands call it before signing. For protocol-4 chains, one-shot
  block production (`--produce-every` or a one-shot transaction block) is refused with
  exit 3, so protocol-4 blocks come only through consensus.

## Tests

Persistence coverage is spread across these test files:

| File | What it checks |
|---|---|
| `tests/test_persist.cpp` | ten numbered chain-file sections (save, load, strict JSON, replay, integrity, incomplete, atomic save, restart, versions, random damage) plus `t11_repository_demo_files`, `t13_non_ascii_path`, `t14_require_genesis_pin`, `t15_version_consistency`, `t16_save_never_throws`, `t17_cleanup_on_failure_utf8`, `t18_stale_cleanup_unicode`, `t19_writer_lock_process_and_crash`, `t20_exclusive_create_race`. Notably `t07_atomic_save` stops before rename and loads the leftover temp; `t19` runs a child process that holds the writer lock, proves a reader still loads, a second writer fails in under two seconds with the NFS/SMB warning, a forced `SIGKILL`/`TerminateProcess` releases the OS lock and the lock file remains with the same inode on POSIX |
| `tests/test_startup.cpp` | `s01` right pin loads; `s02` wrong pin refuses and leaves the target empty; `s03` missing pin fails closed before touching the file; `s04` a self-consistent forged chain is refused by the real pin; `s05` plain pre-v9 files and producer chains load with their pin |
| `tests/test_consensus_safety.cpp` | `s01`..`s13`: one prevote/precommit per step, nil/conflicting votes refused, old height/round refused while round advances, restart restores both votes/lock/phase, lock change requires a prior-round proof, truncated/corrupt record fails closed, missing directory/disk failure, wrong chain/genesis refused, missing record with initialized lock fails closed, two store instances cannot share a record, post-write fault leaves the vote recorded but store unusable, verified commit survives restart and gates the next height; `sm01`..`sm04` cover the state machine restore/transition rules |
| `tests/test_consensus_runtime.cpp` | multi-node consensus in memory; `test_runtime_stops_when_vote_cannot_be_persisted` makes the safety destination unreplaceable and asserts the runtime stops after a safety persistence failure; `test_stopped_runtime_has_no_outbox_messages` asserts a chain-save failure stops output; `test_restart_sweep` kills and restarts validators at many cut points and checks the safety record never goes backward and no conflicting vote is released |
| `tests/test_node_key_file.cpp` | process-level: 130-byte two-line file, POSIX mode `0600`, seed never printed, no overwrite, symlink refusal, missing directory failure, oversized key refused, loose `0644` key still works with the "readable by other users" / `chmod 600` warning and no seed printed |
| `tests/test_node_consensus.cpp` | real four-validator `taznode` processes commit and save chains; POSIX restart test kills one validator with `SIGKILL`, restarts it on the same files, checks it resumes at or after its previous position, never releases a conflicting vote, learns its tip certificate from peers, commits again and agrees on the chain |
| `tests/test_node_binary.cpp` | real node startup/create processes: creation without pin, duplicate creation refused with exit 3 leaving the file unchanged, two-process creation race, right/wrong/malformed/missing pin exit codes, sign-only leaves the chain file byte-for-byte unchanged |

## Boundaries and observations

- **Not this part:** chain-file JSON grammar, format labels, loader replay rules, and the
  pin fields themselves are part 5; consensus vote/certificate formats and the consensus
  runtime loop are the consensus and safety parts; network, API, explorer and site
  behavior are their own parts. Transaction and state rules are parts 2 and 3.
- **Two separate files, two separate locks.** The chain writer locks `<chain file>.lock`;
  the safety store locks `<safety path>.lock`. They are intentionally independent and the
  safety record is written before the chain on commit. A crash between the safety write and
  the chain save can leave the record ahead of the chain; the runtime's reconcile/restart
  path handles that by waiting for or catching up the chain, and the safety record prevents
  a second vote at the same height/round.
- **Windows key creation race.** `write_new_key_file()` checks existence and then opens
  the path without `O_EXCL` equivalent on Windows, so the no-overwrite guarantee is checked
  by the node before the call and by `std::ifstream` inside it, but is not atomic against a
  concurrent creator; POSIX uses `O_EXCL` and refuses symlinks with `O_NOFOLLOW`. The
  tests for mode `0600`, symlink refusal and the no-overwrite path for `--new-key` run on
  POSIX only (`#ifndef _WIN32` in `test_node_key_file.cpp`); Windows behavior is recorded
  from source and not separately tested here.
- **Windows key file durability.** The Windows writer uses `std::ofstream` and `flush()`
  only; it does not call `FlushFileBuffers`, so disk power-loss durability of a new key
  file on Windows is not established by this code. The chain file and safety record do
  use flush-to-disk calls on both platforms.
- **Safety record temp cleanup.** `durable_replace()` deletes its temp on failure before
  rename, but a process crash during the write can leave `<safety path>.tmp.*` files.
  `load()` ignores them; there is no sweep like the chain writer's. No test for leftover
  safety temp files was found in the tests read for this part.
- **Safety record directory sync.** On POSIX, `durable_replace()` treats a failure to open
  or `fsync` the parent directory after a successful rename as an error; the new record is
  already in place at that point, the store marks itself unusable until reload, and reload
  reads the new record. On Windows `MoveFileExW` with `MOVEFILE_WRITE_THROUGH` is the
  directory durability mechanism and there is no separate parent-directory sync.
- **Chain writer directory sync on Windows.** `save_chain_json()` relies on
  `MOVEFILE_WRITE_THROUGH`; on POSIX it attempts to open and `fsync` the parent directory
  and ignores failures there. Whether a particular filesystem/device honors these calls is
  a platform/storage property and is not verified by this part.
- **Locking is advisory.** The writer locks coordinate only code that takes the same lock.
  The error text explicitly warns that NFS/SMB and similar network filesystems may not
  provide reliable OS file locking. Readers do not lock.
- **Demo writer.** `src/export_demo.cpp` is a development tool that generates throw-away
  chains and writes them with a plain `std::ofstream`; it does not use `save_chain_json()`,
  the writer lock, stale-temp sweep, or atomic replace. Its output is only for the explorer
  demo files and is not a node persistence path.
- **The loader does not pin by itself.** `load_chain_json()` with default options accepts
  any internally consistent chain; only `load_chain_at_startup()` and the node's required
  `--expect-genesis` enforce the out-of-band commitment (part 5).
- **`save_chain_json()` serializes whatever chain it is given.** Apart from refusing an
  empty chain, it does not re-run block acceptance rules; the loader is where consistency
  is checked (part 5). The node only calls it on chains it has accepted or created.

The exact constants, field order, error strings and call ordering above are taken from
`include/taz/persist.hpp`, `src/persist.cpp`, `include/taz/startup.hpp`, `src/startup.cpp`,
`include/taz/consensus_safety.hpp`, `src/consensus_safety.cpp`, `src/consensus_runtime.cpp`,
`include/taz/consensus_vote.hpp`, `tools/taznode/main.cpp` and `src/export_demo.cpp` at this
commit. Anything not exercised by the named tests is marked not verified rather than
assumed.
