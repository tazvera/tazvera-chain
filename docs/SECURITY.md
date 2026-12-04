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

For certificate setup, fingerprint pinning, CA mode, and node command examples, see [TLS-OPERATIONS.md](TLS-OPERATIONS.md).

## What it does not provide

- **TLS CA identity:** outbound CA mode validates both the certificate chain and the expected DNS/IP subjectAltName (legacy Common Name fallback is disabled). For `--peer <IPv4>:<port>`, the server certificate must contain a matching IP subjectAltName by default; `--tls-server-name` can select a DNS subjectAltName and SNI value, and the library API uses `TlsConfig::peer_name`. Inbound server mode validates the client certificate chain against the configured CA; use `--require-identity` and `--allow-peer` as an additional application-level identity/authorization check. Fingerprint mode pins the exact leaf certificate and deliberately does not use CA name matching. CRL/OCSP revocation checking, automatic certificate issuance, and automatic renewal are not implemented. Certificates and private keys are operator-managed; the node does not issue or rotate them.
- **F4 is still in progress:** inbound source-IP attempt limits/failure cooldown, post-authentication identity sync-attempt limits, outbound exponential retry backoff, and the process-wide inbound block-work budget are implemented in their respective changes. Outbound `--peer` retries start at the configured `--every` interval, double after consecutive failures, and cap at 300 seconds (or the configured base if it is higher); a successful round resets the delay. A redundant-sync cooldown is not implemented. These process-local limits do not stop distributed Sybil sources, and IP-based limits can group honest peers behind NAT.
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
