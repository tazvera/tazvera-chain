# Tazvera Chain — architecture, part 2 of 100: the transaction

This is the second of 100 short documents that describe the whole system: what each part does,
what it may depend on, and where it lives. It describes what the code does today, not a plan.
Part 1 is the map; this part is the room called "transaction".

A transaction is a signed record in `include/taz/tx.hpp`, encoded for signing by
`src/tx.cpp`, checked for shape by `validate_tx_shape()` in `src/tx.cpp`, and applied to the
state by `State::apply()` in `src/state.cpp`. Anything that reaches a block or the mempool goes
through both checks.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/tx.hpp` | `TxKind` (0..8), `AssetKind` (1..4), `Transaction`, `signable_bytes()`, `txid()`, `validate_tx_shape()`, `asset_id()` |
| `src/tx.cpp` | the signing-byte layouts, `txid()`, every shape rule and its rejection string, `asset_id()` |
| `src/state.cpp` | `State::apply()`: common checks, per-kind state rules and their rejection strings |
| `include/taz/types.hpp` | the constants below and the byte-array types |
| `tests/test_*.cpp` | the tests listed under "Tests" at the end |

Types and constants used by transactions (`include/taz/types.hpp`, `include/taz/crypto.hpp`):

| Name | Value / meaning |
|---|---|
| `Amount` | `std::uint64_t` |
| `Address` | 20 bytes; `address_from_pubkey` is the first 20 bytes of `SHA-256(pubkey)` |
| `Hash32` | 32 bytes |
| `PubKey` | 32 bytes |
| `Signature` | 64 bytes |
| `PROTOCOL_VERSION` | `3` |
| `CHAIN_ID` | `"tazvera-local-prototype-v1"` |
| `FEE_TRANSFER_V1` | `1000` (the only accepted fee for every kind) |
| `MAX_BLOCK_TXS` | `7000` (block-level limit, not a transaction field) |
| `LIMIT_WINDOW_BLOCKS` | `1000` |
| `MAX_HOLD_BLOCKS` | `100000` |
| `SAFETY_DELAY_BLOCKS` | `500` |
| `MAX_GUARDIANS` | `5` |
| `RECOVERY_DELAY_BLOCKS` | `300` |
| `VETO_POSTPONE_BLOCKS` | `300` |
| `VOTE_EXPIRY_BLOCKS` | `1000` |

All integers in `signable_bytes()` are big-endian. `put_u32` writes 4 bytes,
`put_u64` writes 8 bytes, and `put_string` writes a 4-byte length followed by the raw bytes.

## Every field

The default `Transaction` has `protocol_version = PROTOCOL_VERSION`, `chain_id = CHAIN_ID`,
`fee = FEE_TRANSFER_V1`, `kind = Transfer`, and every other field empty or zero.

There is no privileged form-filler: a transaction is assembled by the signer and submitted by
anyone who has it. The signer's public key is in `pubkey`, and a valid transaction must satisfy
`address_from_pubkey(pubkey) == from`; the signature must verify with that `pubkey` over
`signable_bytes()`. The table below says which side may carry a value per kind. "Zero" for an
`Address` means the 20-byte all-zero address, for a `Hash32` the 32-byte all-zero hash.

| Field | Type | Who sets it / required value | When it must be zero |
|---|---|---|---|
| `protocol_version` | `uint32` | signer; must equal `PROTOCOL_VERSION` (3) | never (a wrong value is `unsupported protocol version`) |
| `chain_id` | `string` | signer; must equal `CHAIN_ID` | never (a wrong value is `wrong chain ID`) |
| `kind` | `uint8` / `TxKind` | signer; one of 0..8 | kind 0 is `Transfer`; unknown values give `unknown transaction kind` |
| `from` | `Address` (20) | signer's address; must equal `address_from_pubkey(pubkey)` | not required zero for any kind |
| `to` | `Address` (20) | `Transfer`: receiver, must differ from `from`; `RecoveryVote`: account to recover, non-zero and differs from `from`; `RecoveryCancel`: zero for the account's own recovery, otherwise the protected account (must differ from `from`); `AcceptVeto`: the account that offered the veto key, non-zero and differs from `from`; `TransferAsset`: new owner, non-zero and differs from `owner` | `SetSafety`, `CancelHeld`, `SetGuardians`, `RegisterAsset` |
| `amount` | `Amount` (uint64) | `Transfer`: must be greater than zero and `amount + fee` must not overflow | every kind except `Transfer` (`SetSafety`, `CancelHeld`, `SetGuardians`, `RecoveryVote`, `RecoveryCancel`, `AcceptVeto`, `RegisterAsset`, `TransferAsset`) |
| `fee` | `Amount` (uint64) | signer; must equal `FEE_TRANSFER_V1` (1000) for every kind; paid by `from` and burned | never zero in a valid transaction (the only accepted value is 1000) |
| `nonce` | `uint64` | signer; must equal the sender account's current nonce; incremented by one on success; for `RegisterAsset` it is also the nonce in `asset_id` | zero is valid for an account's first transaction |
| `expiry_height` | `uint64` | signer; included in all kinds | zero means no expiry; if non-zero and the inclusion height is greater than it, `transaction expired` |
| `pubkey` | `PubKey` (32) | signer's Ed25519 public key; its address must equal `from`; the signature is checked with it | not required zero (zero will not match a normal `from` and will not verify) |
| `signature` | `Signature` (64) | signer; Ed25519 signature over `signable_bytes()` with the private key of `pubkey`; not part of the signed bytes, but part of `txid()` | not required zero, but an all-zero signature does not verify |
| `daily_limit` | `Amount` (uint64) | `SetSafety` only; 0 means unlimited | every kind except `SetSafety` (`no_safety_fields`) |
| `hold_threshold` | `Amount` (uint64) | `SetSafety` only; 0 means never hold | every kind except `SetSafety` |
| `hold_blocks` | `uint64` | `SetSafety` only; must be 0 when `hold_threshold == 0`; when `hold_threshold != 0`, must be 1..`MAX_HOLD_BLOCKS` | every kind except `SetSafety`; also zero in `SetSafety` when `hold_threshold == 0` |
| `ref` | `Hash32` (32) | `CancelHeld`: txid of a held transfer; `TransferAsset`: `asset_id`, must be non-zero | every kind except `CancelHeld` and `TransferAsset`; `TransferAsset` rejects zero explicitly; `CancelHeld` shape allows zero but the state lookup then rejects it |
| `new_owner` | `Address` (20) | `RecoveryVote` only: new address, non-zero and different from `to` | zero for every kind except `RecoveryVote` |
| `guardians` | `vector<Address>` | `SetGuardians` only: at most 5 addresses, all non-zero, none equal to `from`, strictly ascending and unique | empty for every kind except `SetGuardians` |
| `guardian_threshold` | `uint64` | `SetGuardians` only: 0 if `guardians` is empty, otherwise 1..`guardians.size()` | zero for every kind except `SetGuardians` (via `no_guardians`); also zero when `guardians` is empty |
| `veto` | `Address` (20) | `SetGuardians` only: optional veto key; zero means none; non-zero requires at least one guardian, must differ from `from`, and must not be one of the guardians | zero for every kind except `SetGuardians`; allowed zero in `SetGuardians` |
| `owner` | `Address` (20) | `RegisterAsset` and `TransferAsset` only: must be the signer, i.e. equal to `from`; `RegisterAsset` also requires non-zero | zero for every kind except `RegisterAsset` and `TransferAsset` |
| `asset_kind` | `uint8` | `RegisterAsset` only: `AssetKind` value 1..4 (`Land=1`, `Vehicle=2`, `Invoice=3`, `Other=4`) | zero for every kind except `RegisterAsset` (including `TransferAsset`) |
| `doc_hash` | `Hash32` (32) | `RegisterAsset` only: SHA-256 of the off-chain document; must be non-zero | zero for every kind except `RegisterAsset` (including `TransferAsset`) |

The `no_safety_fields`, `no_ref`, `no_new_owner` and `no_guardians` checks in
`validate_tx_shape()` are how the "must be zero" column is enforced:

- `no_safety_fields`: `daily_limit == 0 && hold_threshold == 0 && hold_blocks == 0`
- `no_ref`: `ref == Hash32{}`
- `no_new_owner`: `new_owner == Address{}`
- `no_guardians`: `guardians.empty() && guardian_threshold == 0 && veto == Address{}`

Two global asset-field checks run before the per-kind switch:

- If `kind` is neither `RegisterAsset` nor `TransferAsset` and any of `owner`, `asset_kind`,
  `doc_hash` is non-zero: `the owner, asset_kind and doc_hash fields belong to asset registration only`
- If `kind == TransferAsset` and either `asset_kind` or `doc_hash` is non-zero:
  `asset_kind and doc_hash belong to asset registration only`

## Signing bytes

`Transaction::signable_bytes()` in `src/tx.cpp` builds the bytes that Ed25519 signs. There are
two layouts.

### Transfer (kind 0): domain V1

    "TAZVERA-TX-SIGNATURE-V1"      raw bytes, no length prefix
    u32  protocol_version
    string chain_id                u32 length + raw bytes
    raw  from                      20 bytes
    raw  to                        20 bytes
    u64  amount
    u64  fee
    u64  nonce
    u64  expiry_height
    raw  pubkey                    32 bytes

This layout has no `kind` byte and no safety, guardian or asset fields. It is deliberately
unchanged from v1 so that chains containing only plain transfers keep verifying everywhere.

### All other kinds (1..8): domain V2

    "TAZVERA-TX-SIGNATURE-V2"      raw bytes, no length prefix
    u32  protocol_version
    string chain_id                u32 length + raw bytes
    u8   kind
    raw  from                      20 bytes
    u64  fee
    u64  nonce
    u64  expiry_height
    raw  pubkey                    32 bytes

Then, depending on `kind`:

| Kind | Bytes appended after the common V2 prefix |
|---|---|
| `SetSafety` (1) | `u64 daily_limit`, `u64 hold_threshold`, `u64 hold_blocks` |
| `CancelHeld` (2) | `raw ref` (32 bytes) |
| `SetGuardians` (3) | `u64 guardians.size()`, each guardian as `raw` 20 bytes, `u64 guardian_threshold`, `raw veto` (20 bytes) |
| `RecoveryVote` (4) | `raw to` (20), `raw new_owner` (20) |
| `RecoveryCancel` (5) | `raw to` (20) — which account is being protected; zero for an owner cancel |
| `AcceptVeto` (8) | `raw to` (20) |
| `RegisterAsset` (6) | `raw owner` (20), `u8 asset_kind`, `raw doc_hash` (32) |
| `TransferAsset` (7) | `raw ref` (32), `raw to` (20), `raw owner` (20) |

Why the bytes look like this:

- `Transfer` keeps the V1 encoding and domain string so existing plain-transfer signatures
  remain valid.
- Every other kind uses the V2 domain and includes `kind`, so a signature for one kind cannot
  be replayed as another kind. This is stated in the comment in `src/tx.cpp`: "a signature can
  never be replayed across kinds".
- Every used field is signed. Fields that a kind does not use must be zero, so two different
  byte strings cannot describe the same transaction.
- `signature` is not in `signable_bytes()` (it is the result of signing), but it is appended for
  `txid()`.

### `txid()`

    txid = SHA-256(signable_bytes() || signature)

The 64-byte signature is concatenated after the signed bytes; changing either the signed fields
or the signature changes the txid. `txid()` is used for held transfers, block transaction ids,
the mempool and the API.

### `asset_id()`

For `RegisterAsset`, the asset identifier is:

    asset_id = SHA-256("TAZVERA-ASSET-V1" || chain_id || owner || u64be(nonce))

- `"TAZVERA-ASSET-V1"` is 16 bytes (`static_assert` in `src/tx.cpp`), hashed as raw bytes with no
  length prefix.
- `chain_id` is hashed as its raw bytes, with no length prefix.
- `owner` is the 20 raw address bytes.
- `nonce` is the transaction nonce, 8 bytes big-endian.
- all 32 bytes of the SHA-256 digest are the `Hash32` asset_id.

`tests/test_asset_registry.cpp` pins two digests computed with Python's `hashlib`, checks that
`chain_id`, `owner` and the 64-bit nonce all change the id, and checks the 16-byte domain length.

## Common checks in `State::apply()`

`validate_tx_shape()` runs first. If it returns an error, `State::apply()` fails with that exact
string and changes nothing. After shape the common checks run in this order; each failure also
changes nothing:

1. `expiry_height != 0 && height > expiry_height` -> `transaction expired`
2. Ed25519 verification of `signature` over `signable_bytes()` with `pubkey` fails ->
   `invalid Ed25519 signature`
3. `from` is in the retired set -> `this address was retired by a recovery`
4. `kind` is `Transfer` or `TransferAsset` and `to` is retired ->
   `receiver address was retired by a recovery`
5. `kind == RecoveryVote` and `new_owner` is retired ->
   `new address was retired by a recovery`
6. `tx.nonce != sender.nonce` -> `bad nonce`
7. `sender.nonce == UINT64_MAX` -> `nonce overflow`
8. `tx.fee > UINT64_MAX - burned_` -> `burn total overflow`
9. `sender.balance < tx.fee` -> `insufficient balance`

Then the switch on `kind` runs. All checks for a kind come before its first write, so a rejected
transaction leaves the state unchanged. A successful transaction always increments the sender's
nonce by one and burns its fee (`burned_ += tx.fee`). A block that contains a rejected
transaction is rejected as a whole, and `Chain::execute()` prefixes the error with
`tx <index>: `.

## The kinds, 0 to 8

### kind 0 — Transfer

Fields used: `to`, `amount`; all safety, guardian, `ref`, `new_owner`, `owner`, `asset_kind` and
`doc_hash` fields must be zero. `from != to`.

Shape checks, in order (`src/tx.cpp`):

- `amount == 0` -> `amount must be greater than zero`
- `from == to` -> `self-transfer is not supported in this prototype`
- `amount > UINT64_MAX - fee` -> `amount plus fee overflow`
- any safety field, `ref`, `new_owner` or guardian field non-zero ->
  `unused fields must be zero in a transfer`

State checks (`src/state.cpp`):

- `sender.balance < amount + fee` -> `insufficient balance`
- if the sender has a daily limit: spent in the current window (window index
  `height / LIMIT_WINDOW_BLOCKS`) is `sender.window_spent` when the stored index matches;
  if `spent > daily_limit` or `amount > daily_limit - spent` -> `daily limit exceeded`
- if `hold_threshold != 0 && amount >= hold_threshold`: the transfer is held, its id is
  `tx.txid()`, and if that id is already in `held_` -> `duplicate held transfer`
- otherwise (not held): if `amount > UINT64_MAX - receiver.balance` ->
  `receiver balance overflow`

Effect: subtract `amount + fee` from the sender; if a limit is active update the window index
and add `amount` to `window_spent`; if held, insert `HeldTransfer{from, to, amount,
height + hold_blocks}` keyed by txid; otherwise credit `to`. The result records `held`.

Note: `validate_tx_shape()` does not require `to` to be non-zero for `Transfer`; the explicit
shape rule is only `from != to`. No other check in `State::apply()` rejects a zero `to`.

### kind 1 — SetSafety

Fields used: `daily_limit`, `hold_threshold`, `hold_blocks`. `amount`, `to`, `ref`, `new_owner`
and guardian fields must be zero.

Shape checks:

- not `only_safety` (`amount == 0`, `to` zero, `ref` zero, `new_owner` zero, no guardian fields)
  -> `unused fields must be zero in a safety setting`
- `hold_threshold == 0 && hold_blocks != 0` ->
  `hold_blocks must be zero when nothing is held`
- `hold_threshold != 0 && (hold_blocks == 0 || hold_blocks > MAX_HOLD_BLOCKS)` ->
  `hold_blocks out of range`

State rules (no additional rejection strings):

- `SafetyConfig wanted{daily_limit, hold_threshold, hold_blocks}`.
- If `is_loosening(current, wanted)` is true, the new rules are stored in `pending` and take
  effect at `height + SAFETY_DELAY_BLOCKS` (500). Loosening means: the old daily limit was
  non-zero and the new limit is zero or larger; or the old hold threshold was non-zero and the
  new threshold is zero or larger; or both old and new thresholds are non-zero and the new hold
  time is shorter. A first-time setup (old rules all zero) is not a loosening.
- Otherwise (tightening, unchanged, or first-time) the new rules take effect immediately and
  cancel any pending loosening; if the new `daily_limit == 0`, window index and spent are reset
  to zero.

### kind 2 — CancelHeld

Fields used: `ref`. `amount`, `to`, and safety, `new_owner`, guardian fields must be zero.

Shape check:

- any of those unused fields non-zero -> `unused fields must be zero in a cancel`
- the shape does not require `ref` to be non-zero; the state lookup rejects an unknown one.

State checks:

- `ref` is not in `held_`, or the held transfer's `from` is not `tx.from` ->
  `no such held transfer for this account`
- `sender.balance - fee > UINT64_MAX - held.amount` -> `balance overflow on refund`

Effect: deduct the fee, return the held amount to the sender's balance, increment the nonce,
and erase the held record. The fee is still burned.

### kind 3 — SetGuardians

Fields used: `guardians`, `guardian_threshold`, `veto`. `amount`, `to`, `ref`, safety fields and
`new_owner` must be zero.

Shape checks, in order:

- any unused field non-zero -> `unused fields must be zero in a guardian setting`
- `guardians.size() > MAX_GUARDIANS` (5) -> `too many guardians`
- if `guardians` is empty:
  - `guardian_threshold != 0` -> `threshold must be zero without guardians`
  - `veto != Address{}` -> `a veto key needs guardians`
  - empty list with threshold 0 and zero veto is valid
- for a non-empty list:
  - `guardian_threshold == 0 || guardian_threshold > guardians.size()` ->
    `threshold must be between 1 and the number of guardians`
  - for each guardian index `i`:
    - `guardians[i] == Address{}` -> `guardian address is empty`
    - `guardians[i] == from` -> `an account cannot be its own guardian`
    - `i > 0 && !(guardians[i - 1] < guardians[i])` ->
      `guardians must be sorted and unique`
  - `veto == from` -> `the veto key cannot be the account itself`
  - any guardian equals `veto` -> `the veto key cannot also be a guardian`

State checks and effects:

- if the sender's account has an active recovery -> `cancel the pending recovery first`
- first-time setup (current guardian config is default) takes effect immediately; otherwise a
  change is stored as `pending_guardians` with ready height `height + SAFETY_DELAY_BLOCKS`
  (500). Re-sending the current config (with a pending veto offer counted as the current veto
  for the comparison) cancels a waiting change.
- Installing a configuration (`install_guardians`): a non-zero veto that differs from the
  account's current active veto is stored as `veto_offer` and the active veto stays zero until
  the offered key sends `AcceptVeto`; then the new guardian list is installed.

### kind 4 — RecoveryVote

Fields used: `to` (account to recover), `new_owner` (new address). `amount`, safety fields,
`ref`, and guardian fields must be zero.

Shape checks, in order:

- any unused field non-zero -> `unused fields must be zero in a recovery vote`
- `to` is zero -> `a recovery vote must name the account to recover`
- `to == from` -> `an account cannot vote on its own recovery`
- `new_owner` is zero -> `a recovery vote must name the new address`
- `new_owner == to` -> `the new address must differ from the old one`

State checks, in order:

- target account (`to`) does not exist, or its guardian config is default ->
  `this account has no guardians`
- sender (`from`) is not in the target's guardian list (binary search on the sorted list) ->
  `sender is not a guardian of this account`
- target already has an active recovery -> `a recovery is already waiting`

Effect: deduct fee, increment sender nonce, record the sender's vote
`Vote{new_owner, height}` in the target's `votes` map (a guardian voting again replaces his
previous vote). Count votes whose target equals `new_owner`; if the count reaches
`guardian_threshold`, schedule `PendingRecovery{true, new_owner, height +
RECOVERY_DELAY_BLOCKS}` and clear the votes. The common check earlier rejects a retired
`new_owner` with `new address was retired by a recovery`. In `State::begin_block()`, a vote is
dropped when `height - vote.height > VOTE_EXPIRY_BLOCKS` (1000), so a vote cast in block V
counts through block V + 1000 and is gone at V + 1001.

### kind 5 — RecoveryCancel

Fields used: `to` only. `amount`, `ref`, `new_owner`, safety fields and guardian fields must be
zero. `to == Address{}` means the account cancels its own recovery; a non-zero `to` means the
veto key of that named account cancels it.

Shape checks, in order:

- any unused field non-zero -> `unused fields must be zero in a recovery cancel`
- `to == from` -> `leave the account empty to cancel your own recovery`

State rules:

- If `to == Address{}` (owner self-cancel):
  - account has an active veto key (`guardians.veto != Address{}`) ->
    `this account has a veto key: only the veto key may cancel`
  - neither an active recovery nor any votes -> `no recovery to cancel`
  - effect: deduct fee, increment nonce, clear `recovery` and `votes`.
- If `to != Address{}` (veto key cancels the named account):
  - target account does not exist -> `no such account`
  - target's active veto key is not `tx.from` -> `sender is not the veto key of this account`
  - target has neither an active recovery nor any votes -> `no recovery to cancel`
  - if target has an active recovery:
    - `recovery.veto_postponed` is already true ->
      `veto already postponed this recovery`
    - `max(recovery.ready_height, height) > UINT64_MAX - VETO_POSTPONE_BLOCKS` ->
      `veto postpone overflow`
    - effect: set `ready_height = base + VETO_POSTPONE_BLOCKS` (300) and
      `veto_postponed = true`; the recovery stays active.
  - if no recovery is active but votes exist: clear the target's votes.
  - the veto key pays the fee from its own balance and its nonce increments.

### kind 6 — RegisterAsset

Fields used: `owner`, `asset_kind`, `doc_hash`. `amount`, `to`, `ref`, safety fields,
`new_owner` and guardian fields must be zero.

Shape checks, in order:

- any unused field non-zero -> `unused fields must be zero in an asset registration`
- `owner == Address{}` -> `an asset needs an owner`
- `owner != from` -> `an asset can only be registered by its owner, in the owner's own name`
- `asset_kind < 1 || asset_kind > 4` ->
  `asset_kind must be 1 (land), 2 (vehicle), 3 (invoice) or 4 (other)`
- `doc_hash == Hash32{}` -> `doc_hash must not be zero`

State checks and effect:

- compute `id = asset_id(tx.chain_id, tx.owner, tx.nonce)`; if `assets_` already contains `id`
  -> `asset already registered` (a defence-in-depth check; the nonce rule already prevents reuse)
- deduct fee, increment nonce, store `AssetRecord{owner, asset_kind, doc_hash, height}` under
  `id`. The fee is burned.

`AssetKind` values in `include/taz/tx.hpp`: `Land = 1`, `Vehicle = 2`, `Invoice = 3`,
`Other = 4`.

### kind 7 — TransferAsset

Fields used: `ref` (asset_id), `to` (new owner), `owner` (current owner; must equal `from`).
`amount`, safety fields, `new_owner` and guardian fields must be zero; `asset_kind` and
`doc_hash` must be zero.

Shape checks, in order:

- any unused field non-zero -> `unused fields must be zero in an asset transfer`
- `ref == Hash32{}` -> `an asset transfer must name the asset`
- `owner != from` -> `only the owner may transfer this asset`
- `to == Address{}` -> `an asset transfer must name the new owner`
- `to == owner` -> `the new owner must differ from the current owner`

The two global asset-field checks also reject a non-zero `asset_kind` or `doc_hash` with
`asset_kind and doc_hash belong to asset registration only`.

State checks, in order:

- `ref` is not in `assets_` -> `asset was not found`
- the registered asset's owner is not `tx.owner` -> `only the owner may transfer this asset`
- the sender has an active recovery -> `asset transfer is blocked while a recovery is pending`
- the common check earlier rejects a retired `to` with
  `receiver address was retired by a recovery`

Effect: deduct fee, increment nonce, set the asset record's `owner = tx.to`. Only the owner
changes; `asset_id`, `asset_kind`, `doc_hash` and `created_at` stay as they were. The fee is
burned. A second transfer by the old owner no longer finds him as owner, so no double sale.

### kind 8 — AcceptVeto

Fields used: `to` (the account that named this key as veto). `amount`, `ref`, `new_owner`,
safety fields and guardian fields must be zero.

Shape checks, in order:

- any unused field non-zero -> `unused fields must be zero in a veto acceptance`
- `to == Address{} || to == from` -> `a veto acceptance must name the other account`

State checks, in order:

- target account does not exist, or its `veto_offer` is not `tx.from` ->
  `this account has not offered you its veto key`
- target has an active recovery -> `a veto key cannot be accepted while a recovery is waiting`

Effect: deduct fee from the accepting key, increment its nonce, set the target account's
`guardians.veto = tx.from`, and clear `veto_offer`. Before this transaction the offered key has
no power.

## Tests

The transaction rules are covered by these test files (all under `tests/`):

| File | What it covers |
|---|---|
| `test_core.cpp` | plain transfer signing, tampering, wrong fee, self-transfer, zero amount, sender key mismatch, wrong key, bad nonce, amount+fee overflow, wrong protocol version; expiry (equal height allowed, later height rejected); receiver/genesis overflow; block hash and txid changes when signature changes |
| `test_safety.cpp` | shape rules for `SetSafety` and `CancelHeld`, unknown kind, daily limit windows, held transfer release, cancel rules, loosening delay, atomic block rejection, random mixed run |
| `test_recovery.cpp` | shape rules for `SetGuardians`, `RecoveryVote`, `RecoveryCancel` and veto fields; guardian thresholds; delayed guardian changes; signatures covering fields; recovery order; veto rules; `AcceptVeto` and its edges |
| `test_security82.cpp` | veto postpones only once, veto acceptance, vote expiry, pending veto dropped when recovery is agreed, restored state, deterministic transaction fuzzing |
| `test_asset_registry.cpp` | pinned `asset_id` values, registration state and fee, duplicate id refusal, wrong signature, owner mismatch, fee rule, registry in state root, `asset_kind` 1..4, unused fields zero, zero `doc_hash`, save/load round trip |
| `test_asset_transfer.cpp` | owner transfer, stranger refusal, wrong signature, unknown asset, no double sale in one block, blocked during pending recovery, retired addresses, only owner changes, shape rules, save/load, exact error strings |
| `test_recovery_assets.cpp` | recovery moves all of the old address's assets together with the balance; nothing else changes |
| `test_mempool.cpp` | mempool accepts/rejects transactions using the same `State::apply()` rules; duplicate, nonce, balance, expiry, daily limit, guardian and recovery errors |
| `tests/fuzz/fuzz_tx.cpp` | arbitrary field combinations never crash `validate_tx_shape()`, `signable_bytes()` or `txid()`; signable bytes are never empty |

Exact rejection strings are asserted by tests in a few places:

- `test_asset_registry.cpp` asserts `doc_hash must not be zero`
- `test_asset_transfer.cpp` asserts `only the owner may transfer this asset`,
  `invalid Ed25519 signature`, `asset was not found`,
  `asset transfer is blocked while a recovery is pending`,
  `this address was retired by a recovery`,
  `receiver address was retired by a recovery`, and
  `an asset transfer must name the asset`

Other tests check that a transaction is accepted or refused rather than asserting the exact
sentence; the complete strings above are copied from `src/tx.cpp` and `src/state.cpp`.

## What this part does not cover

- Block layout, hashing, transaction order inside a block and the block size limit: part 4.
- State accounts, nonces, balances, holds, guardians, recovery scheduling and the state root:
  part 3.
- JSON formatting and parsing of transactions (`transaction_to_json`, `POST /tx`): the API and
  persistence parts.
- Mempool policies and relay: the node and network parts.

No rule above is a guess: each field and message is taken from `include/taz/tx.hpp`,
`src/tx.cpp` and `src/state.cpp` at this commit. Anything not exercised by the files named here
is not verified by this part.
