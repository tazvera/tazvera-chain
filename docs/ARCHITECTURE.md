# Tazvera Chain — architecture, part 1 of 100: the system map

This is the first of 100 short documents that together describe the whole system: what each
part does, what it may depend on, and where it lives. Each part is one file, one pull request,
and one check; nothing here is a plan for later work — it says what is true in the code today.

Read this part first. It is the map; the other 99 are the rooms.

## What the system is

One C++ core library holds every rule: the chain, the state, transactions, consensus, the
network messages and persistence. Everything else is a thin layer around it.

    tools/taznode  ->  tazcore (src/ + include/taz/)  <-  tests/ (56 files)
                          ^                 ^
                          |                 |
                    site/, docs-site/, explorer/, brand/   (the pages; they mirror the rules)

- `src/` (27 files) and `include/taz/` (27 headers) — the core library, target `tazcore`.
- `tools/taznode/main.cpp` (one file, ~1,800 lines) — the command line node: load a chain, serve
  peers, run the consensus loop, offer a small HTTP API, produce or sign one transaction.
- `tests/` (56 files) — every rule is tested; the node tests start real `taznode` processes.
- `site/`, `docs-site/`, `explorer/` — the three websites, built from small scripts in each.
- `brand/` — one place for logo, fonts, colours, cards; the products copy from it.
- `docs/` (24 files) — the design papers and the run books.

## The pieces at a glance

| Folder | What it is | How it is checked |
|---|---|---|
| `src/`, `include/taz/` | the core library: chain, state, tx, consensus, net, persist, api | `ctest` (55 tests), fuzz, two sanitizers, Windows build |
| `tools/taznode/` | the node program (one file) | the node tests in `tests/` |
| `tests/` | unit tests, node tests, fault tests, fuzzers | run by `ctest` in CI |
| `site/` | tazvera.com: pages, `sitemap.json`, `build.py`, `check.py` | `site/check.py`, page up to date |
| `docs-site/` | docs.tazvera.com: 24 pages generated from `docs/` | `docs-site/check.py`, links resolve |
| `explorer/` | explorer.tazvera.com: its own JavaScript copy of the rules | `explorer/check_demos.js` against chains the core writes |
| `brand/` | logo, fonts, colours, card and menu rules | `brand/check.py`: a product may not hold its own copy |
| `docs/` | design papers, testnet notes, run books | read by people; `docs-site` renders them |

## The core in one paragraph per file group

- **State and rules** — `state.cpp` (balances, nonces, guardians, recovery, the asset registry,
  the retired set), `tx.cpp` (what a transaction may look like, signing bytes), `block.cpp`
  (block shape and hashing), `chain.cpp` (append, fork choice, finality).
- **Consensus** — `consensus_runtime.cpp` (the round loop: propose, prevote, precommit, commit),
  `consensus_safety.cpp` (the durable anti-double-sign record), `consensus_vote.cpp`,
  `consensus_certificate.cpp` (the commit certificate), `consensus_validator_set.cpp`,
  `consensus_gossip.cpp` (who may relay what).
- **Network** — `net.cpp` (messages, deadlines), `hello.cpp` (the handshake), `auth.cpp` and
  `peer_limits.cpp` (identity, rate limits), `tls.cpp` / `tls_transport.cpp`, `tx_relay.cpp`.
- **Persistence and export** — `persist.cpp` (the chain file, load and save), `export.cpp`,
  `export_demo.cpp` (writes the demo chains the explorer replays).
- **The node's edges** — `api.cpp` (HTTP: `/chain`, `/status`, `/block/`, `/balance/`, `/assets`,
  `/asset/`, `/pending/`, `/rpc`, `POST /tx`), `rpc.cpp`, `mempool.cpp`, `startup.cpp`.

Version numbers live in `include/taz/types.hpp`: `CORE_VERSION = "9.3"`,
`PROTOCOL_VERSION = 3`, `CHAIN_ID = "tazvera-local-prototype-v1"`, `CHAIN_ID_NUMBER = 7788`.

## One transaction, end to end

1. A transaction is built and signed (`tx.cpp`), sent to a node by `POST /tx` (`api.cpp`) or
   made by the node itself (`tools/taznode/main.cpp`).
2. It waits in the mempool (`mempool.cpp`) and is relayed to peers (`tx_relay.cpp`).
3. The validator whose turn it is puts it in a block and proposes it (`consensus_runtime.cpp`).
4. Validators prevote and precommit; two thirds of the four validators make a commit
   certificate (`consensus_certificate.cpp`).
5. The block is applied to the state (`state.cpp`), written to the chain file (`persist.cpp`),
   and the safety record is written before anything is signed (`consensus_safety.cpp`).
6. The other nodes take the block by sync or by the certificate; the pages show it.

## What the pages are not

`site/`, `docs-site/` and `explorer/` never hold a rule of their own. The explorer keeps a
JavaScript mirror of the chain rules so it can replay a chain in the browser; that mirror is
checked against chains the core itself wrote (`explorer/check_demos.js`), and it is the one
place where a rule exists twice on purpose.

## How a change travels

    branch  ->  the check that covers it  ->  CI  ->  pull request  ->  merge

CI runs `ctest` (55 tests), the fuzzers, two sanitizers, the Windows build, and the four page
checks (`site/check.py`, `docs-site/check.py`, `brand/check.py`, the explorer demo replay).

## How to see that this map is still true

    git ls-tree -r --name-only HEAD src include tools tests site docs-site explorer brand docs | \
      awk -F/ '{print $1}' | sort | uniq -c
    grep -n 'CORE_VERSION\|PROTOCOL_VERSION\|CHAIN_ID' include/taz/types.hpp

If a count or a name above is wrong, this document is wrong: fix it in the same pull request
as the change that moved it.

## The next parts

| # | Part |
|---|---|
| 1 | this map |
| 2 | the transaction: every field, who may set it, and the signing bytes |
| 3 | the state: accounts, nonces, balances, and the state root |
| 4 | the block: shape, hashing, timestamps, the size limit |
| 5 | the chain file: format, load, save, what is refused |

The order after part 5 follows the code: chain and fork choice, finality, consensus, safety,
gossip, network, persistence, the node, the API, the explorer mirror, the sites, the brand.
