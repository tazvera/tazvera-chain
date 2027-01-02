# Tazvera Chain — architecture, part 15 of 100: the mempool and transaction relay

This is the fifteenth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 2 is the transaction, part 3 the state it is validated against, part 10 the gossip
rules that say who may relay what, and part 14 the HTTP door (`POST /tx`) that feeds this pool.
This part is the room called "the mempool and the relay".

## Two small files with one job each

| File | Lines | What it is |
|---|---|---|
| `include/taz/mempool.hpp`, `src/mempool.cpp` | 69 + 170 | the local transaction queue for block building |
| `include/taz/tx_relay.hpp`, `src/tx_relay.cpp` | — + 163 | the seen-list, origin map and per-peer send cursors for relaying transactions to peers |

The mempool's own header says what it is not: "Local transaction queue for block building.
Not a network gossip protocol." The relay state is bookkeeping for the gossip rules; the rules
themselves are part 10.

## The mempool

### Capacity

| Constant | Default | Meaning |
|---|---|---|
| `max_capacity` | 10 000 | transactions in all |
| `max_per_sender` | 64 | transactions from one sender |

The API's constants are smaller on purpose (`kApiMaxPending = 1000`,
`kApiMaxPendingPerSender = 16`, part 14): a node that builds blocks carries the larger pool;
the HTTP door admits less.

### Submission and the refusal taxonomy

`submit(tx, state, current_height, error, why)` validates the transaction against the state
**after applying the already-pooled transactions in order**, so nonces line up the way a block
builder will actually apply them. Every refusal sets a machine-readable reason for callers
that must answer differently (the HTTP API maps them to status codes, part 14):

| `Reject` | Meaning |
|---|---|
| `Invalid` | the transaction itself is wrong: signature, nonce, balance, fee, chain id, shape |
| `Duplicate` | already in the pool (`seen_` holds the txid) |
| `Full` | the pool is at `max_capacity` |
| `SenderLimit` | this sender is at `max_per_sender` |
| `Expired` | `expiry_height != 0` and `current_height > expiry_height` |

The other refusals are about the pool, not the transaction; `Invalid` is about the
transaction itself.

### Selection, pending information, housekeeping

- `select(state, current_height, limit)` returns the transactions that still apply cleanly, in
  pool order, up to `limit` — a block builder takes exactly this.
- `pending_for(who, state, current_height)` returns `PendingInfo{pending, next_nonce}`: how
  many of the sender's transactions are waiting and the nonce the next one must carry (the
  account nonce after every pending transaction that still applies has been applied, in pool
  order). This is what a wallet needs before signing.
- `remove_included(included)` drops what a new block carried.
- `drop_expired(current_height)` drops transactions past their `expiry_height`.
- `prune_stale(state, current_height)` removes entries that can no longer apply (a nonce used
  by another transaction, the balance gone, a guardian vote too late); call it after every
  accepted block so dead entries cannot fill the pool. Returns the number removed.
- `resubmit(txs, state, current_height)` puts a lost fork's transactions back: each goes
  through `submit()` against the new chain's state, in order, so only ones that still apply —
  and are not duplicates — are kept. Returns how many were put back.

Two compatibility aliases remain for older notes: `add(...)` forwards to `submit(...)`; and
`get_pending(limit)` returns a prefix without state — the header says callers should prefer
`select`.

## The relay state

`TxRelayState` (in `include/taz/tx_relay.hpp`) is what a node keeps so it relays every
transaction once, does not echo a transaction back to the peer it came from, and can resume
where it left off with each peer:

| Constant | Value | Meaning |
|---|---|---|
| `kTxRelayMaxTransactions` | 16 | transactions per relay message |
| `kTxRelayMaxTransactionBytes` | 8 × 1024 | one transaction's JSON in a relay message (the API's own body cap, part 14) |
| `kTxRelayMaxBytes` | `kMaxTxRelayMessageBytes` | the message cap (part 10's message budget) |
| `kTxRelayRememberedIds` | 4 096 | how many txids the seen-list remembers (FIFO eviction) |
| `kTxRelayMaxOriginEntries` | 65 536 | how many (txid → peer) origin entries are kept |
| `kTxRelayMaxTrackedPeers` | 256 | how many peers get their own send cursor |

The API, in order: `was_seen(id)` — already relayed; `came_from(id, peer_id)` — this peer sent
it, so do not send it back; `remember(id, peer_id)` — insert into the seen set and the FIFO,
record the origin, evict the oldest beyond the caps; `send_cursor(peer_id, id)` — where the
next batch to that peer starts. Batches are length-prefixed frames (`put_u16`/`put_u32` in
`src/tx_relay.cpp`): a transaction count, then per transaction a length and the export JSON
(`export.hpp`), skipping any transaction whose JSON is empty or over
`kTxRelayMaxTransactionBytes` or would push the batch past `kTxRelayMaxBytes`.
`TxRelayStats{accepted, duplicates, rejected}` says what a delivered batch did.

## How the pieces meet

1. A signed transaction arrives (`POST /tx`, part 14) or is built by the node (part 13) and
   goes through `submit()`.
2. A block builder calls `select()` and puts the result into a block (part 4).
3. When the block is accepted, `remove_included()` and `prune_stale()` clean the pool.
4. When a fork wins instead, `resubmit()` puts the lost block's transactions back.
5. In parallel, the relay state feeds each peer up to 16 transactions per message, never
   echoing one back, under the gossip admission rules of part 10.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_mempool.cpp` | submission order, refusals, select, pending, prune, resubmit |
| `tests/test_tx_relay.cpp` | seen-list eviction, origin echo-prevention, cursors, batch framing |

## Boundaries and observations

- **The pool is memory only.** Nothing in `mempool.cpp` touches the disk; a restart loses the
  pool, and the safety store (part 12) is the only durable consensus-adjacent file.
- **No fee ordering.** `select()` returns pool order, not a fee-sorted order; a block builder
  takes transactions in the order they arrived.
- **`get_pending` is a blunt alias.** Without state it cannot skip transactions that stopped
  applying; the header itself says callers should prefer `select`.
- **Relay batches carry export JSON.** The relay reuses the export serializer (part 17) rather
  than a binary transaction encoding; the message budget of part 10 bounds the batch, not the
  pool.
- **The API pools less than the node.** A block-building node can hold 10 000; through
  `POST /tx` only 1 000 (16 per sender) are admitted (part 14's constants).

The constants, function contracts, refusal names and caps above are taken from
`include/taz/mempool.hpp`, `src/mempool.cpp`, `include/taz/tx_relay.hpp`, `src/tx_relay.cpp`,
`include/taz/api.hpp` and `tests/test_mempool.cpp`, `tests/test_tx_relay.cpp` at this commit.
Anything not exercised by the named tests is marked not verified rather than assumed.
