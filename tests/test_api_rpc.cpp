// POST /rpc: a thin JSON-RPC 2.0 bridge over the REST API, for wallets that speak JSON-RPC.
// eth_chainId, eth_blockNumber, eth_getBalance behave like their Ethereum namesakes (hex quantities, "latest" only).
// Sending and receipts are taz_ methods on purpose: the transaction is this chain's own JSON + Ed25519, and an
// Ethereum raw transaction must not be accepted under an Ethereum name (eth_sendRawTransaction is "method not found").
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

static std::string hexq(std::uint64_t v) { char b[32]; std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v)); return b; }
static std::string hex_of_text(const std::string& s) { return "0x" + hexs(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()); }
static std::string rpc(std::uint16_t port, const std::string& payload) { return post(port, payload, "", "application/json", "/rpc"); }
static std::string call(std::uint16_t port, const std::string& method, const std::string& params, const std::string& id = "1") {
    return body(rpc(port, "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"method\":\"" + method + "\",\"params\":" + params + "}"));
}
static std::string ok(const std::string& result, const std::string& id = "1") { return "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":" + result + "}"; }
static bool is_error(const std::string& r, int code) { return has(r, "\"error\":{\"code\":" + std::to_string(code) + ","); }

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const Key owner = make_key(), alice = make_key(), nobody = make_key();
    Chain chain;
    CHECK(chain.init_genesis(owner.address, 10'000'000, alice.address, 500));
    CHECK(chain.append_block({transfer(owner, alice.address, 100000, 0)}, 1).ok);   // alice can pay the fee
    Mempool pool(100, 8);
    ApiServer server, readonly; std::string err;
    CHECK(server.start(chain, pool, 0, {"http://localhost:5173"}, &err));
    CHECK(readonly.start(chain, 0, &err));
    const std::uint16_t port = server.port(), ro = readonly.port();

    // 1. the three Ethereum-named reads
    CHECK(call(port, "eth_chainId", "[]") == ok("\"" + hexq(CHAIN_ID_NUMBER) + "\""));
    CHECK(CHAIN_ID_NUMBER == 7788);
    CHECK(call(port, "eth_blockNumber", "[]") == ok("\"0x1\""));
    CHECK(call(ro, "eth_blockNumber", "[]") == ok("\"0x1\""));                      // reads work on a read-only server too
    CHECK(call(port, "eth_getBalance", "[\"0x" + to_hex(alice.address) + "\",\"latest\"]") == ok("\"" + hexq(100500) + "\""));
    CHECK(call(port, "eth_getBalance", "[\"0x" + to_hex(nobody.address) + "\",\"latest\"]") == ok("\"0x0\""));   // zero is 0x0, not 0x00
    CHECK(call(port, "eth_getBalance", "[\"0x" + to_hex(owner.address) + "\"]") == ok("\"" + hexq(10'000'000 - 100000 - FEE_TRANSFER_V1) + "\""));   // the block tag may be left out: latest
    CHECK(is_error(call(port, "eth_getBalance", "[\"0x" + to_hex(alice.address) + "\",\"0x1\"]"), -32602));   // history is not served
    CHECK(is_error(call(port, "eth_getBalance", "[\"0x" + to_hex(alice.address) + "\",\"pending\"]"), -32602));
    CHECK(is_error(call(port, "eth_getBalance", "[\"" + to_hex(alice.address) + "\",\"latest\"]"), -32602));   // no 0x
    CHECK(is_error(call(port, "eth_getBalance", "[\"0x12\",\"latest\"]"), -32602));
    CHECK(is_error(call(port, "eth_getBalance", "[]"), -32602));
    CHECK(is_error(call(port, "eth_getBalance", "[1,\"latest\"]"), -32602));
    CHECK(is_error(call(port, "eth_getBalance", "{\"a\":1}"), -32602));
    // the height follows the chain
    CHECK(chain.append_block({}, 2).ok);
    CHECK(call(port, "eth_blockNumber", "[]") == ok("\"0x2\""));

    // 2. taz_sendTransaction: our own transaction, as hex of its JSON
    const Transaction t0 = transfer(alice, nobody.address, 10, 0);
    {
        const std::string r = call(port, "taz_sendTransaction", "[\"" + hex_of_text(tx_json(t0)) + "\"]");
        CHECK(r == ok("\"0x" + to_hex(t0.txid()) + "\""));
        CHECK(pool.size() == 1);
        const std::string again = call(port, "taz_sendTransaction", "[\"" + hex_of_text(tx_json(t0)) + "\"]");
        CHECK(is_error(again, -32000) && has(again, "duplicate"));
        Transaction bad = transfer(alice, nobody.address, 11, 1); bad.signature[0] ^= 1;
        CHECK(is_error(call(port, "taz_sendTransaction", "[\"" + hex_of_text(tx_json(bad)) + "\"]"), -32000));
        CHECK(pool.size() == 1);
        CHECK(is_error(call(port, "taz_sendTransaction", "[\"deadbeef\"]"), -32602));        // not hex
        CHECK(is_error(call(port, "taz_sendTransaction", "[\"0xzz\"]"), -32602));
        CHECK(is_error(call(port, "taz_sendTransaction", "[\"0xabc\"]"), -32602));                        // odd length
        CHECK(is_error(call(port, "taz_sendTransaction", "[\"0x" + std::string(40000, 'a') + "\"]"), -32602));   // larger than a transaction can be
        CHECK(is_error(call(port, "taz_sendTransaction", "[\"" + hex_of_text("{}") + "\"]"), -32602));   // hex, but not a transaction
        CHECK(is_error(call(port, "taz_sendTransaction", "[]"), -32602));
        CHECK(is_error(call(ro, "taz_sendTransaction", "[\"" + hex_of_text(tx_json(t0)) + "\"]"), -32000));   // a node that takes no transactions says so
        CHECK(pool.size() == 1);
    }
    // 3. taz_getTransactionReceipt: pending and unknown are null; included gives the place in the chain
    {
        const std::string id = "\"0x" + to_hex(t0.txid()) + "\"";
        CHECK(call(port, "taz_getTransactionReceipt", "[" + id + "]") == ok("null"));                      // only pending
        CHECK(call(port, "taz_getTransactionReceipt", "[\"0x" + std::string(64, '1') + "\"]") == ok("null"));
        CHECK(chain.append_block({t0}, 3).ok);
        const std::string r = call(port, "taz_getTransactionReceipt", "[" + id + "]");
        CHECK(has(r, "\"transactionHash\":" + id));
        CHECK(has(r, "\"blockNumber\":\"0x3\"") && has(r, "\"transactionIndex\":\"0x0\"") && has(r, "\"status\":\"0x1\""));
        CHECK(has(r, "\"blockHash\":\"0x" + to_hex(chain.blocks().back().hash()) + "\""));
        CHECK(has(r, "\"from\":\"0x" + to_hex(alice.address) + "\"") && has(r, "\"to\":\"0x" + to_hex(nobody.address) + "\""));
        CHECK(is_error(call(port, "taz_getTransactionReceipt", "[\"0x12\"]"), -32602));
        CHECK(is_error(call(port, "taz_getTransactionReceipt", "[]"), -32602));
        CHECK(call(ro, "taz_getTransactionReceipt", "[" + id + "]") == r);                                  // reads on the read-only server
    }
    // 4. the Ethereum raw-transaction name is deliberately not served
    {
        const std::string r = call(port, "eth_sendRawTransaction", "[\"0xf86c\"]");
        CHECK(is_error(r, -32601) && has(r, "taz_sendTransaction"));
        CHECK(is_error(call(port, "net_version", "[]"), -32601));
    }
    // 5. the envelope: ids are echoed as given, errors are errors, batches work and are bounded
    {
        CHECK(call(port, "eth_chainId", "[]", "\"abc\"") == ok("\"0x1e6c\"", "\"abc\""));
        CHECK(call(port, "eth_chainId", "[]", "null") == ok("\"0x1e6c\"", "null"));
        CHECK(call(port, "eth_chainId", "[]", "42") == ok("\"0x1e6c\"", "42"));
        const std::string badjson = body(rpc(port, "{\"jsonrpc\":"));
        CHECK(is_error(badjson, -32700) && has(badjson, "\"id\":null"));
        for (const char* bad : {"{\"id\":1,\"method\":\"eth_chainId\"}", "{\"jsonrpc\":\"1.0\",\"id\":1,\"method\":\"eth_chainId\"}", "{\"jsonrpc\":\"2.0\",\"id\":1}",
                                "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":5}", "[]", "5", "\"x\"", "null", "{\"jsonrpc\":\"2.0\",\"id\":{},\"method\":\"eth_chainId\"}"}) {
            const std::string r = body(rpc(port, bad));
            CHECK(is_error(r, -32600));
        }
        // a repeated key is ambiguous (which "method" counts?): refused as a parse error, never guessed
        CHECK(is_error(body(rpc(port, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\",\"method\":\"eth_blockNumber\"}")), -32700));
        CHECK(is_error(body(rpc(port, "{\"jsonrpc\":\"2.0\",\"id\":1,\"id\":2,\"method\":\"eth_chainId\"}")), -32700));
        // nesting is bounded
        CHECK(is_error(body(rpc(port, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\",\"params\":" + std::string(40, '[') + std::string(40, ']') + "}")), -32700));
        // omitted params are fine for methods that take none
        CHECK(body(rpc(port, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"eth_chainId\"}")) == ok("\"0x1e6c\"", "7"));
        // a batch: one answer per call, in order
        const std::string b = body(rpc(port, "[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\"},{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"eth_blockNumber\"},{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"nope\"}]"));
        CHECK(b.front() == '[' && b.back() == ']');
        CHECK(has(b, ok("\"0x1e6c\"", "1")) && has(b, ok("\"0x3\"", "2")) && has(b, "\"id\":3,\"error\":{\"code\":-32601"));
        CHECK(b.find("\"id\":1") < b.find("\"id\":2") && b.find("\"id\":2") < b.find("\"id\":3"));
        std::string big = "[";
        for (int i = 0; i < 9; ++i) big += std::string(i ? "," : "") + "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(i) + ",\"method\":\"eth_chainId\"}";
        CHECK(is_error(body(rpc(port, big + "]")), -32600));                                               // at most 8 calls at once
        // a notification (no id) gets no answer
        CHECK(status(rpc(port, "{\"jsonrpc\":\"2.0\",\"method\":\"eth_chainId\"}")) == 204);
    }
    // 6. HTTP: POST only, JSON only, bounded, same Origin rule as POST /tx
    {
        CHECK(status(get(port, "/rpc")) == 405);
        CHECK(status(post(port, "{}", "", "text/plain", "/rpc")) == 415);
        CHECK(status(rpc(port, std::string(70000, ' '))) == 413);
        CHECK(status(post(port, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\"}", "Origin: http://evil.example\r\n", "application/json", "/rpc")) == 403);
        CHECK(status(post(port, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\"}", "Origin: http://localhost:5173\r\n", "application/json", "/rpc")) == 200);
        CHECK(status(post(port, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\"}", "", "application/json", "/rpc/")) == 405);   // only the exact path /rpc is the bridge, as with /tx/
        CHECK(has(rpc(port, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\"}"), "Content-Type: application/json"));
    }
    // 7. a browser page asks first (OPTIONS) and /rpc works on a read-only server, so the answer must say POST there too;
    //    the other paths of a read-only server keep saying GET only
    {
        ApiServer browser_ro; CHECK(browser_ro.start(chain, 0, {"http://localhost:5173"}, &err));
        const std::uint16_t bp = browser_ro.port();
        auto preflight = [&](std::uint16_t p, const std::string& path) {
            return request(p, "OPTIONS " + path + " HTTP/1.1\r\nHost: localhost:" + std::to_string(p) + "\r\nOrigin: http://localhost:5173\r\nAccess-Control-Request-Method: POST\r\n\r\n");
        };
        const std::string rpc_pre = preflight(bp, "/rpc");
        CHECK(status(rpc_pre) == 204);
        CHECK(has(rpc_pre, "Allow: GET, POST") && has(rpc_pre, "Access-Control-Allow-Methods: GET, POST") && has(rpc_pre, "Access-Control-Allow-Headers: Content-Type"));
        CHECK(has(rpc_pre, "Access-Control-Allow-Origin: http://localhost:5173"));
        const std::string tx_pre = preflight(bp, "/tx");
        CHECK(has(tx_pre, "Allow: GET\r\n") && !has(tx_pre, "POST"));          // read-only: unchanged
        const std::string status_pre = preflight(bp, "/status");
        CHECK(has(status_pre, "Allow: GET\r\n") && !has(status_pre, "POST"));
        // and the call itself then works from that origin on the read-only server
        CHECK(status(post(bp, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"eth_chainId\"}", "Origin: http://localhost:5173\r\n", "application/json", "/rpc")) == 200);
        // a pool server is unchanged
        CHECK(has(preflight(port, "/rpc"), "Allow: GET, POST") && has(preflight(port, "/tx"), "Allow: GET, POST"));
    }
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "api rpc tests: all passed\n";
    return EXIT_SUCCESS;
}
