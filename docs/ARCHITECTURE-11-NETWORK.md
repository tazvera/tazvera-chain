# Tazvera Chain — architecture, part 11 of 100: network

This is the eleventh of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 10 is gossip; this part is the room called "network": the sockets, the frame and
chunk rules, the typed messages, the hello and authenticated handshake, TLS, the peer limits,
and transaction relay that carry one node's conversation with another.

The network layer is deliberately small and synchronous. One node handles one peer at a time
on its serving path, and its outbound mode connects, exchanges, closes and repeats. There are
no background reader threads, no peer discovery, no multiplexed connections and no gossip
protocol in the academic sense. Every message is a length-prefixed frame on one `Transport`;
the transport is either a plain socket or a TLS 1.3 session. The same message functions and
the same handshake decision run over both.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/net.hpp` | `socket_t`, `Socket`, `Listener`, message-type constants, buffer limits, `net_startup()` / `net_cleanup()`, address helpers, `listen_loopback()`, `listen_on()`, `connect_loopback()`, `connect_to()`, raw `send_all()` / `recv_exact()`, `Deadline`, `Transport`, `PlainTransport`, `accept_one()`, `send_message()`, `recv_message()`, `exchange_hello()`, `exchange_authenticated_hello()` |
| `src/net.cpp` | the socket wrappers and deadlines, IPv4 validation, nonblocking connect, `select`-based accept, framing and chunking, hello/auth exchange |
| `include/taz/hello.hpp`, `src/hello.cpp` | `Hello`, `encode_hello()`, `decode_hello()`, `check_peer()`, `hello_for()`, hello signing and identity checks |
| `include/taz/auth.hpp`, `src/auth.cpp` | `kAuthDomain`, `auth_transcript()`, `AuthMessage`, `encode_auth()`, `decode_auth()`, `sign_auth()`, `auth_ok()` |
| `include/taz/peer_limits.hpp`, `src/peer_limits.cpp` | `outbound_retry_delay_seconds()`, `PeerRateLimiter`, `AuthenticatedPeerSyncLimiter`, `GlobalSyncBudget` |
| `include/taz/tx_relay.hpp`, `src/tx_relay.cpp` | `TxRelayState`, relay batch encoding/decoding, `filter_tx_relay_for_peer()`, `encode_tx_relay_batch()`, `send_tx_relay_batch()`, `receive_tx_relay_batch()` |
| `include/taz/tls.hpp`, `src/tls.cpp` | `TlsConfig`, `TlsContext`, `TlsContext::Conn`, TLS 1.3 setup, verification modes and handshake/read/write deadlines |
| `include/taz/tls_transport.hpp`, `src/tls_transport.cpp` | `TlsTransport`, the `Transport` adapter over an established `TlsContext::Conn` |
| `include/taz/types.hpp` | `Hash32`, `Address`, `PubKey`, `PrivKey`, `Signature`, `PROTOCOL_VERSION` (`3`), `CHAIN_ID` (`"tazvera-local-prototype-v1"`) |
| `tools/taznode/main.cpp` | all node-side network wiring: CLI flags, listeners, dialler, handshake calls, peer limits, sync, fork exchange, transaction relay and consensus exchange |
| `tests/test_net.cpp`, `test_hello.cpp`, `test_auth.cpp`, `test_peer_limits.cpp`, `test_tx_relay.cpp`, `test_tls.cpp`, `test_tls_transport.cpp`, `test_listen_on.cpp`, `test_connect_to.cpp`, `test_node_tls.cpp`, `test_node_listen_on.cpp`, `test_node_connect_to.cpp` | the tests listed under "Tests" at the end |

Constants used by this part:

| Name | Value | Where used |
|---|---|---|
| `kTimeoutMs` | `3000` | default per-call socket timeout set on accepted/connected sockets and as the cap on a deadline-derived socket timeout |
| `kMaxPayloadBytes` | `8 * 1024 * 1024` (8 MiB) | maximum reassembled logical payload for ordinary messages |
| `kMaxWireMessageBytes` | `64 * 1024` (64 KiB) | maximum complete wire frame, including the 4-byte length and 1-byte type |
| `kMaxStreamBytes` | `32 * 1024 * 1024` (32 MiB) | bound on the `total_chunks` field in a chunk envelope |
| `kMaxTxRelayMessageBytes` | `64 * 1024` | cap on a transaction relay payload (both sender and receiver) |
| `kMaxHelloBytes` / `kMaxHelloLine` | `768` / `160` | maximum hello payload size and maximum hello line length |
| `kMaxConsensusProposalBytes` | `1024 * 1024` | one proposal (a block in export JSON) |
| `kMaxConsensusVoteMessageBytes` | `234` | exact frame payload length for a vote |
| `kMinConsensusCertificateMessageBytes` / `kMaxConsensusCertificateMessageBytes` | `752` / `986` | allowed certificate payload sizes (50-byte header plus 3 or 4 votes) |
| `kChunkData` (local constant) | `65518` | `kMaxWireMessageBytes - 5 - 13` bytes of payload per chunk frame |
| `kTxRelayMaxTransactions` | `16` | maximum transactions in one relay batch |
| `kTxRelayMaxTransactionBytes` | `8 * 1024` | maximum JSON size of one transaction in a relay batch |
| `kTxRelayRememberedIds` / `kTxRelayMaxOriginEntries` / `kTxRelayMaxTrackedPeers` | `4096` / `65536` / `256` | relay cache bounds |
| `kMaxBlocksPerSync` | `200` | node-side cap on blocks sent or expected in one sync exchange |
| default outbound connect timeout | `10000` ms | `connect_to()` default `timeout` |
| `PeerRateLimiter` defaults | `12` attempts / `60` s, cooldown after `3` failures for `30` s, `1024` sources | anonymous inbound connection limits |
| `AuthenticatedPeerSyncLimiter` defaults | `4` attempts / `60` s, `1024` identities | post-authentication sync attempts |
| `GlobalSyncBudget` defaults | `32 MiB` and `800` block units / `60` s | process-wide inbound sync work |

## Sockets and deadlines

`net_startup()` calls `WSAStartup` on Windows and does nothing else; `net_cleanup()` calls
`WSACleanup` on Windows. `Socket` is a move-only RAII handle around `socket_t` (`uintptr_t` on
Windows with `INVALID_SOCKET` as the invalid value; `int` with `-1` elsewhere). `close()` is
idempotent and is called by the destructor. `Listener` wraps a listening `Socket` and the real
bound `port` in `uint16_t`.

`is_ipv4_address(text)` accepts only four decimal parts separated by dots, each `0..255`, with
no leading zeros (`01` is refused) and nothing else. It is used both for listening and for
dialling and for TLS peer-name classification.

`listen_on(address, port, out, error, backlog = 4, reuse_address = false)`:

- refuses an invalid address with `"\"<address>\" is not a valid IPv4 address"`;
- creates an IPv4 TCP socket, sets `SO_REUSEADDR` only when `reuse_address` is true and the
  platform supports it (the comment says it is ignored on Windows);
- binds to `address:port` (port `0` lets the OS choose), listens with the given backlog, and
  reads the bound port with `getsockname()` into `out.port`;
- error strings include `"could not create the listening socket"`, `"could not bind
  <address>:<port>"`, `"could not listen"`, and `"could not read the bound port"`.

`listen_loopback(port, out, error, backlog)` is exactly `listen_on("127.0.0.1", ...)`;
there is no argument that changes that address. `connect_loopback()` creates a blocking
socket, connects to `127.0.0.1:port`, and installs the default socket timeout (`kTimeoutMs`).

`connect_to(address, port, out, error, timeout = 10 s)` validates the IPv4 string before
creating a socket, creates a socket, puts it in nonblocking mode for the connect, and uses
`select()` for writability/failure until the requested timeout. A refused connection fails
with `"could not connect to <address>:<port>"`; no answer within the timeout fails with
`"could not connect to <address>:<port>: no answer within <N>s"` (rounded up). On success it
returns the socket to blocking mode and installs the default socket timeout.

`accept_one(listener, out, error, deadline, peer_ipv4)` accepts one connection. With no
deadline it blocks. With a deadline it uses `select()` with the remaining time (rounded down
to milliseconds); if the deadline has passed or `select` times out, the error is
`"no peer arrived in time"`. Other failures are `"waiting for a peer failed"`, `"could not
accept a connection"`, and `"could not read the connecting peer's IPv4 address"`. The accepted
socket gets the default `kTimeoutMs` timeout, and when `peer_ipv4` is non-null it is filled
with `getpeername()` rendered as a dotted-quad string. `accept_one` always checks the listener
`Socket`'s validity through the socket calls; callers normally call `accept_one(listener.socket, ...)`.

`send_all(socket, bytes, error)` loops until all bytes are sent, using `MSG_NOSIGNAL` on
POSIX so a peer hang-up becomes an error rather than `SIGPIPE`; failure reports `"the
connection closed while sending"`. `recv_exact(socket, count, out, error, deadline)` clears
`out`, never reserves `count` up front (it grows a 16 KiB temporary buffer as bytes actually
arrive), and checks the absolute deadline on every iteration. When a deadline is present it
sets the socket's send/receive timeouts to `min(remaining, kTimeoutMs)` before each read; an
expired deadline reports `"the peer took longer than the time allowed for this exchange"`.
A closed connection reports `"the connection closed while receiving"`; a socket timeout
reports `"timed out waiting for the peer"`; other reads report `"receive failed"`.

`Deadline` is `std::chrono::steady_clock::time_point`; `no_deadline()` is
`Deadline::max()`, which means only the per-call socket timeout applies. A real deadline is
absolute: it cuts off a peer that trickles bytes slowly, not three seconds after each byte.

## Transport and message framing

`Transport` is the interface the message layer is written against:

```cpp
virtual bool send_all(std::string_view bytes, std::string* error, Deadline deadline) = 0;
virtual bool recv_exact(std::size_t count, std::string& out, std::string* error, Deadline deadline) = 0;
virtual bool prepare_send(Deadline deadline, std::string* error);   // default true
virtual void shutdown() noexcept = 0;
```

It is non-copyable and owns no socket. `PlainTransport` wraps a `const Socket&` (it does not
own or close the socket), delegates to the free socket functions, applies the deadline to the
socket timeouts in `prepare_send()` and calls `shutdown(SHUT_RDWR)`/`shutdown(SD_BOTH)` in
`shutdown()`. `TlsTransport` is the same adapter over an established TLS session; it is
described below.

### Frame format

Every frame on the wire is:

```
u32 big-endian payload length | u8 message type | payload bytes
```

The length counts the payload only. Because the frame includes the 5-byte prefix,
`read_frame` refuses a length for which `length + 5 > kMaxWireMessageBytes` with `"message
too large"` before reading the type byte or allocating the body, and calls
`transport.shutdown()`. The type byte is read next; `read_frame` checks the fixed consensus
sizes before reading the payload:

- a vote (`10`) must have payload length exactly `234`;
- a certificate (`11`) must have payload length in `[752, 986]`;
- every other type is bounded later.

A wrong consensus size fails with `"consensus message size is outside its fixed limit"` and
shuts the transport down. A zero-length payload is accepted and returns an empty string.

### Sender: `send_message()`

The logical message is checked before any byte is written:

1. If a deadline is given and already passed, fail with `"the peer took longer than the time
   allowed for this exchange"`.
2. Fixed-size consensus payload checks run (vote `== 234`, certificate `752..986`), failing
   with `"consensus message size is outside its fixed limit"`.
3. `transport.prepare_send(deadline, error)` is called once.
4. Sending type `kMsgChunk` itself, any payload larger than `kMaxPayloadBytes`, or a
   `kMsgTxRelay` payload larger than `kMaxTxRelayMessageBytes`, is refused with `"payload too
   large"`.
5. If `payload.size() + 5 <= kMaxWireMessageBytes`, the legacy single frame is sent exactly as
   before.
6. Otherwise the payload is split into chunk frames, each a `kMsgChunk` (`8`) frame whose
   payload is:

```
u8 original_type | u32 stream_id | u32 index | u32 total_chunks | chunk bytes
```

Chunk data is at most `kMaxWireMessageBytes - 5 - 13 = 65518` bytes. The stream id comes from
a process-global atomic counter starting at 1 and skipping zero. `total_chunks` is
`ceil(payload.size() / kChunkData)` and must fit in `u32`. Every frame, chunk or not, is at most
`kMaxWireMessageBytes` bytes including its 5-byte prefix.

The deadline is checked and passed to the transport for the whole logical message; a partial
send fails as soon as the transport reports failure.

### Receiver: `recv_message()`

`recv_message()` reads one frame with `read_frame()`:

- If the frame is not `kMsgChunk`, it validates the consensus fixed sizes, the
  `kMaxPayloadBytes` limit, and the `kMaxTxRelayMessageBytes` limit for type `kMsgTxRelay`
  (errors `"payload too large"`, with shutdown on failure), then returns the type and payload.
- If the frame is `kMsgChunk`, it treats the payload as a chunk envelope and reassembles:

1. Envelope must be at least 13 bytes; otherwise `"message too large"`.
2. The original type byte must not be `kMsgChunk` (`"invalid original message type"`).
3. Original type `kMsgConsensusVote` or `kMsgConsensusCertificate` is refused before any body
   allocation with `"consensus messages must not be chunked"`.
4. The assembled limit is `kMaxTxRelayMessageBytes` for `kMsgTxRelay`, otherwise
   `kMaxPayloadBytes`.
5. `total_chunks` must be nonzero and `<= kMaxStreamBytes`, else `"stream too large"`.
6. `index` must be 0, else `"chunk out of order"`. A first chunk with no data bytes is
   `"message too large"`.
7. Each following frame must be another `kMsgChunk` with the same original type, stream id,
   total count and the exact next index. Violations report `"incomplete stream"`,
   `"original_type changed"`, `"total_chunks changed"`, or `"chunk out of order"`. Each
   chunk must carry at least one byte; growth is checked against the assembled limit before
   appending (`"payload too large"`). A non-chunk frame in the middle is `"incomplete stream"`.
8. After the last chunk the assembled bytes are checked against the limit once more and returned
   with the original type.

Protocol violations in framing/chunking call `transport.shutdown()` so nothing more is read
from that peer. A failure of the very first `recv_exact()` (including a timeout or close) just
returns the transport error without calling `shutdown()`; a failure while waiting for a later
chunk is reported as `"incomplete stream"` after shutdown.

### Message types

| Value | Constant | Meaning |
|---|---|---|
| `1` | `kMsgHello` | the `TAZHELLO/1` text handshake (bounded by `kMaxHelloBytes`) |
| `2` | `kMsgChain` | a whole chain in export format |
| `3` | `kMsgBlocks` | one block in export JSON (`block_to_json()`) |
| `4` | `kMsgWant` | "give me your block at this height", decimal payload |
| `5` | `kMsgNoBlock` | "I do not have that block"; also carries a refusal reason in the node |
| `6` | `kMsgAuth` | two-line identity proof bound to this connection |
| `7` | `kMsgAccept` | accepter confirming it will talk to this peer (empty payload) |
| `8` | `kMsgChunk` | transport chunk envelope (`original_type`, stream id, index, total) |
| `9` | `kMsgTxRelay` | bounded batch of signed transactions for peer relay (max 64 KiB) |
| `10` | `kMsgConsensusVote` | protocol-4 only: exactly one canonical vote (exact 234 bytes) |
| `11` | `kMsgConsensusCertificate` | protocol-4 only: one 3-or-4-vote certificate (752..986 bytes) |
| `12` | `kMsgConsensusProposal` | protocol-4 only: one block in export JSON offered for the current height (max 1 MiB) |
| `13` | `kMsgConsensusEnd` | protocol-4 only: empty marker ending one side's consensus batch |

The consensus message formats and the consensus runtime that produces and consumes them
belong to parts 7–9; this part owns only their transport types and framing limits.

## Hello: claiming a chain

`Hello` carries `protocol_version` (default `PROTOCOL_VERSION` = 3), `chain_id` (default
`CHAIN_ID`), the 32-byte `genesis_commitment`, `best_height`, `state_root`, `tip_hash`, the
32-byte connection `nonce`, `pubkey`, and optional `has_address`/`address` and `signature`.

`encode_hello()` writes canonical text:

```
TAZHELLO/1
proto=<uint32 decimal>
chain=<chain_id>
genesis=<64 hex>
height=<uint64 decimal>
root=<64 hex>
tip=<64 hex>
nonce=<64 hex>
address=<40 hex>          (only when has_address)
pubkey=<64 hex>           (when pubkey is not all zero)
signature=<128 hex>       (when pubkey is non-zero and signature is not all zero)
```

`decode_hello()` is strict: it rejects an empty message, `text.size() > kMaxHelloBytes` (768)
with `"message is too large"`, any line longer than `kMaxHelloLine` (160) with `"a line is too
long"`, a wrong header with `"not a TAZVERA hello message"`, unknown or duplicate fields,
missing required fields, non-key=value lines, wrong hex lengths, a chain ID longer than 64 or
empty, a height/proto larger than the field can hold, and a half-present identity pair
(`pubkey` without `signature` or vice versa). `\r` characters are ignored; blank lines between
fields are skipped. The required fields are `proto`, `chain`, `genesis`, `height`, `root`,
`tip`, and `nonce`; `address`, `pubkey` and `signature` are optional. A truncated uint64
height is refused rather than wrapped.

`hello_for(chain)` builds a hello from the local chain: protocol/chain ID constants, the
chain's genesis commitment, current height, state root, and tip hash (zero for an empty
chain), plus a fresh random 32-byte nonce. If the random read fails, it returns the hello with
a zero nonce (and leaves the state root/tip at zero) so the caller can refuse it.

`hello_signable_bytes(hello)` copies the hello with a zero signature and calls
`encode_hello()`; because a zero signature is omitted, the signed bytes are exactly the text
with no `signature=` line. `sign_hello(hello, seed)` derives the public key from the seed,
fills `address` from that public key if no address was supplied, then signs the signable
bytes. `hello_has_identity()` is "pubkey not all zero"; `hello_signature_ok()` requires both a
non-zero pubkey and non-zero signature and verifies the signature over the signable bytes;
`hello_has_nonce()` is "nonce not all zero"; `hello_address()` is
`address_from_pubkey(hello.pubkey)`.

`check_peer(ours, theirs)` performs the chain decision in this order:

1. `theirs.chain_id != ours.chain_id` -> `"different chain ID"`;
2. `theirs.protocol_version != ours.protocol_version` -> `"different protocol version"`;
3. `theirs.genesis_commitment != ours.genesis_commitment` -> `"different genesis commitment"`;
4. all-zero peer nonce -> `"peer sent an all-zero nonce"`;
5. peer nonce equal to ours -> `"peer nonce equals ours (reflected hello)"`;
6. peer announced an address without a pubkey -> `"peer announced an address without an identity key"`;
7. announced address differs from `address_from_pubkey(theirs.pubkey)` -> `"peer address does not match its public key"`.

Otherwise it returns `{true, {}}`. It checks no signature: signature verification is a
separate call, and legacy handshakes may be anonymous. The decision compares what the local
node is (`ours` built from its chain) with what the peer claims; it fails closed.

`exchange_hello(transport, ours, theirs, send_first, error, deadline, their_raw_hello)` is the
compatibility-only exchange. It sends `kMsgHello` and/or receives one according to
`send_first`, requires the received type to be `kMsgHello` (`"the peer did not start with a
hello"`), decodes the payload (`"the peer sent a hello this node cannot read: <why>"`), and
optionally stores the exact payload bytes in `their_raw_hello`. Exactly one end must send
first. It does not call `check_peer()` itself, and it does not authenticate the peer.

## Authenticated handshake and connection-bound identity

The hello alone is not authentication: it can be copied from a recording. The authenticated
handshake adds a fresh nonce per side and a signature over a transcript that contains both
exact hello frames and both nonces.

`auth_transcript(one, one_hello_bytes, two, two_hello_bytes)` builds the canonical byte
string, ordered by the lexicographic comparison of the two nonces (so both sides compute the
same bytes regardless of argument order):

1. the 15-byte domain `TAZVERA-AUTH-V1`;
2. for the first and then the second hello: `u32` big-endian `protocol_version`, `u32`
   big-endian `chain_id` length followed by its bytes (maximum 256 bytes), and the 32-byte
   `genesis_commitment`;
3. the 32-byte first nonce, then the 32-byte second nonce;
4. `u32` length plus the exact first raw hello bytes (maximum `kMaxHelloBytes` = 768);
5. `u32` length plus the exact second raw hello bytes (same bound).

If a chain ID or hello exceeds its limit, the function returns an empty string. The title
domain is 15 bytes by design, asserted with `static_assert`. The exact raw hello bytes are
used, never a re-encoding, so both sides sign what actually travelled.

`AuthMessage` holds a 32-byte `pubkey` and a 64-byte `signature`. `encode_auth()` writes:

```
pubkey=<64 hex>
signature=<128 hex>
```

`decode_auth()` rejects empty input (`"the auth message is empty"`), input larger than 512
bytes (`"the auth message is too large"`), any line not ending in `\n`, any line without `=`,
duplicate fields, unknown fields, wrong-length hex, and missing required fields.
`sign_auth(message, seed, transcript)` refuses an empty transcript and an all-zero seed
(Ed25519 would otherwise accept the zero seed), derives the public key, and signs the
transcript bytes. `auth_ok(message, transcript)` refuses an empty transcript and an all-zero
public key, then verifies the signature.

`exchange_authenticated_hello(transport, ours, private_seed, theirs, send_first, error,
deadline)`:

1. Generates a fresh random nonce into `ours.nonce` unconditionally (never trusts a reused
   nonce), failing with `"could not generate a fresh local nonce"`.
2. Refuses an all-zero seed with `"local identity key is empty"`.
3. Signs the local hello with `sign_hello()` (`"could not sign the local hello"`).
4. Encodes the raw local hello and calls `exchange_hello()` to exchange `kMsgHello` frames.
5. Calls `check_peer(ours, theirs)`; failure is `"peer hello refused: <reason>"`.
6. Requires `theirs` to have an identity (`"peer did not prove an identity"`) and a valid
   hello signature (`"peer hello identity signature is invalid"`).
7. Builds the transcript from both exact raw hello frames; failure is `"could not build the
   authentication transcript"`.
8. Signs the transcript (`"could not sign the authentication transcript"`), sends a `kMsgAuth`
   frame, receives one (`"the peer did not send an authentication proof"`), decodes it
   (`"the peer sent an invalid authentication proof: <why>"`), requires the proof key to equal
   the hello's pubkey (`"the authentication key does not match the signed hello"`), and
   verifies the proof over the transcript (`"the peer's connection-bound identity proof is
   invalid"`).

The handshake proves control of a key on this connection. It does not by itself decide
whether that key is allowed to sync; the node's allowlist and policy checks happen afterwards.

## TLS 1.3 transport

`TlsConfig` holds `certificate_file`, `private_key_file`, `ca_file`, `peer_name`, and
`peer_fingerprint`. Identity and trust are supplied by the operator; no certificate or key is
generated automatically.

`TlsContext::make_server(config, error)` and `make_client(config, error)` both:

- create an OpenSSL context and pin minimum and maximum protocol versions to TLS 1.3
  (`"could not pin TLS 1.3"`);
- load the local certificate chain and unencrypted private key (`"TLS requires both --tls-cert
  and --tls-key"`, `"cannot load TLS certificate file"`, `"cannot load TLS private key file"`,
  `"TLS certificate and private key do not match"`). The password callback always fails, so an
  encrypted PEM key is rejected rather than prompting the terminal;
- require exactly one of `ca_file` or `peer_fingerprint` (`"TLS requires exactly one of
  --tls-ca or --tls-fingerprint"`);
- record the local leaf certificate's SHA-256 fingerprint for `certificate_fingerprint()`.

Verification modes:

- **CA mode (`ca_file` set).** The CA file is loaded as a trust store and `SSL_VERIFY_PEER` is
  set. Servers also set `SSL_VERIFY_FAIL_IF_NO_PEER_CERT`, so mutual TLS is mandatory in both
  modes. Clients must supply a non-empty `peer_name` (`"CA-verified TLS clients require the
  expected peer DNS name or IPv4 address"`); the verification parameters disable subject-CN
  fallback (`X509_CHECK_FLAG_NEVER_CHECK_SUBJECT`) and partial wildcards
  (`X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS`), and verify the name as an IP SAN when
  `is_ipv4_address(peer_name)` is true, otherwise as a DNS host. Clients send SNI for DNS names
  only, never for IP literals.
- **Fingerprint-pin mode (`peer_fingerprint` set).** The text must be exactly 64 hex
  characters. The verification callback deliberately defers only issuer-chain errors
  (`DEPTH_ZERO_SELF_SIGNED_CERT`, `SELF_SIGNED_CERT_IN_CHAIN`, `UNABLE_TO_GET_ISSUER_CERT`,
  `UNABLE_TO_GET_ISSUER_CERT_LOCALLY`, `UNABLE_TO_VERIFY_LEAF_SIGNATURE`); certificate
  validity dates, malformed certificates and other verification failures still fail the
  handshake. After the handshake, the peer leaf certificate is hashed with SHA-256 and compared
  with the expected fingerprint using `CRYPTO_memcmp`; mismatch is `"TLS peer certificate
  fingerprint mismatch"`. Pinning does not require `peer_name`.

`TlsContext::accept(socket, error, deadline)` and `connect(socket, error, deadline)` attach
the socket to an OpenSSL session and run the handshake with an absolute deadline. Nonblocking
socket mode plus `select()` with the remaining deadline bounds each `WANT_READ`/`WANT_WRITE`
wait. A `TimeoutGuard` saves the socket's original receive/send timeouts and restores them on
every exit, pass or fail; deadline expiry reports `"TLS handshake deadline expired"`, and a
stalled peer is distinguished from a real syscall error. `TlsContext::Conn` provides
`send_all()`, `recv_exact()`, and `peer_certificate_fingerprint()`. Its send/receive loops
honour the absolute deadline and use nonblocking/select handling for TLS writes as well as
reads, so a stalled peer cannot restart the timeout on each partial write. A context made as
server refuses `connect()`, and a client context refuses `accept()`.

`TlsTransport(socket, context, connection)` implements `Transport` by forwarding
`send_all()` and `recv_exact()` to the `Conn`. If the connection pointer is null it fails with
`"TLS connection is not established"` and clears `out` on receive. `prepare_send()` is
intentionally inherited from `Transport` (no-op), and `shutdown()` shuts down the underlying
socket in both directions and resets the connection. The caller keeps the `Socket` alive for
the transport's lifetime.

HTTPS (`--api`) is separate and not part of this TLS path; the API is plaintext loopback HTTP.

## Peer limits and retry policy

`outbound_retry_delay_seconds(base, failures, max = 300)`:

- `base == 0` returns `0`;
- `failures == 0` returns `base`;
- otherwise the cap is `max(base, max)` so the configured poll interval is never shortened;
- the delay doubles once per failure after the first, saturating at the cap without overflow.

Thus `--every 10` with failures 1, 2, 3, 4 waits 10, 20, 40, 80 seconds; a base above 300 is
preserved and capped at itself.

`PeerRateLimiter` is keyed by a source string (the inbound peer's IPv4 string in the node).
`allow(source, now)` refuses an empty source, enforces a source-entry cap
(`max_tracked_sources`, default 1024; pruning entries whose cooldown is over and whose
`last_seen` is at least `max(window, failure_cooldown)` old), blocks while `now <
blocked_until`, resets the attempt count when the window has elapsed, and refuses once
`attempts >= max_attempts_per_window` (default 12 per 60 s). It increments `attempts` when
allowing. `record_result(source, success, now)` resets consecutive failures and clears the
cooldown on success; on failure increments consecutive failures and, on reaching
`failures_before_cooldown` (default 3), sets `blocked_until = now + failure_cooldown`
(default 30 s) and resets the failure counter. Construction clamps zero/negative
configuration values to at least 1 attempt, 1 second window, 1 failure and 1 tracked source,
with negative cooldown becoming zero.

`AuthenticatedPeerSyncLimiter` is the analogous post-authentication budget keyed by identity
string (the hex address derived from the proven key). Defaults are 4 attempts per 60-second
window and 1024 tracked identities; it has no failure cooldown or success recording. It
refuses an empty identity and enforces the tracked-identity cap after pruning entries unseen
for a window.

`GlobalSyncBudget` is a single process-wide counter over `(bytes, block units)` per 60-second
window. `consume(bytes, blocks = 1, now)` resets the window when at least `window` has elapsed
since it started, then refuses (without partial charging) if either addition would exceed
`max_bytes_per_window` (default 32 MiB) or `max_blocks_per_window` (default 800). On success it
adds both. The node configures the block limit from `--sync-budget-blocks` (default 800, range
1..1,000,000) so its TCP peer workers (block receive, fork validation) share one aggregate cap.

## Transaction relay

`TxRelayState` tracks three bounded caches:

- `seen_`: txids seen in relay batches, in insertion order, trimmed to
  `kTxRelayRememberedIds` (4096);
- `origins_`: for each txid, the set of peer ids that sent it, with a FIFO order trimmed to
  `kTxRelayMaxOriginEntries` (65,536); `came_from(id, peer_id)` tells whether that peer already
  supplied the transaction;
- `send_cursors_`: the last txid sent to each peer id, limited to `kTxRelayMaxTrackedPeers`
  (256); when full, the oldest map entry is erased. A cursor advances only after a successful
  batch send with at least one transaction.

Wire payload for `kMsgTxRelay`:

```
"TXR1" | u16 big-endian count | repeated (u32 big-endian JSON length | transaction JSON)
```

`encode_tx_relay_batch(transactions, payload, error)` enforces at most 16 transactions, at most
8 KiB JSON per transaction, and total payload at most `kTxRelayMaxBytes` (`64 KiB`, including
the 6-byte header and repeated 4-byte lengths). The node's own `kMaxTxRelayMessageBytes` limit
is the same 64 KiB; `recv_message()` allows a chunked relay batch only up to that assembled
size.

`filter_tx_relay_for_peer(pending, state, peer_id)` selects a batch from the mempool pending
list:

- if a cursor exists for that peer and its txid is still in the pending list, start just
  after it (wrapping modulo the list size); otherwise start at the beginning;
- walk the pending list cyclically, skipping any transaction whose txid `came_from()` that
  peer, whose JSON is empty, larger than 8 KiB, or which would exceed the payload limit;
- stop at 16 selected transactions; the initial byte budget is 6 (the header), and each
  selected transaction adds 4 + JSON length.

`send_tx_relay_batch()` filters, encodes, sends one `kMsgTxRelay` message, and advances the
peer cursor to the last selected txid on success. `receive_tx_relay_batch()`:

- if no deadline is given, uses `now + 3 s`;
- calls `recv_message()`; failures whose error is exactly `"timed out waiting for the peer"`,
  `"the connection closed while receiving"`, or `"the peer took longer than the time allowed
  for this exchange"` are treated as benign (`return true` with empty stats); other receive
  failures return false;
- if the received type is not `kMsgTxRelay`, ignores it and returns true (the caller can use
  this as an optional relay step);
- validates the header and size (`"invalid transaction relay batch header or size"`), count
  (`"transaction relay batch exceeds the transaction count limit"`), each item length
  (`"truncated transaction relay item length"`, `"invalid transaction relay item length"`),
  and requires no trailing bytes (`"trailing bytes in transaction relay batch"`);
- parses each transaction with `parse_transaction_text()`; a parse failure increments
  `stats.rejected` and skips that item rather than failing the batch;
- under a shared lock on `chain_lock` and a lock on `pool_lock` (always chain then pool),
  for each parsed transaction: an already-seen txid is remembered for this peer and counted
  as a duplicate; otherwise `pool.submit()` against the current chain state: success is
  remembered and counted accepted, `Reject::Duplicate` is remembered and counted duplicate,
  and any other rejection is counted rejected (not remembered).

## How the node uses the network

### Modes and options

The node has three mutually exclusive peer modes (`--listen`, `--serve`, `--peer`):

- `--listen <port>` waits for one peer on the listen address (default `127.0.0.1`) and stops;
- `--serve <port>` accepts peers sequentially up to `--max-peers` (default 5, range 1..1000), or
  indefinitely when `--produce-every` or the consensus runtime is active and `--max-peers` is
  not given;
- `--peer <address>:<port>` connects, syncs, and stops; a bare `<port>` means `127.0.0.1:<port>`.
  The address part must pass `is_ipv4_address()`. With `--every <seconds>` (1..3600), the
  process reconnects repeatedly; `--retries <n>` (0..1000, default 3, 0 = forever) is the
  consecutive-failure limit.

`--listen-on <address>` selects the IPv4 address for `--listen`/`--serve`; it is validated
with `is_ipv4_address()` and defaults to `127.0.0.1`. It cannot be combined with `--peer`, and
is refused with no listening mode. Both the bind-time address failure (an address not on this
machine) and a preflight failure exit with code 3; argument errors exit with code 2 before the
chain is changed or a socket is opened. `--listen-on` validation errors and bad `--peer`
syntax leave the chain file untouched.

`--identity <keyfile>` loads a key file, checks that the public key belongs to the private
seed, and enables identity on the connection. `--require-identity` requires `--identity` at
argument parsing time and forces the authenticated handshake. `--allow-peer <40-hex>` and
`--allow-peer-file <path>` build a set of allowed peer addresses; both require
`--require-identity`, are validated before the chain is loaded, and an empty allowlist denies
all peers.

TLS options (`--tls-cert`, `--tls-key`, `--tls-ca`, `--tls-fingerprint`,
`--tls-server-name`) are validated before loading: TLS requires both cert and key, exactly one
of CA or fingerprint, and one of `--listen`/`--serve`/`--peer`. `--tls-server-name` requires
`--peer` with `--tls-ca`; when omitted in CA client mode it defaults to the `--peer` IPv4
address. Before opening any listener or dialling, the node runs a TLS context preflight:
`make_server` for listening modes, `make_client` for `--peer`; failure prints `"taznode: TLS
configuration failed: <error>"` and exits 3.

`--consensus-peer <IPv4>:<port>` (repeatable), `--consensus-timeout-ms` (100..60000) and
`--consensus-state` are protocol-4 `--serve` options; they are refused with TLS or
`--produce-every`.

Other networking limits and options:

- `--sync-budget-blocks` sets `GlobalSyncBudget::Config::max_blocks_per_window` (default 800);
- `--serve-timeout` (1..3600 s) bounds a listener's total wait; `accept_one` is called with a
  deadline at the minimum of the serve deadline, next block time (when producing), and next
  consensus tick (when consensus runs);
- a plaintext non-loopback listener or dialler prints a warning that the connection is
  plaintext and suggests identity/TLS options; loopback (`127.*`) has no warning.

### Startup, listening and dialling

`net_startup()` runs before the preflight; listeners call `listen_on(listen_on_address, port,
listener, &net_err, consensus ? 16 : 4, consensus != nullptr)`, so a consensus node asks for
reuse-address so a restarted validator can recover a port in `TIME_WAIT`. The listener prints
`"listening on <address>:<port> - will serve ..."` to stdout (flushed) so tests can wait for
it. A fresh `PeerRateLimiter` is used for anonymous listeners; a consensus node uses separate
configurations with 600 attempts per 60 seconds and cooldown after 50 failures for source IPs,
and 600 attempts per 60 seconds per proven identity.

For each accepted connection on a listener, the node:

1. calls `accept_one()` with the serve/block/consensus deadline, retrying the loop on timeout
   (with 100 ms slack because `select()` may return slightly early);
2. applies the IP limiter `allow(peer_ipv4)`; a refused attempt prints
   `"rate-limited inbound connection from <ip> (attempt budget or failure cooldown)"` and closes
   the socket;
3. starts a 10-second absolute `auth_deadline` measured from acceptance (not per read);
4. if TLS is enabled, creates a server context, calls `context->accept(peer, ..., auth_deadline)`
   and wraps the session in `TlsTransport`; otherwise wraps the socket in `PlainTransport`;
5. calls `handle_peer(transport, false, auth_deadline, peer_ipv4)`;
6. records the result with `ip_limits.record_result(peer_ipv4, peer_ok)` and counts only a
   successful `handle_peer()` towards `--max-peers`; a refused connection prints
   `"refused one connection; still waiting for ..."` and continues.

A `--peer` round loop:

1. calls `connect_to(peer_address, port, socket, &net_err)`; failure prints the error;
2. with TLS, creates a client context and calls `context->connect(socket, &net_err,
   auth_deadline)` and wraps in `TlsTransport`; plain mode uses `PlainTransport`;
3. calls `handle_peer(transport, true, auth_deadline, peer_address)`, then closes the socket;
4. a successful round resets consecutive failures; a failed round increments them and after
   `retries` (unless 0) stops; otherwise when `--every` is set it sleeps `every` seconds after
   success or `outbound_retry_delay_seconds(every, failures)` after failure. One-shot `--peer`
   without `--every` exits after one round.

### `handle_peer()`: handshake, policy, sync and extension phases

`handle_peer(transport, we_speak_first, deadline, peer_id)` is the shared conversation used
by both modes; `we_speak_first` is true for the connector (`--peer` and consensus dials) and
false for the accepter. It builds a fresh `hello_for(chain)` each time, so its announced
height is current for that peer.

**Handshake.** Two paths:

- **Strict (`--require-identity`).** Calls `exchange_authenticated_hello()` with `identity_sk`.
  Failure prints `"authenticated handshake refused: <error>"` and returns false. On success it
  records the peer's key and address (hex of `address_from_pubkey(theirs.pubkey)`) as proven
  and prints that the proof was verified on this connection.
- **Optional-identity compatibility.** Checks the local nonce is non-zero; signs the local
  hello if an identity is configured; calls `exchange_hello()` capturing raw bytes;
  requires the peer hello to have a non-zero nonce; if the hello advertises an identity,
  refuses an invalid hello signature; calls `check_peer()` and refuses on a negative decision.
  It then builds `auth_transcript()` from both hello encodings/raw bytes, signs it if an
  identity key is present, sends its `kMsgAuth` first, receives a `kMsgAuth` reply (any other
  type is refused), decodes it, requires the proof key to equal a signed hello identity when
  one was advertised, treats an all-zero proof pubkey as anonymous, and otherwise verifies
  `auth_ok()` and records the key/address as proven. This path intentionally allows anonymous
  peers, while still verifying any proof that is present; the source comments say the
  hello-only exchange is not authentication.

**Policy after identity.** If the allowlist is enabled, the peer address is derived from
`theirs.pubkey` and checked against the allowlist. A refused accepter sends `kMsgNoBlock` with
the reason (`"peer address <hex> is not in the peer allowlist"`) before returning false; a
refused connector waits for one message and logs the remote refusal if it is `kMsgNoBlock`.
Only after the proof and allowlist check, the node charges the authenticated sync limiter:
for an accepter with a proven identity it calls `authenticated_sync_limits.allow(id)` or, for
a proven consensus validator, `consensus_id_limits.allow(id)`; exhaustion prints
`"authenticated peer sync-attempt budget exhausted; retry after the 60-second window"`,
sends `kMsgNoBlock`, and returns false. Anonymous peers remain covered by the IP limiter.

**Accept confirmation.** The accepter sends `kMsgAccept` (empty payload); the connector waits
for `kMsgAccept`, treating `kMsgNoBlock` as a visible refusal with its reason, and any other
type as `"the peer did not confirm the connection"`. This makes a server-side refusal visible
to the connector rather than letting the connector exit 0.

**Sync.** After logging the peer's chain ID, protocol, height and genesis commitment:

- if `theirs.best_height == chain.height()` and `theirs.tip_hash` equals our tip hash, the node
  prints `"already in sync at height ...; nothing to send"` and proceeds to the relay/consensus
  phase;
- if our height is greater, `send_blocks(transport, theirs.best_height, ours.best_height)`
  sends up to `kMaxBlocksPerSync` (200) blocks starting at the peer's height + 1, each as
  `block_to_json()` in `kMsgBlocks`. It checks the local height used is the height announced
  in our hello (`announced`), so a block produced between hello and send is not sent as an
  unexpected extra message. A block larger than `kMaxPayloadBytes` or a missing local block
  fails;
- if the peer is ahead, `receive_blocks(transport, expected)` reads at most `min(expected,
  200)` `kMsgBlocks` messages under one absolute 60-second deadline and a 4 MiB byte budget,
  rejects any other type (`"the peer sent a message we did not ask for"`), charges
  `global_sync_budget.consume(payload.size())` before parsing each block (default 32 MiB / 800
  blocks per 60 s), parses with `parse_block_text()`, accepts through
  `chain.accept_block(block, now_seconds() + chain.max_future_seconds())` under the exclusive
  chain lock, increments added, and stops when the byte budget is exceeded after accepting a
  block. Every accepted batch is saved to the chain file before returning; a write failure
  exits the process with code 3. Accepted blocks prune the mempool;
- equal height with a different tip is the fork exchange described in part 6: under one
  60-second `fork_deadline`, both sides send `kMsgWant` with their decimal height, receive
  the peer's `kMsgWant`, send their tip block in `kMsgBlocks`, and receive the peer's reply.
  `kMsgNoBlock` means the peer has no block at that height (keep the local chain and treat the
  round as successful); any other type is an error. Before parsing the peer block, the node
  charges the global sync budget for `payload.size()` bytes and `chain.height()` block units
  (the local prefix replay); then it parses, builds `candidate = chain`, calls
  `candidate.truncate_to(chain.height() - 1)`, attaches the peer tip with
  `accept_block()`, and calls `choose_chain()`. A deeper fork that cannot attach is refused
  explicitly (`"refusing unrepaired deep fork: ..."`); `TakeTheirs` saves the candidate first,
  replaces the chain, prunes the pool, and resubmits the abandoned block's transactions.
  Height 0 with a differing tip is refused (`"the peer disagrees at genesis; refusing to
  continue"`).

If the node is already in sync or finishes a height/fork path, it runs the relay/consensus
phase.

**Transaction relay.** For the direction that speaks first (connector), the node takes a
snapshot of the mempool under `pool_lock` and calls `send_tx_relay_batch()` with the peer id
(the proven address if any, otherwise the `peer_id` string: remote IP or dialled address). A
send failure is logged as `"transaction relay deferred"` and treated as non-fatal. For the
accepter, it calls `receive_tx_relay_batch()` with the chain and pool locks and the shared
`TxRelayState`; a hard protocol error logs `"transaction relay rejected"` and fails the
conversation; benign timeout/close/other-type outcomes return true. Nonzero accepted,
duplicate or rejected counts are printed.

**Consensus exchange.** Only when the node is a running consensus validator and the peer
proved a validator key (`consensus_peer`): under a 10-second phase deadline, each side sends
every `ConsensusWireMessage` currently in `consensus->outbox()` followed by `kMsgConsensusEnd`
(empty), and receives up to 256 frames until `kMsgConsensusEnd`. Each received frame is passed
to `consensus->on_message(type, payload, peer_key, clock, &why)` under the exclusive chain
lock; a refusal or more than 256 frames fails the conversation. The side that speaks first
sends its batch then receives; the other receives then sends, so neither deadlocks. Consensus
message semantics belong to parts 7–9.

**Return value.** `handle_peer()` returns true when the handshake/policy checks pass and the
exchange completes; `false` for refusal, malformed input, timeout, save failure or protocol
violation. In serving mode only true increments `served`; in dialling mode true resets the
retry failure count.

### Consensus dialing and polling

A `--serve` node that is a consensus member (its `--identity` key is in the chain's
validator set) also dials every `--consensus-peer` about five times a second: the tick loop
connects with `connect_to()`, wraps the socket in `PlainTransport`, and calls
`handle_peer(transport, true, now + 3 s, peer_ip)`. The next dial is scheduled 200 ms after a
success and 1000 ms after a failure. Consensus options cannot be combined with TLS in this
build. A `--serve` node that is not a validator prints a note and syncs without taking part in
consensus.

## Tests

| File | What it covers |
|---|---|
| `tests/test_net.cpp` | `n01` hello round trip over loopback and `check_peer()` acceptance; `n02` different genesis refused; `n03` oversized header refused before allocation (`"message too large"`); `n04` garbage hello refused; `n05` closed port is an error; `n06` slow/dribbling peer cut at the deadline and send to closed peer is an error; `n07` 400 ms deadline cuts off a silent peer; `n08` authenticated handshake succeeds with keys; `n09` unsigned peer refused; `n10` zero local identity seed refused; `n11` reused/stale nonce is refreshed; `n12` corrupted hello signature refused; `n13` proof key must match hello key; `n21` 1 MiB payload chunked and reassembled with type preserved; `n22` small message stays one direct frame; `n23` first chunk index nonzero rejected; `n24` incomplete stream ends at deadline and shuts the peer down; `n25` changing total chunk count rejected; `n26` changing original type rejected; `n27` nested chunk type rejected; `n28` reassembly preserves type/bytes; `n29` impossible chunk count above 32 MiB rejected before growth; `n30` stream over 32 MiB rejected at the growth boundary; `n31` all sender wire frames stay within 64 KiB; `n32` 8 MiB payload accepted and 8 MiB + 1 rejected; `n33` `accept_one()` reports the remote IPv4 |
| `tests/test_transport.cpp` | `t1` `PlainTransport` over a real socket; `t2` messages over an in-memory `Transport`; `t3` hello over memory; `t4` authenticated hello over memory; `t5` `shutdown()` only on protocol violations; `t6` `prepare_send()` once per message; `t7` receive deadline reaches every read |
| `tests/test_hello.cpp` | `h01` hello round trip; `h02` `check_peer()` decision matrix; `h03` malformed hello forms (bad header, duplicates, missing fields, bad hex/height, half identity); `h04` size and line limits; `h06` signing and verification/identity checks; `h07` matching announced address accepted; `h08` mismatched announced address refused; `h09` legacy signed hello without address accepted |
| `tests/test_auth.cpp` | `a01` transcript deterministic; `a02` length prefixes prevent ambiguity; `a03` signature round trip; `a04` any field/byte change invalidates; `a05` replay fails; `a06` reflection fails; `a07` mutual verification; `a08` nonces fresh and 32 bytes; `a09` strict auth message parser; `a10` argument order independence; `a11` all-zero public keys refused; `a12` zero nonce in hello refused; `a13` reflected hello refused |
| `tests/test_peer_limits.cpp` | 10 cases for peer rate limiter, authenticated sync limiter, global sync budget, outbound retry backoff and node-side budget enforcement including fork prefix replay |
| `tests/test_tx_relay.cpp` | relay batch encoding/decoding limits, txid/origin caches, cursor rotation, peer filtering, malformed batch rejection, duplicate/rejected accounting and mempool insertion |
| `tests/test_tls.cpp` | valid mutual TLS pair; plaintext client refused; stalled server/client handshake cut off; stalled TLS read/write cut off; CA bundle connects; CA IP SAN connects; name mismatch refused; CN without SAN refused; client requires peer name; wrong CA refused; wrong fingerprint refused; wrong peer certificate refused; encrypted private key refused without prompt; bad key/incomplete config refused |
| `tests/test_tls_transport.cpp` | `t01` `TlsTransport` is a non-copyable `Transport`, fails cleanly without a handshake, leaves `prepare_send` inherited and `shutdown` safe |
| `tests/test_listen_on.cpp` | `t1` strict IPv4 syntax; `t2` loopback listen; `t3` every-interface listen; `t4` bad addresses; `t5` port in use |
| `tests/test_connect_to.cpp` | 5 cases for `connect_to()` address validation, loopback connection, dead port, unused-address timeout and error reporting |
| `tests/test_node_tls.cpp` | process-level: two real `taznode` processes sync over mutual TLS 1.3 |
| `tests/test_node_listen_on.cpp` | process-level `--listen-on`: CLI validation/exit 2, unbindable address exit 3, `0.0.0.0` serving with warning, explicit/default loopback unchanged, help text |
| `tests/test_node_connect_to.cpp` | process-level `--peer`: bad address/port forms exit 2 with chain untouched, `127.0.0.1:<port>` and bare `<port>` sync, named loopback address, refused and silent peers exit 3 within the 10 s connect limit, help text |

## Where the network meets the rest of the system

- **Gossip (part 10):** the gossip module decides which peers may relay which consensus
  messages; the network layer carries those messages as types 10–13 and enforces their framing
  limits.
- **Chain and fork choice (part 6):** block sync delivers `kMsgBlocks` payloads into
  `parse_block_text()` and `Chain::accept_block()`; the equal-height fork exchange uses
  `kMsgWant`, `kMsgBlocks`, `kMsgNoBlock`, `choose_chain()` and `truncate_to()`. The node's
  sync byte/block budget is charged before parsing and replay.
- **Mempool and API (later parts):** `kMsgTxRelay` batches enter the mempool through
  `receive_tx_relay_batch()`; the HTTP API accepts transactions into the same pool and the
  node relays them on the next peer connection.
- **Consensus (parts 7–9):** the consensus runtime exchanges its wire messages over
  `handle_peer()` only between validators with proven keys, and observes the network's
  framing/size limits.
- **Persistence:** accepted blocks from sync are saved through `save_chain_json()` before the
  exchange returns; the network layer itself does not write the chain file.

## What this part does not cover

- Consensus rounds, vote/certificate semantics, the validator set rules, gossip policy and
  the consensus runtime: parts 7–10.
- Chain validation rules, state, blocks, fork choice detail and the chain file format:
  parts 3–6.
- The HTTP API, RPC, mempool internals and startup pins: the node/API parts.
- Peer discovery, automatic relaying topologies, multiple simultaneous peer sessions,
  multiplexing, and NAT traversal: none of these exist in the current code.
- TLS certificate issuance, rotation or management: the node only loads operator files.
- Encryption or authentication of the HTTP API: it remains plaintext on `127.0.0.1`.

Observations from the code read for this part, recorded without guessing intent:

- The optional-identity handshake path in `tools/taznode/main.cpp` sends its `kMsgAuth`,
  receives a reply, and treats a decoded all-zero `AuthMessage.pubkey` as anonymous, while
  still treating a non-zero proof with a bad signature as a refusal. The stricter
  `--require-identity` path requires a non-zero identity and a valid signature from both
  sides. Both paths also keep the older signed-hello check when an identity is advertised.
- The accepter's `kMsgAccept` is sent after the allowlist and authenticated-sync-limiter
  checks; the accepter sends `kMsgNoBlock` with its refusal reason on those paths so the
  connector can print it. A connector that cannot get any confirmation reports the error and
  fails the round.
- `receive_tx_relay_batch()` treats a `recv_message()` timeout, connection close, or expired
  exchange deadline as benign success, and ignores any non-relay message type. A caller that
  relies on this as an optional step therefore does not learn from a return value alone that
  the peer sent something else (the node logs only hard errors).
- `send_message()` allows a `kMsgTxRelay` payload of exactly 65536 bytes, which is too large
  for a single frame once the 5-byte prefix is added, so such a batch is sent as chunks and
  reassembled under the same 64 KiB assembled limit. The code's explicit max batch size is
  `kTxRelayMaxBytes = 64 KiB`.
- `TlsTransport::prepare_send()` is intentionally inherited as a no-op, so a deadline on a
  TLS send is enforced by `TlsContext::Conn::send_all()` rather than by a socket-option update.
- `read_frame()` rejects a length whose `length + 5` exceeds `kMaxWireMessageBytes` and calls
  `transport.shutdown()`, but a timeout or close while reading the very first header/type/body
  simply returns the transport error without a shutdown call; a failure while reading later
  chunks is converted to `"incomplete stream"` and shuts the transport down.
- The consensus dial path in the `--serve` loop uses `PlainTransport` only; TLS is refused on
  the command line when consensus options are present. The node's other `--serve` and
  `--peer` paths support both plain and TLS transports.
- The node's IP and identity limiters are in-memory per process; they reset on restart. The
  global sync budget and relay caches are also per process and not persisted.
