# Tazvera Chain — architecture, part 33 of 100: the node core request queue

This is the thirty-third of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 13 described the single-file node program as it runs now; part 34 covers
the block-sync and relay exchanges that are being split into network and chain units. This
part is the room called "the core request queue": the bounded meeting point between future
peer threads and the core thread.

## Status: foundation only

The queue is built and tested as node-threading step 1, but it is not wired into the serve
loop yet. The node still accepts and handles one peer at a time in `tools/taznode/main.cpp`,
and a repository search finds no callers of `CoreRequestQueue` outside
`include/taz/node_core_queue.hpp`, `src/node_core_queue.cpp`, the CMake target and
`tests/test_node_core_queue.cpp`. The comment at the top of the header says the same thing:
peer threads start posting here in later steps, and the serve loop is unchanged.

The design it prepares for is one core thread that never touches a socket. Peer work (inbound
and outbound) runs on peer threads; the core (consensus ticks and messages, block checks and
apply, chain save, mempool changes, peer budgets, served/failed counting and the exit code)
stays on one thread. The queue is where a peer thread asks the core for a result and waits
for the one reply.

| File | Lines | What it is |
|---|---|---|
| `include/taz/node_core_queue.hpp` | 128 | request structs, `CoreRequest`, `CoreRequestKind`, `CoreRequestQueue`, `CoreRequestHandler`, `drain_core_requests()` |
| `src/node_core_queue.cpp` | 94 | queue implementation, close/rejection logic, kind mapping, drain loop |
| `tests/test_node_core_queue.cpp` | 234 | the unit tests |

## The seven requests

Each request struct carries the data it needs and the `std::promise` its single reply comes
back on. `CoreRequest` is a `std::variant` of the seven, and `core_request_kind()` maps each
alternative to a `CoreRequestKind` value.

| Request struct | Kind | Payload | Reply |
|---|---|---|---|
| `CoreHelloRequest` | `Hello` | none | `Hello` |
| `CoreAdmitRequest` | `Admit` | `PubKey peer` (zero when anonymous), `std::string peer_id` (hex address, empty when anonymous) | `bool` (true = admitted) |
| `CoreBlocksAfterRequest` | `BlocksAfter` | `std::uint64_t height` | `std::vector<Block>` (one bounded batch) |
| `CoreApplyBlocksRequest` | `ApplyBlocks` | `std::vector<Block> batch` | `bool` (true = every block accepted and saved) |
| `CoreConsensusInRequest` | `ConsensusIn` | `ConsensusWireMessage message` (type + payload as it arrived), `PubKey peer` (authenticated peer key) | `bool` (true = used, or harmlessly old/known) |
| `CoreConsensusOutboxRequest` | `ConsensusOutbox` | none | `std::vector<ConsensusWireMessage>` |
| `CoreFinishedRequest` | `Finished` | `bool ok` (true = served peer, false = refused/failed) | `void` |

The structs are data-only: they do not execute the operations. A `CoreRequestHandler` is a
`std::function<void(CoreRequest&)>` supplied by the core; it runs the requested core
operation and fulfils the promise. The core may take the chain and pool locks inside the
handler because the queue mutex is never held across it.

## Queue semantics

`CoreRequestQueue` is constructed with a fixed capacity and is non-copyable and
non-movable. It holds a `std::deque<CoreRequest>`, a mutex that guards only `closed_` and
the deque, and a condition variable.

- **`post(CoreRequest)`** takes the queue mutex, returns `false` when the queue is closed or
  `queue_.size() >= capacity_`, otherwise appends and calls `notify_one()`. It never blocks
  and never drops a request silently; the caller is expected to refuse the connection with a
  logged reason when it returns `false`. A capacity of zero therefore refuses every post.
- **`wait(deadline)`** takes the mutex and waits until the deadline for `closed_` or a
  non-empty queue. If the queue is empty it returns `std::nullopt` (deadline passed, or
  closed with nothing queued). Otherwise it moves the front request out, pops it, and
  returns it after releasing the mutex. Order is FIFO.
- **`close()`** is idempotent. Under the mutex it sets `closed_` and swaps the queued
  requests into a local deque; outside the mutex it calls `set_exception(std::runtime_error("the core request queue is closed"))`
  on each queued request's promise (ignoring `std::future_error` if it was already fulfilled
  or refused), then notifies all waiters. It does not invoke the queue mutex while rejecting
  replies.
- **`closed()`, `size()`, `capacity()`** report state; the first two take the mutex,
  `capacity()` returns the constant. After `close()`, `post()` returns `false` and `wait()`
  returns `nullopt`.
- **`drain_core_requests(queue, handler, deadline)`** is the core's only wait on the queue.
  It loops while `steady_clock::now() < deadline`: calls `wait(deadline)`, stops on
  `nullopt`, otherwise calls `handler(*request)` and increments a served counter. It
  returns the number served. The deadline is the next consensus timer; the loop never waits
  past it.

The queue mutex is released before the handler runs, so a handler may take the chain/pool
locks or re-enter the queue without deadlocking. `close()` also refuses queued requests
outside the mutex.

## Tests

`tests/test_node_core_queue.cpp` is a unit test with six cases:

| Case | Checks |
|---|---|
| `test_fifo_and_wait_timeout` | capacity/size/closed, FIFO order of two requests, `wait()` returns at its deadline and not before |
| `test_full_queue_refuses` | a full queue refuses the next `post()` without changing its size; draining makes room again |
| `test_every_request_round_trips_its_reply` | all seven request types post, drain through a handler, and deliver their reply values (including false admit, batch, outbox and void reply) |
| `test_close_refuses_queued_and_wakes_waiters` | a queued request's future throws after close; closed queue refuses post and wait; close is idempotent; a thread blocked in `wait()` wakes on close |
| `test_kind_covers_every_request` | every variant maps to the expected `CoreRequestKind` |
| `test_handler_may_take_other_locks` | the handler can call `queue.size()` while serving; the queue mutex is not held |

The test prints `node core queue tests: all passed` on success, matching the CTest
`PASS_REGULAR_EXPRESSION`. No process-level test exercises the queue because the node does
not use it yet.

## Boundaries and observations

- **The queue is not the node's behaviour yet.** The serve loop remains single-peer and
  single-threaded; this component adds no concurrency to `taznode` and changes no wire
  message, chain rule, exit code or log line. Part 34's split functions are likewise prepared
  units that the existing loop still calls inline.
- **Every request gets exactly one reply.** Requests carry `std::promise`; there is no
  fire-and-forget variant. Shutdown is explicit through `close()`, which guarantees a waiter
  gets an exception rather than hanging.
- **Capacity is chosen by the caller, not defaulted.** The constructor takes the capacity;
  the node wiring will choose it later. A full queue is an explicit refusal, not a backlog
  that grows without bound.
- **The handler owns fulfilment.** `drain_core_requests()` does not inspect or fulfil
  promises; if a handler returns without fulfilling its promise, the waiting peer thread
  remains waiting. The design places that responsibility in the core handler.
- **The queue does not wrap the split sync/relay units yet.** Part 34 describes the
  network/chain split inside `tools/taznode/main.cpp` and `tx_relay.cpp`; connecting those
  units to this queue is a later step.

The request shapes, queue rules, rejection message, drain loop and test cases above are
taken from `include/taz/node_core_queue.hpp`, `src/node_core_queue.cpp`,
`tests/test_node_core_queue.cpp` and `CMakeLists.txt` at commit `cbd20fa` (on this branch's
history through `main`). Anything not exercised by the named tests is marked not verified
rather than assumed.
