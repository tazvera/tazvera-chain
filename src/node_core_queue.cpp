#include "taz/node_core_queue.hpp"

#include <stdexcept>
#include <type_traits>
#include <utility>

namespace taz {
namespace {

// Refuse one request's reply so a peer thread waiting on it wakes with an error instead of hanging at shutdown.
template <typename T>
void reject_one(T& request) {
    try {
        request.reply.set_exception(std::make_exception_ptr(std::runtime_error("the core request queue is closed")));
    } catch (const std::future_error&) {
        // Already fulfilled or already refused; there is nothing to do.
    }
}

void reject_core_request(CoreRequest& request) {
    std::visit([](auto& r) { reject_one(r); }, request);
}

}  // namespace

CoreRequestKind core_request_kind(const CoreRequest& request) noexcept {
    return std::visit([](const auto& r) -> CoreRequestKind {
        using T = std::decay_t<decltype(r)>;
        if constexpr (std::is_same_v<T, CoreHelloRequest>) return CoreRequestKind::Hello;
        else if constexpr (std::is_same_v<T, CoreAdmitRequest>) return CoreRequestKind::Admit;
        else if constexpr (std::is_same_v<T, CoreBlocksAfterRequest>) return CoreRequestKind::BlocksAfter;
        else if constexpr (std::is_same_v<T, CoreApplyBlocksRequest>) return CoreRequestKind::ApplyBlocks;
        else if constexpr (std::is_same_v<T, CoreConsensusInRequest>) return CoreRequestKind::ConsensusIn;
        else if constexpr (std::is_same_v<T, CoreConsensusOutboxRequest>) return CoreRequestKind::ConsensusOutbox;
        else if constexpr (std::is_same_v<T, CoreFinishedRequest>) return CoreRequestKind::Finished;
        else if constexpr (std::is_same_v<T, CoreOurTipRequest>) return CoreRequestKind::OurTip;
        else if constexpr (std::is_same_v<T, CoreResolveForkRequest>) return CoreRequestKind::ResolveFork;
        else if constexpr (std::is_same_v<T, CoreApplyTxRelayRequest>) return CoreRequestKind::ApplyTxRelay;
        else return CoreRequestKind::PendingTx;
    }, request);
}

CoreRequestQueue::CoreRequestQueue(std::size_t capacity) : capacity_(capacity) {}

bool CoreRequestQueue::post(CoreRequest request) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (closed_ || queue_.size() >= capacity_) return false;   // full or closed: the caller refuses and logs
    queue_.push_back(std::move(request));
    cv_.notify_one();
    return true;
}

std::optional<CoreRequest> CoreRequestQueue::wait(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> guard(mutex_);
    cv_.wait_until(guard, deadline, [this] { return closed_ || !queue_.empty(); });
    if (queue_.empty()) return std::nullopt;                   // deadline passed, or closed with nothing queued
    CoreRequest request = std::move(queue_.front());
    queue_.pop_front();
    return request;                                            // mutex released on return: serving never holds it
}

void CoreRequestQueue::close() {
    std::deque<CoreRequest> queued;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (closed_) return;                                   // idempotent
        closed_ = true;
        queued.swap(queue_);                                   // take everything still waiting
    }
    for (auto& request : queued) reject_core_request(request); // refuse outside the mutex: push/pop only
    cv_.notify_all();
}

bool CoreRequestQueue::closed() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return closed_;
}

std::size_t CoreRequestQueue::size() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return queue_.size();
}

std::size_t CoreRequestQueue::capacity() const { return capacity_; }

std::size_t drain_core_requests(CoreRequestQueue& queue, const CoreRequestHandler& handler,
                                std::chrono::steady_clock::time_point deadline) {
    std::size_t served = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        auto request = queue.wait(deadline);                   // waits only until the deadline, as the design requires
        if (!request) break;                                   // the timer fired or the queue closed
        handler(*request);
        ++served;
    }
    return served;
}

}  // namespace taz