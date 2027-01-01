# Ten-chain architecture and TAZVERA product-quality benchmark

**Review date:** 2026-12-30  
**Purpose:** Translate official architecture patterns into a practical engineering and design baseline for TAZVERA Chain.  
**Status:** Research only; no protocol change is authorized by this document.

## Review scope

- Review date: 2026-12-30. This is engineering research, not a chain ranking.
- Scope: ten established networks and their officially documented architecture patterns.
- Sources are official project documentation or the project's own whitepaper.
- Performance numbers are not compared because workload and benchmark methodology differ.
- A documented feature in another chain is not evidence that TAZVERA implements it.
- Adoption means investigate and specify; it does not authorize a protocol change.
- Defer means keep a capability out until its dependencies and threat model are ready.
- TAZVERA Chain remains a local prototype, not a public mainnet.

## Bitcoin — UTXO, proof of work, independent validation

- Full nodes independently validate blocks and transactions against consensus rules.
- Blocks link through previous-block hashes; transaction Merkle roots commit to block contents.
- The UTXO model represents spendable outputs rather than mutable account balances.
- Proof of work and cumulative chain work determine the accepted chain.
- Same-height forks are expected; nodes converge through chain selection.
- Full validation from genesis has a different trust model from server-trusting queries.
- SPV clients use headers and Merkle proofs but do not validate every transaction.
- Peer networking is separate from consensus validity.
- Archival and pruned nodes make different historical-data availability promises.
- Wallet roles can be split into key generation, signing, address distribution, and broadcasting.
- Signing-only wallets can remain offline while networked services handle chain data.
- Adopt: explicit full-node versus light-client descriptions.
- Adopt: offline signing as a future wallet capability, with signed-transaction transport.
- Investigate: compact proofs only after header sync and proof verification exist.
- Defer: SPV claims until trust assumptions and proof verification are specified.
- Do not copy: proof-of-work mining or the UTXO model without a deliberate protocol decision.
- Official references: https://developer.bitcoin.org/devguide/block_chain.html
- Official references: https://developer.bitcoin.org/devguide/p2p_network.html
- Official references: https://developer.bitcoin.org/devguide/operating_modes.html
- Official references: https://developer.bitcoin.org/devguide/wallets.html

## Ethereum — separate execution and consensus clients

- A modern Ethereum node combines an execution client and a consensus client.
- A validator client is an additional role for operators proposing blocks and attesting.
- Execution and consensus clients use separate peer-to-peer networks.
- The execution client validates transactions, manages the pool, executes EVM code, and stores state.
- The consensus client handles proof-of-stake consensus, fork choice, and consensus block propagation.
- A local Engine API boundary connects consensus to execution.
- Multiple client implementations reduce dependence on one codebase.
- Wallets and applications use JSON-RPC rather than node internals.
- Execution validity and consensus selection are distinct responsibilities.
- A node can follow the chain without operating a validator.
- Adopt: explicit boundaries between consensus orchestration and deterministic execution.
- Adopt: separate health indicators for consensus, persistence, peer transport, and API.
- Investigate: a stable internal interface between consensus runtime and chain state transitions.
- Defer: multiple independent client implementations until protocol interfaces stabilize.
- Do not copy: a two-client deployment topology as a requirement for a four-validator devnet.
- Official references: https://ethereum.org/developers/docs/nodes-and-clients/node-architecture/
- Official references: https://ethereum.org/developers/docs/nodes-and-clients/

## Solana — accounts, programs, instructions, compute

- Solana describes validators maintaining a shared account-based record.
- Accounts hold data; programs hold executable on-chain logic.
- Transactions contain instructions and may invoke other programs.
- Program-derived addresses provide deterministic addresses controlled by program logic.
- Fees and compute limits are part of transaction processing.
- The developer model centers on accounts, programs, instructions, and cross-program invocations.
- Wallets sign transactions while RPC services provide network access.
- State access patterns affect concurrency and execution tradeoffs.
- Parallel execution depends on declared account access patterns.
- Documentation organizes concepts around concrete developer primitives.
- Adopt: task-oriented documentation for signing and transaction submission.
- Adopt: explicit fee, nonce, and execution-failure explanations before signing.
- Investigate: declared read/write access only if deterministic parallel execution is designed.
- Defer: a general smart-contract runtime; it is not in the validated TAZVERA scope.
- Do not copy: account/program semantics without a protocol-level state-model decision.
- Official reference: https://solana.com/developers/docs/core

## Cosmos SDK and CometBFT — modular application chains

- Cosmos SDK is a framework for application-specific blockchains, not one fixed chain.
- Application behavior is composed from modules with explicit responsibilities.
- The SDK separates application logic from consensus, networking, and data availability.
- CometBFT supplies BFT consensus for many Cosmos SDK chains.
- IBC provides a protocol for secure cross-chain communication.
- Modules can own isolated state and communicate through defined interfaces.
- Capability-based security limits which modules can exercise particular powers.
- Optional VM layers can add EVM compatibility without making it the only execution model.
- The stack supports permissioned and public network configurations.
- Modularity allows subsystem evolution when interfaces remain stable.
- Adopt: strict module and subsystem boundaries even in a single C++ executable.
- Adopt: capability-oriented review of privileged operations and recovery authorities.
- Adopt: explicit compatibility checks across application and consensus versions.
- Investigate: interoperability only after proof verification and light-client trust are designed.
- Defer: a generic module framework until multiple real modules need it.
- Do not claim: native interoperability without independently verifiable cross-chain proofs.
- Official references: https://docs.cosmos.network/sdk/latest/learn/intro/overview
- Official references: https://docs.cosmos.network/

## Polkadot — relay chain, shared security, runtime

- Polkadot uses a relay-chain model to coordinate shared security for connected chains.
- Parachains provide application-specific execution environments.
- Nominated Proof of Stake determines validator participation and stake backing.
- Cross-Consensus Messaging is used for communication between consensus systems.
- Polkadot SDK nodes separate the client from the runtime.
- The client manages networking, storage, pools, consensus, and runtime execution.
- The runtime defines the chain state transition function and can be upgraded independently.
- WebAssembly provides a platform-neutral runtime execution format.
- Upgradeability is an explicit protocol feature with governance dependencies.
- Shared security adds coordination and compatibility complexity.
- Adopt: separate software version, protocol version, and chain identity in status output.
- Adopt: a formal protocol-upgrade checklist with activation and compatibility rules.
- Investigate: runtime upgradeability only with deterministic state migration guarantees.
- Defer: parachain-style shared security; it is outside the current network design.
- Do not copy: generic runtime upgrade frameworks before a real upgrade is required.
- Official references: https://developers.polkadot.com/reference/polkadot-hub/consensus-and-security/relay-chain/
- Official references: https://docs.parity.io/polkadot-sdk/reference/node-and-runtime/

## Avalanche — chain manager, VMs, peer security

- AvalancheGo is the official Go node implementation for the Primary Network and Avalanche L1s.
- The Primary Network separates P-Chain, C-Chain, and X-Chain responsibilities.
- The P-Chain manages validator and staking operations.
- The C-Chain supports EVM smart-contract execution.
- The X-Chain has a chain-specific asset model and historical DAG design.
- Snow-family consensus engines are used for relevant chains.
- The node includes chain manager, networking, VMs, APIs, and persistent storage.
- Custom virtual machines allow application-specific chain behavior.
- Peer networking includes mutual TLS, throttling, peer scoring, and subnet-aware gossip.
- APIs are exposed through structured HTTP and WebSocket namespaces.
- Adopt: chain-scoped API namespaces and visible network identity.
- Adopt: mutual authentication, rate limits, and peer-health signals before public exposure.
- Investigate: pluggable execution only if a second execution environment becomes necessary.
- Defer: multiple chain instances until single-chain operations are production-ready.
- Do not copy: multi-chain topology just to increase a feature list.
- Official reference: https://docs.avax.network/docs/nodes/architecture

## Cardano — ledger, consensus, networking, scripting

- Cardano separates ledger, consensus, networking, and scripting responsibilities.
- The node combines consensus, ledger, and networking with configuration, CLI, logging, and monitoring.
- The node-to-node protocol multiplexes chain-sync, block-fetch, and transaction-submission mini-protocols.
- Consumer-driven flow control lets a receiver request work when it is ready.
- Protocol version negotiation supports evolving mini-protocol sets.
- The ledger is specified independently from networking and consensus.
- Ouroboros consensus handles chain selection and protocol-era transitions.
- Plutus provides a bounded scripting environment with declared execution budgets.
- Tooling includes CLI, wallet, database synchronization, and monitoring components.
- The architecture emphasizes clear boundaries and formal protocol definitions.
- Adopt: bounded, consumer-driven network work for synchronization.
- Adopt: explicit ledger, consensus, and networking boundaries in design documents.
- Adopt: protocol negotiation before expanding peer capabilities.
- Investigate: formal state-transition specifications for consensus-critical rules.
- Defer: on-chain scripting until deterministic metering and sandboxing are designed.
- Do not copy: a complex hard-fork combinator without a multi-era upgrade requirement.
- Official references: https://docs.cardano.org/about-cardano/explore-more/cardano-architecture
- Official references: https://developers.cardano.org/docs/developers/curriculum/fundamentals/cardano-components/

## NEAR — restartable node and sharded state

- nearcore is a stateful, restartable node process.
- Nodes agree on a transaction sequence and deterministically apply it to local state.
- Sharding divides state so a node need not hold every part of the full state.
- The node persists execution results and resumes synchronization after restart.
- The architecture reference describes RocksDB as its storage engine.
- JSON-RPC provides the interface between clients and the node.
- Sharding changes data availability, execution, routing, and state synchronization.
- A restartable process needs durable progress markers and a defined catch-up procedure.
- Node state and user-facing query services are related but separate concerns.
- Adopt: explicit restart and catch-up acceptance tests.
- Adopt: persistence checkpoints and operator-visible sync progress.
- Investigate: state partitioning only after storage growth and workload measurements justify it.
- Defer: sharding; TAZVERA has no sharded execution or cross-shard protocol.
- Do not copy: distributed state without a capacity problem and proof strategy.
- Official reference: https://github.com/near/nearcore/blob/master/docs/architecture/README.md

## Aptos — validator roles, Move, parallel execution

- Aptos describes validator nodes, full nodes, and light clients as distinct roles.
- Validator voting weight is related to stake in the documented design.
- Full nodes replicate transaction and blockchain state from validators or other full nodes.
- Light clients can verify selected data using validator-signed proofs.
- The architecture emphasizes Move for resource-oriented smart-contract programming.
- Transaction processing uses batching, pipelining, and parallel execution techniques.
- Block-STM is designed to support parallel execution while preserving atomicity.
- Validator-set rotation and performance reputation are documented design principles.
- A validator may be inactive while synchronizing or when it does not meet participation requirements.
- Performance design is coupled to transaction execution and state-access semantics.
- Adopt: clear node-role definitions and proof-verification language.
- Investigate: parallel execution after read/write conflicts and deterministic replay are specified.
- Defer: Move or a new smart-contract language; no VM is in validated scope.
- Do not copy: stake-weighted selection into fixed equal-weight protocol-4 genesis without a new design.
- Do not claim: Block-STM-like parallelism without conflict, determinism, and benchmark evidence.
- Official reference: https://aptosnetwork.com/whitepaper/aptos-whitepaper_en.pdf

## Sui — object model, Mysticeti, transaction effects

- Sui uses an object-centric state model rather than one account key-value store.
- Objects have globally unique identifiers, owners, versions, and transaction digests.
- Transactions consume object references and produce new or mutated objects.
- Ownership distinguishes address-owned, shared, immutable, wrapped, and consensus-address-owned objects.
- Shared objects require consensus ordering for concurrent access.
- Move packages are stored as immutable on-chain objects.
- Mysticeti is a DAG-based consensus protocol described in official documentation.
- The documented quorum threshold is greater than two-thirds of stake.
- The transaction flow includes a full node, validator submission, consensus, execution, and effects certification.
- Transaction-effects certification and checkpoint certification are described as finality paths.
- The object/transaction DAG can audit history for a subset of objects.
- Execution can parallelize transactions that touch independent objects.
- Adopt: explicit asset history and current-owner verification in the explorer.
- Adopt: separate transaction inclusion, validation, execution, and finality states.
- Investigate: asset-centric history for TAZVERA's existing RWA registry.
- Defer: object-centric state migration; it changes transaction, storage, and API semantics.
- Do not copy: DAG consensus or object versions as UI features without protocol guarantees.
- Official references: https://docs.sui.io/develop/sui-architecture
- Official references: https://docs.sui.io/develop/sui-architecture/object-model
- Official references: https://docs.sui.io/develop/sui-architecture/consensus

## Cross-chain comparison and caveats

- Bitcoin: UTXO state; proof-of-work chain selection; full-node validation and offline signing.
- Ethereum: account state and EVM; proof-of-stake; separate execution and consensus clients.
- Solana: accounts and programs; validator network; instruction-oriented developer model.
- Cosmos SDK: modular application state; often CometBFT; application modules separated from consensus.
- Polkadot: runtime-defined state; relay-chain shared security; client/runtime separation.
- Avalanche: chain-specific state and VMs; Snow-family consensus; chain manager and mutual TLS.
- Cardano: ledger and Plutus; Ouroboros; flow-controlled mini-protocols.
- NEAR: sharded state; restartable node; RPC and catch-up as explicit concerns.
- Aptos: Move resources; validator/full/light-node roles; pipelined parallel execution.
- Sui: objects and transaction DAG; Mysticeti; effects-oriented finality.
- TPS figures are excluded: workloads, hardware, and finality definitions differ.
- Finality may mean probabilistic confidence, a consensus certificate, or certified effects.
- An algorithm name does not prove correct implementation or secure operation.
- Modularity improves boundaries but increases deployment and compatibility complexity.
- Sharding and parallel execution require state semantics; they are not bolt-on features.
- Wallet and explorer layouts must follow the chain's actual state model.
- Operator independence, key custody, and upgrade governance are part of network security.

## TAZVERA observed baseline and constraints

- The core is C++ with CMake and C++26; OpenSSL 3 supplies cryptographic primitives.
- The node binary is taznode.
- The repository contains transaction, block, state, persistence, networking, API, and TLS components.
- Protocol-4 code includes validator sets, vote encoding, commit certificates, durable safety, gossip, and runtime.
- The taznode --serve path can instantiate consensus for protocol-4 when the local identity is a validator.
- Consensus peer dialing and message handling are integrated into the node loop.
- The runtime persists safety state before releasing votes.
- Chain acceptance validates certificates and finalized state.
- The CLI currently refuses combining consensus mode with TLS.
- Protocol-4 consensus blocks are currently empty; transaction inclusion remains open.
- Deeper-fork reorganization remains open.
- Cross-machine consensus and TLS integration remain open.
- CHAIN_ID is currently a compile-time constant, not a configurable network identity.
- Website, docs site, explorer, and brand assets have build/check scripts.
- Brand tokens define site/docs colors, typography, spacing, and component foundations.
- CI builds/tests the core, runs sanitizers, and checks generated website, docs, explorer, and brand assets.
- Do not describe the repository as mainnet-ready.
- Do not call local four-process tests proof of independent operator decentralization.
- Do not expose API or peer transport publicly without documented security controls.
- Do not describe consensus as TLS-protected while consensus and TLS cannot be combined.
- Do not imply consensus blocks include user transactions.
- Do not imply deep reorganization is implemented.
- Do not present demo-chain explorer data as live network data.
- Do not claim CI passed unless the exact commit's workflow is green.
- Do not remove failing tests to make a build green.

## Target architecture quality baseline

- Protocol identity: chain ID names the network; genesis commitment pins exact initial state and parameters.
- Protocol identity: signed messages bind chain identity, genesis, height, round, and message type as required.
- Protocol identity: validator membership comes from the committed validator set, never peer-provided labels.
- Protocol identity: canonical serialization rejects duplicate, missing, unknown, and trailing fields where required.
- Protocol identity: every size-bearing field has an upper bound before allocation.
- Consensus: proposal validation is separate from vote collection.
- Consensus: local vote and lock state is durably persisted before broadcast.
- Consensus: certificates bind one height, one round, and one exact block hash.
- Consensus: quorum uses total voting power and a strict greater-than-two-thirds threshold.
- Consensus: no timeout or proposer schedule can manufacture finality.
- Consensus: insufficient quorum stops finalization rather than selecting a conflicting block.
- Consensus: round changes use an injected clock and deterministic tests.
- Consensus: old messages are bounded, authenticated, and classified as stale or invalid.
- Consensus: peer I/O must not block timer progress.
- Execution: block application is atomic; either all state changes commit or none do.
- Execution: signature, nonce, fee, and state-transition rules are explicit.
- Execution: amount, fee, counter, and height arithmetic has defined overflow behavior.
- Execution: transaction count, serialized bytes, and computational work are bounded.
- Execution: deterministic state-root computation is a mandatory invariant.
- Networking: authenticate peer identity before granting validator privileges.
- Networking: rate limits distinguish unauthenticated sources from authenticated identities.
- Networking: bound connections, message bytes, sync work, and per-peer request rates.
- Networking: use receiver-driven flow control for long-running synchronization.
- Networking: consensus traffic cannot be starved by bulk synchronization.
- Networking: remote validator traffic requires mutual TLS before public operation.
- Persistence: chain and safety records use atomic replacement and durable flushes.
- Persistence: one writer owns each chain file; a second writer fails safely.
- Persistence: safety records bind chain, genesis, and local validator identity.
- Persistence: missing, corrupt, or mismatched safety state fails closed.
- Persistence: never silently reset anti-double-sign state.
- Persistence: restart tests verify height, round, lock, and last-vote state.
- API: read-only endpoints are separate from transaction submission.
- API: node never requests or receives wallet private keys.
- API: content type, body size, fields, numeric ranges, and signatures are validated.
- API: CORS uses exact allowlists; health is distinct from consensus health.
- Explorer: every page identifies chain, genesis, protocol, source, and freshness.
- Explorer: block inclusion and finality are displayed as separate states.
- Explorer: asset owner is the owner recorded by the chain, not a legal-title claim.
- Explorer: missing or stale API data is unavailable, never silently rendered as zero.
- Explorer: demo, local, and live data are visually and textually distinct.

## Design system — layout, color, typography, alignment

- Use brand tokens as the only source of brand colors; do not repeat color literals in product files.
- Preserve the dark forest-green foundation and restrained saffron primary-action accent.
- Use emerald as a supporting signal, not as the color for every interactive state.
- Reserve bright accents for primary actions, focus indicators, and meaningful status.
- Use neutral grey lines for card boundaries; avoid outlining every nested element.
- Keep gradients away from dense data tables when they reduce text contrast.
- Use consistent color semantics across chain site, docs, explorer, and wallet.
- Never use color alone to communicate success, warning, finality, or error.
- Define one spacing scale for headers, sections, cards, forms, and tables.
- Use a consistent maximum content width for reading pages.
- Use a narrower measure for long-form documentation than for dashboards.
- Align page titles, section headings, filters, and content edges to one grid.
- Use a predictable sidebar width and fluid content column on desktop.
- Collapse sidebars into compact navigation on small screens.
- Keep dashboard metrics in a responsive grid with stable card heights.
- Align numeric values by baseline and use tabular numerals.
- Right-align numeric table columns; left-align labels and descriptions.
- Allow wide tables to scroll inside their own container, not the whole page.
- Keep primary actions in a consistent location within related forms.
- Use a consistent vertical rhythm between title, description, filters, and data.
- Use approved local font assets and brand type families.
- Use display type for short titles, not paragraphs or dense data.
- Use monospace for hashes, addresses, code, IDs, and machine-readable values.
- Use tabular numerals for balances, heights, fees, and timestamps.
- Maintain hierarchy across page title, section title, card title, label, and helper text.
- Ensure Hindi and English text have equivalent hierarchy and font coverage.
- Background uses a dark neutral/forest base; elevated surfaces use a small consistent step.
- Primary text is high-contrast light neutral; secondary text must still meet contrast requirements.
- Primary action uses saffron/orange with a readable foreground.
- Positive, warning, error, pending, and finalized states have distinct labels and icons.
- Finality must not reuse generic success styling without a clear Finalized label.
- Disabled controls remain readable; focus outlines must be visible and not clipped.
- Chart palettes should be color-blind-aware and use direct labels where practical.
- Buttons need primary, secondary, quiet, destructive, disabled, loading, and focus states.
- Links remain visually distinguishable from body text.
- Forms show labels, helper text, validation, and actionable errors.
- Tables have consistent row height, alignment, sorting affordances, and empty states.
- Cards use one border and one elevation strategy, not nested shadows.
- Dialogs trap focus, close predictably, and preserve context after dismissal.
- Menus support keyboard navigation, Escape-to-close, and visible focus.
- Copy controls announce success and provide access to the full value.
- High-risk actions require an explicit review step.
- Responsive behavior is tested at narrow phone, tablet, and desktop widths.
- Loading skeletons preserve eventual content geometry; errors explain safe retry behavior.

## Explorer information architecture

- Overview: chain identity, current height, finalized height, and data-source status.
- Blocks: height, timestamp, proposer, transaction count, certificate, and finality.
- Transactions: search by ID with pending, included, rejected, and finalized states.
- Validators: identity, status, voting power, last activity, and evidence source.
- Assets: ID, kind, current chain owner, document hash, and registration history.
- Network: peer count, sync status, protocol version, and API health.
- Block detail: show height and finality status first.
- Block detail: show full block hash and parent hash with copy controls.
- Block detail: show local time and UTC, proposer identity, and certificate information.
- Block detail: show transaction count and block size only when measured.
- Transaction detail: show sender, recipient, amount, fee, nonce, and chain identity.
- Transaction detail: signature verification is separate from inclusion status.
- Transaction detail: inclusion and finality are separate milestones.
- Transaction detail: HTTP 200 alone does not mean a transaction committed.
- Validator detail: show public identity, chain-assigned index, and voting power.
- Validator detail: show participation only when derived from reliable runtime data.
- Validator detail: never expose private keys or safety-record contents.
- Asset detail: show asset ID, kind, document hash, and current recorded owner.
- Asset detail: explain that a document hash is not the underlying legal document.
- Asset detail: show ownership transfers and recovery only when state is verifiable.
- Never invent uptime, TPS, validator status, or live data.

## Security and reliability acceptance gates

- Protocol: a written threat model exists for every network-facing protocol.
- Protocol: canonical encodings, maximum sizes, and replay-protection tests exist.
- Protocol: signatures bind the correct chain, genesis, height, round, and message type.
- Protocol: quorum and validator-set invariants have adversarial tests.
- Node: missing or invalid genesis pin fails closed.
- Node: corrupt safety state fails closed; a second writer cannot mutate the same file.
- Node: slow peers cannot indefinitely block consensus timers.
- Node: resource limits apply before expensive parsing or allocation.
- Node: logs redact secrets and never print private keys.
- Network: four-process tests cover one down, two down, restart, partition, and healing.
- Network: delayed, reordered, duplicated, stale, and invalid messages are tested.
- Network: a cross-machine run records exact commit hashes and logs.
- Network: consensus plus mutual TLS is tested before remote validator instructions are recommended.
- Product: generated site/docs/explorer files are rebuilt from source data.
- Product: contrast covers text, controls, and status indicators.
- Product: keyboard-only navigation works on primary flows.
- Product: mobile layouts are checked for clipping and horizontal overflow.
- Product: demo/local/live labels are visible wherever chain data is shown.
- Release: unit, integration, fault, and sanitizer suites run on the same candidate commit.
- Release: protocol and genesis commitments are published independently.
- Release: operator instructions are rehearsed by someone other than the implementer.
- Release: rollback, incident response, and independent security review are complete.
- No public-network or real-value claim is made before all required gates pass.

## Prioritized engineering plan and PR review

- P0: correct stale consensus documentation to match the current runtime integration.
- P0: keep the known late-validator fault-test failure visible until reproduced and fixed.
- P0: do not weaken assertions to turn a flaky test green.
- P0: record exact command, compiler, platform, and commit for every test result.
- P1: enforce connect, handshake, read, and write deadlines in the transport itself.
- P1: measure dial duration, handshake duration, message age, and timeout reason.
- P1: test connected peers that send no bytes or partial frames slowly.
- P1: test invalid identity, invalid payload, duplicate, and stale-round messages.
- P1: test validator restart at each consensus phase.
- P1: test two unavailable validators and assert no new certificate commits.
- P2: design consensus-plus-TLS with mutual validator authentication.
- P2: keep certificate rotation separate from validator-set rotation.
- P2: add cross-machine tests with clock skew and packet loss.
- P2: record a reproducible four-machine run before calling the network a testnet.
- P3: specify signed transactions inside consensus blocks, mempool order, expiry, and duplicate handling.
- P3: add stable API errors, request-size limits, and pending-to-finalized lifecycle tests.
- P3: add wallet integration tests against a local node.
- P4: verify every explorer field against a live API response or chain-file parser.
- P4: add source/freshness labels and visual regression captures.
- P4: centralize color, typography, spacing, and radius tokens.
- P5: measure chain-file growth, sync throughput, API latency, and memory under bounded load.
- P5: configure chain ID before multi-network deployment.
- P5: design proof verification before promising trust-minimized cross-chain reads.
- Defer sharding, VM plugins, staking economics, and governance until a demonstrated need exists.
- Every PR must solve a demonstrated problem and name the affected architecture layer.
- Every PR must preserve or explicitly version public interfaces and serialized formats.
- Every PR must add a failing regression test before a behavior fix where feasible.
- Every PR must cover boundaries, malformed input, concurrency, and restart where relevant.
- Every PR must state exact test commands and must not claim unrun tests passed.
- Every UI PR must use shared tokens, responsive layout, keyboard access, and real empty/error states.
- Every security-sensitive PR must state trust boundaries and fail-closed behavior.
- Any consensus change needs adversarial tests and a separate review gate.
- Any visual-system change updates brand tokens and regenerates dependent product assets.
- Any public-network claim requires reproducible multi-machine evidence.

## Source register

- Bitcoin: https://developer.bitcoin.org/devguide/block_chain.html
- Bitcoin P2P: https://developer.bitcoin.org/devguide/p2p_network.html
- Bitcoin wallet: https://developer.bitcoin.org/devguide/wallets.html
- Ethereum: https://ethereum.org/developers/docs/nodes-and-clients/node-architecture/
- Solana: https://solana.com/developers/docs/core
- Cosmos: https://docs.cosmos.network/sdk/latest/learn/intro/overview
- Polkadot: https://developers.polkadot.com/reference/polkadot-hub/consensus-and-security/relay-chain/
- Avalanche: https://docs.avax.network/docs/nodes/architecture
- Cardano: https://docs.cardano.org/about-cardano/explore-more/cardano-architecture
- NEAR: https://github.com/near/nearcore/blob/master/docs/architecture/README.md
- Aptos: https://aptosnetwork.com/whitepaper/aptos-whitepaper_en.pdf
- Sui: https://docs.sui.io/develop/sui-architecture
- Maintenance: revisit only when an official source materially changes.
- Record the review date and exact URL for each revised observation.
- Keep TAZVERA implementation status in the repository's own requirements documents.
- Do not turn this comparison into a feature checklist that encourages unnecessary scope.
- Every proposed adoption needs a problem statement, threat-model impact, test plan, cost, and migration plan.
