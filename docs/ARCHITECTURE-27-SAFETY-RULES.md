# Tazvera Chain — architecture, part 27 of 100: the safety rules

This is the twenty-seventh of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 3 put the `SafetyConfig` on the account; part 2 defined `TxKind::SetSafety`
(kind 1), `CancelHeld` (kind 2) and the transfer fields. This part is the room called "the
safety rules": daily limits, held transfers, cancelling, and the delay that stops a thief from
loosening the rules — in `src/state.cpp`, mirrored in the explorer and exercised by the demo
chains.

## The three dials

An account's `SafetyConfig` has exactly three fields, and "is default" means all three are
zero:

| Field | Meaning |
|---|---|
| `daily_limit` | the maximum total sent per `LIMIT_WINDOW_BLOCKS` (a chain parameter, 1 000 in the demo chains); 0 = unlimited |
| `hold_threshold` | a transfer at or above this amount waits before it arrives; 0 = never hold |
| `hold_blocks` | how long a held transfer waits |

The hold time is bounded by the chain parameter `max_hold_blocks` (100 000 in the demo
chains): a safety rule with a threshold but no hold time, or a hold time beyond the chain
maximum, is refused ("the hold threshold is zero but the hold time is filled in" / "the hold
time is outside the limit").

## The window

The daily limit is not a calendar day. The state divides the chain height by
`LIMIT_WINDOW_BLOCKS` (1 000) into windows, and tracks `window_index` and `window_spent` per
account: a transfer that would push the window's total over the limit is refused ("the daily
limit is exceeded"), and a successful send records the window and the new spent total. When a
rule change turns the limit off, the counters reset; when a window rolls over, spending starts
at zero again.

## Loosening waits; tightening does not

`is_loosening(old, new)` in `src/state.cpp` is the pivot of the whole feature. First-time
setup (old = nothing) is not a loosening. Otherwise the new rules are a loosening when any of
these is true:

| Change | Why it is a loosening |
|---|---|
| `daily_limit` raised, or switched off | more can leave per window |
| `hold_threshold` raised, or switched off | fewer transfers wait |
| `hold_blocks` shortened (thresholds both non-zero) | held funds arrive sooner |

A loosening does not apply immediately: it becomes `pending`, with
`ready_height = height + safety_delay_blocks` (the chain parameter, 500 in the demo chains).
Tightening applies at once — a transfer at or above the (new, lower) threshold is held from
that block on. When `begin_block()` finds `pending.ready_height <= height`, the pending config
becomes the account's safety config; if the new limit is 0, the window counters reset. The
same pending slot carries guardian changes (part 25's discard rule): a guardian change that
comes due while a recovery is already agreed is discarded — and the safety pending uses the
same one-slot shape, so a second change replaces the first while it waits.

## Holds in `begin_block()`

A transfer at or above the threshold is held: the funds leave the sender's balance but do not
arrive — the state records the hold under the transaction's id with `release = height +
hold_blocks`. The receiver's balance does not change yet, and a receiver-balance overflow is
checked at *release*, not at send (the money is already out of the sender). Each block,
`begin_block()` releases every due hold in a fixed order — (release height, txid) — crediting
the receiver; if the receiver has been retired by a recovery or the credit would overflow, the
funds go back to the sender instead (the `Refunded` case of part 17's statement). Cancelling
(`CancelHeld`) returns the held amount to the sender at once and deletes the hold; the
sentence for a foreign ref is "this account has no such held transfer".

## The mirror and the demos

The explorer re-runs every rule above in its verifier (part 16): the window arithmetic, the
loosening classification, the hold release ordering, the refund case, and the safety refusals
— the same sentences, in English and Hindi. The demo chain `demo_safety_chain.json` carries
the whole story in five transactions: a limit is set, a large transfer is held and cancelled,
another is held and released, and a loosening is made to wait. The wallet statement labels
each effect from part 17's `EntryKind` (`SafetyChanged`, `HeldOut`, `ReleasedIn`, `Cancelled`,
`Refunded`), and the account cards show the rules as "daily limit N · amounts ≥ T wait H
blocks" (part 16's `safetyText`).

## Tests

| Test file | Covers |
|---|---|
| `tests/test_safety.cpp` | set/tighten/loosen, the pending delay, the window, holds, cancel, release, refund |
| `tests/test_node_rwa.cpp` | the safety rules through a real `taznode` process (part 13) |
| `explorer/check_demos.js` | the mirror replays `demo_safety_chain.json`: 80/80 checks at this commit |

## Boundaries and observations

- **The limit counts sends only.** Incoming transfers and holds arriving do not consume the
  window; the fee is part of what the sender pays.
- **One pending change at a time.** The pending slot is a single `PendingSafety`; a second
  change while one waits replaces it (the newest signed intent wins).
- **Holds are per transaction id.** The same held transfer cannot be cancelled twice; the id
  is removed from the held map at cancel or release.
- **The window is by height, not by clock.** Blocks, not seconds, define the window; the
  chain parameter makes the definition identical on every verifier.
- **First-time setup is immediate.** The delay protects an existing config from being torn
  down by a stolen key; an account that never had rules gets them at once (and a full reset
  back to "nothing" is a loosening that waits).

The fields, refusal sentences, window arithmetic, loosening rules and demo scenarios above are
taken from `src/state.cpp`, `include/taz/state.hpp`, `explorer/script.src.js`,
`explorer/demo_safety_chain.json` and `tests/test_safety.cpp` at this commit. Anything not
exercised by the named tests is marked not verified rather than assumed.
