# Tazvera Chain — architecture, part 21 of 100: peer limits and rate limiting

This is the twenty-first of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 20 is the handshake that proves who a peer is; part 13 the flags that start the
node's listening modes. This part is the room called "peer limits and rate limiting":
`include/taz/peer_limits.hpp` (110 lines) and `src/peer_limits.cpp` (155 lines) — the bounded
accounting that decides which connection attempts and sync attempts a node accepts, from whom,
and how often.

## Three limiters, one file

| Piece | What it bounds |
|---|---|
| `outbound_retry_delay_seconds(base, failures, max)` | the node's own outbound `--peer` polling after failures |
| `PeerRateLimiter` | inbound connection attempts, tracked by source |
| `AuthenticatedPeerSyncLimiter` | sync attempts by proven identity, after the handshake |

The design separates the two inbound limiters on purpose: an anonymous peer is bounded by its
source (IP:port string), a proven identity is bounded per key — and per the header, anonymous
peers remain covered by the source-IP limiter even after authentication.

## Outbound retry delay

`outbound_retry_delay_seconds` is the delay before the next outbound `--peer` poll after a
consecutive failed round: the first failure waits `base_seconds`, later failures double, up to
`max_seconds` (default 300). A base interval above the cap is preserved; a zero base returns
zero. This is the function behind part 13's `--every` and `--retries` wording ("failures back
off to 300 s (or the base if higher)").

## PeerRateLimiter: inbound attempts by source

Call `allow(source)` immediately after `accept()`, then `record_result(source, success)` after
the bounded handshake/sync completes. The default `Config`:

| Field | Default | Meaning |
|---|---|---|
| `max_attempts_per_window` | 12 | connection attempts per source per window |
| `window` | 60 s | the rolling window length |
| `failures_before_cooldown` | 3 | consecutive failed rounds before the source is blocked |
| `failure_cooldown` | 30 s | how long a blocked source stays blocked |
| `max_tracked_sources` | 1024 | how many sources are remembered (bounded memory) |

Each `Entry` keeps `window_started`, `blocked_until`, `last_seen`, `attempts` and
`consecutive_failures`. The window rolls when `now - window_started >= window`; the cooldown
lifts when `blocked_until <= now`; a source that has been silent for at least
`max(window, failure_cooldown)` is pruned. Degenerate configs are clamped (`0` attempts
becomes `1`; a negative cooldown becomes zero), so a mis-typed flag cannot switch the limiter
off. The node wires this limiter for the consensus dial-in path with
`max_attempts_per_window = 600` and `failures_before_cooldown = 50` (part 13's
`--consensus-peer` accepts validators that legitimately reconnect often).

## AuthenticatedPeerSyncLimiter: sync attempts by identity

After the handshake proves a key (part 20), sync attempts are budgeted per identity:

| Field | Default | Meaning |
|---|---|---|
| `max_attempts_per_window` | 4 | sync attempts per identity per window |
| `window` | 60 s | the window length |
| `max_tracked_identities` | 1024 | how many identities are remembered |

The node sets `max_attempts_per_window = 600` for its validator peers, the same reasoning as
above. The shape mirrors `PeerRateLimiter` (allow, record, prune, bounded tracking), so the
auditing story is the same for both.

## The sync budget: blocks, not connections

One more bound lives in the node rather than this file: `--sync-budget-blocks <n>` (default
800, range 1..1 000 000, given twice is a usage error) is the process-wide inbound sync
block-work budget per 60 s — how many blocks a syncing peer may make the node process in one
minute, regardless of connection count. Connections are metered here; the work those
connections may cause is metered there.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_peer_limits.cpp` | window rolling, refusal at the cap, cooldown and lift, pruning, the outbound delay doubling and caps |

The node-level wiring (which limiter sees which connection) is exercised by the node tests of
part 13 (`test_node_connect_to.cpp`, `test_node_consensus.cpp`).

## Boundaries and observations

- **Source strings are the limiter's key.** An anonymous peer is bounded by whatever source
  string the transport passes (today the peer address); a peer that can change its source
  address starts a fresh budget — identity (part 20) is the answer, and the authenticated
  limiter exists for exactly that.
- **Limits are per process, not shared.** There is no cross-node or cross-restart memory; the
  counters start empty with the process.
- **The default posture is permissive for validators.** The consensus-path configs (600
  attempts per minute, 50 failures before cooldown, 600 for authenticated sync) are much
  looser than the defaults, because four validators legitimately reconnect; the strict
  defaults protect the anonymous front door.
- **Pruning is bounded.** Both limiters cap tracked entries (1024 sources / 1024 identities),
  so a flood of distinct sources cannot grow memory without limit; eviction order is
  retention-based (`max(window, failure_cooldown)` silence).

The configs, defaults, clamps, field lists and test names above are taken from
`include/taz/peer_limits.hpp`, `src/peer_limits.cpp`, `tools/taznode/main.cpp` and
`tests/test_peer_limits.cpp` at this commit. Anything not exercised by the named tests is
marked not verified rather than assumed.
