# Chain-split and network design lessons

Status: research only. This document does not import external chain code, change protocol behaviour, or authorize a merge.

## Why these lessons matter

A major network failure can leave an older network and a successor network operating separately. Their histories, software generations, governance choices, and upgrade paths may diverge. They are useful case studies, not drop-in designs for Tazvera.

Tazvera is a bespoke C++26 implementation with a deliberately separate protocol-3 baseline and protocol-4 consensus work. Porting another project's modules or consensus code wholesale would be unsafe and would introduce a different runtime, dependency set, state model, and operational assumptions.

Any future source reuse requires a separate legal and security review. This document records general engineering lessons only; it contains no copied source and grants no permission to reuse third-party code.

## Lessons from two generations of a split network

- A chain split can produce two independently evolving networks. Never assume their histories, identifiers, state, validators, or upgrade rules remain interchangeable.
- Successor networks can move to newer dependency generations while older networks retain earlier stacks. Record exact dependency versions and assess each network independently.
- A coordinated security patch and upgrade process is a useful model for dependency-risk response. It is not a reason to add unrelated execution environments or modules.
- Different generations can make different architecture choices. Do not combine components or assume behaviour is identical merely because they share ancestry.
- Preserve clear network identity and genesis commitments. Never let software accidentally connect to or accept state from the wrong network.

## Tazvera baseline to preserve

The reviewed project baseline describes Tazvera as a local prototype, not a public testnet or mainnet. Its operational readiness, consensus/finality, producer failover, cross-machine networking, TLS configuration, and API exposure must be assessed from current code and tests rather than assumed.

The codebase has its own C++26 runtime, protocol boundaries, cryptographic identity, state transition rules, persistence, networking, and wallet separation. Keep this research independent from active protocol work. Do not change protocol 3, wallet behaviour, TLS, or consensus wire formats as part of this document.

## Candidate lessons for Tazvera (not approved implementation tasks)

| # | General lesson to inspect | Tazvera recommendation | Timing / guardrail |
|---|---|---|---|
| 1 | End-of-block invariant checks | ADAPT. Define explicit supply, nonce, held-funds, validator-set, and state-root invariants with deterministic failure reporting. | Design against Tazvera state first. Never halt a live chain from an unbounded or attacker-triggerable check. |
| 2 | Deterministic transaction pre-validation | COMPARE. Map ordered transaction checks to Tazvera's signature, chain ID, nonce, expiry, fee, size, and replay checks. | Much is already present. Look for missing ordering/edge-case tests; do not duplicate validation paths. |
| 3 | Validator lifecycle | DEFER. Study bonded, unbonding, jailed, reactivation, and validator-set transition rules. | Tazvera currently has four genesis validators in protocol 4; staking economics and delegation are not approved. No tokenomics assumptions. |
| 4 | Conflicting-vote evidence | ADAPT LATER. Define how signed conflicting votes are represented, verified, persisted, and replay-protected. | Only after protocol-4 vote/certificate rules are complete. Evidence must be cryptographically verifiable and bounded. |
| 5 | Downtime / liveness accounting | ADAPT LATER. Study missed-vote windows and validator liveness accounting. | Do not punish on transient network delay. Define deterministic windows and recovery semantics first. |
| 6 | Penalty and jail policy | DEFER. Separate evidence collection, penalty calculation, jail state, and unjail conditions. | No penalty percentages or economic policy copied. Requires governance and tokenomics design. |
| 7 | Software upgrade handlers / version gates | ADAPT. Add an explicit protocol/app version compatibility and upgrade checklist. | Important before public testnet. Must reject unsafe downgrade and preserve protocol-3 compatibility. |
| 8 | Genesis validation and migration discipline | ADAPT. Expand genesis validation with cross-field invariants and reproducible fixtures. | Tazvera has genesis pinning and protocol-4 validator commitment already; do not introduce a migration path because protocol 4 is a new genesis. |
| 9 | Block lifecycle ordering | STUDY. Document deterministic phases for validation, execution, invariant checks, certificate verification, and commit. | Must fit Tazvera's C++ state machine; no dynamic module/plugin ordering. |
| 10 | Simulation and randomized testing | ADOPT. Add deterministic seeded state-machine simulations, adversarial validator schedules, and invariant checks after every transition. | Strong candidate for a standalone test-only PR after identifying existing test coverage. |
| 11 | Cross-network light-client and packet safety | DEFER. Study trust periods, proof verification, replay protection, and packet timeouts. | No cross-network messaging implementation now. It expands the attack surface substantially. |
| 12 | Deterministic execution resource limits | REJECT FOR NOW. Study resource metering and deterministic execution only as future reference. | No smart-contract VM until core consensus, storage, upgrades, and resource accounting are secure. |

## Proposed PR-sized work packages (for independent review)

These are candidate scopes, not twelve PRs already implemented:
1. Test-only: deterministic seeded state-machine simulation harness.
2. Test-only: supply/held/burned invariant checks across random transaction sequences.
3. Test-only: adversarial four-validator schedule matrix for protocol 4.
4. Docs: protocol/app version and upgrade compatibility policy.
5. Test-only: genesis cross-field invariant matrix for protocol 3 and protocol 4.
6. Design: validator evidence format and replay-protection requirements (no penalty action).
7. Design: downtime accounting requirements (no penalties).
8. Design: deterministic block transition phase contract.
9. Audit: transaction validation ordering and duplicate-check inventory.
10. Audit: persistence/restart crash-point matrix.
11. Research only: cross-network light-client threat model (no code).
12. Research only: deterministic execution resource-metering threat model (no code).

Do not open all twelve as implementation PRs without checking current source coverage and dependencies. Several overlap existing features or depend on unfinished protocol-4 finality. Prefer one red-test-first PR at a time, based on latest main, and wait for green CI before the next.

## Acceptance checklist before any implementation PR

- State the exact bug or missing guarantee in Tazvera; an external feature name alone is not a reason.
- Identify existing Tazvera code/tests so we do not duplicate or conflict with ongoing work.
- Write a failing regression/property test first where practical.
- Keep each PR to one independent concern; no protocol-3 behaviour change unless separately approved.
- Run the required C++26 toolchain and full CI. A docs-only PR must be labelled as such; do not imply code tests were run.
- Record changed files, test commands, results, and known gaps.
- Ask independent reviewers to verify the proposal; do not merge automatically.

## Scope note

This is a general engineering study of network splits, version divergence, upgrade discipline, and transferable security practices. It is not an endorsement of another network, a code port, or an approved implementation plan.
