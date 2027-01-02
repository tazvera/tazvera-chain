#pragma once
// The core request queue (node threading, step 1).
//
// The node is being split so the single core thread never touches a socket. Peer work (inbound and outbound)
// runs on peer threads; the core (consensus ticks and messages, block checks and apply, chain save, mempool
// changes, peer budgets, served/failed counting, exit code) runs on one thread. They meet here: a peer thread
// posts a request into a bounded queue and waits on the reply it carries; the core drains the queue between
// consensus ticks.
//
// Rules this component encodes (DESIGN-NODE-THREADS):
//   - every request carries a reply (std::promise); nothing is dropped silently;
//   - the queue is bounded; when it is full post() returns false so the caller refuses the connection with a
//     logged reason;
//   - the queue mutex does push/pop only and is never held while a request is being served, so serving may take
//     the chain/pool locks without ever holding the queue mutex with another lock;
//   - the core waits on the queue only until the next consensus timer (drain_core_requests takes that deadline);
//   - close() refuses every request still queued, so no peer thread is left waiting on a reply at shutdown.
//
// This is the foundation only: the serve loop still runs exactly as before. Peer threads start posting here in
// the later steps.
#include "taz/block.hpp"
#include "taz/consensus_runtime.hpp"
#include "taz/crypto.hpp"
#include "taz/hello.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <optional>
#include <future>
#include <variant>
#include <vector>

namespace taz {

// ---- the requests a peer thread can make of the core ----------------------------------------------
// Each carries the data it needs and the std::promise its one reply comes back on.

struct CoreHelloRequest {                 // hello(): the hello this node sends a fresh peer
    std::promise<Hello> reply;
};

struct CoreAdmitRequest {                 // admit(peer identity): may this proved peer sync from us?
    PubKey peer{};                        // the key the peer proved on this connection; all zero when anonymous
    std::string peer_id;                  // hex address of that key, empty when anonymous (budget key)
    std::promise<bool> reply;             // true = admitted; false = refuse (the core logs why)
};

struct CoreBlocksAfterRequest {           // blocks_after(height): one bounded batch to send a peer
    std::uint64_t height{0};              // send the blocks after this height
    std::promise<std::vector<Block>> reply;   // a copy of at most one bounded batch
};

struct CoreApplyBlocksRequest {           // apply_blocks(batch): a peer sent us these blocks
    std::vector<Block> batch;
    std::promise<bool> reply;             // true = every block was accepted and saved
};

struct CoreConsensusInRequest {           // consensus_in(message, peer key): one consensus message from a peer
    ConsensusWireMessage message;         // type + payload, exactly as it arrived on the wire
    PubKey peer{};                        // the authenticated peer key it is attributed to
    std::promise<bool> reply;             // true = used, or harmlessly old/already known
};

struct CoreConsensusOutboxRequest {       // consensus_outbox(): what this node should tell a peer
    std::promise<std::vector<ConsensusWireMessage>> reply;   // a copy of the runtime outbox
};

struct CoreFinishedRequest {              // finished(ok): the peer exchange is over; count it
    bool ok{false};                       // true = a served peer, false = a refused/failed one
    std::promise<void> reply;
};

using CoreRequest = std::variant<CoreHelloRequest, CoreAdmitRequest, CoreBlocksAfterRequest,
                                 CoreApplyBlocksRequest, CoreConsensusInRequest,
                                 CoreConsensusOutboxRequest, CoreFinishedRequest>;

enum class CoreRequestKind { Hello, Admit, BlocksAfter, ApplyBlocks, ConsensusIn, ConsensusOutbox, Finished };
CoreRequestKind core_request_kind(const CoreRequest& request) noexcept;

// Serves one request: runs the core operation it asks for and fulfils its reply. The core supplies this; it may
// take the chain/pool locks because the queue mutex is never held across it.
using CoreRequestHandler = std::function<void(CoreRequest&)>;

// ---- the bounded queue ------------------------------------------------------------------------------

class CoreRequestQueue {
public:
    explicit CoreRequestQueue(std::size_t capacity);

    CoreRequestQueue(const CoreRequestQueue&) = delete;
    CoreRequestQueue& operator=(const CoreRequestQueue&) = delete;

    // Push only. False when the queue is full or it is closed: the caller must refuse the connection and log why.
    // Takes the queue mutex and nothing else.
    bool post(CoreRequest request);

    // Pop only. Blocks until a request is available, the queue is closed, or `deadline` passes; returns
    // std::nullopt then. The queue mutex is released while waiting and is never held when the request is
    // returned, so the caller serves it without holding the queue mutex.
    std::optional<CoreRequest> wait(std::chrono::steady_clock::time_point deadline);

    // Shutdown: refuse every request still queued (their replies throw), wake everyone waiting, and make post()
    // and wait() fail from now on. Idempotent.
    void close();

    bool closed() const;
    std::size_t size() const;
    std::size_t capacity() const;

private:
    std::size_t capacity_;
    bool closed_{false};
    mutable std::mutex mutex_;                 // guards closed_ and queue_ only: push/pop
    std::condition_variable cv_;
    std::deque<CoreRequest> queue_;
};

// The core's drain: serve requests until `deadline` (the next consensus timer) or the queue closes, handing each
// to `handler`. Returns how many were served. This is the only place the core waits on the queue, and only until
// the deadline, exactly as the design requires.
std::size_t drain_core_requests(CoreRequestQueue& queue, const CoreRequestHandler& handler,
                                std::chrono::steady_clock::time_point deadline);

}  // namespace taz