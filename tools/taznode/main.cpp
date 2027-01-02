// taznode — the first, deliberately small, node binary.
//
// It loads the chain through load_chain_at_startup() (which refuses to load without a trusted genesis
// commitment) and prints what it loaded. Nothing listens by default: peer networking and the read-only
// loopback HTTP API are explicit opt-in modes.
#include "taz/startup.hpp"
#include "taz/crypto.hpp"
#include "taz/consensus_validator_set.hpp"
#include "taz/consensus_runtime.hpp"
#include "taz/export.hpp"
#include "taz/persist.hpp"
#include "taz/net.hpp"
#include "taz/fork.hpp"
#include "taz/auth.hpp"
#include "taz/api.hpp"
#include "taz/mempool.hpp"
#include "taz/tx_relay.hpp"
#include "taz/peer_limits.hpp"
#include "taz/tls.hpp"
#include "taz/tls_transport.hpp"
#include "taz/node_core_queue.hpp"
#include <algorithm>
#include <array>
#include <condition_variable>
#include <future>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <atomic>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <fstream>
#include <thread>
#include <shared_mutex>
#include <mutex>
#include <iostream>
#include <string>
#include <vector>
#include <utility>

namespace {

constexpr const char* kUsage =
    "usage: taznode --chain <file> --expect-genesis <64 hex>\n"
    "       taznode --chain <file> --init-genesis <40 hex address>:<amount> --init-genesis <40 hex>:<amount>\n"
    "\n"
    "  --chain <file>            the chain file to load or create\n"
    "  --expect-genesis <hex>    the genesis commitment you trust, taken from outside the file\n"
    "  --init-genesis <a>:<n>    create a new chain with these two genesis accounts (use exactly twice)\n"
    "  --producers <a,b,...>     with --init-genesis: 1..64 producer addresses (40 hex each, in this order) that alone may sign blocks\n"
    "  --slot-seconds <n>        with --producers (4..86400): a producer silent for n seconds loses its turn to the next one (F7);\n"
    "                            use about 4 x the block interval. Part of the genesis: every node of the chain must use the same\n"
    "  --validators <k1,k2,k3,k4> with --init-genesis: make a protocol-4 chain with this validator set: exactly four different\n"
    "                            public keys (64 hex each, any order). Part of the genesis and of its commitment. A node cannot make\n"
    "                            blocks on such a chain yet (no consensus loop in this build)\n"
    "  --key-file <path>         prototype key file: line 1 = 64 hex private seed, line 2 = 64 hex public key\n"
    "  --new-key <path>          make a new key file and print its address, then stop (never overwrites)\n"
    "  --transfer <a>:<n>        produce one block with a transfer from the key's address to <a>\n"
    "  --sign-transfer <a>:<n>   print signed transfer JSON for POST /tx, then stop (does not write the chain)\n"
    "  --sign-asset-transfer <id>:<a> print signed asset-transfer JSON for POST /tx, then stop (no chain write)\n"
    "  --sign-accept-veto <account>  print a signed veto-acceptance JSON for POST /tx, then stop (no chain write):\n"
    "                            the signer is the veto key that was offered, <account> is the account that offered it\n"
    "  --register-asset <k>:<h>  produce one block that registers an asset owned by the key's address:\n"
    "                            <k> = kind 1 land, 2 vehicle, 3 invoice, 4 other; <h> = 64 hex SHA-256 of the document\n"
    "                            (prints the asset id)\n"
    "  --transfer-asset <id>:<a> produce one block that gives the asset <id> (64 hex) to the address <a> (40 hex);\n"
    "                            the key must be the asset's current owner\n"
    "  --listen <port>           wait for one peer on 127.0.0.1:<port>, sync, then stop\n"
    "  --listen-on <address>     with --listen or --serve: the IPv4 address to wait on instead of 127.0.0.1\n"
    "                            (0.0.0.0 = every interface; plaintext unless TLS options are supplied)\n"
    "  --serve <port>            stay up: accept peers one at a time (see --max-peers)\n"
    "  --produce-every <seconds> with --serve (1..3600): make an empty block every N seconds, signed with --key-file\n"
    "                            (a chain that declares producers needs the key of one of them); then --max-peers\n"
    "                            does not apply unless given, and --serve-timeout still stops the node\n"
    "  --api <port>              HTTP API on 127.0.0.1 (disabled by default). Alone: read-only, GET only. With --serve and --produce-every:\n"
    "                            POST /tx enters this producer's next block; with --peer and --every it enters the pool and relays upstream\n"
    "  --api-allow-origin <origin> allow exact browser Origin (repeatable; default: none)\n"
    "  --max-peers <n>           how many peers --serve accepts before stopping (default 5)\n"
    "  --sync-budget-blocks <n>  process-wide inbound sync block-work units per 60s (default 800; range 1..1000000)\n"
    "  --serve-timeout <s>       stop waiting for peers after this many seconds (default: no limit)\n"
    "  --tls-cert <path>         TLS local certificate PEM (requires --tls-key and one peer trust option)\n"
    "  --tls-key <path>          TLS local private key PEM; never generated automatically\n"
    "  --tls-ca <path>           verify peer chain and server DNS/IP name against this CA PEM (mutually exclusive with fingerprint)\n"
    "  --tls-fingerprint <hex>   pin peer leaf certificate SHA-256 fingerprint (64 hex characters)\n"
    "  --tls-server-name <name>  with --peer and --tls-ca: expected DNS identity; defaults to the peer IPv4 address\n"
    "  --peer <address>:<port>   connect to that IPv4 address and port, sync, then stop (gives up on an address that\n"
    "                            does not answer after 10 seconds); a bare <port> means 127.0.0.1:<port>\n"
    "  --every <seconds>         with --peer: minimum reconnect interval; failures back off to 300s (or base if higher)\n"
    "  --retries <n>             with --every: how many failures to survive before giving up (default 3, 0 = forever)\n"
    "  --consensus-peer <a>:<p>  with --serve on a protocol-4 chain: dial this validator (repeatable). A node whose --identity key is one\n"
    "                            of the chain's four validators runs the consensus loop; its seat comes only from that key.\n"
    "                            One connection carries both directions, so list each pair on ONE side only (for example every\n"
    "                            node lists the validators after it): two nodes dialling each other at the same moment wait on each other\n"
    "  --consensus-timeout-ms <n> with --serve on a protocol-4 chain: base phase timeout, 100..60000 (default 3000; doubles each round)\n"
    "  --consensus-state <path>  with --serve on a protocol-4 chain: the durable anti-double-sign record (default <chain file>.consensus).\n"
    "                            Never delete it while the chain lives: it is what stops this validator from voting twice\n"
    "  --identity <keyfile>      sign the handshake with this key, so a peer knows which key is speaking\n"
    "  --require-identity        refuse any peer that does not prove an identity (needs --identity)\n"
    "  --allow-peer <address>    allow this 40-hex peer address (repeatable; needs --require-identity)\n"
    "  --allow-peer-file <path>  read allowed 40-hex peer addresses, one per line\n"
    "  --help                    this text\n"
    "\n"
    "Loading a node that cannot name its chain does not start: without --expect-genesis it exits non-zero.\n"
    "Creating a chain needs no pin, because there is nothing yet to trust; it prints the commitment it made.\n"
    "Creation never overwrites: if the chain file already exists, it exits non-zero and leaves it alone.\n";

int usage_error(const std::string& why) {
    std::cerr << "taznode: " << why << "\n\n" << kUsage;
    return 2;
}

// from_hex() maps every character it is given, including ones that are not hex at all ("z" becomes a byte),
// so every caller must check the text first. This is that check.
bool is_hex(const std::string& s) {
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}
bool is_hex64(const std::string& s) { return s.size() == 64 && is_hex(s); }

std::vector<std::uint8_t> from_hex(const std::string& s) {
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return c - 'A' + 10;
    };
    std::vector<std::uint8_t> out;
    out.reserve(s.size() / 2);
    for (std::size_t i = 0; i + 1 < s.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>((nib(s[i]) << 4) | nib(s[i + 1])));
    return out;
}

bool parse_address(const std::string& s, taz::Address& out) {
    if (s.size() != 40 || !is_hex(s)) return false;
    const std::vector<std::uint8_t> raw = from_hex(s);
    if (raw.size() != out.size()) return false;
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = raw[i];
    return true;
}

// Reads "seed hex" on line 1 and "public key hex" on line 2. Prototype only: a real node must keep keys in
// memory it controls, not in a file next to the chain. Reading both means the node never has to derive the
// public key from the seed, which the crypto layer does not expose today.
// One clock, one place: the fork path and the production path must agree about "now".
std::int64_t now_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch()).count();
}

// A key file is two lines of 64 hex (about 130 bytes). Anything much larger is not a key file; refusing it before
// reading keeps a wrong path (a chain file, a log, a device) from being slurped into memory.
constexpr std::uintmax_t kMaxKeyFileBytes = 4096;

// Create a NEW key file that only its owner can read. POSIX: O_EXCL (never overwrites, and a symlink at the path, even a
// dangling one, makes it fail instead of writing the seed through the link) with mode 0600 from the first byte, then
// fsync. Windows has no mode bits; the file gets the folder's ACL, and a pre-existing file is refused.
bool write_new_key_file(const std::string& path, const std::string& text, std::string& why) {
#ifndef _WIN32
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { why = (errno == EEXIST) ? "the key file already exists; refusing to overwrite it" : "cannot create the key file"; return false; }
    bool ok = true;
    std::size_t done = 0;
    while (ok && done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n <= 0) ok = false; else done += static_cast<std::size_t>(n);
    }
    ok = ok && ::fsync(fd) == 0;
    ok = (::close(fd) == 0) && ok;
    if (!ok) { ::unlink(path.c_str()); why = "cannot write the key file"; return false; }
    return true;
#else
    if (std::ifstream(path)) { why = "the key file already exists; refusing to overwrite it"; return false; }
    std::ofstream out(path, std::ios::binary);
    if (!out) { why = "cannot create the key file"; return false; }
    out << text;
    out.flush();
    if (!out) { why = "cannot write the key file"; return false; }
    return true;
#endif
}

bool read_key_file(const std::string& path, taz::PrivKey& sk, taz::PubKey& pk, std::string& why) {
    {
        std::error_code size_ec;
        const std::uintmax_t size = std::filesystem::file_size(path, size_ec);
        if (!size_ec && size > kMaxKeyFileBytes) { why = "the key file is too large to be a key file"; return false; }
    }
#ifndef _WIN32
    {   // Still used if loose (existing devnet keys must keep working), but say so: the seed can be read by others.
        struct stat st{};
        if (::stat(path.c_str(), &st) == 0 && (st.st_mode & (S_IRWXG | S_IRWXO)) != 0)
            std::cerr << "taznode: warning: the key file " << path << " is readable by other users; run: chmod 600 " << path << "\n";
    }
#endif
    std::ifstream in(path);
    if (!in) { why = "cannot open the key file"; return false; }
    std::string seed_hex, pub_hex;
    std::getline(in, seed_hex);
    std::getline(in, pub_hex);
    auto trim = [](std::string& v) {
        while (!v.empty() && (v.back() == '\r' || v.back() == ' ' || v.back() == '\t')) v.pop_back();
        std::size_t i = 0;
        while (i < v.size() && (v[i] == ' ' || v[i] == '\t')) ++i;
        v.erase(0, i);
    };
    trim(seed_hex); trim(pub_hex);
    if (seed_hex.size() != 64 || pub_hex.size() != 64 || !is_hex(seed_hex) || !is_hex(pub_hex)) {
        why = "the key file needs 64 hex characters on each of two lines";
        return false;
    }
    std::vector<std::uint8_t> raw_seed = from_hex(seed_hex);   // not const: it is wiped below
    const std::vector<std::uint8_t> raw_pub = from_hex(pub_hex);
    if (raw_seed.size() != sk.size() || raw_pub.size() != pk.size()) { why = "the key file is not hex"; return false; }
    for (std::size_t i = 0; i < sk.size(); ++i) sk[i] = raw_seed[i];
    for (std::size_t i = 0; i < pk.size(); ++i) pk[i] = raw_pub[i];
    // Wipe the originals. The earlier version copied raw_seed into a local, wiped the copy, and left the real
    // bytes in memory — a wipe that looks right and does nothing.
    taz::secure_wipe(raw_seed);
    std::fill(seed_hex.begin(), seed_hex.end(), '\0');
    return true;
}

bool sign_transaction(taz::Transaction& tx, const taz::PrivKey& sk, const taz::PubKey& pk, std::string& why) {
    const std::vector<std::uint8_t> signable = tx.signable_bytes();
    if (!taz::sign(sk, signable, tx.signature)) { why = "the key cannot sign (is the key file right?)"; return false; }
    if (!taz::verify(pk, signable, tx.signature)) {
        why = "the key file is inconsistent: that public key does not belong to that seed";
        return false;
    }
    return true;
}

bool parse_amount(const std::string& s, taz::Amount& out) {
    // uint64_t has 20 decimal digits. Check each multiply/add before performing it so the
    // full representable range is accepted and values above it are rejected without wraparound.
    if (s.empty() || s.size() > 20) return false;
    constexpr taz::Amount max_value = std::numeric_limits<taz::Amount>::max();
    taz::Amount v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const taz::Amount digit = static_cast<taz::Amount>(c - '0');
        if (v > (max_value - digit) / 10) return false;
        v = v * 10 + digit;
    }
    out = v;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string chain_file;
    std::string expect_hex;
    std::vector<std::string> init_specs;
    std::string key_file;
    std::string transfer_spec, sign_transfer_spec;
    std::string register_spec, transfer_asset_spec, sign_asset_transfer_spec;
    std::string listen_port;
    std::string listen_on_address = "127.0.0.1";   // --listen-on; loopback unless the operator names another address
    bool seen_listen_on = false;
    std::string serve_port;
    std::string api_port_text;
    std::vector<std::string> api_allow_origins;
    std::string max_peers_text;
    std::string serve_timeout_text;
    std::string sync_budget_blocks_text;
    bool seen_sync_budget_blocks = false;
    std::string produce_every_text;   // --produce-every
    std::string producers_text, slot_seconds_text;   // --producers, --slot-seconds (only with --init-genesis)
    bool seen_producers = false, seen_slot_seconds = false;
    std::string validators_text; bool seen_validators = false;   // --validators (only with --init-genesis)
    bool seen_produce_every = false;
    std::string every_text;
    std::string retries_text;
    std::string identity_file;
    std::vector<std::string> consensus_peers;
    std::string consensus_timeout_text, consensus_state_path;
    std::vector<std::string> allow_peer_texts;
    std::vector<std::string> allow_peer_files;
    std::set<std::string> allowed_peers;
    bool allowlist_enabled = false;
    bool require_identity = false;
    std::string peer_port;       // --peer as given: "<port>" or "<address>:<port>"
    taz::TlsConfig tls_config;
    std::string tls_server_name;
    bool seen_tls_cert=false, seen_tls_key=false, seen_tls_ca=false, seen_tls_fingerprint=false, seen_tls_server_name=false;
    bool seen_peer = false;
    bool seen_chain = false, seen_pin = false, seen_key = false, seen_transfer = false, seen_api = false;
    bool seen_register = false, seen_transfer_asset = false;
    bool seen_sign_transfer = false, seen_sign_asset_transfer = false, seen_sign_accept_veto = false;
    std::string sign_accept_veto_spec;
    std::string new_key_file;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") { std::cout << kUsage; return 0; }
        // A flag given twice is an operator mistake; silently taking the last one hides it.
        if (a == "--chain" && i + 1 < argc) {
            if (seen_chain) return usage_error("--chain was given twice");
            seen_chain = true; chain_file = argv[++i]; continue;
        }
        if (a == "--expect-genesis" && i + 1 < argc) {
            if (seen_pin) return usage_error("--expect-genesis was given twice");
            seen_pin = true; expect_hex = argv[++i]; continue;
        }
        if (a == "--producers" && i + 1 < argc) {
            if (seen_producers) return usage_error("--producers was given twice");
            seen_producers = true; producers_text = argv[++i]; continue;
        }
        if (a == "--validators" && i + 1 < argc) {
            if (seen_validators) return usage_error("--validators was given twice");
            seen_validators = true; validators_text = argv[++i]; continue;
        }
        if (a == "--slot-seconds" && i + 1 < argc) {
            if (seen_slot_seconds) return usage_error("--slot-seconds was given twice");
            seen_slot_seconds = true; slot_seconds_text = argv[++i]; continue;
        }
        if (a == "--init-genesis" && i + 1 < argc) { init_specs.push_back(argv[++i]); continue; }
        if (a == "--key-file" && i + 1 < argc) {
            if (seen_key) return usage_error("--key-file was given twice");
            seen_key = true; key_file = argv[++i]; continue;
        }
        if (a == "--new-key" && i + 1 < argc) {
            if (!new_key_file.empty()) return usage_error("--new-key was given twice");
            new_key_file = argv[++i]; continue;
        }
        if (a == "--listen" && i + 1 < argc) { listen_port = argv[++i]; continue; }
        if (a == "--serve" && i + 1 < argc) { serve_port = argv[++i]; continue; }
        if (a == "--api" && i + 1 < argc) {
            if (seen_api) return usage_error("--api was given twice");
            seen_api = true; api_port_text = argv[++i]; continue;
        }
        if (a == "--api-allow-origin" && i + 1 < argc) {
            const std::string origin = argv[++i];
            if (origin == "*") return usage_error("--api-allow-origin does not accept '*'");
            const bool http = origin.rfind("http://", 0) == 0;
            const bool https = origin.rfind("https://", 0) == 0;
            const std::size_t scheme = https ? 8u : (http ? 7u : 0u);
            if (scheme == 0 || origin.size() == scheme)
                return usage_error("--api-allow-origin must be an exact http:// or https:// origin");
            for (std::size_t n = scheme; n < origin.size(); ++n) {
                const unsigned char c = static_cast<unsigned char>(origin[n]);
                if (c <= 0x20 || c == 0x7f || c == '/' || c == '?' || c == '#' ||
                    c == '@' || c == '*' || c == '\\' || c == ',')
                    return usage_error("--api-allow-origin must contain only an origin, without path or credentials");
            }
            api_allow_origins.push_back(origin);
            continue;
        }
        if (a == "--max-peers" && i + 1 < argc) { max_peers_text = argv[++i]; continue; }
        if (a == "--sync-budget-blocks" && i + 1 < argc) {
            if (seen_sync_budget_blocks) return usage_error("--sync-budget-blocks was given twice");
            seen_sync_budget_blocks = true;
            sync_budget_blocks_text = argv[++i];
            continue;
        }
        if (a == "--serve-timeout" && i + 1 < argc) { serve_timeout_text = argv[++i]; continue; }
        if (a == "--every" && i + 1 < argc) { every_text = argv[++i]; continue; }
        if (a == "--retries" && i + 1 < argc) { retries_text = argv[++i]; continue; }
        if (a == "--identity" && i + 1 < argc) { identity_file = argv[++i]; continue; }
        if (a == "--consensus-peer" && i + 1 < argc) { consensus_peers.emplace_back(argv[++i]); continue; }
        if (a == "--consensus-timeout-ms" && i + 1 < argc) {
            if (!consensus_timeout_text.empty()) return usage_error("--consensus-timeout-ms was given twice");
            consensus_timeout_text = argv[++i]; continue;
        }
        if (a == "--consensus-state" && i + 1 < argc) {
            if (!consensus_state_path.empty()) return usage_error("--consensus-state was given twice");
            consensus_state_path = argv[++i]; continue;
        }
        if (a == "--allow-peer" && i + 1 < argc) { allowlist_enabled = true; allow_peer_texts.emplace_back(argv[++i]); continue; }
        if (a == "--allow-peer-file" && i + 1 < argc) { allowlist_enabled = true; allow_peer_files.emplace_back(argv[++i]); continue; }
        if (a == "--require-identity") { require_identity = true; continue; }
        if (a == "--tls-cert" && i + 1 < argc) {
            if (seen_tls_cert) return usage_error("--tls-cert was given twice");
            seen_tls_cert=true; tls_config.certificate_file=argv[++i]; continue;
        }
        if (a == "--tls-key" && i + 1 < argc) {
            if (seen_tls_key) return usage_error("--tls-key was given twice");
            seen_tls_key=true; tls_config.private_key_file=argv[++i]; continue;
        }
        if (a == "--tls-ca" && i + 1 < argc) {
            if (seen_tls_ca) return usage_error("--tls-ca was given twice");
            seen_tls_ca=true; tls_config.ca_file=argv[++i]; continue;
        }
        if (a == "--tls-fingerprint" && i + 1 < argc) {
            if (seen_tls_fingerprint) return usage_error("--tls-fingerprint was given twice");
            seen_tls_fingerprint=true; tls_config.peer_fingerprint=argv[++i]; continue;
        }
        if (a == "--tls-server-name" && i + 1 < argc) {
            if (seen_tls_server_name) return usage_error("--tls-server-name was given twice");
            seen_tls_server_name=true; tls_server_name=argv[++i];
            if (tls_server_name.empty()) return usage_error("--tls-server-name cannot be empty");
            continue;
        }
        if (a == "--peer" && i + 1 < argc) {
            if (seen_peer) return usage_error("--peer was given twice");
            seen_peer = true; peer_port = argv[++i];
            if (peer_port.empty()) return usage_error("--peer wants <address>:<port> or a port, not nothing");
            continue;
        }
        if (a == "--transfer" && i + 1 < argc) {
            if (seen_transfer) return usage_error("--transfer was given twice");
            seen_transfer = true; transfer_spec = argv[++i]; continue;
        }
        if (a == "--sign-transfer" && i + 1 < argc) {
            if (seen_sign_transfer) return usage_error("--sign-transfer was given twice");
            seen_sign_transfer = true; sign_transfer_spec = argv[++i]; continue;
        }
        if (a == "--sign-asset-transfer" && i + 1 < argc) {
            if (seen_sign_asset_transfer) return usage_error("--sign-asset-transfer was given twice");
            seen_sign_asset_transfer = true; sign_asset_transfer_spec = argv[++i]; continue;
        }
        if (a == "--sign-accept-veto" && i + 1 < argc) {
            if (seen_sign_accept_veto) return usage_error("--sign-accept-veto was given twice");
            seen_sign_accept_veto = true; sign_accept_veto_spec = argv[++i]; continue;
        }
        if (a == "--produce-every" && i + 1 < argc) {
            if (seen_produce_every) return usage_error("--produce-every was given twice");
            seen_produce_every = true; produce_every_text = argv[++i]; continue;
        }
        if (a == "--listen-on" && i + 1 < argc) {
            if (seen_listen_on) return usage_error("--listen-on was given twice");
            seen_listen_on = true; listen_on_address = argv[++i]; continue;
        }
        if (a == "--register-asset" && i + 1 < argc) {
            if (seen_register) return usage_error("--register-asset was given twice");
            seen_register = true; register_spec = argv[++i]; continue;
        }
        if (a == "--transfer-asset" && i + 1 < argc) {
            if (seen_transfer_asset) return usage_error("--transfer-asset was given twice");
            seen_transfer_asset = true; transfer_asset_spec = argv[++i]; continue;
        }
        return usage_error("unknown argument \"" + a + "\"");
    }
    std::size_t sync_budget_block_limit = 800;
    if (seen_sync_budget_blocks) {
        std::uint64_t parsed = 0;
        const char* begin = sync_budget_blocks_text.data();
        const char* end = begin + sync_budget_blocks_text.size();
        const auto result = std::from_chars(begin, end, parsed);
        if (result.ec != std::errc{} || result.ptr != end || parsed == 0 || parsed > 1000000)
            return usage_error("--sync-budget-blocks must be a decimal number from 1 to 1000000");
        sync_budget_block_limit = static_cast<std::size_t>(parsed);
    }
    if (!api_allow_origins.empty() && api_port_text.empty())
        return usage_error("--api-allow-origin requires --api");
    const bool tls_enabled = seen_tls_cert || seen_tls_key || seen_tls_ca || seen_tls_fingerprint;
    if (tls_enabled) {
        if (!seen_tls_cert || !seen_tls_key)
            return usage_error("TLS requires both --tls-cert and --tls-key");
        if (seen_tls_ca == seen_tls_fingerprint)
            return usage_error("TLS requires exactly one of --tls-ca or --tls-fingerprint");
        if (listen_port.empty() && serve_port.empty() && peer_port.empty())
            return usage_error("TLS options require --listen, --serve or --peer");
    }
    if (seen_tls_server_name && (peer_port.empty() || !seen_tls_ca))
        return usage_error("--tls-server-name requires --peer together with --tls-ca");
    // Each one-shot action is exclusive: produce one block OR print one signed JSON transaction.
    const bool production_asked = seen_transfer || seen_register || seen_transfer_asset;
    const bool signing_asked = seen_sign_transfer || seen_sign_asset_transfer || seen_sign_accept_veto;
    const bool one_shot_asked = production_asked || signing_asked;
    if ((seen_transfer ? 1 : 0) + (seen_register ? 1 : 0) + (seen_transfer_asset ? 1 : 0) +
        (seen_sign_transfer ? 1 : 0) + (seen_sign_asset_transfer ? 1 : 0) + (seen_sign_accept_veto ? 1 : 0) > 1)
        return usage_error("choose exactly one of --transfer, --register-asset, --transfer-asset, --sign-transfer, --sign-asset-transfer or --sign-accept-veto");
    if ((seen_producers || seen_slot_seconds) && init_specs.empty())
        return usage_error("--producers and --slot-seconds belong to --init-genesis: they are part of a new chain's genesis and cannot be changed later");
    if (seen_validators && init_specs.empty())
        return usage_error("--validators belongs to --init-genesis: the validator set is part of a new chain's genesis and cannot be changed later");
    if (seen_slot_seconds && !seen_producers)
        return usage_error("--slot-seconds needs --producers: slots decide which producer's turn it is");
    if (seen_produce_every && serve_port.empty())
        return usage_error("--produce-every needs --serve: it is what a node that stays up does between peers");
    if (seen_listen_on && listen_port.empty() && serve_port.empty())
        return usage_error("--listen-on needs --listen or --serve (it is the address they wait on)");
    // Validate allowlist configuration before loading the chain or opening sockets. Empty files mean deny all.
    if (allowlist_enabled && !require_identity)
        return usage_error("--allow-peer and --allow-peer-file require --require-identity");
    auto add_allowed_peer = [&](const std::string& value, const std::string& source) -> bool {
        taz::Address address{};
        if (!parse_address(value, address)) {
            std::cerr << "taznode: invalid peer address in " << source
                      << ": expected exactly 40 hexadecimal characters\n";
            return false;
        }
        allowed_peers.insert(taz::to_hex(address));
        return true;
    };
    for (const std::string& value : allow_peer_texts)
        if (!add_allowed_peer(value, "--allow-peer")) return 2;
    for (const std::string& path : allow_peer_files) {
        std::ifstream in(path);
        if (!in) return usage_error("cannot open peer allowlist file: " + path);
        std::string line;
        std::size_t line_number = 0;
        while (std::getline(in, line)) {
            ++line_number;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            std::size_t first = 0;
            while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) ++first;
            line.erase(0, first);
            if (line.empty()) continue;
            if (!add_allowed_peer(line, path + ":" + std::to_string(line_number))) return 2;
        }
        if (in.bad()) return usage_error("cannot read peer allowlist file: " + path);
    }

    // Making a key needs no chain, so this is handled before that check and then stops.
    if (!new_key_file.empty()) {
        if (seen_chain || !init_specs.empty() || one_shot_asked || seen_listen_on || !peer_port.empty() || !listen_port.empty() ||
            !serve_port.empty() || !api_port_text.empty() || !api_allow_origins.empty() || seen_key || !identity_file.empty() || tls_enabled)
            return usage_error("--new-key makes a key and stops; it cannot be combined with other actions");
        if (std::filesystem::exists(std::filesystem::symlink_status(new_key_file)))   // also a dangling symlink
            return usage_error("the key file already exists; refusing to overwrite it");
        taz::PrivKey sk{};
        taz::PubKey pk{};
        if (!taz::generate_keypair(sk, pk)) {
            std::cerr << "taznode: could not generate a key\n";
            return 3;
        }
        {
            std::string why;
            if (!write_new_key_file(new_key_file, taz::to_hex(sk) + "\n" + taz::to_hex(pk) + "\n", why)) {
                std::cerr << "taznode: " << why << "\n";
                return 3;
            }
        }
        // The address is what an operator shares. The seed is NOT printed: it is already in the file, and a seed
        // on a terminal ends up in scrollback, shell history and screenshots.
        std::cout << "taznode: wrote a new key to " << new_key_file << "\n"
                  << "taznode: its address is " << taz::to_hex(taz::address_from_pubkey(pk)) << "\n"
                  << "taznode: keep that file private; anyone with it can spend from this address\n";
        return 0;
    }
    if (chain_file.empty()) return usage_error("--chain is required");

    // Creating a chain: no pin is needed, because there is nothing to trust yet. The commitment this prints is
    // what an operator hands to everyone else, and what this node will demand on every later start.
    if (!init_specs.empty()) {
        if (!api_port_text.empty() || tls_enabled || !listen_port.empty() || !serve_port.empty() || !peer_port.empty() || one_shot_asked)
            return usage_error("--init-genesis creates a chain and cannot be combined with API, TLS, peer networking or transaction actions");
        if (init_specs.size() != 2) return usage_error("--init-genesis must be given exactly twice");
        taz::Address a0{}, a1{};
        taz::Amount n0 = 0, n1 = 0;
        const std::size_t c0 = init_specs[0].find(':');
        const std::size_t c1 = init_specs[1].find(':');
        if (c0 == std::string::npos || c1 == std::string::npos) return usage_error("--init-genesis wants <address>:<amount>");
        if (!parse_address(init_specs[0].substr(0, c0), a0) || !parse_address(init_specs[1].substr(0, c1), a1))
            return usage_error("a genesis address must be 40 hex characters");
        if (!parse_amount(init_specs[0].substr(c0 + 1), n0) || !parse_amount(init_specs[1].substr(c1 + 1), n1))
            return usage_error("a genesis amount must be a decimal number");
        std::vector<taz::Address> producers;
        std::uint32_t slot_seconds = 0;
        if (seen_producers) {
            std::size_t from = 0;
            for (;;) {
                const std::size_t comma = producers_text.find(',', from);
                const std::string one = producers_text.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
                taz::Address p{};
                if (!parse_address(one, p)) return usage_error("--producers wants 40-hex addresses separated by commas (no spaces, no empty entries)");
                if (p == taz::Address{}) return usage_error("a producer cannot be the zero address");
                for (const taz::Address& q : producers)
                    if (q == p) return usage_error("the same producer is listed twice");
                producers.push_back(p);
                if (producers.size() > 64) return usage_error("--producers: at most 64 producers");
                if (comma == std::string::npos) break;
                from = comma + 1;
            }
        }
        if (seen_slot_seconds) {
            taz::Amount v = 0;
            if (!parse_amount(slot_seconds_text, v) || v < taz::MIN_SLOT_SECONDS || v > taz::MAX_SLOT_SECONDS)
                return usage_error("--slot-seconds must be a whole number between 4 and 86400");
            slot_seconds = static_cast<std::uint32_t>(v);
        }
        // Protocol 4: exactly four distinct public keys. The order given does not matter; the set is stored sorted by
        // address, which is the one spelling the chain file and the loader accept.
        taz::ValidatorSetManifest validator_set;
        if (seen_validators) {
            std::size_t from = 0;
            for (;;) {
                const std::size_t comma = validators_text.find(',', from);
                const std::string one = validators_text.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
                if (!is_hex64(one)) return usage_error("--validators wants 64-hex public keys separated by commas (no spaces, no empty entries)");
                const std::vector<std::uint8_t> kb = from_hex(one);
                taz::PubKey key{};
                for (std::size_t k = 0; k < key.size(); ++k) key[k] = kb[k];
                validator_set.validators.push_back({taz::address_from_pubkey(key), key, 1});
                if (validator_set.validators.size() > taz::kProtocol4ValidatorCount) return usage_error("--validators: exactly 4 public keys");
                if (comma == std::string::npos) break;
                from = comma + 1;
            }
            std::sort(validator_set.validators.begin(), validator_set.validators.end(),
                      [](const taz::ValidatorSetEntry& x, const taz::ValidatorSetEntry& y) { return x.address < y.address; });
            std::string why;
            if (!taz::validate_validator_set(validator_set, &why)) return usage_error("--validators: " + why);
        }
        taz::Chain fresh;
        if (!fresh.init_genesis(a0, n0, a1, n1, producers, slot_seconds)) return usage_error("genesis could not be created (same address twice?)");
        if (seen_validators) {
            const taz::ChainResult set = fresh.set_validator_set(validator_set);
            if (!set.ok) return usage_error("--validators: " + set.error);
        }
        std::string save_err;
        if (!taz::save_chain_json(fresh, chain_file, &save_err, true)) {
            std::cerr << "taznode: cannot write " << chain_file << ": " << save_err << "\n";
            return 3;
        }
        std::cout << "taznode: created chain=" << chain_file
                  << " height=" << fresh.height()
                  << " genesis=" << taz::to_hex(fresh.genesis_commitment());
        if (!producers.empty()) std::cout << " producers=" << producers.size();
        if (slot_seconds != 0) std::cout << " slot=" << slot_seconds;
        if (seen_validators) std::cout << " validators=" << validator_set.validators.size();
        std::cout << "\n";
        return 0;
    }
    if (expect_hex.empty()) return usage_error("--expect-genesis is required: a node must be able to name its chain");
    if (!is_hex64(expect_hex)) return usage_error("--expect-genesis must be 64 hex characters");

    const std::vector<std::uint8_t> raw = from_hex(expect_hex);
    taz::Hash32 pin{};
    if (raw.size() != pin.size()) return usage_error("--expect-genesis must be 64 hex characters");
    for (std::size_t i = 0; i < pin.size(); ++i) pin[i] = raw[i];

    taz::StartupConfig cfg;
    cfg.chain_file = chain_file;
    cfg.trusted_genesis = pin;

    taz::Chain chain;
    std::string err;
    const taz::StartupResult r = taz::load_chain_at_startup(cfg, chain, &err);
    if (!r.ok) {
        std::cerr << "taznode: " << (err.empty() ? r.error : err) << "\n";
        return 3;                                   // refused: wrong chain, unreadable file, or no pin
    }
    // These one-shot/producer modes do not run the validator consensus path. Protocol-4 blocks must be
    // proposed and committed by the --serve runtime, never written directly by a CLI shortcut.
    if (chain.protocol4() && (production_asked || seen_produce_every)) {
        std::cerr << "taznode: protocol-4 blocks must be produced through the validator consensus runtime; "
                     "one-shot production and --produce-every are refused\n";
        return 3;
    }

    if (!signing_asked) {
    // One block an operator can compare with the release notes without opening a file.
    std::cout << "taznode: loaded"
              << " chain_id=" << taz::CHAIN_ID
              << " protocol=" << taz::PROTOCOL_VERSION
              << " core=" << taz::CORE_VERSION
              << " height=" << chain.height()
              << " genesis=" << taz::to_hex(chain.genesis_commitment())
              << " state_root=" << taz::to_hex(chain.state().state_root());
    if (chain.protocol4())
        std::cout << " validators=" << chain.validator_set()->validators.size() << " finalized=" << chain.finalized_height();
    std::cout << "\n";

    }

    // The HTTP API is a separate, explicitly enabled read-only mode. It never shares the chain with
    // block production or peer sync, so its concurrent readers always observe a stable Chain object.
    if (!api_port_text.empty() && serve_port.empty() && peer_port.empty() && listen_port.empty()) {
        if (tls_enabled || !listen_port.empty() || !serve_port.empty() || !peer_port.empty() || seen_transfer || seen_register || seen_transfer_asset || signing_asked ||
            !every_text.empty() || !retries_text.empty() || !max_peers_text.empty() || !serve_timeout_text.empty())
            return usage_error("--api is a read-only service mode; do not combine it with peer sync or transaction one-shot commands");
        unsigned int value = 0;
        const auto parsed = std::from_chars(api_port_text.data(), api_port_text.data() + api_port_text.size(), value);
        if (api_port_text.empty() || parsed.ec != std::errc{} ||
            parsed.ptr != api_port_text.data() + api_port_text.size() || value == 0 || value > 65535)
            return usage_error("--api port must be a decimal number between 1 and 65535");
        taz::ApiServer api;
        if (!api.start(chain, static_cast<std::uint16_t>(value), api_allow_origins, &err)) {
            std::cerr << "taznode: cannot start HTTP API: " << err << "\n";
            return 3;
        }
        std::cout << "taznode: read-only HTTP API listening on 127.0.0.1:" << api.port() << std::endl;
        api.wait();
        return 0;
    }

    // ---- talk to peers ----
    // Deliberately small: one peer at a time, no threads, no peer list, no discovery. --listen serves exactly one
    // peer and stops; --serve keeps accepting, one after another, up to --max-peers. Both use the same per-peer
    // routine, so the rules cannot drift between the two modes.
    // Checked before the mode block: "--max-peers 3" on its own is a mistake whether or not a mode was given,
    // and skipping the block would have let it through as a plain load.
    if (!max_peers_text.empty() && serve_port.empty()) return usage_error("--max-peers only means something with --serve");
    if (!serve_timeout_text.empty() && serve_port.empty() && listen_port.empty())
        return usage_error("--serve-timeout only means something with --serve or --listen");
    if (!every_text.empty() && peer_port.empty()) return usage_error("--every only means something with --peer");
    if (!retries_text.empty() && every_text.empty()) return usage_error("--retries only means something with --every");
    // A node that demands an identity while offering none would be asking for what it does not give.
    if (require_identity && identity_file.empty())
        return usage_error("--require-identity needs --identity: this node would demand what it does not offer");
    if (!listen_port.empty() || !serve_port.empty() || !peer_port.empty()) {
        const int given = (!listen_port.empty() ? 1 : 0) + (!serve_port.empty() ? 1 : 0) + (!peer_port.empty() ? 1 : 0);
        if (given > 1) return usage_error("--listen, --serve and --peer are three different modes; pick one");
        if (seen_transfer || signing_asked)
            return usage_error("transaction one-shot commands cannot be combined with --listen, --serve or --peer");
        if (seen_register || seen_transfer_asset)
            return usage_error("--register-asset and --transfer-asset do one thing and stop; they cannot be combined with --listen, --serve or --peer");

        if (seen_listen_on) {
            if (!peer_port.empty()) return usage_error("--listen-on is the address --listen and --serve wait on; --peer connects and does not listen");
            if (!taz::is_ipv4_address(listen_on_address))
                return usage_error("--listen-on wants an IPv4 address such as 127.0.0.1 or 0.0.0.0, not \"" + listen_on_address + "\"");
        }
        auto parse_port = [](const std::string& text, std::uint16_t& out) -> bool {
            taz::Amount value = 0;
            if (!parse_amount(text, value) || value == 0 || value > 65535) return false;
            out = static_cast<std::uint16_t>(value);
            return true;
        };
        std::uint16_t port = 0;
        std::string port_text = !listen_port.empty() ? listen_port : (!serve_port.empty() ? serve_port : peer_port);
        std::string peer_address = "127.0.0.1";   // what the old form, --peer <port>, always meant
        if (!peer_port.empty()) {
            const std::size_t colon = peer_port.rfind(':');
            if (colon != std::string::npos) {
                // The strict check from --listen-on, so both flags mean the same by "an IPv4 address".
                peer_address = peer_port.substr(0, colon);
                port_text = peer_port.substr(colon + 1);
                if (!taz::is_ipv4_address(peer_address))
                    return usage_error("--peer wants <address>:<port> with a dotted-quad IPv4 address such as 192.0.2.10:7001, not \"" + peer_port + "\"");
            }
        }
        if (!peer_port.empty() && seen_tls_ca)
            tls_config.peer_name = seen_tls_server_name ? tls_server_name : peer_address; // CA mode authenticates the configured DNS/IP identity.
        if (!parse_port(port_text, port)) return usage_error("the port must be a number between 1 and 65535");

        std::uint64_t serve_timeout = 0;      // 0 = wait for ever, as a real node does
        if (!serve_timeout_text.empty()) {
            taz::Amount value = 0;
            if (!parse_amount(serve_timeout_text, value) || value == 0 || value > 3600)
                return usage_error("--serve-timeout must be between 1 and 3600 seconds");
            serve_timeout = value;
        }

        std::uint64_t produce_every = 0;      // 0 = this node makes no blocks of its own
        if (seen_produce_every) {
            taz::Amount value = 0;
            if (!parse_amount(produce_every_text, value) || value == 0 || value > 3600)
                return usage_error("--produce-every must be between 1 and 3600 seconds");
            produce_every = value;
        }

        std::uint64_t max_peers = 5;
        if (!max_peers_text.empty()) {
            taz::Amount value = 0;
            if (!parse_amount(max_peers_text, value) || value == 0 || value > 1000)
                return usage_error("--max-peers must be between 1 and 1000");
            max_peers = value;
        }

        // --api next to --serve accepts transactions for local production. With --peer it accepts transactions
        // for upstream relay; standalone --api remains read-only.
        std::uint16_t api_port = 0;
        const bool serve_api = !api_port_text.empty();
        if (serve_api && !peer_port.empty() && every_text.empty())
            return usage_error("--api with --peer needs --every so the relay stays available for transaction submissions");
        if (serve_api) {
            if (produce_every == 0 && peer_port.empty())
                return usage_error("--api with --serve needs --produce-every; with --peer it accepts transactions for upstream relay");
            if (!parse_port(api_port_text, api_port)) return usage_error("--api port must be a decimal number between 1 and 65535");
            if (api_port == port)
                return usage_error("--api port must differ from the peer port");
        }
        // Consensus flags: only on --serve with a protocol-4 chain. Refused, never ignored, anywhere else.
        const bool consensus_flags = !consensus_peers.empty() || !consensus_timeout_text.empty() || !consensus_state_path.empty();
        std::vector<std::pair<std::string, std::uint16_t>> consensus_dial;
        std::int64_t consensus_timeout_ms = 3000;
        if (consensus_flags) {
            if (serve_port.empty()) return usage_error("--consensus-peer, --consensus-timeout-ms and --consensus-state only mean something with --serve");
            if (!chain.protocol4()) return usage_error("the consensus options need a protocol-4 chain (one made with --validators); this chain has no validator set");
            if (tls_enabled) return usage_error("the consensus options cannot be combined with TLS yet");
            if (produce_every != 0) return usage_error("--produce-every and the consensus options are different ways to make blocks; pick one");
            for (const std::string& spec : consensus_peers) {
                const std::size_t colon = spec.rfind(':');
                std::uint16_t peer_p = 0;
                if (colon == std::string::npos || !taz::is_ipv4_address(spec.substr(0, colon)) || !parse_port(spec.substr(colon + 1), peer_p))
                    return usage_error("--consensus-peer wants <IPv4 address>:<port>, not \"" + spec + "\"");
                consensus_dial.emplace_back(spec.substr(0, colon), peer_p);
            }
            if (!consensus_timeout_text.empty()) {
                taz::Amount value = 0;
                if (!parse_amount(consensus_timeout_text, value) || value < 100 || value > 60000)
                    return usage_error("--consensus-timeout-ms must be between 100 and 60000");
                consensus_timeout_ms = static_cast<std::int64_t>(value);
            }
        }
        // The chain and the pool are shared with the API threads. The chain is written under chain_lock
        // exclusively — the core thread in serve mode (every peer exchange asks it), and the --peer mode
        // exchange thread, which is that mode's only worker; every other reader takes it shared.
        // Order everywhere: chain, then pool.
        std::shared_mutex chain_lock;
        std::mutex pool_lock;
        taz::Mempool pool;
        taz::TxRelayState tx_relay_state;
        taz::ApiServer api;
        auto prune_pool = [&]() {
            // The pool is pruned against the chain it will serve, so the chain read happens under the shared
            // lock, taken before the pool lock: the order the rest of the node uses.
            std::shared_lock<std::shared_mutex> reading(chain_lock);
            std::lock_guard<std::mutex> guard(pool_lock);
            pool.prune_stale(chain.state(), chain.height());
            pool.drop_expired(chain.height() + 1);
        };

        // A producing node signs with the key it was given. Check that key now, before the port is opened: a node that
        // would only find out at its first block that it has no right to make one has been running for nothing.
        taz::PrivKey produce_sk{};
        taz::PubKey produce_pk{};
        if (produce_every != 0) {
            if (!key_file.empty()) {
                std::string why;
                if (!read_key_file(key_file, produce_sk, produce_pk, why)) return usage_error(why);
            }
            if (!chain.producers().empty()) {
                if (key_file.empty())
                    return usage_error("this chain declares producers, so --produce-every needs --key-file: a block must be signed by one of them");
                const taz::Address me = taz::address_from_pubkey(produce_pk);
                if (std::find(chain.producers().begin(), chain.producers().end(), me) == chain.producers().end())
                    return usage_error("the key in --key-file is not one of this chain's declared producers");
            } else if (!key_file.empty()) {
                std::cerr << "taznode: note: this chain declares no producers, so its blocks are not signed; --key-file is not used\n";
            }
        }

        taz::PrivKey identity_sk{};
        taz::PubKey identity_public{};
        bool have_identity = false;
        if (!identity_file.empty()) {
            std::string why;
            taz::PubKey identity_pk{};
            if (!read_key_file(identity_file, identity_sk, identity_pk, why))
                return usage_error("identity key: " + why);
            taz::PubKey derived_identity_pk{};
            if (!taz::public_from_private(identity_sk, derived_identity_pk) || derived_identity_pk != identity_pk)
                return usage_error("identity key file is inconsistent: the public key does not belong to the private seed");
            identity_public = derived_identity_pk;
            have_identity = true;
        }

        // The consensus loop: only a --serve node on a protocol-4 chain whose --identity key is one of the four validators.
        // The seat is found by that key; nothing about it is read from the chain file but the public set.
        std::unique_ptr<taz::ConsensusRuntime> consensus;
        auto consensus_clock = [&]() {
            return taz::ConsensusClock{
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                now_seconds()};
        };
        if (!serve_port.empty() && chain.protocol4()) {
            bool is_member = false;
            if (have_identity)
                for (const auto& v : chain.validator_set()->validators) if (v.public_key == identity_public) is_member = true;
            if (!is_member) {
                if (consensus_flags) return usage_error("the consensus options need --identity with the key of one of the chain's validators");
                std::cerr << "taznode: note: this is a protocol-4 chain and this node has no validator key (--identity); it syncs but takes no part in consensus\n";
            } else {
                taz::ConsensusRuntimeConfig ccfg;
                ccfg.safety_path = consensus_state_path.empty() ? chain_file + ".consensus" : consensus_state_path;
                ccfg.key = identity_sk;
                ccfg.public_key = identity_public;
                ccfg.timeout_base_ms = consensus_timeout_ms;
                ccfg.persist_chain = [&](std::string* e) { return taz::save_chain_json(chain, chain_file, e); };
                ccfg.log = [](const std::string& line) { std::cout << "taznode: " << line << std::endl; };
                consensus = std::make_unique<taz::ConsensusRuntime>(chain, ccfg);
                std::string cwhy;
                if (!consensus->start(consensus_clock(), &cwhy)) {
                    std::cerr << "taznode: cannot start consensus: " << cwhy << "\n";
                    return 3;
                }
            }
        }
        // A consensus node is dialled by its validator peers several times a second, far above the anonymous-peer budgets;
        // it uses its own, still bounded, budgets (600 attempts per minute per source address, and per proven key).
        taz::PeerRateLimiter::Config cons_ip_cfg; cons_ip_cfg.max_attempts_per_window = 600; cons_ip_cfg.failures_before_cooldown = 50;
        taz::PeerRateLimiter consensus_ip_limits(cons_ip_cfg);
        taz::AuthenticatedPeerSyncLimiter::Config cons_id_cfg; cons_id_cfg.max_attempts_per_window = 600;
        taz::AuthenticatedPeerSyncLimiter consensus_id_limits(cons_id_cfg);

        std::string net_err;
        if (!taz::net_startup(&net_err)) return usage_error("network start failed: " + net_err);
        if (tls_enabled) {
            std::string tls_check_error;
            auto preflight = peer_port.empty()
                ? taz::TlsContext::make_server(tls_config, &tls_check_error)
                : taz::TlsContext::make_client(tls_config, &tls_check_error);
            if (!preflight) {
                std::cerr << "taznode: TLS configuration failed: " << tls_check_error << "\n";
                taz::net_cleanup();
                return 3;
            }
        }

        // Built per peer, not once: after adopting a peer's chain our height changes, and telling the next peer
        // the old height would be a lie it acts on.

        // Block-by-block sync: the node that is ahead sends only the blocks the other one is missing, one
        // message each. The receiver knows how many to expect from the hello heights, so no end marker is
        // needed, and every block goes through accept_block() — the same validation a block from disk gets.
        constexpr std::uint64_t kMaxBlocksPerSync = 200;   // keeps one conversation short; the next poll continues
        constexpr auto kSyncTimeBudget = std::chrono::seconds(60);
        constexpr std::size_t kSyncByteBudget = 4u * 1024u * 1024u;
        taz::GlobalSyncBudget::Config sync_budget_config;
        sync_budget_config.max_blocks_per_window = sync_budget_block_limit;
        taz::GlobalSyncBudget global_sync_budget(sync_budget_config); // one aggregate budget shared across all peer sessions
        // Node threading: the budgets and limiters below are touched by more than one thread now — peer threads
        // read the wire, the core applies and admits, the accept thread charges the per-IP budget — and none of
        // these objects locks internally. One mutex guards each, taken at the call sites and never held together
        // with the chain or pool locks (which are taken while these are not).
        std::mutex sync_budget_mutex;    // guards global_sync_budget
        std::mutex sync_limiter_mutex;   // guards authenticated_sync_limits and consensus_id_limits
        std::mutex ip_limits_mutex;      // guards the per-IP PeerRateLimiter in use (accept thread, core)
        // Block sync, separated into the two units it is made of (node threading): the chain work reads our
        // chain and never touches the socket; the network read and write touch the socket and never the chain.
        // The exchange below interleaves them exactly as it always has; the units are what later steps hand to
        // the peer thread (reads) and the core (chain work).

        // CHAIN WORK: the JSON of one block we owe a peer, or why we cannot send it. Never touches the socket.
        // The chain read takes the shared lock: an outbound exchange runs on a thread of its own now, and the
        // core writes the chain under the write lock while it runs.
        auto sync_block_text = [&](std::uint64_t wanted) -> std::optional<std::string> {
            std::string text;
            {
                std::shared_lock<std::shared_mutex> reading(chain_lock);
                const taz::Block* found = nullptr;
                // v9.1: blocks are stored in height order from 0, so block `wanted` sits at index `wanted`
                // (it used to walk the whole chain for every block it sent).
                if (wanted < chain.blocks().size() && chain.blocks()[static_cast<std::size_t>(wanted)].height == wanted)
                    found = &chain.blocks()[static_cast<std::size_t>(wanted)];
                if (found == nullptr) {
                    std::cerr << "taznode: our own chain is missing block " << wanted << "\n";
                    return std::nullopt;
                }
                text = taz::block_to_json(*found);
            }
            if (text.size() > taz::kMaxPayloadBytes) {
                std::cerr << "taznode: block " << wanted << " is larger than one message\n";
                return std::nullopt;
            }
            return text;
        };
        // announced is the height this node put in the hello, and it is what the receiver counted with. Using
        // chain.height() here instead would send one block too many whenever this node produced a block between
        // the hello and the send, and that extra block would sit in the socket and be read as the next
        // message — a protocol desync that looks like corruption.
        auto send_blocks = [&](taz::Transport& sock, std::uint64_t from_height, std::uint64_t announced) -> bool {
            if (from_height > announced) {
                std::cerr << "taznode: the peer's height (" << from_height
                          << ") is above the height we announced (" << announced << "); nothing to send\n";
                return true;
            }
            const std::uint64_t missing = announced - from_height;
            const std::uint64_t send = std::min(missing, kMaxBlocksPerSync);
            for (std::uint64_t n = 0; n < send; ++n) {
                const std::uint64_t wanted = from_height + 1 + n;
                const std::optional<std::string> text = sync_block_text(wanted);   // chain work
                if (!text) return false;
                if (!taz::send_message(sock, taz::kMsgBlocks, *text, &net_err)) {  // network write
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
            }
            std::cout << "taznode: sent " << send << " block(s) from height " << (from_height + 1) << "\n";
            if (missing > send)
                std::cout << "taznode: " << (missing - send) << " block(s) left for the next sync\n";
            return true;
        };
        // One block message read off the wire: the socket, the inbound budget, and the parser, and nothing
        // that belongs to the chain. The wire size travels with the block because the byte budget counts
        // bytes, not blocks. Never touches the chain or a lock.
        struct SyncBlockRead { taz::Block block; std::size_t wire_bytes{0}; };
        auto read_sync_block = [&](taz::Transport& sock, const taz::Deadline& deadline) -> std::optional<SyncBlockRead> {
            std::uint8_t type = 0;
            std::string payload;
            if (!taz::recv_message(sock, type, payload, &net_err, deadline)) {
                std::cerr << "taznode: " << net_err << "\n";
                return std::nullopt;
            }
            if (type != taz::kMsgBlocks) {
                std::cerr << "taznode: the peer sent a message we did not ask for\n";
                return std::nullopt;
            }
            bool budget_left = false;
            {
                std::lock_guard<std::mutex> guard(sync_budget_mutex);
                budget_left = global_sync_budget.consume(payload.size());
            }
            if (!budget_left) {
                std::cerr << "taznode: process-wide inbound sync budget exhausted (32 MiB or "
                          << sync_budget_block_limit << " blocks per 60-second window); retry after the window resets\n";
                return std::nullopt;
            }
            SyncBlockRead read;
            read.wire_bytes = payload.size();
            std::string why;
            if (!taz::parse_block_text(payload, read.block, &why)) {
                std::cerr << "taznode: the peer sent a block we cannot read: " << why << "\n";
                return std::nullopt;
            }
            return read;
        };
        // CHAIN WORK: one block into the chain under the write lock. Never touches the socket. A peer's view of
        // our height can be stale — the core commits consensus blocks while an exchange runs — so a block at or
        // below our current height is one we already have: it is reported as skipped, not as an error. The check
        // and the accept happen under one write lock, so the chain cannot move between them.
        auto apply_sync_block = [&](const taz::Block& block, bool& skipped) -> taz::ChainResult {
            std::unique_lock<std::shared_mutex> writing(chain_lock);
            if (block.height <= chain.height()) {
                skipped = true;
                return taz::ChainResult{true, ""};
            }
            skipped = false;
            // A block with timestamp INT64_MAX is valid on its own and freezes the chain forever, because
            // every honest block after it must be "strictly greater". A peer's block is therefore only
            // accepted within the same clock slack this node allows itself when producing.
            return chain.accept_block(block, now_seconds() + chain.max_future_seconds());
        };
        auto receive_blocks = [&](taz::Transport& sock, std::uint64_t expected) -> bool {
            const std::uint64_t wanted = std::min(expected, kMaxBlocksPerSync);
            // A count is not a budget: 200 messages, each allowed to stall for the receive timeout, is ten
            // minutes of a node's life handed to one peer. Time and bytes are bounded too, and the next poll
            // picks up where this one stopped. (The budgets are the serve-scope ones: the threaded receive
            // path uses the same numbers.)
            const auto started = std::chrono::steady_clock::now();
            // Passed into every read, so a peer that trickles bytes is cut off at the deadline itself rather
            // than three seconds after each of its bytes.
            const taz::Deadline deadline = started + kSyncTimeBudget;
            std::size_t bytes = 0;
            std::uint64_t added = 0;
            bool ok = true;
            for (std::uint64_t n = 0; n < wanted && ok; ++n) {
                const std::optional<SyncBlockRead> read = read_sync_block(sock, deadline);   // network read
                if (!read) {
                    ok = false;
                    break;
                }
                bytes += read->wire_bytes;
                bool skipped = false;
                const taz::ChainResult result = apply_sync_block(read->block, skipped);       // chain work
                if (skipped) continue;   // we already have this block: read the next one
                if (!result.ok) {
                    std::cerr << "taznode: the peer sent a block we cannot accept: " << result.error << "\n";
                    ok = false;
                    break;
                }
                ++added;
                // v9.1: the byte budget is checked AFTER the block is accepted. Checked before accepting (as in
                // v9.0), one block bigger than the budget was read, thrown away, and sent again every round
                // without ever being added: such a block could never sync.
                if (bytes > kSyncByteBudget) {
                    std::cout << "taznode: sync budget reached after " << added
                              << " block(s); the rest waits for the next round\n";
                    break;
                }
            }
            // Save whatever was accepted, even when the batch broke in the middle: a block that is in memory but
            // not on disk is a chain that disagrees with its own file after a crash. The save reads the whole
            // chain, and an outbound exchange runs on a thread of its own now, so it takes the write lock: the
            // file is written from one stable chain, never from one being changed underneath.
            if (added > 0) {
                std::unique_lock<std::shared_mutex> writing(chain_lock);
                std::string save_err;
                if (!taz::save_chain_json(chain, chain_file, &save_err)) {
                    // Fail fast: this node's memory is now ahead of its own file. Continuing would mean serving
                    // answers from a chain the file does not contain, and the next restart would silently roll
                    // back work other nodes already saw.
                    std::cerr << "taznode: cannot write " << chain_file << ": " << save_err
                              << " - stopping rather than running ahead of the file\n";
                    std::exit(3);
                }
            }
            if (added > 0) prune_pool();
            if (added > 0) {
                std::uint64_t height;
                {
                    std::shared_lock<std::shared_mutex> reading(chain_lock);
                    height = chain.height();
                }
                std::cout << "taznode: accepted " << added << " block(s), height is now " << height << "\n";
            }
            return ok;
        };

        // One conversation with one peer: handshake, decide, sync both ways. Returns false when the peer is not
        // on our chain or misbehaves; the caller decides whether that ends the program or just this peer.
        // Returns true only when the peer proved an identity (or none was required) and the exchange finished.
        // The serve loop counts that, not the bare fact that a socket opened.
        taz::AuthenticatedPeerSyncLimiter authenticated_sync_limits;
        auto handle_peer = [&](taz::Transport& sock, bool we_speak_first, taz::Deadline deadline, std::string peer_id) -> bool {
            taz::Hello ours;
            {
                // hello_for reads the chain's height and tip; an outbound exchange runs on a thread of its own
                // now, and the core may write the chain underneath it.
                std::shared_lock<std::shared_mutex> reading(chain_lock);
                ours = taz::hello_for(chain);   // current height and a fresh nonce, every time
            }
            taz::Hello theirs;
            std::string authenticated_peer_id;
            taz::PubKey peer_key{};          // the key the peer proved on THIS connection, when it proved one
            bool peer_key_proven = false;
            if (require_identity) {
                // Strict mode uses the shared, tested API: it refreshes our nonce, signs the hello, checks the
                // peer's hello, and verifies the connection-bound identity proof. The CLI still performs the
                // accept-confirmation below before syncing.
                if (!taz::exchange_authenticated_hello(sock, ours, identity_sk, theirs, we_speak_first,
                                                       &net_err, deadline)) {
                    std::cerr << "taznode: authenticated handshake refused: " << net_err << "\n";
                    return false;
                }
                authenticated_peer_id = taz::to_hex(taz::address_from_pubkey(theirs.pubkey));
                peer_key = theirs.pubkey;
                peer_key_proven = true;
                std::cout << "taznode: peer identity="
                          << authenticated_peer_id
                          << " (proof verified on this connection)\n";
            } else {
                // Optional-identity mode intentionally retains anonymous-peer compatibility. It still verifies
                // any identity proof that is present; it does not claim that hello-only exchange is authentication.
                if (!taz::hello_has_nonce(ours)) {
                    std::cerr << "taznode: this node could not generate a nonce; refusing to start a handshake\n";
                    return false;
                }
                // The hello's own signature is kept exactly as it was before this change: removing a check that
                // already existed is not a refactor, it is a regression with a nicer name. The auth message below is
                // the stronger, connection-bound proof; this one stays because it was already here.
                if (have_identity && !taz::sign_hello(ours, identity_sk)) {
                    std::cerr << "taznode: could not sign the handshake with the identity key\n";
                    return false;
                }
                std::string their_hello_bytes;
                if (!taz::exchange_hello(sock, ours, theirs, we_speak_first, &net_err, deadline, &their_hello_bytes)) {
                    std::cerr << "taznode: the handshake failed: " << net_err << "\n";
                    return false;
                }
                if (!taz::hello_has_nonce(theirs)) {
                    std::cerr << "taznode: the peer's hello has no nonce; refusing\n";
                    return false;
                }
                // The pre-existing hello signature check, unchanged: present and invalid is still a refusal.
                if (taz::hello_has_identity(theirs) && !taz::hello_signature_ok(theirs)) {
                    std::cerr << "taznode: the peer sent an identity signature that does not verify; refused\n";
                    return false;
                }
                const taz::HandshakeDecision decision = taz::check_peer(ours, theirs);
                if (!decision.ok) {
                    std::cerr << "taznode: peer refused: " << decision.reason << "\n";
                    return false;
                }

                // connector is A and the accepter is B, so both sides build the same bytes.
                const std::string my_hello_bytes = taz::encode_hello(ours);
                const std::string transcript =
                    taz::auth_transcript(ours, my_hello_bytes, theirs, their_hello_bytes);
                if (transcript.empty()) {
                    std::cerr << "taznode: could not build the authentication transcript; refusing\n";
                    return false;
                }
                taz::AuthMessage mine;
                if (have_identity && !taz::sign_auth(mine, identity_sk, transcript)) {
                    std::cerr << "taznode: could not sign the authentication transcript\n";
                    return false;
                }
                // Both sides send first and then read, so neither can be left waiting for a message the other will
                // only send after reading.
                if (!taz::send_message(sock, taz::kMsgAuth, taz::encode_auth(mine), &net_err, deadline)) {
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
                std::uint8_t type = 0;
                std::string payload;
                if (!taz::recv_message(sock, type, payload, &net_err, deadline)) {
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
                if (type != taz::kMsgAuth) {
                    std::cerr << "taznode: the peer did not send an identity proof\n";
                    return false;
                }
                taz::AuthMessage theirs_auth;
                std::string why;
                if (!taz::decode_auth(payload, theirs_auth, &why)) {
                    std::cerr << "taznode: the peer's identity proof cannot be read: " << why << "\n";
                    return false;
                }
                // If the peer advertised a signed hello identity, the connection proof must belong to
                // that same key. Otherwise a peer could advertise one identity and prove control of another.
                if (taz::hello_has_identity(theirs) && theirs_auth.pubkey != theirs.pubkey) {
                    std::cerr << "taznode: the connection proof key does not match the signed hello identity; refused\n";
                    return false;
                }
                bool anonymous = true;
                for (std::uint8_t b : theirs_auth.pubkey)
                    if (b != 0) anonymous = false;
                if (anonymous) {
                    std::cout << "taznode: peer is anonymous (no identity proof)\n";
                } else {
                    if (!taz::auth_ok(theirs_auth, transcript)) {
                        std::cerr << "taznode: the peer's identity proof does not verify; refused\n";
                        return false;
                    }
                    authenticated_peer_id = taz::to_hex(taz::address_from_pubkey(theirs_auth.pubkey));
                    peer_key = theirs_auth.pubkey;
                    peer_key_proven = true;
                    std::cout << "taznode: peer identity=" << authenticated_peer_id
                              << " (proof verified on this connection)\n";
                }
            }

            // Allowlist checks happen only after the connection-bound identity proof has been verified.
            if (allowlist_enabled) {
                const std::string peer_address = taz::to_hex(taz::address_from_pubkey(theirs.pubkey));
                if (allowed_peers.find(peer_address) == allowed_peers.end()) {
                    const std::string reason = "peer address " + peer_address + " is not in the peer allowlist";
                    std::cerr << "taznode: peer refused: " << reason << "\n";
                    if (!we_speak_first) {
                        (void)taz::send_message(sock, taz::kMsgNoBlock, reason, &net_err, deadline);
                    } else {
                        std::uint8_t refusal_type = 0;
                        std::string refusal_payload;
                        if (taz::recv_message(sock, refusal_type, refusal_payload, &net_err, deadline) &&
                            refusal_type == taz::kMsgNoBlock)
                            std::cerr << "taznode: remote peer refused: " << refusal_payload << "\n";
                    }
                    return false;
                }
            }

            // Charge authenticated peers only after the connection-bound proof and allowlist check. Anonymous
            // peers remain covered by the pre-authentication source-IP limiter.
            const bool consensus_peer = consensus && peer_key_proven && consensus->is_validator(peer_key);
            if (!we_speak_first && !authenticated_peer_id.empty()) {
                // The sync budgets are consulted here and by the core's admit handler; one mutex guards them.
                bool allowed = false;
                {
                    std::lock_guard<std::mutex> guard(sync_limiter_mutex);
                    allowed = consensus_peer ? consensus_id_limits.allow(authenticated_peer_id)
                                             : authenticated_sync_limits.allow(authenticated_peer_id);
                }
                if (!allowed) {
                    const std::string reason = "authenticated peer sync-attempt budget exhausted; retry after the 60-second window";
                    std::cerr << "taznode: peer refused: " << reason << " (" << authenticated_peer_id << ")\n";
                    (void)taz::send_message(sock, taz::kMsgNoBlock, reason, &net_err, deadline);
                    return false;
                }
            }

            // A refusal must be visible to the other side. Without this the connecting node had already read its
            // peer's auth message, saw nothing wrong, and exited 0 while the server had refused it.
            if (!we_speak_first) {
                if (!taz::send_message(sock, taz::kMsgAccept, {}, &net_err, deadline)) {
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
            } else {
                std::uint8_t accept_type = 0;
                std::string accept_payload;
                if (!taz::recv_message(sock, accept_type, accept_payload, &net_err, deadline)) {
                    std::cerr << "taznode: the peer did not confirm the connection: " << net_err << "\n";
                    return false;
                }
                if (accept_type != taz::kMsgAccept) {
                    if (accept_type == taz::kMsgNoBlock && !accept_payload.empty())
                        std::cerr << "taznode: the peer refused the connection: " << accept_payload << "\n";
                    else
                        std::cerr << "taznode: the peer did not confirm the connection\n";
                    return false;
                }
            }
            std::cout << "taznode: peer accepted chain_id=" << theirs.chain_id
                      << " protocol=" << theirs.protocol_version
                      << " height=" << theirs.best_height
                      << " genesis=" << taz::to_hex(theirs.genesis_commitment) << "\n";
            auto relay_transactions_only = [&]() -> bool {
                const std::string relay_peer_id = authenticated_peer_id.empty() ? peer_id : authenticated_peer_id;
                if (we_speak_first) {
                    std::vector<taz::Transaction> pending;
                    { std::lock_guard<std::mutex> guard(pool_lock); pending = pool.get_pending(pool.size()); }
                    if (!taz::send_tx_relay_batch(sock, pending, tx_relay_state, relay_peer_id, &net_err)) {
                        std::cerr << "taznode: transaction relay deferred: " << net_err << "\n";
                        return true;
                    }
                } else {
                    taz::TxRelayStats stats;
                    if (!taz::receive_tx_relay_batch(sock, chain, pool, chain_lock, pool_lock,
                                                     tx_relay_state, relay_peer_id, stats, &net_err)) {
                        std::cerr << "taznode: transaction relay rejected: " << net_err << "\n";
                        return false;
                    }
                    if (stats.accepted || stats.duplicates || stats.rejected)
                        std::cout << "taznode: relayed transactions accepted=" << stats.accepted
                                  << " duplicate=" << stats.duplicates << " rejected=" << stats.rejected << "\n";
                }
                return true;
            };
            // The consensus exchange, after sync and relay: each side sends what it has for the current height (blocks, votes,
            // certificate) and then an end marker, the connector first. Only between two validators that proved their keys.
            auto consensus_exchange = [&]() -> bool {
                if (!consensus_peer) return true;
                const taz::Deadline phase_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                auto send_all = [&]() -> bool {
                    // outbox() reads what tick() writes, and the core thread ticks under the write lock, so the
                    // copy is taken under the read lock; the sending itself happens without it.
                    std::vector<taz::ConsensusWireMessage> messages;
                    {
                        std::shared_lock<std::shared_mutex> reading(chain_lock);
                        messages = consensus->outbox();
                    }
                    for (const taz::ConsensusWireMessage& m : messages)
                        if (!taz::send_message(sock, m.type, m.payload, &net_err, phase_deadline)) {
                            std::cerr << "taznode: consensus send failed: " << net_err << "\n";
                            return false;
                        }
                    if (!taz::send_message(sock, taz::kMsgConsensusEnd, {}, &net_err, phase_deadline)) {
                        std::cerr << "taznode: consensus send failed: " << net_err << "\n";
                        return false;
                    }
                    return true;
                };
                auto receive_all = [&]() -> bool {
                    for (int n = 0; n < 256; ++n) {
                        std::uint8_t type = 0;
                        std::string payload;
                        if (!taz::recv_message(sock, type, payload, &net_err, phase_deadline)) {
                            std::cerr << "taznode: consensus receive failed: " << net_err << "\n";
                            return false;
                        }
                        if (type == taz::kMsgConsensusEnd) return true;
                        std::string why;
                        std::unique_lock<std::shared_mutex> writing(chain_lock);
                        if (!consensus->on_message(type, payload, peer_key, consensus_clock(), &why)) {
                            std::cerr << "taznode: consensus message refused: " << why << "\n";
                            return false;
                        }
                    }
                    std::cerr << "taznode: consensus peer sent too many messages\n";
                    return false;
                };
                return we_speak_first ? (send_all() && receive_all()) : (receive_all() && send_all());
            };
            auto relay_transactions = [&]() -> bool {
                if (!relay_transactions_only()) return false;
                return consensus_exchange();
            };
            // Both sides can see the same two hellos, so this decision is symmetric: when the height and the
            // state root agree there is nothing to send in either direction, and re-sending the whole chain
            // every few seconds would be pure waste.
            // Height plus the tip hash, not the state root: two different block histories can end at the same
            // state, and skipping the exchange would leave them silently on different chains.
            // The sync decision counts on the two hello heights, not the current chain: the sender counts on
            // what we announced in our hello, so both sides must use that same snapshot or the block counts
            // disagree. The chain may have moved since the hello (the core commits while this exchange runs);
            // blocks we already have by then are skipped at apply, never rejected.
            const std::uint64_t our_height = ours.best_height;
            const taz::Hash32 our_tip = ours.tip_hash;
            if (theirs.best_height == our_height && theirs.tip_hash == our_tip) {
                std::cout << "taznode: already in sync at height " << our_height << "; nothing to send\n";
                return relay_transactions();
            }
            // The hello height is not a per-connection work budget. send_blocks/receive_blocks already cap
            // each exchange at kMaxBlocksPerSync (200 blocks, plus time and byte budgets). Refusing a peer
            // merely because its total height is far ahead permanently strands new or long-offline nodes.
            // Let one bounded batch through; --every reconnects and continues from the newly saved height.
            // Both sides see the same two hellos, so both compute the same direction: the one that is ahead
            // sends, the one that is behind receives. Nobody waits for data the other decided not to send.
            if (our_height > theirs.best_height) {
                if (!send_blocks(sock, theirs.best_height, ours.best_height)) return false;
                return relay_transactions();
            }
            if (theirs.best_height > our_height) {
                if (!receive_blocks(sock, theirs.best_height - our_height)) return false;
                return relay_transactions();
            }
            // Same height, same genesis, different tip: a real fork. Both sides run the same four steps in the
            // same order, so neither can be left waiting: ask, read the peer's ask, answer with our tip, read
            // their tip. Then the rule in fork.cpp decides, and truncate_to() makes the decision real.
            if (our_height == 0) {
                // Two chains at height 0 with the same genesis commitment are the same chain; anything else here
                // would be a bug, and stepping back from 0 would underflow.
                std::cerr << "taznode: the peer disagrees at genesis; refusing to continue\n";
                return false;
            }
            {
                // One absolute deadline covers the entire fork-tip exchange, including both sends and reads.
                const taz::Deadline fork_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
                const std::string want = std::to_string(our_height);
                if (!taz::send_message(sock, taz::kMsgWant, want, &net_err, fork_deadline)) {
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
                std::uint8_t type = 0;
                std::string payload;
                if (!taz::recv_message(sock, type, payload, &net_err, fork_deadline)) {
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
                if (type != taz::kMsgWant) {
                    std::cerr << "taznode: expected the peer to ask for our tip, got message type "
                              << static_cast<int>(type) << "\n";
                    return false;
                }
                taz::Block our_tip_block;
                {
                    std::shared_lock<std::shared_mutex> reading(chain_lock);
                    our_tip_block = chain.blocks().back();
                }
                if (!taz::send_message(sock, taz::kMsgBlocks, taz::block_to_json(our_tip_block), &net_err, fork_deadline)) {
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
                if (!taz::recv_message(sock, type, payload, &net_err, fork_deadline)) {
                    std::cerr << "taznode: " << net_err << "\n";
                    return false;
                }
                if (type == taz::kMsgNoBlock) {
                    std::cerr << "taznode: the peer has no block at height " << our_height
                              << "; keeping our chain\n";
                    return true;
                }
                if (type != taz::kMsgBlocks) {
                    std::cerr << "taznode: expected the peer's tip block, got message type "
                              << static_cast<int>(type) << "\n";
                    return false;
                }
                // Fork comparison replays the local prefix before checking the received tip.
                bool fork_budget_ok = false;
                {
                    std::lock_guard<std::mutex> guard(sync_budget_mutex);
                    fork_budget_ok = global_sync_budget.consume(payload.size(), static_cast<std::size_t>(our_height));
                }
                if (!fork_budget_ok) {
                    std::cerr << "taznode: process-wide sync budget cannot admit this fork-prefix replay under the "
                              << sync_budget_block_limit << "-unit/60-second cap; refusing safely\n";
                    return false;
                }
                taz::Block theirs_tip;
                std::string why;
                if (!taz::parse_block_text(payload, theirs_tip, &why)) {
                    std::cerr << "taznode: the peer's tip block cannot be read: " << why << "\n";
                    return false;
                }
                // The decision and the swap are one critical section under the write lock: the candidate is
                // copied from the chain it will be decided against, the file is written from one stable chain,
                // and no reader or writer sees the chain half-changed. If the core produced a block while this
                // exchange was on the wire, the peer's tip no longer attaches and the fork is refused — the
                // safe outcome, retried on the next round.
                bool take_theirs = false;
                taz::ForkDecision fork{};
                std::uint64_t fork_height = our_height;
                std::vector<taz::Transaction> abandoned;
                {
                    std::unique_lock<std::shared_mutex> writing(chain_lock);
                    fork_height = chain.height();
                    // Build their chain from the block before the fork, using our own history: at equal height the
                    // only honest candidate we can construct is "our chain minus its tip, plus their tip".
                    taz::Chain candidate = chain;
                    const taz::ChainResult cut = candidate.truncate_to(fork_height - 1);
                    if (!cut.ok) {
                        std::cerr << "taznode: cannot step back to compare chains: " << cut.error << "\n";
                        return false;
                    }
                    const taz::ChainResult took = candidate.accept_block(theirs_tip, now_seconds() + candidate.max_future_seconds());
                    if (!took.ok) {
                        // This peer's tip does not attach to our local history. A deeper fork needs a
                        // common-ancestor reorganization, which this node does not implement yet. Refuse
                        // the sync explicitly: reporting success here would leave peers on divergent chains.
                        std::cerr << "taznode: refusing unrepaired deep fork: cannot attach peer tip to our history: "
                                  << took.error << "\n";
                        return false;
                    }
                    fork = taz::choose_chain(chain, candidate);
                    take_theirs = fork.choice == taz::ForkChoice::TakeTheirs;
                    if (take_theirs) {
                        std::string save_err;
                        if (!taz::save_chain_json(candidate, chain_file, &save_err)) {
                            std::cerr << "taznode: cannot write " << chain_file << ": " << save_err
                                      << " - stopping rather than running ahead of the file\n";
                            std::exit(3);
                        }
                        // Our old tip loses; its transactions are not lost with it if they still apply to the winning chain.
                        abandoned = chain.blocks().back().transactions;
                        chain = std::move(candidate);
                    }
                }
                if (!take_theirs) {
                    std::cout << "taznode: fork at height " << fork_height << " resolved: " << fork.reason
                              << ", keeping our chain\n";
                    return relay_transactions();
                }
                prune_pool();
                if (!abandoned.empty()) {
                    std::size_t back = 0;
                    {
                        std::shared_lock<std::shared_mutex> reading(chain_lock);
                        std::lock_guard<std::mutex> guard(pool_lock);
                        back = pool.resubmit(abandoned, chain.state(), chain.height());
                    }
                    std::cout << "taznode: " << back << " of " << abandoned.size()
                              << " transaction(s) from our abandoned block went back into the pool\n";
                }
                std::uint64_t new_height;
                taz::Hash32 new_tip;
                {
                    std::shared_lock<std::shared_mutex> reading(chain_lock);
                    new_height = chain.height();
                    new_tip = chain.blocks().back().hash();
                }
                std::cout << "taznode: fork at height " << new_height << " resolved: " << fork.reason
                          << ", took the peer's chain (tip " << taz::to_hex(new_tip) << ")\n";
                return relay_transactions();
            }
        };

        std::uint64_t every = 0;
        if (!every_text.empty()) {
            taz::Amount value = 0;
            if (!parse_amount(every_text, value) || value == 0 || value > 3600)
                return usage_error("--every must be a number of seconds between 1 and 3600");
            every = value;
        }
        std::uint64_t retries = 3;      // 0 means "keep trying"
        if (!retries_text.empty()) {
            taz::Amount value = 0;
            if (!parse_amount(retries_text, value) || value > 1000)
                return usage_error("--retries must be a number between 0 and 1000");
            retries = value;
        }

        // The exit code depends on every peer exchange that ran, and those run on several threads now: the flag
        // and the served count are atomic, and the stop flag is what shuts the whole node down. hard_stop is set
        // when a chain write fails, so the node leaves with exit code 3 whatever else happened.
        std::atomic<bool> all_ok{true};
        bool hard_stop = false;
        if (!peer_port.empty()) {
            if (serve_api) {
                std::string api_err;
                if (!api.start(chain, pool, taz::ApiServer::ApiLocks{&chain_lock, &pool_lock}, api_port, api_allow_origins, &api_err)) {
                    std::cerr << "taznode: cannot start HTTP API: " << api_err << "\n";
                    taz::net_cleanup();
                    return 3;
                }
                std::cout << "taznode: HTTP API listening on 127.0.0.1:" << api.port()
                          << " (GET, POST /tx; accepted transactions relay to --peer)" << std::endl;
            }
            // Poll gossip: without threads this node cannot be pushed to, so it pulls. Connect, sync, close,
            // wait, repeat. It is not gossip in the academic sense and it does not scale, but it means a new
            // block reaches the other node without anyone typing a command — which is the point.
            // --peer mode is a sync client, not a serving node: it has no listener, no accept thread, and no
            // consensus, so there is no core thread here for a socket to touch. The loop is this node's one
            // worker and runs the exchange inline on its own thread — handle_peer, the path the serving node's
            // peer threads replaced with queue-based exchanges. Its locks are held for the chain work only,
            // never across a network wait.
            std::uint64_t round = 0, failures = 0;
            if (!tls_enabled && peer_address.compare(0, 4, "127.") != 0)
                std::cerr << "taznode: warning: connecting to " << peer_address << ":" << port << "; the connection is plaintext, "
                             "so consider --identity (and --allow-peer) to know who answers\n";
            std::thread outbound_thread([&] {
                for (;;) {
                    ++round;
                    taz::Socket socket;
                    bool round_ok = taz::connect_to(peer_address, port, socket, &net_err);
                    if (!round_ok) {
                        std::cerr << "taznode: " << net_err << "\n";
                    } else {
                        const auto auth_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                        if (tls_enabled) {
                            auto context = taz::TlsContext::make_client(tls_config, &net_err);
                            if (!context) {
                                std::cerr << "taznode: TLS configuration failed: " << net_err << "\n";
                                round_ok = false;
                            } else {
                                auto connection = context->connect(socket, &net_err, auth_deadline);
                                if (!connection) {
                                    std::cerr << "taznode: TLS connection refused: " << net_err << "\n";
                                    round_ok = false;
                                } else {
                                    taz::TlsTransport transport(socket, std::move(context), std::move(connection));
                                    round_ok = handle_peer(transport, true, auth_deadline, peer_address);
                                }
                            }
                        } else {
                            taz::PlainTransport transport(socket);
                            round_ok = handle_peer(transport, true, auth_deadline, peer_address);
                        }
                        socket.close();
                    }
                    if (round_ok) {
                        failures = 0;
                        all_ok = true;
                    } else {
                        ++failures;
                        all_ok = false;
                        // A peer that is down is not a reason to exit: a node that quits when the network blinks
                        // never comes back. Give up only after the retry budget, which is finite by default so a
                        // test cannot hang.
                        if (retries != 0 && failures >= retries) {
                            std::cerr << "taznode: giving up after " << failures << " failed round(s)\n";
                            break;
                        }
                    }
                    if (every == 0) break;
                    const std::uint64_t retry_delay = round_ok
                        ? every
                        : taz::outbound_retry_delay_seconds(every, failures);
                    if (round_ok) {
                        std::cout << "taznode: round " << round << " done, our height is "
                                  << chain.height() << "; waiting " << retry_delay << "s" << std::endl;
                    } else {
                        std::cout << "taznode: retrying after " << retry_delay
                                  << "s (exponential backoff after " << failures << " consecutive failure(s))\n";
                    }
                    std::this_thread::sleep_for(std::chrono::seconds(retry_delay));
                }
            });
            outbound_thread.join();
            if (serve_api) api.stop();
        } else {
            // The node-threading types below are the core request queue's; this branch is where they are used.
            using taz::CoreRequestQueue;
            using taz::CoreRequest;
            using taz::CoreRequestKind;
            using taz::CoreRequestHandler;
            using taz::drain_core_requests;
            using taz::CoreHelloRequest;
            using taz::CoreAdmitRequest;
            using taz::CoreAdmitResult;
            using taz::CoreBlocksAfterRequest;
            using taz::CoreApplyBlocksRequest;
            using taz::CoreConsensusInRequest;
            using taz::CoreConsensusOutboxRequest;
            using taz::CoreFinishedRequest;
            using taz::CoreOurTipRequest;
            using taz::CoreResolveForkRequest;
            using taz::CoreApplyTxRelayRequest;
            using taz::CorePendingTxRequest;
            taz::Listener listener;
            if (!taz::listen_on(listen_on_address, port, listener, &net_err, consensus ? 16 : 4, consensus != nullptr)) {
                std::cerr << "taznode: " << net_err << "\n";
                taz::net_cleanup();
                return 3;
            }
            // A node that makes blocks is a node, not a one-shot server: unless --max-peers says otherwise it keeps
            // serving, and --serve-timeout (or a signal) is what stops it.
            const bool unlimited = (produce_every != 0 || consensus) && max_peers_text.empty();
            const std::uint64_t wanted = unlimited ? std::numeric_limits<std::uint64_t>::max() : (listen_port.empty() ? max_peers : 1);
            // Anything other than 127.x is reachable from other machines; say so, and say what is missing.
            if (!tls_enabled && listen_on_address.compare(0, 4, "127.") != 0)
                std::cerr << "taznode: warning: listening on " << listen_on_address << " makes this node reachable beyond this machine; "
                             "the connection is plaintext, so consider --identity with --require-identity\n";
            std::cout << "taznode: listening on " << listen_on_address << ":" << listener.port << " - will serve ";
            if (unlimited) std::cout << "peers until stopped"; else std::cout << wanted << " peer" << (wanted == 1 ? "" : "s");
            if (produce_every != 0) std::cout << " and make a block every " << produce_every << "s";
            std::cout << std::endl;   // v9.1: flushed, so a script that waits for this line (the tests do) is not left waiting in a stdio buffer
            // Only a peer that proved what it had to prove and finished its exchange counts towards --max-peers.
            // A refused or timed-out connection is not a served peer: otherwise a handful of anonymous connections
            // would use up the quota and stop the node. (The count is the atomic served_count below: the core
            // thread counts what the peer threads report through finished(ok).)
            taz::PeerRateLimiter peer_limits;
            if (serve_api) {
                std::string api_err;
                if (!api.start(chain, pool, taz::ApiServer::ApiLocks{&chain_lock, &pool_lock}, api_port, api_allow_origins, &api_err)) {
                    std::cerr << "taznode: cannot start HTTP API: " << api_err << "\n";
                    taz::net_cleanup();
                    return 3;
                }
                std::cout << "taznode: HTTP API listening on 127.0.0.1:" << api.port() << " (GET, and POST /tx into this node's blocks)" << std::endl;
            }
            // A node that can only be stopped by killing it leaks a process in CI and hides a hang as a timeout.
            const taz::Deadline serve_deadline =
                serve_timeout == 0 ? taz::no_deadline()
                                   : std::chrono::steady_clock::now() + std::chrono::seconds(serve_timeout);
            auto quota = [&]() { return unlimited ? std::string() : " of " + std::to_string(wanted); };
            // One thread: waiting for a peer is bounded by the next block time, so the node alternates between the two.
            // A peer exchange that runs long delays the next block; blocks are not made in a burst afterwards.
            // ---- node threading: the core thread, the accept thread, and the peer threads ----
            //
            // The core thread (this one) runs the consensus tick, block production, and every piece of chain
            // work; it never touches a socket. The accept thread takes the listening socket and hands each
            // connection to an inbound peer thread, capped at sixteen. Each configured validator gets an
            // outbound peer thread of its own. A peer thread does the wire for one connection — inbound or
            // dialled — and asks the core for every piece of chain work through the bounded request queue;
            // the core drains that queue until the next timer.
            std::atomic<std::uint64_t> served_count{0};
            std::atomic<bool> stop_requested{false};
            // One peer thread per connection, capped at sixteen: the slots are the cap, and each one is joined
            // before the node leaves. The condition variable wakes the accept thread when a slot comes free.
            constexpr std::size_t kMaxInboundPeers = 16;
            struct PeerSlot {
                std::thread thread;
                std::atomic<bool> busy{false};
            };
            std::array<PeerSlot, kMaxInboundPeers> peer_slots;
            std::mutex slots_mutex;
            std::condition_variable slots_cv;
            std::atomic<std::size_t> active_peers{0};
            // Bounded, and the queue mutex does push/pop only: a peer thread posts and waits on the reply it
            // carries; the core drains. A full queue refuses the connection with a logged reason — nothing is
            // dropped silently. Sixty-four slots is far more than sixteen peers can have outstanding at once
            // (each waits for its reply before posting the next), so the refusal is the safety valve, not the
            // normal path.
            constexpr std::size_t kCoreQueueCapacity = 64;
            CoreRequestQueue core_queue(kCoreQueueCapacity);
            // Waits for a request's reply. False when the shutdown closed the queue underneath and the reply
            // was refused: the exchange then ends (the core logged the refusal; nothing here is silent).
            auto await_reply = [](auto& future, auto& out) -> bool {
                try { out = future.get(); return true; } catch (const std::exception&) { return false; }
            };
            const char* const kQueueFull = "taznode: refusing connection: the core request queue is full\n";

            // ---- the core's side of every request: chain work, budgets, counting — never a socket ----
            auto core_request_handler = [&](CoreRequest& request) {
                std::visit([&](auto& r) {
                    using T = std::decay_t<decltype(r)>;
                    if constexpr (std::is_same_v<T, CoreHelloRequest>) {
                        taz::Hello hello;
                        {
                            std::shared_lock<std::shared_mutex> reading(chain_lock);
                            hello = taz::hello_for(chain);
                        }
                        r.reply.set_value(std::move(hello));
                    } else if constexpr (std::is_same_v<T, CoreAdmitRequest>) {
                        // The sync budgets are the core's: the peer thread has already done the pure allowlist
                        // check, and the refusal reason goes back for the wire. The core logs it, as before.
                        taz::CoreAdmitResult result;
                        result.admitted = true;
                        const bool consensus_peer = consensus && consensus->is_validator(r.peer);
                        bool allowed = false;
                        {
                            std::lock_guard<std::mutex> guard(sync_limiter_mutex);
                            allowed = consensus_peer ? consensus_id_limits.allow(r.peer_id)
                                                     : authenticated_sync_limits.allow(r.peer_id);
                        }
                        if (!allowed) {
                            result.admitted = false;
                            result.consensus_peer = consensus_peer;
                            result.reason = "authenticated peer sync-attempt budget exhausted; retry after the 60-second window";
                            std::cerr << "taznode: peer refused: " << result.reason << " (" << r.peer_id << ")\n";
                        } else {
                            result.consensus_peer = consensus_peer;
                        }
                        r.reply.set_value(std::move(result));
                    } else if constexpr (std::is_same_v<T, CoreBlocksAfterRequest>) {
                        std::vector<taz::Block> batch;
                        {
                            std::shared_lock<std::shared_mutex> reading(chain_lock);
                            const std::uint64_t limit = std::min(r.announced, r.height + kMaxBlocksPerSync);
                            for (std::uint64_t wanted_height = r.height + 1; wanted_height <= limit; ++wanted_height) {
                                const taz::Block* found = nullptr;
                                if (wanted_height < chain.blocks().size() &&
                                    chain.blocks()[static_cast<std::size_t>(wanted_height)].height == wanted_height)
                                    found = &chain.blocks()[static_cast<std::size_t>(wanted_height)];
                                if (found == nullptr) {
                                    std::cerr << "taznode: our own chain is missing block " << wanted_height << "\n";
                                    break;
                                }
                                batch.push_back(*found);
                            }
                        }
                        r.reply.set_value(std::move(batch));
                    } else if constexpr (std::is_same_v<T, CoreApplyBlocksRequest>) {
                        // The receive loop's chain work: accept what the peer thread read, then save what was
                        // accepted. The byte budget is reported here, where the blocks were accepted.
                        std::uint64_t added = 0;
                        bool ok = true;
                        for (const taz::Block& block : r.batch) {
                            // The peer's view of our height can be stale (the core commits consensus blocks
                            // while this batch was on the wire): a block at or below our current height is one
                            // we already have. The check and the accept share one write lock.
                            taz::ChainResult result;
                            bool skipped = false;
                            {
                                std::unique_lock<std::shared_mutex> writing(chain_lock);
                                if (block.height <= chain.height()) {
                                    skipped = true;
                                } else {
                                    result = chain.accept_block(block, now_seconds() + chain.max_future_seconds());
                                }
                            }
                            if (skipped) continue;
                            if (!result.ok) {
                                std::cerr << "taznode: the peer sent a block we cannot accept: " << result.error << "\n";
                                ok = false;
                                break;
                            }
                            ++added;
                        }
                        if (ok && r.wire_bytes > kSyncByteBudget)
                            std::cout << "taznode: sync budget reached after " << added
                                      << " block(s); the rest waits for the next round\n";
                        if (added > 0) {
                            std::unique_lock<std::shared_mutex> writing(chain_lock);
                            std::string save_err;
                            if (!taz::save_chain_json(chain, chain_file, &save_err)) {
                                std::cerr << "taznode: cannot write " << chain_file << ": " << save_err
                                          << " - stopping rather than running ahead of the file\n";
                                std::exit(3);
                            }
                        }
                        if (added > 0) prune_pool();
                        if (added > 0) {
                            std::uint64_t height;
                            {
                                std::shared_lock<std::shared_mutex> reading(chain_lock);
                                height = chain.height();
                            }
                            std::cout << "taznode: accepted " << added << " block(s), height is now " << height << "\n";
                        }
                        r.reply.set_value(ok);
                    } else if constexpr (std::is_same_v<T, CoreConsensusInRequest>) {
                        std::string why;
                        bool used;
                        {
                            std::unique_lock<std::shared_mutex> writing(chain_lock);
                            used = consensus->on_message(r.message.type, r.message.payload, r.peer, consensus_clock(), &why);
                        }
                        if (!used) std::cerr << "taznode: consensus message refused: " << why << "\n";
                        r.reply.set_value(used);
                    } else if constexpr (std::is_same_v<T, CoreConsensusOutboxRequest>) {
                        std::vector<taz::ConsensusWireMessage> out;
                        {
                            std::shared_lock<std::shared_mutex> reading(chain_lock);
                            out = consensus->outbox();
                        }
                        r.reply.set_value(std::move(out));
                    } else if constexpr (std::is_same_v<T, CoreFinishedRequest>) {
                        taz::PeerRateLimiter& ip_limits = consensus ? consensus_ip_limits : peer_limits;
                        {
                            std::lock_guard<std::mutex> guard(ip_limits_mutex);
                            ip_limits.record_result(r.peer_ipv4, r.ok);
                        }
                        if (r.ok) {
                            const std::uint64_t served = ++served_count;
                            std::uint64_t height;
                            {
                                std::shared_lock<std::shared_mutex> reading(chain_lock);
                                height = chain.height();
                            }
                            std::cout << "taznode: served " << served << quota()
                                      << ", our height is now " << height << std::endl;
                        } else {
                            all_ok = false;
                            std::cout << "taznode: refused one connection; still waiting for "
                                      << (unlimited ? std::string("peers")
                                                    : std::to_string(wanted - served_count) + " peer(s)") << std::endl;
                        }
                        r.reply.set_value();
                    } else if constexpr (std::is_same_v<T, CoreOurTipRequest>) {
                        taz::Block tip;
                        {
                            std::shared_lock<std::shared_mutex> reading(chain_lock);
                            tip = chain.blocks().back();   // the caller has checked there is a tip to send
                        }
                        r.reply.set_value(std::move(tip));
                    } else if constexpr (std::is_same_v<T, CoreResolveForkRequest>) {
                        // The fork-tip exchange's chain work, whole and atomic: budget, parse, candidate,
                        // decision, save, swap. If the core produced a block while the exchange was on the
                        // wire, the peer's tip no longer attaches and the fork is refused — retried next round.
                        bool fork_budget_ok = false;
                        {
                            std::lock_guard<std::mutex> guard(sync_budget_mutex);
                            fork_budget_ok = global_sync_budget.consume(r.payload.size(), chain.height());
                        }
                        if (!fork_budget_ok) {
                            std::cerr << "taznode: process-wide sync budget cannot admit this fork-prefix replay under the "
                                      << sync_budget_block_limit << "-unit/60-second cap; refusing safely\n";
                            r.reply.set_value(false);
                            return;
                        }
                        taz::Block theirs_tip;
                        std::string why;
                        if (!taz::parse_block_text(r.payload, theirs_tip, &why)) {
                            std::cerr << "taznode: the peer's tip block cannot be read: " << why << "\n";
                            r.reply.set_value(false);
                            return;
                        }
                        bool take_theirs = false;
                        taz::ForkDecision fork{};
                        std::uint64_t fork_height = 0;
                        std::vector<taz::Transaction> abandoned;
                        {
                            std::unique_lock<std::shared_mutex> writing(chain_lock);
                            fork_height = chain.height();
                            taz::Chain candidate = chain;
                            const taz::ChainResult cut = candidate.truncate_to(fork_height - 1);
                            if (!cut.ok) {
                                std::cerr << "taznode: cannot step back to compare chains: " << cut.error << "\n";
                                r.reply.set_value(false);
                                return;
                            }
                            const taz::ChainResult took = candidate.accept_block(theirs_tip, now_seconds() + candidate.max_future_seconds());
                            if (!took.ok) {
                                std::cerr << "taznode: refusing unrepaired deep fork: cannot attach peer tip to our history: "
                                          << took.error << "\n";
                                r.reply.set_value(false);
                                return;
                            }
                            fork = taz::choose_chain(chain, candidate);
                            take_theirs = fork.choice == taz::ForkChoice::TakeTheirs;
                            if (take_theirs) {
                                std::string save_err;
                                if (!taz::save_chain_json(candidate, chain_file, &save_err)) {
                                    std::cerr << "taznode: cannot write " << chain_file << ": " << save_err
                                              << " - stopping rather than running ahead of the file\n";
                                    std::exit(3);
                                }
                                abandoned = chain.blocks().back().transactions;
                                chain = std::move(candidate);
                            }
                        }
                        if (!take_theirs) {
                            std::cout << "taznode: fork at height " << fork_height << " resolved: " << fork.reason
                                      << ", keeping our chain\n";
                            r.reply.set_value(true);
                            return;
                        }
                        prune_pool();
                        if (!abandoned.empty()) {
                            std::size_t back = 0;
                            {
                                std::shared_lock<std::shared_mutex> reading(chain_lock);
                                std::lock_guard<std::mutex> guard(pool_lock);
                                back = pool.resubmit(abandoned, chain.state(), chain.height());
                            }
                            std::cout << "taznode: " << back << " of " << abandoned.size()
                                      << " transaction(s) from our abandoned block went back into the pool\n";
                        }
                        std::uint64_t new_height;
                        taz::Hash32 new_tip;
                        {
                            std::shared_lock<std::shared_mutex> reading(chain_lock);
                            new_height = chain.height();
                            new_tip = chain.blocks().back().hash();
                        }
                        std::cout << "taznode: fork at height " << new_height << " resolved: " << fork.reason
                                  << ", took the peer's chain (tip " << taz::to_hex(new_tip) << ")\n";
                        r.reply.set_value(true);
                    } else if constexpr (std::is_same_v<T, CoreApplyTxRelayRequest>) {
                        taz::TxRelayStats relay_stats;
                        apply_tx_relay_batch(chain, pool, chain_lock, pool_lock, tx_relay_state, r.peer_id,
                                             r.transactions, relay_stats);
                        r.reply.set_value(relay_stats);
                    } else {   // CorePendingTxRequest
                        // The outbound relay's pool read: a bounded copy under the pool lock, which belongs to
                        // the core and the API — a peer thread never takes it. The copy goes out on the wire
                        // from the outbound peer thread that asked for it.
                        std::vector<taz::Transaction> pending;
                        {
                            std::lock_guard<std::mutex> guard(pool_lock);
                            pending = pool.get_pending(pool.size());
                        }
                        r.reply.set_value(std::move(pending));
                    }
                }, request);
            };

            // ---- one connection, on its own thread: the wire, and requests to the core ----
            // The exchange below is handle_peer with every piece of chain work replaced by a request, inbound
            // and outbound alike. The order of messages, the decisions, and every log line are the ones the
            // single-threaded node made. Each socket operation keeps its deadline; a request the shutdown
            // refused ends the exchange rather than hanging it. we_speak_first says which side of the
            // handshake this node is: the connector (it dialled) or the accepter (it was dialled).
            auto send_sync_blocks = [&](taz::Transport& sock, std::uint64_t from_height, std::uint64_t announced) -> bool {
                if (from_height > announced) {
                    std::cerr << "taznode: the peer's height (" << from_height
                              << ") is above the height we announced (" << announced << "); nothing to send\n";
                    return true;
                }
                CoreBlocksAfterRequest blocks;
                blocks.height = from_height;
                blocks.announced = announced;
                auto blocks_future = blocks.reply.get_future();
                if (!core_queue.post(std::move(blocks))) { std::cerr << kQueueFull; return false; }
                std::vector<taz::Block> batch;
                if (!await_reply(blocks_future, batch)) return false;
                const std::uint64_t missing = announced - from_height;
                const std::uint64_t expected = std::min(missing, kMaxBlocksPerSync);
                if (batch.size() != expected) return false;   // the core logged which block of ours is missing
                std::string err;
                for (std::size_t n = 0; n < batch.size(); ++n) {
                    const std::uint64_t wanted = from_height + 1 + static_cast<std::uint64_t>(n);
                    const std::string text = taz::block_to_json(batch[n]);
                    if (text.size() > taz::kMaxPayloadBytes) {
                        std::cerr << "taznode: block " << wanted << " is larger than one message\n";
                        return false;
                    }
                    if (!taz::send_message(sock, taz::kMsgBlocks, text, &err)) {
                        std::cerr << "taznode: " << err << "\n";
                        return false;
                    }
                }
                std::cout << "taznode: sent " << batch.size() << " block(s) from height " << (from_height + 1) << "\n";
                if (missing > batch.size())
                    std::cout << "taznode: " << (missing - batch.size()) << " block(s) left for the next sync\n";
                return true;
            };
            auto receive_sync_blocks = [&](taz::Transport& sock, std::uint64_t expected) -> bool {
                const std::uint64_t wanted = std::min(expected, kMaxBlocksPerSync);
                const auto started = std::chrono::steady_clock::now();
                const taz::Deadline deadline = started + kSyncTimeBudget;
                std::vector<taz::Block> batch;
                std::size_t wire_bytes = 0;
                bool read_ok = true;
                for (std::uint64_t n = 0; n < wanted && read_ok; ++n) {
                    if (stop_requested) { read_ok = false; break; }   // shutting down: stop reading, apply what came
                    const std::optional<SyncBlockRead> read = read_sync_block(sock, deadline);
                    if (!read) { read_ok = false; break; }
                    wire_bytes += read->wire_bytes;
                    batch.push_back(std::move(read->block));
                    if (wire_bytes > kSyncByteBudget) break;   // the rest waits for the next round; the core reports it
                }
                if (batch.empty()) return read_ok;   // nothing was read: the read logged why
                CoreApplyBlocksRequest apply;
                apply.batch = std::move(batch);
                apply.wire_bytes = wire_bytes;
                auto apply_future = apply.reply.get_future();
                if (!core_queue.post(std::move(apply))) { std::cerr << kQueueFull; return false; }
                bool applied;
                if (!await_reply(apply_future, applied)) return false;
                return read_ok && applied;
            };
            auto run_peer_exchange = [&](taz::Transport& sock, const std::string& peer_id, taz::Deadline auth_deadline,
                                         bool we_speak_first) -> bool {
                std::string err;   // this thread's own error string: net_err belongs to the core and the outbound thread
                // hello(): the hello this node sends a fresh peer; the core builds it from the chain.
                CoreHelloRequest hello_request;
                auto hello_future = hello_request.reply.get_future();
                if (!core_queue.post(std::move(hello_request))) { std::cerr << kQueueFull; return false; }
                taz::Hello ours;
                if (!await_reply(hello_future, ours)) return false;
                taz::Hello theirs;
                std::string authenticated_peer_id;
                taz::PubKey peer_key{};
                bool peer_key_proven = false;
                bool consensus_peer = false;
                if (require_identity) {
                    if (!taz::exchange_authenticated_hello(sock, ours, identity_sk, theirs, we_speak_first, &err, auth_deadline)) {
                        std::cerr << "taznode: authenticated handshake refused: " << err << "\n";
                        return false;
                    }
                    authenticated_peer_id = taz::to_hex(taz::address_from_pubkey(theirs.pubkey));
                    peer_key = theirs.pubkey;
                    peer_key_proven = true;
                    std::cout << "taznode: peer identity=" << authenticated_peer_id
                              << " (proof verified on this connection)\n";
                } else {
                    if (!taz::hello_has_nonce(ours)) {
                        std::cerr << "taznode: this node could not generate a nonce; refusing to start a handshake\n";
                        return false;
                    }
                    if (have_identity && !taz::sign_hello(ours, identity_sk)) {
                        std::cerr << "taznode: could not sign the handshake with the identity key\n";
                        return false;
                    }
                    std::string their_hello_bytes;
                    if (!taz::exchange_hello(sock, ours, theirs, we_speak_first, &err, auth_deadline, &their_hello_bytes)) {
                        std::cerr << "taznode: the handshake failed: " << err << "\n";
                        return false;
                    }
                    if (!taz::hello_has_nonce(theirs)) {
                        std::cerr << "taznode: the peer's hello has no nonce; refusing\n";
                        return false;
                    }
                    if (taz::hello_has_identity(theirs) && !taz::hello_signature_ok(theirs)) {
                        std::cerr << "taznode: the peer sent an identity signature that does not verify; refused\n";
                        return false;
                    }
                    const taz::HandshakeDecision decision = taz::check_peer(ours, theirs);
                    if (!decision.ok) {
                        std::cerr << "taznode: peer refused: " << decision.reason << "\n";
                        return false;
                    }
                    const std::string my_hello_bytes = taz::encode_hello(ours);
                    const std::string transcript =
                        taz::auth_transcript(ours, my_hello_bytes, theirs, their_hello_bytes);
                    if (transcript.empty()) {
                        std::cerr << "taznode: could not build the authentication transcript; refusing\n";
                        return false;
                    }
                    taz::AuthMessage mine;
                    if (have_identity && !taz::sign_auth(mine, identity_sk, transcript)) {
                        std::cerr << "taznode: could not sign the authentication transcript\n";
                        return false;
                    }
                    if (!taz::send_message(sock, taz::kMsgAuth, taz::encode_auth(mine), &err, auth_deadline)) {
                        std::cerr << "taznode: " << err << "\n";
                        return false;
                    }
                    std::uint8_t type = 0;
                    std::string payload;
                    if (!taz::recv_message(sock, type, payload, &err, auth_deadline)) {
                        std::cerr << "taznode: " << err << "\n";
                        return false;
                    }
                    if (type != taz::kMsgAuth) {
                        std::cerr << "taznode: the peer did not send an identity proof\n";
                        return false;
                    }
                    taz::AuthMessage theirs_auth;
                    std::string why;
                    if (!taz::decode_auth(payload, theirs_auth, &why)) {
                        std::cerr << "taznode: the peer's identity proof cannot be read: " << why << "\n";
                        return false;
                    }
                    if (taz::hello_has_identity(theirs) && theirs_auth.pubkey != theirs.pubkey) {
                        std::cerr << "taznode: the connection proof key does not match the signed hello identity; refused\n";
                        return false;
                    }
                    bool anonymous = true;
                    for (std::uint8_t b : theirs_auth.pubkey)
                        if (b != 0) anonymous = false;
                    if (anonymous) {
                        std::cout << "taznode: peer is anonymous (no identity proof)\n";
                    } else {
                        if (!taz::auth_ok(theirs_auth, transcript)) {
                            std::cerr << "taznode: the peer's identity proof does not verify; refused\n";
                            return false;
                        }
                        authenticated_peer_id = taz::to_hex(taz::address_from_pubkey(theirs_auth.pubkey));
                        peer_key = theirs_auth.pubkey;
                        peer_key_proven = true;
                        std::cout << "taznode: peer identity=" << authenticated_peer_id
                                  << " (proof verified on this connection)\n";
                    }
                }
                // Allowlist: a pure check on the hello's key, so the peer thread does it without the core.
                if (allowlist_enabled) {
                    const std::string peer_address = taz::to_hex(taz::address_from_pubkey(theirs.pubkey));
                    if (allowed_peers.find(peer_address) == allowed_peers.end()) {
                        const std::string reason = "peer address " + peer_address + " is not in the peer allowlist";
                        std::cerr << "taznode: peer refused: " << reason << "\n";
                        if (!we_speak_first) {
                            (void)taz::send_message(sock, taz::kMsgNoBlock, reason, &err, auth_deadline);
                        } else {
                            std::uint8_t refusal_type = 0;
                            std::string refusal_payload;
                            if (taz::recv_message(sock, refusal_type, refusal_payload, &err, auth_deadline) &&
                                refusal_type == taz::kMsgNoBlock)
                                std::cerr << "taznode: remote peer refused: " << refusal_payload << "\n";
                        }
                        return false;
                    }
                }
                if (!we_speak_first) {
                    // admit(peer identity): the sync budgets are the core's, and only the accepter consults them —
                    // a dial never spends the dialler's own budget, as before. Anonymous peers are not budgeted.
                    if (!authenticated_peer_id.empty()) {
                        CoreAdmitRequest admit;
                        admit.peer = peer_key;
                        admit.peer_id = authenticated_peer_id;
                        auto admit_future = admit.reply.get_future();
                        if (!core_queue.post(std::move(admit))) { std::cerr << kQueueFull; return false; }
                        taz::CoreAdmitResult admitted;
                        if (!await_reply(admit_future, admitted)) return false;
                        consensus_peer = admitted.consensus_peer;
                        if (!admitted.admitted) {
                            (void)taz::send_message(sock, taz::kMsgNoBlock, admitted.reason, &err, auth_deadline);
                            return false;
                        }
                    }
                } else {
                    // The connector asks the same pure question the old exchange asked inline: is the proved key
                    // one of the chain's validators? The validator set is fixed at start, so this read needs no
                    // lock and no round trip. The sync budgets are the accepter's concern: a dial spends none.
                    consensus_peer = peer_key_proven && consensus && consensus->is_validator(peer_key);
                }
                // A refusal must be visible to the other side. The accepter confirms; the connector waits for
                // that confirmation, exactly as the single-threaded exchange did.
                if (!we_speak_first) {
                    if (!taz::send_message(sock, taz::kMsgAccept, {}, &err, auth_deadline)) {
                        std::cerr << "taznode: " << err << "\n";
                        return false;
                    }
                } else {
                    std::uint8_t accept_type = 0;
                    std::string accept_payload;
                    if (!taz::recv_message(sock, accept_type, accept_payload, &err, auth_deadline)) {
                        std::cerr << "taznode: the peer did not confirm the connection: " << err << "\n";
                        return false;
                    }
                    if (accept_type != taz::kMsgAccept) {
                        if (accept_type == taz::kMsgNoBlock && !accept_payload.empty())
                            std::cerr << "taznode: the peer refused the connection: " << accept_payload << "\n";
                        else
                            std::cerr << "taznode: the peer did not confirm the connection\n";
                        return false;
                    }
                }
                std::cout << "taznode: peer accepted chain_id=" << theirs.chain_id
                          << " protocol=" << theirs.protocol_version
                          << " height=" << theirs.best_height
                          << " genesis=" << taz::to_hex(theirs.genesis_commitment) << "\n";
                // The transaction relay and the consensus exchange, after the sync decision below.
                auto relay_and_consensus = [&]() -> bool {
                    if (we_speak_first) {
                        // The outbound relay: the core copies the pending transactions (the pool lock is the
                        // core's), and this thread puts them on the wire. A failure defers the relay to a later
                        // exchange, exactly as before — it is not a failed exchange.
                        CorePendingTxRequest pending;
                        auto pending_future = pending.reply.get_future();
                        if (!core_queue.post(std::move(pending))) { std::cerr << kQueueFull; return false; }
                        std::vector<taz::Transaction> pending_txs;
                        if (!await_reply(pending_future, pending_txs)) return false;
                        const std::string relay_peer_id = authenticated_peer_id.empty() ? peer_id : authenticated_peer_id;
                        if (!taz::send_tx_relay_batch(sock, pending_txs, tx_relay_state, relay_peer_id, &err)) {
                            std::cerr << "taznode: transaction relay deferred: " << err << "\n";
                            return true;
                        }
                    } else {
                        // The inbound relay: read the batch off the wire (the network unit), then let the core put
                        // it into the mempool (the chain work). A message that is not a relay batch, or a peer that
                        // timed out or closed, is ignored exactly as receive_tx_relay_batch always ignored it.
                        std::vector<taz::Transaction> transactions;
                        std::size_t rejected = 0;
                        const taz::TxRelayReadResult read = taz::read_tx_relay_batch(sock, transactions, rejected, &err);
                        if (read == taz::TxRelayReadResult::Failed) {
                            std::cerr << "taznode: transaction relay rejected: " << err << "\n";
                            return false;
                        }
                        if (read == taz::TxRelayReadResult::Batch) {
                            CoreApplyTxRelayRequest relay;
                            relay.transactions = std::move(transactions);
                            relay.peer_id = authenticated_peer_id.empty() ? peer_id : authenticated_peer_id;
                            auto relay_future = relay.reply.get_future();
                            if (!core_queue.post(std::move(relay))) { std::cerr << kQueueFull; return false; }
                            taz::TxRelayStats stats;
                            if (!await_reply(relay_future, stats)) return false;
                            if (stats.accepted || stats.duplicates || stats.rejected)
                                std::cout << "taznode: relayed transactions accepted=" << stats.accepted
                                          << " duplicate=" << stats.duplicates << " rejected=" << stats.rejected << "\n";
                        }
                    }
                    // The consensus exchange, after sync and relay: only between two validators that proved keys.
                    // The connector sends what it has first; the accepter receives first.
                    if (!consensus_peer) return true;
                    const taz::Deadline phase_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                    auto receive_all = [&]() -> bool {
                        for (int n = 0; n < 256; ++n) {
                            if (stop_requested) return false;   // shutting down
                            std::uint8_t type = 0;
                            std::string payload;
                            if (!taz::recv_message(sock, type, payload, &err, phase_deadline)) {
                                std::cerr << "taznode: consensus receive failed: " << err << "\n";
                                return false;
                            }
                            if (type == taz::kMsgConsensusEnd) return true;
                            CoreConsensusInRequest cin;
                            cin.message.type = type;
                            cin.message.payload = payload;
                            cin.peer = peer_key;
                            auto cin_future = cin.reply.get_future();
                            if (!core_queue.post(std::move(cin))) { std::cerr << kQueueFull; return false; }
                            bool used;
                            if (!await_reply(cin_future, used)) return false;
                            if (!used) return false;   // the core logged why
                        }
                        std::cerr << "taznode: consensus peer sent too many messages\n";
                        return false;
                    };
                    auto send_all = [&]() -> bool {
                        CoreConsensusOutboxRequest out;
                        auto out_future = out.reply.get_future();
                        if (!core_queue.post(std::move(out))) { std::cerr << kQueueFull; return false; }
                        std::vector<taz::ConsensusWireMessage> messages;
                        if (!await_reply(out_future, messages)) return false;
                        for (const taz::ConsensusWireMessage& m : messages)
                            if (!taz::send_message(sock, m.type, m.payload, &err, phase_deadline)) {
                                std::cerr << "taznode: consensus send failed: " << err << "\n";
                                return false;
                            }
                        if (!taz::send_message(sock, taz::kMsgConsensusEnd, {}, &err, phase_deadline)) {
                            std::cerr << "taznode: consensus send failed: " << err << "\n";
                            return false;
                        }
                        return true;
                    };
                    return we_speak_first ? (send_all() && receive_all()) : (receive_all() && send_all());
                };
                // The sync decision, on the snapshot of the hello we sent: both sides saw the same two hellos,
                // so the direction is symmetric and nobody waits for data the other decided not to send.
                const std::uint64_t our_height = ours.best_height;
                const taz::Hash32 our_tip = ours.tip_hash;
                if (theirs.best_height == our_height && theirs.tip_hash == our_tip) {
                    std::cout << "taznode: already in sync at height " << our_height << "; nothing to send\n";
                    return relay_and_consensus();
                }
                if (our_height > theirs.best_height) {
                    if (!send_sync_blocks(sock, theirs.best_height, our_height)) return false;
                    return relay_and_consensus();
                }
                if (theirs.best_height > our_height) {
                    if (!receive_sync_blocks(sock, theirs.best_height - our_height)) return false;
                    return relay_and_consensus();
                }
                // Same height, different tip: a real fork. Ask, read the peer's ask, answer with our tip, read
                // their tip; then the core decides and makes the decision real (resolve_fork).
                if (our_height == 0) {
                    std::cerr << "taznode: the peer disagrees at genesis; refusing to continue\n";
                    return false;
                }
                const taz::Deadline fork_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
                const std::string want = std::to_string(our_height);
                if (!taz::send_message(sock, taz::kMsgWant, want, &err, fork_deadline)) {
                    std::cerr << "taznode: " << err << "\n";
                    return false;
                }
                std::uint8_t type = 0;
                std::string payload;
                if (!taz::recv_message(sock, type, payload, &err, fork_deadline)) {
                    std::cerr << "taznode: " << err << "\n";
                    return false;
                }
                if (type != taz::kMsgWant) {
                    std::cerr << "taznode: expected the peer to ask for our tip, got message type "
                              << static_cast<int>(type) << "\n";
                    return false;
                }
                CoreOurTipRequest tip_request;
                auto tip_future = tip_request.reply.get_future();
                if (!core_queue.post(std::move(tip_request))) { std::cerr << kQueueFull; return false; }
                taz::Block our_tip_block;
                if (!await_reply(tip_future, our_tip_block)) return false;
                if (!taz::send_message(sock, taz::kMsgBlocks, taz::block_to_json(our_tip_block), &err, fork_deadline)) {
                    std::cerr << "taznode: " << err << "\n";
                    return false;
                }
                if (!taz::recv_message(sock, type, payload, &err, fork_deadline)) {
                    std::cerr << "taznode: " << err << "\n";
                    return false;
                }
                if (type == taz::kMsgNoBlock) {
                    std::cerr << "taznode: the peer has no block at height " << our_height
                              << "; keeping our chain\n";
                    return true;
                }
                if (type != taz::kMsgBlocks) {
                    std::cerr << "taznode: expected the peer's tip block, got message type "
                              << static_cast<int>(type) << "\n";
                    return false;
                }
                CoreResolveForkRequest fork;
                fork.payload = payload;
                auto fork_future = fork.reply.get_future();
                if (!core_queue.post(std::move(fork))) { std::cerr << kQueueFull; return false; }
                bool fork_ok;
                if (!await_reply(fork_future, fork_ok)) return false;
                if (!fork_ok) return false;   // the core logged why
                return relay_and_consensus();
            };
            auto serve_inbound_connection = [&](PeerSlot& slot, taz::Socket peer, std::string peer_ipv4) {
                // Free the slot when this exchange is over, whatever happens.
                struct SlotGuard {
                    PeerSlot& s;
                    std::atomic<std::size_t>& active;
                    std::condition_variable* cv;
                    ~SlotGuard() { s.busy = false; --active; cv->notify_one(); }
                } guard{slot, active_peers, &slots_cv};
                // The ten seconds start when the connection is accepted, not at each read: the TLS handshake and
                // the hello exchange share this one deadline, exactly as the single-threaded node gave them.
                const taz::Deadline auth_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                bool peer_ok = false;
                std::string tls_err;
                if (tls_enabled) {
                    auto context = taz::TlsContext::make_server(tls_config, &tls_err);
                    if (!context) {
                        std::cerr << "taznode: TLS configuration failed: " << tls_err << "\n";
                    } else {
                        auto connection = context->accept(peer, &tls_err, auth_deadline);
                        if (!connection) {
                            std::cerr << "taznode: TLS peer refused: " << tls_err << "\n";
                        } else {
                            taz::TlsTransport transport(peer, std::move(context), std::move(connection));
                            peer_ok = run_peer_exchange(transport, peer_ipv4, auth_deadline, false);
                        }
                    }
                } else {
                    taz::PlainTransport transport(peer);
                    peer_ok = run_peer_exchange(transport, peer_ipv4, auth_deadline, false);
                }
                // finished(ok): the core counts it, records it against the IP, and answers the exchange. The
                // peer thread waits for that reply so the count lands before the slot frees.
                CoreFinishedRequest finished;
                finished.ok = peer_ok;
                finished.peer_ipv4 = peer_ipv4;
                auto done = finished.reply.get_future();
                if (core_queue.post(std::move(finished))) {
                    try { done.get(); } catch (const std::exception&) {}   // the shutdown refused it: nothing left to count
                } else {
                    std::cerr << kQueueFull;   // a peer could not be counted: logged, never silent
                }
            };

            // The accept thread: it takes the listening socket, charges the per-IP budget, and hands each
            // connection to a peer thread. It never does chain work and never waits on a peer's exchange.
            std::thread accept_thread([&] {
                taz::PeerRateLimiter& ip_limits = consensus ? consensus_ip_limits : peer_limits;   // a validator that only listens cannot know who will dial it
                while (!stop_requested) {
                    // Quota: stop taking new connections once `wanted` peers are served or in flight. Wait for a
                    // slot rather than break, so a peer that is refused frees its attempt and the node keeps going
                    // until `wanted` peers are served — exactly what the single-threaded loop did, where a peer was
                    // handled before the next was taken. Without this, more peers could be in flight than the quota
                    // allows and the served count would run past --max-peers.
                    if (!unlimited) {
                        std::unique_lock<std::mutex> quota_guard(slots_mutex);
                        while (!stop_requested && served_count + active_peers >= wanted)
                            slots_cv.wait_for(quota_guard, std::chrono::milliseconds(50),
                                              [&] { return stop_requested.load() || served_count + active_peers < wanted; });
                        if (stop_requested) break;
                    }
                    taz::Socket peer;
                    std::string peer_ipv4;
                    std::string accept_err;
                    if (!taz::accept_one(listener.socket, peer, &accept_err,
                                         std::chrono::steady_clock::now() + std::chrono::milliseconds(50), &peer_ipv4)) {
                        continue;   // no connection (or the wait expired): recheck the stop and quota conditions
                    }
                    {
                        std::lock_guard<std::mutex> guard(ip_limits_mutex);
                        if (!ip_limits.allow(peer_ipv4)) {
                            std::cerr << "taznode: rate-limited inbound connection from " << peer_ipv4
                                      << " (attempt budget or failure cooldown)\n";
                            peer.close();
                            continue;
                        }
                    }
                    // A peer thread per connection, capped at sixteen: claim a slot, or wait for one to come
                    // free. The thread is created under the slots lock, so shutdown can never miss it.
                    bool started = false;
                    {
                        std::unique_lock<std::mutex> guard(slots_mutex);
                        while (!stop_requested) {
                            for (auto& candidate : peer_slots) {
                                bool expected = false;
                                if (candidate.busy.compare_exchange_strong(expected, true)) {
                                    ++active_peers;   // the slot now belongs to a running peer thread; SlotGuard lowers it on the way out
                                    if (candidate.thread.joinable()) candidate.thread.join();   // the last exchange on this slot is over
                                    candidate.thread = std::thread(serve_inbound_connection, std::ref(candidate), std::move(peer), std::move(peer_ipv4));
                                    started = true;
                                    break;
                                }
                            }
                            if (started) break;
                            slots_cv.wait_for(guard, std::chrono::milliseconds(50), [&] { return stop_requested.load(); });
                        }
                        if (!started) peer.close();   // shutting down: drop the connection rather than leak it
                    }
                    if (!started) break;
                }
            });

            // The consensus dials: one outbound peer thread per configured validator. Each thread owns the wire
            // to its validator: dial it when its turn comes (200 ms after a good exchange, 1 s after a bad one,
            // as the single dial loop did), run the exchange through the core request queue, and touch neither
            // the chain nor the consensus directly. The per-dial tick the single-threaded loop made is the core
            // job now: the core ticks every 50 ms, and a message's effect — and the drive that follows it —
            // happens inside its handler. A dial is not a served peer and a failed dial does not touch the
            // exit code, counted exactly as before; a refused connect stays as quiet as it always was.
            std::vector<std::thread> outbound_peer_threads;
            if (consensus && !consensus_dial.empty()) {
                outbound_peer_threads.reserve(consensus_dial.size());
                for (std::size_t d = 0; d < consensus_dial.size(); ++d) {
                    outbound_peer_threads.emplace_back([&, d] {
                        auto next_dial = std::chrono::steady_clock::now();
                        while (!stop_requested) {
                            const auto now = std::chrono::steady_clock::now();
                            if (now < next_dial) {
                                // A short nap rather than one long sleep: shutdown is noticed within 50 ms,
                                // the same floor the single dial loop polled at.
                                const std::chrono::steady_clock::duration nap = next_dial - now;
                                std::this_thread::sleep_for(nap < std::chrono::milliseconds(50)
                                                                ? nap : std::chrono::milliseconds(50));
                                continue;
                            }
                            taz::Socket socket;
                            std::string dial_err;
                            bool dial_ok = false;
                            if (taz::connect_to(consensus_dial[d].first, consensus_dial[d].second, socket, &dial_err)) {
                                taz::PlainTransport transport(socket);
                                dial_ok = run_peer_exchange(transport, consensus_dial[d].first,
                                                            std::chrono::steady_clock::now() + std::chrono::seconds(3),
                                                            true);
                            }
                            next_dial = std::chrono::steady_clock::now() + std::chrono::milliseconds(dial_ok ? 200 : 1000);
                        }
                    });
                }
            }
            // The core thread: drain the request queue until the next timer, then run that timer's work. It
            // never touches a socket. A node with no timers still polls the queue at a short floor, so the core
            // stays responsive without spinning.
            auto next_block = std::chrono::steady_clock::now() + std::chrono::seconds(produce_every);
            auto next_consensus_tick = std::chrono::steady_clock::now();
            while (true) {
                if (stop_requested) break;
                if (serve_timeout != 0 && std::chrono::steady_clock::now() >= serve_deadline) {
                    // Running out of time is not a failure of this node: it served what it could.
                    std::cout << "taznode: stopped waiting after " << serve_timeout << "s with " << served_count
                              << quota() << " peer(s) served" << std::endl;
                    break;
                }
                if (!unlimited && served_count >= wanted && active_peers == 0) break;   // max-peers reached, every exchange done
                auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);   // floor: never spin
                if (consensus) deadline = std::min(deadline, next_consensus_tick);
                if (produce_every != 0) deadline = std::min(deadline, next_block);
                if (serve_timeout != 0) deadline = std::min(deadline, serve_deadline);
                if (deadline <= std::chrono::steady_clock::now())
                    deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1);
                drain_core_requests(core_queue, core_request_handler, deadline);
                // The timers that are due: the consensus tick, and a block when one is owed.
                if (consensus && std::chrono::steady_clock::now() >= next_consensus_tick) {
                    {
                        std::unique_lock<std::shared_mutex> writing(chain_lock);
                        consensus->tick(consensus_clock());
                    }
                    next_consensus_tick = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
                }
                if (produce_every != 0 && std::chrono::steady_clock::now() >= next_block) {
                    std::this_thread::sleep_until(next_block);
                    // The tip is read again every time: a peer may have brought blocks since the last tick, and the
                    // chain demands a timestamp strictly greater than the tip's.
                    const std::int64_t now = now_seconds();
                    std::int64_t tip_time;
                    {
                        std::shared_lock<std::shared_mutex> reading(chain_lock);
                        tip_time = chain.blocks().back().timestamp;
                    }
                    if (tip_time >= now + chain.max_future_seconds()) {
                        std::cerr << "taznode: not making a block: the chain's tip timestamp (" << tip_time
                                  << ") is beyond this clock; waiting\n";
                    } else {
                        const std::int64_t stamp = now > tip_time ? now : tip_time + 1;
                        taz::ChainResult made;
                        std::vector<taz::Transaction> txs;
                        {
                            // Chain first, then pool: the same order the API uses. The pool's transactions are chosen
                            // against the state they will be applied to, so none of them can be refused by the block.
                            std::unique_lock<std::shared_mutex> writing(chain_lock);
                            {
                                std::lock_guard<std::mutex> guard(pool_lock);
                                txs = pool.select(chain.state(), chain.height(), taz::MAX_BLOCK_TXS);
                            }
                            made = chain.producers().empty()
                                ? chain.append_block(txs, stamp, now + chain.max_future_seconds())
                                : chain.append_block_signed(txs, stamp, produce_sk, produce_pk, now + chain.max_future_seconds());
                        }
                        if (made.ok) {
                            std::lock_guard<std::mutex> guard(pool_lock);
                            pool.remove_included(txs);
                        }
                        prune_pool();
                        if (!made.ok) {
                            // With several producers it is not always our turn; that is a skipped tick, not a crash.
                            std::cerr << "taznode: no block this time: " << made.error << "\n";
                        } else {
                            std::string save_err;
                            bool saved = false;
                            {
                                // The save reads the whole chain, and an outbound exchange may be writing it: the
                                // file is written from one stable chain, under the write lock.
                                std::unique_lock<std::shared_mutex> writing(chain_lock);
                                saved = taz::save_chain_json(chain, chain_file, &save_err);
                            }
                            if (!saved) {
                                std::cerr << "taznode: cannot write " << chain_file << ": " << save_err << "\n";
                                hard_stop = true;          // stop the node, then leave through the normal shutdown
                                stop_requested = true;
                            } else {
                                std::uint64_t produced_height;
                                taz::Hash32 produced_hash;
                                {
                                    std::shared_lock<std::shared_mutex> reading(chain_lock);
                                    produced_height = chain.height();
                                    produced_hash = chain.blocks().back().hash();
                                }
                                std::cout << "taznode: produced block height=" << produced_height
                                          << " hash=" << taz::to_hex(produced_hash) << " transactions=" << txs.size()
                                          << (chain.producers().empty() ? " (unsigned: this chain declares no producers)" : " (signed by the producer)")
                                          << std::endl;
                            }
                        }
                    }
                    next_block = std::chrono::steady_clock::now() + std::chrono::seconds(produce_every);
                }
            }

            // Shutdown: stop accepting, close the queue so every waiting peer is refused instead of left hanging,
            // then join the threads. Every socket operation keeps a deadline, so each peer thread ends on its own.
            stop_requested = true;
            accept_thread.join();
            // Close the queue first: every peer thread still waiting on a reply is refused and ends, rather than
            // being left hanging while the dial thread finishes its exchange.
            core_queue.close();
            {
                std::lock_guard<std::mutex> guard(slots_mutex);
                for (auto& slot : peer_slots)
                    if (slot.thread.joinable()) slot.thread.join();
            }
            // The outbound threads are next: the queue is already closed, so a thread waiting on a reply is
            // refused and ends, and one waiting for its dial time wakes within 50 ms to see the stop.
            for (std::thread& thread : outbound_peer_threads)
                if (thread.joinable()) thread.join();
        }
        if (serve_api) api.stop();
        taz::net_cleanup();
        if (hard_stop) return 3;
        return all_ok ? 0 : 3;
    }

    // ---- block production: one transaction, one block, then save ----
    if (seen_transfer || seen_register || seen_transfer_asset || signing_asked) {
        const bool transfer_requested = seen_transfer || seen_sign_transfer;
        const bool sign_only = signing_asked;
        const std::string& active_transfer_spec = seen_sign_transfer ? sign_transfer_spec : transfer_spec;
        const std::string& active_asset_transfer_spec = seen_sign_asset_transfer ? sign_asset_transfer_spec : transfer_asset_spec;
        const char* what = seen_sign_accept_veto ? "--sign-accept-veto"
                          : transfer_requested ? (seen_sign_transfer ? "--sign-transfer" : "--transfer")
                          : (seen_register ? "--register-asset" : (seen_sign_asset_transfer ? "--sign-asset-transfer" : "--transfer-asset"));
        if (key_file.empty()) return usage_error(std::string(what) + " needs --key-file: a transaction must be signed by its sender");
        // Everything that can be wrong with the arguments is checked before the key is read or the chain is touched.
        taz::Address to{};
        taz::Amount amount = 0;
        std::uint8_t asset_kind = 0;
        taz::Hash32 doc_or_asset{};   // --register-asset: the document hash; --transfer-asset: the asset id
        taz::Address veto_account{};  // --sign-accept-veto: the account that offered this key as its veto key
        if (seen_sign_accept_veto) {
            if (!parse_address(sign_accept_veto_spec, veto_account))
                return usage_error("--sign-accept-veto wants the 40-hex address of the account that offered the veto key");
        } else if (transfer_requested) {
            const std::size_t colon = active_transfer_spec.find(':');
            if (colon == std::string::npos) return usage_error(std::string(what) + " wants <address>:<amount>");
            if (!parse_address(active_transfer_spec.substr(0, colon), to)) return usage_error("the transfer address must be 40 hex characters");
            if (!parse_amount(active_transfer_spec.substr(colon + 1), amount)) return usage_error("the transfer amount must be a decimal number");
        } else if (seen_register) {
            const std::size_t colon = register_spec.find(':');
            if (colon == std::string::npos) return usage_error("--register-asset wants <kind>:<document hash>");
            const std::string kind_text = register_spec.substr(0, colon), doc_text = register_spec.substr(colon + 1);
            taz::Amount kind_value = 0;
            if (!parse_amount(kind_text, kind_value) || kind_value < 1 || kind_value > 4)
                return usage_error("the asset kind must be 1 (land), 2 (vehicle), 3 (invoice) or 4 (other)");
            if (!is_hex64(doc_text)) return usage_error("the document hash must be 64 hex characters");
            asset_kind = static_cast<std::uint8_t>(kind_value);
            const std::vector<std::uint8_t> raw = from_hex(doc_text);
            for (std::size_t i = 0; i < doc_or_asset.size(); ++i) doc_or_asset[i] = raw[i];
        } else {
            const std::size_t colon = active_asset_transfer_spec.find(':');
            if (colon == std::string::npos) return usage_error(std::string(what) + " wants <asset id>:<address>");
            const std::string id_text = active_asset_transfer_spec.substr(0, colon);
            if (!is_hex64(id_text)) return usage_error("the asset id must be 64 hex characters");
            if (!parse_address(active_asset_transfer_spec.substr(colon + 1), to)) return usage_error("the new owner's address must be 40 hex characters");
            const std::vector<std::uint8_t> raw = from_hex(id_text);
            for (std::size_t i = 0; i < doc_or_asset.size(); ++i) doc_or_asset[i] = raw[i];
        }

        taz::PrivKey sk{};
        taz::PubKey pk{};
        std::string why;
        if (!read_key_file(key_file, sk, pk, why)) return usage_error(why);
        const taz::Address from = taz::address_from_pubkey(pk);

        taz::Transaction tx;
        tx.from = from;
        tx.fee = taz::FEE_TRANSFER_V1;
        tx.nonce = chain.state().nonce(from);
        tx.pubkey = pk;
        if (seen_sign_accept_veto) {
            tx.kind = taz::TxKind::AcceptVeto;
            tx.to = veto_account;            // the account that named this key; the chain checks the offer
        } else if (transfer_requested) {
            tx.to = to;
            tx.amount = amount;
        } else if (seen_register) {
            tx.kind = taz::TxKind::RegisterAsset;
            tx.owner = from;                 // an asset can only be registered by its owner, in the owner's own name
            tx.asset_kind = asset_kind;
            tx.doc_hash = doc_or_asset;
        } else {
            tx.kind = taz::TxKind::TransferAsset;
            tx.ref = doc_or_asset;           // the asset id
            tx.to = to;
            tx.owner = from;                 // the signer says he is the current owner; the chain checks the registry
        }
        if (!sign_transaction(tx, sk, pk, why)) {
            taz::secure_wipe(sk);
            return usage_error(why);
        }

        if (sign_only) {
            // Validate the same state transition against a disposable copy. Nothing is appended or persisted.
            taz::State preview = chain.state();
            const std::uint64_t next_height = chain.height() + 1;
            preview.begin_block(next_height);
            const taz::ApplyResult checked = preview.apply(tx, next_height);
            if (!checked.ok) {
                std::cerr << "taznode: transaction was refused: " << checked.error << "\n";
                taz::secure_wipe(sk);
                return 5;
            }
            std::cout << taz::transaction_to_json(tx) << "\n";
            taz::secure_wipe(sk);
            return 0;
        }

        const std::int64_t now = now_seconds();
        // The chain requires a timestamp strictly greater than the previous block. Two blocks produced inside the
        // same second would otherwise be refused, which looks like a chain bug and is only a clock resolution
        // problem, so step past the tip when needed.
        const std::int64_t tip_time = chain.blocks().back().timestamp;
        if (tip_time >= now + chain.max_future_seconds()) {
            std::cerr << "taznode: the chain's tip timestamp (" << tip_time
                      << ") is beyond this clock; refusing to extend a chain that cannot be extended\n";
            return 5;
        }
        const std::int64_t stamp = now > tip_time ? now : tip_time + 1;
        const std::int64_t max_timestamp = now + chain.max_future_seconds();      // a little clock slack, no more
        const std::vector<taz::Transaction> txs{tx};

        taz::ChainResult produced = chain.producers().empty()
            ? chain.append_block(txs, stamp, max_timestamp)
            : chain.append_block_signed(txs, stamp, sk, pk, max_timestamp);
        if (!produced.ok) {
            std::cerr << "taznode: the block was refused: " << produced.error << "\n";
            return 5;
        }
        // A block nobody can transport is a block nobody can verify: the sync path refuses anything larger than
        // one message, so producing one would fork this node off the network by itself. Refuse to make it, and
        // put the chain back the way it was — nothing has been written yet, so a reload is the honest rollback.
        if (taz::block_to_json(chain.blocks().back()).size() > taz::kMaxPayloadBytes) {
            std::cerr << "taznode: this block is larger than one sync message (" << taz::kMaxPayloadBytes
                      << " bytes), so no other node could ever receive it; not producing it\n";
            taz::Chain restored;
            std::string reload_err;
            if (taz::load_chain_json_text(taz::to_json(chain), restored, &reload_err))
                chain = std::move(restored);
            return 5;
        }
        std::string save_err;
        if (!taz::save_chain_json(chain, chain_file, &save_err)) {
            std::cerr << "taznode: cannot write " << chain_file << ": " << save_err << "\n";
            return 3;
        }
        if (seen_register)   // the id is made from chain id, owner and nonce; print it so it can be used with --transfer-asset
            std::cout << "taznode: registered asset id=" << taz::to_hex(taz::asset_id(tx.chain_id, tx.owner, tx.nonce)) << "\n";
        std::cout << "taznode: produced block height=" << chain.height()
                  << " hash=" << taz::to_hex(chain.blocks().back().hash())
                  << " state_root=" << taz::to_hex(chain.state().state_root())
                  << (chain.producers().empty() ? " (unsigned: this chain declares no producers)" : " (signed by the producer)")
                  << "\n";
    }

    return 0;
}
