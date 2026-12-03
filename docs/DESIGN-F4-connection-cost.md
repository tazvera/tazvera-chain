# F4 — Connection/sync cost limits (design only)

## Scope and current-main finding

Reviewed against main at `28d790b`.

**Current behavior:** the node has a block-based sync path, not the old whole-chain transfer path. It compares peer height and tip hash, skips transfer when the tip matches, and otherwise exchanges bounded batches (up to 200 blocks per batch). Receive work is bounded by a 60-second deadline and 4 MiB byte budget; each received block is parsed and validated against the local chain. These are useful per-sync work limits, but they are not connection/request rate limits. The CLI now supports remote IPv4 dialing with `--peer <address>:<port>`; the legacy `--peer <port>` form still dials `127.0.0.1:<port>`. Remote dialing does not itself prove cross-machine sync/TLS readiness; that requires a recorded two-machine test.

**Still open (F4):** inbound per-source attempt throttling, outbound retry backoff, and a bounded post-authentication per-identity inbound session budget are implemented. Global work budgets and redundant-sync cooldown remain open. Repeated attempts from distributed identities can still consume bounded work repeatedly, and identity budgets are process-local rather than network-wide. This document is a design proposal for the remaining resource-abuse controls, not a claim that all F4 protections exist.

## Implemented first slice — inbound attempt throttle

The node now applies the following hard-coded limits to inbound `--listen` and `--serve` connections before starting the peer protocol:

- At most 12 accepted connection attempts per source IPv4 address in a 60-second window.
- Three failed handshake/sync exchanges from one source trigger a 30-second cooldown.
- The in-memory source table is capped at 1,024 entries; when full, expired entries are pruned and new unknown sources are refused if no safe slot is available.
- The current server accepts and processes peers serially, so at most one handshake/sync exchange is active in the process.

The inbound throttle, outbound retry backoff, and authenticated-identity budget are deliberately partial F4 slices. They do not provide a global CPU/byte budget or redundant-tip cooldown. The server currently processes accepted peers serially, so active inbound handshake/sync concurrency is one per process; that is not a process-wide budget across multiple node instances. IP-based throttling can affect multiple honest nodes behind one NAT and can be bypassed by distributed source addresses. These limits must be measured and revisited before public testnet use.

## Threat and invariants

A remote peer must not be able to multiply CPU, memory, or disk work by reconnecting, retrying sync, or advertising a long chain. Limits must be enforced before expensive JSON parsing, chain replay, or state-root recomputation. An authenticated key proves control of that key; it does not make the peer trusted.

## Options

| Option | Benefit | Cost / limitation |
|---|---|---|
| Per-source connection token bucket, with a global accept cap | Cheaply limits reconnect floods before identity proof | IP is not a stable identity; NAT can group honest peers and source addresses can vary |
| Per-authenticated-peer connection and sync-attempt budget | Stops one identity repeatedly requesting expensive work | Must authenticate first; Sybil peers can create many keys unless a global/IP cap also exists |
| Cooldown/backoff after failed or redundant sync | Avoids repeated parsing of the same unchanged peer tip | Can delay recovery after a peer's chain genuinely advances; state must expire safely |
| Advertised known tip: height + tip hash + genesis pin; compare before sync | Same tip means no full sync; same known prefix can request only missing blocks | Metadata is untrusted until checked; fork handling and incremental validation are more complex |
| Hard byte, block-count, parse-time, and total-work budgets | Bounds worst-case memory/CPU independent of peer identity | Requires careful limits so valid large blocks/chains are not rejected |
| Cache validated chain/tip results | Avoids repeating identical work | Cache invalidation, storage, and hash-key correctness become security-sensitive |

## Recommendation for the remaining F4 work

The existing tip comparison, bounded block batches, receive deadline/byte budget, per-block validation, inbound IP throttle, and outbound exponential retry backoff should be retained. Add layered connection/request controls, not a single per-peer limit:

1. **Before authentication:** global concurrent-handshake cap, per-source-IP token bucket, bounded frame/stream sizes, and a single absolute handshake deadline. Keep the current pre-allocation length checks.
2. **After authenticated hello:** maintain a bounded per-identity connection/sync budget plus a global sync-work budget. Charge an attempt before parsing; impose a cooldown for failed or unchanged-tip requests.
3. **Tip-first protocol:** exchange chain ID/genesis pin, height, and tip hash in a bounded authenticated status message. If the known tip matches, do no chain replay. If it differs, request bounded missing blocks (or a bounded checkpoint/snapshot format only after it has its own validation design). Validate each received block once against the local tip; never trust a peer's claimed height/hash as proof.
4. **Bound work:** cap outstanding syncs, response bytes, blocks per batch, and total validation work/time. Reject over-budget requests before allocating or replaying a chain. Make limits configurable only within safe hard ceilings.
5. **Outbound retry backoff (implemented):** `--every` is the minimum retry interval. After consecutive failed `--peer` rounds, the delay is `base × 2^(failures−1)`, capped at 300 seconds (never below the configured base). A successful round resets the failure count and returns to the base interval. `--retries` still limits consecutive failed rounds; `--retries 0` keeps retrying. This reduces repeated connection attempts but does not replace per-identity or global budgets.
6. **Observability:** expose counters for rejected connections, redundant syncs, bytes, blocks validated, and budget exhaustion; avoid logging private keys or full sensitive payloads.

### Tests required before the remaining F4 work is accepted

- Repeated connections from one source hit the rate limit; another source still connects.
- Many source addresses cannot exceed the global handshake/concurrency cap.
- One authenticated identity cannot exceed its sync-attempt budget; budget resets after the documented window.
- Invalid/unauthed identity cannot consume the post-auth sync budget or start chain verification.
- Same genesis + same height + same tip triggers zero full-chain replay and zero block requests.
- Same tip with a peer lying about height, or same height with a different tip, never skips validation.
- Incremental sync validates every block once, rejects bad predecessor/hash/state root, and does not mutate state on rejection.
- Oversized frame, oversized logical message, too many blocks, slow-trickle peer, timeout, and exhausted-work budget fail boundedly without unbounded allocation.
- Reconnect/retry storms keep CPU, memory, file writes, and active sockets within configured ceilings.
- Two peers advertising different forks are handled deterministically; invalid chain/genesis is rejected before expensive replay.
- Regression: valid maximum-sized block and legitimate catch-up sync still succeed.

**Not a consensus change:** these are connection/sync resource controls only. The sync/fork behavior must preserve the existing chain-validation rules.


## Implemented second slice — authenticated peer sync-attempt budget

Inbound sessions that pass the connection-bound identity proof and the configured allowlist are charged to a bounded per-identity attempt table before the node confirms the session or begins sync:

- Default: at most 4 inbound sessions per authenticated identity per 60-second window.
- The budget is charged even when the peer advertises the exact current tip; repeated no-op sessions are still connection/sync work.
- The table holds at most 1,024 identities. Stale entries become eligible for eviction after one window.
- Empty/anonymous identities are not admitted to this table; anonymous peers continue through the pre-authentication IPv4 limiter.
- A rejected session receives the existing kMsgNoBlock refusal before the normal accept confirmation.

This is an additional per-process layer after authentication. It does not replace the source-IP limiter, does not limit distinct Sybil identities, and is now complemented by a process-wide CPU/byte budget. The default is currently fixed in code rather than operator-configurable.

Tests cover per-identity limits, independent identities, window reset, empty identities, and bounded stale-entry eviction.


## Implemented third slice — process-wide inbound sync-work budget

The node now shares one inbound work budget across all peer sessions handled by that process. It is not reset when a new peer connects:

- At most 32 MiB of inbound block payloads are admitted for parsing/validation in each 60-second window.
- At most 800 block-validation units are admitted in the same window.
- Each received block consumes its payload bytes and one validation unit before parsing or chain acceptance.
- Same-height fork comparison also charges the received tip payload and the local history replay/validation work before doing that work.
- A rejected charge is atomic: neither counter is partially consumed. The peer session is refused and can retry after the window resets.
- The existing per-session 60-second deadline and 4 MiB receive budget remain in place; the global cap adds a process-wide ceiling across repeated or distributed peer sessions.

The budget is process-local and fixed in code. It is not a network-wide Sybil defense, does not coordinate separate node processes, and does not claim to cap all CPU work outside inbound sync validation. Defaults need measurement on representative hardware before public testnet use.

Unit tests cover byte and block ceilings, atomic rejection, oversized payloads, and window reset.
