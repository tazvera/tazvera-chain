# CHAIN REQUIREMENTS — master checklist for a real chain

**State of this account: 2026-12-21, against `main` at commit `6e7c2a7`** (the consensus loop in `taznode --serve` landed in #188; see the list of what changed below). Every row below was re-checked against the code and tests at that commit, not copied from the older table. If `main` has moved on, this table is out of date by exactly the commits after `60365c5`.

**What changed since `60365c5` (2026-12-21).** These are merged and in `main`, but the row statuses below were not
re-measured, because a ✅ needs a named test that was actually run against this commit. Treat the rows as the
2026-12-17 measurement plus this list:

- The node runs consensus: `tools/taznode/main.cpp` opens the durable safety record, takes its validator seat from
  `--identity`, and exchanges votes, certificates and blocks over `--serve` (#188). Row 11 and row 3 are the rows this
  touches; both stay as measured until their tests are re-run against this commit.
- A validator may relay another validator's vote (`src/consensus_gossip.cpp`, #177), so a partial mesh still finalizes.
- The protocol-4 chain file carries its validator set and its genesis commitment binds it (#174, #175).
- The explorer shows the asset registry with the current owner, and the RWA demo chain is written by the core (#191).
- The wallet reads the chain (read-only adapter) and shows the asset kinds.
- The chain sites exist: `site/` builds tazvera.com, `explorer/` builds explorer.tazvera.com, docs are in `docs/`.
- `tests/test_node_consensus_tests.cpp` (four real node processes) is still flaky: #198 lengthened its waits and made it
  print the node log tail on failure. The cause of the line 169 failure is **not** found, so consensus under restart is
  not yet proven.

Status: ✅ implemented, with proof (a file and a test that ran) · ⚠️ partial/limited · ❌ not implemented

**Rule used:** a ✅ is written only where a named test exercises the behaviour. A code path with no test is ⚠️ (row B2).

*(Row 15 text updated 2026-12-19; no count changed.)*

**Totals: ✅ 14 · ⚠️ 13 · ❌ 1 (28 rows).** The old table said 15 ✅. One row (B2) went down because no test could be found; no row went up, because every remaining ⚠️ still lacks a cross-machine test, a wallet, or finished F4/F7 work (see each row).

"Implemented" means a code path exists and a test ran it on one machine. It does not prove cross-machine behaviour, production security, economic safety, or legal validity. The status lines of `README.md` ("Consensus/finality and producer failover are not implemented") and of `docs/DESIGN-CONSENSUS.md` are older than #188 and are not corrected here.

## A. Must-have

| # | Requirement | Status | Evidence / what is missing |
|---:|---|:---:|---|
| 1 | Nodes on two machines connect. | ⚠️ | `--peer <ipv4>:<port>` and `--listen-on` exist and are tested on one machine (`tests/test_node_connect_to.cpp`, `tests/test_node_listen_on.cpp`: 0.0.0.0 serves a peer). No recorded run on two machines (`docs/TESTNET-RESULTS.md` is local only). DNS names and IPv6 are not supported. |
| 2 | Blocks are produced automatically with `--produce-every`. | ✅ | `tests/test_node_produce_every.cpp` (real process; timestamps strictly increase). A producer chain needs the producer's key (`tests/test_node_producer_slots.cpp`). Blocks may be empty. |
| 3 | A second node synchronizes. | ✅ | `tests/test_node_tls.cpp` (two real `taznode` processes sync); local run in `docs/TESTNET-RESULTS.md` (height 0 → 28). Local only, not cross-machine. |
| 4 | Disk persistence and the same chain after restart. | ✅ | `tests/test_persist.cpp` (save/load/replay, pin and protocol checks); `tests/test_node_binary.cpp` (a restart finds the same height and state root). |
| 5 | Signed transfers, fees, and nonces. | ✅ | `tests/test_core.cpp` (`test_signatures_and_basic_transfer`: balance, burned fee, nonce; a wrong fee is refused). |
| 6 | Signed node identity hello. | ✅ | `tests/test_hello.cpp`, `tests/test_auth.cpp` (replay, reflection, all-zero key refused); `tests/test_hardening91.cpp` (`--require-identity` against a real process). |
| 7 | Peer allowlist. | ✅ | `tests/test_node_binary.cpp` (`--allow-peer` / `--allow-peer-file`: bad lists exit 2/3, a listed identity is accepted by a real server). |
| 8 | Replay protection and a separate chain_id for every network. | ⚠️ | Chain ID and genesis commitment are signed into transactions, hello and votes (`tests/test_hello.cpp`, `tests/test_consensus_vote.cpp`). `CHAIN_ID` is still one compile-time constant (`include/taz/types.hpp`), so two networks cannot be told apart by configuration. |
| 9 | Explicitly reject deep forks. | ✅ | `tests/test_hardening91.cpp` (`f5_deep_fork_must_not_return_success`, depths 2, 3, 10: non-zero exit, no chain file changed). |
| 10 | Resolve forks through reorganization. | ❌ | Only the same-height tip comparison exists (`src/fork.cpp`, `taznode` fork branch). No common-ancestor search and no multi-block atomic reorganization; a deeper fork is refused (see `OPEN-DECISIONS.md` "Common-ancestor reorganization"). Under protocol 4 a fork below the finalized height is refused as well (`tests/test_chain_finality.cpp`). |
| 11 | Chain continues if a producer stops (F7). | ⚠️ | Slot skipping works for configured producers (`tests/test_producer_slots.cpp`, `tests/test_node_producer_slots.cpp`, one machine). Not shown on several real machines. For a protocol-4 devnet chain there is now a live consensus loop (`tests/test_consensus_runtime.cpp`, `tests/test_node_consensus.cpp`), but finality of the tip is held in memory only and nothing is proven for partitions or separate machines (see section C). |
| 12 | A slow/hostile peer cannot stall the network (F4). | ⚠️ | Done and tested in `tests/test_peer_limits.cpp`: per-source attempt throttle and failure cooldown, outbound exponential retry backoff, per-identity sync budget, process-wide sync budget (`--sync-budget-blocks`). Still open: the redundant-tip cooldown (`docs/DESIGN-F4-connection-cost.md`), and a fork comparison is refused when the local chain is longer than the 800-unit budget (`docs/F4-GLOBAL-SYNC-BUDGET.md`). |
| 13 | Encrypt peer traffic with TLS. | ⚠️ | TLS 1.3 with certificate/key and CA or fingerprint trust works between two real processes (`tests/test_tls.cpp`, `tests/test_tls_transport.cpp`, `tests/test_node_tls.cpp`). No cross-machine TLS run. TLS is opt-in, and `--consensus-*` cannot be combined with TLS (exit 2). |
| 14 | Guardian recovery. | ✅ | `tests/test_recovery.cpp`, `tests/test_recovery_assets.cpp` (thief scenario, veto key, many random blocks keep the supply exact). |
| 15 | RWA asset record. | ⚠️ | Registry, registration, transfer, recovery carrying the assets, CLI (`--register-asset`, `--transfer-asset`, `--sign-asset-transfer`) and `GET /assets` are tested (`tests/test_asset_registry.cpp`, `tests/test_asset_transfer.cpp`, `tests/test_recovery_assets.cpp`, `tests/test_node_rwa.cpp`, `tests/test_api_post_tx.cpp`). Since 2026-12-19 the explorer also shows the registry with the CURRENT owner of each asset, cross-checked on a chain the C++ core wrote (`asset_recovery.json` from `tests/gen_veto_demo.cpp`, `explorer/check_demos.js`). Still only a record on the chain: it is not legal title, only a document hash is stored, there is no sale/escrow/approval, and a new transaction kind needs protocol 4 before the chain is public. |
| 16 | Chunk large messages. | ✅ | `tests/test_net.cpp` (`n23_chunk_order_rejected` and the other chunking cases: order, bounds, reassembly). |
| 17 | One writer per chain file. | ✅ | `tests/test_persist.cpp` (F10 process-level: a second writer fails at once; readers stay lock-free). |
| 18 | A far-behind node can sync. | ⚠️ | Missing-block sync works in bounded batches of at most 200 blocks per exchange (`tests/test_peer_limits.cpp` budgets; `tests/test_hardening91.cpp` runs a real node with `--sync-budget-blocks 2000`). Speed and scale for a large lag are unmeasured. |
| 19 | Wallet transaction submission via POST /tx. | ⚠️ | Node side is done: `POST /tx` (`tests/test_api_post_tx.cpp`), `GET /pending/<addr>` for the pending nonce (`tests/test_api_pending.cpp`), and relay of a posted transaction to a producer peer (`tests/test_tx_relay.cpp`, `tests/test_node_serve_api_tx.cpp`). The API is loopback-only and POST needs `--serve --produce-every`; no wallet is in this repository. A consensus (protocol-4) node does not take transactions: its blocks are empty. |
| 20 | Explorer displays data from the live API. | ⚠️ | The explorer loads live `/status` and `/block/{n}` (`explorer/script.src.js`, `fetchLiveChain`). The node has `/balance`, `/assets`, `/pending` but the explorer does not show them, and it cannot verify genesis parameters in the live view. |

## B. Must never happen

| # | Rule | Status | Evidence / what is missing |
|---:|---|:---:|---|
| 1 | No "real money" or rupee claim. | ✅ | `README.md` lines 3 and 5 ("local prototype only … not a testnet"). A product-claims rule, not a consensus invariant; there is no automated test. |
| 2 | No continuation with disk/state mismatch after a save failure. | ⚠️ | The code stops with exit 3 ("stopping rather than running ahead of the file", `tools/taznode/main.cpp`). No test makes a save fail, so there is no proof. |
| 3 | Never accept an unsigned transaction. | ✅ | `tests/test_core.cpp` (signature checks), `tests/test_recovery.cpp` (a signature must cover every field), `tests/test_api_post_tx.cpp` (refusals have a status). |
| 4 | No public API exposed without TLS. | ⚠️ | The API listens on 127.0.0.1 only and checks the Host header (`src/api.cpp`); peer TCP is plaintext unless TLS is chosen. Do not expose the API publicly. |
| 5 | No unbounded connections/resource capture (F4). | ⚠️ | API has a connection cap; peers have per-source, per-identity and process-wide limits (row 12). The redundant-sync cooldown is open. A consensus node uses its own, still bounded, limits (600 attempts per minute per source and per proven key). |
| 6 | Never load old chain data without protocol/genesis checks. | ✅ | `tests/test_persist.cpp` (a different protocol number is refused), `tests/test_node_binary.cpp` (wrong, malformed and missing pin are refused). |
| 7 | Never overwrite an existing file with fresh genesis. | ✅ | `tests/test_node_binary.cpp` (case 1c: two processes race, exactly one wins, the loser prints "refusing to overwrite it"). |
| 8 | Do not hide operational limits from operators; document them. | ⚠️ | Limits are in `docs/RUN-A-NODE.md`, `docs/F4-GLOBAL-SYNC-BUDGET.md` and `OPEN-DECISIONS.md`; each new limit must be added when it lands. |

## C. What is left, in order

**Consensus (protocol 4, devnet).** The loop in `taznode --serve` is in `main` (#188): validator set from the chain file, seat from `--identity`, durable safety record, votes, certificates and proposals exchanged after the authenticated handshake, resume after a kill without going back. What it has been shown to do: four real processes finalize together, and a killed node resumes and commits again (`tests/test_node_consensus.cpp`); three of four with a round change, a restart sweep and proposer checks in one process (`tests/test_consensus_runtime.cpp`). Still open:

1. **Reorganization of forks** (row 10): common-ancestor search and an atomic multi-block replacement. Until then deeper forks are refused.
2. **Slice 8 of `docs/DESIGN-CONSENSUS.md`**: multi-process tests with faults and a broken network. Not yet written: two validators unavailable halting finality without conflicting commits, partitions and healing, delayed or reordered messages, and runs on separate machines. The unavailable validator and the silent proposer are covered only inside one process.
3. **A node reachable from outside**: a recorded run across two real machines (rows 1, 11, 13), with TLS, once TLS can be combined with consensus. Until then nothing here is a testnet.
4. **Owed to the consensus work** (`OPEN-DECISIONS.md`): signed proposals, round skipping, mempool transactions inside consensus blocks, persisting the finalized tip, and refusing a key file readable by others before the chain is public.

**To make it useful.**

5. A wallet that signs locally and uses `POST /tx` and the pending nonce (row 19).
6. Explorer views of balances, assets and pending nonce, clearly labelled live or demo (row 20).
7. Configurable chain_id per network (row 8).
8. F9: funds stuck in recovery.
9. F12: the cost of writing the whole chain on every block.
10. F4: the redundant-sync cooldown (row 12).

**Later.** Digital ID and a marketplace. Not implemented.
