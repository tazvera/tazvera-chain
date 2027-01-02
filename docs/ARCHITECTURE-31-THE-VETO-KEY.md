# Tazvera Chain — architecture, part 31 of 100: the veto key

This is the thirty-first of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 25 covered guardian recovery and the veto's one postpone; part 3 the account
structures. This part is the room called "the veto key": the offer, the acceptance, what the
key may and may not do, and the rule that a new veto key has no power until it has signed an
acceptance.

## What the veto key is

A guardian-protected account may name one extra address as its **veto key** — a second key
held separately (by a spouse, a lawyer, a second device). The veto key cannot spend. It can do
exactly two things, both of them brakes:

1. **Cancel a recovery** — the recovery-cancel path (part 25): a recovery that is only voted,
   or already waiting, can be stopped by the veto key or the owner.
2. **Postpone an agreed recovery once** — by `VETO_POSTPONE = 300` blocks, exactly one time
   (v8.2's rule R2): after one postponement the recovery runs at the postponed height, and a
   second postponement attempt is refused.

## The offer: a new veto key starts powerless

Setting guardians with a veto key (`TxKind::SetGuardians`, kind 3) follows one rule, written
as a comment in the explorer mirror and implemented in both cores: **a new veto key has no
power until it has signed an AcceptVeto.** The mechanics:

- If the requested veto key is different from the account's current one, the account stores it
  as a pending **offer** (`veto_offer` in C++, `offer` in the mirror) and installs the
  guardian list with the veto field empty — the guardians take effect, the new veto key does
  not.
- If the requested veto key is the same as the current one (or no veto key is requested), it
  applies directly with no offer.
- The offer is part of the state: the state root serialises every pending offer under a
  `VETOOFFER` tag (account, offered veto address), so an offer cannot be lost or forged by a
  restart (part 3's serialisation).

## The acceptance

The offered key accepts with `TxKind::VetoAccept` (kind 8): a signed transaction whose `to` is
the offering account. The rules, each with its sentence:

| Condition | Sentence |
|---|---|
| the target account has no matching offer | "this account has not offered you its veto key" |
| the target account has a recovery already waiting | the acceptance is refused — a veto cannot slip in while the recovery it could postpone is being decided |
| correct | the account's `guardians.veto` becomes the accepting key, the offer is cleared |

The node prints the acceptance JSON with `--sign-accept-veto <account>` (part 13); the signer
must be the offered veto key itself.

## Cancellation and the owner's limits

A veto offer is not forever. Setting guardians again replaces the offer (a change to the
guardian set follows the same pending-wait rules as part 25 — and v8.2's discard rule applies:
a change that comes due while a recovery is agreed is discarded, which is precisely the thief
case the rule was written for). A recovery cancel by the veto key or the owner clears the
offer as well. The veto key cannot: send funds, change the guardian list, vote in a recovery,
or un-retire an address. Its whole power is the two brakes above.

## Where each layer shows it

| Layer | What it offers |
|---|---|
| The state (part 3) | `veto_offer`, `guardians.veto`, the `VETOOFFER` serialisation, the postpone flag |
| The node (part 13) | `--sign-accept-veto`; `tools/gen_veto_demo.cpp` writes the offer/accept/postpone demo chains |
| The export (part 17) | `EntryKind::VetoAccepted` — "this address accepted being the veto key of another account" |
| The explorer (part 16) | the statement label, the account card showing "veto key: <address>", the postpone overflow sentence, and the veto column in the guardian display |
| The run book | `docs/TOKEN-TRANSFER.md` and the veto demo scenario: offer, acceptance, postpone |

## Tests

| Test file | Covers |
|---|---|
| `tests/gen_veto_demo.cpp` | the demo chains: guardians with a veto offer, the acceptance, a recovery and its postponement |
| `tests/test_recovery.cpp` | the veto's cancel and the single postpone (R2) inside the state machine |
| `tests/test_node_rwa.cpp` | the flow through a real `taznode` process |
| `explorer/check_demos.js` | the mirror replays the veto demo chains: offer serialisation, acceptance, postpone overflow sentence |

## Boundaries and observations

- **The offer is in the state root.** Pending offers serialise under `VETOOFFER`; a restart
  cannot forget one, and a verifier recomputes them.
- **Acceptance is one signature, one transaction.** There is no threshold for a veto: the
  single offered key either signs or does not.
- **The postpone cannot loop.** `veto_postponed` is a one-shot flag in the account; the
  postpone overflow case (base + 300 beyond `U64MAX`) is an explicit refusal with its own
  sentence in the mirror.
- **The veto key is not a guardian.** It is not in the guardian list, cannot vote, and is not
  counted in the threshold; the two roles are separate fields with separate rules.
- **An acceptance cannot rescue a pending recovery's timing.** It is refused while a recovery
  is waiting (the sentence above); a veto key that wants to act must have accepted before the
  vote threshold was reached.

The offer mechanics, refusal sentences, serialisation tag and test names above are taken from
`src/state.cpp`, `explorer/script.src.js`, `tools/taznode/main.cpp`,
`tests/gen_veto_demo.cpp`, `tests/test_recovery.cpp` and `tests/test_node_rwa.cpp` at this
commit. Anything not exercised by the named tests is marked not verified rather than assumed.
