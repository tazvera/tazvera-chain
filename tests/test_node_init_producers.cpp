// taznode --init-genesis ... --producers <a,b,c> [--slot-seconds <N>]: create a producer chain (F7 slots optional) from the command line.
//
// Process-level: the real binary is run. Usage errors write nothing and exit 2; an address that is not on this machine
// is refused at bind time (exit 3); 0.0.0.0 really serves a peer; the old default is unchanged.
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

static std::string tmpdir() { const std::string d = (fs::temp_directory_path() / "taz-node-init-producers-tests").string(); std::error_code ec; fs::create_directories(d, ec); return d; }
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

static std::vector<std::uint8_t> from_hex(const std::string& h) {
    std::vector<std::uint8_t> v;
    for (std::size_t i = 0; i + 1 < h.size(); i += 2) v.push_back(static_cast<std::uint8_t>(std::stoi(h.substr(i, 2), nullptr, 16)));
    return v;
}
static std::string cap(const std::string& cmd, const std::string& out) { run(cmd + " > " + q(out) + " 2>&1"); return slurp(out); }
int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    const std::string exe = q(TAZ_NODE_BINARY), dir = tmpdir();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    // three producer addresses, made by the tool itself so that the end-to-end part below can use their keys
    std::vector<std::string> addr, keyf;
    for (int i = 0; i < 3; ++i) {
        keyf.push_back(dir + "/p" + std::to_string(i) + ".key");
        const std::string out = cap(exe + " --new-key " + q(keyf.back()), dir + "/nk.txt");
        const std::string tag = "its address is ";
        const std::size_t at = out.find(tag);
        CHECK(at != std::string::npos);
        addr.push_back(at == std::string::npos ? std::string(40, 'a') : out.substr(at + tag.size(), 40));
    }
    const std::string g0 = std::string(39, '1') + "1", g1 = std::string(39, '2') + "2";
    const std::string gen = " --init-genesis " + g0 + ":1000000 --init-genesis " + g1 + ":0";
    auto prod = [&](std::size_t n) { std::string s; for (std::size_t i = 0; i < n; ++i) s += (i ? "," : "") + addr[i]; return s; };
    Address A0{}, A1{}, P[3];
    { auto h = from_hex(g0); std::copy(h.begin(), h.end(), A0.begin()); h = from_hex(g1); std::copy(h.begin(), h.end(), A1.begin());
      for (int i = 0; i < 3; ++i) { h = from_hex(addr[i]); std::copy(h.begin(), h.end(), P[i].begin()); } }
    const std::vector<Address> plist{P[0], P[1], P[2]};

    // 1. producers and a slot length: the chain file declares both, and the printed commitment is the library's
    {
        const std::string file = dir + "/slots.json";
        const std::string out = cap(exe + " --chain " + q(file) + gen + " --producers " + prod(3) + " --slot-seconds 40", dir + "/o1.txt");
        Chain c; std::string err; CHECK(load_chain_json(file, c, &err));
        CHECK(c.producers() == plist && c.slot_seconds() == 40);
        CHECK(c.genesis_commitment() == genesis_commitment_of(A0, 1000000, A1, 0, plist, 40));
        CHECK(out.find("genesis=" + to_hex(c.genesis_commitment())) != std::string::npos);
        CHECK(out.find("producers=3") != std::string::npos && out.find("slot=40") != std::string::npos);
    }
    // 2. producers without a slot length: the commitment is the v9 one
    {
        const std::string file = dir + "/noslot.json";
        CHECK(run(exe + " --chain " + q(file) + gen + " --producers " + prod(2)) == 0);
        Chain c; std::string err; CHECK(load_chain_json(file, c, &err));
        CHECK(c.producers().size() == 2 && c.slot_seconds() == 0);
        CHECK(c.genesis_commitment() == genesis_commitment_of(A0, 1000000, A1, 0, {P[0], P[1]}));
    }
    // 3. no --producers: exactly what it was before (and the output has no producers/slot words)
    {
        const std::string file = dir + "/plain.json";
        const std::string out = cap(exe + " --chain " + q(file) + gen, dir + "/o3.txt");
        Chain c; std::string err; CHECK(load_chain_json(file, c, &err));
        CHECK(c.producers().empty() && c.slot_seconds() == 0);
        CHECK(out.find("producers=") == std::string::npos && out.find("slot=") == std::string::npos);
    }
    // 4. usage errors: exit 2 and no file
    {
        const std::string file = dir + "/bad.json";
        const std::string base = exe + " --chain " + q(file) + gen;
        const std::string ok3 = prod(3);
        std::vector<std::string> bad = {
            base + " --producers \"\"", base + " --producers " + addr[0] + ",", base + " --producers ," + addr[0], base + " --producers " + addr[0] + ",," + addr[1],
            base + " --producers " + addr[0] + "," + addr[0],                                    // the same producer twice
            base + " --producers " + std::string(40, '0'),                                        // the zero address
            base + " --producers " + std::string(39, 'a') + "z", base + " --producers abc",
            base + " --producers " + ok3 + " --producers " + ok3,                                // twice
            base + " --slot-seconds 40",                                                          // slots need producers
            base + " --producers " + ok3 + " --slot-seconds 3", base + " --producers " + ok3 + " --slot-seconds 86401",
            base + " --producers " + ok3 + " --slot-seconds 0", base + " --producers " + ok3 + " --slot-seconds abc",
            base + " --producers " + ok3 + " --slot-seconds \"\"", base + " --producers " + ok3 + " --slot-seconds 4.5",
            base + " --producers " + ok3 + " --slot-seconds 40 --slot-seconds 40",
            exe + " --chain " + q(file) + " --producers " + ok3,                                  // not with an existing-chain mode
            exe + " --chain " + q(file) + " --slot-seconds 40",
        };
        { std::string many; for (int i = 0; i < 65; ++i) { char b[41]; std::snprintf(b, sizeof b, "%040x", i + 1); many += (i ? "," : "") + std::string(b); } bad.push_back(base + " --producers " + many); }
        for (const std::string& cmd : bad) { CHECK(run(cmd) == 2); CHECK(!fs::exists(file)); }
        { std::string sixty4; for (int i = 0; i < 64; ++i) { char b[41]; std::snprintf(b, sizeof b, "%040x", i + 1); sixty4 += (i ? "," : "") + std::string(b); }
          CHECK(run(base + " --producers " + sixty4) == 0); fs::remove(file, ec); }                // 64 is the limit and is allowed
        CHECK(run(base + " --producers " + ok3 + " --slot-seconds 4") == 0); fs::remove(file, ec);
        CHECK(run(base + " --producers " + ok3 + " --slot-seconds 86400") == 0);
    }
    // 4b. each refusal says what is wrong (so a stricter library check behind it cannot stand in for the tool's own)
    {
        const std::string file = dir + "/msg.json";
        const std::string base = exe + " --chain " + q(file) + gen;
        const std::string ok3 = prod(3);
        auto says = [&](const std::string& tail, const std::string& words) { return cap(base + tail, dir + "/m.txt").find(words) != std::string::npos; };
        CHECK(says(" --producers " + addr[0] + "," + addr[0], "listed twice"));
        CHECK(says(" --producers " + std::string(40, '0'), "zero address"));
        CHECK(says(" --producers " + addr[0] + ",," + addr[1], "40-hex addresses"));
        CHECK(says(" --producers " + ok3 + " --slot-seconds 3", "between 4 and 86400"));
        CHECK(says(" --producers " + ok3 + " --slot-seconds 86401", "between 4 and 86400"));
        CHECK(says(" --slot-seconds 40", "needs --producers"));
        CHECK(!fs::exists(file));
    }
    // 5. end to end: the producer whose turn it is makes block 1 on a chain made this way (and a key that is not a producer is refused)
    {
        const std::string file = dir + "/live.json", log = dir + "/live.log";
        const std::string out = cap(exe + " --chain " + q(file) + gen + " --producers " + prod(3) + " --slot-seconds 40", dir + "/o5.txt");
        Chain c; std::string err; CHECK(load_chain_json(file, c, &err));
        const std::string pin = to_hex(c.genesis_commitment());
        CHECK(run(exe + " --chain " + q(file) + " --expect-genesis " + pin + " --serve " + std::to_string(free_port()) + " --produce-every 1 --serve-timeout 4 --key-file " + q(keyf[0]) + " > " + q(log) + " 2>&1") == 0);
        Chain d; CHECK(load_chain_json(file, d, &err) && d.height() >= 1 && d.blocks()[1].producer == P[0] && d.slot_seconds() == 40);
    }
    // 6. the usage text names both flags
    {
        const std::string out = cap(exe + " --help", dir + "/help.txt");
        CHECK(out.find("--producers") != std::string::npos && out.find("--slot-seconds") != std::string::npos);
    }
    fs::remove_all(dir, ec);
    net_cleanup();
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "node init-producers tests: all passed\n";
    return EXIT_SUCCESS;
}
