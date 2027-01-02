// Unit tests for the core request queue (node threading, step 1).
//
// The queue is the meeting point between peer threads and the core thread. These tests pin the behaviour the
// design depends on: bounded with a refusal when full, FIFO, a reply per request, a drain that waits only until
// a deadline, and a close that refuses every queued request so no peer thread is left waiting. Nothing here
// touches the serve loop; this is the foundation the later steps wire peer threads into.
#include "taz/node_core_queue.hpp"

#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <type_traits>
#include <variant>

using namespace taz;
using namespace std::chrono_literals;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

std::chrono::steady_clock::time_point soon() { return std::chrono::steady_clock::now() + 1s; }
std::chrono::steady_clock::time_point in_ms(long ms) { return std::chrono::steady_clock::now() + std::chrono::milliseconds(ms); }

// Serves every request kind with a recognizable reply, so a test can check each promise came back.
CoreRequestHandler echoing_handler() {
    return [](CoreRequest& request) {
        std::visit([](auto& r) {
            using T = std::decay_t<decltype(r)>;
            if constexpr (std::is_same_v<T, CoreHelloRequest>) {
                Hello hello;
                hello.chain_id = "chain-from-core";
                hello.best_height = 4242;
                r.reply.set_value(std::move(hello));
            } else if constexpr (std::is_same_v<T, CoreAdmitRequest>) {
                r.reply.set_value(CoreAdmitResult{r.peer_id == "admit-me",
                                                  r.peer_id == "admit-me" ? std::string{} : std::string("not allowed")});
            } else if constexpr (std::is_same_v<T, CoreBlocksAfterRequest>) {
                std::vector<Block> batch;
                Block block;
                block.height = r.height + 1;
                batch.push_back(std::move(block));
                r.reply.set_value(std::move(batch));
            } else if constexpr (std::is_same_v<T, CoreApplyBlocksRequest>) {
                r.reply.set_value(!r.batch.empty());
            } else if constexpr (std::is_same_v<T, CoreConsensusInRequest>) {
                r.reply.set_value(r.message.type != 0 && r.message.type != 255);
            } else if constexpr (std::is_same_v<T, CoreConsensusOutboxRequest>) {
                std::vector<ConsensusWireMessage> out;
                ConsensusWireMessage message;
                message.type = 7;
                message.payload = "outbox-payload";
                out.push_back(std::move(message));
                r.reply.set_value(std::move(out));
            } else if constexpr (std::is_same_v<T, CoreOurTipRequest>) {
                Block tip;
                tip.height = 77;
                r.reply.set_value(std::move(tip));
            } else if constexpr (std::is_same_v<T, CoreResolveForkRequest>) {
                r.reply.set_value(!r.payload.empty());
            } else if constexpr (std::is_same_v<T, CoreApplyTxRelayRequest>) {
                TxRelayStats relay_stats;
                relay_stats.accepted = r.transactions.size();
                r.reply.set_value(relay_stats);
            } else if constexpr (std::is_same_v<T, CorePendingTxRequest>) {
                std::vector<Transaction> pending;
                pending.push_back(Transaction{});
                r.reply.set_value(std::move(pending));
            } else {
                r.reply.set_value();   // CoreFinishedRequest
            }
        }, request);
    };
}

void test_fifo_and_wait_timeout() {
    CoreRequestQueue queue(4);
    CHECK(queue.capacity() == 4);
    CHECK(queue.size() == 0);
    CHECK(!queue.closed());

    CoreBlocksAfterRequest first;  first.height = 100;
    CoreBlocksAfterRequest second; second.height = 200;
    CHECK(queue.post(std::move(first)));
    CHECK(queue.post(std::move(second)));
    CHECK(queue.size() == 2);

    auto a = queue.wait(soon());
    CHECK(a.has_value());
    CHECK(core_request_kind(*a) == CoreRequestKind::BlocksAfter);
    CHECK(std::get<CoreBlocksAfterRequest>(*a).height == 100u);
    auto b = queue.wait(soon());
    CHECK(b.has_value());
    CHECK(std::get<CoreBlocksAfterRequest>(*b).height == 200u);
    CHECK(queue.size() == 0);

    // Nothing queued: wait returns at the deadline, not before, and not at all after it.
    auto start = std::chrono::steady_clock::now();
    CHECK(!queue.wait(in_ms(60)).has_value());
    CHECK(std::chrono::steady_clock::now() - start >= 50ms);
}

void test_full_queue_refuses() {
    CoreRequestQueue queue(2);
    CoreHelloRequest h1;
    CoreHelloRequest h2;
    CHECK(queue.post(std::move(h1)));
    CHECK(queue.post(std::move(h2)));
    CHECK(queue.size() == 2);
    // Full: the third post is refused so the caller can refuse the connection and log why.
    CoreHelloRequest h3;
    CHECK(!queue.post(std::move(h3)));
    CHECK(queue.size() == 2);
    // Draining one slot makes room again.
    auto popped = queue.wait(soon());
    CHECK(popped.has_value());
    CHECK(core_request_kind(*popped) == CoreRequestKind::Hello);
    CoreHelloRequest h4;
    CHECK(queue.post(std::move(h4)));
}

void test_every_request_round_trips_its_reply() {
    CoreRequestQueue queue(12);

    CoreHelloRequest hello;            auto hello_reply = hello.reply.get_future();
    CoreAdmitRequest admit;            admit.peer_id = "admit-me"; auto admit_reply = admit.reply.get_future();
    CoreAdmitRequest deny;             deny.peer_id = "someone-else"; auto deny_reply = deny.reply.get_future();
    CoreBlocksAfterRequest blocks;     blocks.height = 99; auto blocks_reply = blocks.reply.get_future();
    CoreApplyBlocksRequest apply;      apply.batch.push_back(Block{}); auto apply_reply = apply.reply.get_future();
    CoreConsensusInRequest cin;        cin.message.type = 7; cin.message.payload = "vote"; auto cin_reply = cin.reply.get_future();
    CoreConsensusOutboxRequest out;    auto outbox_reply = out.reply.get_future();
    CoreFinishedRequest done;          done.ok = true; auto done_reply = done.reply.get_future();
    CoreOurTipRequest tip;             auto tip_reply = tip.reply.get_future();
    CoreResolveForkRequest fork;       fork.payload = "their tip"; auto fork_reply = fork.reply.get_future();
    CoreApplyTxRelayRequest relay;     relay.transactions.push_back(Transaction{}); auto relay_reply = relay.reply.get_future();
    CorePendingTxRequest pending;      auto pending_reply = pending.reply.get_future();

    CHECK(queue.post(std::move(hello)));
    CHECK(queue.post(std::move(admit)));
    CHECK(queue.post(std::move(deny)));
    CHECK(queue.post(std::move(blocks)));
    CHECK(queue.post(std::move(apply)));
    CHECK(queue.post(std::move(cin)));
    CHECK(queue.post(std::move(out)));
    CHECK(queue.post(std::move(done)));
    CHECK(queue.post(std::move(tip)));
    CHECK(queue.post(std::move(fork)));
    CHECK(queue.post(std::move(relay)));
    CHECK(queue.post(std::move(pending)));

    std::size_t served = drain_core_requests(queue, echoing_handler(), in_ms(120));
    CHECK(served == 12);

    Hello hello_back = hello_reply.get();
    CHECK(hello_back.chain_id == "chain-from-core");
    CHECK(hello_back.best_height == 4242);
    const CoreAdmitResult admit_back = admit_reply.get();
    CHECK(admit_back.admitted);
    CHECK(admit_back.reason.empty());
    const CoreAdmitResult deny_back = deny_reply.get();
    CHECK(!deny_back.admitted);
    CHECK(deny_back.reason == "not allowed");
    auto batch = blocks_reply.get();
    CHECK(batch.size() == 1);
    CHECK(batch[0].height == 100u);
    CHECK(apply_reply.get());
    CHECK(cin_reply.get());
    auto outbox = outbox_reply.get();
    CHECK(outbox.size() == 1);
    CHECK(outbox[0].type == 7);
    CHECK(outbox[0].payload == "outbox-payload");
    done_reply.get();   // void reply: reaching here means it was fulfilled
    CHECK(tip_reply.get().height == 77);
    CHECK(fork_reply.get());
    CHECK(relay_reply.get().accepted == 1);
    auto pending_back = pending_reply.get();
    CHECK(pending_back.size() == 1);
}

void test_close_refuses_queued_and_wakes_waiters() {
    // A close refuses every request still queued: their futures throw instead of hanging.
    CoreRequestQueue queue(4);
    CoreHelloRequest queued;  auto queued_reply = queued.reply.get_future();
    CHECK(queue.post(std::move(queued)));
    queue.close();

    CHECK(queue.closed());
    CHECK(queue.size() == 0);
    bool refused = false;
    try {
        queued_reply.get();
    } catch (const std::exception&) {
        refused = true;
    }
    CHECK(refused);
    // After a close nothing new is accepted and no one waits.
    CoreHelloRequest later;
    CHECK(!queue.post(std::move(later)));
    CHECK(!queue.wait(in_ms(10)).has_value());
    queue.close();   // idempotent
    CHECK(queue.closed());

    // A peer thread already waiting for work on an empty queue is woken by the close, not left blocked
    // until its deadline.
    CoreRequestQueue idle(4);
    std::optional<CoreRequest> woken;
    std::thread waiter([&] { woken = idle.wait(in_ms(30000)); });
    std::this_thread::sleep_for(20ms);
    idle.close();
    waiter.join();
    CHECK(!woken.has_value());
    CHECK(idle.closed());
}

void test_kind_covers_every_request() {
    CoreHelloRequest hello;
    CoreAdmitRequest admit;
    CoreBlocksAfterRequest blocks;
    CoreApplyBlocksRequest apply;
    CoreConsensusInRequest cin;
    CoreConsensusOutboxRequest out;
    CoreFinishedRequest done;
    CoreOurTipRequest tip;
    CoreResolveForkRequest fork;
    CoreApplyTxRelayRequest relay;
    CorePendingTxRequest pending;
    CHECK(core_request_kind(CoreRequest{std::move(hello)}) == CoreRequestKind::Hello);
    CHECK(core_request_kind(CoreRequest{std::move(admit)}) == CoreRequestKind::Admit);
    CHECK(core_request_kind(CoreRequest{std::move(blocks)}) == CoreRequestKind::BlocksAfter);
    CHECK(core_request_kind(CoreRequest{std::move(apply)}) == CoreRequestKind::ApplyBlocks);
    CHECK(core_request_kind(CoreRequest{std::move(cin)}) == CoreRequestKind::ConsensusIn);
    CHECK(core_request_kind(CoreRequest{std::move(out)}) == CoreRequestKind::ConsensusOutbox);
    CHECK(core_request_kind(CoreRequest{std::move(done)}) == CoreRequestKind::Finished);
    CHECK(core_request_kind(CoreRequest{std::move(tip)}) == CoreRequestKind::OurTip);
    CHECK(core_request_kind(CoreRequest{std::move(fork)}) == CoreRequestKind::ResolveFork);
    CHECK(core_request_kind(CoreRequest{std::move(relay)}) == CoreRequestKind::ApplyTxRelay);
    CHECK(core_request_kind(CoreRequest{std::move(pending)}) == CoreRequestKind::PendingTx);
}

void test_handler_may_take_other_locks() {
    // The queue mutex is released before the handler runs, so serving may take another lock (the chain/pool
    // locks in the real core) without ever holding the queue mutex with it. If the handler still held the queue
    // mutex, re-entering the queue here would deadlock; it must not.
    CoreRequestQueue queue(4);
    CoreFinishedRequest done;
    CHECK(queue.post(std::move(done)));
    std::size_t observed = 0;
    CoreRequestHandler serve = echoing_handler();
    auto handler = [&](CoreRequest& request) {
        observed = queue.size();                 // re-enters the queue from inside the handler
        serve(request);
    };
    std::size_t served = drain_core_requests(queue, handler, in_ms(120));
    CHECK(served == 1);
    CHECK(observed == 0);
}

}  // namespace

int main() {
    test_fifo_and_wait_timeout();
    test_full_queue_refuses();
    test_every_request_round_trips_its_reply();
    test_close_refuses_queued_and_wakes_waiters();
    test_kind_covers_every_request();
    test_handler_may_take_other_locks();
    if (failures) {
        std::cerr << "node core queue tests: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "node core queue tests: all passed\n";
    return 0;
}