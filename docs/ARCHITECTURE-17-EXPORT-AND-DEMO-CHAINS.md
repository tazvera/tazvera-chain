# Tazvera Chain — architecture, part 17 of 100: export and the demo chains

This is the seventeenth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 5 is the chain file the node loads and saves; part 16 the explorer that reads the
format this part writes. This part is the room called "export and the demo chains".

## Two writers, two audiences

| File | Lines | What it is |
|---|---|---|
| `include/taz/export.hpp`, `src/export.cpp` | 58 + 199 | the serializer for the offline explorer: whole chain, one block, one transaction, and the wallet-statement entry kinds |
| `src/export_demo.cpp` | 109 | a development tool that builds tiny throw-away chains with fresh random keys and writes them as the explorer's demo files |

Export is not the node's persistence path: `persist.cpp` (part 12) writes the chain file the
node loads, with its locks and atomic replace. Export writes what a *reader* consumes, and the
format rules reflect that reader.

## The export format

`to_json(const Chain&)` serialises the whole chain for offline verification. Two format rules
are stated in the header and enforced by the shape of the output:

- **Every number is a decimal string.** `uint64` does not fit in a JavaScript number; the
  explorer (part 16) parses them as strings and checks them against `U64MAX` (part 2).
- **Every byte array is lowercase hex.** Addresses, hashes, signatures, asset ids.

The `format` field carries the feature level, and an older explorer refuses a newer format
instead of mis-verifying it:

| Format | Means the chain uses |
|---|---|
| `v1` | plain transfers only |
| `v2` | the safety rules (limits, holds) |
| `v4` | guardian recovery |

(`v3` was the old label for the v4 layout and is accepted as 4 by the explorer's level check.)

Alongside the whole-chain writer live three narrower ones, each needed by a caller that does
not want the whole file:

- `block_to_json(const Block&)` — one block, in the same shape the file format uses. Added in
  v9.0 for block-by-block sync, which sends the blocks a peer is missing instead of the whole
  chain (part 11).
- `transaction_to_json(const Transaction&)` — the canonical transaction object used by blocks,
  `POST /tx` responses and the relay batches (part 15).
- `statement_entries(...)` — the wallet statement: for one address, the effects of every
  transaction and recovery event, classified by `EntryKind`.

## The statement entry kinds

`enum class EntryKind` is the vocabulary of the wallet statement — what an address did, in its
own terms:

| Kind | Meaning |
|---|---|
| `Sent` / `Received` | a transfer that went out or arrived at once |
| `HeldOut` / `ReleasedIn` | a transfer sent but waiting inside a hold; then the hold released |
| `Cancelled` | the owner took back a held transfer |
| `Refunded` | a hold could not be delivered and went back to the sender |
| `SafetyChanged` | the owner changed the daily limit / hold rules |
| `GuardiansChanged` | the owner set or changed the trusted people |
| `AssetRegistered` | an asset was registered (only the fee moves) |
| `RecoveryVoted` | this address, as a guardian, voted to recover someone else's account |
| `RecoveryCancelled` | the owner stopped a recovery |
| `RecoveryMoved` | this account's funds moved to a new address by an agreed recovery |
| `RecoveryArrived` | funds arrived here from a recovered account |
| `RecoveryDropped` | a recovery came due but the new address could not hold the funds; nothing moved |
| `VetoAccepted` | this address accepted being the veto key of another account |

Each `StatementEntry` carries `height`, `txid`, `counterparty`, `kind`, `amount`, `fee` — the
raw material for the explorer's wallet statement view (part 16).

## The demo chains

`taz_export_demo [output.json] [--safety | --recovery]` builds a tiny chain with fresh random
keys and writes it as JSON for the explorer. The scenarios are the explorer's three buttons:

| Mode | Scenario |
|---|---|
| (default) | plain transfers between two accounts |
| `--safety` | the spending limit, a held transfer that is cancelled, a held transfer that is released, and a loosening of the rules that has to wait |
| `--recovery` | Alice names three trusted people; a first recovery attempt is cancelled by her; later she "loses" her key and two of the three bring her funds to a new key |

The builder is deliberately simple: fresh keys per run (`generate_keypair`), a local
`signit(k, tx)` helper that fills `pubkey`/`from` and signs the signing bytes, and small
per-kind transaction constructors (`transfer`, `set_safety`, `cancel`, `set_guardians`, …).
Guardian lists are sorted before submission, because the state rule requires the sorted order
(part 3).

Three properties make the demo chains the check they are:

1. **Written by the core's own rules.** The chains are produced by the same `tazcore` code the
   node runs, so `explorer/check_demos.js` (part 16) replays chains the core itself wrote —
   if the JavaScript mirror disagrees with the core, the check is red.
2. **Fresh random keys per run.** No demo key is a long-lived secret; the files in
   `explorer/` are throw-away data by construction.
3. **Recovery takes the long road.** The recovery scenario includes the 300-block wait, which
   is why `demo_recovery_chain.json` is the big one (361 KB of the built page's 414 KB).

## Tests

| Test file | Covers |
|---|---|
| `tests/test_export.cpp` | the export format: number strings, hex, the format labels, block and transaction writers |
| `tests/gen_veto_demo.cpp` | the veto-acceptance demo generator used by the veto tests and run books |

## Boundaries and observations

- **The demo writer is not durable.** `src/export_demo.cpp` writes with a plain
  `std::ofstream`; it does not use `save_chain_json()`, the writer lock, the stale-temp sweep
  or the atomic replace of part 12. Its output is throw-away data for the explorer and is not
  a node persistence path.
- **The format level is a one-way ratchet for readers.** A chain that uses more features is
  written at the higher label; an older explorer refuses it rather than mis-verifying. There
  is no downgrade path, and none is needed while the explorer ships in the same repository.
- **Numbers are strings everywhere in export.** Any reader that parses them as JavaScript
  numbers loses precision above 2^53; the explorer's parser treats them as strings and bounds
  them by `U64MAX` (part 2).
- **The statement is derived, not stored.** `EntryKind` facts are recomputed from the chain
  and state on demand; nothing in the chain file records them.

The format rules, labels, entry kinds and scenario descriptions above are taken from
`include/taz/export.hpp`, `src/export.cpp`, `src/export_demo.cpp`, `tests/test_export.cpp` and
the demo files in `explorer/` at this commit. Anything not exercised by the named tests is
marked not verified rather than assumed.
