# F5 — Open decisions and explicit scope

## Fixed behavior for this PR

- When two peers have the same genesis and height but disagree on history, the current implementation can only test whether the peer's advertised tip attaches directly to the local chain after removing the local tip.
- If that attachment fails, the node must reject the sync, emit a clear refusal message, and return a non-zero result. It must not report the peer as successfully served or the sync round as successful.
- This PR does not attempt a common-ancestor search or a multi-block reorganization.

## Deferred decisions

1. **Common-ancestor reorganization:** a separate PR must define and test how to locate the highest common ancestor, validate every replacement block in order, and commit the replacement atomically. Until then, deeper forks are refused.
2. **Fork choice and finality:** the existing height/tip-hash selection rule is only a deterministic tie-break, not consensus or finality. It must not be described as consensus.
3. **Peer retry policy:** `--peer --every` now uses bounded exponential backoff after consecutive failed rounds. Whether a refused deep fork should be retried automatically, and how deep-fork retries interact with per-identity/global work budgets, remains a separate networking decision.
4. **Unequal-height divergent histories:** this PR's regression tests cover equal-height deep forks only. A separate test/review must define behavior when a longer peer chain diverges before the local tip; no common-ancestor reorg is introduced here.

## Validation boundary

- Regression cases: divergence at block 1, with both chains at heights 2, 3, and 10.
- Expected result: non-zero exit from the connecting node, explicit "unrepaired deep fork" refusal, and neither chain file modified by the failed exchange.
- No changes to networking protocol, consensus, persistence format, or common-ancestor reorganization.


# F11 — Genesis supply bound

## Fixed behavior for this PR

- Genesis creation rejects when the sum of the two genesis balances exceeds `std::numeric_limits<Amount>::max()` (the uint64 maximum).
- The check uses subtraction (`second_balance > max - first_balance`) so the validation itself cannot overflow.
- The check runs before any chain or producer state is mutated, for both producer-free and producer-enabled genesis creation.
- A total supply exactly equal to uint64 maximum remains valid.
- The existing receiver-overflow regression now uses a legal maximum-supply genesis; the state-level overflow guard remains defense in depth.

## Deferred decisions

1. **Protocol supply cap:** this PR treats uint64 maximum as the upper bound. Whether TAZVERA should adopt a lower economic/protocol supply cap is a separate protocol decision.
2. **Genesis account count:** the current API accepts exactly two genesis accounts. If genesis later supports a variable number of allocations, the same checked-sum invariant must cover every allocation before committing any state.
3. **Commitment helper semantics:** `genesis_commitment_of(...)` remains a deterministic hash helper, not a validation API. Callers that create a chain must use the checked `Chain::init_genesis` path; whether to expose a separate validated genesis builder is deferred.

## Validation boundary

- Overflow by one (uint64 max + 1) is rejected for both genesis overloads.
- Exact uint64 maximum is accepted for both overloads.
- Rejection leaves chain state and producer configuration unchanged and permits a subsequent valid genesis.


# Explorer — deferred until the RWA phase

The following Explorer issues are confirmed by code review and intentionally remain open.
They are not part of F10; address them together with the planned RWA-era Explorer redesign.

1. **Chain identity validation:** Explorer does not enforce the expected chain_id against the protocol's fixed chain identity. A file from a different chain identity may be displayed as if it belongs to this chain.
2. **Duplicate genesis address edge case:** the duplicate-address check can be bypassed when the first genesis account has zero balance. The Explorer must reject duplicate addresses regardless of either balance.
3. **Producer signature verification:** Explorer does not independently verify producer signatures. The RWA-era redesign must either implement verification consistent with the C++ core or clearly refuse to present producer authenticity as verified.

**Scope decision:** no Explorer code changes in F10. These three items are deferred to the RWA phase, when the Explorer will be redesigned.


# F10 — Persistent writer lock

## Fixed behavior for this PR

- Writers acquire an exclusive OS lock on a separate, permanent sidecar file named <chain-path>.lock before creating temporary output or renaming the chain file.
- The sidecar lock file is never deleted, renamed, or swept as a temporary file. This prevents writers from locking different inodes after replacement.
- Readers do not acquire the writer lock. They continue reading the previous complete chain while the writer prepares a new file and atomically renames it.
- POSIX uses an exclusive advisory file lock. Windows uses LockFileEx with LOCKFILE_FAIL_IMMEDIATELY; a competing writer is refused without waiting.
- Lock acquisition failures include an explicit warning that NFS/SMB and other network filesystems may not provide reliable locking; use a local filesystem for shared chain files.
- The OS releases the lock when a process is forcibly terminated. The permanent sidecar remains in place.

## Validation boundary

- Two independent processes contend for the same sidecar: only one writer may hold it.
- A reader can load the old complete file while another process holds the writer lock.
- A competing writer is refused promptly with the network-filesystem warning.
- A child process is forcibly terminated (SIGKILL on POSIX; TerminateProcess on Windows); a later writer must acquire the lock successfully.
- On POSIX, the sidecar inode is checked before and after the crash/recovery cycle to prove it was not replaced.
- Concurrent in-process writers retry transient lock contention and every successful save remains a complete valid chain.
- No reader lock, chain-file format change, network protocol change, or Explorer code change is included.

# RWA registry, part 1 — register an asset (no transfer yet)

## Fixed behaviour in this change

- New transaction kind `RegisterAsset` (6) with `owner` (20 bytes), `asset_kind` (1 land, 2 vehicle, 3 invoice, 4 other) and `doc_hash` (32 bytes). Only the owner may register, in the owner's own name; the signer must be the owner.
- `asset_id = SHA-256("TAZVERA-ASSET-V1" || chain_id || owner || u64be(nonce))`, all 32 bytes. The domain length (16) is `static_assert`ed. The id is pinned in a test to digests computed with another SHA-256 implementation.
- The registry (`asset_id -> {owner, asset_kind, doc_hash, created_at}`) is part of the state and of the state root: a non-empty registry switches the root to a new domain `TAZVERA-STATE-V4` (V3 layout plus the registry). A chain that never registers anything keeps its V1/V2/V3 root exactly as before.
- The fee is the transfer fee (`FEE_TRANSFER_V1`, burned). Nothing else moves.
- Only a registration carries the three new fields in the chain file; every other transaction is written exactly as before.

## Protocol version

- **The protocol version stays 3 (devnet).** Adding a transaction kind means that every node must upgrade at the same moment: a node that does not know kind 6 refuses a block that contains one, and the chain splits. **Before the chain is public the protocol must become 4.**

## Decisions taken without being asked (please confirm or change)

1. **`chain_id` in the asset id is hashed as its raw bytes, with no length prefix.** The brief writes `|| chain_id ||`; the signed transaction bytes use a length prefix. `chain_id` is a fixed constant of the chain, so the two are equally unambiguous today. Changing this later changes every asset id.
2. **A zero `doc_hash` is accepted.** The brief did not say. It is almost certainly a mistake by the registrant, but rejecting it is a rule nobody asked for.
3. **The duplicate-id check in `State` is defence in depth and has no test of its own.** `asset_id` contains the owner's nonce, and a nonce is used once, so a repeated registration is refused earlier, as a bad nonce. The test for "the same registration twice" therefore proves the nonce path; the registry check cannot be reached through `apply`.
4. **File format:** a registration is only readable in the layout that carries the veto key (format v4 and later, which is what the file label becomes for any kind of transaction 3 and above). It is refused in v1/v2 layouts.
5. **`asset_kind` is a closed set 1..4.** A fifth kind needs a rule change (and, once public, a protocol bump).

## Not done here, on purpose (separate changes)

- **Transfer of ownership** of an asset. Until it exists the registry is write-once.
- **Guardian recovery does not follow assets.** An asset is keyed by the owner's address at registration; when a key is recovered to a new address the registry still names the old one. How recovery and the registry interact is the next design question (it is the purpose of step 3 of the plan).
- **No `taznode` command** to register an asset yet; the tests build transactions directly.
- **The explorer (JavaScript) does not understand kind 6.** The existing demo chains contain none, so the cross-check is unaffected; showing assets is a later change.
- **No limit on the size of the registry.** The fee is the only cost; the state root is recomputed over all of it. The loader's existing size limits (and finding F2 of the audit) apply to the chain file.
- **Documents:** only a hash is stored. Keeping personal or confidential documents off the chain is a rule for whoever writes the application, not something the chain can enforce.

# RWA registry, part 1.5 — a recovery carries the assets

## Fixed behaviour (decided by the owner of the project)

- When an agreed recovery comes due, **every** asset whose owner is the old address gets the new address as owner, in the same step as the balance. There is no "chosen assets" option (more complex, and it opens a way to lose an asset).
- The registry keeps its size and each record keeps its kind, doc_hash and created_at; only `owner` changes. Assets of other owners are not touched. The state root changes because the registry changed.
- `RecoveryEvent` has a new field `asset_count`: how many assets were carried over.

## Decisions taken without being asked (please confirm or change)

1. **All or nothing with the balance.** If the new address cannot hold the balance (it would overflow), the recovery ends with nothing moved, as before, and the assets stay with the old address too (`moved == false`, `asset_count == 0`). Assets do not overflow, but splitting the step would leave funds and assets under different addresses.
2. **An account with assets but no money** is carried over too (balance 0, assets move).
3. **`asset_id` does not change** when the owner changes. It was derived from the first owner and nonce and stays the asset's identity; it does not name the current owner.
4. **Cost:** a recovery walks the whole registry once (O(registry size)) per recovery that comes due. Fine for a prototype; an index by owner is a later change if the registry gets large.
5. **Not shown in the wallet statement.** `wallet_statement` still shows balances only; a statement line for "assets moved" was not asked for, so `src/export.cpp` / `export.hpp` are unchanged.
6. **The old key is still alive** after recovery (its guardians are retired, as before). If a thief later registers a new asset with the old key, it belongs to the old address; recovery runs once per guardian agreement.

## Files

`src/persist.cpp` is **not** touched (not needed: only the owner of existing records changes, and the chain file is rebuilt by replay). `CMakeLists.txt` has one new test target only.

# RWA registry, part 2 — transfer the ownership of an asset (TransferAsset)

## Fixed behaviour (decided by the owner of the project)

- New transaction kind `TransferAsset` (7). It names the asset (asset_id), the new owner (`to`) and the current owner (`owner`), and is signed by the current owner's key, i.e. the owner the registry holds now.
- Refused: asset not in the registry ("asset was not found"); `owner` is not the registry's owner ("only the owner may transfer this asset"); wrong signature; `to` empty; fee other than the transfer fee.
- Only the owner changes. asset_id, kind, doc_hash and created_at stay.
- The same asset cannot be sold twice: after the first transfer the old owner is no longer the owner, so a second transaction for it (same block or later) is refused, and a block that contains one is refused as a whole.
- **While a recovery is pending for the owner's address, the asset cannot be moved** ("asset transfer is blocked while a recovery is pending"). A thief with the stolen key would try exactly that during the guardians' delay.
- **The protocol version stays 3 (devnet). A new transaction kind means all nodes must upgrade at the same time; before the chain is public the protocol must become 4** (this is the same open item as for kind 6; it is now two kinds).

## Decisions taken without being asked (please confirm or change)

1. **The asset id travels in the existing `ref` field** (the 32-byte field that CancelHeld already uses for a txid). No new field was added, so the chain file needs no new key. `to` and `owner` are the existing fields too.
2. **"Recovery pending" means a recovery that has been agreed and is waiting out its delay** (`recovery.active`). Guardian votes that have not yet reached the threshold do **not** block a transfer. Reason: one guardian could otherwise freeze the owner's assets just by voting (votes expire only after VOTE_EXPIRY_BLOCKS and can be re-cast). The cost: between the first vote and the threshold a thief can still move the asset. If the opposite trade-off is wanted (block while any vote is open), it is a one-line change in `State::apply`, with a test.
3. **Sending an asset to yourself is refused** (`to == owner`), as a plain transfer to yourself is.
4. **An asset can be sent to any non-zero address**, including one that has never been seen on the chain. There is no "accept" step, so a wrong address loses the asset (the transfer is final). Same as money.
5. **The receiver pays nothing and signs nothing.** Only the sender's fee is burned.
6. **The registry check comes after the usual checks** (nonce, balance for the fee). So a stranger with no money gets "insufficient balance", not "only the owner may transfer this asset".
7. **`owner`, `asset_kind` and `doc_hash` fields on other kinds stay refused**; `owner` is now allowed on TransferAsset too (and must be the signer); `asset_kind` and `doc_hash` must be zero there.
8. **File format:** a transfer is written in the same layout as a registration (with `owner`, `asset_kind` = 0 and `doc_hash` = zeros), so `src/persist.cpp` and `src/export.cpp` needed a one-line change each (the loader accepts kind 7; the writer writes the three keys for kind 7). Format level stays v4.

## Not done here, on purpose

- No `taznode` command, no explorer display, no wallet-statement line for an asset transfer (the fee is counted in the statement's total; there is no "asset sent" entry).
- No sale, price, escrow or "swap asset for money": a transfer of an asset and a transfer of money are two separate transactions.
- No allowance/approval (someone else moving your asset for you).
- No limit on how often an asset can change hands.

# taznode: RWA commands (`--register-asset`, `--transfer-asset`)

## Fixed behaviour (decided by the owner of the project)

- `--register-asset <kind>:<doc_hash_hex>` registers an asset owned by the key's address; `--transfer-asset <asset_id_hex>:<to_address>` gives an asset to another address.
- Both need `--chain`, `--expect-genesis` and `--key-file`, make exactly one block and stop, like `--transfer`.
- kind must be 1..4 and the hash 64 hex characters (asset id 64 hex, address 40 hex); anything else is a usage error (exit 2) and nothing is written.

## Decisions taken without being asked (please confirm or change)

1. **One action per run.** `--transfer`, `--register-asset` and `--transfer-asset` cannot be combined with each other, with a second copy of themselves, with `--listen`/`--serve`/`--peer` or with `--new-key` (usage error). Same rule as `--transfer`.
2. **`--register-asset` prints the new asset id** (`taznode: registered asset id=<64 hex>`), because the id is made from chain id, owner and nonce and the user needs it for `--transfer-asset`. Nothing else was added to the output; the existing "produced block ..." line is unchanged. There is no command that lists a chain's assets yet.
3. **An upper-case document hash is accepted** and stored as the same 32 bytes (the chain file writes lower case).
4. **The chain decides, not the command:** an asset that does not exist, or that the key does not own, is refused by the chain (the block is not made, exit 5, the file is not touched), not by a usage check. The command does not look up the registry first.
5. **Exit codes follow `--transfer`:** 2 usage, 3 cannot write, 5 the block was refused.
6. **The same arguments again** (`--register-asset 1:<same hash>`) make a new asset each time (the id includes the nonce). A repeated command therefore registers a second asset. This is the chain's rule from part 1, not something the command can prevent.
7. **No `--allow-anonymous`-style or producer options** were added: on a chain that declares producers the block is signed by the key, exactly as `--transfer` does.

# Network layer: a Transport between the messages and the socket

## Fixed behaviour (decided by the owner of the project)

- `net.hpp` has an interface `Transport` (`send_all`, `recv_exact`) and `PlainTransport`, which does on a `Socket` exactly what the message layer used to do itself. The wire does not change by a single byte.
- `send_message`, `recv_message`, `exchange_hello` and `exchange_authenticated_hello` take a `Transport&`. `taznode` and the tests call them through a `PlainTransport`.
- This change adds a layer only: no new kind of transport, no new option, no change in what a node does.
- The proof that behaviour is the same: the old tests pass with their assertions unchanged. In `test_net.cpp` and `test_hardening91.cpp` only the plumbing changed (a `PlainTransport x_t(x);` line per socket, and `x_t` in place of `x` as the first argument of the four functions); with those lines and the `_t` removed, both files are identical to what they were.

## Decisions taken without being asked (please confirm or change)

1. **`Transport` has two members more than `send_all` / `recv_exact`:** `prepare_send(deadline, error)` and `shutdown()`.
   - `shutdown()`: when the peer breaks the protocol (an announced length over the ceiling, a chunk stream out of order) the message layer cuts the connection. It did that with `::shutdown` on the socket; the layer can no longer touch a socket, so the transport does it.
   - `prepare_send()`: before the first byte of a message the old code turned the exchange deadline into the socket's timeout, once per message (not once per frame). To keep that exact behaviour the layer calls `prepare_send` once per message and `PlainTransport` does what the old code did. Default for any other transport: nothing to do.
2. **The raw `send_all(const Socket&, ...)` and `recv_exact(const Socket&, ...)` stay** as free functions. They are what `PlainTransport` is made of, and the HTTP API and the tests that write deliberately broken frames use them. The `Socket` overloads of the four message functions are **removed** (not kept as wrappers), so no path can reach the message layer without a `Transport`.
3. **`PlainTransport` does not own the socket** (it holds a reference): the caller closes the socket, as before, and keeps it alive as long as the transport.
4. **`PlainTransport::send_all` ignores its `deadline` argument.** A send was never bounded by the deadline except through the socket timeout that `prepare_send` sets, and that stays so.
5. **The deadline is checked once per message before the first byte** (the old behaviour), although a comment in the old code said "every chunk". Making it per frame would be a behaviour change and was not done here.

## Not done here, on purpose

- No second transport and no command-line option for one.
- `api.cpp` (the HTTP API) is not on the message layer and is unchanged.

# taznode: `--listen-on <address>`

## Fixed behaviour (decided by the owner of the project)

- `--listen-on <address>` sets the IPv4 address that `--listen` and `--serve` wait on. Default 127.0.0.1, so nothing that exists today changes. A wrong address is a usage error (exit 2) and nothing is written.
- `net.cpp` no longer has `INADDR_LOOPBACK` written into the listening function: `listen_on(address, port, ...)` takes the address, and `listen_loopback(port, ...)` is now `listen_on("127.0.0.1", ...)` (the tests read the bound address back to prove that it can never be anything else).

## Decisions taken without being asked (please confirm or change)

1. **0.0.0.0 is accepted** ("every interface"). Without it a node could only be opened to the network by naming one interface's address, which is awkward on a test network. The previous comment in `net.hpp` ("no way to ask for 0.0.0.0") is replaced.
2. **Only dotted-quad IPv4 is accepted** (four decimal parts, 0..255, no leading zeros). No host names ("localhost"), no IPv6, no short forms like `127.1`. The check is our own, not `inet_pton`, so it means the same on Linux and Windows.
3. **`--listen-on` is refused unless `--listen` or `--serve` is given**, also with `--peer`, `--api`, `--transfer` and the other actions, and with `--new-key`. It is refused when given twice.
4. **A warning on stderr when the address is not 127.x:** "listening on <address> makes this node reachable beyond this machine; the connection is not encrypted, so consider --identity with --require-identity". The node still starts: refusing to start without `--require-identity` would be a policy nobody asked for. If you want that policy, it is a one-line check.
5. **The "listening on ..." line now names the address** (`listening on 0.0.0.0:<port>`). For the default it is the same line as before (`listening on 127.0.0.1:<port>`), which the existing tests wait for.
6. **`--peer` still connects to 127.0.0.1 only.** A second machine can now connect *to* this node, but this node cannot connect out to another machine. A `--connect-to <address>` is the natural next flag; it was not asked for.
7. **The HTTP API (`--api`) stays on 127.0.0.1** and is not affected.
8. **Plain text on the wire.** `--listen-on` does not add encryption. The authenticated handshake (`--identity`, `--require-identity`, `--allow-peer`) proves who the peer is; it does not hide the traffic.

---

# `taznode --produce-every <seconds>`

## Fixed behaviour (decided by the owner of the project)

- With `--serve`, the node makes a block every N seconds (N from 1 to 3600). Empty blocks are fine.
- The timestamp stays strictly greater than the previous block's: each block gets `max(now, tip + 1)`.
- With `--key-file`, the blocks are signed with that key.

## Decisions taken without being asked (please confirm or change)

1. **One thread.** The node alternates between waiting for a peer and making a block: the wait for a peer ends at the next block time. A peer exchange that runs long delays the next block; blocks are not made in a burst afterwards (the next block is N seconds after the last one was made). Block times therefore drift a little; this is a test network clock, not a schedule.
2. **The tip is read again at every tick**, because a peer may have brought blocks in between. If the tip's timestamp is `now + 120` or more, the node writes a warning ("beyond this clock") and skips that tick instead of exiting. It waits for the clock to catch up.
3. **A producing node does not leave after 5 peers.** Without `--max-peers`, `--serve --produce-every` serves peers until `--serve-timeout` (or a signal) stops it. An explicit `--max-peers` still counts, as before.
4. **Chains that declare producers** need `--key-file` with a declared producer's key; it is checked before the port is opened (usage error, exit 2). The blocks are made with `append_block_signed`. With several producers it is not always this node's turn: a refused tick is written to stderr and skipped; it is not fatal.
5. **Chains that declare no producers** get unsigned blocks. `--key-file` is accepted and ignored (a note on stderr says so).
6. **Usage errors (exit 2):** `--produce-every` without `--serve` (so also with `--listen`, `--peer`, `--api`, `--transfer`, `--register-asset`, `--transfer-asset`, `--new-key`), given twice, or outside 1..3600.
7. **A block that cannot be saved** stops the node with exit 3 (memory and disk would otherwise disagree). A refused or skipped tick does not.
8. **Only empty blocks.** There is no mempool in taznode, so nothing waits to be put into these blocks. Transactions still go in with `--transfer` and the other one-shot commands.
9. **The key file is read once at start.** A node that makes blocks for days keeps the key in memory. Nothing new is written about key storage here.
10. **Two nodes producing on the same chain** are a fork race, as they would be anywhere without consensus. This flag does not try to prevent that; it is for one producing node plus followers (`--peer --every`).


# TLS transport shutdown behavior

- `TlsContext::Conn` exposes TLS read/write and peer-certificate fingerprint operations, but no TLS shutdown/close-notify operation.
- `TlsTransport::shutdown()` currently shuts down the underlying socket and releases the TLS connection so the message layer can cut off a broken peer. This does not send a TLS `close_notify` alert.
- Decision needed: should `TlsContext::Conn` expose a bounded, error-reporting TLS shutdown/close-notify operation, and should `TlsTransport::shutdown()` attempt it before shutting down the socket? Keep that behavior change in a separate change to the TLS foundation.

---

# `taznode --peer <address>:<port>` (connecting to another machine)

This closes item 6 of the `--listen-on` section above ("`--peer` still connects to 127.0.0.1 only").

## Chosen: option (a), one flag, two forms

`--peer <address>:<port>` connects to that IPv4 address. The old form `--peer <port>` still works and means `127.0.0.1:<port>`.

**Why not a separate `--connect-to` (option b):**
- `--peer` is already one of the three modes (`--listen`, `--serve`, `--peer`) and already has `--every`, `--retries` and the rule "not with `--listen-on`". A second flag for the same mode would need its own conflict matrix with `--peer` (what if both are given?) and a second place for `--every`/`--retries` to attach to. One flag has none of that.
- A port has no `:` in it, so the two forms cannot be confused; the old form needs no change in any script or test.
- It is the same shape the node prints when it listens (`listening on <address>:<port>`), so an operator can copy one into the other.

## Rules (all tested)

1. The address is checked with the same strict `is_ipv4_address` as `--listen-on` (four decimal parts, 0..255, no leading zeros). No host names, no IPv6, no `127.1`. The split is at the **last** `:`, so `127.0.0.1:7001:1` and `[::1]:7001` are refused.
2. A wrong address or port is a **usage error (exit 2)** and nothing is written. `--peer` with an empty value, or given twice, is also exit 2 (before, the last one silently won).
3. **A connection that is not made is a clear error, never a hang.** `connect_to` connects without blocking and waits with `select()` for at most **10 seconds**; a peer that refuses fails at once, one that does not answer fails at 10 s with "could not connect to <address>:<port>: no answer within 10s". Before, a `connect()` to a silent machine would wait for the operating system's own limit (minutes on Linux). On loopback nothing changes: the same error text as before for a refused port.
4. **Retry, `--every` and `--retries` behave as before.** The 10 s authentication deadline after the connection is unchanged. A round that cannot connect is a failed round; without `--every` the node exits 3 ("could not connect to ...").
5. **A warning on stderr when the address is not 127.x:** the connection is not encrypted, so consider `--identity` and `--allow-peer`. Like the `--listen-on` warning, it does not stop anything.

## Left for you to decide

- **The 10 s connect limit is fixed.** It is a parameter of `connect_to` but not a command-line option. A flag (`--connect-timeout`) is easy to add if a slow link needs more.
- **Host names are not accepted.** `--peer node-b.example:7001` is a usage error; resolving names is a separate decision (it adds DNS to the trust story: who answers the lookup?).
- **`connect_loopback` is kept** (unchanged, still used by tests); `connect_to("127.0.0.1", ...)` does the same through the new path.
- **`src/net.cpp` was touched** (one new function, `connect_to`, plus two includes) because the connect code lives there; `hello.cpp` and `auth.cpp` were not touched.

---

# F7: producer slots (a silent producer no longer stops the chain)

Design input: `docs/DESIGN-F7-producer-slots.md`. This section is what was built and what it changes.

## The rule

A chain may declare a **slot length** `D` (seconds) in its genesis. For the next block, with `P` = the parent's timestamp and `T` = the block's timestamp:

    skips = (T - P) / D          (integer division; 0 for the first block and when D is off)
    producer index = ((height - 1) + skips) mod n

So the normal producer has `D` seconds after the parent block to make its block. Every further full `D` that passes moves the turn on to the next producer in the list. `D = 0` (the default) is exactly the round robin of v9.

**The "N blocks" you asked for:** `D = N × block interval`. With `--produce-every 10` and N = 4, use `D = 40`. **My choice for N is 4** (inside your 3..5): one late block is not a failure, but a producer that is missing for four block times loses its turn. `D` is a genesis parameter, so each chain picks its own; allowed range 4..86400 s.

**No new block field.** The timestamp is already in the block hash that the producer signs, so the schedule can be recomputed by every node from data already committed.

## Does this change the protocol? Yes, for chains that use it.

- **Consensus rule change:** which producer may sign a block now depends on the timestamp. A node that does not know this rule cannot validate such a chain.
- **It fails closed, not silently.** `D` is committed in the genesis (new domain `TAZVERA-GENESIS-V4`; the commitment of a chain without slots is byte for byte the old one - a known-answer test with the bytes written out by hand checks that). An old node computes another commitment, so it refuses the chain at the genesis pin / file check instead of misreading blocks.
- **Existing chains (devnets) are not affected** and keep their hashes. A slot chain is a **new genesis**: there is no "activation height" and no migration of a running chain. All nodes of a slot chain run the new software from block 0.
- `PROTOCOL_VERSION` stays 3 (devnet). As in the earlier sections: the **protocol 4** decision must still be made before the chain is public; F7 should be inside it.
- The chain file gets an optional key `genesis_slot_seconds` (a decimal string, like every number in the file), allowed only together with `genesis_producers`. This touched `export.cpp` and `persist.cpp` (needed: without it a slot chain could not be saved and loaded).

## Tie-break: two producers at the same height

A normal producer who is slow and the next producer (whose slot opened) can both make a block for the same parent: the first at `T-P = D-1`, the second at `T-P = D`. Each block is valid; **no chain can hold both** (the second has the wrong height for the first's tip). So this is a fork, resolved by the **existing rule of `choose_chain`: the lower tip hash wins** (tested both ways round: both nodes pick the same one, and the loser can truncate and take the winner). No new rule. Consequences you should know:
- The winner is random, not "the normal producer". That is the same as before slots: two blocks of equal height were always a coin toss by hash.
- The producer who loses has made a block for nothing; transactions from the abandoned tip are resubmitted to the local mempool when they remain valid. They are not automatically relayed to peers.
- This can happen only inside the one-second boundary of a slot, and only if the slow producer is very late, not absent.

## Early skip and the clock (limits, please read)

A producer could try to take the next slot early by **stamping its block later than the real time**. The chain cannot see real time. What stops this:
- A **live** block (arriving from a peer or made locally) is accepted only if `T <= now + max_future_seconds`. With slots that allowance is `min(120, D/4)` (10 s for `D = 40`); without slots it stays 120. taznode now passes this value everywhere it used to pass `now + 120`.
- **Replay** (loading a file, syncing old blocks) uses no clock; the rule there is only the arithmetic above, which is the same on every node.
- So a producer whose clock (or whose lie) is up to `D/4` ahead can take over up to `D/4` early. Nothing prevents a producer from lying by that much; the damage is a fork at the slot edge, resolved as above. It cannot lie more than `D/4` on a live node.
- **Backdating** is useless: `T` must be greater than `P`, and a smaller `T - P` only gives the normal producer's slot.

## Other decisions taken without being asked

1. **The first block is exempt.** Genesis is stamped 0, so there is no real parent time; `skips = 0` at height 1. **Consequence: if producer 0 never starts, the chain never starts** (no one else can make block 1). The remedy is a new genesis with another order. Giving the genesis a real time would fix it, but would change the genesis block for slot chains; I did not do that without asking.
2. **After a skip, the turn follows the height again.** If B fills A's turn at height h, B's own turn at h+1 is B again (B makes two blocks in a row), and C follows at h+2. A "continue from where the skip happened" rotation was the alternative; the height-based one keeps `D = 0` and slot chains on the same mapping and needs no state.
3. **If every producer is silent the chain stops** (after `n × D` the turn is back at the first one, who may still be silent). Nothing in a protocol can fix that.
4. **A chain with one producer** works (index is always 0); slots do nothing for it.
5. **No command-line way to create a slot chain yet.** `taznode --init-genesis` makes chains without producers; producer chains are made through the library (as the existing producer tests do). A flag for producers and `D` is the natural next step; not asked.
6. **`adopt_producer_set` is unchanged** (it is for chains without slots; a slot chain always declares its producers in the genesis).
7. **The 100% time-based rule can be gamed only within `D/4`** (see above); a version with an absolute slot clock (`genesis_time + k·D`, as in the design document) would not drift after long stalls but needs a genesis time. Deliberately not done here: the relative rule needs no new genesis field beyond `D`.

---

# `taznode --init-genesis ... --producers <a,b,...> [--slot-seconds <n>]`

This closes item 5 of the F7 section ("no command-line way to create a slot chain"). Until now a producer chain could only be made through the library.

## What it does

- `--producers a,b,c` (with `--init-genesis`): 1..64 addresses, 40 hex each, **in this order** (the order is the round robin and is part of the genesis commitment). No spaces, no empty entries, no zero address, no duplicates.
- `--slot-seconds n` (needs `--producers`): 4..86400, see the F7 section. Without it the chain has no slots (the v9 round robin) and the commitment is the old one.
- Printed line: `created chain=... height=0 genesis=<hash> producers=<n> slot=<n>` (the last two only when used). **The genesis hash is the pin** every other node must be given (`--expect-genesis`); it now covers the producer list and the slot length, so two operators who typed a different order or a different `n` get different pins and will not connect.
- Both flags are **only valid with `--init-genesis`**: they are part of a new chain's genesis and cannot be changed later. Every wrong value is a usage error (exit 2) and no file is written.

## Rule of thumb for `--slot-seconds`

About **4 × the block interval** (F7 picked N = 4): `--produce-every 10` → `--slot-seconds 40`. Smaller values make a producer that is only a little late lose its turn (and fork at the slot edge); larger ones make a dead producer cost more time per turn.

## To decide

- **A producer's key is not created by this command.** Use `taznode --new-key <file>` on each producer's machine and send only the printed address to whoever runs `--init-genesis`. (I did not add a "make N keys" shortcut: it would put several private keys in one place.)
- **Producer 0 must start first** (the first block is exempt from slots, F7 section item 1). In practice: start the producer whose address is first in the list before the others.
- **A running chain's producer set cannot be changed** (as before). Replacing a dead producer permanently still means a new genesis.

---

# `POST /tx` (a wallet hands a signed transaction to the node)

## What it is

`ApiServer::start(chain, pool, port, origins)` (the new overload that takes a `Mempool`) adds **one** write to the API: `POST /tx`. A server started the old way (no pool) is exactly as before: read-only, `POST` answers 405 "Only GET is allowed; this API is read-only", `OPTIONS` does not mention POST.

**Body:** one transaction as JSON, exactly as it appears inside a block of the export format (v4 layout): lowercase hex, every number a decimal **string**, with `"txid"` and `"veto"`; no unknown keys, no missing keys, a `txid` that must match the contents, protocol version 3. The parser is the one the chain-file loader uses (`parse_transaction_text` in `persist.cpp`), so the wallet and the node cannot disagree on the shape.

**Checks:** after parsing, the transaction goes through `Mempool::submit`, i.e. the same `State::apply` the node applies to its own transactions, on the pool's pending transactions in order: shape, chain id, fee, signature (and that the key belongs to the sender), nonce, balance, expiry, and every rule of the transaction kind. Nothing is checked twice or differently for the API.

## Answers

| Status | When |
|---|---|
| **202** `{"accepted":true,"txid":"…","pending":N}` | accepted into the mempool |
| 400 | body is not a valid transaction (not JSON, wrong shape, txid mismatch, …), empty body, bad/duplicate `Content-Length`, `Transfer-Encoding` |
| 403 | an `Origin` header that is not on the allow-list (see below) |
| 405 | any other method, or `POST` on another path (`GET /tx` too) |
| 409 | the same transaction is already pending |
| 411 | no `Content-Length` |
| 413 | `Content-Length` over **8192** bytes (refused before the body is read) |
| 415 | `Content-Type` is not `application/json` (any case, a `; charset=` is fine) |
| 422 | the transaction is well-formed but **not valid**: bad signature, wrong chain id, wrong fee, nonce already used or from the future, not enough balance, expired, rule of its kind. The message is the node's own reason |
| 429 | this sender already has the maximum pending |
| 503 | the pool is full |

Errors are `{"error":"<sentence>"}`. Nothing is accepted silently: a request that cannot be read in full before the 10 s deadline is closed without a pool change.

## The two limits you asked for (my choices)

1. **Body size: 8 KiB** (`kApiMaxTxBodyBytes`). A normal transaction is under 1 KiB of JSON; the largest legal one (64 guardians) about 4 KiB. 8 KiB leaves room and nothing more. One transaction per request; there is no batch.
2. **Pending transactions at one time: 1000 in all, 16 per sender** (`kApiMaxPending`, `kApiMaxPendingPerSender`) for a pool given to the API. The `Mempool` is created by the caller, so these are what a caller should pass; the node's own default (10 000 / 64) is meant for a node that builds blocks. Over the per-sender limit → 429, over the total → 503. Also, as before, at most 8 connections are served at once.

## Security decisions

- **Browsers.** The API listens only on 127.0.0.1, but a web page in the user's browser can still send requests there. So: `Content-Type: application/json` is required (a cross-origin page cannot send that without a CORS pre-flight, and the pre-flight is answered only for origins on the allow-list), and a request that **has** an `Origin` header that is not on the list is refused with 403. A wallet or script with no `Origin` header is fine. (The transaction is signed by the wallet in any case; this is about not letting a page push things the user did not mean to send.)
- **Framing.** Exactly one `Content-Length`, digits only; chunked bodies are refused rather than parsed. After an early refusal (413) the server reads and discards up to 8 MiB / 1 s so the client sees the refusal instead of a reset.
- **The chain is only read.** POST changes the mempool, never the chain; the pool is behind a mutex. Reading `GET` paths is unchanged.

## NOT done here (and why) — please decide

- **taznode does not turn this on.** (Superseded: see the `--serve --produce-every --api` section below.) `taznode --api` stays read-only. The reason is concurrency: the serve loop writes the chain (accepting blocks, producing blocks) while API threads read it, and today that is avoided by `--api` being a mode of its own. Wiring "API accepts transactions **and** the producing node puts them in blocks" needs a lock around the chain (or a snapshot per request) and a rule for when a producing tick takes from the pool. Without that, a flag would accept transactions into a pool that nothing empties, which would be misleading. That is the natural next step (`--api-accept-tx` together with `--serve --produce-every`); say when.
- **No gossip.** A transaction accepted by one node stays in that node's pool; it is not sent to peers (the mempool was never a network protocol).
- **No `GET /mempool` or `GET /tx/<id>`** for a wallet to poll. A wallet can see its transaction by the block that includes it (`GET /block/<n>`).
- **No fee market, no replace-by-fee.** A second transaction with the same nonce is refused (422).
- **Rate limits per client address** are not added; the connection cap (8) and the pool limits are the only brakes.

---

## `--serve --produce-every --api`: transactions from a wallet into the node's own blocks

Status: **done**, for a node that produces. `taznode --serve P --produce-every N --api A` now serves `POST /tx` (the endpoint from #142) and the producer puts what is in the pool into its next block.

| Question | Decision |
|---|---|
| Where does a posted transaction go? | Into the node's mempool; at each `--produce-every` tick the producer takes `Mempool::select()` (only transactions that apply cleanly to the state the block is built on, at most `MAX_BLOCK_TXS`) into the block it makes. Included ones leave the pool; stale/expired ones are pruned after every block, ours or a peer's. |
| `--api` with `--serve` but no `--produce-every`? | Usage error (exit 2). A node that never makes blocks would say "accepted" and keep the transaction for ever. |
| `--api` alone? | Unchanged: read-only, GET only, `POST /tx` is not served. |
| Same port for `--api` and `--serve`? | Usage error (exit 2). |
| Locking | One `shared_mutex` for the chain, one `mutex` for the pool, order always chain then pool. The serve loop is the only writer of the chain: it takes the chain lock exclusively for each change (a peer's block, a fork switch, a block it makes); every API read and the check inside `POST /tx` take it shared. The body of a request is read without holding anything, so a stalled client cannot stop block production. |
| Fork switch | The pool is pruned after the chain is replaced; transactions that no longer apply are dropped. A transaction that was in the abandoned block is **not** put back (see below). |

NOT done / please decide:
1. ~~A transaction in a block that loses a fork is gone.~~ Done for the one-block fork this node resolves today: the abandoned tip's transactions go through `Mempool::resubmit` against the winning chain's state and are kept when they still apply (the node prints how many). Deeper reorganisations do not exist yet, so nothing more is needed; when they do, the same call applies to every abandoned block.
2. The pool is in memory only. A restart forgets pending transactions (a wallet that got 202 and no block should look at the nonce and resend).
3. Transactions are not relayed to peers (no gossip): a transaction posted to a node that is not the producer waits in that node's pool and is never included. Only the producing node's API is useful for sending, until relay exists.
4. Several producers (F7 slots): a transaction waits for the node that holds the turn; the node posted to only includes it when it is its own turn.

Also fixed on the way (found by ThreadSanitizer, older than this change): `ApiServer` could destroy its condition variable while a finishing request thread was still notifying it, at shutdown.

---

## `GET /pending/<address>`

Status: **done** (only on a server that has a mempool, i.e. next to `POST /tx`; a read-only `--api` answers 404).

`{"address":"<40 hex>","pending":"<n>","next_nonce":"<m>"}` — numbers are decimal strings like everywhere else. `next_nonce` is the account's nonce after every pending transaction that still applies has been applied in pool order: it is the number a wallet must sign next. Entries that can no longer apply (their nonce was taken by a block) are neither counted nor move it. An address nobody has used is a fresh account (0, 0), not an error. Bad address: 400. `POST` there: 405.

NOT done: no list of the pending transactions themselves (`GET /mempool`) and no `GET /tx/<id>` status; a wallet learns that its transaction was included from `/balance` and the block list.

---

## `GET /chain`

Status: **done** (suggested by Sarvam: a wallet should learn the chain's rules from the node, not from its own assumptions).

`GET /chain` → `{"chain_id":"…","protocol_version":3,"transfer_fee":"1000","height":"2"}`. Read-only, on every API server (with or without a mempool). Every value comes from `types.hpp` (`CHAIN_ID`, `PROTOCOL_VERSION`, `FEE_TRANSFER_V1`) or the chain's height; nothing is typed into the API. `/status` is unchanged.

Choices made: the path is `/chain` (as asked); `transfer_fee` and `height` are decimal strings like every amount and height in this API, `protocol_version` is a number as in `/status`; no `genesis` here (it is in `/status`, which a wallet should use to check it is talking to the right chain).

Limits: there is one fee constant today and every transaction kind pays it, so `transfer_fee` is the fee for any transaction. If kinds ever get different fees, this needs a `fees` object instead; that is a protocol decision, not made here. The fee is a compile-time constant, so "change the fee and the answer changes" is proven by the test comparing against the constant (and by mutation: hard-coding the old number while changing the constant fails the test), not by a runtime setting.

---

## `POST /rpc`: a thin JSON-RPC 2.0 bridge

Status: **done** for our own wallet. Decided with the user (relayed from Sarvam): independent chain, so no attempt to look like Ethereum where it would mislead.

| Method | Behaviour |
|---|---|
| `eth_chainId` | `"0x1e6c"` (7788). New constant `CHAIN_ID_NUMBER` in `types.hpp`; the string `CHAIN_ID` is unchanged and is still what the chain commits to. |
| `eth_blockNumber` | the height as a hex quantity |
| `eth_getBalance` | `[ "0x<40 hex>", "latest" ]` (the tag may be left out); hex quantity, zero is `0x0`. Any other tag is an error: history is not served. |
| `taz_sendTransaction` | `[ "0x" + hex of the transaction's JSON ]` (the same JSON as `POST /tx`, at most 8 KiB decoded). Result: `"0x<txid>"`. Same checks and the same pool as `POST /tx`; refusals are error `-32000` with a reason word first (`duplicate:`, `invalid:`, `sender limit:`, `pool full:`). |
| `taz_getTransactionReceipt` | `[ "0x<64 hex txid>" ]` → `null` while pending or unknown, else `transactionHash, blockHash, blockNumber, transactionIndex, from, to, fee, status:"0x1"`. A transaction in a block has been applied; a failing one is never in a block, so `status` is always `0x1`. |
| `eth_sendRawTransaction` | **deliberately not served**: `-32601`, and the message names `taz_sendTransaction`. An Ethereum raw transaction (RLP, secp256k1) is not a TAZVERA transaction (JSON, Ed25519). |

Envelope: JSON-RPC 2.0, ids echoed as written (string, number or null), notifications get HTTP 204, batches of at most 8, positional `params` only. A body is at most 64 KiB, `Content-Type: application/json`, `POST /rpc` only. Same Origin rule as `POST /tx` (an Origin that is not allowed gets 403). Reads work on a read-only server; `taz_sendTransaction` there says "this node does not take transactions". The JSON reader is our own and strict: repeated keys, surrogate escapes and nesting deeper than 8 are refused (`-32700`).

What this does NOT give: **ethers.js / viem cannot send through it**: they build Ethereum-format transactions with Ethereum addresses. They can read (chainId, block number, balance). Sending needs this chain's own wallet. If wallets ever must be Ethereum-compatible, that is a protocol 4 decision (address, signature and transaction format), not a bridge.

NOT done / please decide:
1. `CHAIN_ID_NUMBER = 7788` is a devnet value, registered nowhere. Before the chain is public it must be chosen and listed (chainid.network); changing it is not a protocol change (it is not committed), but wallets that cached it must be told.
2. `taz_getTransactionReceipt` scans blocks from the newest back: O(chain length) per call, under the shared chain lock. Fine for a prototype; a txid → (height, index) index is the fix before a long chain.
3. ~~On a read-only server `OPTIONS /rpc` answers `Allow: GET`.~~ Fixed: `OPTIONS /rpc` says `GET, POST` on every server; the other paths on a read-only server still say `GET` only.
4. No `eth_getTransactionByHash`, `eth_call`, `eth_estimateGas`, `eth_gasPrice`, `net_version`, subscriptions: not asked, each would need a meaning on this chain first.

---

## Post-quantum migration path — decided

Status: **decided, documentation only.** No code, test or `src/` file changes with this entry. Agreed by Sarvam, ChatGPT and Claude (2026-12-06). It keeps the road open; it does not make the chain post-quantum.

What can be said: **"Ed25519 today, with a planned post-quantum upgrade path."** Nothing in code, docs, PR text or the wallet says "quantum-proof" or "quantum-safe".

1. **Today and in protocol 4 the signature scheme stays Ed25519.** No post-quantum library, no prototype, no hybrid scheme is added.
2. **One door for verification:** `verify_signature(scheme, …)`. Today `state.cpp` and `consensus_vote.cpp` call `verify()` directly and `PubKey` / `Signature` are fixed-size arrays (32 and 64 bytes) in `types.hpp`; swapping the algorithm is therefore not a one-file change, and this door is the first step to make it one.
3. **A field of its own for the suite: `signature_suite_id`.** The same field goes into the transaction and into the vote. Its value is `0` (Ed25519) for now and always; the scheme is not inferred from `PROTOCOL_VERSION` alone.
4. **The suite id is inside the signed bytes (`signable_bytes`), not outside.** Otherwise the same signature could be replayed under another scheme's name.
5. **The verifier checks two things:** `address == derive(suite, pubkey)`, and the existing 20-byte addresses are valid **only with suite 0**. (Without the second check an old address could be claimed by a new scheme: a downgrade or confusion route.)
6. **New post-quantum addresses are `hash(scheme ‖ pubkey)`.** There is no separate "marker" byte; the type shows through the derivation. **Whether the address becomes longer than 20 bytes is an open question for protocol 4** and is not decided here.
7. **Sizes, for planning (FIPS 204, signature size):** Ed25519 64 bytes; ML-DSA-44 2,420; ML-DSA-65 3,309; ML-DSA-87 4,627. **ML-DSA-65 is a possible choice, not the final one.** What would change: transaction and vote size and every limit built on it (8 KiB `POST /tx` body, 64 KiB `/rpc` body, pool and block sizes), the serialization and state-root domains, persist/export, the JSON tests that hand-write transactions, the API and the wallet's own signing. Public keys grow as well (ML-DSA public keys are over a kilobyte); that figure is not recorded here because it was not checked.

Timing: waiting has no real risk on this devnet (no real money, the chain can be restarted). The risk begins with a public chain that has no way to change scheme, so the door, the suite field (inside the signed bytes) and the address derivation are to be fixed in the **protocol 4 format**, before the chain is public.

Not decided here: which post-quantum suite, the address length, key and signature serialization for non-zero suites, wallet key storage for large keys, and any hybrid scheme.

---

## Slice 6: finality enforced on block acceptance (protocol 4)

Status: **done in `Chain` (in memory)**, see `docs/DESIGN-CONSENSUS.md` Slice 6 notes. A chain with a validator set accepts only protocol-4 blocks that carry a valid 3-of-4 certificate for their parent; `truncate_to` cannot cut below the finalized height; `finalize_tip` takes the tip's own certificate; local production goes through the same gate; protocol 3 is unchanged.

NOT done / needs a decision before any protocol-4 node runs for real:
1. ~~The validator set is not bound into the genesis commitment~~ — **done in Slice 6b, below.**
2. `taznode` does not use any of this yet (no flag sets a validator set); the serve loop, `net.cpp` and `fork.cpp` are untouched.
3. A mutation that removes the explicit `protocol_version == 4` check in `Chain::verify` survives: the same refusal also happens inside `validate_protocol4_block_metadata`. It is deliberate defence in depth, not an untested rule.

---

## Slice 6b: the validator set is bound into the genesis commitment and the chain file

Status: **done** (touches `src/persist.cpp` and `src/export.cpp`, as announced).

- **New genesis domain `TAZVERA-GENESIS-V5`.** A chain with a validator set commits, after the two accounts: producer count (0 allowed), the producers, the slot length (0 = off), and the 32-byte validator-set hash. A chain without a set keeps its V2/V3/V4 value byte for byte. A node that does not know V5 computes another value and refuses the chain.
- **Chain file key `genesis_validators`:** exactly four public keys (hex), strictly ascending by address. The set's hash does not depend on listing order, so the loader insists on one spelling. Addresses are derived from the keys; voting power is 1. The loader builds the set before it compares `genesis_commitment`, the optional pin, and block 0, and before it replays blocks, so every certificate in the file is checked against the right set. An old build rejects the unknown key (fail closed).
- `Chain::set_validator_set` now recomputes block 0's commitment (only allowed before the first block, as before). `save_chain_json` no longer refuses protocol-4 chains; the exporter writes `genesis_validators`.
- A protocol-3 file has no such key; adding one to it changes the commitment and is refused.
- Test change disclosed: `test_chain_finality.cpp` section 8 used to assert that saving a protocol-4 chain is refused (the Slice 6 stop-gap). It now asserts the save/load roundtrip. The tamper and malformed-file checks are in the new `test_chain_genesis_validators.cpp`.
- Mutation results: V5 domain unused → survives (the layout and set hash already differ from V2–V4, equivalent for the tests); key-count check in the loader → survives (`validate_validator_set` checks the count too, defence in depth); all other mutations (hash not committed, block 0 left stale, order check, commitment compare, exporter drops the set) are killed.

Still open: address length for protocol 4, how a node is given its set at start-up (`taznode` flag), and the key/signature suite fields (see the PQC section).

---

## taznode `--validators` (protocol-4 genesis from the command line)

Status: **done**, taznode only (`tools/taznode/main.cpp`); `net.cpp`, `auth.cpp`, `hello.cpp`, TLS, wallet untouched.

- `taznode --chain f.json --init-genesis A:n --init-genesis B:n --validators k1,k2,k3,k4` makes a protocol-4 chain: exactly four distinct 64-hex public keys, in any order (stored sorted by address, the one spelling the file loader accepts). The printed genesis commitment is the V5 one and includes the set (`validators=4` in the output). Without the flag nothing changes.
- A node that loads a protocol-4 chain prints `validators=4 finalized=<height>` in its `loaded` line. It refuses `--transfer`, `--register-asset`, `--transfer-asset` and `--produce-every` on such a chain (exit 3, chain file untouched): there is no consensus loop in this build to make the certificate every block needs. `--serve` without producing, and reading, still work.
- The consensus loop in `taznode`, the address length for protocol 4 and how a validator's key reaches the node are decided below (section "Consensus loop in taznode").

---

## Finality of the tip across a restart (found by the protocol-4 simulation)

Status: **open, not fixed here.** `tests/test_chain_p4_simulation.cpp` (seeded random runs of a protocol-4 chain) showed it.

- A block is final in two ways: it is the PARENT of the tip (the tip carries its certificate), or `Chain::finalize_tip(cert)` was given the tip's own certificate. The second is held only in memory (`tip_certificate_`); the chain file does not store it.
- So after save and load, a tip that had been made final falls back to "final up to its parent". The finalized height goes one block DOWN across a restart, and `truncate_to` could then cut that one block (a fork-switch or a rollback request would be accepted where it was refused before the restart).
- Not a way to forge finality (the reloaded chain is never stronger, and every block's certificate is still re-verified on load). It is a weaker guarantee exactly where a validator has just committed. The durable safety store (`consensus_safety`) does record the committed block hash, so the node-level runtime can close this when it exists.
- Options: (a) store the tip certificate in the chain file (new optional key, loader checks it against the tip), (b) make the consensus runtime re-apply `finalize_tip` from the durable record at start-up, (c) accept it as is and say so. Recommended: (b) together with the consensus loop, because (a) changes the file format for one block of difference. The simulation pins today's behaviour and must be updated together with whichever option is chosen.

---

## Key file hardening (found while auditing the persisted files)

Status: **done** in `tools/taznode/main.cpp`; `net.cpp`, `auth.cpp`, `hello.cpp`, TLS, wallet, `persist.cpp`, `export.cpp` untouched.

- `taznode --new-key` wrote the private seed with the default file mode (0644 under a usual umask), so other users of the machine could read it, and it only checked for an existing file by trying to open it, so a dangling symlink at the path was followed and the seed written through it. Now (POSIX): created with `O_EXCL | O_NOFOLLOW`, mode 0600 from the first byte, fsync; an existing file or any link at the path is refused. Windows keeps the old behaviour with an explicit existence check (a Windows file has an ACL, not a mode).
- Reading a key file: a file larger than 4096 bytes is refused before reading; a key file readable by group or others is still used but a warning names the file and says `chmod 600`. It is a warning and not a refusal so that devnet keys made by earlier versions keep working. **Decision for the owner:** make the warning a refusal before the chain is public? (Recommended: yes, with an explicit override flag.)
- Existing key files made by earlier versions are still world-readable; the warning tells the operator. Nothing rewrites them.


---

## Consensus loop in taznode (`--serve` on a protocol-4 chain)

Status: **added**; `src/consensus_runtime.cpp` (no sockets), `tools/taznode/main.cpp`, `net.hpp` (message types 12 and 13, `kMaxConsensusProposalBytes`), `net.cpp` (`listen_on` gets an optional `reuse_address`, default off). `hello.cpp`, `auth.cpp`, TLS, wallet, `persist.cpp` and `export.cpp` are NOT touched. Protocol-3 behaviour is unchanged: every consensus option is refused on a chain without a validator set, and a plain `--serve` prints nothing about consensus.

Decisions taken (from the owner, 2026-12-14):
- **Key file readable by others:** stays a warning for now; a refusal with an override flag before the chain is public (still to do, tracked in the key-file section above).
- **Protocol-4 addresses stay 20 bytes.** Long post-quantum-signature addresses come later, with their own type.
- **A validator's signing key reaches the node only through `--identity` (or `--key-file`), never through the chain file.** The chain file holds only the public set. In this build the seat is found by `--identity`; `--key-file` is not used for consensus.

How it works, and what was chosen where nothing was specified:
- A `--serve` node whose `--identity` key is one of the four validators runs the loop. The set comes from the chain file, the seat from the key, the anti-double-sign record is `<chain file>.consensus` (`--consensus-state` to move it). Never delete that file while the chain lives.
- Peers are dialled with `--consensus-peer ADDR:PORT` (repeatable). One connection carries both directions (after sync and relay: connector sends, then accepter sends, each ending with an empty type-13 message), so **list each pair on one side only**: two nodes dialling each other at the same moment wait on each other for up to the 3-second dial deadline.
- Peer identity is the key proven by the handshake on that connection; only a proven validator takes part. A vote may be relayed by another validator (as in #177). **A proposal counts as the proposal only when the proposer itself sent it** (proposals are not signed yet, so a relayed block is stored as data but never treated as the proposal). Consequence: a validator not connected to the round's proposer waits for the timeout and prevotes nil. Signed proposals are the fix and are open.
- **Proposer rule: validator index `(height - 1 + round) mod 4`** over the address-sorted set: a simple rotation, not the F7 slot rule and not CometBFT's weighted rule. Open: replace it when the design settles.
- **No transactions in these blocks yet:** the proposer makes empty blocks (`taznode`'s pool is not connected to consensus). `--transfer`, `--produce-every` etc. are still refused on a protocol-4 chain.
- **Re-proposal of a locked block** is supported (the proposer re-sends the body it holds), but the proposal message does not carry a `valid_round`; the receiver derives it from its own state. Safety rests on the locks and the safety record, not on that field.
- **Round skipping is not implemented:** a validator that lags a round catches up by its own timeouts (3 s x 2^round per phase, `--consensus-timeout-ms`), not by seeing higher-round votes. Liveness under repeated bad luck is slower than CometBFT's; safety is unaffected.
- **Order of durability:** a vote is written to the safety record before it is sent; the commit is marked in the record BEFORE the block is added to the chain and the chain file is written. A crash between the two can only lose work; the node comes back at the recorded height, takes the block by sync and the tip's certificate from a peer.
- **The tip-finality gap above (finalized height one lower after a restart)** is closed at run time, not in the file: a restarted validator gets the certificate of its tip re-sent by its peers (they always include their newest certificate) and calls `finalize_tip`. Until then it does not propose. Option (a) (store it in the file) stays open.
- **Rate limits:** a consensus node is dialled several times a second, so it uses its own bounded budgets (600 connection attempts per minute per source address and per proven key) instead of the 12 and 4 per minute of anonymous peers. The consequence is a weaker flood limit on a consensus node's port before the handshake.
- `--consensus-*` cannot be combined with TLS yet (TLS files are not touched here).
- `listen_on` can set `SO_REUSEADDR` (POSIX only, never on Windows); only a consensus node asks for it, so a killed validator can restart on its port at once. It was a real obstacle: without it the restart test could not bind its old port for about a minute.

---

## Coin identity — decided

Status: **decided for the Tazvera Chain.** This identifies the native coin of this independent chain; it is not the old Shardeum token.

1. **Name and symbol:** Tazvera (TZV).
2. **Decimal places:** 6. One TZV is 1,000,000 utzv; the smallest representable amount is 0.000001 TZV (1 utzv).
3. **Reason for 6 decimals:** chain amounts are counted as an unsigned 64-bit integer (`Amount = uint64_t`). With 18 decimal places, the maximum `uint64_t` amount would represent only about 18.446744073709551615 whole coins, so the total supply could not exceed about 18.4 coins. With 6 decimal places, the integer range allows approximately 18.4 trillion whole TZV.
4. **Total supply:** not decided. The maximum representable amount is a technical limit, not a chosen total supply. The economic total supply remains an open question.
5. **Earlier Shardeum tokens:** the TZV and TZT tokens previously discussed for Shardeum were never published, are held by nobody, and had no money invested in them. They are therefore abandoned; the name TZV is now used for the native coin of this independent Tazvera Chain.
6. **Explicit distinction:** this Tazvera Chain TZV is **not** the old Shardeum TZV token. It is a separate native coin of this independent chain.


---

## RWA controls checklist (received 2026-12-21) — sorted against what exists and what the owner decided

Status: **not decided; nothing here is built.** A generic RWA-token checklist (transfer gate, freeze, revoke, allowlist, lock-up, attestation) was
sent for review. It was sorted against the code and the owner's decision of 2026-12-19 (hash only on chain, no legal title, no sale/escrow/approval
now, no new transaction kinds).

**Already true on the chain (code + test):**
- Current owner per asset; `doc_hash` stored at registration (`tests/test_asset_registry.cpp`, `tests/test_asset_transfer.cpp`).
- Guardian recovery: M-of-N guardian votes, vote expiry (1000 blocks), 300-block delay, owner/veto cancel, guardian changes delayed 500 blocks and
  discarded if a recovery is agreed (`GUARDIAN_RECOVERY_STATUS.md`).
- A recovery moves the balance **and every asset** in one step; if the target cannot hold the funds, nothing moves (`tests/test_recovery_assets.cpp`).

**Needs a new transaction kind or new state — only if the owner decides it:** asset-level and holder-level freeze, revoke (with reason, authority,
appeal), allowlist/eligibility, lock-up and quantity limits, document-version and hash-algorithm fields, ownership history as chain state (today the
history is the blocks themselves), issuer-signed attestations with expiry. Each of these changes the state root and the transaction format, so each
needs its own decision, protocol-version bump and tests.

**Stays off chain (agrees with the earlier decision):** KYC/AML and sanctions, legal title and contracts, valuation/custody/audit, PII and document
files, dispute handling. Only a hash or a signed, expiring attestation may reach the chain.

**One rule to keep when any gate is added:** guardian recovery changes the owner, so a freeze, revoke or eligibility rule must also stop a recovery to
an ineligible address. Today there are no such gates, so there is nothing to bypass; the test for it must be written together with the first gate,
not after. Build order if the owner decides yes: the transfer/freeze/revoke state machine first, then recovery through the same owner-change hook,
then combined failure tests.

**Not in the checklist and not decided:** the recovery-time failure cases it lists that depend on contract upgrades or an emergency-admin key do not
apply (the chain has no upgradeable contracts and no admin key).

## Retired address after a recovery (PR #214, by the other agent, open, not mergeable as it is) — not decided

Status: **not decided; nothing from #214 is on `main`.** After a recovery the old address is emptied, but today its old key can still sign and money can still
be sent to it. #214 closes that with a `retired_` set in the state. Review of that patch (2026-12-25):

- It changes consensus rules and the state root of every chain that has used a recovery. That needs a protocol-version bump, and the standing rule is
  that the version stays 3 on the devnet. So the owner must decide: bump to 4, or reset the devnet chains and keep 3.
- `demo_recovery_chain.json` no longer loads (state-root mismatch), so the demo chain must be regenerated, and the persist tests must pass again. CI on #214 is red for this reason.
- **A real gap in the patch:** a held (delayed) transfer from address A is released later. If its receiver became retired in the meantime, the funds are
  refunded to `h.from`. When A itself was retired by a recovery, the refund lands on a retired address and can never be spent (every transaction from it is refused).
  The refund needs a rule: send it to the address A was recovered to, or keep a refund path that is exempt from the retired check. Needs a test written with the fix.
- The patch changes the expected error in `t6b_after_the_recovery_the_old_key_has_nothing` from "only the owner may transfer this asset" to the new message. That
  is correct (the retired check now comes first) but the old message is no longer tested anywhere; check that another test still covers it.
- Not run against the full suite by its author.

Until the owner decides, #214 stays open and untouched.

## A veto key must accept before it has power (PR #219 finished by Claude) — decided by the owner's patch, consequences recorded here

What changed: a veto key named in `SetGuardians` is stored as an offer (`veto_offer`) and has no power until it signs `AcceptVeto` (kind 8).
`AcceptVeto` is refused unless that account offered exactly this key, and refused while a recovery is waiting. A recovery clears an open offer.
The open offers are part of the state root (only when there is at least one, so chains without offers keep their root).

Consequences the owner should know:
- **Protocol version stays 3** (devnet rule). This is a consensus change: a chain that already contains a veto key and a veto cancel without an `AcceptVeto` no longer replays.
  The committed demo chains and the generated test chains were regenerated. Any devnet chain you saved earlier with a veto key must be recreated.
- **The veto key needs money.** `AcceptVeto` pays the normal fee from the veto key's own address, so a key that holds nothing cannot accept
  (tested: it is refused with "insufficient balance" until it is funded). Until it accepts, the owner's own key can still cancel a recovery.
- **taznode has no command to send `AcceptVeto` yet**, and the wallet does not offer it. Today it can only be sent as a signed transaction by a program.
- Not decided: whether a veto key should be allowed to accept for free, and whether to add the node command and a wallet screen. Both are separate pieces of work.
