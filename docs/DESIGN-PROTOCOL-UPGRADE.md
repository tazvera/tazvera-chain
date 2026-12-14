# Protocol and On-Disk Schema Compatibility Policy

Status: design clarification only. This document records the owner's network-upgrade decision and identifies the actual local-file compatibility gaps. It does not implement a protocol upgrade, storage migration, or general upgrade framework.

## 1. Network identity and protocol policy

A public Tazvera network consensus/protocol change must start as a new network with a newly generated and independently reviewed genesis commitment. There is no activation-height transition, no protocol-3-to-protocol-4 migration, and no automatic history or balance conversion.

Important current-code distinctions:

- `CHAIN_ID` is currently one shared constant (`tazvera-local-prototype-v1`), not a unique identifier generated for each network. Do not claim that protocol 3 and protocol 4 have different `CHAIN_ID` values.
- Both protocol-3 and protocol-4 hello messages currently advertise `proto=3`, because `PROTOCOL_VERSION` remains 3. Hello compatibility also checks the chain ID and genesis commitment. The protocol-4 network is distinguished by its V5 genesis commitment and its blocks' own `protocol_version=4`; do not describe the hello field as already distinguishing protocol 3 from 4.
- The V5 genesis commitment binds the validator-set hash. A node that does not understand that commitment computes a different value and rejects the chain. The chain file's `genesis_validators` field is also rejected by older loaders that do not recognize it.
- Protocol-4 block validation checks the block's own version (4) on a validator-set chain. The general `PROTOCOL_VERSION` constant has not yet been raised to 4; the coordinated version/hello change remains open and must be completed before public testnet.
- Keep checking both the configured/shared chain ID and the trusted genesis commitment on every relevant load, peer, and future storage-change path. The genesis commitment—not a fictional per-network `CHAIN_ID`—is the current network-specific trust anchor.

No node may negotiate into different network rules while retaining the old network's history. Protocol 3 remains unchanged. Protocol 4 starts from its own genesis; it is not a conversion of protocol-3 history.

**Private-devnet exception:** while the network remains a coordinated private development network, narrowly scoped changes such as transaction kinds 6 and 7 have been introduced by upgrading all participating nodes together. This is not a public-network upgrade mechanism or permission for mixed-version operation. This coordinated-devnet exception ends before any public testnet or public network launch. From that point, consensus/protocol changes follow the new-network/new-genesis policy.

## 2. Keep network protocol separate from local file schema

A network protocol version describes peer/wire and consensus rules. A local file schema version describes how a particular file is encoded and interpreted. Do not conflate them:

- Do not negotiate a different network protocol without changing the network protocol and its compatibility rules.
- Do not bump the network protocol version merely because a local file layout changes.
- Do not treat the current chain-file or safety-store format markers as proof that every persisted file has a schema version.
- There is currently no implemented general `minimum binary version` metadata or gate. Do not document it as an existing feature.

Current format inventory to guide the next audit:

- The chain JSON file already has a `format` tag, exact key-set validation, and `chain_id` / `protocol_version` equality checks. Protocol-4 chain files also carry `genesis_validators` and use the V5 genesis commitment; an older loader rejects the unknown key. These are existing compatibility checks, not a general schema registry.
- The durable consensus safety store already has a versioned magic/format and checksum. Its durable marker detects the case where a record is missing after prior signing; startup must fail rather than initialize an empty replacement store.
- The node key file is currently a simple two-line file (seed hex, public-key hex), with no explicit schema/version marker.
- The allow-peer file also has no explicit schema/version marker.
- A minimum supported binary version is not currently recorded or enforced anywhere as a general persisted-file compatibility rule.

Therefore, the next storage audit should start with the versionless key file and allow-peer file, and then document the actual readers/writers for each persisted format. Do not invent a schema deficiency in the chain file or safety store where version/format checks already exist.

## 3. Requirements for any future file-format change

Before changing a persisted format:

1. Identify the exact file, current encoding, all readers/writers, and whether a schema marker already exists.
2. Keep the chain-ID and trusted-genesis checks intact wherever they apply; reject a wrong chain or genesis before mutation.
3. Validate lengths, counts, and numeric bounds before allocating memory or mutating state.
4. Reject unknown, malformed, truncated, or unsupported metadata fail-closed. Never silently reinterpret bytes.
5. Do not rewrite a file merely to make it readable by an older binary. An older binary must not cause newer-format data to be downgraded or rewritten.
6. If a local conversion is ever required, specify it separately and obtain explicit approval. Define deterministic conversion, pre/post validation, crash recovery, and preservation of the original data.
7. A completed conversion must be idempotent: restarting or re-running it must not apply the conversion a second time.
8. If metadata is corrupt or truncated, stop startup and preserve the file unchanged for diagnosis.
9. Test interrupted writes and crash points. Write and verify new data before publishing it; preserve the only known-good copy until validation succeeds.
10. Run persistence tests on both Linux and Windows because filesystem replacement and durability behavior differ.

No conversion or migration should be implemented merely because this document describes these requirements.

## 4. State and consensus safety invariants

Any future storage change must preserve, not reset or silently alter:

- balances and total-supply/accounting invariants;
- account nonces;
- asset ownership;
- validator identities and validator-set commitments;
- durable consensus safety records, votes, locks, and anti-double-sign state;
- finalized height, finalized history, and certificate-verification state.

A binary that cannot safely interpret a stored consensus-safety record must refuse to operate on it. It must never initialize an empty replacement safety store and continue. The existing safety-store durable marker behavior must remain intact.

For any future migration or format conversion, validate all relevant input lengths and counts before allocation. Verify the resulting state and invariants before publishing it. Do not change balances, ownership, validator commitments, safety records, or finalized history as a side effect of a storage-format change.

## 5. Scope and acceptance gate

- Protocol 3 behavior and persisted chain commitments remain unchanged by protocol-4 work.
- Protocol 4 uses its own V5 genesis commitment and four genesis validators; it is not an upgrade of protocol-3 history.
- No activation-height protocol transition, no protocol-3-to-protocol-4 migration, and no automatic genesis replacement.
- No generic named upgrade-handler framework and no live schema migration in this document.
- No changes here to protocol messages, validator keys, certificate encoding, tokenomics, or consensus behavior.
- Any first implementation must address a specific, demonstrated defect found by the file-format audit—not speculative framework work. Add a failing test first, then the smallest fix, and retain the test proving the failure is prevented.
- Any public-network consensus/protocol change requires a new protocol specification, a new genesis commitment, adversarial tests, and independent review. The coordinated private-devnet exception above does not carry into public operation.

The immediate next step is an audit of the versionless key and allow-peer files and of every persisted format's actual readers/writers. A general schema/minimum-binary gate is only a future proposal; neither a universal schema registry nor a minimum-binary-version mechanism exists today.

## 8. Audit of the persisted files (2026-12-14)

The audit that section 7 asks for, before any schema-gate work. Result: **the files that carry consensus state already have a format identifier and fail closed; the gap is smaller than assumed and sits in operator-written files.**

| File | Identifier / guard today | Gap |
| --- | --- | --- |
| Chain file (`--chain`, `*.json`) | `format` tag (v1, v2, v4, v5), exact key sets (an unknown key is refused, so an old build refuses `genesis_validators`), `chain_id` and `protocol_version` must equal the build's, genesis commitment recomputed and optionally pinned, every block replayed, size limit, atomic replace (temporary file, flush, rename), writer lock sidecar | none for the format; no minimum-binary field, which the exact-key rule makes unnecessary today |
| Consensus safety record (`DurableSafetyStore`) | magic, `kVersion`, SHA-256 checksum, chain ID, size limit, atomic replace, a lock marker that makes a missing record after signing an error | none |
| Key file (`--key-file`, `--new-key`) | two lines of 64 hex; seed and public key must match when a signature is made | no version marker (not needed for two fixed lines); **was created world-readable and without protection against a symlink at the path, and had no size limit: fixed by the PR that adds this section** |
| Peer allowlist (`--allow-peer-file`) | one 40-hex address per line, every line validated, error names file and line | operator-written configuration, not state the node writes; no schema needed |
| Temporary and lock files | stale-temp sweep; permanent lock sidecar | none |

So the first candidate for a "schema or minimum-binary gate" is **not** a new field in the chain file. If one is wanted later it should be motivated by a concrete change to one of the formats above, as section 7 already requires.
