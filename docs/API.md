# TAZVERA Chain HTTP API

The optional HTTP API is disabled by default and always binds to **127.0.0.1**. It has three modes:

- **Standalone mode:** `--api <port>` provides read-only GET endpoints.
- **Producer mode:** `--serve <port> --produce-every <seconds> --api <port>` also enables `POST /tx` and `GET /pending/{address}`. Accepted signed transactions enter this node's mempool and can be included in its next produced block.
- **Relay mode:** `--peer <address>:<port> --every <seconds> --api <port>` also enables signed `POST /tx`. Transactions accepted by this node are sent to its configured peer during the next peer exchange; `--every` keeps the relay/API process alive for later submissions. This node does not produce blocks in relay mode.

This is a local development API, not a public or LAN endpoint. The HTTP API never manages private keys or signs transactions. The separate `taznode --sign-*` commands can create signed JSON locally without writing to the chain file.

## Start and network safety

### Standalone read-only mode

~~~sh
taznode --chain <file> --expect-genesis <64-hex-genesis> --api 8765
~~~

### Producer mode with transaction submission

~~~sh
taznode --chain <file> --expect-genesis <64-hex-genesis> \\
  --key-file <producer-key> --serve 7001 --produce-every 5 --api 8765
~~~

To allow a browser origin to read responses and submit transactions, add one or more exact `--api-allow-origin <origin>` arguments:

~~~sh
taznode --chain <file> --expect-genesis <64-hex-genesis> \\
  --key-file <producer-key> --serve 7001 --produce-every 5 --api 8765 \\
  --api-allow-origin https://app.tazvera.com
~~~

- The API binds only to **127.0.0.1**. It is not a LAN or public-network API.
- Requests with a supplied `Host` header are accepted only for `127.0.0.1:<port>` or `localhost:<port>`.
- CORS is **disabled by default**. Origins must be exact `http://` or `https://` origins; `*` is rejected.
- A browser-originated `POST /tx` is rejected with 403 unless its exact Origin is allowlisted. A native client with no Origin header can submit directly.
- CORS does not make the API remotely reachable: the listener remains bound to loopback.
- Producer mode requires `--produce-every`; `--api` alongside `--serve` without it is a usage error. The producer key must belong to a producer configured in the chain.

## Endpoints

### Read endpoints

All endpoints below use `GET` and return JSON.

| Endpoint | Mode | Success response |
|---|---|---|
| `GET /status` | Both | `chain_id`, numeric `protocol_version`, string `height`, and `genesis` commitment |
| `GET /chain` | Both | `chain_id`, numeric `protocol_version`, string `transfer_fee`, and string `height` |
| `GET /balance/{address}` | Both | `balance` and `nonce` for a 40-hex-character address; both are strings |
| `GET /assets/{address}` | Both | JSON array of assets currently owned by that address |
| `GET /asset/{asset_id}` | Both | One asset record, or 404 if it does not exist |
| `GET /assets` | Both | Registry-wide, cursor-paginated asset listing; see below |
| `GET /block/{height}` | Both | One block in the chain's block JSON format |
| `GET /pending/{address}` | Producer | Pending transaction count and next nonce for the address |

Addresses are exactly 40 hexadecimal characters. Asset IDs and document hashes are exactly 64 hexadecimal characters. Hexadecimal input accepts upper- or lowercase.

### Pending nonce

In producer mode, `GET /pending/{address}` returns the pending count and the next nonce the wallet should use when signing:

~~~json
{
  "address": "40-hex-characters",
  "pending": "1",
  "next_nonce": "4"
}
~~~

Both numeric values are JSON strings. The result is calculated from the node's current chain state and its pending mempool.

### Registry-wide asset listing

`GET /assets` returns an object:

~~~json
{
  "assets": [
    {
      "asset_id": "64-hex-characters",
      "asset_kind": 1,
      "doc_hash": "64-hex-characters",
      "created_at": "123"
    }
  ],
  "next_after": "last-returned-asset-id-or-null"
}
~~~

- Default page size: 100.
- `limit` is optional and must be an integer from 1 through 100.
- `after` is optional and must be a 64-character hexadecimal asset ID. The next page starts **after** that ID (exclusive).
- The registry is returned in ascending asset-ID order.
- `next_after` is the last asset ID in this page when another page exists; otherwise it is JSON `null`.
- Example: `GET /assets?after=<asset_id>&limit=50`.

Unknown, duplicate, malformed, or out-of-range query parameters return 400.

## Create and submit a signed transaction

The `taznode` signing commands load the pinned chain file, read the sender key from `--key-file`, take the next confirmed nonce from that chain state, use the chain ID and current fee schedule, sign with the same Ed25519 transaction-signing code as local block production, and print exactly one transaction JSON object. They do not append a block, submit to a mempool, or write any chain data. Standard output contains only the JSON object; diagnostics go to standard error.

Create a transfer JSON file:

~~~sh
taznode --chain <chain-file> --expect-genesis <64-hex-genesis> \
  --key-file <sender-key-file> --sign-transfer <40-hex-to-address>:<amount> \
  > signed-transfer.json
~~~

Create an asset-transfer JSON file (the signing key must own the asset in the loaded chain):

~~~sh
taznode --chain <chain-file> --expect-genesis <64-hex-genesis> \
  --key-file <owner-key-file> --sign-asset-transfer <64-hex-asset-id>:<40-hex-to-address> \
  > signed-asset-transfer.json
~~~

Submit the generated transfer JSON to a producer API:

~~~sh
curl --fail-with-body -H "Content-Type: application/json" \
  --data-binary @signed-transfer.json http://127.0.0.1:8765/tx
~~~

The chain file must be current: the command uses the confirmed nonce stored in that file. Pending transactions not yet reflected in the chain file are not included in that nonce calculation. For a browser wallet, the producer API's `GET /pending/{address}` remains the source of the pending next nonce; this CLI utility does not query a remote API.

`POST /tx` is available only in producer mode. It accepts one already-signed transaction per request. The node parses it and submits it to the mempool using the same chain-state, signature, nonce, fee, expiry, and balance checks applied to local transactions. The node never receives the sender's private key.

The JSON body must contain exactly one transaction in the same format used inside a block in the chain export format. Include the `txid`; integer fields are decimal strings, and byte/address fields are hexadecimal strings. A normal transfer has the fields shown below. An asset transfer additionally has exactly `owner`, `asset_kind` (zero), and `doc_hash` (all-zero hash), as required by the strict transaction parser; no other fields are added. Use `Content-Type: application/json` and a correct `Content-Length`. Maximum body size: 8,192 bytes. Transfer-Encoding/chunked requests are not accepted.

Example request shape (illustrative values only):

~~~http
POST /tx HTTP/1.1
Host: localhost:8765
Content-Type: application/json
Content-Length: <body-length>

{"txid":"...","protocol_version":"3","chain_id":"...","kind":"0","from":"...","to":"...","amount":"100","fee":"1000","nonce":"0","expiry_height":"0","daily_limit":"0","hold_threshold":"0","hold_blocks":"0","ref":"...","new_owner":"...","veto":"...","guardian_threshold":"0","guardians":[],"pubkey":"...","signature":"..."}
~~~

An accepted transaction returns HTTP 202:

~~~json
{"accepted":true,"txid":"64-hex-characters","pending":1}
~~~

The `pending` response field is a JSON number (a bounded pool count). The node may later include the transaction in a produced block; acceptance into the mempool is not confirmation or finality.

## JSON-RPC bridge: `POST /rpc`

A thin JSON-RPC 2.0 layer over the same data, for wallets that speak JSON-RPC. It exists in both modes; reads need no pool, `taz_sendTransaction` needs producer mode (otherwise error `-32000`, "this node does not take transactions").

| Method | Params | Result |
|---|---|---|
| `eth_chainId` | none | `"0x1e6c"` (7788, `CHAIN_ID_NUMBER`; a devnet number, not registered anywhere) |
| `eth_blockNumber` | none | height as a hex quantity |
| `eth_getBalance` | `["0x<40 hex>", "latest"]` (the tag may be left out) | balance as a hex quantity; zero is `0x0`. Any tag other than `latest` is error `-32602` |
| `taz_sendTransaction` | `["0x" + hex of the transaction JSON]`, at most 8,192 bytes decoded | `"0x<txid>"`; refusals are error `-32000` with a reason word first (`duplicate:`, `invalid:`, `sender limit:`, `pool full:`) |
| `taz_getTransactionReceipt` | `["0x<64 hex txid>"]` | `null` while pending or unknown, else `transactionHash, blockHash, blockNumber, transactionIndex, from, to, fee, status` (`status` is always `"0x1"`: a transaction in a block has been applied) |

`eth_sendRawTransaction` is **not served** (error `-32601`, the message names `taz_sendTransaction`): an Ethereum raw transaction is not a TAZVERA transaction (JSON + Ed25519, not RLP + secp256k1). Standard Ethereum tools (ethers.js, viem) can therefore read through this endpoint but cannot send through it.

```text
POST /rpc HTTP/1.1
Content-Type: application/json

{"jsonrpc":"2.0","id":1,"method":"eth_getBalance","params":["0x<40 hex>","latest"]}

{"jsonrpc":"2.0","id":1,"result":"0x186a4"}
```

Envelope rules: `Content-Type: application/json`, body at most 65,536 bytes (413 above), `POST` only on exactly `/rpc`; ids are echoed as written (string, number or null); a request without `id` is a notification and gets `204`; a batch has at most 8 calls; only positional `params`; repeated JSON keys and nesting deeper than 8 are `-32700`. Errors are JSON-RPC errors inside a `200` response: `-32700` parse, `-32600` invalid request, `-32601` method not found, `-32602` invalid params, `-32000` refused by the node. The same Origin rule as `POST /tx` applies (an Origin that is not allowlisted gets 403). `OPTIONS /rpc` allows `GET, POST` on every server.

Receipts are found by scanning blocks from the newest back, so the cost grows with the chain's length; there is no transaction index yet.

## Integer representation

**Wallet developers: 64-bit integer values in chain data are encoded as JSON strings**, not JSON numbers. This avoids precision loss in JavaScript and other clients whose number type cannot exactly represent every 64-bit integer.

Examples include `height`, `balance`, `nonce`, `transfer_fee`, `created_at`, and 64-bit integer fields in block/transaction responses. `protocol_version`, small enums, and the bounded `pending` count are JSON numbers.

## HTTP status codes

| Status | Meaning |
|---|---|
| `200 OK` | GET request succeeded |
| `202 Accepted` | Signed transaction accepted into the mempool |
| `204 No Content` | Valid `OPTIONS` preflight; no response body |
| `400 Bad Request` | Malformed request/body/headers, invalid address or ID, invalid query parameters, or disallowed/duplicate `Host` |
| `403 Forbidden` | A browser Origin is not allowlisted for `POST /tx` |
| `404 Not Found` | Unknown endpoint, asset ID, or block height |
| `405 Method Not Allowed` | Method is not supported for that endpoint/mode |
| `411 Length Required` | `POST /tx` has no `Content-Length` |
| `413 Payload Too Large` | Transaction body exceeds 8,192 bytes |
| `415 Unsupported Media Type` | `Content-Type` is not `application/json` |
| `409 Conflict` | Duplicate transaction |
| `422 Unprocessable Entity` | Transaction fails signature or chain-state validation |
| `429 Too Many Requests` | Sender's pending-transaction limit is reached |
| `503 Service Unavailable` | Mempool is full |

Error responses use JSON: `{"error":"description"}`. In standalone mode, the API has no write endpoint. In producer mode, `POST /tx` is the only write endpoint.

## Wallet integration

A wallet can:

- Read the chain ID, protocol version, transfer fee, and height from `GET /chain`.
- Read a balance and confirmed nonce from `GET /balance/{address}`.
- Read pending count and the next nonce from `GET /pending/{address}` in producer mode.
- Read assets owned by an address with `GET /assets/{address}`, or browse the registry with `GET /assets?limit=100`.
- Build and sign a transfer or asset transfer locally with `taznode --sign-transfer` or `taznode --sign-asset-transfer`, then submit its JSON with `POST /tx` in producer mode.

For asset ownership changes, the wallet must create and sign a valid `TransferAsset` transaction using the current owner's authority. The API only accepts the already-signed transaction; it does not sign on behalf of the wallet.

## Known limitations

- The API is loopback-only and disabled by default; it is not a remote public RPC service.
- Standalone mode is read-only. Transaction submission requires a producer node started with `--serve`, `--produce-every`, and `--api`.
- CORS is disabled by default. An allowlisted browser origin does not make the loopback listener remotely reachable.
- `eth_*` names on `/rpc` cover reads only; Ethereum-format transactions cannot be sent (see the JSON-RPC section).
- A 202 response means accepted into the mempool, not included in a block, finalized, or irreversible.
- The node prototype has no production-grade consensus/finality and is not suitable for real funds.
- All 64-bit integer values in chain data are returned as strings rather than JSON numbers.
