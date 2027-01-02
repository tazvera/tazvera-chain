# Tazvera Chain — architecture, part 26 of 100: the asset registry

This is the twenty-sixth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 3 put the registry in the state (`assets_`, part of the state root once non-empty);
part 25 showed recovery moving assets with the account. This part is the room called "the
asset registry": how an asset is registered, identified, transferred and read back — in the
core, the node, the API and the explorer.

## What an asset is

An asset is an on-chain record with four fields (`struct AssetRecord`, `include/taz/state.hpp`):

| Field | Meaning |
|---|---|
| `owner` | the 40-hex address that currently owns it |
| `asset_kind` | 1 land, 2 vehicle, 3 invoice, 4 other (set at registration, 0 on a transfer record) |
| `doc_hash` | the 64-hex SHA-256 of the off-chain document (registration only) |
| `created_at` | the height of the block that registered it |

The registry is `std::map<Hash32, AssetRecord> assets_` in the state — keyed by a 64-hex asset
id — and it is part of the state root once non-empty: registering an asset changes the state
root, so the explorer's root re-check (part 16) covers it.

## The asset id: derived, not chosen

`src/tx.cpp` defines the id's domain: `constexpr std::string_view domain = "TAZVERA-ASSET-V1"`.
The id is the SHA-256 over the domain string, the chain id, the owner's 20 bytes and the
registration nonce — the same construction the explorer mirror computes
(`sha("TAZVERA-ASSET-V1" + chain_id + owner + u64(nonce))`, part 16), which is why the mirror
can predict the id of a registration before the state confirms it. Two consequences, both real
rules: the id is unique per chain per owner per nonce, and nobody can choose a "nice" asset
id.

## The two transaction kinds

| Kind | Name | Rules (from `apply()`/`tx.cpp`) |
|---|---|---|
| 6 | `RegisterAsset` | only the fee moves; `owner` must equal `from`; `asset_kind` must be 1–4; `doc_hash` must be 32 bytes; the id must not already exist |
| 7 | `TransferAsset` | `ref` names the asset; only the current owner may transfer it; the new owner must differ; `asset_kind` and `doc_hash` must stay 0 — they are registration fields, and a transfer carries none |

Both are signed with the same signing bytes as every transaction (part 2). A transfer is
refused while a recovery of the sender is pending — the state blocks asset movement out of an
account whose ownership is being decided (part 25).

## Where each layer shows it

| Layer | What it offers |
|---|---|
| The node (part 13) | `--register-asset <k>:<h>` produces one block registering an asset for the key's address and prints the asset id; `--transfer-asset <id>:<a>` gives the asset to another address; `tests/test_node_rwa.cpp` runs both through a real process |
| The API (part 14) | `GET /assets` lists the registry (query parameters `after` — one 64-hex id — and `limit`, integer 1..100, each with its own 400 sentence); `GET /assets/<id>` returns one record, `asset_json(id, record)` including `created_at` |
| The export (part 17) | the asset appears in the chain JSON and in the wallet statement as `EntryKind::AssetRegistered` ("only the fee moves") |
| The explorer (part 16) | `assetRows()` sorts by id, shows the kind text (Land/Vehicle/Invoice/Other), the registration block, `asset_id`, the **current** owner and `doc_hash`; recovery moves update the owner, and the audit page (`docs/EXPLORER-RECOVERY-ASSET-OWNER-AUDIT.md`) records that the registry view shows current owners, not the registering transaction's |
| The docs | `docs/EXPLORER-RECOVERY-ASSET-OWNER-AUDIT.md` and the claims table in part 18's sources: an asset record is a chain record, not proof of legal ownership; documents stay off chain |

## The state-root property

`assets_` joins the state serialization when non-empty (`stateRoot()`, part 3): after
`TAZVERA-STATE-V3` comes the asset count, then per asset the id, owner, kind byte, doc hash
and creation height. Two facts follow: a registry change cannot escape verification (the root
is re-derived per block, part 16), and an empty registry costs nothing in the serialization.

## Tests

| Test file | Covers |
|---|---|
| `tests/test_asset_registry.cpp` | registration: kinds, owner match, duplicate ids, the derived id |
| `tests/test_asset_transfer.cpp` | transfer: owner-only, new-owner rule, the empty kind/doc fields |
| `tests/test_recovery_assets.cpp` | recovery moving every asset to the target, and the not-enough-room case |
| `tests/test_node_rwa.cpp` | register and transfer through a real `taznode` (part 13) |
| `explorer/check_demos.js` | the mirror parses kind 6/7 fields, computes the same asset id, and shows the current owner |

## Boundaries and observations

- **The document is off chain.** Only its SHA-256 is recorded; the chain cannot vouch for what
  the document says, and the pages state that the record is not proof of legal ownership.
- **No asset deletion.** There is no burn or unregister transaction kind; an asset changes
  owner or stays.
- **No asset balances or fractions.** An asset is one record with one owner; quantities would
  be separate records.
- **Kinds are fixed at registration.** `asset_kind` (1–4) is written once; a transfer carries
  `asset_kind = 0` and the registry keeps the registered value.
- **The API's `after` pagination is by asset id.** The listing walks the map in id order; the
  `after` parameter names the id to start after, and `limit` caps the page at 100.

The field lists, kind rules, id derivation, API sentences and test names above are taken from
`include/taz/state.hpp`, `src/state.cpp`, `src/tx.cpp`, `explorer/script.src.js`,
`src/api.cpp`, `tools/taznode/main.cpp` and the five named test files at this commit. Anything
not exercised by the named tests is marked not verified rather than assumed.
