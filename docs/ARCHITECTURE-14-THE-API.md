# Tazvera Chain — architecture, part 14 of 100: the API

This is the fourteenth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 13 is the node program that starts this server; part 2 the transaction it accepts;
part 3 the state the reads answer from. This part is the room called "the API".

## One small server, one write

The HTTP API is `src/api.cpp` (774 lines) behind `include/taz/api.hpp` (54 lines), plus the
JSON-RPC bridge in `src/rpc.cpp` (400 lines). It binds only to 127.0.0.1, serves one request
per connection, and has exactly one write: `POST /tx`. Everything else is a read over the
verified chain. The server is read-only unless it is started with a `Mempool` — that is the
single switch that turns `POST /tx` on.

| File | Lines | What it is |
|---|---|---|
| `include/taz/api.hpp` | 54 | `ApiServer`, the start overloads, the POST/limits constants |
| `src/api.cpp` | 774 | the HTTP server: parsing, read endpoints, `POST /tx`, CORS, deadlines |
| `src/rpc.cpp` | 400 | the JSON-RPC 2.0 bridge on `POST /rpc` |

## Files and constants

Every limit is a named constant, not a magic number:

| Constant | Value | Meaning |
|---|---|---|
| `kApiMaxTxBodyBytes` | 8 × 1024 | the largest `POST /tx` body; the largest legal transaction (a guardian list of 64) is about 4 KiB as JSON |
| `kApiMaxPending` | 1000 | what a caller should give the API's Mempool in all |
| `kApiMaxPendingPerSender` | 16 | …and this many from one sender (Mempool's own defaults, 10 000 / 64, are for a block-producing node) |
| `kMaxRequestLine` | 8 × 1024 | the request line cap |
| `kMaxHeaderBytes` | 8 × 1024 | the header block cap |
| `kRequestTimeout` | 10 s | the per-request deadline |

## The endpoints

| Method and path | Answers | Notes |
|---|---|---|
| `GET /chain` | the whole chain as JSON | same format as the export file |
| `GET /status` | `chain_id`, `protocol_version`, `height`, `genesis` | nothing here is a number of its own: large numbers are strings, as in `/balance` |
| `GET /block/<height>` | one block | height must be a decimal integer, else 400; unknown height 404 |
| `GET /balance/<address>` | an account | address must be exactly 40 hex, else 400 |
| `GET /assets` | the asset registry | query parameters: `after` (one 64-hex asset id), `limit` (integer 1..100, supplied once); unknown or empty parameters are 400 |
| `GET /assets/<id>` | one asset record | id must be exactly 64 hex; unknown asset 404 |
| `GET /pending/<address>` | a sender's pending transactions | read-only pool view; `POST` on it is 405 "Only GET is allowed on /pending" |
| `POST /tx` | accept one signed transaction | the only write; see below |
| `POST /rpc` | the JSON-RPC 2.0 bridge | its reads work without a pool; see below |

Anything else is `404 Not Found` with the sentence "endpoint was not found". Method errors
carry their own sentences: "Only GET is allowed here; the one write is `POST /tx`".

## The one write: POST /tx

One transaction per request. The refusal list is spelled out in code, each with a status and a
sentence — nothing is a bare status code:

| Condition | Response |
|---|---|
| `Transfer-Encoding` instead of `Content-Length` | 400 "Transfer-Encoding is not accepted; send the body with a Content-Length" |
| no `Content-Length` | 411 "Length Required" |
| more than one `Content-Length` header | 400 |
| `Content-Length` not a whole number | 400 |
| body larger than `kApiMaxTxBodyBytes` | 413 "the body is larger than N bytes" |
| empty body | 400 "the body is empty" |
| `Content-Type` not `application/json` | 415 "Unsupported Media Type" |
| body is not a valid transaction | 400 "the body is not a valid transaction: <why>" (the parser's own sentence, part 2) |
| already in the pool | 409 "Conflict" (the duplicate sentence) |
| pool full | 503 "Service Unavailable" |
| accepted | **202 Accepted** with `{"accepted":true,"txid":"…","pending":N}` |

The acceptance path is `pool.submit(tx, chain.state(), chain.height(), &why, &reject)`; the
server takes the chain shared for the check, then the pool mutex — always in that order.

## Browser origins

A page from another origin must not drive the node through the user's browser. By default no
`Origin` is allowed; the node flag `--api-allow-origin <origin>` (repeatable) adds exact
matches, compared with `ascii_iequals`. The same rule covers `POST /rpc`. Preflight and
cross-origin writes without an allowlisted origin are refused.

## Deadlines and draining

Every read has a deadline: the request line and headers must arrive within `kRequestTimeout`
(10 s) and stay under 8 KiB each. An oversized request line is drained (bounded: 64 KiB within
1 s) so the client can read the error; unread bodies are drained quietly (`drain_quiet`)
before the connection closes. Responses are one per connection: some are `204 No Content`
(observations the caller did not ask to read), and every error names itself in a sentence.

## The JSON-RPC 2.0 bridge

`POST /rpc` speaks JSON-RPC 2.0 with the standard error codes (`-32700` parse, `-32600`
invalid request, `-32601` method not found, `-32602` invalid params) and five methods:

| Method | What it does |
|---|---|
| `eth_chainId` | the chain id, hex-encoded |
| `eth_blockNumber` | the current height |
| `eth_getBalance` | an account balance (`params: [address, "latest"]`) |
| `eth_sendRawTransaction` | accept a signed transaction into the pool (same refusals as `POST /tx`) |
| `taz_sendTransaction` | the chain's own signed-transaction method |

This is the narrow compatibility bridge described in `docs/API.md` and
`docs/OPEN-DECISIONS.md`: reads plus the chain's own signed submission; it is not a general
EVM surface, and EVM-format transactions are refused by the parser (part 2).

## Locking

`ApiServer::start` has four overloads: read-only, read-only with allowed origins, with a
`Mempool`, and with an explicit `ApiLocks` pair for a node that appends blocks while the API
runs. The caller owns both locks and must hold `chain` exclusively while changing the chain
and `pool` while changing the pool; the API takes `chain` shared for every read and for
`POST /tx`'s check, then `pool`. Always in that order.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_api.cpp` | server start/stop, read endpoints, refusals |
| `tests/test_api_chain_info.cpp` | `/chain` and `/status` shapes |
| `tests/test_api_pending.cpp` | `/pending/<address>` |
| `tests/test_api_post_tx.cpp` | every `POST /tx` refusal and the 202 acceptance |
| `tests/test_api_rpc.cpp` | the JSON-RPC methods and error codes |
| `tests/test_node_serve_api_tx.cpp` | the whole path over a real running node (part 13) |

## Boundaries and observations

- **Loopback only.** The server binds 127.0.0.1; there is no flag to expose it. Remote access
  is a peer connection (part 11), not an HTTP one.
- **No transport security on the API.** TLS exists for peer connections (part 22); the HTTP
  API is plaintext on loopback, guarded by the origin allowlist instead of by TLS.
- **One request per connection.** There is no keep-alive and no pipelining; a client that
  wants ten reads opens ten connections.
- **The API never sees private keys.** `POST /tx` takes an already-signed transaction; the
  signing paths live in the node's one-shot modes (part 13) and in the wallet.
- **`/status` has no finality field.** The explorer treats every block as merely included
  (part 16); when the node learns to report finality, this part and part 7 change together.

The endpoints, limits, status codes and sentences above are taken from `src/api.cpp`,
`include/taz/api.hpp`, `src/rpc.cpp`, `docs/API.md` and the six test files at this commit.
Anything not exercised by the named tests is marked not verified rather than assumed.
