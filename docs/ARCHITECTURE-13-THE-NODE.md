# Tazvera Chain — architecture, part 13 of 100: the node

This is the thirteenth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 1 is the map; parts 2–12 covered the core library — transaction, state, block,
chain file, fork choice, finality, consensus, safety, gossip, network and persistence. This
part is the room called "the node": the one program a person actually runs.

## One file around the core

The node is a single C++ file, `tools/taznode/main.cpp` (1,812 lines at this commit), built
into the `taznode` binary. It contains no chain rules of its own: every rule it obeys comes
from `tazcore` (`src/` + `include/taz/`). The file holds eight functions:

| Function | Role |
|---|---|
| `usage_error(const std::string&)` | prints the usage text and returns the process-wide error exit |
| `is_hex(const std::string&)` | lowercase-hex check used by every argument parser |
| `parse_address(const std::string&, taz::Address&)` | validates a 40-hex address argument |
| `write_new_key_file(const std::string&, const std::string&, std::string&)` | writes a key file, never overwriting |
| `read_key_file(const std::string&, taz::PrivKey&, taz::PubKey&, std::string&)` | reads the two-line key file format |
| `sign_transaction(taz::Transaction&, const taz::PrivKey&, const taz::PubKey&, ...)` | fills a transaction's signature fields |
| `parse_amount(const std::string&, taz::Amount&)` | validates a decimal-string amount argument |
| `main(int, char**)` | argument parsing, mode dispatch, and the serve/listen loops |

Startup loading is not done here: the node calls the one sanctioned loader,
`taz::load_chain_at_startup()` (`src/startup.cpp`, 26 lines), declared in
`include/taz/startup.hpp`.

## Files and constants

| File | What it is |
|---|---|
| `tools/taznode/main.cpp` | the whole node (1,812 lines) |
| `include/taz/startup.hpp`, `src/startup.cpp` | the startup loader and its fail-closed pin |
| `tests/test_node_*.cpp` | 13 test files that drive the real binary |

Identity constants live in `include/taz/types.hpp` (`CORE_VERSION = "9.3"`,
`PROTOCOL_VERSION = 3`, `CHAIN_ID = "tazvera-local-prototype-v1"`, `CHAIN_ID_NUMBER = 7788`);
the node prints and checks them but does not redefine them.

## The command line

The usage text (`kUsage` in `main.cpp`) is the contract. Flags are parsed once in `main()`;
giving the same flag twice is refused with `usage_error` (for example `--chain was given
twice`).

### Chain identity and creation

| Flag | Meaning |
|---|---|
| `--chain <file>` | the chain file to load or create (required for every mode) |
| `--expect-genesis <64 hex>` | the genesis commitment trusted from *outside* the file; loading without it exits non-zero |
| `--init-genesis <a>:<n>` | create a new chain with two genesis accounts (exactly twice) |
| `--producers <a,b,...>` | with `--init-genesis`: 1–64 producer addresses, 40 hex each, in this order; only they may sign blocks |
| `--slot-seconds <n>` | with `--producers` (4..86400): a producer silent for n seconds loses its turn to the next (F7); part of the genesis — every node must use the same value |
| `--validators <k1,k2,k3,k4>` | with `--init-genesis`: a protocol-4 chain with exactly four different 64-hex public keys, part of the genesis and its commitment |

### Keys and one-shot actions

| Flag | Meaning |
|---|---|
| `--key-file <path>` | prototype key file: line 1 = 64-hex private seed, line 2 = 64-hex public key |
| `--new-key <path>` | make a new key file, print its address, stop; never overwrites |
| `--transfer <a>:<n>` | produce one block with a transfer from the key's address |
| `--sign-transfer <a>:<n>` | print signed transfer JSON for `POST /tx`, stop; no chain write |
| `--sign-asset-transfer <id>:<a>` | print signed asset-transfer JSON, stop; no chain write |
| `--sign-accept-veto <account>` | print a signed veto-acceptance JSON; the signer is the offered veto key, `<account>` is the offerer |
| `--register-asset <k>:<h>` | register an asset: kind 1 land, 2 vehicle, 3 invoice, 4 other; `<h>` = 64-hex SHA-256 of the document; prints the asset id |
| `--transfer-asset <id>:<a>` | give asset `<id>` (64 hex) to `<a>` (40 hex); the key must be the current owner |

### Networking

| Flag | Meaning |
|---|---|
| `--listen <port>` | wait for one peer on `127.0.0.1:<port>`, sync, then stop |
| `--listen-on <address>` | with `--listen`/`--serve`: the IPv4 address to wait on instead of 127.0.0.1 (`0.0.0.0` = every interface; plaintext unless TLS options are supplied) |
| `--serve <port>` | stay up, accepting peers one at a time |
| `--max-peers <n>` | how many peers `--serve` accepts before stopping (default 5) |
| `--serve-timeout <s>` | stop waiting after this many seconds (default: no limit) |
| `--sync-budget-blocks <n>` | process-wide inbound sync block-work units per 60 s (default 800; range 1..1000000) |
| `--peer <a>:<p>` | connect, sync, stop; gives up on an address that does not answer after 10 seconds; a bare `<port>` means `127.0.0.1:<port>` |
| `--every <seconds>` | with `--peer`: minimum reconnect interval; failures back off to 300 s (or the base if higher) |
| `--retries <n>` | with `--every`: failures to survive before giving up (default 3; 0 = forever) |

### Block production

| Flag | Meaning |
|---|---|
| `--produce-every <seconds>` | with `--serve` (1..3600): make a block every N seconds signed with `--key-file`; a chain that declares producers needs the key of one of them; `--max-peers` does not apply unless given; `--serve-timeout` still stops the node |

### HTTP API

| Flag | Meaning |
|---|---|
| `--api <port>` | HTTP API on 127.0.0.1, disabled by default. Alone: read-only, GET only. With `--serve` and `--produce-every`: `POST /tx` enters this producer's next block |
| `--api-allow-origin <origin>` | allow an exact browser `Origin` (repeatable; default: none) |

The endpoints themselves are part 14.

### Consensus (protocol-4 chains)

| Flag | Meaning |
|---|---|
| `--consensus-peer <a>:<p>` | with `--serve`: dial this validator (repeatable). A node whose `--identity` key is one of the chain's four validators runs the consensus loop; its seat comes only from that key. One connection carries both directions, so each pair is listed on one side only — two nodes dialling each other at the same moment would wait on each other |
| `--consensus-timeout-ms <n>` | base phase timeout, 100..60000 (default 3000; doubles each round) |
| `--consensus-state <path>` | the durable anti-double-sign record (default `<chain file>.consensus`); never delete it while the chain lives — it is what stops this validator from voting twice |

### Identity and TLS

| Flag | Meaning |
|---|---|
| `--identity <keyfile>` | sign the handshake with this key, so a peer knows which key is speaking |
| `--require-identity` | refuse any peer that does not prove an identity (needs `--identity`) |
| `--allow-peer <address>` | allow this 40-hex peer address (repeatable; needs `--require-identity`) |
| `--allow-peer-file <path>` | read allowed 40-hex peer addresses, one per line |
| `--tls-cert <path>` | local certificate PEM (requires `--tls-key` and one peer trust option) |
| `--tls-key <path>` | local private key PEM; never generated automatically |
| `--tls-ca <path>` | verify the peer chain and server DNS/IP name against this CA (mutually exclusive with a fingerprint) |
| `--tls-fingerprint <hex>` | pin the peer leaf certificate SHA-256 fingerprint (64 hex) |
| `--tls-server-name <name>` | with `--peer` and `--tls-ca`: expected DNS identity; defaults to the peer IPv4 address |

TLS details are part 22; identity and rate limits are parts 20 and 21.

## Startup: load and pin

For every mode that touches an existing chain, the node builds a `taz::StartupConfig`
(`cfg.chain_file`, `cfg.trusted_genesis`) and calls `taz::load_chain_at_startup(cfg, chain,
&err)`. The rule is fail closed: `trusted_genesis` comes only from `--expect-genesis` — there
is no fallback that reads the commitment out of the file, because the file's own
`genesis_commitment` field is part of the file and proves nothing. A node that cannot name its
chain does not start: without `--expect-genesis` it exits non-zero. The loader itself and what
it refuses are part 5.

## Modes

1. **One-shot creation and signing.** `--init-genesis` (optionally with `--producers`,
   `--slot-seconds` or `--validators`), `--new-key`, `--sign-*` — these write a chain or print
   JSON and exit.
2. **One-shot block production.** `--transfer`, `--register-asset`, `--transfer-asset` produce
   exactly one block and exit.
3. **`--listen` / `--peer`.** Sync with one peer and stop; `--peer` adds reconnect/backoff.
4. **`--serve`.** The long-running mode: accept up to `--max-peers` peers, optionally produce
   blocks every N seconds, optionally run the consensus loop, optionally serve the API.

The consensus loop's round mechanics are part 8; what this part owns is which flags switch it
on: `--serve` on a protocol-4 chain plus `--consensus-peer` plus an `--identity` key that is
one of the chain's validators.

## Tests

Thirteen test files drive the real `taznode` binary (all under `tests/`, 56 files total):

| Test file | Covers |
|---|---|
| `test_node_binary.cpp` | the binary exists, prints usage, refuses bad argument shapes |
| `test_node_numeric_args.cpp` | numeric ranges for every numeric flag |
| `test_node_key_file.cpp` | `--new-key` / `--key-file` format and no-overwrite rule |
| `test_node_init_producers.cpp` | producer genesis creation |
| `test_node_producer_slots.cpp` | the F7 producer-slot handover |
| `test_node_produce_every.cpp` | periodic block production |
| `test_node_init_validators.cpp` | protocol-4 validator genesis creation |
| `test_node_consensus.cpp` | the consensus loop across real processes |
| `test_node_connect_to.cpp` | `--peer` dial, sync, backoff |
| `test_node_listen_on.cpp` | `--listen`/`--listen-on` binding |
| `test_node_serve_api_tx.cpp` | `--serve` with the API and `POST /tx` |
| `test_node_rwa.cpp` | asset registration and transfer through the node |
| `test_node_tls.cpp` | TLS handshakes, CA and fingerprint pinning |

## Boundaries and observations

- **The API listens on loopback only.** `--api` binds 127.0.0.1 regardless of `--listen-on`;
  exposing it to other interfaces is not a supported configuration today.
- **Plaintext by default.** Peer connections are plaintext unless TLS options are supplied;
  there is no automatic certificate generation anywhere (`--tls-key` is never generated).
- **A stale usage string.** The `--validators` help text still says "A node cannot make blocks
  on such a chain yet (no consensus loop in this build)", while `--consensus-peer` on the same
  binary starts the consensus loop on protocol-4 chains and `test_node_consensus.cpp` tests it.
  The behaviour is real; the help sentence is out of date and should be fixed in a later pull
  request.
- **Serial peer acceptance.** `--serve` accepts peers one at a time; there is no per-peer
  thread pool in this build.
- **Empty blocks by timer.** `--produce-every` produces blocks on a timer; the transactions
  they carry arrive through `POST /tx` (part 14) — the timer itself does not drain a pool.
- **Windows/Linux parity.** The node tests run in CI on both; the persistence differences that
  remain are filesystem properties and are recorded in part 12.

The flags, defaults, ranges, error strings and file names above are taken from
`tools/taznode/main.cpp`, `include/taz/startup.hpp`, `src/startup.cpp` and
`tests/test_node_*.cpp` at this commit. Anything not exercised by the named tests is marked
not verified rather than assumed.
