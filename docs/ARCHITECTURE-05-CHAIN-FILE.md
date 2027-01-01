# Tazvera Chain — architecture, part 5 of 100: the chain file

This is the fifth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not
a plan. Part 1 is the map; part 2 is the transaction; part 3 is the state; part 4 is the
block; this part is the room called "the chain file".

The chain file is the one persistent artifact: a JSON document holding the genesis
manifest, the parameters of the build and every block from height 0 to the tip. It is also
the explorer's export format and the block-by-block wire format's source of truth. Writing
it is `save_chain_json()` in `src/persist.cpp`; reading it is `load_chain_json()` /
`load_chain_json_text()` in the same file; producing the bytes is `to_json()` in
`src/export.cpp`; the fail-closed startup wrapper is `load_chain_at_startup()` in
`src/startup.cpp`.

The central rule of loading is stated in `include/taz/persist.hpp`: loading does **not**
trust the file. It rebuilds genesis from the file's own manifest, checks the file's
commitment against that rebuilt genesis, then re-parses and re-plays every block through
`Chain::accept_block()`, so every block hash, transaction signature, state root, timestamp,
producer rule and protocol-4 certificate is checked again. On any failure the caller's
`Chain` is not touched.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/persist.hpp` | `LoadOptions`, `save_chain_json()`, `load_chain_json()`, `load_chain_json_text()`, `parse_block_text()`, `parse_transaction_text()`, and the `testing::persist_stop_before_rename` hook |
| `src/persist.cpp` | the strict JSON parser, typed field access, `parse_tx()`, `parse_block()`, `level_of()`, `load_document()`, the atomic writer and `WriterLock` |
| `include/taz/export.hpp`, `src/export.cpp` | `to_json()` for a whole chain, `block_to_json()`, `transaction_to_json()`, and the format-label rule |
| `include/taz/startup.hpp`, `src/startup.cpp` | `StartupConfig`, `StartupResult`, `load_chain_at_startup()`: the mandatory genesis pin |
| `include/taz/types.hpp` | `PROTOCOL_VERSION`, `CHAIN_ID`, `CORE_VERSION`, the fee/limit constants written into `params`, `MAX_BLOCK_TXS` |
| `include/taz/tx.hpp` | `TxKind` ordering used by the format-level rule; transaction fields |
| `include/taz/block.hpp`, `src/block.cpp` | `Block::hash()`, which the loader recomputes |
| `include/taz/chain.hpp`, `src/chain.cpp` | `init_genesis()`, `set_producers()`, `set_validator_set()`, `genesis_commitment()`, `accept_block()` |
| `include/taz/consensus_validator_set.hpp`, `src/consensus_validator_set.cpp` | `validate_validator_set()` and the set's hash used for `genesis_validators` |
| `include/taz/consensus_certificate.hpp`, `src/consensus_certificate.cpp` | commit-certificate bounds and decoding used by `parse_block()` |
| `tools/taznode/main.cpp` | `--init-genesis`, `--expect-genesis`, `--producers`, `--slot-seconds`, `--validators`; creation and load paths |
| `tests/test_persist.cpp`, `tests/test_startup.cpp`, `tests/test_security82.cpp`, `tests/test_node_binary.cpp`, `tests/fuzz/fuzz_load_chain.cpp` | the tests listed under "Tests" at the end |

Limits and defaults:

| Name | Value | Where enforced |
|---|---|---|
| `LoadOptions::max_file_bytes` | `64 * 1024 * 1024` (64 MiB) | checked against the text size in `load_chain_json_text()` and against the file size in `load_chain_json()` before reading |
| `LoadOptions::max_nodes` | `2'000'000` | `Parser`: every JSON value and every object key counts; exceeding it fails with `"the file holds too many JSON values"` |
| `LoadOptions::max_blocks` | `200'000` | `blocks` array length check (`"the file holds more blocks than this loader allows"`) |
| `LoadOptions::expected_genesis_commitment` | empty `std::optional` | optional out-of-band pin; compared after the file's own commitment check |
| `LoadOptions::require_genesis_pin` | `false` | when true, a load with no expected pin is refused |
| JSON depth | `MAX_DEPTH = 12` | `value(depth)` refuses `depth > 12` (`"JSON is nested too deeply"`) |
| JSON string length | `MAX_STRING = 4096` bytes | refuses a string once it would exceed 4096 printable ASCII characters |
| JSON object members | `MAX_MEMBERS = 64` | refuses an object with more than 64 members |
| `parse_block_text()` text | `32 * 1024 * 1024` bytes, `1'500'000` nodes | hard-coded inside `parse_block_text()` |
| `parse_transaction_text()` text | `64 * 1024` bytes, `1'000` nodes | hard-coded inside `parse_transaction_text()` |

The file constants written in `params` are the ones in `include/taz/types.hpp`:
`FEE_TRANSFER_V1 = 1000`, `MAX_BLOCK_TXS = 7000`, `LIMIT_WINDOW_BLOCKS = 1000`,
`MAX_HOLD_BLOCKS = 100000`, `SAFETY_DELAY_BLOCKS = 500`, `MAX_GUARDIANS = 5`,
`RECOVERY_DELAY_BLOCKS = 300`.

## The JSON grammar the loader accepts

`src/persist.cpp` contains its own small parser (`struct JVal`, `class Parser`) rather than a
general JSON library. It accepts only the subset the chain file uses:

- The document must be an object; values are only objects, arrays and strings. Numbers,
  `true`, `false`, `null`, comments and single quotes are refused. So are trailing commas,
  missing commas/colons, duplicate object keys and any bytes after the closing brace.
- Whitespace is limited to space, `\n`, `\r`, `\t`. Indentation, compact formatting and
  arbitrary whitespace are all accepted; the final newline is optional.
- Strings are printable ASCII only: bytes `< 0x20` and `> 0x7e` are refused, as are
  backslash escape sequences. A UTF-8 byte-order mark at the start of the file is refused
  with its own message (`"the file starts with a byte-order mark; it must be plain ASCII
  JSON"`). A NUL byte truncates nothing; it is simply a control character inside a string
  and is refused.
- An empty document or one cut short fails with `"the file ends too early (cut short?)"`.
  Parser errors carry `(at byte N)`.
- `Parser::count_node()` counts every value plus every object key against `max_nodes`.

Typed access in `src/persist.cpp` is equally strict:

- `exact_keys()` / `exact_keys_with_optional()` require every listed key, allow only listed
  optional keys, and refuse any unknown key. Errors read `<what> is missing the field "x"`
  or `<what> has an unknown field "x"`.
- `dec_u64()` requires a non-empty decimal string of at most 20 digits, with no leading zero
  unless the value is exactly `"0"`, no `+` or `-`, no spaces, no fraction, and no overflow
  of `uint64_t`. Values such as `"+1"`, `"01"`, `"-1"`, `"1.0"`, `""`, `" 1"` and
  `"18446744073709551616"` are refused.
- `dec_i64()` accepts one leading `-` for signed fields (timestamp), then applies the same
  canonical decimal rules; `"-0"` is refused as well as values outside `int64_t`.
- `hex_of<T>()` requires exactly `2 * sizeof(T)` lowercase hex characters
  (`[0-9a-f]`); uppercase, a wrong length and non-hex characters are refused. Addresses are
  40 hex characters, public keys and 32-byte hashes are 64, signatures are 128.
- `hex_bytes_of()` requires even length, lowercase hex and at most
  `2 * kMaxCommitCertificateEncodedSize` hex characters; an empty string (empty
  certificate) is valid.

The writer's `json_escape()` can escape quotes, backslashes and control characters, but a
valid chain only contains fixed ASCII strings and hex, so normally no escapes are emitted.
Because the parser refuses escapes, a file with an escaped character is not accepted even
if it would decode to valid text.

## The top-level file layout

`to_json(Chain)` in `src/export.cpp` writes the whole file. Every number is a decimal
**string** (a 64-bit integer does not fit in a JavaScript number); every byte array is
lowercase hex. The layout, in writer order, is:

```json
{
  "format": "tazvera-chain-export-v4",
  "chain_id": "tazvera-local-prototype-v1",
  "protocol_version": "3",
  "genesis_commitment": "<64 hex>",
  "params": {"fee_transfer_v1": "1000", "max_block_txs": "7000", "limit_window_blocks": "1000", "max_hold_blocks": "100000", "safety_delay_blocks": "500", "max_guardians": "5", "recovery_delay_blocks": "300"},
  "genesis_balances": [
    {"address": "<40 hex>", "balance": "<decimal>"},
    {"address": "<40 hex>", "balance": "<decimal>"}
  ],
  "genesis_producers": [
    "<40 hex>"
  ],
  "genesis_slot_seconds": "40",
  "genesis_validators": [
    "<64 hex public key>",
    "<64 hex public key>",
    "<64 hex public key>",
    "<64 hex public key>"
  ],
  "blocks": [
    { "height": "0", ... }
  ]
}
```

The fields and their loader rules:

| Field | Required? | Rule |
|---|---|---|
| `format` | yes | must start with `tazvera-chain-export-`; tag must be `v1`, `v2`, `v3`, `v4` or `v5` (see format labels below) |
| `chain_id` | yes | must equal `CHAIN_ID` (`"tazvera-local-prototype-v1"`); otherwise `"the file belongs to a different chain (chain ID differs)"` |
| `protocol_version` | yes | must equal `PROTOCOL_VERSION` (3). Lower values fail as older than this build; higher fail as unsupported. The writer always puts `PROTOCOL_VERSION` here, even when the blocks themselves are protocol 4 |
| `genesis_commitment` | yes | 32-byte lowercase hex; must equal the commitment recomputed from the genesis manifest |
| `params` | yes | object with exactly the seven keys above, in any order; every value must equal the constant in `include/taz/types.hpp`, otherwise `"parameter <name> differs from this build, so the chain cannot be verified here"` |
| `genesis_balances` | yes | array of exactly two objects, each with exactly `address` and `balance`; the addresses must differ; a balance of zero is allowed and recorded; one entry produces the older-file message, other counts `"genesis_balances must list exactly 2 accounts"` |
| `genesis_producers` | optional | when present, array of 1 to 64 addresses. `Chain::init_genesis()` / `set_producers()` then refuse the zero address, duplicates and out-of-range counts; the failure surfaces as `"genesis could not be created"`. Order matters: it is the producer schedule and is committed |
| `genesis_slot_seconds` | optional | only allowed when `genesis_producers` is present (`"genesis_slot_seconds needs genesis_producers"`); must be canonical decimal in the range 4..86400 (`MIN_SLOT_SECONDS`..`MAX_SLOT_SECONDS`). Omitting it means no slots; writing `"0"` is out of range |
| `genesis_validators` | optional | when present, array of exactly 4 public keys (32 bytes each). Each becomes `{address_from_pubkey(key), key, 1}`; `validate_validator_set()` requires non-zero keys/addresses, matching address, power 1 and no duplicate address or key. The list must also be in strictly ascending address order, and `Chain::set_validator_set()` must accept it. A present key binds the chain to protocol 4 |
| `blocks` | yes | non-empty array; must contain at least block 0; at most `options.max_blocks` entries |

Unknown top-level fields are refused. The writer emits `genesis_producers` only when the
chain has a producer set, `genesis_slot_seconds` only when that set has a non-zero slot
length, and `genesis_validators` only when the chain has a validator set. A protocol-3
chain therefore has no `genesis_validators` key.

Reader/writer ordering detail: the two genesis accounts are stored and written in the order
`init_genesis()` was called with, and the loader rebuilds the chain from the two entries in
file order. `genesis_commitment_of()` sorts the two accounts by address before hashing, so
swapping the two entries preserves the commitment and the genesis state root; the loaded
chain's `genesis_balances()` vector keeps the file order. The tests checked for this part
exercise commitment order independence, but a full file with the two entries swapped is not
separately asserted here (not verified).

## Format labels and the level rule

The `format` string is `"tazvera-chain-export-v" + level`. Both `to_json()` and the loader's
`level_of()` implement the same rule:

1. Start at level 1.
2. For every block: if `block.producer != Address{}`, level is at least 5.
3. For every transaction in every block:
   - `TxKind::Transfer` (kind 0) needs level 1;
   - any other kind below `TxKind::SetGuardians` (`SetSafety` 1, `CancelHeld` 2) needs
     level 2;
   - any kind at or above `TxKind::SetGuardians` (`SetGuardians` 3, `RecoveryVote` 4,
     `RecoveryCancel` 5, `RegisterAsset` 6, `TransferAsset` 7, `AcceptVeto` 8) needs level
     4.
4. The chain's level is the maximum of the starting value and all needs.

The level depends only on producer fields and transaction kinds. It does **not** depend on
block `protocol_version` or on the presence of a validator set: a protocol-4 chain with only
plain transfers and no producers is written with format `v1`, and upgrades to `v5` only when
a block carries a producer.

The writer emits only `v1`, `v2`, `v4` and `v5`. `v3` is deliberately never written. The
loader's table:

| Tag | Declared level | Veto layout expected | Meaning |
|---|---|---|---|
| `v1` | 1 | no (legacy layout without `veto` accepted; veto layout also accepted if every tx has it) | plain transfers |
| `v2` | 2 | no (same allowance as v1) | safety rules |
| `v4` | 4 | yes (`veto` required in every transaction) | guardian recovery with the veto key, Core v7+ |
| `v3` | 4 | yes, with a special check | Core v7 label before `-v4` existed: accepted as alias when all transactions use the veto layout. If any transaction lacks `veto`, the file is diagnosed as a Core v6 file (guardian recovery without veto; different signatures and state roots) and refused with a message naming Core v6 |
| `v5` | 5 | yes (`veto` required in every transaction) | producer signatures (v9) |

Anything else fails with `"unsupported chain file format ..."`. The current error string
says this build reads `v1`, `v2`, `v4` and `v5`; it does not mention the accepted `v3`
alias. After replay, the computed level must equal the declared level, otherwise
`"the file's format label (<tag>) does not match what the chain contains"`. A label cannot
claim less than the chain contains (for example a safety transaction under `v1`), and cannot
claim more (a plain chain under `v2` or `v4`, or a non-producer chain under `v5`).

### How the loader detects the transaction layout

Before parsing blocks, the loader scans the raw `blocks` array for objects with a
`transactions` array and records whether any transaction object has a `"veto"` key and
whether any lacks it. Malformed entries are skipped by this pre-scan and fail later in the
strict parser. The outcomes:

- both `any_with_veto` and `any_without_veto`: refused with
  `"transactions in this file use two different layouts"`;
- tag `v3` with any transaction lacking `veto`: refused with the Core v6 explanation;
- tag `v4` or `v5` with any transaction lacking `veto`: refused with
  `"format <tag> requires the veto field in every transaction (this looks like an older
  layout)"`;
- otherwise `with_veto = any_with_veto` is passed to `parse_block()` and `parse_tx()`.

A file with no transactions at all has `with_veto = false`; blocks with empty transaction
lists still parse. Legacy `v1`/`v2` files without `veto` (Core v6 plain/safety chains) load
because their rules are unchanged. A `v1`/`v2` file whose transactions all carry `veto`
(Core v7+ writer) also loads. A plain file cannot add a `veto` key to only one transaction:
that produces mixed layouts and is refused.

## Transactions and blocks inside the file

### Transaction object

`parse_tx(jv, with_veto, where)` requires an object with an exact key set:

- without the veto layout:
  `txid`, `protocol_version`, `chain_id`, `kind`, `from`, `to`, `amount`, `fee`, `nonce`,
  `expiry_height`, `daily_limit`, `hold_threshold`, `hold_blocks`, `ref`, `new_owner`,
  `guardian_threshold`, `guardians`, `pubkey`, `signature`;
- with the veto layout: the same plus `veto`;
- for kinds `RegisterAsset` (6) and `TransferAsset` (7): the veto layout keys plus `owner`,
  `asset_kind` and `doc_hash`. Only those two kinds carry the three asset fields; every
  other kind must not have them. Asset kinds require the veto layout
  (`"<where> is an asset registration, which this file's format cannot carry"`). The
  message says "registration" for both kinds because the check tests both kind values.

Field rules in `parse_tx()`:

- `protocol_version` must equal `PROTOCOL_VERSION` (3); no other value is accepted.
- `kind` must be at most `TxKind::AcceptVeto` (8); `"<where> has an unknown transaction
  kind"` otherwise.
- `from`, `to`, `new_owner`, `veto`, `owner` are 20-byte addresses; `ref`, `doc_hash` are
  32-byte hashes; `pubkey` is 32 bytes; `signature` is 64 bytes; all lowercase hex.
- `amount`, `fee`, `nonce`, `expiry_height`, `daily_limit`, `hold_threshold`,
  `hold_blocks`, `guardian_threshold` are canonical `uint64` decimal strings.
- `guardians` is an array of at most 64 addresses (the constant in the file parser is 64;
  the state rule `MAX_GUARDIANS = 5` is enforced later).
- `asset_kind` is a canonical decimal string that must fit in one byte (`<= 255`); the
  value 1..4 and non-zero `doc_hash` are shape rules checked by `validate_tx_shape()` during
  replay.
- `txid` must equal the recomputed `Transaction::txid()`
  (`"<where>: txid does not match the transaction contents (data was changed)"`).

`parse_tx()` checks only shape, widths, ranges, canonical numbers and the txid. Signatures,
nonces, balances, kind-specific fields and all state rules are checked when the block is
replayed through `Chain::accept_block()` (parts 2 and 3). `parse_transaction_text()` uses
the same function with `with_veto = true`, an empty-text refusal, the 64 KiB/1,000-node
bounds and the label `"transaction"`; the HTTP API and RPC use it for `POST /tx` and related
paths.

### Block object

`parse_block(jv, with_veto, where)` is described in part 4; the file-specific points are:

- Required keys: `height`, `protocol_version`, `chain_id`, `previous_hash`, `timestamp`,
  `state_root`, `hash`, `transactions`. Optional keys: `producer`, `producer_pubkey`,
  `producer_signature`, `consensus_round`, `validator_set_hash`,
  `last_commit_certificate`. Unknown keys are refused.
- `protocol_version` must be `PROTOCOL_VERSION` (3) or 4.
- A protocol-4 block must have all three of `consensus_round`, `validator_set_hash` and
  `last_commit_certificate`, with `consensus_round` fitting in `uint32_t`. At height 0 or 1
  the certificate must be empty; at height 2 and above it must decode and name
  `height - 1` and `previous_hash`. A protocol-3 block must not contain any of the three
  keys.
- The producer keys are all-or-none: `producer` requires both `producer_pubkey` and
  `producer_signature`; a key or signature without `producer` is refused. The trio is
  written only when `producer != Address{}`.
- `transactions` may contain at most `MAX_BLOCK_TXS` (7000) entries; each is parsed with
  `parse_tx(..., with_veto, ...)`.
- `timestamp` is a canonical signed decimal string (`dec_i64`); `height` is `uint64`.
- `hash` must equal the recomputed `Block::hash()`
  (`"<where>: block hash does not match the block contents (data was changed)"`).

`parse_block_text()` and `parse_transaction_text()` are the text entry points shared with
the network and API. `parse_block_text()` refuses empty text, text over 32 MiB and more than
1.5 million JSON values, then tries `parse_block(jv, true, "block message")` and on a parse
failure tries `parse_block(jv, false, "block message")`. It is the parser used by
block-by-block sync and consensus proposals, and therefore the same strictness applies to
a block received from a peer and a block read from disk. Part 4 covers the rest of the
block rules.

## Genesis reconstruction and the commitment

After the top-level fields and layout are known, the loader rebuilds genesis in this order:

1. Read `genesis_balances` and reject a single entry or any count other than two; reject
   duplicate addresses.
2. Read optional `genesis_producers` (1..64 addresses) and optional
   `genesis_slot_seconds` (only with producers, 4..86400).
3. Call `Chain::init_genesis(address0, balance0, address1, balance1, producers, slot)`.
   The call validates the two balances fit in `Amount`, the addresses differ, the producer
   list is valid and the slot range is valid; failure becomes
   `"genesis could not be created"`. This builds block 0 with its state root and its
   `previous_hash = genesis_commitment()` using domain `TAZVERA-GENESIS-V2` (no
   producers), `V3` (producers), or `V4` (producers with slots).
4. Read optional `genesis_validators`: exactly four 32-byte public keys, each with voting
   power one and derived address, validated by `validate_validator_set()`, in strictly
   ascending address order. `Chain::set_validator_set(manifest)` then turns block 0 into
   protocol 4 with `validator_set_hash` and recomputes `previous_hash` under domain
   `TAZVERA-GENESIS-V5`. A failure is prefixed `"genesis_validators: "`.
5. Compare `chain.genesis_balances()` with the parsed vector
   (`"genesis balances do not match"`).
6. Compute `expect_c = chain.genesis_commitment()`. The `genesis_commitment` field is
   required; parse it as 32 bytes and require equality
   (`"genesis_commitment does not match genesis_balances"`). This proves the file agrees
   with itself, not that it is the chain the caller wanted.
7. If `options.expected_genesis_commitment` is set and differs from `expect_c`, refuse with
   `"the genesis commitment does not match the value pinned for this chain (wrong chain, or
   a rebuilt genesis)"`.
8. If `options.require_genesis_pin` is true and no expected commitment was supplied, refuse
   with `"this build requires a pinned genesis commitment: set
   LoadOptions::expected_genesis_commitment"`. The ordering means a wrong pin is reported
   before the missing-pin message when both conditions somehow apply; the node always
   supplies a pin (`src/startup.cpp`).

The commitment covers the two genesis accounts sorted by address (zero balances included),
the chain ID, `PROTOCOL_VERSION`, the producer list in order, the slot length when present,
and the validator-set hash when present. The exact byte layouts are in parts 3 and 4 and in
`src/chain.cpp`; the file only carries the values from which the loader recomputes it.

## Loading: block 0, replay, and what is refused

After the genesis commitment checks, the loader processes `blocks`:

1. `blocks` must not be empty (`"blocks is empty (the genesis block is missing)"`).
2. `parse_block(blocks[0], with_veto, "block 0")` parses the genesis block. It must satisfy:
   `height == 0`, empty `transactions`, `timestamp == 0`,
   `previous_hash == chain.blocks()[0].previous_hash` (the genesis commitment),
   `protocol_version == chain.blocks()[0].protocol_version` (3, or 4 with a validator set),
   `chain_id == chain.blocks()[0].chain_id`, `state_root == chain.blocks()[0].state_root`,
   and `g.hash() == chain.blocks()[0].hash()`. Failures report `"block 0 is not a valid
   genesis block"`, `"block 0: genesis state root does not match the genesis balances"` or
   `"block 0: genesis hash does not match the genesis commitment"`. Because `parse_block()`
   already checked the `hash` field, this confirms both the block header and the genesis
   manifest.
3. Every block from index 1 upward is parsed first into a vector with
   `parse_block(blocks[i], with_veto, "block <i>")`.
4. The parsed blocks are then applied in order with `chain.accept_block(parsed[i])` using
   the default `max_timestamp = NO_TIMESTAMP_LIMIT`. On failure the loader reports
   `"block <i+1> (height <h>) is invalid: <res.error>"` and aborts. `accept_block()` checks
   every rule covered in parts 2–4: height increments by one, `previous_hash` equals the
   tip hash, chain ID, protocol version (a chain with a validator set accepts only protocol
   4; otherwise only protocol 3), protocol-4 metadata and parent commit certificate at
   height 2+, producer round-robin/slot schedule and block signature, strictly increasing
   timestamp, transaction shape/signature/nonce/balance/rules per state, `MAX_BLOCK_TXS`,
   and the resulting state root. There is no wall-clock bound during load because no clock
   is supplied; the timestamp rule is strictly greater than the parent.
5. After replay, `level_of(chain)` must equal the declared format level.

Consequences of replay:

- A missing middle block is refused (height/link mismatch): `"block 5 ..."` in the
  `t04_replay` test.
- A swapped pair, a repeated block, a duplicate last block or a block from a different
  chain is refused.
- Dropping the **last** block(s) yields a shorter chain that is still internally valid:
  the file has no tip commitment, so the loader accepts an earlier prefix. This is a known
  limitation recorded in `README.md` and asserted in `t04_replay`; it is not a substitute
  for the out-of-band pin when a specific tip matters.
- A genesis balance or address change, a tampered block hash, state root, previous hash,
  height, timestamp, chain ID, protocol version, transaction field, signature, txid,
  guardian/veto field or zero-balance genesis address is refused.
- A damaged/cut-short file is refused at every prefix length; an empty file, binary data,
  directory, missing path, oversized file, too many JSON nodes or too many blocks is
  refused.

Atomicity of loading: `load_chain_json_text()` parses into a local `Chain loaded` and only
does `out = std::move(loaded)` after every check succeeds; `load_chain_json()` reads the
file and delegates to the text function. Any failure leaves `out` byte-for-byte as it was.
`load_chain_json()` first checks that the path is a regular file, obtains its size, refuses
size above `max_file_bytes`, reads it in binary and verifies it read the whole size. It
holds no writer lock: a reader may open the previous complete file while a writer replaces
it.

## Saving: atomic replace, locking, and exclusive creation

`save_chain_json(chain, path, error, refuse_if_exists)` returns false and sets `*error` on
any failure; it does not throw on ordinary filesystem problems (tested in `t16`). Its
steps:

1. If `chain.blocks().empty()`, return false with
   `"the chain has no genesis; nothing to save"` before creating anything. It does not
   otherwise validate the chain or re-run acceptance rules; it serializes whatever
   `to_json(chain)` produces (a hand-built inconsistent chain can be saved and will then be
   refused on load; not separately tested).
2. Acquire the sidecar writer lock on `<path>.lock`. The lock file is opened/created and
   locked non-blocking and exclusively: `flock(fd, LOCK_EX | LOCK_NB)` on POSIX,
   `LockFileEx(... LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY ...)` on Windows.
   The lock file is permanent and is never removed or renamed, because removing it could
   let two writers lock different inodes. Lock errors include a warning that `NFS/SMB` and
   other network filesystems may not provide reliable OS file locking and recommend a local
   filesystem. When the lock is busy, ordinary saves fail immediately.
3. For exclusive creation (`refuse_if_exists = true`), retry a busy lock for up to 10
   seconds in 1 ms sleeps (the normal writer lock is non-blocking; the retry only exists so
   a losing creator can report the authoritative "exists" result). Once the lock is held,
   check `std::filesystem::exists(path)` under the same lock. If it exists, return false
   with `"the chain file already exists; refusing to overwrite it (creation is exclusive)"`.
   A filesystem error during the existence check is also returned. (A non-busy lock error
   fails immediately without the retry loop.)
4. Run `sweep_stale_temp_files(path)`: in the target's directory (or `.`), remove files
   whose name starts with `<target filename>.tmp.`, that are regular files and whose
   modification time is older than one hour. It is `noexcept` and best effort; it never
   fails the save and never touches files with another prefix. A younger temp file may
   belong to another process still writing and is left alone. The sweep is wrapped in a
   `try/catch (...)` and uses UTF-8 paths (`u8string()`) so non-ASCII names work on Windows.
5. Serialize `body = to_json(chain)`. Choose a unique temporary name
   `<path>.tmp.<pid>.<counter>` where `counter` is a process-wide atomic incremented on each
   call. Create it exclusively (`O_CREAT | O_EXCL` on POSIX, `CREATE_NEW` on Windows).
6. Write all bytes, flush to disk (`fsync` on POSIX, `FlushFileBuffers` on Windows), close,
   and read the temporary file back. If the bytes read differ from `body`, delete the
   temporary file and return `"the temporary file does not match what was written"`.
7. Test hook: if `testing::persist_stop_before_rename` is true, return false with
   `"stopped before rename (test)"` right before the rename, leaving the temporary file
   behind to simulate a crash at the worst moment.
8. Atomically replace the target: `std::filesystem::rename(tmp, path)` on POSIX, and
   `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` on Windows.
   Windows retries up to 10 times with increasing sleeps (10 ms × attempt) when the error
   is `ERROR_ACCESS_DENIED`, `ERROR_SHARING_VIOLATION` or `ERROR_LOCK_VIOLATION` (an
   antivirus or indexer may briefly hold the target open), then deletes the temp file and
   reports the last Windows error. On POSIX the parent directory is opened and `fsync`ed
   for rename durability (best effort: a failure to open or flush the directory is ignored).
9. On failure in the try body, the outer `catch (const std::exception&)` sets the error,
   removes the temporary file if its name was chosen, and returns false. A successful save
   leaves no `.tmp.` file behind. The `.lock` file remains.

The temp file is a complete file in its own right: `t07_atomic_save` loads the temp left by
the stopped-before-rename hook and gets the new chain. A failed overwrite leaves the old
target intact. Multiple concurrent ordinary writers serialize on the lock; a writer that
finds it busy must retry (`t07` retries with a 60-second budget and all 60 saves succeed).
A process killed while holding the lock releases the OS lock automatically; the lock file
stays (`t19`). Exclusive creation races resolve to exactly one winner (`t20` and the
two-process `test_node_binary` race).

### What the writer does and does not guarantee

- The file contains public data only: addresses, public keys, signatures, hashes and
  amounts. `save_chain_json()` never receives or writes a private key; `t01_save` searches
  the written file for every test private key and for the words `private`, `secret` and
  `seed` and finds none.
- The bytes are exactly `to_json(chain)`, and `to_json()` writes every block through the
  same `block_to_json()` used by block sync. The file ends with a newline; indentation is
  fixed two spaces at the top level and six spaces inside a block. A file is byte-for-byte
  stable across save → load → save (`t08_restart`).
- There is no rollback or corruption detection beyond read-back and atomic rename; the
  read-back check catches a short or mismatched write to the temp file, and the rename
  shows either the old or the new complete file. Crash durability of the directory entry
  is requested on POSIX and via `MOVEFILE_WRITE_THROUGH` on Windows; whether every
  filesystem and device honors it is a platform/storage property, not verified by this
  part.
- The lock is advisory at the file API level and only coordinates writers that go through
  `save_chain_json()`. Readers do not take it. The warning explicitly says NFS/SMB and other
  network filesystems may not provide reliable OS locking.

## Startup, pins and the node

`load_chain_at_startup(const StartupConfig&, Chain& out, std::string* error)` in
`src/startup.cpp` is the mandated load path for a program that starts and joins a chain:

1. If `cfg.trusted_genesis` is empty, refuse immediately with
   `"refusing to start: no trusted genesis commitment is configured"`.
2. If `cfg.chain_file` is empty, refuse with
   `"refusing to start: no chain file is configured"`.
3. Build `LoadOptions` with `require_genesis_pin = true` and
   `expected_genesis_commitment = cfg.trusted_genesis`; call `load_chain_json()`. On failure
   return the message `"cannot load <chain_file>: <loader_error>"`.
4. Return `StartupResult{true, {}}` on success.

`StartupConfig::trusted_genesis` is described as coming from outside the file (release
note, signed tag, operator configuration). `load_chain_json()` itself is documented as the
import path: with no pin it accepts any internally consistent chain, including one an
attacker rebuilt; `require_genesis_pin` defaults to false so library users and old tests are
unchanged. `load_chain_at_startup()` is fail-closed, and on failure `out` is untouched
because `load_chain_json()` assigns only on success (tested with an empty loaded chain and
a sentinel target).

In `tools/taznode/main.cpp`:

- **Creation:** `--init-genesis <address>:<amount>` (given twice) creates a fresh chain
  without any pin, because there is nothing to trust yet. `--producers` parses 1..64
  comma-separated 40-hex addresses (no spaces, non-zero, distinct); `--slot-seconds` checks
  4..86400; `--validators` parses exactly four 64-hex public keys, sorts them by address
  (the file's canonical order), and validates the set. The node calls
  `save_chain_json(fresh, chain_file, &err, true)` — exclusive creation — and exits 3 on a
  write failure. It prints the genesis commitment; tests read the file back rather than
  parsing stdout. A second creation on an existing path fails with exit code 3 and leaves
  the file byte-for-byte unchanged; two racing creation processes have exactly one winner.
- **Loading:** after creation handling, `--expect-genesis` is required
  (`"--expect-genesis is required: a node must be able to name its chain"`), must be
  exactly 64 hex characters (a malformed pin is a usage error, exit 2, and does not touch
  the file), and is passed as `StartupConfig::trusted_genesis` to
  `load_chain_at_startup()`. A wrong pin, a missing pin or an unreadable/invalid file makes
  the node print the error and exit 3. With no `--expect-genesis` and no creation flag, the
  node refuses; a valid chain file alone is not enough.
- **Later saves:** the node saves through `save_chain_json(chain, chain_file, ...)` without
  the exclusive flag; consensus runtime persistence uses the same callback, and the
  safety state lives in a separate file (`chain_file + ".consensus"` by default). Node
  serving, peer sync and consensus are covered in their own parts; this part records only
  the file load/create/save calls.

## Where the chain file meets the rest of the system

- **Export and explorer:** `to_json(Chain)` is both the chain file writer and the explorer
  export. The format label exists so an older explorer refuses a newer layout instead of
  mis-verifying it. The explorer's JavaScript mirror is checked against files the core
  writes (part 1).
- **Block sync and consensus:** `block_to_json()` is the single block serializer;
  `parse_block_text()` uses the file parser's `parse_block()` and is shared by sync and
  proposals. A block read from disk and a block received from a peer pass the same field
  and hash checks. `ConsensusRuntime` calls the node's `save_chain_json` callback to
  commit the chain.
- **Genesis and state:** `load_document()` reconstructs genesis from the manifest and
  then replays every block through `accept_block()`, which rebuilds state and checks every
  transaction and state root. The file never stores a separate state snapshot or history
  table.
- **Startup:** `load_chain_at_startup()` is the only sanctioned startup load; it combines
  the loader's optional pin checks with a mandatory external commitment. `load_chain_json()`
  remains available for tools that convert or inspect files, with its unauthenticated
  status documented.

## Tests

The chain-file code is covered by these files under `tests/` (and the fuzzer under
`tests/fuzz/`):

| File | What it covers |
|---|---|
| `tests/test_persist.cpp` | all numbered sections: `t01_save` (file equals `to_json`, v4 label, no private keys or `private`/`secret`/`seed`, no temp leftovers, empty chain refused); `t02_load` (full feature chain round trip, zero balances, amounts above 2^53, missing file leaves target untouched); `t03_strict_json` (compact/reformatted JSON accepted, ~45 malformed cases including trailing data/commas/comments/BOM/NUL/quotes/escapes/control/non-ASCII/duplicate key/number-as-string/canonical-number/uppercase/hex-length/timestamp `-0`, nesting bombs, `max_file_bytes`, `max_nodes`); `t04_replay` (missing/swapped/repeated/foreign blocks, last block dropped gives valid shorter chain, genesis balance/address changes); `t05_integrity` (tampered hashes, signatures, pubkeys, txids, amounts, fees, nonces, state roots, previous hashes, heights, timestamps, chain IDs, protocol versions, kinds, guardian/veto/new_owner fields, zero-balance genesis address); `t06_incomplete` (every prefix cut refused, final newline optional, missing/dir/empty/binary/half files, size limit); `t07_atomic_save` (overwrite, stop-before-rename leaves old file + valid temp, damaged target repaired, impossible targets no throw/no leftovers, concurrent writers); `t08_restart` (saved mid-hold/mid-recovery states continue identically after reload, save-load-save byte stable); `t09_versions` (unknown labels, label/level mismatch in both directions, v3 alias, Core v6 guardian refusal with explanation, v6 plain/safety load, mixed layouts, veto smuggling, changed params, old layout refusal); `t10_random_damage` (7,500 deterministic mutations across plain/safety/guardian chains: accepted only when the chain is identical, otherwise refused); `t11_repository_demo_files` (explorer demo files load and re-export byte-for-byte); `t13_non_ascii_path`; `t14_require_genesis_pin`; `t15_version_consistency`; `t16_save_never_throws`; `t17_cleanup_on_failure_utf8`; `t18_stale_cleanup_unicode`; `t19_writer_lock_process_and_crash` (child holds lock, reader succeeds, second writer fails quickly with the NFS/SMB warning, forced kill releases the lock, lock file persists); `t20_exclusive_create_race` (two threads, exactly one creator wins, exact refusal message, later overwrite works) |
| `tests/test_startup.cpp` | `s01` right pin loads; `s02` wrong pin refused and nothing loaded; `s03` missing pin fails closed before the file; `s04` a self-consistent forged chain is refused by the pin; `s05` old plain files and producer chains load with their pin |
| `tests/test_security82.cpp` | genesis commitment and zero-balance address binding, file tampering refused, restart in the middle of a recovery, and deterministic file/transaction fuzzing (6,000 file cases in normal builds, 1,200 under sanitizers) checking accepted chains conserve supply and re-export consistently |
| `tests/test_node_binary.cpp` | real `taznode` process: create without pin, second create refused (exit 3) leaves file unchanged, two-process creation race, right pin starts, wrong pin exit 3, malformed pin exit 2, missing pin with a valid file refused, sign-only mode leaves the chain file byte-for-byte unchanged |
| `tests/test_producer.cpp` | producer chain export/load round trip, `genesis_producers` and v5 label, v8 files unchanged, restart preserves producer list and order, tampered producer list refused |
| `tests/test_producer_slots.cpp` | `genesis_slot_seconds` save/load, removed/changed/invalid values refused, omitted slot loads, slot key without producers refused |
| `tests/test_chain_genesis_validators.cpp` | `genesis_validators` save/load, protocol-3 files have no key, tampering/swapping/removing/reordering/duplicates refused, adding a set to a protocol-3 file refused, pin works on a protocol-4 file, loaded protocol-4 chain keeps enforcing |
| `tests/test_chain_finality.cpp`, `tests/test_chain_p4_simulation.cpp` | protocol-4 chains save and load, finality and certificate checks survive restart |
| `tests/test_node_init_producers.cpp`, `tests/test_node_init_validators.cpp` | CLI creation with producers/slots/validators and resulting file/later load |
| `tests/test_export.cpp` | block/tx JSON shape and round trip, malformed/truncated refusal |
| `tests/test_api_post_tx.cpp` | `parse_transaction_text()` empty/oversize refusal, txid/signature-preserving parse, asset fields |
| `tests/test_hardening91.cpp` | worst-case legal block parses through `parse_block_text()`, size limits |
| `tests/fuzz/fuzz_load_chain.cpp` | any chain the loader accepts replays without crashing, preserves supply (`circulating + held + burned == genesis total`) and re-exports/reloads to the same state root |

The exact constants, field names, error strings, limits and message ordering above are
taken from `include/taz/persist.hpp`, `include/taz/startup.hpp`, `include/taz/export.hpp`,
`include/taz/types.hpp`, `src/persist.cpp`, `src/startup.cpp`,
`src/export.cpp`, `src/chain.cpp` and `tools/taznode/main.cpp` at this commit. Anything not
exercised by the named tests is marked not verified rather than assumed.

## What this part does not cover

- Transaction fields, kind-specific rules, signing bytes and signature/txid internals:
  part 2.
- State accounts, holds, guardians, recovery, assets and the state-root byte layout: part 3.
- Block shape, block hashing, timestamps, producer schedule and protocol-4 certificate
  rules: part 4; consensus votes/certificates/finality: their own parts.
- Explorer export details and the JavaScript mirror: the explorer part.
- Node serving, peer sync, mempool, HTTP API, RPC, TLS and the node's general CLI: their
  own parts.
- The consensus safety record file (`chain_file + ".consensus"`) is a separate file with
  its own format, not the chain file described here.

Observations from the code read for this part, recorded without guessing intent:

- A file with trailing blocks removed is accepted as a shorter valid chain (the loader has
  no tip commitment); `README.md` records this limitation and `t04_replay` asserts it.
- The top-level `protocol_version` is always `PROTOCOL_VERSION` (3) even for a protocol-4
  chain; protocol-4 blocks say `"4"` in their own field and carry the three consensus
  metadata keys. The loader requires the top-level value to equal `PROTOCOL_VERSION` and
  lets replay decide whether the blocks are protocol 3 or 4.
- The format label is not tied to the block protocol version: a protocol-4 chain with
  only plain transfers and no producers is labelled `v1`; `v5` means producer fields are
  present, not that the chain uses protocol 4.
- The unsupported-format error text lists `v1, v2, v4 and v5` although `v3` is accepted as
  the v4 alias. The stale comment in `parse_block_text()` still says `MAX_BLOCK_TXS = 10000`
  while the enforced constant is 7000 (also noted in part 4).
- The loader's block-0 check compares the fields listed above and the rebuilt block hash;
  the producer trio is parsed all-or-none and is not part of `Block::hash()`, and is not
  separately compared to a producer expected at height 0. Whether a genesis block carrying
  a nonzero producer trio (requiring a `v5` label) is accepted is not exercised by the
  tests read for this part.
- `save_chain_json()` refuses only an empty block list and otherwise serializes the object
  it is given without re-validating it; the loader is the place where consistency is
  checked.
