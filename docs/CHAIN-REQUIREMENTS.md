# CHAIN REQUIREMENTS — master checklist for a real chain

# Master checklist: what a real chain needs—and what it does not

Basis: review of the current main-branch source and available project docs. An existing code path is not proof of production readiness or a security certification.

Status: ✅ implemented · ⚠️ partial/limited · ❌ not implemented

## A. Must-have

| # | Requirement | Code-checked status |
|---:|---|---|
| 1 | Nodes on two machines connect. | ⚠️ Remote IPv4 dialing exists via `--peer <address>:<port>` and inbound binding via `--listen-on`; a real two-machine connection/sync test is still required. DNS and IPv6 are unsupported. |
| 2 | Blocks are produced automatically with `--produce-every`. | ✅ Scheduled production is available with `--serve`; configured producer chains require the correct key. Producer API mode can include valid pending transactions; otherwise blocks may be empty. |
| 3 | A second node synchronizes. | ✅ Peer sync exists; the recorded test was local, not cross-machine. |
| 4 | Disk persistence and the same chain after restart. | ✅ JSON save/load, replay, and genesis pin checks exist. |
| 5 | Signed transfers, fees, and nonces. | ✅ Transaction validation checks these. |
| 6 | Signed node identity hello. | ✅ Identity proof and connection-bound nonce checks exist; enforcement is enabled with `--require-identity`. |
| 7 | Peer allowlist. | ✅ `--allow-peer` / `--allow-peer-file`, used with `--require-identity`. |
| 8 | Replay protection and a separate chain_id for every network. | ⚠️ Chain ID and genesis commitment are bound into messages/commitment; however, CHAIN_ID is currently a fixed compile-time constant, not configurable per network. |
| 9 | Explicitly reject deep forks. | ✅ There is a refusal/non-zero failure path for an unrepairable peer tip. |
| 10 | Resolve forks through reorganization. | ❌ No common-ancestor search or multi-block atomic reorganization; deep forks are rejected. |
| 11 | Chain continues if a producer stops (F7). | ⚠️ Genesis-committed slot skipping lets the next eligible configured producer take over after a full slot interval. It does not start a producer process or guarantee progress if no eligible producer is online; no consensus/finality exists. |
| 12 | A slow/hostile peer cannot stall the network (F4). | ⚠️ Inbound per-source attempt throttle/failure cooldown and outbound exponential retry backoff are implemented; global work budgets, authenticated-identity sync budgets, and redundant-sync cooldown remain open. |
| 13 | Encrypt peer traffic with TLS. | ⚠️ TLS 1.3 is wired into `taznode` peer paths with operator certificate/key and CA or fingerprint trust; a cross-machine TLS test is still required. TLS is opt-in and does not imply consensus/finality. |
| 14 | Guardian recovery. | ✅ Guardian recovery logic exists. |
| 15 | RWA asset record. | ⚠️ Asset registry/registration/transfer exists; this is not legal title or a complete RWA platform. |
| 16 | Chunk large messages. | ✅ Bounded chunks and reassembly checks exist. |
| 17 | One writer per chain file. | ✅ Permanent sidecar writer lock exists. |
| 18 | A far-behind node can sync. | ⚠️ Missing-block sync exists; performance/scale for large lag is unproven. |
| 19 | Wallet transaction submission via POST /tx. | ⚠️ Producer-mode API accepts already-signed transactions through POST /tx; it is loopback-only and no wallet is bundled. |
| 20 | Explorer displays data from the live API. | ⚠️ Explorer can load live `/status` and `/block/{height}` data from a configured API, with demo fallback; it does not yet display live balances/assets or verify genesis parameters in the live view. |

## B. Must never happen

| # | Rule | Code-checked status |
|---:|---|---|
| 1 | No "real money" or rupee claim. | ✅ Project docs describe a local prototype/token model; this is a product-claims rule, not a consensus invariant. |
| 2 | No continuation with disk/state mismatch after a save failure. | ✅ Producer exits on save failure; persistence reports failure. |
| 3 | Never accept an unsigned transaction. | ✅ Signature and public-key/address binding are validated. |
| 4 | No public API exposed without TLS. | ⚠️ API is loopback-only; peer TCP is plaintext. Do not expose the API publicly. |
| 5 | No unbounded connections/resource capture (F4). | ⚠️ API has a connection cap and inbound peer attempts are throttled per source; full global/authenticated work budgets and retry controls remain unfinished. |
| 6 | Never load old chain data without protocol/genesis checks. | ✅ Loader checks protocol, chain ID, and genesis commitment/pin; unsupported versions are rejected. |
| 7 | Never overwrite an existing file with fresh genesis. | ✅ Exclusive creation refuses an existing file under the writer lock. |
| 8 | Do not hide operational limits from operators; document them. | ⚠️ Known limits are recorded here; future limits must also be added to the docs. |

## C. Remaining work, in order

### To start a testnet

1. Test remote IPv4 connection and sync across two separate machines, including the TLS trust path.<br><small>Remote peer dialing and TLS are implemented; real cross-machine validation remains.</small>
2. F7 — verify slot skipping across multiple real machines/producers; design consensus/finality and guaranteed availability separately.<br><small>Validate slot-based producer handoff; consensus/finality remains unimplemented.</small>
3. Complete F4 — global/authenticated sync-work budgets, redundant-sync cooldown, and outbound retry backoff.<br><small>Complete connection-cost and slow-peer protection.</small>

### To make it useful

6. Wallet integration with producer-mode POST /tx, pending nonce, and local signing.<br><small>Wallet-side signing and submission integration.</small>
7. Extend Explorer live API views to include balances, assets, and pending nonce; retain clear live-vs-demo labeling.<br><small>Expand live API views beyond blocks and status.</small>
8. Configurable chain_id for each network.<br><small>Configurable chain ID per network.</small>
9. F9 — resolve funds stuck in recovery.<br><small>Resolve funds stuck in recovery.</small>
10. F12 — address the cost/behavior of writing the full chain on every block.<br><small>Address full-chain write cost/behavior per block.</small>

### Later

Consensus, Digital ID, and marketplace. These are not considered implemented in this checklist.

## Review boundary

"Implemented" means a code path exists; it does not prove cross-machine validation, production security, consensus/finality, economic safety, or legal validity.
