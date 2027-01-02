# Tazvera Chain — architecture, part 20 of 100: the handshake and peer identity

This is the twentieth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 11 is the network transport and part 22 will be TLS; this part is the room called
"the handshake and peer identity": `include/taz/hello.hpp` with `src/hello.cpp` (232 + 83
lines) and `include/taz/auth.hpp` with `src/auth.cpp` (40 + 156 lines) — the message two nodes
exchange, the decision to accept a peer, and the proof of which key is speaking.

## The design rule: no socket, no threading, one decision

`hello.hpp` states it plainly: there is no socket and no threading here — this is the message
and the decision, written so it can be tested without a network. A transport carries it and
has nothing to decide; the decision lives in one place and is the same for every transport.
The rule fails closed: a peer is accepted only if it names the same chain ID, speaks the same
protocol version and reports the same genesis commitment. Anything else is a different chain,
however consistent its own blocks look, and the connection is not used.

## The hello message

| Field | Meaning |
|---|---|
| `protocol_version` | must equal ours (`PROTOCOL_VERSION = 3`) |
| `chain_id` | must equal ours (`tazvera-local-prototype-v1`) |
| `genesis_commitment` | must equal ours (part 5's out-of-band pin, on the wire) |
| `best_height` | the peer's claim about itself; nothing is trusted until blocks arrive |
| `state_root`, `tip_hash` | hints, so two nodes that already agree do not exchange a chain |
| `nonce` | v9.1: a fresh 32-byte nonce per connection; what makes an identity proof belong to THIS connection (a recorded handshake cannot be replayed) |
| `pubkey`, `signature` | v9.0: optional proof of who is speaking; all zero means anonymous, which is allowed and said out loud — a signature says "this key spoke", never "this peer can be trusted" |
| `has_address`, `address` | optional claimed account address; when present it is signed and must derive from `pubkey` |

### The wire format

Canonical, line based, strict:

```
TAZHELLO/1
proto=2
chain=tazvera-local-prototype-v1
genesis=<64 hex>
height=<decimal>
root=<64 hex>
tip=<64 hex>
nonce=<64 hex>
address=<40 hex>   (optional, must derive from pubkey when present)
pubkey=<64 hex>      (optional, only with signature)
signature=<128 hex>  (optional, only with pubkey)
```

`decode_hello()` rejects: a wrong header, an unknown or duplicated key, a missing key, a value
that is not the expected shape, more than `kMaxHelloBytes` (768 bytes — it grew when the
identity fields were added), or any line longer than `kMaxHelloLine` (160 bytes — a signature
line is 10 + 128 characters). A peer cannot make the node allocate an unbounded amount of
memory by sending a big number.

## The decision

`check_peer(ours, theirs)` compares what we are with what the peer says it is. `ours` is built
from the local chain (`hello_for(chain)`), never from anything the peer sent. The result is a
`HandshakeDecision{ok, reason}` — the reason is a sentence, not a code.

## The signature on a hello

The signed bytes are `hello_signable_bytes()`: the hello as text, including any claimed
address, without the signature — fixed order and fixed spelling, so the verifier rebuilds
exactly what the signer signed. `sign_hello()` fills the fields; `hello_signature_ok()` is
true only when a signature is present **and** verifies — an absent signature is not a pass.
`hello_has_nonce()` is false for an all-zero nonce, which can only come from a failed random
read; such a hello must not be used on a connection.

## The auth proof (v9.1)

A hello alone cannot prove who is speaking: a recorded handshake could be replayed. So each
side sends a fresh 32-byte nonce in its hello, then signs a transcript containing **both**
nonces and **both** hello texts. Replaying an old message fails (the nonce is new); bouncing a
peer's own message back fails (the two nonces differ).

The domain string is part of the signed bytes, so its length matters — it is 15 bytes, not 16:
`kAuthDomain = "TAZVERA-AUTH-V1"`, pinned by a `static_assert`. The transcript encoding is
canonical: no separators, every variable-length field carries a u32 big-endian length, every
integer is fixed-width big-endian — length prefixes are what stop `"ab"+"c"` and `"a"+"bc"`
from producing the same bytes. The hello arguments are the exact bytes that travelled: what
this side sent and what it received; nothing is re-encoded, so two honest nodes cannot
disagree about the bytes they signed even if one orders fields differently.

| Function | Role |
|---|---|
| `auth_transcript(first, first_bytes, second, second_bytes)` | the canonical transcript |
| `encode_auth` / `decode_auth` | the wire form: two lines, `pubkey=<64 hex>` and `signature=<128 hex>`, strict on the way in |
| `sign_auth(message, seed, transcript)` | fill `AuthMessage{pubkey, signature}` |
| `auth_ok(message, transcript)` | verify the signature over the transcript |

What the proof means is stated and bounded: this key produced this transcript on this
connection. It does not say the peer is honest, trusted or allowed to do anything — that is
authorisation, a different milestone. What a node does with a proven identity is the
`--require-identity` / `--allow-peer` machinery of part 13 and the rate limits of part 21.

## Tests

The decision and the proof are tested without a network:

| Test file | Covers |
|---|---|
| `tests/test_hello.cpp` | encode/decode, the refusal list, `check_peer` decisions, signature presence rules |
| `tests/test_auth.cpp` | the transcript encoding, replay and reflection refusal, `auth_ok` |

Node-level use is exercised by `tests/test_node_connect_to.cpp` and the identity flags in
part 13.

## Boundaries and observations

- **Anonymous is a first-class state.** A peer without identity keys is allowed; refusing
  anonymous peers is the operator's choice (`--require-identity`), not the protocol's.
- **`best_height`, `state_root`, `tip_hash` are claims.** They optimise sync decisions; no
  rule trusts them until blocks arrive and verify (parts 4 and 7).
- **The hello cap is a security parameter.** 768 bytes and 160 per line bound allocation
  before any identity is known; the caps are part of the format's safety, not tuning.
- **The auth proof is not a session key.** It authenticates one transcript; encryption, where
  wanted, is TLS on the transport (part 22), not this proof.

The fields, caps, refusal rules, domain string and transcript construction above are taken
from `include/taz/hello.hpp`, `src/hello.cpp`, `include/taz/auth.hpp`, `src/auth.cpp` and
`tests/test_hello.cpp`, `tests/test_auth.cpp` at this commit. Anything not exercised by the
named tests is marked not verified rather than assumed.
