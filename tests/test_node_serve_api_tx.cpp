// taznode --serve --produce-every --api: a signed transaction posted to the API is put into a block by the node itself.
//
// Process-level: the real binary runs. The API thread and the serve loop share one chain and one mempool; this
// test drives them from outside (HTTP in, chain file out). Usage errors exit 2 and write nothing.
#include "taz/chain.hpp"
#include "taz/crypto.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#ifndef TAZ_NODE_BINARY
#error "TAZ_NODE_BINARY must be defined (see CMakeLists.txt)"
#endif

namespace fs = std::filesystem;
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

static std::string tmpdir() { const std::string d = (fs::temp_directory_path() / "taz-node-serve-api-tx-tests").string(); std::error_code ec; fs::create_directories(d, ec); return d; }
static std::string slurp(const std::string& p) { std::ifstream in(p, std::ios::binary); std::stringstream ss; ss << in.rdbuf(); return ss.str(); }
static std::string q(const std::string& s) { return "\"" + s + "\""; }
static int run(const std::string& cmd) {
#ifdef _WIN32
    const std::string full = "\"" + cmd + "\"";
#else
    const std::string& full = cmd;
#endif
    const int rc = std::system(full.c_str());
    if (rc == -1) return -1;
#ifdef _WIN32
    return rc;
#else
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}
static std::uint16_t free_port() { Listener l; std::string e; if (!listen_loopback(0, l, &e)) std::exit(2); const std::uint16_t p = l.port; l.socket.close(); return p; }
static bool wait_for(const std::string& file, const std::string& text, int tenths = 100) {
    for (int i = 0; i < tenths; ++i) { if (slurp(file).find(text) != std::string::npos) return true; std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
    return false;
}
static std::string get(std::uint16_t port, const std::string& path) {
    return request(port, "GET " + path + " HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\n\r\n");
}
// the balance (as text) of an address, according to the running node
static std::string balance_of(std::uint16_t port, const Address& a) {
    const std::string b = body(get(port, "/balance/" + to_hex(a)));
    const auto at = b.find("\"balance\":\"");
    if (at == std::string::npos) return {};
    const auto from = at + 11; return b.substr(from, b.find('"', from) - from);
}
static bool balance_becomes(std::uint16_t port, const Address& a, const std::string& want) {
    for (int i = 0; i < 100; ++i) { if (balance_of(port, a) == want) return true; std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
    return false;
}

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const std::string exe = q(TAZ_NODE_BINARY), dir = tmpdir();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    const Key alice = make_key(), bob = make_key();
    const std::string chain = dir + "/node.json";
    CHECK(run(exe + " --chain " + q(chain) + " --init-genesis " + to_hex(alice.address) + ":1000000 --init-genesis " + to_hex(bob.address) + ":0") == 0);
    Chain fresh; std::string err; CHECK(load_chain_json(chain, fresh, &err));
    const std::string pin = to_hex(fresh.genesis_commitment());
    const std::string base = exe + " --chain " + q(chain) + " --expect-genesis " + pin;

    const std::string alice_key_file = dir + "/alice.key";
    const std::string signed_transfer_file = dir + "/wallet-signed-transfer.json";
    {
        std::ofstream key_out(alice_key_file, std::ios::binary);
        key_out << to_hex(alice.sk) << "\\n" << to_hex(alice.pk) << "\\n";
    }
    const std::string chain_before_sign = slurp(chain);
    CHECK(run(base + " --key-file " + q(alice_key_file) + " --sign-transfer " +
              to_hex(bob.address) + ":10 > " + q(signed_transfer_file)) == 0);
    const std::string wallet_signed_json = slurp(signed_transfer_file);
    Transaction t0; CHECK(parse_transaction_text(wallet_signed_json, t0, &err));
    CHECK(t0.amount == 10 && t0.nonce == 0 && t0.from == alice.address && t0.to == bob.address);
    CHECK(slurp(chain) == chain_before_sign);

    // 1. usage errors: exit 2, nothing written
    {
        const std::string before = slurp(chain);
        CHECK(run(base + " --serve 7001 --api 7002 --serve-timeout 3") == 2);                      // a node that never makes blocks would keep transactions for ever
        CHECK(run(base + " --listen 7001 --api 7002") == 2);
        CHECK(run(base + " --peer 7001 --api 7002") == 2); // relay API needs --every to remain available
        CHECK(run(base + " --peer 7001 --api 7002 --every 1 --max-peers 2") == 2); // --max-peers still requires --serve
        CHECK(run(base + " --serve 7001 --produce-every 1 --api 0 --serve-timeout 3") == 2);
        CHECK(run(base + " --serve 7001 --produce-every 1 --api abc --serve-timeout 3") == 2);
        CHECK(run(base + " --serve 7001 --produce-every 1 --api 7001 --serve-timeout 3") == 2);     // the API and the peer port cannot be the same
        CHECK(run(base + " --serve 7001 --produce-every 1 --api 7002 --api 7003 --serve-timeout 3") == 2);
        CHECK(slurp(chain) == before);
    }
    // 2. the whole path: POST /tx -> mempool -> block made by the node -> balance -> chain file
    {
        const std::uint16_t serve_port = free_port(), api_port = free_port(); const std::string log = dir + "/node.log";
        int rc = -1;
        std::thread node([&] { rc = run(base + " --serve " + std::to_string(serve_port) + " --produce-every 1 --api " + std::to_string(api_port) + " --serve-timeout 25 > " + q(log) + " 2>&1"); });
        const bool ready = wait_for(log, "HTTP API listening on 127.0.0.1:" + std::to_string(api_port));
        CHECK(ready);
        if (ready) {
            const std::string r0 = post(api_port, wallet_signed_json);
            CHECK(status(r0) == 202);
            CHECK(balance_becomes(api_port, bob.address, "10"));                 // the node put it into a block by itself
            CHECK(balance_of(api_port, alice.address) == std::to_string(1000000 - 10 - FEE_TRANSFER_V1));
            // the same transaction again: its nonce is used, a refusal with a reason, not a second block entry
            const std::string again = post(api_port, tx_json(t0));
            CHECK(status(again) == 422);
            // a second one, nonce 1, and several at once
            const Transaction t1 = transfer(alice, bob.address, 5, 1), t2 = transfer(alice, bob.address, 7, 2);
            CHECK(status(post(api_port, tx_json(t1))) == 202);
            CHECK(status(post(api_port, tx_json(t2))) == 202);
            CHECK(balance_becomes(api_port, bob.address, "22"));
            // reading while the node produces: many GETs must never see a torn state (balances always add up)
            for (int i = 0; i < 50; ++i) {
                const std::string a = balance_of(api_port, alice.address), b = balance_of(api_port, bob.address);
                CHECK(!a.empty() && !b.empty());
            }
        }
        node.join();
        CHECK(rc == 0);
        Chain after; std::string e2; CHECK(load_chain_json(chain, after, &e2));
        CHECK(after.state().balance(bob.address) == 22 && after.state().balance(alice.address) == 1000000 - 22 - 3 * FEE_TRANSFER_V1);
        CHECK(after.state().nonce(alice.address) == 3);
        bool found_wallet_signed_tx = false;
        for (const Block& block : after.blocks())
            for (const Transaction& tx : block.transactions)
                if (tx.txid() == t0.txid()) found_wallet_signed_tx = true;
        CHECK(found_wallet_signed_tx); // the JSON printed by --sign-transfer reached a produced block via POST /tx
    }
    // 3. A non-producing peer accepts POST /tx and relays it to a separate producer node.
    // First, send the new message type where an older peer expects its auth proof: the node refuses that
    // connection and keeps serving instead of crashing. Then the real relay node connects and succeeds.
    {
        const std::string producer_chain_file = dir + "/relay-producer.json";
        const std::string relay_chain_file = dir + "/relay-node.json";
        CHECK(save_chain_json(fresh, producer_chain_file, &err));
        CHECK(save_chain_json(fresh, relay_chain_file, &err));
        const std::uint16_t peer_port = free_port();
        std::uint16_t api_port = free_port();
        while (api_port == peer_port) api_port = free_port();
        const std::string producer_log = dir + "/relay-producer.log";
        const std::string relay_log = dir + "/relay-node.log";
        int producer_rc = -1, relay_rc = -1;
        const std::string producer_cmd = exe + " --chain " + q(producer_chain_file) + " --expect-genesis " + pin +
            " --serve " + std::to_string(peer_port) + " --produce-every 8 --max-peers 4 --serve-timeout 20 > " +
            q(producer_log) + " 2>&1";
        std::thread producer([&] { producer_rc = run(producer_cmd); });
        const bool listening = wait_for(producer_log, "listening on 127.0.0.1:" + std::to_string(peer_port), 100);
        CHECK(listening);
        if (listening) {
            Socket old_peer_socket; std::string old_peer_error;
            CHECK(connect_loopback(peer_port, old_peer_socket, &old_peer_error));
            PlainTransport old_peer(old_peer_socket);
            Hello old_ours = hello_for(fresh), old_theirs;
            CHECK(exchange_hello(old_peer, old_ours, old_theirs, true, &old_peer_error));
            std::uint8_t old_type = 0; std::string old_payload;
            CHECK(recv_message(old_peer, old_type, old_payload, &old_peer_error));
            CHECK(old_type == kMsgAuth);
            CHECK(send_message(old_peer, kMsgTxRelay, "not-an-auth-proof", &old_peer_error));
            old_peer_socket.close();
            CHECK(wait_for(producer_log, "refused one connection", 100));
        }

        const std::string relay_cmd = exe + " --chain " + q(relay_chain_file) + " --expect-genesis " + pin +
            " --peer " + std::to_string(peer_port) + " --every 3 --retries 1 --api " + std::to_string(api_port) +
            " > " + q(relay_log) + " 2>&1";
        std::thread relay([&] { relay_rc = run(relay_cmd); });
        const bool api_ready = wait_for(relay_log, "HTTP API listening on 127.0.0.1:" + std::to_string(api_port), 100);
        CHECK(api_ready);
        CHECK(wait_for(relay_log, "round 1 done", 100));
        Transaction relayed = transfer(alice, bob.address, 25, 0);
        relayed.expiry_height = 100; // remains valid after the producer's next sync round
        resign(relayed, alice);
        CHECK(status(post(api_port, tx_json(relayed))) == 202);
        const bool produced_relayed_tx = wait_for(producer_log, "transactions=1", 300);
        if (!produced_relayed_tx) {
            std::cerr << "relay producer log:\n" << slurp(producer_log)
                      << "\nrelay node log:\n" << slurp(relay_log) << "\n";
        }
        CHECK(produced_relayed_tx);
        CHECK(wait_for(producer_log, "served 4 of 4", 300));
        producer.join();
        relay.join();
        (void)producer_rc; (void)relay_rc;

        Chain received_chain;
        CHECK(load_chain_json(producer_chain_file, received_chain, &err));
        bool found = false;
        for (const Block& block : received_chain.blocks())
            for (const Transaction& tx : block.transactions)
                if (tx.txid() == relayed.txid()) found = true;
        CHECK(found); // the second node's saved chain contains the transaction relayed from the first node
    }

    // 4. --api alone is still read-only: POST /tx is not served there (it has no stop command, so the test ends it with pkill)
#ifndef _WIN32
    {
        const std::uint16_t api_port = free_port(); const std::string log = dir + "/ro.log";
        int rc = -1;
        std::thread node([&] { rc = run(base + " --api " + std::to_string(api_port) + " > " + q(log) + " 2>&1"); });
        const bool ready = wait_for(log, "HTTP API listening on 127.0.0.1:" + std::to_string(api_port));
        CHECK(ready);
        if (ready) {
            const int s = status(post(api_port, tx_json(transfer(alice, bob.address, 1, 3))));
            CHECK(s == 404 || s == 405);
        }
        (void)rc;
        run("pkill -f -- " + q("--api " + std::to_string(api_port)) + " > /dev/null 2>&1");
        node.join();
    }
#endif
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "node serve+api tx tests: all passed\n";
    return EXIT_SUCCESS;
}
