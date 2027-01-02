// Slice 8 (docs/DESIGN-CONSENSUS.md): faults, restarts and partitions with four REAL taznode processes (POSIX only).
// Every validator-to-validator link goes through a small TCP relay in this test, which can cut or delay it.
//
// Three tests, one per scenario:
//   down  - one validator killed: the other three keep finalizing; a second one killed: the height stops (two of
//           four is not a quorum); both come back and catch up; afterwards no height holds two different blocks and
//           no validator ever released two votes for one (step, height, round).
//   late  - every message to and from one validator arrives four seconds late, far past the one-second phase
//           timeout: the other three must still finalize.
//   split - a 2|2 partition: neither half finalizes; after healing all four move on and still no height holds two
//           different blocks.
//
// Not covered here yet: a validator that answers WRONGLY, and old-round messages re-sent on purpose.
#ifdef _WIN32
#include <iostream>
int main() { std::cout << "node fault tests: all passed (skipped on Windows)\n"; return 0; }
#else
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

#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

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

// One relay per link: node a dials this port, the relay dials node b.
struct Relay {
    std::uint16_t port = 0, target = 0;
    std::atomic<bool> cut{false}, stop{false};
    std::atomic<int> delay_ms{0};
    int lfd = -1;
    std::thread th;
    std::vector<std::thread> conns;
    void start(std::uint16_t to) {
        target = to;
        lfd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (lfd < 0 || ::bind(lfd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(lfd, 16) != 0) std::exit(2);
        socklen_t n = sizeof a; ::getsockname(lfd, reinterpret_cast<sockaddr*>(&a), &n); port = ntohs(a.sin_port);
        ::fcntl(lfd, F_SETFD, FD_CLOEXEC);
        th = std::thread([this] {
            while (!stop) {
                pollfd p{lfd, POLLIN, 0};
                if (::poll(&p, 1, 100) <= 0) continue;
                const int in = ::accept(lfd, nullptr, nullptr);
                if (in < 0) continue;
                ::fcntl(in, F_SETFD, FD_CLOEXEC);
                if (cut) { ::close(in); continue; }
                conns.emplace_back([this, in] { pipe_one(in); });
            }
        });
    }
    void pipe_one(int in) {
        const int out = ::socket(AF_INET, SOCK_STREAM, 0);
        ::fcntl(out, F_SETFD, FD_CLOEXEC);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(target);
        if (out >= 0 && ::connect(out, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
            char buf[65536];
            while (!stop && !cut) {
                pollfd p[2] = {{in, POLLIN, 0}, {out, POLLIN, 0}};
                if (::poll(p, 2, 100) <= 0) continue;
                bool closed = false;
                for (int k = 0; k < 2 && !closed; ++k) {
                    if (!(p[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                    const ssize_t got = ::recv(p[k].fd, buf, sizeof buf, 0);
                    if (got <= 0) { closed = true; break; }
                    if (delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms.load()));
                    if (::send(p[1 - k].fd, buf, static_cast<std::size_t>(got), MSG_NOSIGNAL) != got) closed = true;
                }
                if (closed) break;
            }
        }
        if (out >= 0) ::close(out);
        ::close(in);
    }
    ~Relay() { stop = true; if (th.joinable()) th.join(); for (auto& c : conns) if (c.joinable()) c.join(); if (lfd >= 0) ::close(lfd); }
};

struct Net {
    std::string dir, pin;
    std::vector<std::string> key, chain, log;
    std::vector<std::uint16_t> port;
    std::map<std::pair<int, int>, Relay> link;
    std::vector<pid_t> pid = std::vector<pid_t>(4, 0);

    bool make(const std::string& name) {
        const std::string exe = q(TAZ_NODE_BINARY);
        dir = (fs::temp_directory_path() / ("taz-node-faults-" + name)).string();
        std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
        std::vector<std::string> pub, addr;
        for (int i = 0; i < 6; ++i) {
            const std::string f = dir + "/v" + std::to_string(i) + ".key";
            addr.push_back(address_of(cap(exe + " --new-key " + q(f), dir + "/nk.txt")));
            pub.push_back(line2(f));
            if (i < 4) key.push_back(f);
        }
        const std::string base = dir + "/genesis.json";
        if (run(exe + " --chain " + q(base) + " --init-genesis " + addr[4] + ":1000000 --init-genesis " + addr[5] + ":1000 --validators " +
                pub[0] + "," + pub[1] + "," + pub[2] + "," + pub[3] + " > " + q(dir + "/init.txt") + " 2>&1") != 0) return false;
        Chain c; std::string err;
        if (!load_chain_json(base, c, &err)) return false;
        pin = to_hex(c.genesis_commitment());
        for (int i = 0; i < 4; ++i) {
            chain.push_back(dir + "/chain" + std::to_string(i) + ".json");
            fs::copy_file(base, chain.back(), fs::copy_options::overwrite_existing, ec);
            log.push_back(dir + "/node" + std::to_string(i) + ".log");
            port.push_back(free_port());
        }
        for (int i = 0; i < 4; ++i) for (int j = i + 1; j < 4; ++j) link[{i, j}].start(port[j]);
        return true;
    }
    void start(int i) {
        std::vector<std::string> a = {TAZ_NODE_BINARY, "--chain", chain[i], "--expect-genesis", pin, "--serve", std::to_string(port[i]),
            "--identity", key[i], "--consensus-timeout-ms", "1000", "--serve-timeout", "1200"};
        for (int j = i + 1; j < 4; ++j) { a.push_back("--consensus-peer"); a.push_back("127.0.0.1:" + std::to_string(link[{i, j}].port)); }
        std::vector<char*> argv; for (auto& s : a) argv.push_back(s.data()); argv.push_back(nullptr);
        const int fd = ::open(log[i].c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        const pid_t p = ::fork();
        if (p == 0) { ::dup2(fd, 1); ::dup2(fd, 2); ::execv(argv[0], argv.data()); ::_exit(127); }
        ::close(fd); pid[i] = p;
    }
    void kill(int i) { if (pid[i] > 0) { ::kill(pid[i], SIGKILL); ::waitpid(pid[i], nullptr, 0); pid[i] = 0; } }
    ~Net() { for (int i = 0; i < 4; ++i) kill(i); }
    std::uint64_t height(int i) const { return highest_height_in(slurp(log[i])); }
    bool reach(int i, std::uint64_t h, int seconds) const {
        for (int t = 0; t < seconds * 10; ++t) { if (height(i) >= h) return true; std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
        show_tail("node " + std::to_string(i) + " never reached height " + std::to_string(h), log[i]);
        return false;
    }
    void partition(bool on) { for (auto& [ab, r] : link) if ((ab.first < 2) != (ab.second < 2)) r.cut = on; }
    // Stop everything, reload every chain file, and require that no height holds two different blocks.
    void check_no_fork() {
        for (int i = 0; i < 4; ++i) kill(i);
        std::map<std::uint64_t, std::set<std::string>> seen;
        for (int i = 0; i < 4; ++i) {
            Chain c; std::string err;
            CHECK(load_chain_json(chain[i], c, &err));
            for (std::size_t h = 0; h < c.blocks().size(); ++h) seen[h].insert(to_hex(c.blocks()[h].hash()));
            for (const auto& [slot, values] : released_votes(slurp(log[i]))) CHECK(values.size() == 1); // never two votes for one slot
        }
        for (const auto& [h, hashes] : seen) CHECK(hashes.size() == 1);
    }
};
static void settle(int s) { std::this_thread::sleep_for(std::chrono::seconds(s)); }

// one validator down: the other three finalize; two down: finality halts; both return and catch up
static void test_down_and_return() {
    Net n; CHECK(n.make("down"));
    for (int i = 0; i < 4; ++i) n.start(i);
    for (int i = 0; i < 4; ++i) CHECK(n.reach(i, 2, 60));
    n.kill(3);
    const std::uint64_t at1 = n.height(0);
    for (int i = 0; i < 3; ++i) CHECK(n.reach(i, at1 + 4, 90));   // at least one of these heights had node 3 as proposer
    n.kill(2);
    settle(5);
    const std::uint64_t h0 = n.height(0), h1 = n.height(1);
    settle(20);
    CHECK(n.height(0) == h0 && n.height(1) == h1);                // two of four is not a quorum
    n.start(2); n.start(3);
    const std::uint64_t target = std::max(h0, h1) + 3;
    for (int i = 0; i < 4; ++i) CHECK(n.reach(i, target, 120));
    n.check_no_fork();
}
// one validator whose every message arrives far later than the phase timeout
static void test_late_validator() {
    Net n; CHECK(n.make("late"));
    for (auto& [ab, r] : n.link) if (ab.first == 3 || ab.second == 3) r.delay_ms = 4000;
    for (int i = 0; i < 4; ++i) n.start(i);
    for (int i = 0; i < 3; ++i) CHECK(n.reach(i, 4, 120));
    n.check_no_fork();
}
// a 2|2 split: neither half finalizes; after healing all four converge
static void test_partition() {
    Net n; CHECK(n.make("split"));
    for (int i = 0; i < 4; ++i) n.start(i);
    for (int i = 0; i < 4; ++i) CHECK(n.reach(i, 2, 60));
    n.partition(true);
    settle(5);
    std::vector<std::uint64_t> before; for (int i = 0; i < 4; ++i) before.push_back(n.height(i));
    settle(20);
    for (int i = 0; i < 4; ++i) CHECK(n.height(i) == before[i]);
    n.partition(false);
    const std::uint64_t target = *std::max_element(before.begin(), before.end()) + 3;
    for (int i = 0; i < 4; ++i) CHECK(n.reach(i, target, 150));
    n.check_no_fork();
}

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    if (only.empty() || only == "down") test_down_and_return();
    if (only.empty() || only == "late") test_late_validator();
    if (only.empty() || only == "split") test_partition();
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "node fault tests: all passed\n";
    return 0;
}
#endif
