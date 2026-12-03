# Security status before testnet

This document describes the current prototype, not a production or mainnet security guarantee. Re-check it against the exact release commit before running a public testnet.

## What the node currently provides

- **Signed hello / peer identity:** the authenticated handshake proves control of a key and binds the proof to the connection transcript. This identifies a key; it does not by itself make that peer trustworthy.
- **Peer allowlist:** when identity is required, configured peer addresses can restrict which identities are accepted. An allowlist is only as trustworthy as the keys and configuration supplied by the operator.
- **Bounded message framing:** network messages have explicit size limits.
- **Inbound peer attempt control (F4, first slice):** the single-threaded server allows at most 12 accepted attempts per source IPv4 address in a rolling 60-second window. Three failed peer handshakes/sync exchanges trigger a 30-second source cooldown. The source table is capped at 1,024 entries. This is a basic abuse throttle, not a complete request/work budget.
- **Writer lock:** the node protects its chain-file writer against concurrent writers. This does not protect against a hostile peer or a compromised machine.
- **Local HTTP API:** the listener binds only to `127.0.0.1`. Standalone `--api` mode is read-only; producer mode with `--serve --produce-every --api` accepts already-signed `POST /tx` transactions. CORS is disabled by default and browser-originated submissions require an exact allowlisted Origin. The API never receives wallet private keys.
- **TLS 1.3 transport:** `taznode` can use TLS for `--listen`, `--serve`, and `--peer`. TLS requires an operator-supplied certificate and private key, plus exactly one peer trust mode: a CA file or a pinned SHA-256 leaf-certificate fingerprint. TLS is not enabled automatically.

## What it does not provide

- **TLS trust-mode limitation:** CA mode validates the certificate chain against the supplied CA, but the current implementation does not verify a DNS/IP subject name. Use fingerprint pinning when you need to bind the remote endpoint to one exact certificate, or deploy CA certificates only in a tightly controlled trust domain. Certificates and private keys are operator-managed; the node does not issue or rotate them.
- **F4 is incomplete:** inbound source-IP attempt limits/failure cooldown and outbound exponential retry backoff are implemented. Outbound `--peer` retries start at the configured `--every` interval, double after consecutive failures, and cap at 300 seconds (or the configured base if it is higher); a successful round resets the delay. There is still no global CPU/byte/work budget, authenticated-identity sync budget, or redundant-sync cooldown. IP-based limits can group honest peers behind NAT and do not stop distributed Sybil sources.
- **F7 slot skipping is limited:** a slot-enabled genesis lets the next eligible configured producer take over after a full slot interval. The first producer must still create block 1, and the chain stops if no eligible producer is online. This is not production-grade consensus, quorum, or finality.
- **No real-world payment path:** local prototype transactions and balances are test data only; they do not represent funds or a payment service. The prototype has no production payment path.
- **The HTTP API is loopback-only:** it binds to `127.0.0.1`, not to the LAN or public interfaces.

## Listening on a network interface

The node listener defaults to `127.0.0.1`. Use `--listen-on <IPv4-address>` with `--serve <port>` or `--listen <port>` to select the listener address. Without it, the listener remains loopback-only. `--listen-on` does not change the `--peer` destination behavior.

Passing `--listen-on 0.0.0.0` means **listen on every IPv4 network interface on that machine**. Other devices on the same network—and potentially devices beyond it, depending on router/firewall rules—may be able to connect. Without TLS options, the connection is plaintext. For remote use, configure TLS on both peers with matching trust settings. Do not expose an unauthenticated plaintext listener to the internet.

An explicit LAN address is narrower than `0.0.0.0`. TLS protects the transport only when both ends are configured correctly; it does not provide consensus, availability, or protection from a compromised endpoint.

## Testnet operating advice

**Run nodes only on a trusted home Wi-Fi network for local testing. Do not run them on public Wi-Fi, shared networks, or internet-facing hosts.** Keep the firewall enabled and allow only the required port on the private network profile. Use test-only keys and data; do not share private keys or secrets.

This is an experimental prototype. It has not been established as safe for public-network or production use.


## Authenticated peer sync-attempt budget (F4)

After a peer completes the connection-bound identity proof and passes the allowlist check, inbound sessions are charged to a per-identity budget. The default limit is **4 inbound sessions per authenticated identity in each 60-second window**. This is enforced before the node confirms the session or begins sync, including sessions whose advertised tip is already current. The identity table is capped at 1,024 entries; stale entries are eligible for eviction. Anonymous peers do not receive an identity budget and remain subject to the pre-authentication source-IP attempt limiter. This is a bounded per-process control, not a Sybil defense or a global budget across multiple node processes.
