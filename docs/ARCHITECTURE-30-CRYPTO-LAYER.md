# Tazvera Chain — architecture, part 30 of 100: the crypto layer

This is the thirtieth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Parts 2, 20 and 22 named the primitives they use; this part is the room called "the
crypto layer": `include/taz/crypto.hpp` (20 lines) and `src/crypto.cpp` (76 lines) — the
single seam between the chain's rules and OpenSSL.

## The surface: nine functions

The header is the whole contract, and it is small on purpose:

| Function | What it does |
|---|---|
| `sha256(span<const uint8_t>)` / `sha256(const vector<uint8_t>&)` | the one hash used everywhere: block hashes, txids, the state root, the genesis commitment, asset ids, the auth transcript |
| `generate_keypair(PrivKey&, PubKey&)` | makes a fresh Ed25519 keypair; **on failure the seed buffer is wiped**, so no unusable key material is left behind |
| `random_bytes(span<uint8_t>)` | v9.1: the one place randomness comes from; returns false rather than a weak value |
| `public_from_private(PrivKey&, PubKey&)` | derives the public key of an existing seed (used to sign a handshake with a key read from a file) |
| `sign(PrivKey&, span<const uint8_t> message, Signature&)` | Ed25519 signature over exactly the bytes given |
| `verify(PubKey&, span<const uint8_t> message, const Signature&)` | verifies; the callers decide what a failure means |
| `address_from_pubkey(PubKey&)` | derives the 40-hex address (part 2's `bind` check) |
| `to_hex(span<const uint8_t>)` | lowercase hex for every serialisation (part 17) |
| `secure_wipe(span<uint8_t>)` | overwrites secret bytes in a way the compiler cannot optimise away (`OPENSSL_cleanse`) |

Everything above this layer deals in `Hash32`, `PubKey`, `PrivKey`, `Signature` and `Address`
values from `include/taz/types.hpp`; nothing else includes an OpenSSL header. `src/tls.cpp` is
the one exception by design — TLS needs OpenSSL's own handles (part 22).

## What is built on each primitive

| Primitive | Callers |
|---|---|
| `sha256` | block hash and txid (part 4), state root (part 3), the genesis commitment (part 28), asset ids (part 26), the auth transcript (part 20), the demo chains (part 17) |
| `sign` / `verify` | transaction signatures and the `bind`/`sig` checks (parts 2 and 16), the hello and auth proofs (part 20), the commit certificate (part 8) |
| `generate_keypair` / `random_bytes` | the node's `--new-key` (part 13), the demo generator's fresh keys (part 17), the handshake nonces (part 20) |
| `address_from_pubkey` | every account: the address *is* derived from the key, which is what the mirror's `bind` check re-derives |
| `secure_wipe` | key handling in the node (part 13's key file modes) |

## The rules the seams state

Three sentences in the header are rules, not comments:

1. **One source of randomness.** `random_bytes` is the only place randomness comes from, and it
   returns false rather than a weak value — a caller cannot accidentally fall back to
   something predictable; it gets an error and must handle it.
2. **Failed key generation wipes.** `generate_keypair` leaving a half-made seed behind would be
   a leak; the header says the seed buffer is wiped on failure.
3. **Secrets die deliberately.** `secure_wipe` exists because the compiler is allowed to
   optimise away an ordinary memset; the wipe is `OPENSSL_cleanse`, which it cannot.

## The mirror relationship

The explorer's verifier uses the browser's WebCrypto for the same primitives — Ed25519
sign/verify and SHA-256 (`crypto.subtle`, part 16). When a browser does not offer Ed25519, the
mirror says the signature category is "not available" instead of passing silently. The demo
chains (part 17) are what tie the two implementations together: signatures the C++ layer made
must verify in the browser, over exactly the signing bytes of part 2.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_core.cpp` | the library's core behaviours, including the crypto surface (round-trips, derivation, wipe) |

Every other test file exercises these primitives indirectly; `test_core.cpp` is the one that
tests them directly.

## Boundaries and observations

- **Ed25519 today, and that is the whole algorithm surface.** There is no post-quantum
  signature in the code and no claim of one; the claims register (part 18) records the planned
  migration path as a decision, not a feature.
- **No key storage here.** The crypto layer moves bytes; key files on disk are the node's
  two-line format (part 13), and their handling is the node's responsibility.
- **`random_bytes` failing is a hard stop for callers.** The demo generator and the node's
  `--new-key` return errors rather than continuing with weaker entropy.
- **The layer is synchronously small.** 76 lines of implementation; anything cryptographic that
  grows beyond this table belongs in a new part of the series, not silently in this file.

The function contracts, wipe rules and caller lists above are taken from
`include/taz/crypto.hpp`, `src/crypto.cpp`, `tests/test_core.cpp` and the calling parts at
this commit. Anything not exercised by `test_core.cpp` is marked not verified rather than
assumed.
