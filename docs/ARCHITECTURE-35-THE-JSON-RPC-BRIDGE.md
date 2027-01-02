# Tazvera Chain — architecture, part 35 of 100: the JSON-RPC bridge

This is the thirty-fifth of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 14 covered the HTTP API server; part 2 the transaction format; part 3 the
state and reads; part 13 the node program. This part is the room called "the JSON-RPC
bridge": the `POST /rpc` endpoint in `src/rpc.cpp` that lets wallets speaking JSON-RPC read
the same chain and submit the chain's own signed transactions.

Part 14's JSON-RPC section is older than the current implementation and is stale in two
places: it lists `eth_sendRawTransaction` as served, and it does not list
`taz_getTransactionReceipt`. The current code deliberately refuses `eth_sendRawTransaction`
with error `-32601`, serves exactly five methods (below), and includes
`taz_getTransactionReceipt`. This part states the current behaviour.

## Files and entry point

| File | Lines | What it is |
|---|---|---|
| `include/taz/rpc.hpp` | 29 | `kApiMaxRpcBodyBytes`, `kRpcMaxBatch`, `RpcContext`, `rpc_handle()` |
| `src/rpc.cpp` | 400 | strict JSON reader, dispatch, five methods, envelope and batch handling |
| `src/api.cpp`, `include/taz/api.hpp` | 774, 54 | the HTTP `/rpc` route, body rules, Origin check and `OPTIONS` advertisement |
| `tests/test_api_rpc.cpp` | 216 | HTTP-level tests for the bridge |

`rpc_handle(std::string_view body, const RpcContext& context)` takes one HTTP body and
returns the text to answer with. An empty return means "no answer": a notification, or a
batch containing only notifications, and the HTTP layer turns that into `204 No Content`.
`RpcContext` holds `const Chain& chain`, an optional `Mempool* pool`, an optional
`std::mutex* pool_mutex`, and an optional `std::shared_mutex* chain_lock`; when a lock
pointer is null the corresponding object is assumed stable for the call.

## The HTTP door

`POST /rpc` exists on both read-only and producer API servers; reads need no pool, and
`taz_sendTransaction` answers `"this node does not take transactions"` when there is none.

| Rule | Behaviour |
|---|---|
| path | exactly `/rpc`; `/rpc/` and query strings on `/rpc` are not the bridge (405 or 400 per HTTP routing) |
| method | `POST` only; `GET /rpc` is `405` with `"POST a JSON-RPC 2.0 request to /rpc"` |
| body type | `Content-Type` must be `application/json` (parameters such as `; charset=utf-8` allowed), else `415` |
| body length | `Content-Length` required (`411` if absent, `400` if malformed or duplicated), at most `65,536` bytes (`413` above), nonempty (`400` if empty) |
| transfer encoding | `Transfer-Encoding` is refused with `400`; send a `Content-Length` |
| Origin | if an `Origin` header is present and not allowlisted, `403` with `"this Origin is not allowed to use the JSON-RPC endpoint"` |
| `OPTIONS` | `204`; on `/rpc` every server advertises `Allow: GET, POST`, `Access-Control-Allow-Methods: GET, POST` and `Access-Control-Allow-Headers: Content-Type`, including read-only servers |
| errors | JSON-RPC errors are returned inside HTTP `200` with `Content-Type: application/json` |
| no answer | notifications and all-notification batches get HTTP `204 No Content` with no body |

The body rules are the same `read_json_body()` helper used by `POST /tx` (part 14). The
allowed `Origin` response header is added when the request's Origin is allowlisted, along
with `Vary: Origin`.

## Methods

| Method | Positional params | Result |
|---|---|---|
| `eth_chainId` | none (omitted or any array) | the string `"0x1e6c"` (`CHAIN_ID_NUMBER = 7788`) |
| `eth_blockNumber` | none (omitted or any array) | current height as a hex quantity string, e.g. `"0x1"` |
| `eth_getBalance` | `[address]` or `[address, "latest"]` | balance as a hex quantity string; zero is `"0x0"` |
| `taz_sendTransaction` | `["0x" + hex of the transaction JSON]` | `"0x" + 64 hex txid` |
| `taz_getTransactionReceipt` | `["0x" + 64 hex txid]` | `null`, or a receipt object (below) |

`eth_sendRawTransaction` is deliberately not served: it returns error `-32601` with the
message `"eth_sendRawTransaction is not served: an Ethereum raw transaction is not a
TAZVERA transaction; use taz_sendTransaction"`. Any other unknown method returns `-32601`
`"method not found"`. There are no Ethereum `eth_call`, `eth_sendTransaction`, logs,
filters, subscriptions or history methods; reads are current-state only.

Quantities are lowercase `0x` hex with no leading zeroes except `0x0`. `eth_getBalance`
requires its address argument to be exactly `0x` followed by 40 hex digits (upper or lower
case hex digits accepted) and accepts an optional second argument only when it is the
string `"latest"`; any other tag is `-32602` with a message that history is not available.
`taz_getTransactionReceipt` requires exactly `0x` followed by 64 hex digits. All three read
methods and `taz_getTransactionReceipt` work on a read-only server.

`taz_sendTransaction` accepts exactly one string of `0x` (or `0X`) followed by a nonempty,
even number of hex digits decoding to at most `8,192` bytes (`kApiMaxTxBodyBytes`). The
decoded bytes are parsed by `parse_transaction_text()`; a parse failure is `-32602` with
`"not a transaction: <why>"`. Only after parsing does the bridge check the pool: no pool or
no pool mutex yields `-32000` `"this node does not take transactions"`. The parsed
transaction is submitted with the chain read lock held, then the pool mutex, in the same
order as every other node path. Success returns the txid as `"0x" + 64 hex`. A pool refusal
is `-32000` with a reason prefix: `duplicate:`, `invalid:`, `sender limit:` or `pool full:`,
followed by the pool's sentence.

`taz_getTransactionReceipt` scans blocks from the newest backwards and returns the first
matching transaction; there is no transaction index yet, so the cost grows with chain
length. Pending and unknown transactions both return `null`. An included transaction returns
an object with exactly `transactionHash`, `blockHash`, `blockNumber`, `transactionIndex`,
`from`, `to`, `fee` and `status`. Hashes and addresses are `0x` hex strings; `blockNumber`,
`transactionIndex` and `fee` are hex quantity strings; `status` is always `"0x1"`, because a
transaction that is in a block has been applied and a failing transaction is never placed in
a block.

## Envelope, parser and batches

The JSON reader in `src/rpc.cpp` is intentionally small and strict. It accepts nested
objects/arrays, strings with the standard escapes, numbers, booleans and null. It rejects a
body that is not valid JSON, repeated keys in an object (ambiguous, never guessed), strings
containing raw control characters, surrogate `\u` escapes (`D800`-`DFFF`), nesting deeper
than 8 levels, and more than 4,000 JSON values. A reader failure returns `-32700` with
`id: null` and the message `"parse error: the body is not valid JSON (or is nested too deeply)"`.

A top-level object is one request:

- `id` may be a string, number or null and is echoed **raw as written**; an object, array
  or boolean id is `-32600` `"id must be a string, a number or null"` with `id: null`.
- `jsonrpc` must be the string `"2.0"`, else `-32600` `"jsonrpc must be \"2.0\""`.
- `method` must be a string, else `-32600` `"method must be a string"`.
- `params` may be omitted (treated as an empty array); when present it must be an array,
  else `-32602` `"params must be an array"`. Named/object params are not supported.
- A request object without an `id` member is a notification: the method is dispatched, but
  no response is produced. Malformed envelopes are still answered with `id: null` even when
  `id` is absent. A request with `id: null` present is answered with `id: null`.

A top-level array is a batch. An empty array is `-32600` `"an empty batch is not a request"`;
more than `8` entries (`kRpcMaxBatch`) is `-32600` `"a batch has at most 8 calls"`. Each
entry is handled at the same top level as a single request, answers are emitted in input
order, notifications are omitted, and an array with no answers returns the empty string
(HTTP `204`). A scalar top-level value (`5`, `"x"`, `null`) is `-32600` `"a request must be
a JSON object"`. Error response shape is
`{"jsonrpc":"2.0","id":<echoed>,"error":{"code":<code>,"message":"<sentence>"}}`; success
is `{"jsonrpc":"2.0","id":<echoed>,"result":<result>}`.

Error codes are `-32700` parse error, `-32600` invalid request, `-32601` method not found,
`-32602` invalid params, and `-32000` refused by the node.

## Tests

`tests/test_api_rpc.cpp` starts a producer server with a mempool and Origin allowlist plus
a read-only server, then checks:

- the three Ethereum-named reads, hex quantities, zero balance `0x0`, omitted `latest`,
  rejection of history/`pending`/non-`0x`/short addresses/empty and non-array params, and
  height following a new block;
- `taz_sendTransaction`: accepted txid, duplicate refusal, bad signature refusal, bad hex,
  odd length, oversize hex, non-transaction JSON, wrong param count, read-only server
  refusal;
- `taz_getTransactionReceipt`: null while pending and for unknown ids, full receipt fields
  after inclusion, bad params, read-only reads;
- `eth_sendRawTransaction` and `net_version` as `-32601`, the first naming
  `taz_sendTransaction`;
- envelope ids as string/number/null, malformed JSON, bad version, missing method,
  non-string method, scalar and empty-array inputs, object id, repeated keys, deep nesting,
  omitted params, batch order and the 8-call limit, and notification HTTP `204`;
- HTTP: `GET /rpc` 405, wrong `Content-Type` 415, oversized body 413, disallowed and allowed
  Origin, `/rpc/` 405, JSON response Content-Type, read-only `OPTIONS /rpc` advertising
  `GET, POST` with `Content-Type` and `GET`-only on other read-only paths, and a call
  through that Origin.

## Boundaries and observations

- **Not an Ethereum node.** The three `eth_` reads have Ethereum-shaped names and hex
  quantities, but `eth_sendRawTransaction` is refused on purpose; transactions are TAZVERA
  JSON + Ed25519, not RLP + secp256k1. Sending is done with `taz_sendTransaction` or
  `POST /tx`.
- **Current state only.** There are no historical reads, no `pending` tag, no filters,
  logs or subscriptions; receipts work by scanning blocks newest-first.
- **Batches are bounded, notifications are silent.** At most 8 calls per batch; a
  notification dispatches without an answer, and a batch of only notifications is `204`
  with an empty body. HTTP-level failures (wrong method, media type, size, Origin, missing
  length) are ordinary HTTP errors, not JSON-RPC errors.
- **The parser refuses ambiguity.** Repeated keys, deep nesting, too many values and
  surrogate escapes fail as a parse error rather than being interpreted. This also means a
  request containing an unused but deeply nested or duplicate-key field is refused.
- **Part 14 is stale on `/rpc`.** Its method table and description of
  `eth_sendRawTransaction` predate the current code; use this part and `docs/API.md` for the
  current bridge.
- **Locks are supplied by the caller.** `rpc_handle()` takes no locks itself beyond using
  `RpcContext` pointers: reads take the chain shared lock through `shared_chain()`, and
  `taz_sendTransaction` takes chain shared then pool. The node's `/rpc` route passes its
  `chain_lock`, `pool` and `pool_mutex`; a caller that leaves them null asserts that the
  chain and pool are stable for the call.

The method behaviour, parser limits, error codes and sentences, HTTP rules and test
claims above are taken from `include/taz/rpc.hpp`, `src/rpc.cpp`, `src/api.cpp`,
`include/taz/api.hpp`, `tests/test_api_rpc.cpp`, `docs/API.md` and the commit history of
this branch at this commit. Anything not exercised by the named tests is marked not
verified rather than assumed.
