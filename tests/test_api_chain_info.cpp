// GET /chain: what a wallet must know to build a valid transaction, taken from the node and not from the wallet's own
// idea of the chain: chain id, protocol version, the transfer fee and the current height.
//
// The expected text is built here from the constants in types.hpp, so the answer cannot be a number someone typed into
// the API: change FEE_TRANSFER_V1 (or CHAIN_ID, PROTOCOL_VERSION) and this test compares against the new value.
#include "taz/api.hpp"
#include "taz/crypto.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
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

static std::string expected(std::uint64_t height) {
    return std::string("{\"chain_id\":\"") + std::string(CHAIN_ID) + "\",\"protocol_version\":" + std::to_string(PROTOCOL_VERSION) +
           ",\"transfer_fee\":\"" + std::to_string(FEE_TRANSFER_V1) + "\",\"height\":\"" + std::to_string(height) + "\"}";
}

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const Key owner = make_key(), other = make_key();
    Chain chain;
    CHECK(chain.init_genesis(owner.address, 10'000'000, other.address, 500));
    ApiServer server; std::string err;
    CHECK(server.start(chain, 0, &err));
    const std::uint16_t port = server.port();

    // 1. the answer is exactly the constants of types.hpp plus the height; JSON, 200
    {
        const std::string r = get(port, "/chain");
        CHECK(status(r) == 200);
        CHECK(body(r) == expected(0));
        CHECK(has(r, "Content-Type: application/json"));
    }
    // 2. the height follows the chain
    {
        CHECK(chain.append_block({}, 1).ok);
        CHECK(body(get(port, "/chain")) == expected(1));
        CHECK(chain.append_block({}, 2).ok);
        CHECK(body(get(port, "/chain")) == expected(2));
    }
    // 3. it is the fee a transaction really needs: a transfer signed with the advertised fee is accepted by the chain,
    //    one with a smaller fee is not
    {
        Transaction ok = transfer(owner, other.address, 1, 0);
        CHECK(ok.fee == FEE_TRANSFER_V1);
        CHECK(chain.append_block({ok}, 3).ok);
        Transaction cheap = transfer(owner, other.address, 1, 1); cheap.fee = FEE_TRANSFER_V1 - 1; resign(cheap, owner);
        CHECK(!chain.append_block({cheap}, 4).ok);
    }
    // 4. same answer on a server that can also take transactions, and nothing new leaks into /status
    {
        Mempool pool; ApiServer writer;
        CHECK(writer.start(chain, pool, 0, {}, &err));
        CHECK(body(get(writer.port(), "/chain")) == expected(chain.height()));
        const std::string status_body = body(get(port, "/status"));
        CHECK(has(status_body, "\"chain_id\"") && !has(status_body, "transfer_fee"));   // /status is unchanged
    }
    // 5. read-only and strict, like the other routes: POST 405, a query or a trailing slash is not this route
    {
        CHECK(status(request(port, "POST /chain HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Length: 0\r\n\r\n")) == 405);
        CHECK(status(get(port, "/chain?x=1")) == 400);
        CHECK(status(get(port, "/chain/")) == 404);
        CHECK(status(get(port, "/chains")) == 404);
    }
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "api chain-info tests: all passed\n";
    return EXIT_SUCCESS;
}
