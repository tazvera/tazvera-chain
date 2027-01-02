# Tazvera Chain — architecture, part 34 of 100: block sync exchange

This is the thirty-fourth of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 11 covered the network framing and deadlines; part 13 the node program; part
15 the mempool and transaction relay; part 6 fork choice; and part 10 gossip rules. This part
follows one peer conversation in `taznode`: how two nodes compare their chains, move missing
blocks in bounded batches, resolve a same-height fork, and exchange relayed transactions. It
also describes the network/chain split made for future peer threads.

## Where it lives

Almost all of the block exchange is in `tools/taznode/main.cpp` inside the serve or
connect loop, as lambdas built around `handle_peer()`. The transaction relay half is a
library module in `include/taz/tx_relay.hpp` and `src/tx_relay.cpp`, and its read and apply
halves were split in commit `f485312` (node threading, step 2). The sync split is also in
`main.cpp`: `sync_block_text()`, `send_blocks()`, `read_sync_block()`,
`apply_sync_block()` and `receive_blocks()` are separate lambdas, but `receive_blocks()`
still interleaves the read and apply per block exactly as before.

| File | What it holds |
|---|---|
| `tools/taznode/main.cpp` | `handle_peer()`, sync lambdas, fork exchange, relay/consensus hooks, `GlobalSyncBudget` |
| `include/taz/tx_relay.hpp` | `TxRelayState`, `TxRelayStats`, `TxRelayReadResult`, send/encode/filter and the split read/apply declarations |
| `src/tx_relay.cpp` | relay wire encoding, filtering, read, apply and the combined wrapper |
| `include/taz/peer_limits.hpp`, `src/peer_limits.cpp` | `GlobalSyncBudget` implementation |
| `include/taz/net.hpp` | message types and wire payload limits |

## Constants and budgets

| Constant | Value | Where and what it bounds |
|---|---|---|
| `kMaxBlocksPerSync` | `200` | one sync exchange in either direction; the next connection or poll continues |
| `kSyncTimeBudget` | `60 s` | absolute deadline covering one `receive_blocks()` batch, passed into every read |
| `kSyncByteBudget` | `4 MiB` | per-exchange received byte budget, checked after each block is accepted |
| `kMaxPayloadBytes` | `8 MiB` | one network payload; `sync_block_text()` refuses a block whose JSON exceeds it |
| `GlobalSyncBudget` default bytes | `32 MiB` | process-wide inbound block bytes per 60-second window |
| `GlobalSyncBudget` default blocks | `800` | process-wide inbound block-work units per 60-second window; node CLI sets it from `--sync-budget-blocks` (`1..1,000,000`) |
| `kMsgBlocks` / `kMsgWant` / `kMsgNoBlock` | `3` / `4` / `5` | one block JSON / ask for a tip by height / refusal or "I do not have that block" |
| `kTxRelayMaxTransactions` | `16` | transactions in one relay batch |
| `kMaxTxRelayMessageBytes` (`kTxRelayMaxBytes`) | `64 KiB` | one relay message |
| `kTxRelayMaxTransactionBytes` | `8 KiB` | one transaction's JSON inside a relay batch |
| `kTxRelayRememberedIds` | `4096` | seen transaction ids remembered for duplicate/origin suppression |
| `kTxRelayMaxOriginEntries` | `65536` | remembered (transaction, origin peer) pairs |
| `kTxRelayMaxTrackedPeers` | `256` | per-peer send cursors |

The global budget is created once per node process and shared by every peer session. The
default block count is `800`, and `--sync-budget-blocks` changes the block-work limit while
leaving the `32 MiB` byte window and `60 s` window at their defaults. `GlobalSyncBudget`
refuses a consume that would exceed either counter and resets both when the window has
elapsed. The node's `--sync-budget-blocks` argument accepts decimal `1..1,000,000`; invalid
values and repeated flags are usage errors.

## One peer conversation

`handle_peer(sock, we_speak_first, deadline, peer_id)` begins with the hello/identity
exchange from part 20: strict identity mode uses `exchange_authenticated_hello()`, while
optional mode runs the ordinary hello exchange plus the connection-bound auth message and
verifies any proof present. The allowlist check runs only after a verified identity; an
anonymous peer is refused under `--require-identity`. The accepter sends `kMsgAccept` and
the connector waits for it, so a refusal that happened during authentication is visible to
the connector. Authenticated peers are charged to the authenticated sync-attempt limiter
(or the higher consensus limiter for a validator peer). The node then prints the peer's
chain id, protocol version, height and genesis commitment.

Both sides now have the same two hellos, so the branch is symmetric:

1. **Same height and same tip hash.** Print `already in sync at height N; nothing to send`,
   then run transaction relay and, between validator peers, the consensus exchange.
2. **Local height greater than peer height.** `send_blocks(sock, theirs.best_height, ours.best_height)`,
   then relay/consensus.
3. **Peer height greater than local height.** `receive_blocks(sock, theirs.best_height - chain.height())`,
   then relay/consensus.
4. **Same height, different tip.** Run the fork exchange (below). A successfully resolved
   fork (kept or taken) proceeds to relay/consensus; an unattachable tip is refused.

The hello height is not used as a work budget. A peer that is more than 200 blocks ahead is
still served, one bounded batch per exchange; the node that is behind saves what it received
and catches up on later connections (`--peer ... --every ...` reconnects). A test covers a
node catching up across six sessions to a chain 1,001 blocks ahead.

## Sending and receiving blocks

**`sync_block_text(wanted)`** is the chain side of sending: it looks up block `wanted` at
index `wanted` (blocks are stored in height order), serializes it with `block_to_json()`,
and refuses if the JSON exceeds `kMaxPayloadBytes` or the block is missing. It never touches
the socket.

**`send_blocks(sock, from_height, announced)`** computes `missing = announced - from_height`,
sends `min(missing, 200)` blocks starting at `from_height + 1`, each as a `kMsgBlocks`
message. `announced` is the height this node put in its hello, not the current height: if
the node produced a block between the hello and the send, using the new height would add a
message the receiving side is not expecting and desynchronize the stream. It prints how
many blocks it sent and, when more remain, how many are left for the next sync. If the peer's
height is above the announced height it logs that and returns true without sending.

**`read_sync_block(sock, deadline)`** is the network side of receiving: it reads one message
with the supplied absolute deadline, requires type `kMsgBlocks`, charges
`global_sync_budget.consume(payload.size())`, and parses the payload with
`parse_block_text()`. It returns the block and the wire byte count; it never touches the
chain or a lock. A wrong message type, exhausted budget, read error or parse failure stops
the receive with a logged reason.

**`apply_sync_block(block)`** is the chain side of receiving: it takes the chain write lock
and calls `chain.accept_block(block, now_seconds() + chain.max_future_seconds())`. A block
whose timestamp is beyond the node's future allowance is refused (`"too far in the future"`),
which prevents a peer from freezing the chain by sending an `INT64_MAX` timestamp.

**`receive_blocks(sock, expected)`** computes `wanted = min(expected, 200)`, sets one
absolute 60-second deadline and a 4 MiB byte counter, then loops: read a block, add its wire
bytes, apply it, and stop on any read/apply failure. The byte budget is checked **after** the
block is accepted; an accepted block larger than 4 MiB (up to the 8 MiB payload bound) is
kept and then stops the round, so a legal oversized block can still sync. If at least one
block was added, the node saves the chain before returning (saving failure prints the error
and exits `3` rather than running ahead of the file) and prunes the mempool. The next round
continues from the new height.

## Fork exchange

When both nodes are at the same height but their tip hashes differ, both run the same four
steps under one absolute 60-second deadline:

1. Each sends `kMsgWant` with its decimal height.
2. Each reads the peer's `kMsgWant`.
3. Each sends its tip block as `kMsgBlocks`.
4. Each reads the peer's tip block; `kMsgNoBlock` means the peer has no block at that height
   and the local node keeps its chain.

Before parsing the received tip, the node charges the global sync budget with the payload
size and `fork_replay_blocks = chain.height()` block-work units, because comparing the fork
replays the local prefix. The candidate is a copy of the local chain, truncated by
`truncate_to(chain.height() - 1)` and extended with the peer's tip through `accept_block()`
using the same future-timestamp bound. If the peer's tip does not attach to the local
history, the node refuses with `"refusing unrepaired deep fork: cannot attach peer tip to our
history: <error>"`; it does not report a successful sync while staying on a divergent chain.
This node handles a one-block fork at equal height and refuses deeper reorganisation; there
is no common-ancestor reorg implementation yet.

`choose_chain(local, candidate)` makes the deterministic tie-break decision. If it is not
`TakeTheirs`, the node prints the fork reason and keeps its chain, then proceeds to
relay/consensus. If it is `TakeTheirs`, the node saves the candidate first (failure exits
`3`), remembers the abandoned tip's transactions, swaps the chain under the write lock,
prunes the mempool, and resubmits the abandoned block's transactions into the pool
(`pool.resubmit()` against the new chain state), printing how many returned. It then prints
the new tip hash and proceeds to relay/consensus.

## Transaction relay and its split units

After the sync decision (including "already in sync" and a resolved fork), the connector
calls `send_tx_relay_batch()` with a snapshot of its pending pool; the accepter calls
`receive_tx_relay_batch()`. Between two validator peers that have proved their keys, the
same hook also runs the consensus exchange (bounded to 256 messages and a 10-second
deadline; see part 7).

The relay module now exposes the two halves separately:

- **`read_tx_relay_batch(transport, transactions, rejected, error, deadline)`** is the
  network read. It clears its outputs, defaults an absent deadline to 3 seconds from now,
  receives one message, and returns a `TxRelayReadResult`:
  - `Batch`: a header with magic `TXR1`, a big-endian `uint16_t` count at bytes 4-5, then
    `count` items each as a big-endian `uint32_t` byte length followed by that transaction's
    JSON. `count` is at most `16`; each item length is nonzero, at most `8 KiB`, and within
    the payload; trailing bytes fail. Items that fail `parse_transaction_text()` are counted
    in `rejected` and skipped; readable items are appended to `transactions`.
  - `Ignore`: the message type is not `kMsgTxRelay`, or the peer timed out, closed the
    connection, or exceeded the exchange time while answering (the three exact receive
    errors treated as harmless).
  - `Failed`: another receive error, or a payload that is shorter than 6 bytes, longer than
    `kTxRelayMaxBytes`, lacks the `TXR1` magic, has too many items, a bad item length, or
    trailing bytes. The header/size failure uses
    `"invalid transaction relay batch header or size"`.
  The read touches the socket and parser only, never the chain, pool or a lock.
- **`apply_tx_relay_batch(chain, pool, chain_lock, pool_lock, state, peer_id, transactions, stats)`**
  is the chain work. It takes the chain shared lock, then the pool lock, and for each
  transaction: if the txid is already remembered in `TxRelayState`, it records this peer as
  an origin and counts a duplicate; otherwise it calls `pool.submit()` against the current
  chain state and height. Accepted transactions are remembered and counted; a duplicate
  from the pool is remembered and counted as a duplicate; other refusals count as rejected.
  It touches no socket and has no deadline.
- **`receive_tx_relay_batch()`** remains the one-call wrapper: reset stats, read once,
  return false on `Failed`, return true without applying on `Ignore`, otherwise add the
  parse-rejected count to `stats.rejected`, apply the batch, and return true.

On the send side, `filter_tx_relay_for_peer()` starts after the peer's last successful send
cursor when that transaction is still pending, otherwise at the beginning; skips
transactions known to have come from that peer, skips transactions whose JSON is empty or
over `8 KiB`, and fills up to 16 transactions or the 64 KiB message cap. `encode_tx_relay_batch()`
writes the `TXR1` frame and clears the payload on failure. `send_tx_relay_batch()` filters,
encodes, sends `kMsgTxRelay`, and advances the cursor to the last selected txid when the
batch is nonempty. The cursor rotation lets later pool entries be sent while the receiver's
txid cache makes retransmission safe. `TxRelayState` remembers up to 4,096 txids, 65,536
origin entries and 256 per-peer cursors.

`receive_tx_relay_batch()`'s old combined behaviour is unchanged by the split, and the sync
lambdas still run the same interleaving as before. The split is preparation for peer
threads, not a new network protocol.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_tx_relay.cpp` | two real sockets exchange signed transactions; batch rotation and limits; duplicates and origin suppression; bad signature/expired transaction refused by the receiver; both payload ceilings; unknown message type ignored; plus five split-unit tests: a valid read leaves the pool untouched until applied, applying the same batch again is a duplicate, a foreign message is `Ignore`, a bad `TXR2` header is `Failed` with the exact sentence, and one unreadable item is counted while a readable item is kept |
| `tests/test_hardening91.cpp` | worst-case legal block fits and too-large announced length is refused (`H3`); 1,001-block catch-up over six bounded sessions (`F1`); future timestamp refused (`N1`); 150-transfer block syncs (`N2`); block larger than the 4 MiB byte budget is accepted then stops the round (`N3`); transfer plus peer mode rejected (`N4`); identity-required peer refusal (`N5`); serve timeout (`N6`); deep fork is refused rather than reported as success (`F5`) |
| `tests/test_node_connect_to.cpp` | old bare-port and new address:port peer forms both sync from a node on `127.0.0.1` |
| `tests/test_node_tls.cpp` | two `taznode` processes sync over mutual TLS |
| `tests/test_node_consensus.cpp` | nodes that miss consensus rounds catch up by block sync and continue from the synced height |

## Boundaries and observations

- **One peer at a time.** The serve loop still accepts and runs one peer exchange at a
  time, and the split units are still called inline from that loop. No peer threads or core
  queue use are wired in yet (part 33 is the queue foundation).
- **Bounded does not mean healthy by itself.** A 200-block batch, a 60-second deadline and
  a 4 MiB per-exchange byte budget bound one exchange; the process-wide `GlobalSyncBudget`
  (32 MiB and the configurable block-work limit per 60 seconds) bounds aggregate inbound
  block work across sessions. The per-exchange byte check after acceptance is deliberate:
  checking before acceptance made a legal block larger than 4 MiB unsyncable.
- **Deep forks are not repaired.** Only a same-height, one-block fork is compared and
  adopted. A peer whose tip cannot attach to the local history is refused with an explicit
  message; there is no common-ancestor reorganisation.
- **The hello height is advisory, not a per-peer work cap.** Direction and the announced
  send count come from the two hellos; work is bounded by the batch size and budgets, not
  by refusing a peer whose total height is far ahead.
- **Relay reads and chain work are separate, but the node still runs them back to back.**
  The split makes the boundary ready for the core request queue; the wire format (`TXR1`),
  limits, exit codes and logged failures are unchanged.
- **A `Failed` relay header is a protocol failure; a timeout or foreign message is
  `Ignore`.** The combined wrapper preserves the previous behaviour: ignored messages
  return true and apply nothing; failed messages return false.

The exchange flow, constants, budget checks, fork steps, relay split, wire rules and test
claims above are taken from `tools/taznode/main.cpp`, `include/taz/tx_relay.hpp`,
`src/tx_relay.cpp`, `include/taz/peer_limits.hpp`, `src/peer_limits.cpp`,
`include/taz/net.hpp`, `tests/test_tx_relay.cpp`, `tests/test_hardening91.cpp`,
`tests/test_node_connect_to.cpp`, `tests/test_node_tls.cpp` and
`tests/test_node_consensus.cpp` at this commit. Anything not exercised by the named tests
is marked not verified rather than assumed.
