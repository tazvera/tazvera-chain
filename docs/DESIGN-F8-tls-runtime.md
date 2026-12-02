# TLS Runtime Integration Design (F8)

## Status

Design proposal only. The TLS classes are currently a foundation: `TlsContext`, `TlsContext::Conn`, and `TlsTransport` exist, but the node's peer path still constructs `PlainTransport`. This document does not claim that TLS is enabled or that peers are authenticated.

## Existing foundation: blockers to runtime use

The current API is not sufficient to safely enable TLS:

- `make_server()` and `make_client()` generate fresh self-signed certificates and private keys at runtime. The fingerprints therefore change on restart and cannot serve as stable operator pins.
- There is no API to load an operator-managed certificate/private key.
- The server currently accepts any client certificate at the TLS verification callback; callers must compare the peer fingerprint after handshake.
- The client does not verify the server certificate itself; callers must compare its fingerprint after handshake.
- The current client/server certificate behavior is mutual-certificate presentation, not a conventional server-authenticated TLS configuration.

These are implementation blockers, not just missing CLI flags. Do not wire the current factories directly into production node modes.

## Goals

- Make encrypted peer transport an explicit operator choice; never silently change existing plaintext behavior.
- Use TLS 1.3 only and preserve existing message framing, deadlines, identity handshake, allowlist, and sync budgets.
- Refuse a connection before chain sync if the configured TLS trust check fails.
- Keep loopback development simple, while making non-loopback plaintext visibly unsafe.
- Fail closed on certificate, key, handshake, or pin errors.

## Trust model

TLS encryption alone does not establish a TAZVERA peer identity. The node-level signed hello/auth transcript remains the identity proof. TLS certificate fingerprint pinning is an independent transport trust check.

For the first runtime slice, require an explicit peer certificate SHA-256 fingerprint on outbound `--peer` connections when TLS is enabled. Inbound `--serve` must require an explicit operator-provided certificate and private key, and accept only clients whose certificate fingerprint is in an explicit trust list. Do not make a self-signed or generated certificate automatically trusted. Do not add a “trust any certificate” production mode.

The existing identity allowlist remains a separate post-handshake authorization check. A TLS fingerprint pin must not bypass `--require-identity` or `--allow-peer`.

## CLI shape

- `--tls`: enable TLS for the selected peer mode; no implicit fallback to plaintext.
- `--tls-cert <path>` and `--tls-key <path>`: operator-managed server certificate and private key; required for TLS listening.
- `--tls-peer-fingerprint <64-hex>`: required for a TLS outbound peer; compare in constant time with the peer certificate SHA-256 fingerprint.
- `--tls-client-fingerprint <64-hex>`: repeatable inbound client-certificate pins; require at least one for TLS listening.
- Reject TLS flags in modes that do not open a peer connection. Reject certificate/key flags without `--tls`. Never log private key material.

The first implementation must add explicit certificate/key loading and make the client/server certificate roles configurable before these flags can be enabled.

## Connection lifecycle

1. Validate all CLI combinations and read/validate configured certificate and key material before opening the listener or dialing.
2. Establish TCP using the existing bounded connect/accept path.
3. Perform the TLS handshake under the same absolute deadline used by the node's authenticated peer handshake. A stalled TLS peer must not reset the timeout by trickling bytes.
4. Check the peer certificate fingerprint against the configured pin set; on absent certificate, malformed certificate, mismatch, or TLS failure, close the socket and do not start the TAZVERA hello.
5. Wrap the established TLS connection in `TlsTransport`; pass that transport to the existing peer handler without changing protocol ordering or sync logic.
6. Keep the socket alive longer than the transport and its TLS connection. Shutdown the transport before closing the socket.
7. Never retry a failed TLS connection as plaintext.

## Implementation slices

1. **Context/config API:** add stable certificate/key loading, explicit client/server certificate roles, and fingerprint-verification APIs. Do not expose the current ephemeral-certificate factories as a production mode.
2. **Node wiring:** choose `TlsTransport` or `PlainTransport` at the connection boundary for both inbound and outbound peers. Preserve existing plaintext behavior only when `--tls` is absent.
3. **CLI validation:** enforce required certificate/key/pin combinations and reject contradictory flags before networking starts.
4. **Tests:** use local generated test certificates only in tests. Cover valid TLS peer exchange; wrong/missing fingerprint; expired or malformed certificate; missing server key/cert; stalled handshake deadline; TLS failure never falling back to plaintext; existing plaintext path unchanged; authenticated hello and allowlist still enforced over TLS.
5. **Docs:** document certificate creation/rotation, fingerprint distribution out-of-band, firewall exposure, and that TLS encryption is not consensus/finality.

## Acceptance criteria

- No peer data or hello is exchanged before TLS and fingerprint checks succeed when `--tls` is enabled.
- A TLS failure is a hard failure with a useful error and closed socket.
- TLS and plaintext modes both pass existing node integration tests.
- New tests prove the fingerprint check is not replaced by the node identity allowlist.
- Linux, Windows, sanitizer, and fuzz workflows pass.
- Public testnet instructions continue to say “not ready” until a separate cross-machine test demonstrates the TLS path.

## Explicit non-goals

This work does not implement consensus/finality, peer discovery, DNS/IPv6, certificate authority infrastructure, automatic certificate rotation, or production key storage. It does not make the prototype ready for public deployment.
