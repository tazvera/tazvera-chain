#pragma once
#include "taz/chain.hpp"
#include "taz/mempool.hpp"
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

namespace taz {

// POST /tx limits (see OPEN-DECISIONS.md): one transaction per request, and a body of at most this many bytes
// (the largest legal transaction, a guardian list of 64, is about 4 KiB as JSON).
inline constexpr std::size_t kApiMaxTxBodyBytes = 8 * 1024;
// What a caller should give the Mempool it hands to the API: at most this many pending transactions in all, and
// this many from one sender. (Mempool's own defaults, 10 000 / 64, are meant for a node that builds blocks.)
inline constexpr std::size_t kApiMaxPending = 1000;
inline constexpr std::size_t kApiMaxPendingPerSender = 16;

// HTTP API. Read-only unless it is started with a Mempool, in which case POST /tx is the one thing that writes. The server binds only to 127.0.0.1 and serves one request per connection.
class ApiServer {
public:
    ApiServer();
    ~ApiServer();
    ApiServer(ApiServer&&) noexcept;
    ApiServer& operator=(ApiServer&&) noexcept;
    ApiServer(const ApiServer&) = delete;
    ApiServer& operator=(const ApiServer&) = delete;

    bool start(const Chain& chain, std::uint16_t port, std::string* error = nullptr);
    bool start(const Chain& chain, std::uint16_t port,
               const std::vector<std::string>& allowed_origins, std::string* error = nullptr);
    // With a mempool: POST /tx accepts one signed transaction as JSON and puts it in `pool`. The pool must outlive
    // the server; the server serialises its own access to it, and the chain is only read.
    bool start(const Chain& chain, Mempool& pool, std::uint16_t port,
               const std::vector<std::string>& allowed_origins, std::string* error = nullptr);
    // For a node that adds blocks and takes transactions out of `pool` while the API runs. The caller owns both locks
    // and must hold `chain` exclusively while it changes the chain and `pool` while it changes the pool; the API takes
    // `chain` shared for every read and for POST /tx's check, then `pool`. Always in that order.
    struct ApiLocks { std::shared_mutex* chain{nullptr}; std::mutex* pool{nullptr}; };
    bool start(const Chain& chain, Mempool& pool, ApiLocks locks, std::uint16_t port,
               const std::vector<std::string>& allowed_origins, std::string* error = nullptr);
    void wait();
    void stop();
    bool running() const noexcept;
    std::uint16_t port() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace taz
