# CHAIN REQUIREMENTS — Corrections found during code review
# Corrections found while checking the master checklist

## 1. Chain ID and genesis commitment

The original list said that chain_id is not bound to genesis. This is not correct: genesis_commitment_of(...) includes the fixed CHAIN_ID, and the loader checks the file's chain_id and pinned genesis commitment. Transaction/hello identity also includes the chain ID/genesis commitment.

Correct status: chain_id is bound to the genesis commitment, but it is currently compile-time fixed to tazvera-local-prototype-v1; there is no option to configure it for a separate network. Therefore, the checklist marks this as partial.

## 2. Peer addressing

The current CLI supports `--listen-on <IPv4>` for inbound binding and `--peer <IPv4>:<port>` for outbound remote IPv4 dialing. The legacy `--peer <port>` form remains loopback-only. DNS names and IPv6 are not supported. The implementation exists, but a two-machine connection/sync test is still required before testnet readiness is claimed.

## 3. API and Explorer

The API always binds to 127.0.0.1. Standalone `--api` mode is read-only; producer mode with `--serve --produce-every --api` accepts already-signed `POST /tx` transactions and exposes `GET /pending/{address}`. The live Explorer (`explorer/index.html`) can load `/status` and `/block/{height}` from a configured node API, with demo fallback; its live view does not verify genesis balances/parameters. The separate `explorer/testnet.html` is a static guide.

## Scope

This correction log is kept in docs/ so that this PR changes only docs/ paths. The root-level OPEN-DECISIONS.md was not changed in this docs-only PR.
