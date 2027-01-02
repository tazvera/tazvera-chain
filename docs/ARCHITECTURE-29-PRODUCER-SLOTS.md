# Tazvera Chain — architecture, part 29 of 100: producer slots (F7)

This is the twenty-ninth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 8 covered consensus on a validator chain; part 28 the genesis commitment that locks
the configuration in. This part is the room called "producer slots (F7)": how a chain with a
fixed producer list keeps making blocks when one producer goes silent — implemented in
`src/chain.cpp`, `include/taz/chain.hpp` and the node flags of part 13, designed in
`docs/DESIGN-F7-producer-slots.md`.

## The feature, in one sentence

A slot-enabled chain commits 1–64 producer addresses and a `slot_seconds` value into its
genesis; when a producer is silent for one or more full slot intervals, the turn advances to
the next eligible producer, so a missing key does not stop the chain.

## The selection rule

There is no slot-number field in a block — the block timestamp is already covered by the
block hash and the producer signature. For a candidate block:

1. The base producer index is `(height − 1) % producer_count`.
2. For blocks after height 1, if the candidate timestamp is later than the parent's,
   `skips = floor((candidate_timestamp − parent_timestamp) / slot_seconds)`.
3. The expected producer index is `(base_index + skips) % producer_count`.
4. The candidate must still extend the exact parent, carry a strictly increasing timestamp,
   carry the expected producer's identity and signature, and pass every normal block,
   transaction and state check.

`producer_index(height, parent_ts, ts, slot_seconds, producers)` in `src/chain.cpp` is the
function; block validation refuses a block signed by anyone else ("a chain and a chain that
silently claims authorship never verify the same way"). The first block cannot skip: genesis
has no real parent timestamp. Multiple elapsed intervals skip multiple turns; the height-based
turn is the starting point for every block.

## The genesis-level choice

Slot enabling is a genesis decision, not a runtime toggle. `--init-genesis --producers
<a,b,...> --slot-seconds <n>` commits the producer list and the duration into the genesis
commitment (part 28's `TAZVERA-GENESIS-V4` domain); `slot_seconds` must be in the range
4 through 86 400 seconds, and a slot-enabled chain requires a non-empty producer list. A chain
with `slot_seconds == 0` keeps the legacy V2/V3 commitment and the plain height-based
round-robin of v9. An old chain is never reinterpreted as slot-enabled; software that does not
understand the V4 domain refuses the file instead of mis-verifying it.

## The timestamp bound

With slots disabled, the chain's default future-timestamp allowance is 120 seconds. With slots
enabled it is `min(120, slot_seconds / 4)` seconds: a producer may advance its timestamp
relative to the local clock, but only within that bound. This limits timestamp games; the
design doc is explicit that it is not a network-wide clock synchronisation protocol.

## What F7 does and does not guarantee

The design doc states both sides, and the code matches:

**It does:** let the next eligible configured producer create a block after one or more full
slot intervals have elapsed since the parent, so a silent producer does not permanently hold
the next turn.

**It does not:**

- start another producer process or transfer keys automatically;
- guarantee progress if the eligible producer is offline, unavailable or unwilling;
- prevent competing valid blocks — same-height chains with different tip hashes use the
  deterministic smaller-tip-hash choice in `choose_chain` (part 6), an agreement rule, not
  Byzantine consensus or finality;
- provide a globally synchronised clock or a separate protocol slot number;
- prove multi-machine liveness or production safety merely because local tests pass.

The node still needs a live producer key belonging to the committed list: `--produce-every`
(part 13) signs with `--key-file`, and a slot-enabled chain requires the key of one of the
committed producers.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_producer_slots.cpp` | the deterministic schedule, wraparound, first-block behaviour, exact slot boundaries, early-skip rejection, late skipped-producer rejection, multi-slot gaps, wrong producer, timestamp regression, rejected-block state immutability, legacy chains, invalid ranges, tamper refusals |
| `tests/test_node_producer_slots.cpp` | process-level proof that a later configured producer takes over after a missed turn |
| `tests/test_node_init_producers.cpp` | the genesis creation flags |
| `docs/DESIGN-F7-producer-slots.md` | the design paper this part summarises; its status line says implemented in the chain core and node CLI |

## Boundaries and observations

- **The slot duration is consensus-critical data.** It is in the genesis commitment; two nodes
  that disagree about `slot_seconds` are on different chains (part 28), not misconfigured
  peers.
- **Skipping is a liveness mechanism, not consensus.** The design doc says it outright: slot
  skipping is not a complete fault-tolerant consensus design and does not replace the
  protocol-4 loop (part 8).
- **The producer list is capped at 64.** `--producers` accepts 1–64 addresses, in the order
  that defines the turn rotation.
- **Timestamps remain strictly increasing.** Skipping never allows a regression; the block
  hash and the future bound still apply to every candidate.

The selection rule, ranges, bound, guarantee list and test names above are taken from
`docs/DESIGN-F7-producer-slots.md`, `src/chain.cpp`, `include/taz/chain.hpp`,
`tools/taznode/main.cpp`, `tests/test_producer_slots.cpp` and
`tests/test_node_producer_slots.cpp` at this commit. Anything not exercised by the named tests
is marked not verified rather than assumed.
