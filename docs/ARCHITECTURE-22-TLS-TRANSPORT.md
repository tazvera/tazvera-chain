# Tazvera Chain — architecture, part 22 of 100: the TLS transport

This is the twenty-second of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 11 is the plaintext transport and message layer, part 20 the handshake and
identity proof, part 13 the node flags that switch TLS on. This part is the room called "the
TLS transport": `include/taz/tls.hpp` with `src/tls.cpp` (58 + 585 lines) and
`include/taz/tls_transport.hpp` with `src/tls_transport.cpp` (31 + 45 lines).

## What TLS is here — and what it is not

TLS 1.3 wraps peer connections so the handshake and blocks travel encrypted and the peer's
certificate is verified. Identity (part 20) and TLS are separate: the auth proof says *which
key* is speaking and cannot be replayed; TLS says the bytes are confidential and the peer
holds a certificate the operator chose to trust. A node can run plaintext, TLS with a CA, or
TLS with a pinned fingerprint — the node flags of part 13 choose.

## Files

| File | Lines | What it is |
|---|---|---|
| `include/taz/tls.hpp` | 58 | `TlsConfig`, `TlsContext`, `TlsContext::Conn` |
| `src/tls.cpp` | 585 | the OpenSSL implementation: contexts, verification callbacks, fingerprints |
| `include/taz/tls_transport.hpp` | 31 | `TlsTransport`, the adapter to the message-layer `Transport` interface |
| `src/tls_transport.cpp` | 45 | the adapter's three methods |

## Configuration: everything operator-supplied

`TlsConfig` has five fields, and the header says identity and peer trust are **always supplied
by the node operator** — nothing is generated automatically:

| Field | Meaning | Node flag (part 13) |
|---|---|---|
| `certificate_file` | local certificate PEM | `--tls-cert` |
| `private_key_file` | local private key PEM | `--tls-key` (never generated automatically) |
| `ca_file` | the CA to verify the peer chain and server name against | `--tls-ca` |
| `peer_name` | the DNS name (or IPv4) expected from a CA-verified server certificate | `--tls-server-name` (defaults to the peer IPv4) |
| `peer_fingerprint` | SHA-256 of the peer leaf certificate, 64 hex | `--tls-fingerprint` |

`--tls-ca` and `--tls-fingerprint` are mutually exclusive: either a CA verifies the chain and
name, or one exact leaf certificate is pinned.

## The context and the connection

`TlsContext` is non-copyable and comes from one of two factories: `make_server(config, error)`
for the listening side, `make_client(config, error)` for the dialling side. From a context,
`accept(socket, error, deadline)` and `connect(socket, error, deadline)` perform the TLS
handshake over an already-connected socket and return a `Conn`. A `Conn` speaks exactly the
same three primitives as the plaintext socket layer: `send_all(bytes, error, deadline)`,
`recv_exact(count, out, error, deadline)` — and every call takes a `Deadline`, so a slow peer
cannot hold a handshake or a read forever. `certificate_fingerprint()` exposes the local
certificate's SHA-256; `peer_certificate_fingerprint()` the remote one, for logging and for
the identity checks that combine TLS with the hello signature (part 20).

## Trust modes in the verification callback

The interesting code is the verification callback `defer_untrusted_chain_to_pin()`. With a
CA configured, OpenSSL verifies the chain as usual. With a fingerprint pin instead of a CA,
self-signed and untrusted-chain errors are *deferred* — the connection is not rejected at the
X509 layer; instead the leaf certificate's SHA-256 is computed and must equal the pinned
fingerprint. The deferred error cases are enumerated: a depth-zero self-signed certificate, a
self-signed certificate in the chain, and both "unable to get issuer" errors. Anything else
still fails verification. The result: an operator can run a four-validator devnet with
self-signed certificates and pin each peer, or run a CA and verify names — but cannot have
neither.

## The transport adapter

`TlsTransport` implements the `Transport` interface (the same interface the plaintext layer
implements, part 11): `send_all`, `recv_exact`, `shutdown`. The caller owns the socket and
must keep it alive for the transport's lifetime; the transport holds the context and the
connection. Because the interface is identical, everything above the transport — the message
framing, the hello exchange, the consensus and sync flows of parts 8, 10 and 11 — runs
unchanged over TLS.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_tls.cpp` | context creation, trust modes, fingerprint pinning, the verification callback |
| `tests/test_tls_transport.cpp` | the adapter over a real handshake: send, receive, deadlines |
| `tests/test_node_tls.cpp` | two real nodes with `--tls-*` flags through the part 13 surface |

The run book for generating the certificates is `docs/tls-operations.md`.

## Boundaries and observations

- **TLS 1.3 only.** The implementation is written against TLS 1.3; there is no downgrade
  switch.
- **No certificate generation.** The node never creates keys or certificates; the operator's
  run book does.
- **Loopback API is not TLS.** The HTTP API (part 14) is plaintext on 127.0.0.1 by design;
  TLS protects peer connections, not the loopback API.
- **Fingerprints bind one certificate.** Rotating a pinned peer's certificate is an operator
  action: change the `--tls-fingerprint` on every peer that pins it.
- **Plaintext remains the default.** Without the TLS flags, peer connections are plaintext;
  the handshake's identity proof (part 20) still applies on top of either transport.

The structure, trust modes, deferred-error list and test names above are taken from
`include/taz/tls.hpp`, `src/tls.cpp`, `include/taz/tls_transport.hpp`,
`src/tls_transport.cpp`, `tools/taznode/main.cpp` and `tests/test_tls*.cpp`,
`tests/test_node_tls.cpp` at this commit. Anything not exercised by the named tests is marked
not verified rather than assumed.
