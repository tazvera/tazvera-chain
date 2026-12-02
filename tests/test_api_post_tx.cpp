// POST /tx: a wallet sends one signed transaction as JSON; the node runs it through the same checks it applies
// to its own transactions (Mempool::submit -> State::apply) and, if it passes, keeps it in the mempool.
// Nothing is accepted silently: every refusal has an HTTP status and a message.
//
// Wallet format = one transaction exactly as it appears inside a block of the export format (decimal strings
// for numbers, lowercase hex, "txid" included and checked). The writer below is written independently of the
// node's own, on purpose: it is the contract a wallet implements.
#include "taz/api.hpp"
#include "taz/crypto.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"
#include <atomic>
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

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const Key owner = make_key(), other = make_key();
    std::vector<Key> users; for (int i = 0; i < 24; ++i) users.push_back(make_key());
    Chain chain;
    CHECK(chain.init_genesis(owner.address, 10'000'000, other.address, 500));
    {   // the owner funds 24 users with 10 000 each (nonces 0..23), then an empty block: height 2
        std::vector<Transaction> fund;
        for (int i = 0; i < 24; ++i) fund.push_back(transfer(owner, users[i].address, 10'000, static_cast<std::uint64_t>(i)));
        CHECK(chain.append_block(fund, 1).ok);
        CHECK(chain.append_block({}, 2).ok);
    }
    CHECK(chain.height() == 2);

    Mempool pool(100, 3);   // 100 in all, 3 per sender
    ApiServer server; std::string err;
    CHECK(server.start(chain, pool, 0, {"http://localhost:5173"}, &err));
    const std::uint16_t port = server.port();

    // 1. a correct transaction is accepted: 202, its txid, the pool holds it
    {
        const Transaction tx = transfer(users[0], other.address, 100, 0);
        const std::string r = post(port, tx_json(tx));
        CHECK(status(r) == 202);
        CHECK(has(body(r), "\"accepted\":true") && has(body(r), "\"txid\":\"" + hexs(tx.txid().data(), 32) + "\""));
        CHECK(has(body(r), "\"pending\":1"));
        CHECK(pool.size() == 1);
        // the same bytes again: a duplicate, said so, and the pool did not grow
        const std::string again = post(port, tx_json(tx));
        CHECK(status(again) == 409 && has(body(again), "duplicate"));
        CHECK(pool.size() == 1);
    }
    // 2. a replayed nonce (different transaction, same sender and nonce) is refused
    {
        const Transaction tx = transfer(users[0], other.address, 7, 0);
        const std::string r = post(port, tx_json(tx));
        CHECK(status(r) == 422 && has(body(r), "\"error\":") && has(body(r), "nonce"));
        CHECK(pool.size() == 1);
    }
    // 3. a wrong signature: a flipped bit, and a valid signature by somebody else's key
    {
        Transaction tx = transfer(users[1], other.address, 100, 0);
        tx.signature[10] ^= 0x01;
        const std::string r = post(port, tx_json(tx));
        CHECK(status(r) == 422 && has(body(r), "signature"));
        Transaction forged = transfer(users[1], other.address, 100, 0);
        forged.pubkey = users[2].pk;   // names users[1] as sender but carries another key
        resign(forged, users[2]);
        const std::string r2 = post(port, tx_json(forged));
        CHECK(status(r2) == 422);
        CHECK(pool.size() == 1);
    }
    // 4. too little money (balance 10 000, asks 10 001 with the fee on top)
    {
        const Transaction tx = transfer(users[3], other.address, 10'000, 0);
        const std::string r = post(port, tx_json(tx));
        CHECK(status(r) == 422 && has(body(r), "\"error\":"));
        CHECK(pool.size() == 1);
    }
    // 5. wrong chain id, wrong fee, an expired transaction, a nonce from the future: refused with a reason, all properly signed
    {
        Transaction a = transfer(users[4], other.address, 10, 0); a.chain_id = "some-other-chain"; resign(a, users[4]);
        const std::string ra = post(port, tx_json(a));
        CHECK(status(ra) == 422 && has(body(ra), "chain"));
        Transaction f = transfer(users[4], other.address, 10, 0); f.fee = 1; resign(f, users[4]);
        const std::string rf = post(port, tx_json(f));
        CHECK(status(rf) == 422 && has(body(rf), "fee"));
        Transaction x = transfer(users[4], other.address, 10, 0); x.expiry_height = 1; resign(x, users[4]);   // the chain is at height 2
        const std::string rx = post(port, tx_json(x));
        CHECK(status(rx) == 422 && has(body(rx), "expired"));
        Transaction n = transfer(users[4], other.address, 10, 5);
        const std::string rn = post(port, tx_json(n));
        CHECK(status(rn) == 422 && has(body(rn), "nonce"));
        Transaction ok = transfer(users[4], other.address, 10, 0); ok.expiry_height = 50; resign(ok, users[4]);   // still valid for a while
        CHECK(status(post(port, tx_json(ok))) == 202);
        CHECK(pool.size() == 2);
    }
    // 6. malformed bodies: 400, and the message says it is the body that is wrong
    {
        const Transaction good = transfer(users[5], other.address, 1, 0);
        const std::string j = tx_json(good);
        for (const std::string& bad : std::vector<std::string>{
                 "", "not json", "[]", "null", "{}", j.substr(0, j.size() / 2), j + "x", j + " {}",
                 std::string("{\"txid\": \"00\"") + j.substr(j.find(',')),                                    // a txid that is not 64 hex
                 [&] { std::string s = j; s.replace(s.find("\"amount\": \"1\""), 13, "\"amount\": 1"); return s; }(),   // a number where a string is required
                 [&] { std::string s = j; s.replace(s.find("\"nonce\""), 7, "\"nonse\""); return s; }(),               // an unknown key (and a missing one)
                 [&] { std::string s = j; s.insert(s.size() - 1, ", \"extra\": \"1\""); return s; }(),                 // an extra key
                 [&] { std::string s = j; s.replace(s.find("\"amount\": \"1\""), 13, "\"amount\": \"2\""); return s; }(),   // contents changed after the txid was made
                 [&] { std::string s = j; s.replace(s.find("\"protocol_version\": \"3\""), 23, "\"protocol_version\": \"9\""); return s; }(),
             }) {
            const std::string r = post(port, bad);
            CHECK(status(r) == 400 && has(body(r), "\"error\":"));
        }
        CHECK(pool.size() == 2);
    }
    // 7. a body that is too large is refused before it is read (413); one byte over, and far over
    {
        CHECK(kApiMaxTxBodyBytes == 8192);
        const std::string over(kApiMaxTxBodyBytes + 1, 'a');
        const std::string r = post(port, over);
        CHECK(status(r) == 413 && has(body(r), "8192"));
        const std::string huge(5 * 1024 * 1024, 'a');
        CHECK(status(post(port, huge)) == 413);
        // exactly the limit is read (and then refused as what it is: not a transaction)
        const std::string exact(kApiMaxTxBodyBytes, 'a');
        CHECK(status(post(port, exact)) == 400);
        // a big declared length with no body at all: refused at once, the server does not wait for 10 s
        const auto t0 = std::chrono::steady_clock::now();
        const std::string r2 = request(port, "POST /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Type: application/json\r\nContent-Length: 1000000\r\n\r\n");
        CHECK(status(r2) == 413 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    }
    // 8. headers: content type, length, framing
    {
        const std::string j = tx_json(transfer(users[6], other.address, 1, 0));
        CHECK(status(post(port, j, "", "text/plain")) == 415);
        CHECK(status(post(port, j, "", "")) == 415);
        CHECK(status(post(port, j, "", "application/jsonx")) == 415);
        CHECK(status(post(port, j, "", "application/x-www-form-urlencoded")) == 415);
        CHECK(status(post(port, j, "", "Application/JSON; charset=utf-8")) == 202);   // media type is case-insensitive, a charset is fine
        const std::string no_len = request(port, "POST /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Type: application/json\r\n\r\n" + j);
        CHECK(status(no_len) == 411);
        { const std::string r2 = post(port, j, "Content-Length: 5\r\n"); CHECK(status(r2) == 400 && has(body(r2), "more than one")); }   // two lengths: never guess which one is true
        { const std::string r3 = post(port, j, "Content-Length: " + std::to_string(j.size()) + "\r\n"); CHECK(status(r3) == 400 && has(body(r3), "more than one")); }   // even when both agree
        for (const char* badlen : {"abc", "-1", "1e3", "", "+5", "0x10", "99999999999999999999"}) {
            const std::string r = request(port, std::string("POST /tx HTTP/1.1\r\nHost: localhost:") + std::to_string(port) + "\r\nContent-Type: application/json\r\nContent-Length: " + badlen + "\r\n\r\n" + j);
            CHECK(status(r) == 400 || status(r) == 413);
            CHECK(status(r) != 202);
        }
        const std::string chunked = request(port, "POST /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n" +
                                                      std::to_string(j.size()) + "\r\n" + j + "\r\n0\r\n\r\n");
        CHECK(status(chunked) == 400 && has(body(chunked), "Content-Length"));
        { const std::string r0 = post(port, "", "", "application/json"); CHECK(status(r0) == 400 && has(body(r0), "empty")); }   // length 0
        CHECK(status(post(port, j, "Content-Type: application/json\r\n")) == 415);   // two content types: not guessed at
        CHECK(status(request(port, "POST /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Type: text/plain\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(j.size()) + "\r\n\r\n" + j)) == 415);
    }
    // 8b. a refusal sent before the body was read still reaches the client: it sends 6 KiB, waits, and only then reads.
    // (Closing a connection with unread data makes the stack reset it, and a reset can swallow the answer - on
    // Windows it did, in CI, while Linux looked fine.)
    for (const char* ctype : {"text/plain", "application/json"}) {
        Socket c; std::string er; CHECK(connect_loopback(port, c, &er));
        const std::string payload(6000, 'x');
        const std::string extra = std::string(ctype) == "text/plain" ? "" : "Origin: http://evil.example\r\n";   // 415 / 403
        CHECK(send_all(c, "POST /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Type: " + ctype + "\r\n" + extra + "Content-Length: 6000\r\n\r\n" + payload, &er));
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        std::string got, one; while (recv_exact(c, 1, one, nullptr)) got += one;
        CHECK(status(got) == (std::string(ctype) == "text/plain" ? 415 : 403));
    }
    // 9. routes and methods: only POST /tx writes; everything else is as before
    {
        CHECK(status(request(port, "GET /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\n\r\n")) == 405);
        const std::string r = post(port, "{}", "", "application/json", "/status");
        CHECK(status(r) == 405);
        {   // a valid transaction sent to a path that is not exactly /tx is not taken
            const std::string j = tx_json(transfer(users[20], other.address, 1, 1));
            const std::size_t before = pool.size();
            for (const char* path : {"/tx/", "/tx/abc", "/txx", "/TX", "/tx%2f", "//tx"}) CHECK(status(post(port, j, "", "application/json", path)) == 405 || status(post(port, j, "", "application/json", path)) == 400);
            CHECK(pool.size() == before);
        }
        CHECK(status(post(port, "{}", "", "application/json", "/tx?a=b")) == 400);
        CHECK(status(request(port, "PUT /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Length: 0\r\n\r\n")) == 405);
        CHECK(status(request(port, "DELETE /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\n\r\n")) == 405);
        CHECK(status(request(port, "GET /status HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\n\r\n")) == 200);   // reading still works
    }
    // 10. browsers: a page from another origin cannot submit; a listed origin can; a wallet without Origin can
    {
        const std::string j = tx_json(transfer(users[7], other.address, 1, 0));
        const std::size_t before = pool.size();
        const std::string evil = post(port, j, "Origin: http://evil.example\r\n");
        CHECK(status(evil) == 403 && !has(evil, "Access-Control-Allow-Origin"));
        CHECK(pool.size() == before);
        const std::string friendly = post(port, j, "Origin: http://localhost:5173\r\n");
        CHECK(status(friendly) == 202 && has(friendly, "Access-Control-Allow-Origin: http://localhost:5173"));
        const std::string pre = request(port, "OPTIONS /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nOrigin: http://localhost:5173\r\nAccess-Control-Request-Method: POST\r\n\r\n");
        CHECK(status(pre) == 204 && has(pre, "Access-Control-Allow-Methods: GET, POST") && has(pre, "Access-Control-Allow-Headers: Content-Type"));
    }
    // 11. the pool's own limits: 3 per sender (429), 100 in all (503) - both are about the pool, not about the transaction
    {
        const Key s = users[8];
        for (std::uint64_t n = 0; n < 3; ++n) CHECK(status(post(port, tx_json(transfer(s, other.address, 1, n)))) == 202);
        const std::string r = post(port, tx_json(transfer(s, other.address, 1, 3)));
        CHECK(status(r) == 429 && has(body(r), "too many pending"));
    }
    {
        Mempool tiny(2, 10);
        ApiServer s2; CHECK(s2.start(chain, tiny, 0, {}, &err));
        CHECK(status(post(s2.port(), tx_json(transfer(users[9], other.address, 1, 0)))) == 202);
        CHECK(status(post(s2.port(), tx_json(transfer(users[10], other.address, 1, 0)))) == 202);
        const std::string full = post(s2.port(), tx_json(transfer(users[11], other.address, 1, 0)));
        CHECK(status(full) == 503 && has(body(full), "full") && tiny.size() == 2);
        s2.stop();
    }
    // 12. a server started without a pool is still read-only, with the old message (and old OPTIONS answer)
    {
        ApiServer ro; CHECK(ro.start(chain, 0, &err));
        const std::string r = post(ro.port(), tx_json(transfer(users[12], other.address, 1, 0)));
        CHECK(status(r) == 405 && has(body(r), "read-only"));
        const std::string pre = request(ro.port(), "OPTIONS /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(ro.port()) + "\r\n\r\n");
        CHECK(!has(pre, "POST"));
        ro.stop();
    }
    // 13. a stalled body: the server gives up at its deadline and the pool is untouched
    {
        const std::size_t before = pool.size();
        Socket s; std::string er; CHECK(connect_loopback(port, s, &er));
        const std::string j = tx_json(transfer(users[13], other.address, 1, 0));
        CHECK(send_all(s, "POST /tx HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(j.size()) + "\r\n\r\n" + j.substr(0, 20), &er));
        const auto t0 = std::chrono::steady_clock::now();
        std::string got, one; while (recv_exact(s, 1, one, nullptr)) got += one;   // the server closes at its 10 s deadline
        CHECK(got.empty() || status(got) != 202);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(20));
        CHECK(pool.size() == before);
    }
    // 14. many at once: every sender's first transaction is accepted exactly once; and 16 racing for one nonce give exactly one winner
    {
        const std::size_t before = pool.size();
        std::vector<std::thread> ts; std::atomic<int> okc{0};
        for (int i = 14; i < 22; ++i) ts.emplace_back([&, i] { if (status(post(port, tx_json(transfer(users[static_cast<std::size_t>(i)], other.address, 1, 0)))) == 202) ++okc; });
        for (auto& t : ts) t.join();
        CHECK(okc == 8 && pool.size() == before + 8);
        std::atomic<int> winners{0}; std::vector<std::thread> race;
        for (int i = 0; i < 16; ++i) race.emplace_back([&, i] {
            // different amounts => different transactions, one sender, one nonce
            if (status(post(port, tx_json(transfer(users[22], other.address, 1 + static_cast<Amount>(i), 0)))) == 202) ++winners;
        });
        for (auto& t : race) t.join();
        CHECK(winners == 1 && pool.size() == before + 9);
    }
    // 14b. the parser on its own: too big and empty are refused with a reason, and a good one is read back exactly
    {
        Transaction t; std::string why;
        CHECK(!parse_transaction_text("", t, &why) && !why.empty());
        CHECK(!parse_transaction_text(std::string(70 * 1024, ' '), t, &why) && why.find("larger") != std::string::npos);
        const Transaction good = transfer(users[15], other.address, 5, 0);
        CHECK(parse_transaction_text(tx_json(good), t, &why) && t.txid() == good.txid() && t.signature == good.signature);
        Transaction asset; asset.kind = TxKind::RegisterAsset; asset.from = users[23].address; asset.owner = users[23].address; asset.pubkey = users[23].pk; asset.asset_kind = 1; asset.nonce = 0;
        asset.doc_hash[0] = 7; resign(asset, users[23]);
        std::string aj = tx_json(asset);   // the asset kinds carry three more keys
        aj.replace(aj.find("\"pubkey\""), 0, "\"owner\": " + H(asset.owner) + ", \"asset_kind\": \"1\", \"doc_hash\": " + H(asset.doc_hash) + ", ");
        CHECK(parse_transaction_text(aj, t, &why) && t.kind == TxKind::RegisterAsset && t.owner == asset.owner && t.doc_hash == asset.doc_hash);
        { const std::string ra = post(port, aj); if (status(ra) != 202) std::cerr << body(ra) << "\n"; CHECK(status(ra) == 202); }   // and it goes through the API like any other
    }
    // 15. what the pool holds is what was sent: the transaction can be selected for a block and applies
    {
        const std::vector<Transaction> sel = pool.select(chain.state(), chain.height(), 1000);
        CHECK(sel.size() == pool.size());
        Chain next = chain;
        CHECK(next.append_block(sel, 3).ok);
    }
    server.stop();
    net_cleanup();
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "api post-tx tests: all passed\n";
    return EXIT_SUCCESS;
}
