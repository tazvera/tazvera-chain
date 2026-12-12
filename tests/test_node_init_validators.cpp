// taznode --init-genesis ... --validators <pk1,pk2,pk3,pk4>: create a protocol-4 chain (validator set bound into the
// genesis commitment and the chain file, Slice 6b) from the command line.
//
// Process-level. A usage error writes nothing and exits 2. A node that loads a protocol-4 chain says so, and refuses to
// make blocks of its own on it (exit 3) until the consensus loop exists, instead of failing later in a confusing way.
// Chains made without --validators are unchanged.
#include "taz/chain.hpp"
#include "taz/crypto.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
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
static std::string cap(const std::string& cmd, const std::string& out) { run(cmd + " > " + q(out) + " 2>&1"); return slurp(out); }
static std::string line2(const std::string& file) {   // key file: line 2 = 64 hex public key
    std::istringstream in(slurp(file)); std::string l1, l2; std::getline(in, l1); std::getline(in, l2);
    while (!l2.empty() && (l2.back() == '\r' || l2.back() == ' ')) l2.pop_back();
    return l2;
}
static std::string address_of(const std::string& out) { const std::string t = "its address is "; const std::size_t at = out.find(t); return at == std::string::npos ? std::string(40, 'a') : out.substr(at + t.size(), 40); }

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const std::string exe = q(TAZ_NODE_BINARY);
    const std::string dir = (fs::temp_directory_path() / "taz-node-init-validators-tests").string();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);

    std::vector<std::string> pub, addr;
    for (int i = 0; i < 5; ++i) {
        const std::string f = dir + "/v" + std::to_string(i) + ".key";
        addr.push_back(address_of(cap(exe + " --new-key " + q(f), dir + "/nk.txt")));
        pub.push_back(line2(f));
        CHECK(pub.back().size() == 64);
    }
    const std::string accounts = " --init-genesis " + addr[0] + ":1000000 --init-genesis " + addr[1] + ":1000";
    auto list = [&](std::initializer_list<int> ix) { std::string s; for (int i : ix) s += (s.empty() ? "" : ",") + pub[i]; return s; };

    // 1. four keys make a protocol-4 chain: the file loads, has the set, and its commitment differs from the plain one
    const std::string v4 = dir + "/v4.json", plain = dir + "/plain.json";
    CHECK(run(exe + " --chain " + q(v4) + accounts + " --validators " + list({0, 1, 2, 3}) + " > " + q(dir + "/c1.txt") + " 2>&1") == 0);
    const std::string created = slurp(dir + "/c1.txt");
    CHECK(created.find("validators=4") != std::string::npos);
    CHECK(run(exe + " --chain " + q(plain) + accounts + " > " + q(dir + "/c2.txt") + " 2>&1") == 0);
    Chain c4, c3; std::string err;
    CHECK(load_chain_json(v4, c4, &err) && c4.protocol4() && c4.validator_set() && c4.validator_set()->validators.size() == 4);
    CHECK(load_chain_json(plain, c3, &err) && !c3.protocol4());
    CHECK(c4.genesis_commitment() != c3.genesis_commitment());
    CHECK(created.find(to_hex(c4.genesis_commitment())) != std::string::npos);
    CHECK(slurp(plain).find("genesis_validators") == std::string::npos);   // chains without --validators are unchanged

    // the order the keys are given in does not matter: the same set is the same chain
    const std::string v4b = dir + "/v4b.json";
    CHECK(run(exe + " --chain " + q(v4b) + accounts + " --validators " + list({3, 1, 0, 2}) + " > " + q(dir + "/c3.txt") + " 2>&1") == 0);
    Chain c4b; CHECK(load_chain_json(v4b, c4b, &err) && c4b.genesis_commitment() == c4.genesis_commitment());

    // 2. loading it says protocol-4 facts; a plain chain's line is unchanged
    const std::string pin4 = to_hex(c4.genesis_commitment()), pin3 = to_hex(c3.genesis_commitment());
    const std::string out4 = cap(exe + " --chain " + q(v4) + " --expect-genesis " + pin4, dir + "/l4.txt");
    CHECK(out4.find("taznode: loaded") != std::string::npos && out4.find("validators=4") != std::string::npos);
    const std::string out3 = cap(exe + " --chain " + q(plain) + " --expect-genesis " + pin3, dir + "/l3.txt");
    CHECK(out3.find("taznode: loaded") != std::string::npos && out3.find("validators=") == std::string::npos);
    CHECK(run(exe + " --chain " + q(v4) + " --expect-genesis " + pin3 + " > " + q(dir + "/sink.txt") + " 2>&1") == 3);   // the wrong pin still refuses

    // 3. bad input writes nothing and exits 2
    auto refuses = [&](const std::string& extra, const std::string& name) {
        const std::string f = dir + "/" + name + ".json";
        const int rc = run(exe + " --chain " + q(f) + accounts + extra + " > " + q(dir + "/sink.txt") + " 2>&1");
        return rc == 2 && !fs::exists(f);
    };
    CHECK(refuses(" --validators " + list({0, 1, 2}), "three"));
    CHECK(refuses(" --validators " + list({0, 1, 2, 3, 4}), "five"));
    CHECK(refuses(" --validators " + list({0, 1, 2, 2}), "dup"));
    CHECK(refuses(" --validators " + pub[0] + "," + pub[1] + "," + pub[2] + ",zz", "nothex"));
    CHECK(refuses(" --validators " + pub[0] + "," + pub[1] + "," + pub[2] + "," + std::string(64, '0'), "zerokey"));
    CHECK(refuses(" --validators " + list({0, 1, 2, 3}) + " --validators " + list({0, 1, 2, 3}), "twice"));
    // --validators belongs to --init-genesis only
    CHECK(run(exe + " --chain " + q(v4) + " --expect-genesis " + pin4 + " --validators " + list({0, 1, 2, 3}) + " > " + q(dir + "/sink.txt") + " 2>&1") == 2);

    // 4. a node does not make its own blocks on a protocol-4 chain yet: clear refusal, chain file untouched
    const std::string before = slurp(v4);
    const std::string seed_key = dir + "/v0.key";
    CHECK(run(exe + " --chain " + q(v4) + " --expect-genesis " + pin4 + " --key-file " + q(seed_key) + " --transfer " + addr[1] + ":5 > " + q(dir + "/t.txt") + " 2>&1") == 3);
    CHECK(slurp(dir + "/t.txt").find("protocol-4") != std::string::npos);
    CHECK(run(exe + " --chain " + q(v4) + " --expect-genesis " + pin4 + " --key-file " + q(seed_key) + " --serve 39177 --produce-every 5 --serve-timeout 1 > " + q(dir + "/s.txt") + " 2>&1") == 3);
    CHECK(slurp(v4) == before);

    fs::remove_all(dir, ec);
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "node init-validators tests: all passed\n";
    return EXIT_SUCCESS;
}
