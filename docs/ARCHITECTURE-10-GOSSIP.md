# Tazvera Chain — architecture, part 10 of 100: gossip

This is the tenth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not
a plan. Part 1 is the map; part 7 covers finality and the vote/certificate formats; part 8
is the consensus loop; part 9 is the durable safety record; this part is the room called
"gossip".

Gossip is the part that decides which protocol-4 consensus messages a validator will
believe, remember, and pass on. It is deliberately smaller than a networking stack: it
takes an authenticated peer key from the caller, validates one vote or one commit
certificate at a time, deduplicates by consensus slot, rejects equivocation, and guards
relay loops. It does not perform the handshake, own a socket, decide consensus rounds, or
write the safety file. The types are in `include/taz/consensus_gossip.hpp`; the
implementation is `src/consensus_gossip.cpp`; the sender/receiver helpers are in the same
file; the in-process tests are `tests/test_consensus_gossip.cpp`.

The central rule is in the header comment: the cache is a **bounded, per-process
deduplication and relay-loop guard for one protocol-4 validator set**, separate from
protocol-3 peer state. It must be advanced/pruned by the caller only after the durable
consensus store has advanced. The durable `DurableSafetyStore` remains the authority for
what a validator may sign (part 9); the cache mirrors that floor on incoming gossip so a
restarted node cannot accept an old-round vote or a conflicting committed block.

## Files and constants

| File | What it holds |
|---|---|
| `include/taz/consensus_gossip.hpp` | `GossipDisposition`, `ConsensusGossipKind`, `ConsensusGossipMessage`, `ConsensusGossipCache`, the cache limits, `send_consensus_vote()`, `send_consensus_certificate()`, `receive_consensus_gossip()` |
| `src/consensus_gossip.cpp` | the cache constructor and validity check, `authenticated_validator_index()`, `add_peer()`, vote/certificate key and digest helpers, `accept_vote()`, `accept_certificate()`, `should_forward_vote()`, `should_forward_certificate()`, `restore_safety_record()`, the send/receive helpers |
| `include/taz/net.hpp`, `src/net.cpp` | wire message types `kMsgConsensusVote = 10`, `kMsgConsensusCertificate = 11`, the size constants, 64 KiB wire-frame ceiling, `send_message()` / `recv_message()`, single-frame enforcement for consensus envelopes |
| `include/taz/consensus_vote.hpp`, `src/consensus_vote.cpp` | `VoteMessage`, `VoteStep`, `kVoteEncodedSize = 234`, `encode_vote()`, `decode_vote()`, `validate_vote()`; the vote fields and signing rules belong to the earlier consensus part |
| `include/taz/consensus_certificate.hpp`, `src/consensus_certificate.cpp` | `CommitCertificate`, `kCommitCertificateQuorum = 3`, header size 50, encoded range 752..986, `encode_commit_certificate()`, `decode_commit_certificate()`, `validate_commit_certificate()` |
| `include/taz/consensus_validator_set.hpp`, `src/consensus_validator_set.cpp` | `ValidatorSetManifest`, `kProtocol4ValidatorCount = 4`, `validate_validator_set()`; the manifest has exactly four distinct equal-power entries |
| `include/taz/consensus_safety.hpp`, `src/consensus_safety.cpp` | `ConsensusSafetyRecord`, `DurableSafetyStore`; the record fields read by `restore_safety_record()` belong to part 9 |
| `include/taz/consensus_runtime.hpp`, `src/consensus_runtime.cpp` | where the cache is owned, restored, advanced, and used on inbound votes/certificates; `outbox()` builds the votes and certificates the node sends |
| `tools/taznode/main.cpp` | `consensus_exchange`: a validator peer exchanges consensus messages using `outbox()` / `on_message()` and the generic `send_message()` / `recv_message()` |
| `tests/test_consensus_gossip.cpp` | eleven cases `g01`..`g11`; CMake expects the line `consensus gossip tests: all passed (11 cases)` |
| `tests/test_consensus_runtime.cpp` | runtime-level refusal checks adjacent to this part: outsider sender, wrong-sized garbage, non-block proposal, unknown type and a correctly signed vote for another chain |

Limits and wire constants:

| Name | Value | Where used |
|---|---|---|
| `kMaxRememberedConsensusVotes` | `4096` | maximum entries in `votes_`; a new vote at the limit is rejected |
| `kMaxRememberedCommitCertificates` | `1024` | maximum entries in `certificates_`; a new certificate at the limit is rejected |
| `kMaxGossipPeersPerMessage` | `64` | maximum peer public keys stored in one `SeenEntry::peers` set |
| `kMaxIgnoredConsensusMessagesPerRead` | `32` | duplicates plus unrelated/unknown messages skipped by one `receive_consensus_gossip()` call |
| `kMaxVoteChainIdBytes` | `50` | from `consensus_vote.hpp`; the cache constructor requires `chain_id.size() <= 50` |
| `kVoteEncodedSize` / `kMaxConsensusVoteMessageBytes` | `234` | one canonical vote is exactly 234 bytes |
| `kMinConsensusCertificateMessageBytes` | `752` | 50-byte certificate header plus 3 votes |
| `kMaxConsensusCertificateMessageBytes` | `986` | 50-byte certificate header plus 4 votes |
| `kMaxConsensusVotesPerMessage` / `kMaxConsensusCertificatesPerMessage` | `1` / `1` | declared in `net.hpp`; the send and receive functions enforce one item per message directly |
| `kMaxWireMessageBytes` | `64 * 1024` | complete wire frame including the 4-byte length and 1-byte type |
| `kMaxPayloadBytes` | `8 * 1024 * 1024` | general reassembled logical-payload cap; far above a consensus envelope |
| `kMsgConsensusVote` | `10` | protocol-4 only: exactly one canonical vote |
| `kMsgConsensusCertificate` | `11` | protocol-4 only: one three-or-four-vote certificate |

`kMsgConsensusProposal = 12`, `kMsgConsensusEnd = 13`, and
`kMaxConsensusProposalBytes = 1 MiB` exist in `net.hpp` and are handled by the runtime and
node, not by `consensus_gossip.cpp`. The proposal is a block in export JSON; it has no
gossip cache entry and no dedup slot here. The end marker is an empty message that closes
one side's consensus batch on a node connection.

## What the gossip layer owns

The layer owns four things:

1. A `ConsensusGossipCache` for one chain ID, one genesis commitment and one fixed
   protocol-4 validator set. It remembers accepted votes, accepted certificates, and the
   block hash certified at each height it has seen.
2. A deduplication decision at the consensus slot level: a vote is identified by
   `(height, round, step, validator_index)` and a certificate by
   `(height, round, block_hash)`.
3. A relay-loop guard: the authenticated source peer is recorded on accept, and
   `should_forward_*` returns true at most once for each target validator.
4. Wire helpers that encode, send and receive one vote or one certificate per message,
   including a bounded skip of duplicates and unknown message types on a dedicated
   consensus stream.

It does **not** own: the handshake that proves the authenticated peer key; the Ed25519
signature or certificate threshold rules themselves (those are in `consensus_vote.cpp`
and `consensus_certificate.cpp`); the durable safety record; the consensus state machine;
the block proposal; the node's sync or peer loop; or the decision to advance a height or
round. The caller supplies `authenticated_peer`, which the header says must come from
`exchange_authenticated_hello` on the same connection. The cache checks that this peer key
is in the validator set, but it does not verify how the caller obtained it.

The cache is in memory only. It has no save/load file and no constructor that reads the
safety file. On restart the caller must call `restore_safety_record()` with the loaded
durable record before reading gossip. With a fresh cache and no restore, all maps start
empty and the minimum position is height 0, round 0, not committed.

## Cache state and construction

`ConsensusGossipCache` stores:

- `chain_id_`, `genesis_commitment_`, `validator_set_`: immutable copies of the
  constructor arguments;
- `valid_`: whether the constructor accepted the configuration;
- `minimum_height_` (`0` initially), `minimum_round_` (`0` initially),
  `minimum_height_committed_` (`false` initially): the floor copied from the last
  restored durable record;
- `mutable std::mutex mutex_`: guards the three maps;
- `votes_`: `std::map<VoteKey, SeenEntry>` where
  `VoteKey = std::tuple<uint64_t, uint32_t, uint8_t, uint32_t>` is
  `(height, round, step, validator_index)`;
- `certificates_`: `std::map<CertificateKey, SeenEntry>` where
  `CertificateKey = std::tuple<uint64_t, uint32_t, Hash32>` is
  `(height, round, block_hash)`;
- `certified_blocks_`: `std::map<uint64_t, Hash32>`, height to the one certified block
  hash observed at that height.

Each `SeenEntry` holds `digest` (a `Hash32`) and `peers` (`std::set<PubKey>`), the set of
authenticated validator public keys that have supplied this message. Storing public keys
rather than caller-supplied labels means the loop guard uses the same identity that the
handshake proved.

The constructor sets:

```cpp
valid_ = !chain_id_.empty() && chain_id_.size() <= kMaxVoteChainIdBytes &&
         validate_validator_set(validator_set_);
```

It performs no I/O and reports no error string. An invalid cache is not rejected at
construction time; instead every cache operation that checks `valid_` later returns false
with a message. `authenticated_validator_index()` returns false immediately when
`!valid_`. The constructor checks the chain ID length against the vote chain-ID limit (50),
not `CHAIN_ID` specifically; a different non-empty ID of at most 50 bytes is structurally
valid, and the cache compares it to the chain ID inside each vote or certificate.

`validate_validator_set()` requires exactly four entries, non-zero addresses and public
keys, each address equal to `address_from_pubkey(public_key)`, voting power exactly 1,
and no duplicate address or public key. The manifest is kept by value; later mutation of
the caller's manifest does not change the cache.

Thread safety: `valid_` and the configuration fields never change after construction.
`accept_vote()`, `accept_certificate()`, `should_forward_*()`, and the map update in
`restore_safety_record()` use `std::lock_guard` on `mutex_`. Encoding and signature
validation happen before the lock in the accept functions; the map lookup and mutation
happen under the lock. The cache is one object per `ConsensusRuntime::Impl`; there is no
global cache.

## Message identity: slot, digest, and peer set

### Vote identity

`vote_key_and_digest()` encodes the vote with `encode_vote()` and requires the encoded
size to be exactly 234 bytes. It then sets:

```text
VoteKey = (vote.height, vote.round, uint8_t(vote.step), vote.validator_index)
digest  = sha256(encoded 234-byte canonical vote)
```

The error if the encoder produces another size is
`"vote message is not exactly 234 bytes"`. `encode_vote()` itself enforces the fixed
canonical profile, including the step byte, nil/non-nil block hash rule, timestamps,
validator address/index binding, and signature shape.

A vote's slot is its **signer's** slot, not the relaying sender's. The vote carries
`validator_index`, `validator_address`, and its own signature; `validate_vote()` checks
all of them against the cache's validator set and chain/genesis. This is what lets
validator B relay validator A's vote to C (case `g10`) while A's vote still occupies A's
slot. Two different canonical votes in one slot are a conflict (equivocation), even if the
same validator authored both and even if they arrive through different relay peers.

### Certificate identity

`certificate_key_and_digest()` encodes the certificate with
`encode_commit_certificate()`, requires the encoded size to be in `752..986`, and sets:

```text
CertificateKey = (certificate.height, certificate.round, certificate.block_hash)
digest         = sha256(encoded certificate)
```

The size error is `"certificate message size is outside 752..986 bytes"`. The size range
follows from the 50-byte header and the canonical 234-byte votes: three votes make 752
bytes and four make 986 bytes. `encode_commit_certificate()` also requires height in
`1..INT64_MAX`, round at most `INT32_MAX`, a non-zero block hash, three or four votes with
distinct ascending validator indices, all `PRECOMMIT`, all non-nil, all at the
certificate's height and round, all targeting the certificate's block hash, and each vote
canonically encodable. `validate_commit_certificate()` additionally calls
`validate_validator_set()` and verifies every containing vote with `validate_vote()`
against the chain ID, genesis commitment and sorted validator keys.

The vote's `digest` is compared on a duplicate lookup; a different digest in the same vote
slot is rejected as a conflict. The certificate's `digest` is stored in its `SeenEntry`
but `accept_certificate()` does **not** compare it on a duplicate lookup: the certificate
identity is its `(height, round, block_hash)` key, and a same-key certificate is classified
`Duplicate` after the peer reference is recorded. The height-wide safety check is separate:
`certified_blocks_` maps each observed height to one block hash, and a valid certificate
for a different hash at the same height is rejected as a safety violation.

### Dispositions

`GossipDisposition` has three values:

- `New`: the item was validated, was not already in the cache, was inserted, and (for the
  wire reader) should be delivered to the caller.
- `Duplicate`: an entry with the same key was already present; the new peer reference was
  recorded (if allowed) and the item is not new.
- `Rejected`: the item was refused, including any malformed, stale, conflicting, full or
  unauthenticated case. Every accept function sets `disposition = Rejected` before it
  begins, so a failure leaves `Rejected` even if the caller passed a previous value.

`ConsensusGossipKind` is `Vote` or `Certificate`. `ConsensusGossipMessage` carries the kind
plus a `VoteMessage vote` and a `CommitCertificate certificate`; the unused field is
default-initialized. `receive_consensus_gossip()` resets the whole `out` value and fills
the matching field before returning `true`.

## `accept_vote()` step by step

Signature:

```cpp
bool accept_vote(const VoteMessage& vote,
                 const PubKey& authenticated_peer,
                 GossipDisposition& disposition,
                 std::string* why = nullptr);
```

The function works in this order:

1. Set `disposition = GossipDisposition::Rejected`.
2. If `!valid_`, fail with `"consensus gossip cache is invalid"`.
3. Find `authenticated_peer` in `validator_set_.validators`. If it is absent, fail with
   `"authenticated peer is not in the protocol-4 validator set"`. The index found is
   intentionally ignored: it identifies the sender for authorization, not the vote slot.
4. Build the public-key list from the validator set, in manifest order, and call
   `validate_vote(vote, chain_id_, genesis_commitment_, keys, why)`. That checks structural
   rules, expected chain ID and genesis, validator membership, address binding, and the
   Ed25519 signature. A vote whose own signature or contents fail is refused even if it
   arrived from a valid validator.
5. Compute `vote_key_and_digest()`; encoding or size failure is refused.
6. Lock `mutex_`.
7. Apply the durable floor and staleness check:

   ```text
   vote.height < minimum_height_
   OR (vote.height == minimum_height_ AND
       (minimum_height_committed_ OR vote.round < minimum_round_))
   ```

   If true, fail with `"vote is stale or its height is already committed"`. This rejects
   heights below the floor, every vote at a committed floor height, and votes below the
   floor round at the floor height. A vote at the floor height in the floor round or later
   is eligible.
8. Look up `votes_.find(key)`:
   - If present and `found->second.digest != digest`, fail with
     `"conflicting vote for the same height, round, step, and validator"`.
   - If present and the digest matches, call `add_peer(found->second,
     authenticated_peer)`. If that fails, fail with
     `"vote relay peer-reference limit reached"`. Otherwise set `disposition = Duplicate`
     and return `true`.
9. For a new slot, if `votes_.size() >= kMaxRememberedConsensusVotes` (4096), fail with
   `"vote deduplication cache is full; advance after durable finality"`.
10. Build a new `SeenEntry` with `digest`, call `add_peer(entry, authenticated_peer)`, and
    fail with `"vote relay peer-reference limit reached"` if that fails. Insert the entry
    at `key`, set `disposition = New`, and return `true`.

`add_peer()` returns `true` if the peer is already in the entry's set (no change). If it is
not present and the set already has `kMaxGossipPeersPerMessage` (64) entries, it returns
`false`; otherwise it inserts the public key and returns `true`. Thus the source/relay
set for one message is bounded at 64 public keys. With the fixed four-validator protocol-4
set, at most four distinct validator keys can pass the membership check, so the 64 cap is
not expected to bind in normal operation; the limit code exists and is exercised only by
direct construction of cache state (the limit path itself is not exercised by the gossip
tests read for this part).

The source peer is always added on a new accept. That is why a message is never forwarded
back to the peer that supplied it, and why a duplicate from that same peer does not add a
second reference. A duplicate from a new validator adds that validator to the same
entry's peer set (subject to the 64 cap) and returns `Duplicate`; it is not delivered as a
new message by the wire reader.

## `accept_certificate()` step by step

Signature:

```cpp
bool accept_certificate(const CommitCertificate& certificate,
                        const PubKey& authenticated_peer,
                        GossipDisposition& disposition,
                        std::string* why = nullptr);
```

The order is:

1. Set `disposition = Rejected`.
2. If `!valid_`, fail with `"consensus gossip cache is invalid"`.
3. Require `authenticated_peer` to be in the validator set, else fail with
   `"authenticated peer is not in the protocol-4 validator set"`.
4. Call `validate_commit_certificate(certificate, chain_id_, genesis_commitment_,
   validator_set_, why)`. This revalidates the certificate shape and every contained
   precommit vote against this cache's chain, genesis and validator set.
5. Compute `certificate_key_and_digest()`; shape/size failure is refused.
6. Lock `mutex_`.
7. If `certificate.height < minimum_height_`, fail with
   `"stale certificate is below the durable committed-height floor"`. Notice this test is
   strictly **below** the floor, not equal: at the floor height itself, a certificate is
   still allowed if its block hash agrees with what is known. It does not reject a
   certificate solely because the floor height is marked committed, and it does not reject
   an earlier round at the floor height; this is what lets a node accept the committing
   certificate for its recorded height after restart or after moving to a later round.
8. Look up `certified_blocks_.find(certificate.height)`. If a hash is known for that height
   and it differs from `certificate.block_hash`, fail with
   `"conflicting valid certificates for the same height: safety violation"`. This catches
   a certificate with a different `(height, round, block_hash)` key that would otherwise
   look new.
9. Look up `certificates_.find(key)`:
   - If present, call `add_peer(found->second, authenticated_peer)`. If that fails, fail
     with `"certificate relay peer-reference limit reached"`. Otherwise set
     `disposition = Duplicate` and return `true`.
10. For a new key, if `certificates_.size() >= kMaxRememberedCommitCertificates` (1024),
    fail with `"certificate deduplication cache is full; advance after durable finality"`.
11. Build the `SeenEntry`, call `add_peer(entry, authenticated_peer)`, fail with
    `"certificate relay peer-reference limit reached"` if that fails, insert into
    `certificates_`, insert `certified_blocks_[certificate.height] =
    certificate.block_hash`, set `disposition = New`, and return `true`.

Two separate safety checks therefore protect heights. `certified_blocks_` remembers one
block hash per height even across certificate cache entries and restore pruning. It is
updated only on a **new** certificate entry or by `restore_safety_record()` when a
committed marker is restored; a duplicate certificate with the same key does not change
it. A certificate for the same height and same block hash but a different round has a
different key and is accepted as `New` if the certificate itself validates and the cache
has room; this permits a later or earlier round certificate for the same already-seen
block. A certificate for the same height and a different block hash is refused at the
height check regardless of round.

## `restore_safety_record()`: seeding the floor from durable safety

Signature:

```cpp
bool restore_safety_record(const ConsensusSafetyRecord& record,
                           std::string* why = nullptr);
```

The cache never reads the safety file itself. The caller loads the durable record (part 9)
and passes it here. The function checks the record's binding and shape before acquiring
the lock, then checks order and map consistency under the lock.

Pre-lock validation, all reported as
`"durable safety record does not match this gossip cache or has an invalid position"`:

- `!valid_`;
- `record.chain_id != chain_id_`;
- `record.genesis_commitment != genesis_commitment_`;
- `record.height == 0`;
- `record.height > INT64_MAX` (`std::numeric_limits<int64_t>::max()`);
- `record.round > INT32_MAX` (`std::numeric_limits<int32_t>::max()`);
- `record.sequence == 0`.

Committed-marker consistency, reported as
`"durable committed-block marker is inconsistent"`:

- If `record.height_committed` is true: `record.commit_round > record.round` or
  `record.committed_block` is all zero bytes is invalid.
- If `record.height_committed` is false: `record.commit_round != 0` or
  `record.committed_block` is not all zero bytes is invalid.

Under the mutex, the ordering check is:

```text
record.height < minimum_height_
OR (record.height == minimum_height_ AND record.round < minimum_round_)
```

If true, fail with `"durable safety record would move the gossip cache backward"`. This
is the monotonicity rule: restore may hold the floor at the same position, advance its
height, or advance its round at the same height, but may not move it backward.

The existing `certified_blocks_` entries impose two more checks:

- If `record.height_committed` and `certified_blocks_` already has a hash for
  `record.height` that differs from `record.committed_block`, fail with
  `"durable safety record conflicts with a previously observed certificate"`.
- If `!record.height_committed` and `certified_blocks_` already has an entry for
  `record.height`, fail with
  `"durable safety record lost an already observed commit marker"`.

Only after all checks pass does the function mutate state:

1. Set `minimum_height_ = record.height`, `minimum_round_ = record.round`,
   `minimum_height_committed_ = record.height_committed`.
2. Erase from `votes_` every entry whose height is below the new floor, and every entry at
   the new floor height when either the new floor is marked committed or the entry's round
   is below the new floor round. This mirrors the staleness predicate in `accept_vote()`.
3. Erase from `certificates_` every entry whose height is below the new floor height.
   Same-height certificates are retained.
4. Erase from `certified_blocks_` every height below the new floor height. Same-height
   entries are retained.
5. If `record.height_committed` is true, set `certified_blocks_[record.height] =
   record.committed_block` (this may be a new height or the same block just checked).

The cache does not store `record.sequence`, `record.commit_round`, locked blocks, or the
vote/precommit copies in the safety record. It stores only the floor height, floor round,
committed-height flag, and the committed block hash for that recorded height. A restored
committed marker at height `H` causes `accept_vote()` to reject every vote at height `H`
(and all lower heights), while `accept_certificate()` still accepts a valid certificate at
height `H` for the same committed block and rejects one for another block. That is the
restart/rejoin rule tested by `g09`: a restarted cache remembers the committed block hash
even though its vote/certificate maps were freshly created.

`restore_safety_record()` may be called repeatedly as the durable record advances. It
never clears entries above the new floor; those remain until their own height is pruned or
the cache is replaced. It also has no erase-all operation; the intended order is restore
immediately after loading the durable record and before reading gossip, and again only
after the store advances.

## Forwarding and relay-loop guard

Signatures:

```cpp
bool should_forward_vote(const VoteMessage& vote, const PubKey& target_peer);
bool should_forward_certificate(const CommitCertificate& certificate,
                                const PubKey& target_peer);
```

Both methods are **state-changing queries**, not just predicates: returning `true` records
the target peer in the entry, so the same `(message, target)` cannot return `true` again.

For a vote:

1. `target_peer` must be in the validator set; otherwise `false`.
2. Encode the vote and compute its key/digest with `vote_key_and_digest()`; failure is
   `false`.
3. Under `mutex_`, find `votes_.find(key)`. It must exist and its stored digest must equal
   the computed digest; otherwise `false`.
4. If the entry's peer set already contains `target_peer`, return `false`.
5. Otherwise call `add_peer(entry, target_peer)` and return its result. It returns `true`
   and inserts the target unless the per-message peer limit is already reached, in which
   case it returns `false` without inserting.

For a certificate, the same steps use `certificate_key_and_digest()`, `certificates_`, and
the certificate key. The certificate version does not compare the encoded digest against
the stored digest, consistent with duplicate identity being the key; it only requires the
key to exist. It does not check `certified_blocks_`, because the entry was validated when
it was accepted.

Consequences:

- The source peer was inserted by `accept_vote()` / `accept_certificate()`, so
  `should_forward_*` returns `false` for the source: a message is never echoed to sender.
- A target that already received (or was recorded as receiving) the message returns
  `false` forever in this cache lifetime: each message is forwarded at most once to each
  target.
- The guard uses authenticated validator public keys and refuses non-validator targets.
  It does not allow forwarding to an arbitrary peer or to a caller label.
- If the caller decides to send after `true` and the send fails, the target is already
  marked seen; there is no rollback method. The cache cannot tell whether bytes reached the
  peer, only that the target was reserved once.
- Because the cache is fresh after a restart, the peer-reference sets reset too; a
  restarted node may send a message again to peers that already saw it before the restart.
  This is intentional match for the design note that peer gossip is retransmitted after
  reconnect; the receiving peers' own duplicate caches still suppress duplicate delivery.
- `should_forward_*` does not call `validate_vote()` or
  `validate_commit_certificate()`; it relies on the message already having been accepted
  into the cache (and on encoding succeeding now). For a vote it also requires the exact
  stored digest; for a certificate it only requires the key.

## Sending consensus votes and certificates

`send_consensus_vote()`:

1. Encode with `encode_vote(vote, encoded, why)`. Failure returns false with the encoder's
   error.
2. Require `encoded.size() == kMaxConsensusVoteMessageBytes` (234); otherwise fail with
   `"one vote per message: encoded vote must be exactly 234 bytes"`.
3. Copy the bytes into a `std::string` payload and call
   `send_message(transport, kMsgConsensusVote, payload, why, deadline)`.

`send_consensus_certificate()`:

1. Encode with `encode_commit_certificate(certificate, encoded, why)`.
2. Require `752 <= encoded.size() <= 986`; otherwise fail with
   `"one certificate per message: encoded size must be 752..986 bytes"`.
3. Copy the bytes and call `send_message(transport, kMsgConsensusCertificate, payload, why,
   deadline)`.

The send helpers perform no check that the sender is in the local validator set, no check
that a vote belongs to this cache's chain/genesis, and no dedup lookup before sending. They
are pure encoders plus transport calls. `Deadline` defaults to `no_deadline()`.

Wire framing, applied by `net.cpp` to every message, is:

```text
u32 big-endian payload length | u8 message type | payload bytes
```

`kMaxWireMessageBytes` caps the complete frame at `64 * 1024` bytes, so a logical payload
at the wire ceiling is at most 65,531 bytes. A 234-byte vote and a 752..986-byte
certificate are far below that and always travel as one legacy frame.

`send_message()` enforces `valid_consensus_payload_size()` before sending: type 10 requires
exactly 234 bytes; type 11 requires 752..986 bytes. If a caller passes another size for
these types, it returns false with `"consensus message size is outside its fixed limit"`.
It also has special chunking machinery for large general payloads, but consensus
envelopes are never large enough to trigger it. On the receive side, `read_frame()` in
`recv_message()` performs the same size check before allocating the payload and shuts down
the transport on a violation. `recv_message()` also explicitly rejects a chunked wrapper
whose original type is `kMsgConsensusVote` or `kMsgConsensusCertificate` before and after
reassembly, with `"consensus messages must not be chunked"`, so consensus envelopes cannot
bypass the fixed limits through chunking. Those transport checks are the outer boundary;
`receive_consensus_gossip()` repeats the size checks for callers that reach it through a
transport implementation.

## Receiving: `receive_consensus_gossip()`

Signature:

```cpp
bool receive_consensus_gossip(Transport& transport,
                              const PubKey& authenticated_peer,
                              ConsensusGossipCache& cache,
                              ConsensusGossipMessage& out,
                              GossipDisposition& disposition,
                              std::string* why = nullptr,
                              Deadline deadline = no_deadline());
```

The function is intended for a dedicated protocol-4 consensus-gossip stream. The header
says the authenticated peer key must come from `exchange_authenticated_hello` on that same
connection, and that non-gossip and unknown message types are silently skipped while the
legacy `recv_message()` and all protocol-3 call sites remain unchanged.

It begins by clearing `*why` (if non-null), setting `disposition = Rejected`, and setting a
local `ignored_messages = 0`. It then loops:

1. Call `recv_message(transport, type, payload, why, deadline)`. Failure returns false with
   the transport error. The same deadline is passed on each iteration; it is not an
   infinite per-call reset.
2. If `type == kMsgConsensusVote`:
   - Require `payload.size() == 234`; otherwise fail with
     `"vote message must be exactly 234 bytes"`.
   - Copy the payload into bytes and `decode_vote(bytes, vote, why)`. A decode failure
     returns false with the decoder error.
   - Call `cache.accept_vote(vote, authenticated_peer, disposition, why)`. A false return
     exits with that validation/cache error and `Rejected`.
   - If `disposition == Duplicate`, increment `ignored_messages`; if it is now greater
     than `kMaxIgnoredConsensusMessagesPerRead` (32), fail with
     `"too many duplicate messages on the consensus gossip stream"`. Otherwise `continue`
     to read the next frame. The duplicate is not placed in `out`.
   - Otherwise (`New`) reset `out = ConsensusGossipMessage{}`, set
     `out.kind = ConsensusGossipKind::Vote`, move the vote into `out.vote`, and return
     `true`. `disposition` remains `New`.
3. If `type == kMsgConsensusCertificate`:
   - Require payload size in `752..986`; otherwise fail with
     `"certificate message must be 752..986 bytes"`.
   - Decode with `decode_commit_certificate()`.
   - Call `cache.accept_certificate(certificate, authenticated_peer, disposition, why)`;
     false exits as `Rejected`.
   - If `Duplicate`, increment the same `ignored_messages` counter, fail with
     `"too many duplicate messages on the consensus gossip stream"` when it exceeds 32,
     otherwise continue.
   - Otherwise reset `out`, set `out.kind = ConsensusGossipKind::Certificate`, move the
     certificate into `out.certificate`, and return `true`.
4. Any other message type is ignored, including unrelated legacy frame types and unknown
   future types. It increments the same `ignored_messages` counter; when the count
   exceeds 32, fail with
   `"too many unrelated or unknown messages on the consensus gossip stream"`. Otherwise
   loop to read again.

The counter is one shared budget for the single call: duplicates and unknown/unrelated
messages both consume it. Up to 32 such frames can be skipped without returning a message;
the 33rd skipped frame fails the read. The counter is local, so the next call starts again
at zero. A returned `New` vote or certificate ends the call immediately; the remaining
bytes on the stream wait for the next call. A malformed envelope, a size violation, a
signature or chain error, a conflicting slot, a stale message or a full cache fails the
call and leaves `disposition == Rejected`; already-accepted entries are not rolled back.

`receive_consensus_gossip()` does not itself require `out` to be empty and does not check a
message against a safety record; it delegates floor checks and conflict checks to
`cache.accept_*`. It also does not require `authenticated_peer` to exist before the first
frame is read: an invalid/unknown sender is detected when a vote or certificate reaches
`accept_*`; if the sender sends only unknown or duplicate-skipped traffic, those frames are
skipped under the ignored-message budget before any sender check is attempted.

## How the runtime and node use the cache

This section records the call sites in `src/consensus_runtime.cpp` and
`tools/taznode/main.cpp`. It is important for readers to separate the lower-level gossip
helpers from what the current node actually calls.

### Runtime creation and restore

`ConsensusRuntime::Impl::init()` checks that the chain is protocol-4, copies its validator
set, sets `chain_id` from `CHAIN_ID`, records the genesis commitment and the local
validator's address and index, validates the local key against the set, and creates:

```cpp
store = std::make_unique<DurableSafetyStore>(...);
cache = std::make_unique<ConsensusGossipCache>(chain_id, genesis, set);
```

It then loads the durable store and, if the record height is 0, advances the record to
`chain.height() + 1` at round 0. The cache itself is untouched by `init()` until a machine
is rebuilt.

`Impl::rebuild_machine()` creates a `ConsensusStateMachine`, restores it from
`store->record()`, and then calls `cache->restore_safety_record(store->record(),
&cache_why)`. If the machine restore fails or the cache restore fails, it logs the error,
sets `stopped = true` and `aligned = false`, and returns. On success it sets
`aligned = true` and replays the record's own prevote and precommit through
`remember_vote()` if present, so local released votes are also in the gossip cache.

`remember_vote()` inserts a local vote into the runtime's `votes` map (bounded at
`kMaxVotesPerHeight = 512` unless replacing an existing key) and calls
`cache->accept_vote(vote, cfg.public_key, disposition, &ignored)`, discarding the boolean
and disposition. The local vote was produced by `cast_vote()` after `persist_vote()`
succeeded, and the public key is the local validator key; the call seeds the cache with
the validator's own vote and source reference.

### Round advance and pruning

When the state machine's round is ahead of the durable record, `step()` calls
`store->advance_to(st.height, st.round, &why)` and, on success, calls
`cache->restore_safety_record(store->record(), &cache_why)` to advance the cache floor and
prune votes from older rounds at that height. The return value of the cache restore in
that branch is discarded (`(void)`) and only the store failure is treated as stopping; the
source does not branch on `cache_why` there (this path is recorded from source; whether a
cache restore could fail after a successful store advance is not separately tested in the
gossip tests read for this part).

Height advance and commit reconciliation call `rebuild_machine()`, which restores the
cache from the new durable record. `apply_commit()` itself does not call the cache: it
marks the durable safety record committed, applies/finalizes the block in the chain, and
persists the chain. The next reconcile step moves the record to the next height and
rebuilds the machine/cache, so the cache's committed-height transition is driven by the
reconcile path rather than inside `apply_commit()`.

### Inbound vote path

`ConsensusRuntime::on_message()` first refuses if the runtime is not started, has stopped
after a safety persistence failure, or the peer key is not in the chain's validator set
(`"the peer is not one of the chain's validators"`). It dispatches vote, certificate and
proposal types; unknown types fail with `"not a consensus message type"`. After a
successful handler it calls `drive()`.

`Impl::on_vote(payload, peer, why)`:

1. Copies payload bytes and `decode_vote()`s them.
2. Reads the durable record. If `vote.height != rec.height`, returns `true` without using
   the cache (old or future heights are not errors; peers resend what they have).
3. If `rec.height_committed` is true or `vote.round < rec.round`, returns `true` without
   using the cache (old-round or already-committed gossip is ignored).
4. Calls `cache->accept_vote(vote, peer, disposition, why)`. A false result fails the
   message. If the result is `Duplicate`, returns `true` without storing or observing it.
5. If `votes.size() >= kMaxVotesPerHeight` (512) for a new item, fails with `"too many
   votes for one height"`.
6. Stores the vote in the runtime's per-height map, keyed by
   `(round, step, validator_index)`, and if aligned and the vote is for the machine's
   current round, calls `machine->observe_vote(vote, &ignored)` (a refusal is logged but
   not fatal). It logs the received prevote/precommit and returns `true`.

Thus the runtime has an outer height/round filter from the durable record in addition to
the cache's own floor filter. The cache still verifies signature/chain/genesis, updates
the slot and source reference, and rejects conflicts with what it has already accepted.

### Inbound certificate path

`Impl::on_certificate(payload, peer, why)` decodes the certificate, calls
`validate_commit_certificate(cert, chain_id, genesis, set, why)`, and reads the store
record. It has a special **tip certificate** branch before the gossip cache:

- If `cert.height + 1 == rec.height`, or (`cert.height == chain.height()` and
  `chain.height() >= 1`), the certificate is for the chain tip. The runtime requires the
  height to equal `chain.height()`, the chain to be non-empty, and the block hash to equal
  the tip block's hash; otherwise it returns `true` (ignore). If the tip certificate is
  already known, it returns `true`. Otherwise it calls `chain.finalize_tip(cert)`, fails
  with `"certificate for the tip refused: ..."` on refusal, stores `last_cert`, optionally
  persists the chain, logs, and returns `true`. This tip path does not call
  `cache->accept_certificate()`.

For all other certificates:

- If `cert.height != rec.height`, return `true` (older/newer heights belong to block
  sync).
- If `rec.height_committed` and `chain.height() >= rec.height`, return `true`.
- Call `cache->accept_certificate(cert, peer, disposition, why)`; false fails the message.
- If `disposition == Duplicate` and `pending_commit` is already set, return `true`. If it
  is duplicate but `pending_commit` is empty, it stores the certificate in
  `pending_commit` as below (the code only returns early when both conditions hold).
- Set `pending_commit = cert`, log height/round/block prefix, and return `true`.

So the current-height non-tip certificate path uses the cache for validation, duplicate
classification and conflict refusal; the tip-finality path is handled directly against the
chain before the cache sees it.

### What `taznode` actually sends and receives

`ConsensusRuntime::outbox()` builds a bounded batch for the current state: block bodies
(current proposer's body first, then other stored bodies, each if encoded proposal text is
at most 1 MiB), every vote in the runtime's current-height `votes` map (in map order), then
`pending_commit` if present, then `last_cert` if present. It uses `encode_vote()` and
`encode_commit_certificate()` and emits `kMsgConsensusProposal`, `kMsgConsensusVote`, and
`kMsgConsensusCertificate` wire messages. It does not consult `should_forward_*` and does
not use `send_consensus_vote()` / `send_consensus_certificate()`.

`tools/taznode/main.cpp` performs the handshake (with `exchange_authenticated_hello` in
strict mode or optional-identity mode; `peer_key_proven` records whether a connection key
was authenticated) and only sets `consensus_peer` when the runtime exists, the peer key is
proven, and `consensus->is_validator(peer_key)` is true. For such a peer,
`consensus_exchange()` runs after sync and transaction relay:

- A 10-second `phase_deadline` bounds the exchange.
- `send_all()` sends every message from `consensus->outbox()` via generic
  `send_message(sock, m.type, m.payload, &net_err, phase_deadline)`, then sends
  `kMsgConsensusEnd` with an empty payload. A send failure is logged and fails the
  exchange.
- `receive_all()` reads up to 256 frames via generic `recv_message()` until
  `kMsgConsensusEnd`; each other frame is passed to `consensus->on_message(type, payload,
  peer_key, consensus_clock(), &why)` under a `std::shared_lock`/`unique_lock` on
  `chain_lock`. A refusal logs `"consensus message refused"`, fails the exchange, and a
  257th frame without end logs `"consensus peer sent too many messages"` and fails.
- The connector calls `send_all()` then `receive_all()` (`we_speak_first` true); the
  accepter calls `receive_all()` then `send_all()`, so the two sides do not deadlock
  waiting to send first.

The dedicated helpers `send_consensus_vote()`, `send_consensus_certificate()`,
`receive_consensus_gossip()`, `should_forward_vote()`, and
`should_forward_certificate()` are not called by `tools/taznode/main.cpp` or by
`ConsensusRuntime` on the current main revision read for this part. They are exercised by
`tests/test_consensus_gossip.cpp` directly. In particular, the current node's relay is
achieved by sending its current `outbox()` to each consensus peer on each exchange, while
the cache guards inbound acceptance and duplicate classification through
`on_vote()` / `on_certificate()`; the `should_forward_*` API is the lower-level loop guard
for a future or alternate relay caller. This is an observation about the current call
graph, not a claim that the helpers are dead code.

## Tests

`tests/test_consensus_gossip.cpp` builds a fixed four-validator manifest with keys sorted
by address, signs votes with real Ed25519 keys, and uses real loopback sockets with
`PlainTransport` for the wire cases. Its `main()` calls the eleven test functions and
prints `consensus gossip tests: all passed (11 cases)` on success. CMake registers
`taz_consensus_gossip_tests` with that exact regular expression.

| Test | What it checks |
|---|---|
| `g01_vote_and_certificate_reach_two_authenticated_nodes` | A signed prevote travels from validator 0 to validator 1 through `send_consensus_vote()` / `receive_consensus_gossip()` and is `New`; a three-vote certificate travels the other way through `send_consensus_certificate()` and is `New`, with matching height and block hash |
| `g02_vote_must_match_authenticated_validator_identity` | The function name is historical (from the full-mesh rule). The body checks that a validly signed vote with the wrong genesis commitment is refused, a valid vote is `New`, and a vote claiming validator 1's index/address while carrying validator 0's signature is refused whether presented with validator 1's or validator 0's peer key |
| `g03_duplicate_and_looped_gossip_is_harmless` | Source peer is never a forward target; another validator target returns true once and then false; duplicate vote/certificate returns `Duplicate`; a restored floor at height 8 makes the old height-7 vote and certificate stale |
| `g04_conflicting_vote_slot_and_conflicting_certificate_are_rejected` | A second prevote with the same `(height 7, round 2, step Prevote, validator 0)` but a different block hash is rejected as a vote-slot conflict; a certificate at the same height/round for block `0x52` is rejected because block `0x51` was already certified at height 7 |
| `g05_malformed_and_oversized_network_payloads_are_rejected` | A 234-byte frame of `'x'` fails decoding; a 235-byte vote frame is rejected at the transport size check; a 987-byte certificate frame is rejected at the transport size check |
| `g06_unknown_message_type_is_silently_skipped_on_consensus_stream` | A frame with unknown type 200 followed by a valid vote is skipped; the vote is then delivered with `New` |
| `g07_restart_reloads_safety_position_and_rejoins_without_old_round` | Writes a durable safety record at height 8, round 4 with a stored prevote; restarts the `DurableSafetyStore` and `ConsensusStateMachine`; restores the gossip cache from the record; a vote at round 3 is rejected and a vote at round 4 is received as `New` over a real loopback socket |
| `g08_duplicate_wire_message_is_skipped_before_next_new_vote` | Two identical vote frames followed by a prevote for the next step: the first call returns the first new vote, the duplicate is skipped internally, and the second call returns the precommit; the same duplicate-then-new sequence is checked for certificates at heights 7 and 8 |
| `g09_committed_block_survives_gossip_cache_restart` | Restores a committed record at height 8, round 4, commit round 3, block `0x52`; a valid certificate for that same block at height 8/round 3 is `New`; a certificate for block `0x53` at height 8/round 3 is refused; every vote at height 8 is refused because the floor height is committed |
| `g10_half_mesh_relays_a_vote_through_a_middle_validator` | Validator B accepts A's vote as `New`, never forwards it back to A, forwards it to C once; C receives the vote over loopback with B's peer key and records it in signer A's slot; a duplicate from B or A is `Duplicate`; B's own prevote is a different slot and `New`; a conflicting vote by A from B is refused; C will not forward A's vote back to source B |
| `g11_sender_that_is_not_a_validator_is_refused` | A stranger key is refused for `accept_vote`, `accept_certificate`, `should_forward_vote` and `should_forward_certificate`, and over loopback `receive_consensus_gossip` returns false; the refused vote was not recorded, so the same vote from a real validator is still `New` |

Adjacent runtime tests in `tests/test_consensus_runtime.cpp` exercise the
`ConsensusRuntime` side: an outsider peer is refused before the cache; a 234-zero-byte
vote and an 800-byte `0x01` certificate are refused by decoding/validation; an unknown
message type is refused by `on_message()`; and a validly signed vote for another chain is
refused. The runtime integration tests also exercise normal four-validator consensus and
restart through `outbox()` and `on_message()`.

## What this part does not cover

- The vote envelope's exact field layout, signing bytes and signature rules:
  `consensus_vote.cpp`, covered by the vote/consensus part.
- The commit certificate's exact 50-byte header layout, quorum arithmetic, vote ordering
  and validation against the validator set: `consensus_certificate.cpp`.
- Validator-set encoding, the genesis commitment binding, and the fixed four-validator
  assumption: `consensus_validator_set.cpp` and the chain/genesis parts.
- The durable safety file format, atomic replace, lock sidecar and the state machine's
  voting rules: part 9 (safety) and the consensus part.
- The handshake, authenticated hello exchange, connection authentication transcript,
  rate limits, TLS transport, and peer-session lifecycle: the network/node parts.
- Block proposals, `kMsgConsensusEnd`, the node's sync/relay exchange loop, and the
  `outbox()` contents beyond their use of gossip messages: the consensus runtime and node
  parts.
- `durable` persistence of the gossip cache itself: it has none; the durable safety store
  is the authority and is restored into the cache.

## Observations from the code read for this part

These are recorded from the source rather than assumed design intent:

- **Current node path versus helper API:** as noted above, `tools/taznode/main.cpp` sends
  `outbox()` batched messages with `send_message()` and receives all frame types through
  `recv_message()` / `on_message()`. It does not call `receive_consensus_gossip()` or the
  `should_forward_*` functions. Those functions are covered by the gossip unit tests but
  are not the path that moves bytes between real `taznode` consensus processes on this
  revision. The unit tests are therefore the evidence for the dedicated stream reader's
  skip/limit behavior (and `g05`/`g06`/`g08` in particular), not a node-process integration
  test for that reader.
- **Certificate duplicate digest:** the digest of a certificate is computed and stored,
  but duplicate classification uses the `(height, round, block_hash)` key only. A
  differently encoded certificate for the same key is treated as a duplicate; a
  different-block certificate at the same height is rejected by the
  `certified_blocks_` safety check. This is not contradicted by the tests read here, but
  the exact same-key/different-bytes case is not exercised by `test_consensus_gossip.cpp`
  (recorded from source, not verified by a test).
- **Full-cache and 64-peer paths:** no test in `test_consensus_gossip.cpp` fills `votes_`
  to 4096, `certificates_` to 1024, or one `SeenEntry::peers` set to 64; the error strings
  and boundaries are recorded from the source. With the mandated four-validator manifest,
  at most four distinct validator keys can pass membership checks, so the 64-peer limit is
  not reachable through normally validated peers.
- **Cache restore errors in the runtime:** `rebuild_machine()` checks the return of
  `cache->restore_safety_record()` and stops/unaligns on failure, while the round-advance
  branch in `step()` calls `restore_safety_record()` and discards its boolean and error
  text (`(void)cache->restore_safety_record(store->record(), &cache_why)`). The source
  therefore does not treat a cache-restore failure in that branch as a stop condition; the
  branch is reached only after `store->advance_to()` succeeded. Its failure behavior is
  not covered by a dedicated test in the gossip test file (recorded from source, not
  verified by test).
- **`restore_safety_record()` does not copy `sequence` or `commit_round`:** they are checked
  for record validity (`sequence != 0`; `commit_round <= round` when committed;
  `commit_round == 0` when not), but the cache's only persistent state is the floor
  height/round/committed flag and the committed block hash at the floor height. A restore
  at the same height and round with a different committed hash is caught by the
  `certified_blocks_` conflict check if a marker is already known, and otherwise replaces
  the marker only when `record.height_committed` is true.
- **Tip certificate branch bypasses the cache:** `Impl::on_certificate()` handles a
  certificate for the tip (or `cert.height + 1 == rec.height`) directly against
  `Chain::finalize_tip()` before calling `cache->accept_certificate()`. The cache's
  certified-block check therefore applies to the current-height commit certificate path,
  not to every certificate that reaches the runtime. This is visible in the source and is
  not a separate gossip test case (not verified by a gossip unit test).
- **The test file has eleven functions but the original Slice 7 feature was followed by
  Slice 7b changes:** `g10` and `g11` cover relayed votes and non-validator senders; `g02`
  retains its old function name from the earlier full-mesh test while its body checks the
  later rule (the sender must be a validator, the signer need not be the sender), and
  `g09`/`g03` pin restart/floor behavior added after the initial implementation. The
  CMake expected string counts eleven cases, matching the eleven functions called by
  `main()`.
