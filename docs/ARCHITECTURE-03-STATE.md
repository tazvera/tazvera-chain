# Tazvera Chain — architecture, part 3 of 100: the state

This is the third of 100 short documents that describe the whole system: what each part does,
what it may depend on, and where it lives. It describes what the code does today, not a plan.
Part 1 is the map; part 2 is the transaction; this part is the room called "state".

The state is the set of facts a node keeps after executing a block: who holds how much money,
which nonces have been used, which safety rules and guardians an account chose, which transfers
are waiting in hold, which recoveries are pending, which addresses were retired, and which
assets are registered. It lives in `include/taz/state.hpp` and `src/state.cpp`. Transactions
enter through `State::apply()`; holds, delayed changes and recoveries mature through
`State::begin_block()`; `State::state_root()` turns the whole thing into one SHA-256 hash that
a block commits to.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/state.hpp` | `SafetyConfig`, `PendingSafety`, `GuardianConfig`, `PendingGuardians`, `PendingRecovery`, `Vote`, `Account`, `AssetRecord`, `HeldTransfer`, `HeldEvent`, `RecoveryEvent`, `BlockEvents`, `ApplyResult`, and the `State` class |
| `src/state.cpp` | every `State` method: canonical accounts, `begin_block()`, `apply()`, `state_root()` |
| `include/taz/tx.hpp`, `src/tx.cpp` | `Transaction`, `TxKind` 0..8, `asset_id()`; part 2 describes the transaction rules |
| `include/taz/types.hpp` | the constants and byte-array types below |
| `include/taz/crypto.hpp` | `sha256()` and the Ed25519 verification used by `apply()` |
| `src/chain.cpp` | the caller: copies a `State` per candidate block, calls `begin_block()` then `apply()` per transaction, and compares the resulting root with the block's claimed root |
| `tests/test_*.cpp` | the tests listed under "Tests" at the end |

Constants from `include/taz/types.hpp` used by the state code:

| Name | Value | Used for |
|---|---|---|
| `Amount` | `std::uint64_t` | balances, fees, limits, amounts |
| `Address` | 20 bytes | account keys, map keys, holders, guardians, targets |
| `Hash32` | 32 bytes | txids of held transfers, asset ids, document hashes |
| `FEE_TRANSFER_V1` | `1000` | the fee burned by every successful transaction |
| `LIMIT_WINDOW_BLOCKS` | `1000` | length of the daily-limit window (`height / 1000`) |
| `MAX_HOLD_BLOCKS` | `100000` | longest allowed hold (checked in the transaction shape) |
| `SAFETY_DELAY_BLOCKS` | `500` | delay for loosening safety rules and for changing guardians |
| `MAX_GUARDIANS` | `5` | largest guardian list (checked in the transaction shape) |
| `RECOVERY_DELAY_BLOCKS` | `300` | delay between an agreed recovery and the move |
| `VETO_POSTPONE_BLOCKS` | `300` | how long the veto key may postpone an agreed recovery, once |
| `VOTE_EXPIRY_BLOCKS` | `1000` | a guardian vote counts through block `V + 1000` |

A note on units: all `std::uint64_t` values written into the state root are big-endian;
`u8` is one byte; addresses and hashes are raw bytes with no prefix.

## What the state stores

`State` has four maps/sets and one counter (`include/taz/state.hpp`, private members):

| Member | Type | Meaning |
|---|---|---|
| `accounts_` | `std::map<Address, Account>` | every stored account, sorted by address |
| `held_` | `std::map<Hash32, HeldTransfer>` | held transfers keyed by the transfer's txid, sorted by txid |
| `assets_` | `std::map<Hash32, AssetRecord>` | registered assets keyed by asset id, sorted by asset id |
| `retired_` | `std::set<Address>` | addresses emptied by a recovery; closed for good |
| `burned_` | `Amount` | total fees burned so far, starts at 0 |

`std::map` and `std::set` give the same iteration order on every node, independent of the order
in which entries were inserted. That is what makes the state root deterministic.

### Account

`Account` (`include/taz/state.hpp`) contains:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `balance` | `Amount` | 0 | spendable balance |
| `nonce` | `std::uint64_t` | 0 | number of successful transactions sent by this account |
| `safety` | `SafetyConfig` | all zero | active daily limit, hold threshold and hold length |
| `window_index` | `std::uint64_t` | 0 | which `height / LIMIT_WINDOW_BLOCKS` window `window_spent` belongs to |
| `window_spent` | `Amount` | 0 | amount sent in that window while a daily limit is active |
| `pending` | `PendingSafety` | inactive | a loosening of `safety` waiting for its ready height |
| `guardians` | `GuardianConfig` | empty / 0 / zero address | active guardian list, threshold and veto key |
| `veto_offer` | `Address` | zero | a named veto key that has not accepted yet; it has no power |
| `pending_guardians` | `PendingGuardians` | inactive | a change of the guardian configuration waiting for its ready height |
| `votes` | `std::map<Address, Vote>` | empty | guardian address -> the recovery vote he cast |
| `recovery` | `PendingRecovery` | inactive | an agreed recovery waiting out its delay |

The small structs:

- `SafetyConfig { Amount daily_limit; Amount hold_threshold; std::uint64_t hold_blocks; }`;
  `is_default()` is true when all three are zero; equality is field-wise.
- `PendingSafety { bool active; SafetyConfig config; std::uint64_t ready_height; }`.
- `GuardianConfig { std::vector<Address> list; std::uint64_t threshold; Address veto; }`;
  `list` is strictly ascending; `is_default()` is `list.empty() && threshold == 0 && veto ==
  Address{}`.
- `PendingGuardians { bool active; GuardianConfig config; std::uint64_t ready_height; }`.
- `PendingRecovery { bool active; Address target; std::uint64_t ready_height; bool veto_postponed; }`;
  `target` is the new owner, `veto_postponed` records that the veto key already used its one
  postponement.
- `Vote { Address target; std::uint64_t height; }`; `height` is the block the vote was cast in.

Three helpers on `Account` decide whether anything besides money and nonce is stored:

- `has_safety_extension()` is `!safety.is_default() || window_spent != 0 || pending.active`.
- `has_guardian_extension()` is `!guardians.is_default() || pending_guardians.active ||
  !votes.empty() || recovery.active`.
- `has_extension()` is either of the above.
- `is_default()` is `balance == 0 && nonce == 0 && !has_extension()`.

Two details follow directly from those expressions: `window_index` alone does not make a
safety extension, and `veto_offer` alone does not make a guardian extension. A `veto_offer` is
only installed together with a non-default guardian list (see `install_guardians`), so in
states produced by `State` methods an offer always travels with a guardian extension; the
state root also hashes offers explicitly (see below).

### Other stored records

- `AssetRecord { Address owner; std::uint8_t asset_kind; Hash32 doc_hash; std::uint64_t
  created_at; }` — `created_at` is the height of the block that registered the asset. A
  transfer changes only `owner`; `asset_id` (the map key), `asset_kind`, `doc_hash` and
  `created_at` stay.
- `HeldTransfer { Address from; Address to; Amount amount; std::uint64_t release_height; }`
  — the map key is the transfer's txid. `release_height` is the height at the start of which
  the transfer is released.
- `HeldEvent { Hash32 txid; Address from; Address to; Amount amount; bool refunded; }` — one
  event for a released hold (whether paid to the receiver or refunded to the sender) and one
  for each outgoing hold cancelled by a recovery.
- `RecoveryEvent { Address from; Address to; Amount amount; bool moved; std::uint64_t
  asset_count; }` — `amount` is balance plus outgoing held funds; `moved` is true only when
  the transfer to the target actually happened; `asset_count` counts assets whose owner
  changed (0 when nothing moved).
- `BlockEvents { std::vector<HeldEvent> held; std::vector<RecoveryEvent> recoveries; }` — what
  `begin_block()` returns.
- `ApplyResult { bool ok; std::string error; Amount burned; bool held; }` — what `apply()`
  returns; on success `burned` is the fee and `held` is true only for a held `Transfer`.

## Canonical form and the public API

The comment in `include/taz/state.hpp` states the rule: an account with nothing in it is never
stored, so "absent" and "empty" always produce the same state root on every node. In the code:

- `State::set_balance(address, amount)`: if the account is absent and `amount != 0`, inserts it
  with that balance; if absent and `amount == 0`, does nothing. If the account is present, sets
  its balance and erases it when `is_default()` is then true. `set_balance` never touches
  `nonce` or extensions.
- `State::balance(address)` returns 0 for an absent account.
- `State::nonce(address)` returns 0 for an absent account.
- `State::find(address)` returns `const Account*`, or `nullptr` when absent.
- `State::account_count()` returns `accounts_.size()`.
- `State::burned_total()` returns `burned_`.
- `State::circulating()` sums `balance` over all stored accounts, throwing
  `std::overflow_error("circulating supply overflow")` if the sum would overflow `Amount`.
- `State::held_total()` sums `amount` over `held_`, throwing
  `std::overflow_error("held total overflow")` on overflow.
- `State::held()` returns `const std::map<Hash32, HeldTransfer>&`.
- `State::find_asset(id)` returns `const AssetRecord*`, or `nullptr` when absent.
- `State::asset_count()` returns `assets_.size()`.
- `State::assets()` returns `const std::map<Hash32, AssetRecord>&`.
- `State::is_retired(address)` returns whether the address is in `retired_`.
- `State::begin_block(height)` starts a block and returns `BlockEvents`.
- `State::apply(tx, current_height)` applies one transaction and returns `ApplyResult`.
- `State::state_root()` returns a `Hash32`.

Tests pin the canonical form (`tests/test_core.cpp`): `set_balance(x, 0)` on an empty state
leaves `account_count() == 0` and the same root as an empty state; growing an account and
emptying it again returns the empty root; inserting two accounts in either order gives the
same root; a genesis with an explicit zero balance equals one without that account; and the
same address cannot appear twice in genesis.

The `State` rules also keep the supply identity used throughout the tests and the loader
fuzzer:

    circulating() + held_total() + burned_total() == genesis total

Every successful transaction burns its fee (`burned_ += tx.fee`); fees are not credited to
anyone. Held transfers move money from the sender's balance into `held_` and later either to
the receiver or back to the sender; a recovery moves balance plus outgoing held amounts and
assets to the target. A failed transaction changes nothing.

## `State::begin_block(height)`

`begin_block()` runs once at the start of every block, before the block's transactions. It
returns the events that happened there. The steps, in code order:

### 1. Release due holds

Collect every entry in `held_` whose `release_height <= height`, as pairs
`(release_height, txid)`, and sort them. Sorting is by release height, then txid bytes, so the
order is fixed on every node.

For each due entry, in that order:

- take the `HeldTransfer`, erase it from `held_`;
- create `HeldEvent{txid, from, to, amount, refunded=false}`;
- find the receiver's current balance (`have`, 0 if absent);
- if the receiver is in `retired_`, or `amount > UINT64_MAX - have` (crediting would
  overflow), add `amount` to the sender's balance and set `refunded = true`;
- otherwise set the receiver's balance to `have + amount`;
- append the event to `events.held`.

A released hold is credited before any transaction of the block runs, so the receiver can
spend it in the same block (tested in `tests/test_safety.cpp`). A hold whose receiver was
retired while it waited is refunded to the sender (tested in `tests/test_recovery.cpp`).

### 2. Apply due safety and guardian changes

Walk every account in address order (the `std::map` order):

- **Safety:** if `pending.active && pending.ready_height <= height`, set `safety =
  pending.config`, reset `pending` to inactive, and if the new `safety.daily_limit == 0`, set
  `window_index = 0` and `window_spent = 0`.
- **Guardians:** if `pending_guardians.active && pending_guardians.ready_height <= height`:
  - if the account has an active recovery, discard the pending change (`pending_guardians =
    PendingGuardians{}`) without installing it;
  - otherwise install it with `install_guardians(account,
    pending_guardians.config)`, reset `pending_guardians` to inactive, and clear `votes`
    (votes belonged to the old guardian list).

`install_guardians(account, cfg)` (local helper in `src/state.cpp`) clears `veto_offer`; if
`cfg.veto` is non-zero and differs from the account's current active `guardians.veto`, it
stores that address in `veto_offer` and sets `cfg.veto` to zero (so the named key has no
power until it sends `AcceptVeto`); it then moves `cfg` into `account.guardians`.

### 2b. Drop expired guardian votes

For every account, erase each vote where

    height - vote.height > VOTE_EXPIRY_BLOCKS

A vote cast in block `V` therefore counts through block `V + 1000` and is gone at `V + 1001`.
The anonymous comment in `src/state.cpp` notes that an account with votes always has
guardians, so this loop cannot turn an account into an empty one.

### 3. Execute due recoveries

Collect every account whose `recovery.active && recovery.ready_height <= height` as pairs
`(ready_height, address)` and sort them by that pair, so multiple recoveries due in the same
block run in a fixed order: ascending ready height, then ascending address. Tested in
`tests/test_recovery.cpp`: two recoveries due in one block run in address order, so the first
one's recipient can receive the second one's funds too.

For each due account `addr` in that order:

- read `target = recovery.target`;
- sum `held_out` = every held transfer whose `from == addr`;
- `amount = account.balance + held_out`;
- reset the account's `recovery` to inactive and clear `votes`;
- build `RecoveryEvent{addr, target, amount, moved=false}`;
- if `target` is **not** in `retired_` and `amount <= UINT64_MAX - target_balance`:
  - cancel every held transfer whose `from == addr`, appending a `HeldEvent` with
    `refunded=true` for each (their money is part of `amount`);
  - if `amount != 0`, set the old account's balance to 0 and set the target's balance to
    `have + amount`;
  - for every asset record whose `owner == addr`, set `owner = target` and increment
    `asset_count`; only the owner changes, the registry keeps its size, and other owners'
    assets are untouched;
  - clear the old account's `guardians`, `veto_offer` and `pending_guardians`;
  - insert `addr` into `retired_`;
  - set `moved = true` in the event;
- if the old account is now `is_default()`, erase it from `accounts_`;
- append the event to `events.recoveries`.

Consequences visible in the code and tests:

- If the target is retired or the balance would overflow, **nothing moves**: the recovery ends
  (`recovery` is inactive and votes are cleared), but the old account keeps its balance,
  outgoing holds, assets and guardians. `moved` is false and `asset_count` is 0.
- If the move happens, the old address is retired even when the balance is zero; its outgoing
  holds are cancelled (refunded to it as part of the move); its guardians are cleared; its
  safety rules and nonce are not cleared by this block. The account stays stored if it still
  has a nonce or safety extension.
- An account with assets but zero balance still moves: the balance check is `0 <= ...`, and
  all its assets change owner in the same moved branch. When the balance cannot move, the
  assets stay too (tested in `tests/test_recovery_assets.cpp`).
- A retired address is permanent for future transactions: `apply()` refuses it as sender,
  as transfer receiver and as `new_owner` of a recovery vote (part 2 lists the exact strings).
- The recovery event amount includes outgoing holds even if the target could not receive
  them; in that failed case the holds are not cancelled and remain in `held_`.

`tests/test_recovery.cpp` calls `begin_block()` directly on hand-built `State` objects to
test the overflow and empty-account branches, including a recovery that fails to move and a
recovery of an empty account.

## `State::apply(tx, height)`

`apply()` takes one transaction at a given height. Its complete per-kind rules and rejection
messages are in part 2; here is the state side.

Order of checks before any kind-specific work:

1. `validate_tx_shape(tx)` — shape error returned unchanged.
2. `tx.expiry_height != 0 && height > tx.expiry_height` -> `transaction expired`.
3. Ed25519 `verify(tx.pubkey, tx.signable_bytes(), tx.signature)` fails ->
   `invalid Ed25519 signature`.
4. `retired_.contains(tx.from)` -> `this address was retired by a recovery`.
5. For `Transfer` and `TransferAsset`, `retired_.contains(tx.to)` ->
   `receiver address was retired by a recovery`.
6. For `RecoveryVote`, `retired_.contains(tx.new_owner)` ->
   `new address was retired by a recovery`.
7. Copy the sender account (or a default `Account{}` if absent). `tx.nonce !=
   sender.nonce` -> `bad nonce`.
8. `sender.nonce == UINT64_MAX` -> `nonce overflow`.
9. `tx.fee > UINT64_MAX - burned_` -> `burn total overflow`.
10. `sender.balance < tx.fee` -> `insufficient balance`.

Then the switch on `tx.kind` runs the per-kind checks (part 2) and, only after all checks for
that kind have passed, writes the changed accounts/records into the maps. All balance changes
use checked arithmetic; local copies of the sender and, where needed, the other account are
modified first and stored at the end. On failure `fail(...)` returns an `ApplyResult` with
`ok == false` and the error string, and no map or counter has been written. On success the
common tail runs:

    burned_ += tx.fee;
    result.ok = true;
    result.burned = tx.fee;

so every successful transaction burns exactly its fee and increments its sender's nonce by
one (the per-kind cases do the increment before writing). A held `Transfer` sets
`result.held = true`.

State changes by transaction kind, summarized from `src/state.cpp`:

- **Transfer:** requires `balance >= amount + fee`; checks the daily limit when
  `safety.daily_limit != 0` using window `height / LIMIT_WINDOW_BLOCKS` and `window_spent`
  only when `window_index == window`; if `safety.hold_threshold != 0 && amount >=
  hold_threshold`, inserts a `HeldTransfer` at `height + hold_blocks` keyed by the txid and
  rejects a duplicate id; otherwise credits the receiver after checking overflow. A limited
  account's `window_index`/`window_spent` are updated by the sent `amount`, not by the fee.
- **SetSafety:** stores the new `SafetyConfig` immediately if tightening/unchanged/first-time
  (cancelling any pending loosening), or as `pending` at `height + SAFETY_DELAY_BLOCKS` if
  `is_loosening(old, new)` is true. `is_loosening` returns false when the old config is
  default, so a first-time setup is immediate. Switching the daily limit to 0 resets the
  window fields.
- **CancelHeld:** finds `tx.ref` in `held_` and requires `from == tx.from`; checks refund
  overflow; returns the held amount to the sender (fee is still burned); erases the hold.
- **SetGuardians:** refuses while `sender.recovery.active`; first-time setup is immediate;
  re-sending the same configuration (comparing against `veto_offer` as the current veto when
  an offer exists) cancels a pending change; any other change goes to `pending_guardians` for
  `height + SAFETY_DELAY_BLOCKS`.
- **RecoveryVote:** target must exist with non-default guardians, sender must be in the
  target's sorted list, target must not already have an active recovery; records or replaces
  the sender's vote at `height`; if votes pointing at the same `new_owner` reach
  `guardians.threshold`, sets `recovery = {true, new_owner, height +
  RECOVERY_DELAY_BLOCKS}` and clears the votes.
- **RecoveryCancel:** empty `to` is the account cancelling its own recovery (refused if it
  has an active veto key, or if neither recovery nor votes exist); non-zero `to` is the veto
  key of that account (must match `guardians.veto`); an active recovery can be postponed once
  by `VETO_POSTPONE_BLOCKS` from `max(ready_height, height)` (sets `veto_postponed`), a
  second attempt is refused; if only votes exist, they are cleared. See part 2 for the exact
  strings.
- **AcceptVeto:** `veto_offer` of target must equal sender, target must have no active
  recovery; sets `guardians.veto = sender` and clears `veto_offer`. The accepting key pays
  the fee.
- **RegisterAsset:** computes `asset_id(chain_id, owner, nonce)`, refuses if already in
  `assets_`, burns fee, increments nonce, stores `AssetRecord{owner, asset_kind, doc_hash,
  height}`.
- **TransferAsset:** asset must exist and its owner must equal `tx.owner`; sender must have
  no active recovery; burns fee, increments nonce, changes only `record.owner` to `tx.to`.

The caller `Chain::execute()` (in `src/chain.cpp`) calls `candidate.begin_block(height)`
before applying any transaction, then calls `candidate.apply(tx, height)` for each. If any
transaction fails, the whole block is refused and the error is returned as
`tx <index>: <error>`. `Chain::prepare_block()` and `Chain::verify()` work on a copy
`State candidate = state_`, so a failed block leaves the live state untouched; tests check
that a failed block leaves the state root and nonce unchanged.

## `State::state_root()`

`state_root()` hashes a canonical byte string with SHA-256. It chooses one of four domain
strings depending on which extensions are present; a chain that never uses an extension keeps
its old root byte for byte.

### Which layout is chosen

The code computes:

    safety_ext   = !held_.empty() || any account.has_safety_extension()
    guardian_ext = any account.has_guardian_extension()
    asset_ext    = !assets_.empty()

- If `!safety_ext && !guardian_ext && !asset_ext`: the **V1** layout.
- Otherwise the domain is:
  - **V4** if `asset_ext`;
  - else **V3** if `guardian_ext`;
  - else **V2**.
- For V4, the guardian fields are included (V4 carries V3's per-account guardian section
  even when no account has guardians, because the asset registry needs a new layout).

The domain strings are raw ASCII with no length prefix:

| Layout | Domain string | What it adds |
|---|---|---|
| V1 | `TAZVERA-STATE-V1` | accounts' address, balance, nonce, and burned total |
| V2 | `TAZVERA-STATE-V2` | safety fields, window fields, pending safety; burned, holds |
| V3 | `TAZVERA-STATE-V3` | V2 plus guardian, pending guardian, vote and recovery fields per account |
| V4 | `TAZVERA-STATE-V4` | V3 plus the asset registry |

Each domain string is 16 bytes; `src/state.cpp` has a `static_assert` on the V4 domain
length with the comment that the domain length is part of the hashed bytes.

All integers are big-endian: `u64` is 8 bytes, `u8` is 1 byte. `Address` is 20 raw bytes and
`Hash32` is 32 raw bytes. List/map counts are written as `u64` before their elements, except
that V1 has no counts at all.

### V1 layout

    raw  "TAZVERA-STATE-V1"               16 bytes
    for each account in std::map<Address, Account> order:
         raw  address                    20 bytes
         u64  balance
         u64  nonce
    u64  burned_

V1 has no account count, no safety/guardian fields, no held section, no asset section and no
offers. It is selected only when there are no accounts with safety or guardian extensions and
no held transfers and no assets, so none of those sections could contribute a value.

### V2, V3 and V4 common layout

    raw  domain (V2, V3 or V4)            16 bytes
    u64  accounts_.size()
    for each account in std::map<Address, Account> order:
         raw  address                    20 bytes
         u64  balance
         u64  nonce
         u64  safety.daily_limit
         u64  safety.hold_threshold
         u64  safety.hold_blocks
         u64  window_index
         u64  window_spent
         u8   pending.active ? 1 : 0
         u64  pending.config.daily_limit
         u64  pending.config.hold_threshold
         u64  pending.config.hold_blocks
         u64  pending.ready_height
         [V3 and V4 only: guardian section, below]
    u64  burned_
    u64  held_.size()
    for each held transfer in std::map<Hash32, HeldTransfer> order:
         raw  txid                       32 bytes
         raw  from                       20 bytes
         raw  to                         20 bytes
         u64  amount
         u64  release_height
    [V4 only: asset section, below]
    [if any account has veto_offer != zero: offer section, below]

The guardian section, present in V3 and V4 for every account (even one with default
guardians):

    u64  guardians.list.size()
    for each guardian address:
         raw  guardian                   20 bytes
    u64  guardians.threshold
    raw  guardians.veto                  20 bytes
    u8   pending_guardians.active ? 1 : 0
    u64  pending_guardians.config.list.size()
    for each pending guardian address:
         raw  guardian                   20 bytes
    u64  pending_guardians.config.threshold
    raw  pending_guardians.config.veto   20 bytes
    u64  pending_guardians.ready_height
    u64  votes.size()
    for each vote in std::map<Address, Vote> order:
         raw  guardian address           20 bytes
         raw  vote.target                20 bytes
         u64  vote.height
    u8   recovery.active ? 1 : 0
    raw  recovery.target                 20 bytes
    u64  recovery.ready_height
    u8   recovery.veto_postponed ? 1 : 0

The asset section, present only in V4:

    u64  assets_.size()
    for each asset in std::map<Hash32, AssetRecord> order:
         raw  asset_id                   32 bytes
         raw  owner                      20 bytes
         u8   asset_kind
         raw  doc_hash                   32 bytes
         u64  created_at

The offer section, present in V2, V3 and V4 only when at least one account has a non-zero
`veto_offer`:

    raw  "VETOOFFER"                      9 bytes, no length prefix
    u64  number of accounts with an offer
    for each such account in address order:
         raw  account address            20 bytes
         raw  veto_offer                 20 bytes

No other fields are hashed: `pending_guardians.config` when inactive (all zero), `safety`
configs' equality helpers, and the account helpers' derived booleans are not separate bytes,
and `retired_` is not written into the state root in this version. The chain file replays
blocks to reconstruct `retired_`; the state root itself does not commit to it.

### What changes the root

From the layout and the tests:

- address, balance, nonce, burned total (all layouts);
- safety rules, window fields, pending loosening (V2 and above);
- guardian list, threshold, active veto, pending guardian change, each vote including the
  vote's block height, active recovery including `target`, `ready_height` and
  `veto_postponed` (V3/V4);
- every held transfer's txid, from, to, amount and release height (V1 has none because
  `held_` empty implies V1 is not chosen; V2+ writes the held section);
- every asset's id, owner, kind, document hash and creation height (V4);
- any open veto offer (offer section in V2+).

Tests pin these properties in `tests/test_safety.cpp`, `tests/test_recovery.cpp`,
`tests/test_security82.cpp`, `tests/test_asset_registry.cpp` and
`tests/test_asset_transfer.cpp`: two equal states have equal roots; different safety rules,
holds, guardian thresholds, votes, vote targets, vote heights, pending guardian changes,
offers, active vetoes, assets and asset ownership give different roots; insertion order of
accounts does not matter; a state copied from another has the same root; and a chain with no
extensions keeps the old root.

## Interaction with chain, genesis, persistence and export

- `Chain::init_genesis()` checks that the two genesis addresses differ and that the two
  balances fit in `Amount`, builds a `State` with `set_balance` for both, and stores its
  `state_root()` in block 0. Zero-balance genesis accounts are not stored in `State` but are
  still recorded in `genesis_balances_` for export/reload and covered by the genesis
  commitment.
- `Chain::execute()` is the only production caller of `begin_block()` and `apply()`: block
  height is passed in, `begin_block(height)` runs first, then transactions in order. Block
  transaction count limit (`MAX_BLOCK_TXS`) and block/transaction rules belong to parts 2 and
  4.
- `Chain::verify()` recomputes the candidate state from the parent state and compares its
  `state_root()` with the block's `state_root`; a mismatch returns `state root mismatch`.
- `src/export.cpp` exports balances and state roots; the chain file format and load rules are
  part 5. `tests/test_persist.cpp` checks that a saved and reloaded chain has the same state
  root and held total, and `tests/fuzz/fuzz_load_chain.cpp` checks on every loaded chain that
  supply is conserved (`circulating + held + burned == genesis total`) and that re-export
  reloads to the same root.

### Notes on arithmetic and hand-built states

The state rules use checked arithmetic for transaction balance changes, refunds, credits and
recovery credits, but two lines in `begin_block()` do not check overflow:

- releasing a hold refunds the sender with `accounts_[h.from].balance += h.amount`;
- a recovery computes `const Amount amount = old.balance + held_out;`.

Likewise `State::apply()` has no overflow guard on `height + sender.safety.hold_blocks`,
`height + SAFETY_DELAY_BLOCKS` or `height + RECOVERY_DELAY_BLOCKS`; only the veto postponement
in `RecoveryCancel` checks `base > UINT64_MAX - VETO_POSTPONE_BLOCKS`. In a chain built from a
valid genesis the total supply is at most `UINT64_MAX` and the tests check conservation, but
whether every directly constructed `State` or extreme height is safe from these is not
verified by this part. The tests explicitly construct non-conserving states with
`set_balance` to exercise `begin_block()`'s overflow branches for recovery.

## Tests

State behaviour is covered by these files under `tests/`:

| File | What it covers |
|---|---|
| `tests/test_core.cpp` | canonical form (zero balance, emptied account, insertion order, zero genesis account, duplicate genesis), state root changes, block validation and rejection leaves state unchanged |
| `tests/test_safety.cpp` | daily limit windows and per-block sharing, hold and release timing, cancel rules, delayed loosening, atomic failed block, roots with safety and holds, statements match state, deterministic 900-step random run with follower root equality and conservation |
| `tests/test_recovery.cpp` | recovery scheduling and execution, `begin_block()` order when two recoveries are due, overflow/empty edges, held funds, retired addresses, outgoing holds cancelled by recovery, root covers guardian/vote/recovery/waiting-change data, veto and approval paths, random recovery run |
| `tests/test_security82.cpp` | vote expiry boundaries, vote height in the root, recovery/veto behavior, restart in the middle of a recovery, file and transaction fuzzing with state-root and conservation checks |
| `tests/test_asset_registry.cpp` | asset registry state, fee burn, duplicate refusal, state-root sensitivity to registry contents, save/load root equality |
| `tests/test_asset_transfer.cpp` | owner-only transfer, no double sale, blocked during recovery, retired address refusal, only owner changes, state root sensitivity, save/load |
| `tests/test_recovery_assets.cpp` | recovery moves all assets with the balance, nothing moves when balance cannot, assets move with zero balance, save/load after recovery |
| `tests/test_persist.cpp` | state root and held total survive save/load; reloaded blocks reproduce the root |
| `tests/test_fork.cpp` | state roots differ across forks and match after replaying the same blocks |
| `tests/fuzz/fuzz_load_chain.cpp` | any loaded chain conserves supply and reloads to the same root |
| `tests/fuzz/fuzz_tx.cpp` | transaction shape/signing fuzzing (state side is reached through the transaction tests above) |

The exact public methods, field names, domain strings and byte layout above are taken from
`include/taz/state.hpp`, `src/state.cpp`, `src/chain.cpp` and `include/taz/types.hpp` at
this commit. Anything not exercised by the named tests is not verified by this part.

## What this part does not cover

- Transaction fields, signing bytes and kind-specific refusal strings: part 2.
- Block shape, hashing, timestamps and the block transaction limit: part 4.
- The chain file format, load and save validation: part 5.
- Wallet statements and JSON export internals: the export part.
- HTTP endpoints that read state (`/balance/`, `/assets`, `/asset/`, `/pending/`): the API
  part.
- Consensus, mempool and network behavior around state changes: their own parts.

The `retired_` set is not included in the state-root bytes; this is a fact of the current
code, and whether that is intended is not recorded in the files read for this part.
