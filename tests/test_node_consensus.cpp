// Two or more REAL taznode processes running the protocol-4 consensus loop over real sockets.
//
//   1. four taznode processes (a 4-validator chain, one process per validator, each given its seat only through
//      --identity) connect to each other, vote, and commit blocks. Every process logs the votes it received from the
//      others, every chain file ends on the same blocks, and every block after the first carries a certificate.
//   2. restart (POSIX): one process is killed with SIGKILL after it has committed, started again on the same files, and
//      must resume at or after the place it was, never release a second, different vote for a height and round it already
//      voted in, learn the certificate of its tip from its peers, and commit again.
//   3. a protocol-3 chain is not affected: the consensus options are refused there, and a plain serve says nothing about
//      consensus.
#include "taz/chain.hpp"
#include "taz/consensus_certificate.hpp"
#include "taz/crypto.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <deque>
#include <map>
#include <set>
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
static std::string line2(const std::string& file) {
    std::istringstream in(slurp(file)); std::string l1, l2; std::getline(in, l1); std::getline(in, l2);
    while (!l2.empty() && (l2.back() == '\r' || l2.back() == ' ')) l2.pop_back();
    return l2;
}
static std::string address_of(const std::string& out) { const std::string t = "its address is "; const std::size_t at = out.find(t); return at == std::string::npos ? std::string(40, 'a') : out.substr(at + t.size(), 40); }
static std::uint16_t free_port() {
    Listener l; std::string e; if (!listen_loopback(0, l, &e)) std::exit(2);
    const std::uint16_t p = l.port; l.socket.close(); return p;
}
static bool wait_for(const std::string& file, const std::string& text, int seconds) {
    for (int i = 0; i < seconds * 10; ++i) { if (slurp(file).find(text) != std::string::npos) return true; std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
    return false;
}
// When a wait runs out, say what the node's log looked like, so a failure on a slow runner can be read afterwards.
static void show_tail(const std::string& what, const std::string& file, std::size_t n = 40) {
    std::cerr << what << "; the last log lines of " << file << ":\n";
    std::istringstream in(slurp(file)); std::deque<std::string> last; std::string ln;
    while (std::getline(in, ln)) { last.push_back(ln); if (last.size() > n) last.pop_front(); }
    for (const auto& l : last) std::cerr << "  | " << l << "\n";
}
static int count_of(const std::string& text, const std::string& needle) {
    int n = 0; for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n; return n;
}

// The highest chain height this node's log shows, whether it committed that height itself ("consensus: committed height=N") or took it
// from a peer by block sync ("height is now N"). A node that starts a little late catches up by sync and never commits the early
// heights itself, so "committed height=3" is the wrong question; "did its chain reach 3" is the right one.
static std::uint64_t highest_height_in(const std::string& log) {
    std::uint64_t best = 0;
    for (const char* key : {"consensus: committed height=", "height is now "}) {
        const std::string k(key);
        for (std::size_t at = log.find(k); at != std::string::npos; at = log.find(k, at + 1))
            best = std::max<std::uint64_t>(best, std::strtoull(log.c_str() + at + k.size(), nullptr, 10));
    }
    return best;
}

// Wait until the node's chain has reached height h, whether it committed that height itself or took it from a peer
// by block sync. A node that started a moment late never prints "committed height=2" for the early heights, so
// waiting for that line times out on a slow runner even though the chain is far ahead.
static bool wait_for_height(const std::string& file, std::uint64_t h, int seconds) {
    for (int i = 0; i < seconds * 10; ++i) {
        if (highest_height_in(slurp(file)) >= h) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

struct Cluster {
    std::string dir, exe, pin;
    std::vector<std::string> key, chain, log;
    std::vector<std::uint16_t> port;
    // One connection carries both directions, so each pair is dialled from one side only: node i dials the nodes after it.
    std::string cmd(int i, int serve_seconds) const {
        std::string c = exe + " --chain " + q(chain[i]) + " --expect-genesis " + pin + " --serve " + std::to_string(port[i]) +
                        " --identity " + q(key[i]) + " --consensus-timeout-ms 1000 --serve-timeout " + std::to_string(serve_seconds);
        for (int j = i + 1; j < 4; ++j) c += " --consensus-peer 127.0.0.1:" + std::to_string(port[j]);
        return c;
    }
};

static bool make_cluster(Cluster& cl, const std::string& name) {
    cl.exe = q(TAZ_NODE_BINARY);
    cl.dir = (fs::temp_directory_path() / ("taz-node-consensus-" + name)).string();
    std::error_code ec; fs::remove_all(cl.dir, ec); fs::create_directories(cl.dir, ec);
    std::vector<std::string> pub, addr;
    for (int i = 0; i < 6; ++i) {
        const std::string f = cl.dir + "/v" + std::to_string(i) + ".key";
        addr.push_back(address_of(cap(cl.exe + " --new-key " + q(f), cl.dir + "/nk.txt")));
        pub.push_back(line2(f));
        if (pub.back().size() != 64) return false;
        if (i < 4) cl.key.push_back(f);
    }
    const std::string base = cl.dir + "/genesis.json";
    const std::string accounts = " --init-genesis " + addr[4] + ":1000000 --init-genesis " + addr[5] + ":1000";
    if (run(cl.exe + " --chain " + q(base) + accounts + " --validators " + pub[0] + "," + pub[1] + "," + pub[2] + "," + pub[3] +
            " > " + q(cl.dir + "/init.txt") + " 2>&1") != 0) return false;
    Chain c; std::string err;
    if (!load_chain_json(base, c, &err)) return false;
    cl.pin = to_hex(c.genesis_commitment());
    // The node finds its own seat by its key, so the order of the key files is irrelevant.
    for (int i = 0; i < 4; ++i) {
        cl.chain.push_back(cl.dir + "/chain" + std::to_string(i) + ".json");
        fs::copy_file(base, cl.chain.back(), fs::copy_options::overwrite_existing, ec);
        cl.log.push_back(cl.dir + "/node" + std::to_string(i) + ".log");
        cl.port.push_back(free_port());
    }
    return true;
}

// highest (height, round) a node's log shows it was at
static std::pair<std::uint64_t, std::uint32_t> position_in(const std::string& log) {
    std::pair<std::uint64_t, std::uint32_t> best{0, 0};
    std::istringstream in(log); std::string line;
    auto number_after = [&](const std::string& key, std::uint64_t& out) {
        const std::size_t at = line.find(key); if (at == std::string::npos) return false;
        out = std::strtoull(line.c_str() + at + key.size(), nullptr, 10); return true; };
    while (std::getline(in, line)) {
        // A height taken from a peer by block sync ("height is now N") is this node's chain position too: a node
        // that is behind never enters a round for those heights, so its log has no consensus line for them.
        if (line.find("height is now ") != std::string::npos) {
            std::uint64_t hh = 0;
            if (number_after("height is now ", hh)) best = std::max(best, {hh, std::uint32_t{0}});
            continue;
        }
        if (line.find("consensus:") == std::string::npos) continue;
        std::uint64_t h = 0, r = 0;
        if (line.find("committed height=") != std::string::npos && number_after("height=", h)) { best = std::max(best, {h + 1, std::uint32_t{0}}); continue; }
        if (line.find(" received ") != std::string::npos) continue;     // what peers did says nothing about this node's position
        if (line.find("consensus: height ") != std::string::npos && line.find(" round ") != std::string::npos) {
            std::uint64_t hh = 0, rr = 0;
            if (number_after("consensus: height ", hh) && number_after(" round ", rr))
                best = std::max(best, {hh, static_cast<std::uint32_t>(rr)});
            continue;
        }
        if (line.find(" started at height ") != std::string::npos) {
            std::uint64_t rr = 0, hh = 0;
            if (number_after("round ", rr) && number_after("started at height ", hh)) best = std::max(best, {hh, static_cast<std::uint32_t>(rr)});
            continue;
        }
        if (number_after("height=", h) && number_after("round=", r)) best = std::max(best, {h, static_cast<std::uint32_t>(r)});
    }
    return best;
}

// every "prevote <x> height=H round=R" / "precommit ..." this node released: (step, H, R) -> the values voted
static std::map<std::string, std::set<std::string>> released_votes(const std::string& log) {
    std::map<std::string, std::set<std::string>> out;
    std::istringstream in(log); std::string line;
    while (std::getline(in, line)) {
        for (const char* step : {"consensus: prevote ", "consensus: precommit "}) {
            const std::size_t at = line.find(step);
            if (at == std::string::npos) continue;
            const std::string rest = line.substr(at + std::string(step).size());
            const std::size_t sp = rest.find(' ');
            if (sp == std::string::npos) continue;
            out[std::string(step) + rest.substr(sp + 1)].insert(rest.substr(0, sp));
        }
    }
    return out;
}

static void test_four_processes() {
    Cluster cl;
    CHECK(make_cluster(cl, "four"));
    if (cl.key.size() != 4) return;
    std::vector<std::thread> nodes;
    std::vector<int> rc(4, -1);
    for (int i = 0; i < 4; ++i)
        nodes.emplace_back([&, i] { rc[i] = run(cl.cmd(i, 50) + " > " + q(cl.log[i]) + " 2>&1"); });
    for (auto& t : nodes) t.join();
    for (int i = 0; i < 4; ++i) {
        const std::string log = slurp(cl.log[i]);
        CHECK(rc[i] == 0);
        CHECK(log.find("consensus: started as validator") != std::string::npos);
        if (highest_height_in(log) < 3) {   // say what the node did, so a failure on a slow runner can be read
            std::cerr << "node " << i << " never reached height 3 in 50 s; its last log lines:\n";
            std::istringstream tail(log); std::deque<std::string> last; std::string ln;
            while (std::getline(tail, ln)) { last.push_back(ln); if (last.size() > 30) last.pop_front(); }
            for (const auto& l : last) std::cerr << "  | " << l << "\n";
        }
        CHECK(highest_height_in(log) >= 3);
        // votes of other validators reached this process over the network, both kinds
        CHECK(count_of(log, "consensus: received prevote from validator") >= 3);
        CHECK(count_of(log, "consensus: received precommit from validator") >= 3);
        CHECK(log.find("peer identity=") != std::string::npos);
        Chain c; std::string err;
        CHECK(load_chain_json(cl.chain[i], c, &err));
        CHECK(c.height() >= 3);
        CHECK(c.finalized_height() >= 2);
        for (std::size_t h = 2; h < c.blocks().size(); ++h) CHECK(!c.blocks()[h].last_commit_certificate.empty());
    }
    Chain a, b, d, e;
    std::string err;
    CHECK(load_chain_json(cl.chain[0], a, &err) && load_chain_json(cl.chain[1], b, &err) && load_chain_json(cl.chain[2], d, &err) && load_chain_json(cl.chain[3], e, &err));
    const std::uint64_t common = std::min({a.height(), b.height(), d.height(), e.height()});
    CHECK(common >= 3);
    for (std::uint64_t h = 1; h <= common; ++h) {
        const Hash32 x = a.blocks()[h].hash();
        CHECK(x == b.blocks()[h].hash() && x == d.blocks()[h].hash() && x == e.blocks()[h].hash());
    }
    std::error_code ec; fs::remove_all(cl.dir, ec);
}

#ifndef _WIN32
static void spawn(const Cluster& cl, int i, int seconds, const std::string& log, const std::string& pidfile) {
    run("sh -c '" + cl.cmd(i, seconds) + " >> " + q(log) + " 2>&1 & echo $! > " + q(pidfile) + "'");
}

static void test_restart() {
    Cluster cl;
    CHECK(make_cluster(cl, "restart"));
    if (cl.key.size() != 4) return;
    std::vector<std::string> pidfile;
    for (int i = 0; i < 4; ++i) { pidfile.push_back(cl.dir + "/pid" + std::to_string(i)); spawn(cl, i, 100, cl.log[i], pidfile[i]); }   // lives longer than any wait below; the test kills them itself
    // wait until validator 3's chain has reached two heights (committed or synced), then kill it without any warning
    const bool two = wait_for_height(cl.log[3], 2, 60);
    if (!two) show_tail("node 3 did not reach height 2 in time", cl.log[3]);
    CHECK(two);
    run("kill -9 $(cat " + q(pidfile[3]) + ")");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));   // the others go on without it
    const std::string before = slurp(cl.log[3]);
    const auto position_before = position_in(before);
    CHECK(position_before.first >= 2);
    const std::string second_log = cl.dir + "/node3-restarted.log";
    spawn(cl, 3, 80, second_log, pidfile[3]);
    CHECK(wait_for(second_log, "consensus: started as validator", 30));
    const std::string after_start = slurp(second_log);
    // it comes back at the same place or later, never at an older round
    const std::size_t at = after_start.find("at height=");
    CHECK(at != std::string::npos);
    const std::uint64_t h = std::strtoull(after_start.c_str() + at + 10, nullptr, 10);
    const std::size_t rat = after_start.find("round=", at);
    const std::uint32_t r = static_cast<std::uint32_t>(std::strtoull(after_start.c_str() + rat + 6, nullptr, 10));
    CHECK(std::make_pair(h, r) >= position_before);
    // The others did not wait: while it was down they committed more heights, which it takes by block sync. It then
    // takes part again: it commits a height of its own, above everything it had seen before the kill.
    const bool again = wait_for(second_log, "consensus: committed height=", 60);
    if (!again) show_tail("the restarted node 3 did not commit again in time", second_log);
    CHECK(again);
    const std::string second = slurp(second_log);
    CHECK(position_in(second).first > position_before.first);
    // and the certificate of its chain tip (which is not in the chain file) comes from a peer
    CHECK(second.find("consensus: received certificate") != std::string::npos);
    // never two different votes for the same step, height and round, across the kill
    const auto old_votes = released_votes(before), new_votes = released_votes(second);
    std::map<std::string, std::set<std::string>> all = old_votes;
    for (const auto& [k, v] : new_votes) all[k].insert(v.begin(), v.end());
    for (const auto& [k, v] : all) CHECK(v.size() == 1);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    for (int i = 0; i < 4; ++i) run("kill $(cat " + q(pidfile[i]) + ") 2>/dev/null");
    std::this_thread::sleep_for(std::chrono::seconds(1));
    Chain c0, c3; std::string err;
    CHECK(load_chain_json(cl.chain[0], c0, &err));
    CHECK(load_chain_json(cl.chain[3], c3, &err));
    const std::uint64_t common = std::min(c0.height(), c3.height());
    CHECK(common >= 3);
    for (std::uint64_t k = 1; k <= common; ++k) CHECK(c0.blocks()[k].hash() == c3.blocks()[k].hash());
    std::error_code ec; fs::remove_all(cl.dir, ec);
}
#endif

static void test_protocol3_unchanged() {
    const std::string exe = q(TAZ_NODE_BINARY);
    const std::string dir = (fs::temp_directory_path() / "taz-node-consensus-p3").string();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    const std::string a0 = address_of(cap(exe + " --new-key " + q(dir + "/a.key"), dir + "/nk.txt"));
    const std::string a1 = address_of(cap(exe + " --new-key " + q(dir + "/b.key"), dir + "/nk.txt"));
    const std::string chain = dir + "/p3.json";
    CHECK(run(exe + " --chain " + q(chain) + " --init-genesis " + a0 + ":1000 --init-genesis " + a1 + ":10 > " + q(dir + "/i.txt") + " 2>&1") == 0);
    Chain c; std::string err; CHECK(load_chain_json(chain, c, &err));
    const std::string pin = to_hex(c.genesis_commitment());
    const std::string before = slurp(chain);
    // the consensus flags mean nothing on a protocol-3 chain and are refused, not ignored
    CHECK(run(exe + " --chain " + q(chain) + " --expect-genesis " + pin + " --serve " + std::to_string(free_port()) + " --consensus-peer 127.0.0.1:9 --serve-timeout 1 > " + q(dir + "/s.txt") + " 2>&1") == 2);
    CHECK(slurp(chain) == before);
    // a plain protocol-3 serve with no consensus flags still works and says nothing about consensus
    CHECK(run(exe + " --chain " + q(chain) + " --expect-genesis " + pin + " --serve " + std::to_string(free_port()) + " --serve-timeout 1 > " + q(dir + "/s2.txt") + " 2>&1") == 0);
    CHECK(slurp(dir + "/s2.txt").find("consensus") == std::string::npos);
    fs::remove_all(dir, ec);
}

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    test_protocol3_unchanged();
    test_four_processes();
#ifndef _WIN32
    test_restart();
#endif
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "node consensus tests: all passed\n";
    return 0;
}
