# Tazvera Protocol Upgrade and On-Disk Compatibility Policy

Status: design policy only. This document records the current owner decision and compatibility boundaries; it does not implement a migration or authorize a protocol change.

## 1. Owner decision: protocol changes use a new genesis

A protocol-version change that changes consensus rules or the chain's protocol identity requires a newly created network with a new trusted genesis commitment.

- Protocol 3 remains unchanged.
- Protocol 4 is a separate new-genesis network; it does not convert or migrate protocol-3 history.
- There is no protocol-3-to-protocol-4 activation height, in-place migration, or automatic genesis replacement.
- Nodes must not silently reinterpret an existing chain or chain file under a different protocol.

A future protocol change must have an explicit specification, new-genesis procedure, compatibility review, test matrix, and independent approval before implementation.

## 2. Existing protocol-version gates

The current code already has protocol-version rejection at important boundaries:

- `src/hello.cpp`: peer hello rejects a protocol-version mismatch.
- `src/chain.cpp`: block acceptance checks the block protocol version.
- `src/persist.cpp`: persisted chain files from an unsupported/old format are rejected rather than silently treated as current.

These checks are protocol/chain compatibility gates. They are not a general application-upgrade framework, and they do not establish an activation-height migration mechanism.

Protocol 3 compatibility must remain covered by its existing regression tests. Protocol 4 work must not weaken or bypass these checks.

## 3. Separate concern: on-disk schema and minimum binary version

A future, narrowly scoped compatibility improvement may add explicit metadata for:
- the on-disk serialization/schema version; and
- the minimum binary version capable of safely reading and writing that schema.

These fields describe storage compatibility, not a consensus protocol transition. They must not be used to introduce a protocol activation height or to migrate protocol-3 history into protocol 4.

The reader must fail closed on an unknown mandatory schema, unsupported minimum-binary requirement, malformed metadata, or incompatible chain/genesis commitment. It must never guess a schema or rewrite files merely to make an older binary start.

Before implementing such metadata, inspect the current persistence format and tests. Keep the change limited to the actual storage compatibility gap; do not build a general upgrade-handler framework as part of it.

## 4. Safety requirements for any future storage-format change

Any future schema change must:
1. Specify exact old and new schema identifiers and supported binary-version rules.
2. Preserve chain ID and trusted genesis commitment checks.
3. Validate all lengths, counts, and fields before allocating or mutating state.
4. Reject unknown mandatory fields and unsupported versions.
5. Be crash-safe: a process interruption must leave either the old valid file or the complete new valid file, never a partially accepted file.
6. Preserve a recoverable original until the new representation has been fully validated and durably published.
7. Test corruption, truncation, wrong chain/genesis, unsupported schema, old binaries, and interruption at each write/flush/rename boundary on supported platforms.
8. Prove protocol-3 behavior and existing chain commitments remain unchanged.

No storage rewrite may silently change balances, nonces, asset ownership, validator commitments, consensus safety records, or finalized history.

## 5. Out of scope

- No protocol-3-to-protocol-4 migration.
- No activation height or scheduled protocol transition.
- No automatic genesis replacement.
- No live state migration in this policy document.
- No consensus-message, validator-key, certificate, or protocol-3 behavior change.
- No general upgrade framework until a separate design and threat model are approved.

## 6. Acceptance gate

The first implementation, if needed, should be a small on-disk schema/minimum-binary compatibility change based on a demonstrated current-code gap, with failing tests first and full C++26 CI. Protocol changes remain new-genesis events and require their own independent specification and review.
