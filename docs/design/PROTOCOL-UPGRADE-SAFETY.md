# Tazvera Protocol and State Upgrade Safety Design

Status: design proposal only. This document does not implement upgrades, change protocol 3, create a protocol-3-to-4 migration, or authorize a hard fork.

## 1. Why this design is needed

Mature distributed networks use explicit upgrade plans: named handlers are registered deliberately, upgrade metadata is checked before startup, and state-layout changes are selected by a named plan and activation height. The transferable lesson is to make upgrades explicit, versioned, reviewable, height-bound, and fail-closed.

Tazvera must use its own state model and C++26 runtime. Do not copy external framework code or assume another project's storage model, module lifecycle, or migration semantics apply here.

## 2. Current Tazvera boundary

At the reviewed main baseline (`54eaa1e`):
- Core version is declared centrally in `include/taz/types.hpp`.
- Startup requires a trusted genesis commitment and validates the loaded chain against it.
- Protocol 3 is the existing chain format/behavior baseline.
- Protocol 4 is a new-genesis design; it is not a migration of protocol-3 history.
- No general named, height-activated application upgrade framework or state migration registry is currently established by this audit.

Do not infer that changing `CORE_VERSION` or `PROTOCOL_VERSION` alone is a safe network upgrade.

## 3. Required upgrade manifest (proposal)

Before any future state-changing upgrade is implemented, define a canonical, reviewable manifest with at least:

| Field | Purpose |
|---|---|
| `upgrade_id` | Unique immutable name, e.g. `vX.Y-state-layout-1`. |
| `chain_id` | Prevent applying a plan to another chain. |
| `genesis_commitment` | Bind the plan to the exact network genesis. |
| `from_protocol` / `to_protocol` | Exact protocol transition; no implicit ranges. |
| `from_state_schema` / `to_state_schema` | Explicit persisted-state format versions. |
| `activation_height` | Deterministic chain height at which the plan becomes mandatory. |
| `minimum_binary_version` | Reject binaries that cannot safely execute the plan. |
| `migration_id` and `migration_hash` | Identify and commit to the reviewed migration implementation. |
| `expected_pre_state_root` (when feasible) | Detect an unexpected state before migration. |
| `expected_post_state_root` or validation commitment | Verify the result against independently reproducible expectations. |

Encoding must be canonical and domain-separated. Unknown mandatory fields, duplicate fields, invalid lengths, mismatched chain/genesis, or unsupported versions must be rejected.

## 4. Activation and node behavior

1. A proposal is published and reviewed before its activation height. It must identify the exact source commit, binary release, migration, test evidence, and rollback limitations.
2. Every node checks the manifest against its configured chain ID and trusted genesis before it accepts the plan.
3. A node running an incompatible binary must stop before processing the activation height. It must not silently continue under old rules.
4. At activation, all nodes derive the same transition from the same committed manifest and chain state. No local wall-clock scheduling or operator-specific choice may change consensus results.
5. If the required migration or validation fails, the node stops and preserves the pre-upgrade data. It must not partially write a new state and continue.
6. After activation, an old binary must refuse to open or extend the upgraded state unless a separately specified read-only recovery mode is proven safe.
7. A downgrade is not a rollback. Reverting software after a state transition may be unsafe; recovery must use a separately designed, auditable procedure.

## 5. Crash safety and migration rules

Any future migration must:
- Run deterministically: identical committed input state and manifest produce identical output bytes/state root.
- Avoid network calls, wall-clock inputs, random values, environment-dependent ordering, and unbounded resource use.
- Validate all input bounds before allocating or mutating state.
- Write to a new temporary state or journaled transaction, verify it, flush required data, then atomically publish the new state where the platform supports it.
- Preserve a recoverable pre-upgrade copy until post-upgrade validation succeeds; do not silently delete the only known-good copy.
- Be safe under process termination at every write boundary. Restart must either resume from a well-defined durable phase or fail closed without exposing a partial state.
- Verify supply conservation, account/nonce constraints, asset ownership, validator commitments, state roots, and chain-specific invariants relevant to the migrated fields.
- Record the upgrade ID, source/target schema, activation height, and resulting commitment in durable metadata.

A migration must not mint, burn, reassign, or unlock value unless the separately approved protocol specification explicitly requires it and the test suite proves the exact accounting.

## 6. Protocol-3 and protocol-4 constraints

- Protocol 3 remains byte-for-byte and behaviorally unchanged by any protocol-4 consensus work.
- Protocol 4 uses a new genesis commitment and four genesis validators. Do not create an implicit protocol-3 history conversion.
- A future protocol-4 software upgrade must preserve validator identity, validator-set commitment, vote domain, durable anti-double-sign state, finalized height, and certificate verification semantics unless a separately approved consensus specification explicitly changes them.
- Never let a software upgrade reset durable validator safety state or permit a validator to sign conflicting votes after restart.
- A consensus-rule change requires its own protocol specification, activation rules, adversarial tests, and independent review. It is not an ordinary software patch.

## 7. Required test matrix before implementation

| Test | Required result |
|---|---|
| Wrong chain ID or genesis | Reject before mutation. |
| Wrong source protocol/schema | Reject before mutation. |
| Unknown upgrade ID or migration hash | Fail closed. |
| Node binary below minimum version | Refuse activation. |
| Activation height not reached | Continue under current rules only. |
| Activation height reached with supported binary | Apply exactly the committed transition. |
| Crash before migration | Original state remains readable. |
| Crash during each write/flush/rename phase | No partial state is accepted on restart. |
| Re-run after completed migration | Idempotently recognize completion; never apply twice. |
| Corrupt/truncated manifest or journal | Refuse startup; preserve files for diagnosis. |
| Post-migration invariants/state commitment mismatch | Refuse to publish upgraded state. |
| Old binary after activation | Refuse unsafe downgrade. |
| Protocol-3 regression suite | Existing protocol-3 behavior and commitments remain unchanged. |
| Protocol-4 safety restart suite | Durable votes, locks, and finalized height remain intact. |
| Linux and Windows filesystem behavior | Atomicity and durability assumptions are tested separately. |

## 8. Explicitly out of scope

- No protocol-3-to-protocol-4 migration.
- No automatic genesis replacement.
- No live code or state migration in this PR.
- No staking, penalties, governance, cross-network messaging, virtual machines, or tokenomics changes.
- No change to consensus messages, validator keys, or certificate encoding.
- No promise of rollback after a consensus-breaking activation.

## 9. Acceptance gate

Do not implement an upgrade framework until the current protocol-4 live consensus runtime, durable safety/restart path, state persistence guarantees, and testnet operational model have been independently reviewed. The first implementation should be a narrowly scoped, non-consensus metadata/version gate with tests; state migration should be a separate later PR with its own threat model and crash-injection coverage.
