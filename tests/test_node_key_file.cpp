// taznode key file: the private seed must not be readable by other users, creation must never overwrite or follow a
// link, and using a key file that other users can read says so (it does not refuse: existing devnet keys keep working).
//
// Process-level. The mode checks run on POSIX only (a Windows file has ACLs, not a mode).
#include "taz/net.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#ifndef _WIN32
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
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

static std::string address_of(const std::string& out) { const std::string t = "its address is "; const std::size_t at = out.find(t); return at == std::string::npos ? std::string(40, 'a') : out.substr(at + t.size(), 40); }

int main() {
    std::string e; if (!taz::net_startup(&e)) return EXIT_FAILURE;
    const std::string exe = q(TAZ_NODE_BINARY);
    const std::string dir = (fs::temp_directory_path() / "taz-node-key-file-tests").string();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    const std::string key = dir + "/a.key";

    // 1. a new key file: two lines of 64 hex, readable and writable by its owner only
    const std::string made = cap(exe + " --new-key " + q(key), dir + "/n1.txt");
    CHECK(made.find("its address is ") != std::string::npos);
    const std::string content = slurp(key);
    CHECK(content.size() == 130 && content[64] == '\n' && content[129] == '\n');
#ifndef _WIN32
    struct stat st{};
    CHECK(::stat(key.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(made.find("seed") == std::string::npos || made.find(content.substr(0, 64)) == std::string::npos);   // the seed is never printed

    // 2. never overwrite, never follow a link (also not a dangling one)
    CHECK(run(exe + " --new-key " + q(key) + " > " + q(dir + "/n2.txt") + " 2>&1") == 2);
    CHECK(slurp(key) == content);
    const std::string target = dir + "/elsewhere.key", link = dir + "/link.key";
    CHECK(::symlink(target.c_str(), link.c_str()) == 0);
    CHECK(run(exe + " --new-key " + q(link) + " > " + q(dir + "/n3.txt") + " 2>&1") != 0);
    CHECK(!fs::exists(target));
    // a file that cannot be created (missing directory) fails without leaving anything behind
    CHECK(run(exe + " --new-key " + q(dir + "/nope/b.key") + " > " + q(dir + "/n4.txt") + " 2>&1") != 0);
    CHECK(!fs::exists(dir + "/nope"));
#endif

    // 3. using a key file: a bad size or shape is refused; a group/world-readable one is used but warned about
    const std::string addr = address_of(made);
    const std::string bob = std::string(40, 'b');
    const std::string chain = dir + "/c.json";
    const std::string mk = exe + " --chain " + q(chain) + " --init-genesis " + addr + ":1000000 --init-genesis " + bob + ":1000";
    CHECK(run(mk + " > " + q(dir + "/g.txt") + " 2>&1") == 0);
    std::string pin;   // the commitment is printed by the creation line
    {   const std::string g = slurp(dir + "/g.txt"); const std::size_t at = g.find("genesis=");
        pin = at == std::string::npos ? std::string(64, '0') : g.substr(at + 8, 64); }
    auto transfer = [&](const std::string& keyfile, const std::string& out) {
        return run(exe + " --chain " + q(chain) + " --expect-genesis " + pin + " --key-file " + q(keyfile) + " --transfer " + bob + ":5 > " + q(out) + " 2>&1");
    };
    CHECK(transfer(key, dir + "/t1.txt") == 0);
    CHECK(slurp(dir + "/t1.txt").find("readable by") == std::string::npos);   // an owner-only key: no warning
    {   std::ofstream big(dir + "/big.key", std::ios::binary); big << std::string(1 << 20, 'a'); }
    CHECK(transfer(dir + "/big.key", dir + "/t2.txt") == 2);
    CHECK(slurp(dir + "/t2.txt").find("too large") != std::string::npos);
#ifndef _WIN32
    const std::string loose = dir + "/loose.key";
    { std::ofstream out(loose, std::ios::binary); out << content; }
    CHECK(::chmod(loose.c_str(), 0644) == 0);
    CHECK(transfer(loose, dir + "/t3.txt") == 0);                                  // still works
    const std::string warned = slurp(dir + "/t3.txt");
    CHECK(warned.find("readable by other users") != std::string::npos && warned.find("chmod 600") != std::string::npos);
    CHECK(warned.find(content.substr(0, 64)) == std::string::npos);                // and the warning never prints the seed
#endif

    fs::remove_all(dir, ec);
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "node key file tests: all passed\n";
    return EXIT_SUCCESS;
}
