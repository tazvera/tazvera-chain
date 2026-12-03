// Process-level TLS CLI integration test: two real taznode processes sync over mutual TLS 1.3.
#include "taz/crypto.hpp"
#include "taz/persist.hpp"
#include "taz/net.hpp"
#include "taz/tls.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <cstdlib>
#ifndef TAZ_NODE_BINARY
#error "TAZ_NODE_BINARY must be defined"
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static constexpr const char* cert_a = R"PEM(-----BEGIN CERTIFICATE-----
MIIBpjCCAUygAwIBAgICEAAwCgYIKoZIzj0EAwIwGTEXMBUGA1UEAwwOdGF6dmVy
YS10ZXN0LWEwHhcNMjYwMTAxMDAwMDAwWhcNMzYxMjMxMDAwMDAwWjAZMRcwFQYD
VQQDDA50YXp2ZXJhLXRlc3QtYTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABFJY
9E6ZZABek5qGLWY9DzaFci0Twef89wkpZTMpsZTrPrZ6EP4mCOLLYzHIglzDuOf3
PctAKq0E78UcvXvHyNOjgYMwgYAwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8E
BAMCAYYwHwYDVR0RBBgwFocEfwAAAYIOdGF6dmVyYS10ZXN0LWEwHQYDVR0lBBYw
FAYIKwYBBQUHAwEGCCsGAQUFBwMCMB0GA1UdDgQWBBQ/JBLdjyzOhfcvpTQnAoNd
mR5erDAKBggqhkjOPQQDAgNIADBFAiEA1X5/3xp3MFsOY+TVguzF9RuxHDzFZ9kn
MTfyUYv69bACIBLZy1n1zvMSDRJ7f5VUJ+ZVioGGPpHub7GoIfBGGXmp
-----END CERTIFICATE-----
)PEM";
static constexpr const char* key_a = R"PEM(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgi3RDz4GniLICpQFx
2YcpbiuHmr1XwZCHAoEC1EA6y4KhRANCAARSWPROmWQAXpOahi1mPQ82hXItE8Hn
/PcJKWUzKbGU6z62ehD+Jgjiy2MxyIJcw7jn9z3LQCqtBO/FHL17x8jT
-----END PRIVATE KEY-----
)PEM";
static constexpr const char* cert_b = R"PEM(-----BEGIN CERTIFICATE-----
MIIBhzCCAS2gAwIBAgIUaHtt8e5UfimqOHTZGrPWfbwVMGQwCgYIKoZIzj0EAwIw
GTEXMBUGA1UEAwwOdGF6dmVyYS10ZXN0LWIwHhcNMjYxMjAyMTkwMjIwWhcNMzYx
MTI5MTkwMjIwWjAZMRcwFQYDVQQDDA50YXp2ZXJhLXRlc3QtYjBZMBMGByqGSM49
AgEGCCqGSM49AwEHA0IABJkt/+lgptO9q6+TZvM5r+Tej9jmJsLCLyl1E7jykwlR
KMyEzNxjEYYJ+vcBI6HbbqWJn4JBFGNSVgYo4C1zAfKjUzBRMB0GA1UdDgQWBBQT
7+FyRiiF4pghI0DMmfoiZT0wcTAfBgNVHSMEGDAWgBQT7+FyRiiF4pghI0DMmfoi
ZT0wcTAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0gAMEUCIQDgckQTjGy7
IeOIrsQzFMhRbTsdq8tOb6qmr4/FWzg6ZAIgIfsOPjA5sMH4zqpvEj4KDi+DmPXI
V3TKo17x384gK7w=
-----END CERTIFICATE-----
)PEM";
static constexpr const char* key_b = R"PEM(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQggfWSBnd5TWWkxyVz
lnfWZ0gaUotAfr95rZ8Zaf6OMj2hRANCAASZLf/pYKbTvauvk2bzOa/k3o/Y5ibC
wi8pdRO48pMJUSjMhMzcYxGGCfr3ASOh226liZ+CQRRjUlYGKOAtcwHy
-----END PRIVATE KEY-----
)PEM";

static std::string certificate_fingerprint(const std::string& cert, const std::string& key) {
    taz::TlsConfig config;
    config.certificate_file = cert;
    config.private_key_file = key;
    config.peer_fingerprint = std::string(64, '0'); // valid pin syntax; no handshake is performed here
    std::string error;
    auto context = taz::TlsContext::make_client(config, &error);
    if (!context) {
        std::cerr << "cannot load TLS fixture identity: " << error << "\\n";
        ++failures;
        return std::string(64, '0');
    }
    return taz::to_hex(context->certificate_fingerprint());
}
static void write_file(const fs::path& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
}
static std::string quote(const std::string& s) { return "\"" + s + "\""; }
#ifdef _WIN32
static std::string quote_windows_arg(const std::string& value) {
    std::string out = "\"";
    unsigned slashes = 0;
    for (char ch : value) {
        if (ch == '\\') { ++slashes; continue; }
        if (ch == '"') {
            out.append(slashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(slashes, '\\');
            out.push_back(ch);
        }
        slashes = 0;
    }
    out.append(slashes * 2, '\\');
    out.push_back('"');
    return out;
}
static int run(const std::string& executable, const std::string& arguments, const std::string& log_path) {
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    HANDLE log = CreateFileA(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return -1;
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = log;
    startup.hStdError = log;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION process{};
    std::string command_line = quote_windows_arg(executable) + arguments;
    const BOOL created = CreateProcessA(executable.c_str(), command_line.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(log);
    if (!created) return -1;
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exit_code);
}
#else
static int run(const std::string& executable, const std::string& arguments, const std::string& log_path) {
    const std::string command = quote(executable) + arguments + " > " + quote(log_path) + " 2>&1";
    const int rc = std::system(command.c_str());
    if (rc == -1) return -1;
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}
#endif
int main() {
    const fs::path dir = fs::temp_directory_path() / "taz-node-tls-cli-tests";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto server_chain_file = (dir / "server-chain.json").string();
    const auto client_chain_file = (dir / "client-chain.json").string();
    const auto ca_client_chain_file = (dir / "client-ca-chain.json").string();
    const auto ca_bundle_file = (dir / "trusted-ca.pem").string();
    const auto a_cert = (dir / "a.crt").string(), a_key = (dir / "a.key").string();
    const auto b_cert = (dir / "b.crt").string(), b_key = (dir / "b.key").string();
    const auto a_identity = (dir / "a-identity.key").string(), b_identity = (dir / "b-identity.key").string();
    const auto server_log = (dir / "server.log").string(), client_log = (dir / "client.log").string();
    const auto ca_server_log = (dir / "ca-server.log").string(), ca_client_log = (dir / "ca-client.log").string();
    fs::remove(server_chain_file, ec); fs::remove(client_chain_file, ec);
    taz::PrivKey sk0{}, sk1{}; taz::PubKey pk0{}, pk1{};
    CHECK(taz::generate_keypair(sk0, pk0)); CHECK(taz::generate_keypair(sk1, pk1));
    taz::Chain chain;
    CHECK(chain.init_genesis(taz::address_from_pubkey(pk0), 1000, taz::address_from_pubkey(pk1), 0));
    std::string error;
    CHECK(taz::save_chain_json(chain, client_chain_file, &error, true));
    const std::string genesis = taz::to_hex(chain.genesis_commitment());
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const std::vector<taz::Transaction> no_transactions;
    CHECK(chain.append_block(no_transactions, now, now + 120).ok);
    CHECK(taz::save_chain_json(chain, server_chain_file, &error, true));
    write_file(a_cert, cert_a); write_file(a_key, key_a);
    write_file(b_cert, cert_b); write_file(b_key, key_b);
    write_file(a_identity, taz::to_hex(sk0) + "\n" + taz::to_hex(pk0) + "\n");
    write_file(b_identity, taz::to_hex(sk1) + "\n" + taz::to_hex(pk1) + "\n");
    write_file(ca_bundle_file, std::string(cert_a) + std::string(cert_b));

    // Derive the expected pins from the exact fixture certificates, avoiding stale or hand-copied hashes.
    const std::string fp_a = certificate_fingerprint(a_cert, a_key);
    const std::string fp_b = certificate_fingerprint(b_cert, b_key);
    CHECK(taz::net_startup(&error));
    taz::Listener reserved;
    CHECK(taz::listen_loopback(0, reserved, &error));
    const unsigned short port = reserved.port;
    reserved.socket.close();
    const std::string exe = TAZ_NODE_BINARY;
    const std::string server_common = " --chain " + quote(server_chain_file) + " --expect-genesis " + genesis;
    const std::string client_common = " --chain " + quote(client_chain_file) + " --expect-genesis " + genesis;
    const std::string server = server_common + " --serve " + std::to_string(port) +
        " --max-peers 1 --serve-timeout 10 --tls-cert " + quote(a_cert) +
        " --tls-key " + quote(a_key) + " --tls-fingerprint " + fp_b +
        " --identity " + quote(a_identity) + " --require-identity --allow-peer " + taz::to_hex(taz::address_from_pubkey(pk1));
    const std::string client = client_common + " --peer 127.0.0.1:" + std::to_string(port) +
        " --tls-cert " + quote(b_cert) + " --tls-key " + quote(b_key) +
        " --tls-fingerprint " + fp_a +
        " --identity " + quote(b_identity) + " --require-identity --allow-peer " + taz::to_hex(taz::address_from_pubkey(pk0));

    const std::string invalid_name_args = client_common + " --peer 127.0.0.1:1 --tls-cert " +
        quote(b_cert) + " --tls-key " + quote(b_key) + " --tls-fingerprint " + fp_a +
        " --tls-server-name tazvera-test-a";
    CHECK(run(exe, invalid_name_args, (dir / "invalid-tls-name.log").string()) == 2);

    int server_rc = -1;
    std::thread server_thread([&] { server_rc = run(exe, server, server_log); });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const int client_rc = run(exe, client, client_log);
    server_thread.join();
    CHECK(client_rc == 0);
    CHECK(server_rc == 0);
    taz::Chain synced;
    taz::LoadOptions load_options;
    load_options.expected_genesis_commitment = chain.genesis_commitment();
    load_options.require_genesis_pin = true;
    CHECK(taz::load_chain_json(client_chain_file, synced, &error, load_options));
    CHECK(synced.height() == 1);
    // Repeat the full two-process sync using CA validation. The CLI must bind CA verification
    // to 127.0.0.1, and the server certificate fixture carries that exact IP in subjectAltName.
    taz::Chain ca_client_chain;
    CHECK(ca_client_chain.init_genesis(taz::address_from_pubkey(pk0), 1000, taz::address_from_pubkey(pk1), 0));
    CHECK(taz::save_chain_json(ca_client_chain, ca_client_chain_file, &error, true));
    taz::Listener ca_reserved;
    CHECK(taz::listen_loopback(0, ca_reserved, &error));
    const unsigned short ca_port = ca_reserved.port;
    ca_reserved.socket.close();
    const std::string ca_server = server_common + " --serve " + std::to_string(ca_port) +
        " --max-peers 1 --serve-timeout 10 --tls-cert " + quote(a_cert) +
        " --tls-key " + quote(a_key) + " --tls-ca " + quote(ca_bundle_file) +
        " --identity " + quote(a_identity) + " --require-identity --allow-peer " + taz::to_hex(taz::address_from_pubkey(pk1));
    const std::string ca_client_common = " --chain " + quote(ca_client_chain_file) + " --expect-genesis " + genesis;
    const std::string ca_client = ca_client_common + " --peer 127.0.0.1:" + std::to_string(ca_port) +
        " --tls-cert " + quote(b_cert) + " --tls-key " + quote(b_key) +
        " --tls-ca " + quote(ca_bundle_file) + " --tls-server-name tazvera-test-a" +
        " --identity " + quote(b_identity) + " --require-identity --allow-peer " + taz::to_hex(taz::address_from_pubkey(pk0));
    int ca_server_rc = -1;
    std::thread ca_server_thread([&] { ca_server_rc = run(exe, ca_server, ca_server_log); });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const int ca_client_rc = run(exe, ca_client, ca_client_log);
    ca_server_thread.join();
    CHECK(ca_client_rc == 0);
    CHECK(ca_server_rc == 0);
    taz::Chain ca_synced;
    CHECK(taz::load_chain_json(ca_client_chain_file, ca_synced, &error, load_options));
    CHECK(ca_synced.height() == 1);
    if (ca_client_rc != 0 || ca_server_rc != 0) {
        std::ifstream s(ca_server_log), c(ca_client_log);
        std::cerr << "CA server log:\n" << s.rdbuf() << "\nCA client log:\n" << c.rdbuf() << "\n";
    }
    if (client_rc != 0 || server_rc != 0) {
        std::ifstream s(server_log), c(client_log);
        std::cerr << "server log:\n" << s.rdbuf() << "\nclient log:\n" << c.rdbuf() << "\n";
    }
    taz::secure_wipe(sk0); taz::secure_wipe(sk1);
    taz::net_cleanup();
    fs::remove_all(dir, ec);
    if (failures == 0) { std::cout << "node TLS CLI tests: all passed\n"; return 0; }
    std::cerr << "node TLS CLI tests: " << failures << " failure(s)\n";
    return 1;
}
