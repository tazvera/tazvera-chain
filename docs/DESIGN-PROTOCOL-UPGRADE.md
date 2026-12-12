# Protocol and On-Disk Schema Compatibility Policy

Status: design clarification only. This document records the owner's existing network-upgrade decision and defines a narrow direction for future local storage compatibility checks. It does not implement an upgrade framework or migration.

## 1. Protocol changes require a new genesis

A change to consensus rules or the network protocol must start a new network with a newly generated, independently reviewed genesis commitment.

- There is no protocol activation height for changing an existing network's consensus rules.
- There is no in-place protocol-3-to-protocol-4 migration, and no automatic history or balance conversion.
- Nodes must not negotiate into a different protocol while retaining the old network's history.
- A new protocol network must have its own chain identity, genesis commitment, validator configuration, and published compatibility requirements.
- Protocol 3 remains unchanged. Protocol 4 starts from its own genesis as already decided.

This is the controlling policy. Generic upgrade-framework patterns that use a height-activated protocol transition do not apply to Tazvera protocol changes.

## 2. Keep protocol version separate from local storage schema

A protocol version identifies network rules and wire compatibility. An on-disk schema version identifies how a particular binary encodes and reads local persisted files. They are different compatibility dimensions and must not be conflated.

The next version-gating work, if approved, should be limited to:
- an explicit on-disk schema identifier for each persisted format that needs one;
- a minimum binary version where older binaries cannot safely read or write that schema;
- fail-closed checks before opening a file for mutation;
- clear diagnostics identifying the incompatible schema/binary requirement;
- tests proving that unknown, truncated, unsupported, or newer schemas are rejected without modifying the file.

Do not use a local schema gate as a mechanism to activate a new network protocol. Do not bump the network protocol version merely because a local file layout or application binary changed.

## 3. Existing protocol compatibility gates

The current code already has protocol-level rejection boundaries:
- peer hello rejects an incompatible protocol version;
- block acceptance checks the block protocol version;
- persistence rejects an incompatible stored chain/protocol format.

These checks protect network and chain compatibility. They are not a general on-disk schema registry and should not be described as one. Any future change must inspect and preserve these existing gates rather than duplicate or weaken them.

## 4. Requirements for any future on-disk schema change

Before changing a persisted format:
1. Identify the exact file(s), current schema, target schema, and every reader/writer.
2. Define whether the new binary can read the old schema and whether the old binary must reject the new schema.
3. Reject unsupported or newer schemas before mutation; never silently reinterpret bytes.
4. If conversion is ever required, specify it as a separate, explicitly approved local data migration—not a protocol transition—and provide deterministic conversion, pre/post validation, crash recovery, and preservation of the original data.
5. Add tests for malformed headers, unknown schema values, newer schema values, truncated files, interrupted writes, and old-binary/new-file incompatibility.
6. Run Linux and Windows persistence tests because filesystem durability and replacement semantics differ.

No migration should be implemented merely because this document describes these requirements.

## 5. Protocol 3 and protocol 4 safety constraints

- Protocol 3 behavior and persisted chain commitments must remain unchanged by protocol-4 work.
- Protocol 4 uses its own genesis commitment and four genesis validators; it is not an upgrade of protocol-3 history.
- Local storage changes must never reset protocol-4 validator identities, validator-set commitment, durable anti-double-sign records, locks, finalized height, or certificate-verification state.
- A binary that cannot safely interpret a stored consensus-safety record must refuse to operate on that data. It must not initialize an empty replacement safety store and continue.
- A consensus-rule change requires a new protocol specification and new genesis, plus adversarial tests and independent review.

## 6. Out of scope

- No height-activated protocol transition.
- No protocol-3-to-protocol-4 migration or balance/history conversion.
- No generic named upgrade-handler framework.
- No live schema migration implementation in this document.
- No changes to protocol messages, validator keys, certificate encoding, tokenomics, or consensus behavior.

## 7. Acceptance gate

The immediate future implementation candidate is a narrowly scoped on-disk schema/minimum-binary compatibility gate, only after the exact persisted formats and current readers/writers have been audited. It must be test-first, fail closed, preserve existing protocol-3 behavior, and be independently reviewed. Network protocol changes continue to require a new genesis.
