# Tazvera Chain — architecture, part 25 of 100: guardian recovery, end to end

This is the twenty-fifth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 3 covered the state structures (`PendingRecovery`, votes, the retired set) and part
2 the transaction kinds; this part follows one feature — guardian recovery — through every
layer it touches: the state rules, the node's signing modes, the wire parameters, the
explorer's statement view, and the tests.

## What the feature is

An account's owner names trusted guardians. If the owner loses the key, enough guardians can
vote to move the whole balance (and every asset) to a new address. Every step is a signed
transaction; every delay is a chain parameter; every rule below is exercised by tests and by
the demo chains the explorer replays.

## The rules, in the order the state applies them

`src/state.cpp` runs recovery bookkeeping in `begin_block()` before transactions, then the
transaction rules in `apply()`:

1. **Votes expire.** A guardian vote cast in block V counts through block V + `VOTE_EXPIRY`
   (1 000 blocks, v9.3): `std::erase_if(acc.votes, …)` drops older votes. An account with
   votes always has guardians, so it never becomes an empty account by expiring.
2. **A guardian change waits.** Setting or changing guardians (`TxKind::SetGuardians`, kind 3)
   applies immediately when the account has no effective guardian set yet; a *change* to an
   existing set waits `safety_delay_blocks` (500) — v8.2: a change that comes due while a
   recovery is already agreed is **discarded**, so a thief who held the owner key cannot slip
   in a new veto key just before the recovery runs. The votes belonged to the old list and are
   cleared.
3. **Votes agree.** Each guardian votes with `TxKind::RecoveryVote` (kind 4) for a target
   address; when `guardian_threshold` votes name the same target, the recovery becomes active
   with `ready_height = height + recovery_delay_blocks` (the chain parameter, 300 in the demo
   chains).
4. **The veto key may postpone once (R2).** If the account has a veto key (part 31), it can
   push the ready height back by `VETO_POSTPONE = 300` blocks — once: `veto_postponed` flips
   and a second attempt is refused. A veto acceptance is its own transaction kind
   (`TxKind::VetoAccept`, kind 8), signed by the offered veto key; the node prints such JSON
   with `--sign-accept-veto` (part 13).
5. **The recovery runs.** When `ready_height <= height`, the whole balance — plus every held
   transfer leaving the account — moves to the target. The source address is added to the
   retired set: `apply()` refuses any later transaction from it ("this address was retired by
   a recovery") and refuses sends *to* it ("receiver address was retired by a recovery"). If
   the target could not hold the funds (overflow, or the target is itself retired), the funds
   return to the source and the recovery event records that nothing moved.
6. **Assets move with the account.** Every asset owned by the recovered address changes owner
   to the target in the same block (the registry, part 26).

## The constants, where each lives

| Constant | Value | Where it lives |
|---|---|---|
| `VOTE_EXPIRY` | 1 000 blocks | `include/taz/state.hpp` (and the explorer mirror, part 16) |
| `VETO_POSTPONE` | 300 blocks, once | `include/taz/state.hpp` / explorer `VETO_POSTPONE = 300n` |
| `recovery_delay_blocks` | a chain parameter (300 in the demo chains) | `params` in the export file; the explorer reads it with `decOr(…, 300n)` |
| `max_guardians` | a chain parameter (5 in the demo chains) | `params` |
| `guardian_threshold` | per account, 1..guardian count | set by kind 3, checked in `apply()` |

The recovery delay and guardian maximum travel in the chain's `params`, so every verifier
reads them from the file it is checking rather than from compiled constants — the explorer
mirror reads the same fields (`recovery_delay_blocks`, `max_guardians`).

## The node's part

The node exposes the recovery steps as one-shot modes and signing helpers (part 13):
`--sign-accept-veto <account>` prints a signed veto acceptance for `POST /tx`; the transfer,
asset and guardian transaction kinds are constructed, signed and submitted by the demo
generator and by real calls. `tools/gen_veto_demo.cpp` writes the veto demo chains the veto
tests and the run book use.

## The explorer's part

The mirror re-runs the whole rule set: vote expiry at exactly 1 000 blocks
(`VOTE_EXPIRY = 1000n`), the single veto postpone (`VETO_POSTPONE = 300n`, with an explicit
overflow sentence when the postpone would exceed `U64MAX`), the retirement refusals, and the
statement labels — "a guardian vote", "recovery: funds moved", "funds arrived", "cancelled",
"veto accepted" — so a reader sees the story, not raw kinds. The wallet statement's
`EntryKind` values (`RecoveryVoted`, `RecoveryMoved`, `RecoveryArrived`, `RecoveryDropped`,
`RecoveryCancelled`, `VetoAccepted`) come from the export layer (part 17). The demo chain
`demo_recovery_chain.json` (361 KB) carries the whole scenario: three guardians named, one
attempt cancelled, the key lost, two of three voting, the 300-block wait, the move, and the
retirement.

## The honest status

`docs/EXPLORER-RECOVERY-ASSET-OWNER-AUDIT.md` records the audit that the registry view shows
current owners, not the owners from the registering transaction. Two documented limits: the
docs said "the old address is retired" only after the code was verified to retire it
(`retired_` set, part 3), and key rotation — changing the *key* rather than moving funds — is
not a feature of this prototype.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_recovery.cpp` | the full state-machine flow: set guardians, vote, threshold, delay, run, retire |
| `tests/test_recovery_assets.cpp` | assets moving with the account, and the not-enough-room case |
| `tests/test_node_rwa.cpp` | the same flow through a real `taznode` process (part 13) |
| `tests/gen_veto_demo.cpp` | the veto demo chains: offer, acceptance, postpone |
| `explorer/check_demos.js` | the mirror replays `demo_recovery_chain.json`: 3 280/3 280 checks at this commit |

## Boundaries and observations

- **Threshold is per account, guardians per chain parameter.** A chain sets `max_guardians`
  in `params` (5 in the demos); an account picks 1–5 of them and a threshold between 1 and the
  count.
- **A change of guardians cannot rescue a thief.** The 500-block wait plus the v8.2 discard
  rule mean a guardian change never overtakes an already-agreed recovery.
- **The veto postpone is once, not forever.** After one 300-block push the recovery runs at
  the postponed height; the flag `veto_postponed` is in the state and in the verifier.
- **Retirement is permanent.** The retired set has no removal path; a recovered address can
  never transact again — its funds and assets moved on.
- **Votes are cleared on agreement and on guardian change.** A new guardian list invalidates
  old votes by design (they belonged to the old list).

The rules, constants and labels above are taken from `src/state.cpp`,
`include/taz/state.hpp`, `explorer/script.src.js`, `src/export.cpp`'s `EntryKind`,
`tools/taznode/main.cpp`, `src/export_demo.cpp`, `tests/test_recovery.cpp`,
`tests/test_recovery_assets.cpp`, `tests/test_node_rwa.cpp` and
`docs/EXPLORER-RECOVERY-ASSET-OWNER-AUDIT.md` at this commit. Anything not exercised by the
named tests is marked not verified rather than assumed.
