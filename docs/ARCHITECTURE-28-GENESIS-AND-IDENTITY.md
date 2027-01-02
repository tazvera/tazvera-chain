# Tazvera Chain — architecture, part 28 of 100: the genesis commitment and chain identity

This is the twenty-eighth of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 5 covered the chain file and the loader; part 13 the node's
`--expect-genesis` pin; part 20 the on-the-wire identity check. This part is the room called
"the genesis commitment and chain identity": what the commitment is computed from, why block 0
carries it, and how a node, a peer or a browser decides "this is the chain I meant to join".

## The problem the commitment solves

`include/taz/startup.hpp` states it: a chain file proves nothing about itself. Anyone can
build a chain with a different genesis, hand it over, and every hash inside it will agree —
the file's own `genesis_commitment` field is part of the file. The only thing that answers
"is this the chain I meant to join?" is a commitment that came from somewhere else: a release
note, a signed tag, an operator's config file. That value is `StartupConfig::trusted_genesis`,
and the rule is fail closed: no trusted value, no load.

## What the commitment is computed from

`src/chain.cpp` computes the commitment over the chain's identity inputs, with a domain string
per feature level. The domains are versioned because the inputs grow with the features:

| Domain | Inputs beyond the accounts | Feature that added it |
|---|---|---|
| `TAZVERA-GENESIS-V2` | chain id, a zero byte, the block version, and both genesis accounts (address + balance), sorted by address | the two-account genesis (v8.3) |
| `TAZVERA-GENESIS-V3` | plus `slot_seconds` and the producer list | F7 producer slots |
| `TAZVERA-GENESIS-V4` | plus a validator set | the protocol-4 validator genesis |
| `TAZVERA-GENESIS-V5` | plus the validator-set hash | the current form |

`genesis_commitment_of(first, first_balance, second, second_balance, …)` returns the digest;
the chain writes it as `blocks_[0].previous_hash = genesis_commitment()`. Block 0's previous
hash **is** the commitment: the chain's first block commits to who may produce or validate it
and who exists at height 0, and every later block commits to block 0. The explorer re-derives
exactly this for block 0 (`"TAZVERA-GENESIS-V2"` + chain id + a zero byte + the u32 block
version + the sorted account pairs) and refuses the chain when block 0's `previous_hash`
differs — the mirror check named "genesis's commitment (previous hash) does not match the
genesis accounts".

## The two-account rule

The genesis holds exactly two accounts — the v8.3 rule, checked by the node, the loader and
the mirror alike ("the genesis list must have exactly two accounts"). Both accounts are in the
commitment *including zero balances*: an account with nothing at height 0 still constrains the
commitment, so a file cannot quietly add or drop a broke account.

## Chain identity on the wire and in the file

Three places name the chain, and they must all agree:

| Place | Field | Enforced by |
|---|---|---|
| the export file | `chain_id` (`tazvera-local-prototype-v1`) and `protocol_version` (3) | the mirror's parse (part 16) and the loader |
| the node's startup | `--expect-genesis` versus the recomputed commitment | `load_chain_at_startup`, fail closed (part 13) |
| the handshake | `chain_id`, `protocol_version`, `genesis_commitment` in `TAZHELLO/1` | `check_peer`, part 20 |

`CHAIN_ID_NUMBER = 7788` (`include/taz/types.hpp`) is the numeric form used where a compact id
is needed; the string form is the human one. `CORE_VERSION = "9.3"` is the *code* version and
travels separately (part 24's build rule: it is read from `types.hpp` and nowhere else).

## The refusal sentences

The identity checks fail with sentences, not codes, and the sentences name the chain: the
mirror's "wrong chain_id — this is not a file of the TAZVERA chain", the loader's refusal to
load without a pin, the handshake's reason string from `check_peer`, and the API's `/status`
carrying the chain id so a client can compare before acting (part 14). A peer on a different
chain, however consistent its own blocks look, is not used (part 20's rule).

## Tests

| Test file | Covers |
|---|---|
| `tests/test_chain_genesis_validators.cpp` | the validator genesis and its commitment, block 0 carrying it, reload consistency |
| `tests/test_startup.cpp` | the fail-closed loader: no pin, no load |
| `tests/test_hello.cpp` | the handshake's identity refusal |
| `explorer/check_demos.js` | the mirror recomputes the V2 commitment and refuses a wrong `chain_id`, a missing pin equivalent, and a wrong `protocol_version` |

## Boundaries and observations

- **The commitment is not a proof of honesty.** It proves the file is the chain the operator
  named; it says nothing about whether later blocks follow the rules — that is what every
  other part verifies.
- **The domain list is ordered by history, not by preference.** V2 is what a plain or
  producer-less chain uses today; V3 covers producer slots, V4 and V5 cover validator chains.
  The selector in `chain.cpp` picks the newest domain the chain's own fields require
  (`validator_set_hash ? V5 : (slot_seconds && producers) ? V4 : (producers.empty() ? V2 :
  V3)`), so a chain cannot pick a weaker domain than its features imply.
- **Zero balances are input.** A broke genesis account still constrains the commitment; the
  two-account rule has no "must be funded" clause.
- **The pin travels out of band.** Nothing in this repository distributes
  `--expect-genesis` values for a deployed chain; the demo chains are self-describing because
  they are throw-away data (part 17).

The domain strings, input lists, refusal sentences and test names above are taken from
`src/chain.cpp`, `include/taz/startup.hpp`, `src/startup.cpp`, `explorer/script.src.js`,
`include/taz/hello.hpp` and `tests/test_chain_genesis_validators.cpp`, `tests/test_startup.cpp`
at this commit. Anything not exercised by the named tests is marked not verified rather than
assumed.
