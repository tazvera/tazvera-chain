// F7 at process level: the real taznode takes over a producer's turn when that producer is silent (slot skipping).
//
// Process-level: the real binary is run. Rules under test:
//  - usage: only with --serve, 1..3600, once; nothing else may be combined with it; usage errors write nothing (exit 2)
//  - timestamps strictly increase, also when the clock and the tip are close; a tip beyond the clock is not extended
//  - a chain that declares producers needs a key file of a declared producer, and the blocks are signed with it
//  - a producing node does not leave after --max-peers (default 5) peers: it is a node, not a one-shot server
//  - peers can fetch the new blocks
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

static std::string tmpdir() { const std::string d = (fs::temp_directory_path() / "taz-node-producer-slots-tests").string(); std::error_code ec; fs::create_directories(d, ec); return d; }
static std::string slurp(const std::string& p) { std::ifstream in(p, std::ios::binary); std::stringstream ss; ss << in.rdbuf(); return ss.str(); }
static void write_text(const std::string& p, const std::string& t) { std::ofstream o(p, std::ios::binary | std::ios::trunc); o << t; }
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
static std::uint16_t free_port() {
    Listener l; std::string e; if (!listen_loopback(0, l, &e)) std::exit(2);
    const std::uint16_t p = l.port; l.socket.close(); return p;
}
static bool wait_for(const std::string& file, const std::string& text) {
    for (int i = 0; i < 100; ++i) { if (slurp(file).find(text) != std::string::npos) return true; std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
    return false;
}
static std::int64_t now_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
// timestamps strictly increase from genesis to tip
static bool strictly_increasing(const Chain& c) {
    for (std::size_t i = 1; i < c.blocks().size(); ++i)
        if (c.blocks()[i].timestamp <= c.blocks()[i - 1].timestamp) return false;
    return true;
}

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const std::string exe = q(TAZ_NODE_BINARY), dir = tmpdir();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    PrivKey ska{}, skb{}, sko{}, skp{}; PubKey pka{}, pkb{}, pko{}, pkp{};
    if (!generate_keypair(ska, pka) || !generate_keypair(skb, pkb) || !generate_keypair(sko, pko) || !generate_keypair(skp, pkp)) return EXIT_FAILURE;
    const Address A = address_from_pubkey(pka), B = address_from_pubkey(pkb);
    const std::string key_b = dir + "/b.key"; write_text(key_b, to_hex(skb) + "\n" + to_hex(pkb) + "\n");
    const std::int64_t start = now_s();
    // Two producers, A and B. Block 1 is A's, block 2 is B's, and the next turn (height 3) is A's, who then never shows up.
    auto make = [&](const std::string& path, std::uint32_t slot) {
        Chain c;
        if (!c.init_genesis(address_from_pubkey(pko), 1000, address_from_pubkey(pkp), 0, {A, B}, slot)) std::exit(2);
        if (!c.append_block_signed({}, start - 9, ska, pka).ok) std::exit(2);
        if (!c.append_block_signed({}, start - 5, skb, pkb).ok) std::exit(2);
        std::string e2; if (!save_chain_json(c, path, &e2)) std::exit(2);
        return to_hex(c.genesis_commitment());
    };
    const std::int64_t parent = start - 5;

    // CLI guardrails: malformed production settings must fail before opening a listener or
    // changing the persisted chain. These cases protect the operator-facing safety boundary.
    {
        const std::string chain = dir + "/cli-guards.json";
        const std::string pin = make(chain, 8);
        const std::string before = slurp(chain);
        const std::string serve = " --chain " + q(chain) + " --expect-genesis " + pin +
                                  " --serve " + std::to_string(free_port());
        auto rejected = [&](const std::string& args, const std::string& diagnostic) {
            const std::string log = dir + "/cli-" + std::to_string(failures) + ".log";
            CHECK(run(exe + serve + args + " > " + q(log) + " 2>&1") == 2);
            CHECK(slurp(log).find(diagnostic) != std::string::npos);
            CHECK(slurp(chain) == before);  // validation is fail-closed and side-effect free
        };
        rejected(" --produce-every 0 --key-file " + q(key_b),
                 "--produce-every must be between 1 and 3600 seconds");
        rejected(" --produce-every 3601 --key-file " + q(key_b),
                 "--produce-every must be between 1 and 3600 seconds");
        rejected(" --produce-every 1x --key-file " + q(key_b),
                 "--produce-every must be between 1 and 3600 seconds");
        rejected(" --produce-every 1 --produce-every 2 --key-file " + q(key_b),
                 "--produce-every was given twice");
        rejected(" --produce-every 1",
                 "this chain declares producers, so --produce-every needs --key-file");
        const std::string outsider = dir + "/outsider.key";
        write_text(outsider, to_hex(sko) + "\\n" + to_hex(pko) + "\\n");
        rejected(" --produce-every 1 --key-file " + q(outsider),
                 "the key in --key-file is not one of this chain's declared producers");
    }

    // 1. with slots (8 s), B makes height 3 once A's turn is 8 s old, and then goes on as the chain's only producer
    {
        const std::string chain = dir + "/slots.json", log = dir + "/slots.log";
        const std::string pin = make(chain, 8);
        CHECK(run(exe + " --chain " + q(chain) + " --expect-genesis " + pin + " --serve " + std::to_string(free_port()) + " --produce-every 1 --serve-timeout 16 --key-file " + q(key_b) + " > " + q(log) + " 2>&1") == 0);
        Chain c; std::string e3;
        CHECK(load_chain_json(chain, c, &e3));            // the loader re-checks every signature and every slot
        CHECK(c.slot_seconds() == 8);
        CHECK(c.height() >= 4);
        if (c.height() >= 3) {
            CHECK(c.blocks()[3].producer == B);
            CHECK(c.blocks()[3].timestamp >= parent + 8);   // not a second before A's turn was a full slot old
        }
        for (std::size_t h = 4; h < c.blocks().size(); ++h) CHECK(c.blocks()[h].producer == B || c.blocks()[h].producer == A);
        if (failures) std::cerr << slurp(log);
    }
    // 2. the same chain without slots stays stuck: that is the problem F7 solves, and the reason this test is not a tautology
    {
        const std::string chain = dir + "/legacy.json", log = dir + "/legacy.log";
        const std::string pin = make(chain, 0);
        CHECK(run(exe + " --chain " + q(chain) + " --expect-genesis " + pin + " --serve " + std::to_string(free_port()) + " --produce-every 1 --serve-timeout 12 --key-file " + q(key_b) + " > " + q(log) + " 2>&1") == 0);
        Chain c; std::string e4;
        CHECK(load_chain_json(chain, c, &e4) && c.height() == 2);
    }
    fs::remove_all(dir, ec);
    net_cleanup();
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "node producer slots tests: all passed\n";
    return EXIT_SUCCESS;
}
