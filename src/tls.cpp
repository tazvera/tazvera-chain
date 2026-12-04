#include "taz/tls.hpp"
#include "taz/crypto.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/crypto.h>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <sys/time.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <mutex>

namespace taz {
namespace {

std::once_flag g_init_once;

void init_once() {
    std::call_once(g_init_once, [] {
        OPENSSL_init_ssl(OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS, nullptr);
    });
}

std::string last_error() {
    const unsigned long code = ERR_get_error();
    if (code == 0) return "unknown TLS error";
    char buf[256];
    ERR_error_string_n(code, buf, sizeof(buf));
    ERR_clear_error();
    return std::string(buf);
}

// Returns false if the OS refused the timeout: then the blocking call has no bound and must not run.
bool apply_socket_timeout(socket_t fd, int ms) {
    const int clamped = std::max(1, ms);
#ifdef _WIN32
    const DWORD value = static_cast<DWORD>(clamped);
    const SOCKET s = static_cast<SOCKET>(fd);
    if (::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&value), sizeof(value)) != 0) return false;
    if (::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&value), sizeof(value)) != 0) return false;
    return true;
#else
    timeval tv{};
    tv.tv_sec = clamped / 1000;
    tv.tv_usec = (clamped % 1000) * 1000;
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) return false;
    if (::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) return false;
    return true;
#endif
}

// TLS needs a socket timeout to cut off a stalled peer, but it must not leave its own behind: the same socket
// is used by the rest of the node, and changing its timeout would quietly change how everything else behaves.
struct TimeoutGuard {
#ifdef _WIN32
    DWORD old_recv{0};
    DWORD old_send{0};
#else
    timeval old_recv{};
    timeval old_send{};
#endif
    socket_t fd{kInvalidSocket};
    bool recv_saved{false};
    bool send_saved{false};

    explicit TimeoutGuard(socket_t handle) : fd(handle) {
        // Saved separately: if only one of them can be read back, only that one is restored. Restoring a value
        // we never read would be worse than leaving the timeout alone.
#ifdef _WIN32
        const SOCKET s = static_cast<SOCKET>(fd);
        int len = static_cast<int>(sizeof(DWORD));
        recv_saved = true; // If reading fails, restore the platform default (zero = no timeout).
        if (::getsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&old_recv), &len) != 0) old_recv = 0;
        len = static_cast<int>(sizeof(DWORD));
        send_saved = true;
        if (::getsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char*>(&old_send), &len) != 0) old_send = 0;
#else
        socklen_t len = static_cast<socklen_t>(sizeof(timeval));
        recv_saved = true; // If reading fails, restore the platform default (zero = no timeout).
        if (::getsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &old_recv, &len) != 0) old_recv = {};
        len = static_cast<socklen_t>(sizeof(timeval));
        send_saved = true;
        if (::getsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &old_send, &len) != 0) old_send = {};
#endif
    }
    ~TimeoutGuard() { restore(); }
    TimeoutGuard(const TimeoutGuard&) = delete;
    TimeoutGuard& operator=(const TimeoutGuard&) = delete;

    void restore() noexcept {
#ifdef _WIN32
        const SOCKET s = static_cast<SOCKET>(fd);
        if (recv_saved) ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&old_recv), sizeof(DWORD));
        if (send_saved) ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&old_send), sizeof(DWORD));
#else
        if (recv_saved) ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &old_recv, sizeof(timeval));
        if (send_saved) ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &old_send, sizeof(timeval));
#endif
        recv_saved = false;
        send_saved = false;
    }
};

bool expired(Deadline deadline) {
    return deadline != no_deadline() && std::chrono::steady_clock::now() >= deadline;
}

int remaining_ms(Deadline deadline) {
    if (deadline == no_deadline()) return kTimeoutMs;   // preserve the node's ordinary per-call timeout
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now()).count();
    return left <= 0 ? 1 : static_cast<int>(left);
}

 // OpenSSL's blocking SSL_write can restart the OS send timeout after each partial write.
 // Nonblocking I/O plus select() makes each retry share the same absolute deadline.
class NonBlockingGuard {
    socket_t fd_{kInvalidSocket};
    bool active_{false};
#ifdef _WIN32
#else
    int old_flags_{-1};
#endif
public:
    explicit NonBlockingGuard(socket_t fd) : fd_(fd) {
#ifdef _WIN32
        u_long enabled = 1;
        active_ = (::ioctlsocket(static_cast<SOCKET>(fd_), FIONBIO, &enabled) == 0);
#else
        old_flags_ = ::fcntl(fd_, F_GETFL, 0);
        if (old_flags_ >= 0) active_ = (::fcntl(fd_, F_SETFL, old_flags_ | O_NONBLOCK) == 0);
#endif
    }
    ~NonBlockingGuard() {
#ifdef _WIN32
        if (active_) { u_long disabled = 0; (void)::ioctlsocket(static_cast<SOCKET>(fd_), FIONBIO, &disabled); }
#else
        if (active_) (void)::fcntl(fd_, F_SETFL, old_flags_);
#endif
    }
    bool ready() const noexcept {
#ifdef _WIN32
        return active_;
#else
        return old_flags_ >= 0 && active_;
#endif
    }
};

bool wait_socket(socket_t fd, bool write_ready, Deadline deadline) {
    for (;;) {
        if (expired(deadline)) return false;
        const int ms = remaining_ms(deadline);
        fd_set fds;
        FD_ZERO(&fds);
#ifdef _WIN32
        FD_SET(static_cast<SOCKET>(fd), &fds);
#else
        FD_SET(fd, &fds);
#endif
        timeval tv{};
        tv.tv_sec = ms / 1000;
        tv.tv_usec = (ms % 1000) * 1000;
#ifdef _WIN32
        const int rc = ::select(0, write_ready ? nullptr : &fds, write_ready ? &fds : nullptr, nullptr, &tv);
#else
        const int rc = ::select(fd + 1, write_ready ? nullptr : &fds, write_ready ? &fds : nullptr, nullptr, &tv);
#endif
        if (rc > 0) return true;
        if (rc == 0) {
            // select() may round a sub-millisecond remainder down and time out just before the
            // absolute deadline. Recheck the clock and wait for the remaining fraction instead
            // of reporting a premature timeout (notably observable on Windows).
            if (deadline == no_deadline() || expired(deadline)) return false;
            continue;
        }
#ifndef _WIN32
        if (errno == EINTR) continue;
#endif
        return false;
    }
}

struct CtxDeleter { void operator()(SSL_CTX* p) const { if (p) SSL_CTX_free(p); } };
struct SslDeleter { void operator()(SSL* p) const { if (p) SSL_free(p); } };
struct CertDeleter { void operator()(X509* p) const { if (p) X509_free(p); } };
struct KeyDeleter { void operator()(EVP_PKEY* p) const { if (p) EVP_PKEY_free(p); } };

using CtxPtr = std::unique_ptr<SSL_CTX, CtxDeleter>;
using SslPtr = std::unique_ptr<SSL, SslDeleter>;
using CertPtr = std::unique_ptr<X509, CertDeleter>;
using KeyPtr = std::unique_ptr<EVP_PKEY, KeyDeleter>;

bool parse_fingerprint(std::string_view text, Hash32& out) {
    if (text.size() != 64) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int hi = nibble(text[i * 2]), lo = nibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

int defer_untrusted_chain_to_pin(int preverify_ok, X509_STORE_CTX* store) {
    if (preverify_ok == 1) return 1;
    if (store == nullptr) return 0;
    // Pin mode deliberately trusts the exact leaf hash after the handshake. Only issuer-chain errors
    // are deferred; validity dates, malformed certificates, revocation and other verification errors fail.
    switch (X509_STORE_CTX_get_error(store)) {
        case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
        case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
        case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
        case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
        case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
            return 1;
        default:
            return 0;
    }
}

int reject_password_prompt(char*, int, int, void*) { return 0; }

bool configure_identity(SSL_CTX* ctx, const TlsConfig& config, CertPtr& cert, std::string* error) {
    if (config.certificate_file.empty() || config.private_key_file.empty()) {
        if (error) *error = "TLS requires both --tls-cert and --tls-key";
        return false;
    }
    if (SSL_CTX_use_certificate_chain_file(ctx, config.certificate_file.c_str()) != 1) {
        if (error) *error = "cannot load TLS certificate file: " + last_error();
        return false;
    }
    // Nodes must never block on an interactive terminal prompt for a private-key passphrase.
    // Encrypted PEM keys are rejected; operators protect the unencrypted key file with OS permissions.
    SSL_CTX_set_default_passwd_cb(ctx, reject_password_prompt);
    if (SSL_CTX_use_PrivateKey_file(ctx, config.private_key_file.c_str(), SSL_FILETYPE_PEM) != 1) {
        if (error) *error = "cannot load TLS private key file: " + last_error();
        return false;
    }
    if (SSL_CTX_check_private_key(ctx) != 1) {
        if (error) *error = "TLS certificate and private key do not match: " + last_error();
        return false;
    }
    BIO* raw = BIO_new_file(config.certificate_file.c_str(), "r");
    if (!raw) {
        if (error) *error = "cannot read TLS certificate file: " + last_error();
        return false;
    }
    std::unique_ptr<BIO, decltype(&BIO_free)> bio(raw, BIO_free);
    cert.reset(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr));
    if (!cert) {
        if (error) *error = "TLS certificate file contains no readable leaf certificate: " + last_error();
        return false;
    }
    return true;
}

bool configure_peer_verification(SSL_CTX* ctx, const TlsConfig& config, Hash32& expected,
                                 bool& pin_mode, std::string* error) {
    const bool has_ca = !config.ca_file.empty();
    const bool has_pin = !config.peer_fingerprint.empty();
    if (has_ca == has_pin) {
        if (error) *error = "TLS requires exactly one of --tls-ca or --tls-fingerprint";
        return false;
    }
    pin_mode = has_pin;
    if (has_ca) {
        if (SSL_CTX_load_verify_locations(ctx, config.ca_file.c_str(), nullptr) != 1) {
            if (error) *error = "cannot load TLS CA file: " + last_error();
            return false;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        return true;
    }
    if (!parse_fingerprint(config.peer_fingerprint, expected)) {
        if (error) *error = "--tls-fingerprint must be exactly 64 hexadecimal SHA-256 characters";
        return false;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, defer_untrusted_chain_to_pin);
    return true;
}

bool fingerprint_of(X509* cert, Hash32& out) {
    out.fill(0);
    if (!cert) return false;
    unsigned char* der = nullptr;
    const int len = i2d_X509(cert, &der);
    if (len <= 0 || der == nullptr) {
        OPENSSL_free(der);
        return false;
    }
    out = sha256(std::span<const std::uint8_t>(der, static_cast<std::size_t>(len)));
    OPENSSL_free(der);
    return true;
}

// A stalled peer and a broken connection both surface as SSL_ERROR_SYSCALL. The errno is what tells them apart,
// and blaming the deadline for a reset connection would hide a real fault.
bool syscall_was_timeout() {
#ifdef _WIN32
    const int e = WSAGetLastError();
    return e == WSAETIMEDOUT || e == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT;
#endif
}

std::string syscall_error_text() {
#ifdef _WIN32
    return "socket error " + std::to_string(WSAGetLastError());
#else
    return std::string(std::strerror(errno));
#endif
}

// "Did we run out of time?" must be answered precisely: a real syscall error before the deadline is not a
// timeout, and a socket timeout is a timeout even when the clock is a millisecond short of the deadline.
bool ran_out_of_time(int ssl_error_code, Deadline deadline) {
    if (deadline == no_deadline()) return false;
    if (ssl_error_code == SSL_ERROR_SYSCALL) return syscall_was_timeout();
    return expired(deadline);
}

// SSL_accept/SSL_connect block, so the OS timeout does the cutting off and this loop does the accounting.
bool run_handshake(SSL* ssl, socket_t fd, bool server, Deadline deadline, std::string* error) {
    TimeoutGuard guard(fd);   // the socket's own timeout goes back when we leave, pass or fail
    for (;;) {
        if (expired(deadline)) {
            if (error) *error = "TLS handshake deadline expired";
            return false;
        }
        if (!apply_socket_timeout(fd, remaining_ms(deadline))) {
            if (error) *error = "could not set the socket timeout for the TLS handshake";
            return false;
        }
        ERR_clear_error();
        const int rc = server ? SSL_accept(ssl) : SSL_connect(ssl);
        if (rc == 1) return true;
        const int code = SSL_get_error(ssl, rc);
        if (code == SSL_ERROR_WANT_READ || code == SSL_ERROR_WANT_WRITE) continue;
        if (error) {
            *error = ran_out_of_time(code, deadline)
                         ? "TLS handshake deadline expired"
                         : "TLS handshake failed: " +
                               (code == SSL_ERROR_SYSCALL ? syscall_error_text() : last_error());
        }
        return false;
    }
}

}  // namespace

struct TlsContext::Impl {
    CtxPtr ctx;
    CertPtr cert;
    bool server{false};
    bool pin_mode{false};
    Hash32 expected_peer_fingerprint{};
    std::string expected_peer_name;
};

struct TlsContext::Conn::Impl {
    SslPtr ssl;
};

TlsContext::TlsContext() : impl_(std::make_unique<Impl>()) {}
TlsContext::~TlsContext() = default;

std::unique_ptr<TlsContext> TlsContext::make_server(const TlsConfig& config, std::string* error) {
    init_once();
    std::unique_ptr<TlsContext> self(new TlsContext());
    self->impl_->server = true;
    self->impl_->ctx.reset(SSL_CTX_new(TLS_server_method()));
    if (!self->impl_->ctx) { if (error) *error = "could not create TLS server context: " + last_error(); return nullptr; }
    if (!SSL_CTX_set_min_proto_version(self->impl_->ctx.get(), TLS1_3_VERSION) ||
        !SSL_CTX_set_max_proto_version(self->impl_->ctx.get(), TLS1_3_VERSION)) {
        if (error) *error = "could not pin TLS 1.3: " + last_error();
        return nullptr;
    }
    if (!configure_identity(self->impl_->ctx.get(), config, self->impl_->cert, error) ||
        !configure_peer_verification(self->impl_->ctx.get(), config, self->impl_->expected_peer_fingerprint,
                                     self->impl_->pin_mode, error)) return nullptr;
    SSL_CTX_set_verify(self->impl_->ctx.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                       self->impl_->pin_mode ? defer_untrusted_chain_to_pin : nullptr);
    if (!fingerprint_of(self->impl_->cert.get(), self->fingerprint_)) {
        if (error) *error = "could not calculate local TLS certificate fingerprint";
        return nullptr;
    }
    return self;
}

std::unique_ptr<TlsContext> TlsContext::make_client(const TlsConfig& config, std::string* error) {
    init_once();
    std::unique_ptr<TlsContext> self(new TlsContext());
    self->impl_->ctx.reset(SSL_CTX_new(TLS_client_method()));
    if (!self->impl_->ctx) { if (error) *error = "could not create TLS client context: " + last_error(); return nullptr; }
    if (!SSL_CTX_set_min_proto_version(self->impl_->ctx.get(), TLS1_3_VERSION) ||
        !SSL_CTX_set_max_proto_version(self->impl_->ctx.get(), TLS1_3_VERSION)) {
        if (error) *error = "could not pin TLS 1.3: " + last_error();
        return nullptr;
    }
    if (!configure_identity(self->impl_->ctx.get(), config, self->impl_->cert, error) ||
        !configure_peer_verification(self->impl_->ctx.get(), config, self->impl_->expected_peer_fingerprint,
                                     self->impl_->pin_mode, error)) return nullptr;
    self->impl_->expected_peer_name = config.peer_name;
    // A CA chain proves that a certificate was issued by a trusted CA; it does not prove that
    // it belongs to the address this client intended to contact. Require and verify that identity.
    if (!self->impl_->pin_mode) {
        if (config.peer_name.empty()) {
            if (error) *error = "CA-verified TLS clients require the expected peer DNS name or IPv4 address";
            return nullptr;
        }
        X509_VERIFY_PARAM* verify = SSL_CTX_get0_param(self->impl_->ctx.get());
        // Do not fall back to the legacy subject Common Name; endpoint identities belong in subjectAltName.
        X509_VERIFY_PARAM_set_hostflags(verify, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT | X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
        const int name_ok = is_ipv4_address(config.peer_name)
            ? X509_VERIFY_PARAM_set1_ip_asc(verify, config.peer_name.c_str())
            : X509_VERIFY_PARAM_set1_host(verify, config.peer_name.c_str(), config.peer_name.size());
        if (name_ok != 1) {
            if (error) *error = "could not configure TLS peer-name verification";
            return nullptr;
        }
    }
    if (!fingerprint_of(self->impl_->cert.get(), self->fingerprint_)) {
        if (error) *error = "could not calculate local TLS certificate fingerprint";
        return nullptr;
    }
    return self;
}

bool verify_peer_pin(SSL* ssl, const Hash32& expected, std::string* error) {
    X509* peer = SSL_get_peer_certificate(ssl);
    if (!peer) {
        if (error) *error = "TLS peer did not present a certificate";
        return false;
    }
    Hash32 actual{};
    const bool fingerprint_ok = fingerprint_of(peer, actual);
    X509_free(peer);
    if (!fingerprint_ok) {
        if (error) *error = "could not calculate TLS peer certificate fingerprint";
        return false;
    }
    if (CRYPTO_memcmp(actual.data(), expected.data(), expected.size()) != 0) {
        if (error) *error = "TLS peer certificate fingerprint mismatch";
        return false;
    }
    return true;
}

std::unique_ptr<TlsContext::Conn> TlsContext::accept(const Socket& socket, std::string* error, Deadline deadline) {
    if (!impl_->server) { if (error) *error = "this TLS context cannot accept connections"; return nullptr; }
    std::unique_ptr<Conn> conn(new Conn());
    conn->impl_->ssl.reset(SSL_new(impl_->ctx.get()));
    if (!conn->impl_->ssl) { if (error) *error = "could not create TLS session: " + last_error(); return nullptr; }
    if (SSL_set_fd(conn->impl_->ssl.get(), static_cast<int>(socket.raw())) != 1) {
        if (error) *error = "could not attach the socket to TLS: " + last_error();
        return nullptr;
    }
    if (!run_handshake(conn->impl_->ssl.get(), socket.raw(), true, deadline, error)) return nullptr;
    if (impl_->pin_mode && !verify_peer_pin(conn->impl_->ssl.get(), impl_->expected_peer_fingerprint, error)) return nullptr;
    return conn;
}

std::unique_ptr<TlsContext::Conn> TlsContext::connect(const Socket& socket, std::string* error, Deadline deadline) {
    if (impl_->server) { if (error) *error = "this TLS context cannot start connections"; return nullptr; }
    std::unique_ptr<Conn> conn(new Conn());
    conn->impl_->ssl.reset(SSL_new(impl_->ctx.get()));
    if (!conn->impl_->ssl) { if (error) *error = "could not create TLS session: " + last_error(); return nullptr; }
    if (SSL_set_fd(conn->impl_->ssl.get(), static_cast<int>(socket.raw())) != 1) {
        if (error) *error = "could not attach the socket to TLS: " + last_error();
        return nullptr;
    }
    // Send SNI for DNS-based CA identities. IP literals are verified against IP subjectAltName
    // and must not be sent as DNS SNI values.
    if (!impl_->pin_mode && !is_ipv4_address(impl_->expected_peer_name) &&
        SSL_set_tlsext_host_name(conn->impl_->ssl.get(), impl_->expected_peer_name.c_str()) != 1) {
        if (error) *error = "could not configure TLS server name indication";
        return nullptr;
    }
    if (!run_handshake(conn->impl_->ssl.get(), socket.raw(), false, deadline, error)) return nullptr;
    if (impl_->pin_mode && !verify_peer_pin(conn->impl_->ssl.get(), impl_->expected_peer_fingerprint, error)) return nullptr;
    return conn;
}

TlsContext::Conn::Conn() : impl_(std::make_unique<Impl>()) {}
TlsContext::Conn::~Conn() = default;

Hash32 TlsContext::Conn::peer_certificate_fingerprint() const {
    if (!impl_->ssl) return Hash32{};
    X509* peer = SSL_get_peer_certificate(impl_->ssl.get());
    if (!peer) return Hash32{};
    Hash32 out{};
    (void)fingerprint_of(peer, out);
    X509_free(peer);
    return out;
}

bool TlsContext::Conn::send_all(std::string_view bytes, std::string* error, Deadline deadline) {
    const socket_t fd = SSL_get_fd(impl_->ssl.get());
    TimeoutGuard timeout_guard(fd);
    NonBlockingGuard nonblocking_guard(fd);
    if (!nonblocking_guard.ready()) {
        if (error) *error = "could not make the socket nonblocking for TLS I/O";
        return false;
    }
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        if (expired(deadline)) { if (error) *error = "TLS write deadline expired"; return false; }
        const int n = SSL_write(impl_->ssl.get(), bytes.data() + sent,
                                static_cast<int>(std::min<std::size_t>(bytes.size() - sent, 1u << 20)));
        if (n > 0) { sent += static_cast<std::size_t>(n); continue; }
        const int code = SSL_get_error(impl_->ssl.get(), n);
        if (code == SSL_ERROR_WANT_READ || code == SSL_ERROR_WANT_WRITE) {
            if (wait_socket(fd, code == SSL_ERROR_WANT_WRITE, deadline)) continue;
            if (error) *error = expired(deadline) ? "TLS write deadline expired" : "TLS write timed out";
            return false;
        }
        if (error) {
            *error = ran_out_of_time(code, deadline)
                         ? "TLS write deadline expired"
                         : "TLS write failed: " +
                               (code == SSL_ERROR_SYSCALL ? syscall_error_text() : last_error());
        }
        return false;
    }
    return true;
}

bool TlsContext::Conn::recv_exact(std::size_t count, std::string& out, std::string* error, Deadline deadline) {
    const socket_t fd = SSL_get_fd(impl_->ssl.get());
    TimeoutGuard timeout_guard(fd);
    NonBlockingGuard nonblocking_guard(fd);
    if (!nonblocking_guard.ready()) {
        if (error) *error = "could not make the socket nonblocking for TLS I/O";
        out.clear();
        return false;
    }
    out.assign(count, '\0');
    std::size_t got = 0;
    while (got < count) {
        if (expired(deadline)) { out.clear(); if (error) *error = "TLS read deadline expired"; return false; }
        const int n = SSL_read(impl_->ssl.get(), &out[got],
                               static_cast<int>(std::min<std::size_t>(count - got, 1u << 20)));
        if (n > 0) { got += static_cast<std::size_t>(n); continue; }
        const int code = SSL_get_error(impl_->ssl.get(), n);
        if (code == SSL_ERROR_WANT_READ || code == SSL_ERROR_WANT_WRITE) {
            if (wait_socket(fd, code == SSL_ERROR_WANT_WRITE, deadline)) continue;
            if (error) *error = expired(deadline) ? "TLS read deadline expired" : "TLS read timed out";
            out.clear();
            return false;
        }
        if (error) {
            *error = ran_out_of_time(code, deadline)
                         ? "TLS read deadline expired"
                         : "TLS read failed: " +
                               (code == SSL_ERROR_SYSCALL ? syscall_error_text() : last_error());
        }
        out.clear();
        return false;
    }
    return true;
}

}  // namespace taz
