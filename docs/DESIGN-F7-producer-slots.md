# F7 — Producer slot skipping: implementation and limits

## Status

F7 slot skipping is implemented in the chain core and node CLI. It is not a consensus/finality protocol and does not guarantee progress if no eligible configured producer is online.

Relevant implementation and tests:
- `src/chain.cpp` — producer selection, genesis commitment, and validation.
- `include/taz/chain.hpp` — slot configuration and producer-selection API.
- `tools/taznode/main.cpp` — `--init-genesis --producers <a,b,...> --slot-seconds <n>` and timed block production.
- `tests/test_producer_slots.cpp` — deterministic schedule, boundaries, skipped slots, legacy behavior, and tamper/refusal cases.
- `tests/test_node_producer_slots.cpp` — process-level test proving a later configured producer can take over after a missed turn.

## Protocol rule implemented

The producer list and nonzero `slot_seconds` value are committed into genesis. A slot-enabled chain requires a non-empty producer list and `slot_seconds` in the supported range 4 through 86,400 seconds. The commitment uses the V4 genesis domain when slots are enabled. A chain with `slot_seconds == 0` retains the legacy V2/V3 commitment and height-based round-robin behavior.

There is no separate slot-number field in a block. The block timestamp is already covered by the block hash and producer signature. For a candidate block:
1. The base producer index is `(height - 1) % producer_count`.
2. For blocks after height 1, if the candidate timestamp is later than the parent timestamp, calculate `skips = floor((candidate_timestamp - parent_timestamp) / slot_seconds)`.
3. The expected producer index is `(base_index + skips) % producer_count`.
4. The candidate must still extend the exact parent, have a strictly increasing timestamp, carry the expected producer identity/signature, and pass normal block/transaction/state validation.

The first block cannot skip a producer because genesis has no real parent timestamp. Every full slot interval between the parent and candidate timestamp advances the producer turn; multiple elapsed intervals can skip multiple turns. The height-based turn remains the starting point for each block.

## Timestamp bound

With slots disabled, the chain's default future-timestamp allowance is 120 seconds. With slots enabled, it is `min(120, slot_seconds / 4)` seconds. The node uses this bound when validating locally produced and received blocks. This limits how far a producer can advance its timestamp relative to the local clock; it is not a network-wide clock synchronization protocol.

## Legacy compatibility

- Existing chains with no slot configuration retain their previous genesis commitment and round-robin producer selection.
- Slot-enabled chains commit the slot duration into genesis and must be opened by software that understands the V4 commitment and slot rule.
- Do not reinterpret an old chain as slot-enabled. Creating a slot-enabled chain is an explicit genesis-level protocol choice.

## What F7 does and does not guarantee

**It does:** allow the next eligible configured producer to create a block after one or more full slot intervals have elapsed since the parent, so a silent producer does not permanently hold the next turn.

**It does not:**
- start another producer process or transfer keys automatically;
- guarantee progress if the eligible producer is offline, unavailable, or unwilling to produce;
- prevent competing valid blocks. Same-height chains with different tip hashes use the deterministic smaller-tip-hash choice in `choose_chain`; this is an agreement rule, not Byzantine consensus or finality. Deep forks that cannot attach to the local history are refused.
- provide a globally synchronized clock or a separate protocol slot number;
- prove multi-machine liveness or production safety merely because local tests pass.

The node still needs a live producer key belonging to the committed producer list. The producer must choose a timestamp that passes the chain's strict-increase and future-time checks. Slot skipping is a liveness mechanism within the configured schedule, not a complete fault-tolerant consensus design.

## Tests required/available

The current test suite covers:
- legacy chains with `slot_seconds == 0` retain their commitment and schedule;
- slot duration is included in the genesis commitment and invalid ranges/no-producer configurations are rejected;
- schedule wraparound, first-block behavior, exact slot boundaries, early skip rejection, late skipped-producer rejection, and multi-slot gaps;
- wrong producer, timestamp regression, and rejected-block state immutability;
- timestamp arithmetic near integer extremes;
- save/load/export behavior and deterministic expected-producer selection;
- a process-level node test in which a later configured producer produces after the earlier producer's slot has elapsed;
- a legacy process-level case that remains on the original producer turn when slots are disabled.

These tests establish the implemented local rule, including deterministic same-height fork choice. They do not establish multi-machine consensus, finality, deep-fork reorganization, or production-grade producer availability.

## Remaining work

1. Run and record a real multi-machine test with more than one configured producer, including clock-skew and offline-producer cases.
2. Define a separate consensus/finality protocol before any public testnet or real-value deployment.
3. Document the operator procedure for distributing producer keys and keeping producer processes available without sharing private keys.
