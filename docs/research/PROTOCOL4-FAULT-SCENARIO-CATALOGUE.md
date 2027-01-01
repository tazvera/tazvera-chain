# Protocol-4 consensus fault-injection scenario catalogue

**Review date:** 2026-12-30  
**Status:** Acceptance-test specification only; no claim that these scenarios have passed.
**Context:** The open Slice-8 PR #222 reports an unresolved late-validator failure. Its proposed root cause remains a hypothesis until measured.

## Scenario 01 — All validators healthy

- Preconditions: Four distinct validator keys and identical genesis pins are loaded.
- Injection: Start all four nodes and allow normal peer dialing.
- Expected observation: Each node reaches the same certified height.
- Safety assertion: No height has two block hashes or duplicate validator votes.
- Liveness assertion: Three of four valid precommits are sufficient for progress.
- Evidence: Logs, chain files, certificate bytes, and process exit codes are retained.
- Failure classification: Any node divergence or missing certificate is a failure.

## Scenario 02 — One validator offline before proposal

- Preconditions: All four nodes are synchronized at height H.
- Injection: Stop validator 3 before the round-zero proposer starts.
- Expected observation: The other three validators continue to a later certified height.
- Safety assertion: No certificate contains fewer than three distinct validators.
- Liveness assertion: The three connected validators make progress within the scenario watchdog.
- Evidence: Record H, final height, votes, and restart state.
- Failure classification: A halt with three connected validators is a liveness failure.

## Scenario 03 — Two validators offline

- Preconditions: All four nodes have reached height H.
- Injection: Stop validators 2 and 3 before the next height.
- Expected observation: The two remaining nodes remain below H+1 finalized.
- Safety assertion: No two-vote certificate is accepted.
- Liveness assertion: Finality resumes only after quorum becomes reachable.
- Evidence: Capture chain hashes and certificate validation output.
- Failure classification: Any finalized height with only two votes is a safety failure.

## Scenario 04 — One validator returns

- Preconditions: Three validators continue while validator 3 is offline.
- Injection: Restart validator 3 with its original chain and safety files.
- Expected observation: The returning node catches up to the certified tip.
- Safety assertion: It does not sign a conflicting vote for an old height.
- Liveness assertion: The cluster continues finalizing during catch-up.
- Evidence: Record restart command, restored height, and last vote.
- Failure classification: A backward safety-state transition is a failure.

## Scenario 05 — Two validators return

- Preconditions: Two nodes remain online and finality is halted.
- Injection: Restart both offline validators in reverse shutdown order.
- Expected observation: All four nodes converge on one certified history.
- Safety assertion: No divergent same-height block survives healing.
- Liveness assertion: Finalization resumes after three-way communication returns.
- Evidence: Compare chain files and certificates after shutdown.
- Failure classification: Conflicting histories after healing are a safety failure.

## Scenario 06 — Crash before vote persistence

- Preconditions: A validator is at a known height and phase.
- Injection: Terminate the process before the durable vote write completes.
- Expected observation: Restart from the unchanged safety record.
- Safety assertion: No vote that was not durably recorded is treated as released.
- Liveness assertion: Other validators may progress with quorum.
- Evidence: Capture file hash before and after restart.
- Failure classification: A phantom vote or corrupted record is a failure.

## Scenario 07 — Crash after vote persistence

- Preconditions: A validator has durably written its vote but not yet broadcast it.
- Injection: Terminate the process at the persistence/broadcast boundary.
- Expected observation: Restart and recover the exact persisted vote.
- Safety assertion: The validator does not sign a conflicting vote.
- Liveness assertion: Peers can receive the already persisted vote again.
- Evidence: Compare encoded vote bytes before and after restart.
- Failure classification: A newly signed conflicting vote is a safety failure.

## Scenario 08 — Crash after broadcast

- Preconditions: A valid vote has been observed by at least one peer.
- Injection: Kill the validator immediately after send completion.
- Expected observation: Restart with the same identity and safety file.
- Safety assertion: The durable vote remains unchanged.
- Liveness assertion: Consensus resumes without waiting for an unsafe reset.
- Evidence: Capture peer receipt and local safety record.
- Failure classification: Lost durable vote state is a failure.

## Scenario 09 — Crash during certificate assembly

- Preconditions: Two valid precommits are known locally.
- Injection: Terminate before the third precommit arrives.
- Expected observation: Restart and continue collecting the missing vote.
- Safety assertion: No incomplete certificate is committed.
- Liveness assertion: Progress resumes when a valid quorum arrives.
- Evidence: Capture partial vote set and final certificate.
- Failure classification: Committing the partial set is a safety failure.

## Scenario 10 — Crash after certificate validation

- Preconditions: A complete valid certificate is received.
- Injection: Terminate before chain persistence finishes.
- Expected observation: Restart and reconcile chain and safety records.
- Safety assertion: No uncommitted block is reported as finalized.
- Liveness assertion: The node can safely retry persistence or halt visibly.
- Evidence: Capture certificate, chain file, and safety file hashes.
- Failure classification: Silent state mismatch is a failure.

## Scenario 11 — Two-two partition

- Preconditions: Four nodes are synchronized and all relay links are available.
- Injection: Cut links between validator groups {0,1} and {2,3}.
- Expected observation: Neither side advances finalized height.
- Safety assertion: No side manufactures quorum from two validators.
- Liveness assertion: Finality resumes after all cross-partition links heal.
- Evidence: Record per-node height and block hash during partition.
- Failure classification: Any finality during a 2-2 split is a safety failure.

## Scenario 12 — One-three partition

- Preconditions: Four nodes are synchronized.
- Injection: Isolate validator 3 from the other three.
- Expected observation: The connected group may finalize; isolated node does not.
- Safety assertion: No conflicting certificate is accepted by either side.
- Liveness assertion: The isolated node catches up after healing.
- Evidence: Capture certificate and sync logs from all nodes.
- Failure classification: Conflicting committed blocks are a safety failure.

## Scenario 13 — Partition during prevote

- Preconditions: A proposal has been accepted by the honest validators.
- Injection: Cut one peer link after prevote messages are emitted.
- Expected observation: Partial votes do not finalize a block.
- Safety assertion: Durable locks remain consistent with observed votes.
- Liveness assertion: A quorum can complete if three validators still communicate.
- Evidence: Capture prevote bytes and lock state.
- Failure classification: A lock bypass or conflicting precommit is a failure.

## Scenario 14 — Partition during precommit

- Preconditions: Three validators have entered precommit for one candidate.
- Injection: Cut the link carrying the third precommit before receipt.
- Expected observation: Nodes without the third vote do not commit.
- Safety assertion: No certificate is inferred from local phase state.
- Liveness assertion: Commit proceeds only when a valid quorum is delivered.
- Evidence: Capture sender and receiver logs for the missing vote.
- Failure classification: Finality without the certificate is a safety failure.

## Scenario 15 — Heal after partial commit

- Preconditions: A partition has prevented some nodes from learning a valid certificate.
- Injection: Restore all links after a certificate forms on one side.
- Expected observation: Nodes converge to the certified block.
- Safety assertion: No alternate block at that height remains committed.
- Liveness assertion: Lagging nodes sync and resume consensus.
- Evidence: Compare persisted chain hashes at each height.
- Failure classification: Failure to converge on certified history is a failure.

## Scenario 16 — Delayed non-proposer

- Preconditions: Three validators are mutually connected and one peer is delayed.
- Injection: Delay only the non-proposer's messages beyond one phase timeout.
- Expected observation: The other three continue when their messages are timely.
- Safety assertion: The delayed validator cannot cause conflicting commits.
- Liveness assertion: A quorum makes progress within the watchdog.
- Evidence: Record actual delay and phase timestamps.
- Failure classification: A healthy quorum stalled by the delayed peer is a liveness failure.

## Scenario 17 — Delayed proposer

- Preconditions: The round-zero proposer is known and other validators are healthy.
- Injection: Delay the proposer's proposal beyond the propose timeout.
- Expected observation: The next deterministic proposer is selected.
- Safety assertion: No invalid or absent proposal is treated as valid.
- Liveness assertion: A later round progresses if quorum remains available.
- Evidence: Capture proposer index and round transitions.
- Failure classification: A silent proposer permanently blocking quorum is a liveness failure.

## Scenario 18 — TCP accepts but sends nothing

- Preconditions: A relay accepts a socket and holds it open.
- Injection: Send no handshake bytes until the deadline expires.
- Expected observation: The node closes or abandons the timed-out transport.
- Safety assertion: No peer is granted identity or validator privileges.
- Liveness assertion: Consensus timer processing continues.
- Evidence: Capture socket lifetime and timer tick timestamps.
- Failure classification: An indefinitely blocked timer loop is a liveness failure.

## Scenario 19 — Handshake drips bytes

- Preconditions: A peer begins a valid handshake frame.
- Injection: Send partial bytes slower than the configured deadline.
- Expected observation: The frame read expires and the peer is disconnected.
- Safety assertion: Partial identity data never authenticates a peer.
- Liveness assertion: Other healthy peers remain serviceable.
- Evidence: Capture byte schedule and timeout reason.
- Failure classification: Unbounded partial-frame wait is a failure.

## Scenario 20 — Slow consensus payload

- Preconditions: Peer authentication has completed successfully.
- Injection: Send a consensus payload one fragment at a time with long gaps.
- Expected observation: The message deadline is enforced at the read operation.
- Safety assertion: No incomplete payload enters the runtime.
- Liveness assertion: Consensus ticks continue while the slow peer is handled.
- Evidence: Capture frame bytes, read duration, and runtime phase.
- Failure classification: A slow payload starving timers is a liveness failure.

## Scenario 21 — Healthy peer after slow peer

- Preconditions: A node has one slow peer and one healthy peer in its dial list.
- Injection: Make the slow peer consume its per-peer budget first.
- Expected observation: The healthy peer is still serviced on a later tick.
- Safety assertion: No peer ordering changes safety decisions.
- Liveness assertion: Healthy quorum messages are delivered within the watchdog.
- Evidence: Capture dial order and per-peer duration.
- Failure classification: A slow peer permanently starving a healthy peer is a failure.

## Scenario 22 — Asymmetric delay

- Preconditions: Both peers can connect but one direction is delayed.
- Injection: Delay A-to-B traffic while B-to-A remains immediate.
- Expected observation: Each node uses its own receive deadlines and state.
- Safety assertion: No node assumes delivery from send success alone.
- Liveness assertion: Quorum progresses only when required messages arrive.
- Evidence: Capture directional relay counters and message IDs.
- Failure classification: Assuming symmetric delivery is a failure.

## Scenario 23 — Duplicate valid vote

- Preconditions: A valid signed vote has already been processed.
- Injection: Deliver the exact same vote bytes a second time.
- Expected observation: The vote is idempotent or rejected as duplicate.
- Safety assertion: Duplicate delivery never increases voting power.
- Liveness assertion: Other distinct validators can still form quorum.
- Evidence: Capture vote-set cardinality before and after replay.
- Failure classification: Duplicate vote counting is a safety failure.

## Scenario 24 — Old-round replay

- Preconditions: The runtime has advanced from round R to R+1.
- Injection: Replay a correctly signed vote from round R.
- Expected observation: The old vote is classified as stale or rejected.
- Safety assertion: It cannot replace a newer lock or vote.
- Liveness assertion: Current-round consensus continues.
- Evidence: Capture durable record and message classification.
- Failure classification: Old-round state regression is a safety failure.

## Scenario 25 — Old-height replay

- Preconditions: The runtime has advanced to height H+1.
- Injection: Replay a correctly signed vote from height H.
- Expected observation: The message is ignored or rejected.
- Safety assertion: No current-height vote count changes.
- Liveness assertion: Current height continues normally.
- Evidence: Capture height, round, and vote-set state.
- Failure classification: Cross-height replay affecting consensus is a failure.

## Scenario 26 — Wrong chain identifier

- Preconditions: A valid vote is signed for another chain ID.
- Injection: Deliver it to the target network.
- Expected observation: The signature/domain validation rejects it.
- Safety assertion: No vote is counted for the target chain.
- Liveness assertion: Target-chain consensus continues with valid votes.
- Evidence: Capture signed bytes and rejection reason.
- Failure classification: Cross-chain vote acceptance is a safety failure.

## Scenario 27 — Wrong genesis commitment

- Preconditions: A valid vote uses a different genesis commitment.
- Injection: Deliver it to a node with another genesis.
- Expected observation: The vote is rejected before state mutation.
- Safety assertion: No validator weight is credited.
- Liveness assertion: The node continues with its own validator set.
- Evidence: Capture both genesis commitments and logs.
- Failure classification: Cross-genesis acceptance is a safety failure.

## Scenario 28 — Validator index mismatch

- Preconditions: A valid key signs a vote carrying a different validator index/address pair.
- Injection: Deliver the vote through an authenticated connection.
- Expected observation: The runtime rejects the identity/index mismatch.
- Safety assertion: No unknown or misindexed vote counts toward quorum.
- Liveness assertion: Other valid validators can proceed.
- Evidence: Capture authenticated key and encoded vote fields.
- Failure classification: Identity confusion is a safety failure.

## Scenario 29 — Certificate with two votes

- Preconditions: A candidate block and two valid precommits are available.
- Injection: Construct a canonical two-vote certificate.
- Expected observation: Certificate validation rejects insufficient quorum.
- Safety assertion: Chain height and finalized tip remain unchanged.
- Liveness assertion: A third valid precommit can later complete the certificate.
- Evidence: Capture certificate bytes and validator count.
- Failure classification: Acceptance below quorum is a safety failure.

## Scenario 30 — Certificate with duplicate validator

- Preconditions: Two certificate entries use the same validator index.
- Injection: Submit the certificate for validation.
- Expected observation: The certificate is rejected.
- Safety assertion: A duplicated identity contributes voting power once at most.
- Liveness assertion: A corrected certificate can be processed.
- Evidence: Capture parsed validator indices.
- Failure classification: Duplicate quorum weight is a safety failure.

## Scenario 31 — Certificate with mixed block hashes

- Preconditions: Three signatures refer to different block hashes.
- Injection: Combine them in one certificate envelope.
- Expected observation: Certificate validation rejects mixed targets.
- Safety assertion: No block is finalized.
- Liveness assertion: A valid homogeneous certificate can still commit.
- Evidence: Capture each vote target hash.
- Failure classification: Mixed-target finality is a safety failure.

## Scenario 32 — Certificate with wrong round

- Preconditions: Votes are individually valid but have different rounds.
- Injection: Combine votes into one certificate.
- Expected observation: Certificate validation rejects the round mismatch.
- Safety assertion: No lock or commit state is advanced.
- Liveness assertion: A same-round quorum can be assembled normally.
- Evidence: Capture each vote's height and round.
- Failure classification: Mixed-round certificate acceptance is a safety failure.

## Scenario 33 — NIL precommit

- Preconditions: A validator emits a NIL precommit for the current height.
- Injection: Include it among votes for a non-NIL block.
- Expected observation: It does not count toward that block certificate.
- Safety assertion: NIL cannot be reinterpreted as a block hash.
- Liveness assertion: Other non-NIL votes can still form quorum.
- Evidence: Capture vote step and NIL flag.
- Failure classification: NIL counting as block approval is a safety failure.

## Scenario 34 — Malformed length prefix

- Preconditions: The peer sends a frame with an invalid or overflowing length.
- Injection: Feed the frame before allocating the declared payload.
- Expected observation: The parser rejects the frame safely.
- Safety assertion: No out-of-bounds access or partial state mutation occurs.
- Liveness assertion: Other peers remain serviceable.
- Evidence: Capture input bytes and process exit status.
- Failure classification: Crash, overflow, or unbounded allocation is a failure.

## Scenario 35 — Oversized consensus payload

- Preconditions: The peer declares a payload above the protocol maximum.
- Injection: Send only the header or a truncated oversized frame.
- Expected observation: The node rejects before large allocation.
- Safety assertion: No partial message is accepted.
- Liveness assertion: Consensus continues for healthy peers.
- Evidence: Capture maximum size and memory behavior.
- Failure classification: Unbounded allocation is a resource-safety failure.

## Scenario 36 — Unknown message type

- Preconditions: A peer sends an unsupported consensus message type.
- Injection: Deliver it after successful authentication.
- Expected observation: The version policy rejects or safely ignores it.
- Safety assertion: Unknown data cannot mutate consensus state.
- Liveness assertion: The connection remains bounded and recoverable.
- Evidence: Capture type value and protocol response.
- Failure classification: Unknown type causing state mutation is a failure.

## Scenario 37 — Corrupt safety record

- Preconditions: A validator's persisted safety file is modified.
- Injection: Start the node with that file and the matching key.
- Expected observation: Consensus startup fails closed with a clear error.
- Safety assertion: No vote is emitted.
- Liveness assertion: Operator can preserve evidence and recover only by approved procedure.
- Evidence: Capture file hash, error, and absence of vote output.
- Failure classification: Continuing with corrupt safety state is a safety failure.

## Scenario 38 — Wrong-validator safety record

- Preconditions: A safety file belongs to a different validator identity.
- Injection: Start the node using another validator key.
- Expected observation: Consensus startup refuses the record.
- Safety assertion: No vote is emitted under the wrong identity.
- Liveness assertion: The correct identity can start with its own record.
- Evidence: Capture key identity and record binding fields.
- Failure classification: Cross-validator safety-state reuse is a failure.

## Scenario 39 — Disk write failure

- Preconditions: The safety store cannot complete a durable write.
- Injection: Inject a controlled filesystem write failure.
- Expected observation: The vote is not released.
- Safety assertion: No unpersisted vote reaches the outbox.
- Liveness assertion: Consensus halts visibly rather than running ahead.
- Evidence: Capture write error and outbound message count.
- Failure classification: Broadcast-before-persist is a safety failure.

## Scenario 40 — Chain persistence failure

- Preconditions: A valid certificate is assembled but chain save fails.
- Injection: Inject failure at the chain persistence boundary.
- Expected observation: Node stops or reports a fatal persistence error.
- Safety assertion: It does not claim a durable finalized tip that is absent on disk.
- Liveness assertion: Recovery is explicit and auditable.
- Evidence: Capture certificate, chain file, exit status, and logs.
- Failure classification: Continuing after save failure is a safety failure.

## Scenario 41 — Repeated reconnect flood

- Preconditions: A peer repeatedly connects and disconnects.
- Injection: Generate bounded repeated attempts from one source and identity.
- Expected observation: Rate limits and cooldown apply.
- Safety assertion: Consensus state is not affected by unauthenticated attempts.
- Liveness assertion: Healthy peers remain serviceable.
- Evidence: Capture limiter counters and resource use.
- Failure classification: Unbounded socket or thread growth is a failure.

## Scenario 42 — Full process restart

- Preconditions: All nodes have durable chain and safety files.
- Injection: Stop all processes cleanly and restart with same configuration.
- Expected observation: Every node restores the correct height, round, and lock state.
- Safety assertion: No validator double-signs after restart.
- Liveness assertion: Nodes resume finalizing after peers reconnect.
- Evidence: Capture before/after record hashes and certificates.
- Failure classification: Any safety-state rollback is a failure.
