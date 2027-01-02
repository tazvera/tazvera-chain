# Tazvera Chain — architecture, part 36 of 100: keys and one-shot signing

This is the thirty-sixth of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 12 covered persistence, including the node key file; part 13 the node
program; part 25 guardian recovery; part 31 the veto key; part 32 the protocol-4 validator
set; and part 30 the crypto layer. This part is the room called "keys and one-shot signing":
how `taznode` creates and reads a key file, and how its six one-shot transaction actions use
that key either to produce one block or to print one signed transaction JSON object.

## Where it lives

All of the CLI behaviour is in `tools/taznode/main.cpp`, which is one file; the tests are
process-level tests that run the real binary.

| File | Lines | What it is |
|---|---:|---|
| `tools/taznode/main.cpp` | 1,834 | key generation and reading, argument validation, signing commands, one-block production |
| `tests/test_node_key_file.cpp` | 175 | key-file creation, permissions, size, trimming, warning and no-overwrite tests |
| `tests/test_node_binary.cpp` | 535 | node process tests, including `--sign-transfer` and `--sign-asset-transfer` |
| `tests/test_node_rwa.cpp` | 175 | `--register-asset` and `--transfer-asset` process tests |
| `tests/test_node_init_validators.cpp` | 123 | protocol-4 refusal of one-shot production and `--produce-every` |

## The key file, briefly

A key file is two lines of 64 hexadecimal characters: the private seed on line 1 and its
public key on line 2. That is the prototype format; part 12 gives the full creation,
permission and failure details. The parts that matter to one-shot commands are:

- **Size and shape.** `read_key_file()` refuses a file larger than `kMaxKeyFileBytes`
  (`4096` bytes) before reading it. Each of the two lines is trimmed of leading/trailing
  spaces and tabs and a trailing carriage return; both must then be exactly 64 hex
  characters, upper or lower case. Otherwise the error is
  `"the key file needs 64 hex characters on each of two lines"`.
- **Permissions.** On POSIX, a key file that has any group or other permission bit prints
  `"taznode: warning: the key file <path> is readable by other users; run: chmod 600 <path>"`
  to standard error and is then used anyway. A missing or unreadable file fails with
  `"cannot open the key file"`. All key-read errors in one-shot commands are usage errors
  and exit `2`.
- **Wiping.** The raw seed vector is wiped with `secure_wipe()` after copying it into the
  `PrivKey`, and the hex seed string is overwritten with NUL bytes. The public key is not
  secret and is not wiped.
- **Consistency.** The reader does not derive the public key from the seed. The signing
  path signs with the seed and verifies with the stored public key; a mismatch is
  `"the key file is inconsistent: that public key does not belong to that seed"`. For
  `--identity`, the node additionally calls `public_from_private()` and refuses a mismatch
  with `"identity key file is inconsistent: the public key does not belong to the private
  seed"`.

`--new-key <path>` creates a key without loading a chain. It is handled before the
`--chain` requirement, refuses paths that already exist (including a dangling symlink),
prints the new address and a warning to keep the file private, and never prints the seed.
The file is written as `seed\npublic_key\n` (130 bytes on POSIX). On POSIX the creation
uses `O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC` with mode `0600`, writes every
byte, calls `fsync()`, and unlinks the file if writing or closing fails. A key-generation
failure prints `"taznode: could not generate a key"` and exits `3`; a write failure exits
`3`. The argument guard refuses a combination of `--new-key` with chain creation/loading,
one-shot actions, networking/API options, `--key-file`, `--identity` or TLS options as a
usage error.

## The six one-shot actions

There are six mutually exclusive transaction actions. Three produce a block and save the
chain; three only sign and print a transaction.

| Action | Argument | Transaction | Mode |
|---|---|---|---|
| `--transfer` | `<address>:<amount>` | `Transfer`, `to = address`, `amount = amount` | produce one block |
| `--register-asset` | `<kind>:<doc hash>` | `RegisterAsset`, `owner = from`, `asset_kind = 1..4`, `doc_hash = 64 hex` | produce one block |
| `--transfer-asset` | `<asset id>:<new owner>` | `TransferAsset`, `ref = asset id`, `owner = from`, `to = new owner` | produce one block |
| `--sign-transfer` | `<address>:<amount>` | same fields as `--transfer`, only signed and printed | signing only |
| `--sign-asset-transfer` | `<asset id>:<new owner>` | same fields as `--transfer-asset`, only signed and printed | signing only |
| `--sign-accept-veto` | `<account>` | `AcceptVeto`, `to = account` (the account that offered this key as its veto key) | signing only |

Choosing more than one of the six is a usage error with the sentence
`"choose exactly one of --transfer, --register-asset, --transfer-asset, --sign-transfer, --sign-asset-transfer or --sign-accept-veto"`
and exit `2`. Every one-shot action needs `--key-file`; without it the node prints
`"<action> needs --key-file: a transaction must be signed by its sender"` and exits `2`.
All of them load the chain and require `--expect-genesis` like any other load. A one-shot
command cannot be combined with `--listen`, `--serve`, `--peer` or the read-only `--api`
mode; those combinations are usage errors.

Arguments are validated before the key is read and before the chain is modified:

- Transfer addresses and the veto account must be exactly 40 hex characters; amounts are
  decimal and must fit in `uint64_t` (`parse_amount()` checks overflow digit by digit).
- Asset kinds are decimal `1` (land), `2` (vehicle), `3` (invoice) or `4` (other).
- Document hashes, asset ids and 64-hex keys must have exactly 64 hex characters.
- A repeated option is an error rather than "last one wins".

### Building and signing the transaction

The node loads the pinned chain first, then checks the protocol-4 gate below, then fills
one `Transaction`:

- `from = address_from_pubkey(pubkey)`;
- `fee = FEE_TRANSFER_V1`;
- `nonce = chain.state().nonce(from)`, the next confirmed nonce in the loaded chain file;
- `pubkey = key file's public key`;
- the action-specific fields shown in the table above.

`sign_transaction()` signs `tx.signable_bytes()` with the private seed and immediately
verifies that signature with the stored public key. A signing failure prints
`"the key cannot sign (is the key file right?)"`; a verification failure prints the
key-file inconsistency sentence above. Both are reported as usage errors with exit `2`,
and the key is wiped before returning.

### Signing-only: preview, print, stop

For `--sign-transfer`, `--sign-asset-transfer` and `--sign-accept-veto`, the node checks the
transaction against a disposable copy of state:

1. `State preview = chain.state()` copies the current state.
2. `preview.begin_block(chain.height() + 1)` starts the next height.
3. `preview.apply(tx, chain.height() + 1)` applies the transaction to that copy.

If the transition is refused, the node prints
`"taznode: transaction was refused: <error>"`, wipes the key and exits `5`. Nothing is
appended to the chain and the chain file is not written. If the preview succeeds, the node
prints exactly `transaction_to_json(tx)` followed by a newline on standard output, wipes
the key and exits `0`. The loaded-chain banner that ordinary loads print is suppressed in
this mode, so standard output contains only the transaction JSON object (suitable for
redirecting to a file and submitting with `POST /tx`).

This is a local signing and validation command, not a submission. It uses the confirmed
nonce from the chain file it loaded, not a pending nonce from a remote node; it does not
contact an API or a pool. Submitting the printed JSON to a producer's `POST /tx` (part 14)
is a separate step, and the nonce can be stale if another transaction from the same sender
has been submitted since the chain file was saved.

### Producing one block

For `--transfer`, `--register-asset` and `--transfer-asset`, after signing the node checks
the chain's tip timestamp and builds one block:

- If the tip timestamp is at or beyond `now + chain.max_future_seconds()`, it refuses with
  `"the chain's tip timestamp (...) is beyond this clock; refusing to extend a chain that
  cannot be extended"` and exits `5`.
- `stamp = now > tip_time ? now : tip_time + 1`, so two blocks produced within the same
  second still get strictly increasing timestamps.
- `max_timestamp = now + chain.max_future_seconds()`.
- On a chain with no declared producers it calls `chain.append_block({tx}, stamp,
  max_timestamp)`; on a chain with declared producers it calls
  `chain.append_block_signed({tx}, stamp, sk, pk, max_timestamp)`.
- If the chain refuses the block, the node prints the error and exits `5`.
- If `block_to_json()` for the new tip exceeds `kMaxPayloadBytes` (8 MiB), the node refuses
  to keep a block no peer could sync, reloads the chain from its serialized pre-change
  form and exits `5`.
- The chain is saved with `save_chain_json()`. A save failure prints the error and exits
  `3`. Only after a successful save does it print the result.

`--register-asset` also prints
`"taznode: registered asset id=<64 hex>"`, computed as `asset_id(chain_id, owner, nonce)`
from the registration transaction, so the id can be used in a later `--transfer-asset`.
Every production action then prints the produced-block line with height, block hash, state
root, and whether the block was unsigned (no declared producers) or signed.

## Protocol 4, keys and other modes

A protocol-4 chain refuses one-shot block production and `--produce-every` after loading
the chain, before the action runs:

    taznode: protocol-4 blocks must be produced through the validator consensus runtime; one-shot production and --produce-every are refused

The command exits `3` and leaves the chain file untouched. Signing-only commands are not
refused by this gate: they still sign and print a transaction JSON for submission. This is
the same gate described in part 32.

Outside the one-shot actions, `--key-file` has two other uses:

- With `--serve --produce-every`, the key signs produced blocks. If the chain declares
  producers, the key is required and its address must be one of the declared producers;
  a chain with no producers reads a supplied key and then logs that it is not used because
  blocks are unsigned.
- `--identity` reads a key file for peer identity and validator consensus, checks that its
  public key belongs to its private seed, and uses the derived public key. The consensus
  runtime additionally checks that this public key is one of the chain's validators.

## Exit codes for key and one-shot use

| Code | Meaning in these paths |
|---:|---|
| `0` | key created, signed JSON printed, or block produced and saved |
| `2` | usage error: bad arguments, existing `--new-key` path, unreadable/invalid/oversized key file, key mismatch, or forbidden option combination |
| `3` | key generation/write failure, chain load refusal, protocol-4 production refusal, or chain save failure |
| `5` | chain refused the block, transaction failed the disposable preview, tip timestamp too far ahead, or produced block exceeded the sync payload limit |

## Tests

| Test file | Covers |
|---|---|
| `tests/test_node_key_file.cpp` | `--new-key` writes 130 bytes (two 64-hex lines) and prints the address without the seed; POSIX mode `0600`; existing path refused with exit `2` and content untouched; symlink, including dangling symlink, not followed; missing directory fails; oversized key file refused with exit `2` and `"too large"`; loose `0644` key still works with the `"readable by other users"` / `chmod 600` warning and no seed printed |
| `tests/test_node_binary.cpp` | one-shot `--sign-transfer` prints parseable signed transfer JSON with expected kind, recipient, amount, nonce, fee and valid signature, leaving the chain file byte-for-byte unchanged; `--sign-asset-transfer` prints the matching `TransferAsset` JSON with the expected asset id, owner, recipient, nonce and fee, also leaving the chain unchanged; a key whose public key does not match its seed fails with exit `2` for both signing and production and writes nothing; an amount plus fee above the balance is refused with exit `5` and writes nothing; a transfer without `--key-file` is exit `2`; production appends one block and a reload sees the new nonce, balance and height; two blocks in the same second succeed |
| `tests/test_node_rwa.cpp` | `--register-asset` appends a block, creates the asset with the right kind/document hash/owner/height, advances the sender nonce and charges the fee; the printed asset id is `asset_id(chain_id, owner, nonce)`; repeating registration makes a new id because the nonce changed; `--transfer-asset` changes the owner, and the chain refuses a non-owner, unknown asset or wrong signer with exit `5` and the file untouched; malformed register/transfer arguments and missing keys are exit `2`; mixing actions, repeated flags, network/API modes, or `--new-key` with an action is exit `2` and writes nothing; all four asset kinds and upper-case hashes are accepted |
| `tests/test_node_init_validators.cpp` | on a protocol-4 chain, one-shot `--transfer` and `--serve --produce-every` are refused with exit `3`, the message mentions `protocol-4`, and the chain file is unchanged |

`--sign-accept-veto` has no dedicated process-level test in these files; its argument
handling and signing path are in `tools/taznode/main.cpp`, and the transaction/state rule it
targets is covered by the recovery and veto state tests (parts 25 and 31).

## Boundaries and observations

- **Prototype key storage, not key management.** The seed is a plain 64-hex line in an
  ordinary file. There is no passphrase, hardware key, OS keystore, `mlock`, or encrypted
  key file. `--new-key` on POSIX gets mode `0600` from creation and refuses links, and a
  loose key triggers a warning, but a warned key is still used so existing devnet keys keep
  working. Part 12 records the Windows durability and creation-race limits.
- **The reader trusts the file's public key only after verification.** A signature made
  with the seed is verified against the stored public key before it is printed or used in a
  block. A mismatched pair is refused rather than silently deriving the correct key. The
  identity path additionally derives the public key to validate the pair.
- **Signing is not submission.** `--sign-*` writes no chain data, never touches a mempool
  and makes no network call. It prints a transaction JSON built against the loaded chain
  file's confirmed nonce and previews the transition on a copy. A caller still needs a
  producer's `POST /tx` or `POST /rpc` (`taz_sendTransaction`) to submit it, and a stale
  nonce is refused there.
- **Production is one block and stop.** `--transfer`, `--register-asset` and
  `--transfer-asset` produce exactly one block, save the chain before printing success, and
  exit. They do not loop or listen; sustained production belongs to `--serve
  --produce-every` or the validator consensus runtime.
- **Protocol 4 is gated at the CLI.** The node itself refuses one-shot production on a
  protocol-4 chain before any key-driven append. Signing-only output remains available
  because it is not block production and does not decide consensus.
- **The sign-only preview uses the loaded chain state.** It runs `State::apply()` on a
  disposable copy, which is the state-transition check block production also performs, but
  it does not construct a block, check producer signatures, or check the
  consensus/finality rules that apply to submitting through a network. It is a local
  refusal check, not a guarantee that a remote producer will accept the transaction at a
  different state or nonce.

The key-file format, CLI parsing, one-shot transaction fields, preview, production path,
protocol-4 refusal, output lines and exit codes above are taken from
`tools/taznode/main.cpp`, `include/taz/tx.hpp`, `docs/API.md` and the four test files named
in the table at this commit. The crypto primitives and the full key-file persistence rules
are covered in parts 30 and 12; anything not exercised by the named tests is marked not
verified rather than assumed.
