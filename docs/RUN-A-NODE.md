# Run a TAZVERA node on your machine

This guide builds the node from repository source using CMake; no downloadable release has been published yet.
The current CLI provides `--produce-every`; with `--serve`, it attempts to produce a block every N seconds. TLS 1.3 is available for `--listen`, `--serve`, and `--peer` when explicit certificate and peer-trust options are supplied. Without TLS options, these connections remain plaintext.
Note: `--every <seconds>` is only the `--peer` reconnect interval, not the block-production interval. It is the minimum delay: consecutive failed rounds back off exponentially (2×, 4×, etc.) up to 300 seconds, or the configured interval if that is higher. A successful sync resets the delay. `--retries` counts consecutive failed rounds; `0` retries forever.
This is a local development prototype, not a public testnet or payment service. Balances/transactions here are test data, not economic value. Do not share private keys/seeds. The examples cover both same-machine loopback testing and a two-machine test on a trusted private network.

## 1. Build from source

No release binary is currently available to download. Clone the repository source and build the binary with CMake. For a two-machine test, compatible binaries must be built from the same commit on both machines.

Linux:
```sh
git clone https://github.com/tazvera/tazvera-chain.git
cd tazvera-chain
git checkout main
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

On Windows 10/11, open an MSYS2 UCRT64 terminal and install dependencies according to the project's Windows build instructions, then run CMake configure/build/test. The compiler must support C++26. Do not continue if build/tests fail.

## 2. Create test keys and genesis

Create two test keys from the project root:
```sh
./build/taznode --new-key node-a.key
./build/taznode --new-key node-b.key
```
On Windows, the executable is `build/taznode.exe`. Note both printed public addresses. Do not share the private key files.

Create a new chain; replace the addresses with the actual test addresses:
```sh
./build/taznode --chain local-chain.json --init-genesis ADDRESS_A:100000000 --init-genesis ADDRESS_B:100000000
```
Safely record the genesis commitment/pin exactly as printed. Different addresses, balances, or options produce a different pin. An existing chain file is not overwritten; use a new filename if needed.

## 3. Verify the pin

```sh
./build/taznode --chain local-chain.json --expect-genesis <pin>
```
Replace `<pin>` with the complete genesis commitment. The chain should load with the correct pin; do not continue if the pin is wrong.

## 4. Run a block producer

`--produce-every` is available. Run the producer with `--serve` and a trusted genesis pin. On a producer-enabled chain, `--key-file` must contain the private key of a producer configured in that chain.

Example — attempt to produce a block every 5 seconds:
```sh
taznode --chain a.json --expect-genesis <pin> --key-file a.key --serve 7001 --produce-every 5
```
Replace `<pin>` with the actual trusted genesis pin. `a.key` must be the key of the producer configured in the chain. This command keeps running; press Ctrl+C to stop it.

**Limitations / required behavior:**
- Blocks are scheduled every N seconds, but timing may drift. The node is single-threaded; lengthy peer work can delay the next tick.
- Without the producer API mode, scheduled blocks may be empty. When started with `--api <port>` as well as `--serve` and `--produce-every`, the node accepts already-signed transactions through `POST /tx` and selects valid pending transactions for produced blocks.
- On a producer chain, the key must belong to the producer expected for the candidate timestamp. If genesis has `--slot-seconds`, the next configured producer may take over after a full slot interval; the first producer must still create block 1. With no slot setting, the legacy height-based round robin remains.
- If the tip timestamp is 120 seconds or more ahead of the local clock, the node prints a warning and skips that tick; it waits for the clock to catch up.
- If the block cannot be saved to the chain file, the node exits with code 3.
- Standalone API mode: add `--api 8765` to a normal node command for read-only local endpoints. With producer mode, add `--api 8765` to the `--serve --produce-every` command to enable `POST /tx` and `GET /pending/{address}`; the API still binds only to `127.0.0.1`.
- Wallets must sign transactions locally before sending them to `POST /tx`. The node does not receive wallet private keys. Browser origins need an exact `--api-allow-origin` entry; CORS does not expose the loopback API to other machines.
- Supplying `--produce-every` without `--serve` is a usage error (exit code 2).
- Running two producers on the same chain can create a fork race. The intended setup for this option is one producer and followers; this is not consensus/finality.

## 5. Run two nodes on the same machine

Open two terminals. Make a separate copy of the chain file for the peer node:

```sh
cp local-chain.json peer-chain.json
```

In Windows Command Prompt, run `copy local-chain.json peer-chain.json`.

**Terminal 1 — server/producer:** In the producer command above, use `local-chain.json` instead of `a.json` and keep port `7001`.

**Terminal 2 — peer:**
```sh
./build/taznode --chain peer-chain.json --expect-genesis <pin> --peer 7001
```

On Windows, use `build/taznode.exe` as the executable. Keep both server and peer terminals open; check the logs for connection/sync. Give the peer a separate copy of the producer's chain file; do not let two processes write to the same file.

## 6. Enable TLS 1.3 for peer connections

TLS is optional at the CLI boundary, but once any TLS option is supplied the node requires a complete configuration and will fail closed. It never falls back to plaintext after a TLS configuration or handshake error.

Each node needs its own certificate and matching private key. For a disposable local test only, create two self-signed identities with OpenSSL (do not reuse these commands as production certificate management):

```sh
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 \
  -keyout node-a.key -out node-a.crt -subj "/CN=tazvera-node-a"
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 \
  -keyout node-b.key -out node-b.crt -subj "/CN=tazvera-node-b"
```

Print each certificate's SHA-256 fingerprint (the SHA-256 hash of its DER-encoded leaf certificate):

```sh
openssl x509 -in node-a.crt -outform DER | openssl dgst -sha256
openssl x509 -in node-b.crt -outform DER | openssl dgst -sha256
```

Use the other node's fingerprint as the pin. The server checks the connecting client's certificate; the client checks the server's certificate.

**Terminal 1 — TLS server:**
```sh
./build/taznode --chain local-chain.json --expect-genesis <pin> --serve 7001 \
  --listen-on <SERVER_LAN_IPV4> --tls-cert node-a.crt --tls-key node-a.key --tls-fingerprint <NODE_B_CERT_SHA256>
```

**Terminal 2 — TLS peer:**
```sh
./build/taznode --chain peer-chain.json --expect-genesis <pin> --peer <SERVER_LAN_IPV4>:7001 \
  --tls-cert node-b.crt --tls-key node-b.key --tls-fingerprint <NODE_A_CERT_SHA256>
```

Replace the placeholders with the actual fingerprints printed above. Do not include the `SHA2-256(stdin)=` label.

CLI options:
- `--tls-cert <path>`: local certificate PEM.
- `--tls-key <path>`: matching local private key PEM. The node never generates this key or certificate.
- `--tls-fingerprint <hex>`: pin the peer's leaf certificate SHA-256 fingerprint (exactly 64 hexadecimal characters).
- `--tls-ca <path>`: alternatively, validate peer certificates against a CA PEM bundle. Use exactly one trust option: `--tls-ca` or `--tls-fingerprint`.

For a CA deployment, both nodes must present certificates that validate against the configured CA bundle. Keep private keys secret and protect certificate/key files with restrictive filesystem permissions. TLS is mutually authenticated: a server also requires the client to present a trusted certificate.

If no TLS flags are supplied, the existing plaintext transport is used. Supplying only part of the TLS configuration, an unreadable certificate/key/CA file, a mismatched key, or an invalid/wrong fingerprint stops the node or rejects that peer; it does not downgrade to plaintext.

## 7. Run two nodes on separate machines

The current CLI supports remote IPv4 peers. The listener still defaults to `127.0.0.1`; on the server machine, use `--listen-on <SERVER_LAN_IPV4>` with `--serve <port>` to accept connections on its private-network address. On the peer machine, use `--peer <SERVER_LAN_IPV4>:<port>`. A bare `--peer <port>` remains a loopback connection to `127.0.0.1:<port>`.

Before starting, make sure both machines:
- are on the same trusted private network (do not use public Wi-Fi or expose this prototype directly to the internet);
- run binaries built from the same repository commit;
- use the same genesis inputs and verify the same complete genesis pin;
- use separate chain files, so two processes never write to the same file;
- have the server's TCP port allowed through its host firewall only from the intended private-network peers.

**Machine A — server/producer:** use the producer command from section 4, add `--listen-on <SERVER_LAN_IPV4>`, and keep `--serve 7001`. For example:

```sh
./build/taznode --chain local-chain.json --expect-genesis <pin> --key-file node-a.key \
  --listen-on 192.168.1.10 --serve 7001 --produce-every 5
```

Replace `192.168.1.10` with Machine A's actual private IPv4 address. Keep the server terminal running.

**Machine B — peer:** copy the same initial chain file to Machine B as `peer-chain.json`, then run:

```sh
./build/taznode --chain peer-chain.json --expect-genesis <pin> \
  --peer 192.168.1.10:7001
```

Replace the address with Machine A's private IPv4 address. For a remote TLS connection, follow section 6 and replace the bare `--peer 7001` with `--peer <SERVER_LAN_IPV4>:7001`; configure each node with its own certificate/key and the other node's fingerprint (or the same trusted CA bundle). Do not disable certificate verification to make a connection work.

The `--peer` address format is IPv4 address plus port. DNS names and IPv6 addresses are not supported by this CLI. Keep the firewall enabled and do not forward the peer port from your router to the public internet.

## 7b. Run four validators of a protocol-4 chain (devnet)

Make a chain with `--validators k1,k2,k3,k4` (see the genesis section), copy the file to each of the four machines or directories, and start each validator with its own key as `--identity`:

```
taznode --chain c0.json --expect-genesis <pin> --serve 7001 --identity v0.key --consensus-timeout-ms 1000 \
        --consensus-peer 127.0.0.1:7002 --consensus-peer 127.0.0.1:7003 --consensus-peer 127.0.0.1:7004
taznode --chain c1.json --expect-genesis <pin> --serve 7002 --identity v1.key --consensus-peer 127.0.0.1:7003 --consensus-peer 127.0.0.1:7004
taznode --chain c2.json ... --serve 7003 --identity v2.key --consensus-peer 127.0.0.1:7004
taznode --chain c3.json ... --serve 7004 --identity v3.key
```

- List each pair of validators on **one** side only (above: each node lists the ones after it). One connection carries both directions; two nodes dialling each other at the same instant wait for each other.
- At least three of the four must run for blocks to be made. Blocks are empty for now.
- The file `<chain>.consensus` is the node's memory of what it has voted. **Never delete it or copy it to another machine while the chain lives**: a validator without it can vote twice for one height.
- Killing a validator (even with `kill -9`) and starting it again with the same command is safe: it resumes at the height and round it had, and fetches the certificate of its tip from its peers.

## 8. Common mistakes

- **Genesis pin mismatch:** Use the same complete pin on both nodes; genesis inputs must also match.
- **Port busy / bind failed:** Stop the old node or choose an unused port; use the same port in both commands.
- **Restart says `could not bind 127.0.0.1:<api port>` right after a stop:** the old node's closed connections stay in TIME_WAIT for about a minute, and the API listener deliberately does not set `SO_REUSEADDR`. Wait a minute or pick another `--api` port. The chain file is not affected: the node loaded the same height before it failed to bind.
- **`cannot load node2.json: not a readable regular file`:** `--peer` does not create a chain file. The second node first needs its own file made with the same `--init-genesis` accounts (and the same `--producers` and `--slot-seconds`) as the first, so that it prints the same genesis commitment. Then start it with `--expect-genesis <pin> --peer <port>`.
- **`--peer` stopped after one sync:** without `--every <seconds>` it syncs once and exits; the producer keeps making blocks, so the peer is a few blocks behind by then. Use `--every` to keep following.
- **Unknown flag:** Rebuild the binary from the correct commit and check `--help`.
- **Height does not increase:** Check the producer logs; verify the configured producer key, clock warnings, and chain-file write errors.
- **Chain load/parse error:** Stop the node and preserve the logs; do not edit the chain file manually. Create genesis with a new filename only for disposable test data.

When the test is finished, stop the node terminals with **Ctrl+C**. Do not modify the chain file manually or share private keys.
