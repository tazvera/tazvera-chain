// GET /pending/<address>: what a wallet needs before it signs the next transaction. The account's nonce in a block is
// not enough once transactions are waiting in the pool; the next nonce is the one after the pending ones.
#include "taz/api.hpp"
#include "taz/crypto.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace taz;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

struct Key { PrivKey sk{}; PubKey pk{}; Address address{}; };
static Key make_key() { Key k; if (!generate_keypair(k.sk, k.pk)) std::exit(2); k.address = address_from_pubkey(k.pk); return k; }

static std::string hexs(const std::uint8_t* p, std::size_t n) {
    static const char d[] = "0123456789abcdef"; std::string s;
    for (std::size_t i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}
template <class T> static std::string H(const T& v) { return "\"" + hexs(v.data(), v.size()) + "\""; }
static std::string N(std::uint64_t v) { return "\"" + std::to_string(v) + "\""; }
// The wallet's JSON for a transaction (same keys, same quoting as a block of the export format).
static std::string tx_json(const Transaction& tx) {
    std::string j = "{\"txid\": " + H(tx.txid()) + ", \"protocol_version\": " + N(tx.protocol_version) + ", \"chain_id\": \"" + tx.chain_id + "\", \"kind\": " + N(static_cast<unsigned>(tx.kind)) +
                    ", \"from\": " + H(tx.from) + ", \"to\": " + H(tx.to) + ", \"amount\": " + N(tx.amount) + ", \"fee\": " + N(tx.fee) + ", \"nonce\": " + N(tx.nonce) +
                    ", \"expiry_height\": " + N(tx.expiry_height) + ", \"daily_limit\": " + N(tx.daily_limit) + ", \"hold_threshold\": " + N(tx.hold_threshold) +
                    ", \"hold_blocks\": " + N(tx.hold_blocks) + ", \"ref\": " + H(tx.ref) + ", \"new_owner\": " + H(tx.new_owner) + ", \"veto\": " + H(tx.veto) +
                    ", \"guardian_threshold\": " + N(tx.guardian_threshold) + ", \"guardians\": [";
    for (std::size_t i = 0; i < tx.guardians.size(); ++i) j += (i ? ", " : "") + H(tx.guardians[i]);
    j += "], \"pubkey\": " + H(tx.pubkey) + ", \"signature\": " + H(tx.signature) + "}";
    return j;
}
static Transaction transfer(const Key& from, const Address& to, Amount amount, std::uint64_t nonce) {
    Transaction tx; tx.from = from.address; tx.to = to; tx.amount = amount; tx.nonce = nonce; tx.pubkey = from.pk;
    if (!sign(from.sk, tx.signable_bytes(), tx.signature)) std::exit(2);
    return tx;
}
static void resign(Transaction& tx, const Key& k) { if (!sign(k.sk, tx.signable_bytes(), tx.signature)) std::exit(2); }

// --- raw HTTP ---
static std::string request(std::uint16_t port, const std::string& bytes) {
    Socket socket; std::string error;
    if (!connect_loopback(port, socket, &error)) return {};
    if (!send_all(socket, bytes, &error)) return {};
    std::string response, one;
    while (recv_exact(socket, 1, one, nullptr)) response += one;
    return response;
}
static std::string status_line(const std::string& r) { return r.substr(0, r.find("\r\n")); }
static int status(const std::string& r) { return r.size() > 12 ? std::atoi(r.c_str() + 9) : 0; }
static std::string body(const std::string& r) { const auto s = r.find("\r\n\r\n"); return s == std::string::npos ? std::string{} : r.substr(s + 4); }
static bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }
static std::string post(std::uint16_t port, const std::string& payload, const std::string& extra = "",
                        const std::string& content_type = "application/json", const std::string& path = "/tx") {
    std::string w = "POST " + path + " HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\n";
    if (!content_type.empty()) w += "Content-Type: " + content_type + "\r\n";
    w += "Content-Length: " + std::to_string(payload.size()) + "\r\n" + extra + "\r\n" + payload;
    return request(port, w);
}

static std::string get(std::uint16_t port, const std::string& path) {
    return request(port, "GET " + path + " HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\n\r\n");
}

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const Key owner = make_key(), other = make_key(), a = make_key(), b = make_key(), stranger = make_key();
    Chain chain;
    CHECK(chain.init_genesis(owner.address, 10'000'000, other.address, 500));
    CHECK(chain.append_block({transfer(owner, a.address, 50'000, 0), transfer(owner, b.address, 50'000, 1)}, 1).ok);
    CHECK(chain.append_block({transfer(a, other.address, 1, 0)}, 2).ok);   // a's account nonce is 1 in the chain

    Mempool pool(100, 8);
    ApiServer server; std::string err;
    CHECK(server.start(chain, pool, 0, {}, &err));
    const std::uint16_t port = server.port();
    auto pending = [&](const Address& who) { return get(port, "/pending/" + to_hex(who)); };

    // 1. nothing waiting: pending 0, the next nonce is the account's own
    {
        const std::string r = pending(a.address);
        CHECK(status(r) == 200);
        CHECK(has(body(r), "\"pending\":\"0\"") && has(body(r), "\"next_nonce\":\"1\""));
        CHECK(has(body(r), to_hex(a.address)));
        CHECK(has(body(pending(stranger.address)), "\"pending\":\"0\"") && has(body(pending(stranger.address)), "\"next_nonce\":\"0\""));   // an unknown address is a fresh account, not an error
    }
    // 2. transactions in the pool move the next nonce, in order; other senders are not counted
    {
        CHECK(status(post(port, tx_json(transfer(a, other.address, 10, 1)))) == 202);
        CHECK(has(body(pending(a.address)), "\"pending\":\"1\"") && has(body(pending(a.address)), "\"next_nonce\":\"2\""));
        CHECK(status(post(port, tx_json(transfer(a, other.address, 11, 2)))) == 202);
        CHECK(has(body(pending(a.address)), "\"pending\":\"2\"") && has(body(pending(a.address)), "\"next_nonce\":\"3\""));
        CHECK(has(body(pending(b.address)), "\"pending\":\"0\"") && has(body(pending(b.address)), "\"next_nonce\":\"0\""));
        // the number the endpoint gives is the one the pool accepts, and the one before it is refused
        CHECK(status(post(port, tx_json(transfer(a, other.address, 12, 3)))) == 202);
        CHECK(status(post(port, tx_json(transfer(a, other.address, 13, 3)))) == 422);
    }
    // 3. a block arrives with a different transaction using a's nonce 1: the pooled nonce-1 transaction can never apply
    //    any more, and must not be counted or move the next nonce; the two behind it still apply
    {
        CHECK(chain.append_block({transfer(a, other.address, 99, 1)}, 3).ok);
        const std::string r = pending(a.address);
        CHECK(has(body(r), "\"pending\":\"2\"") && has(body(r), "\"next_nonce\":\"4\""));
    }
    // 4. bad input: 400 with a reason, never a 200 with made-up numbers
    for (const std::string& bad : std::vector<std::string>{"/pending/", "/pending/zz", "/pending/" + to_hex(a.address).substr(2), "/pending/" + to_hex(a.address) + "00", "/pending/" + to_hex(a.address) + "/x", "/pending/" + to_hex(a.address) + "?x=1"}) {
        const std::string r = get(port, bad);
        CHECK(status(r) == 400 || status(r) == 404);
        CHECK(status(r) != 200);
    }
    // 5. POST is not allowed here; and a read-only server (no pool) does not have the route
    CHECK(status(request(port, "POST /pending/" + to_hex(a.address) + " HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Length: 0\r\n\r\n")) == 405);
    {
        ApiServer readonly; CHECK(readonly.start(chain, 0, &err));
        const std::string r = get(readonly.port(), "/pending/" + to_hex(a.address));
        CHECK(status(r) == 404);
    }
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "api pending tests: all passed\n";
    return EXIT_SUCCESS;
}
