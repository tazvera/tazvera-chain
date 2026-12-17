#pragma once
#include "taz/hello.hpp"
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace taz {

// v9.0: loopback transport for the handshake. Two processes on one machine, nothing on the internet.
//
// Deliberate limits of this step:
//   - listen_loopback() binds 127.0.0.1 only; to listen anywhere else the caller must name the address (listen_on);
//   - it carries one message at a time and no peer discovery;
//   - a successful handshake means "same chain", never "trusted peer". Hello is not authenticated, so any
//     stranger can claim to be a node. Peer identity is a separate milestone.
//
// Framing is decided here and used by every later message: u32 big-endian payload length, u8 message type, then
// the payload. Bounded on both ends, so a peer cannot make the node allocate more than kMaxPayloadBytes.

#ifdef _WIN32
using socket_t = std::uintptr_t;
inline constexpr socket_t kInvalidSocket = static_cast<socket_t>(~static_cast<std::uintptr_t>(0));
#else
using socket_t = int;
inline constexpr socket_t kInvalidSocket = -1;
#endif

// v9.4: 8 MiB payload cap. test_hardening91's 5,300-transfer sync case measures a block larger than
// 4 MiB; 8 MiB gives roughly 2x headroom over that observed block size while keeping a firm allocation bound.
inline constexpr std::uint32_t kMaxPayloadBytes = 8u * 1024u * 1024u;   // maximum reassembled logical payload
inline constexpr std::uint32_t kMaxWireMessageBytes = 64u * 1024u;       // complete frame, including 4-byte length
inline constexpr std::uint32_t kMaxStreamBytes = 32u * 1024u * 1024u;   // maximum reassembled stream
inline constexpr std::uint8_t kMsgHello = 1;
inline constexpr std::uint8_t kMsgChain = 2;   // a whole chain, as the export format writes it
inline constexpr std::uint8_t kMsgBlocks = 3;  // one block, as the export format writes it
inline constexpr std::uint8_t kMsgWant = 4;    // "give me your block at this height" (decimal payload)
inline constexpr std::uint8_t kMsgNoBlock = 5; // "I do not have that block"
inline constexpr std::uint8_t kMsgAuth = 6;    // an identity proof bound to this connection
inline constexpr std::uint8_t kMsgAccept = 7;  // the accepter confirming it will talk to this peer
inline constexpr std::uint8_t kMsgChunk = 8;   // transport chunk carrying an original message type
inline constexpr std::uint8_t kMsgTxRelay = 9; // bounded batch of signed transactions for peer relay
inline constexpr std::uint32_t kMaxTxRelayMessageBytes = 64u * 1024u;
inline constexpr std::uint8_t kMsgConsensusVote = 10; // protocol-4 only: exactly one canonical vote
inline constexpr std::uint8_t kMsgConsensusCertificate = 11; // protocol-4 only: one 3-or-4-vote certificate
inline constexpr std::uint8_t kMsgConsensusProposal = 12; // protocol-4 only: one block (export JSON) offered for the current height
inline constexpr std::uint8_t kMsgConsensusEnd = 13; // protocol-4 only: empty; ends one side's consensus batch on a connection
inline constexpr std::uint32_t kMaxConsensusProposalBytes = 1024u * 1024u;
inline constexpr std::uint32_t kMaxConsensusVoteMessageBytes = 234;
inline constexpr std::uint32_t kMinConsensusCertificateMessageBytes = 752; // 50-byte header + 3 votes
inline constexpr std::uint32_t kMaxConsensusCertificateMessageBytes = 986; // 50-byte header + 4 votes
inline constexpr std::uint32_t kMaxConsensusVotesPerMessage = 1;
inline constexpr std::uint32_t kMaxConsensusCertificatesPerMessage = 1;
inline constexpr int kTimeoutMs = 3000;

// WSAStartup on Windows, nothing elsewhere. Call once before any socket work.
bool net_startup(std::string* error = nullptr);
void net_cleanup();

class Socket {
public:
    Socket() = default;
    explicit Socket(socket_t handle) noexcept : handle_(handle) {}
    ~Socket() { close(); }
    Socket(Socket&& other) noexcept : handle_(other.handle_) { other.handle_ = kInvalidSocket; }
    Socket& operator=(Socket&& other) noexcept;
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    bool valid() const noexcept { return handle_ != kInvalidSocket; }
    socket_t raw() const noexcept { return handle_; }
    void close() noexcept;

private:
    socket_t handle_{kInvalidSocket};
};

struct Listener {
    Socket socket;
    std::uint16_t port{0};   // the real port, which matters when 0 was requested
};

// port 0 asks the OS for a free port; the chosen one comes back in Listener::port.
bool listen_loopback(std::uint16_t port, Listener& out, std::string* error = nullptr, int backlog = 4);
// A dotted-quad IPv4 address, strictly: four decimal parts, each 0..255, no leading zeros, nothing else.
bool is_ipv4_address(std::string_view text);
// Like listen_loopback, but on the given IPv4 address; "0.0.0.0" means every interface of this machine.
// reuse_address (default false, and ignored on Windows, where it would let another process take the port): lets a
// restarted node bind the port its killed predecessor just left in TIME_WAIT. Only a consensus node asks for it.
bool listen_on(std::string_view address, std::uint16_t port, Listener& out, std::string* error = nullptr, int backlog = 4,
               bool reuse_address = false);
bool connect_loopback(std::uint16_t port, Socket& out, std::string* error = nullptr);
// Connect to the given IPv4 address (checked with is_ipv4_address; anything else is refused before a socket is made).
// A connection that is neither made nor refused within `timeout` fails with a message that says so: a peer on another
// machine can simply not answer, and the operating system would wait minutes for it.
bool connect_to(std::string_view address, std::uint16_t port, Socket& out, std::string* error = nullptr,
                std::chrono::milliseconds timeout = std::chrono::milliseconds(10000));
// Raw bytes, for framing tests and for the transport itself.
bool send_all(const Socket& socket, std::string_view bytes, std::string* error = nullptr);
// A deadline of TimePoint::max() means "no deadline beyond the per-call socket timeout". Anything else is an
// absolute point in time: a peer that keeps trickling bytes is cut off there, not three seconds after each one.
using Deadline = std::chrono::steady_clock::time_point;
inline Deadline no_deadline() { return Deadline::max(); }

// The message layer (framing, chunking, hello, identity proof) is written against this interface and nothing else:
// it moves bytes to and from one peer and does not know what carries them.
class Transport {
public:
    virtual ~Transport() = default;
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    virtual bool send_all(std::string_view bytes, std::string* error, Deadline deadline) = 0;
    virtual bool recv_exact(std::size_t count, std::string& out, std::string* error, Deadline deadline) = 0;
    // Called once at the start of every message that is sent, before its first byte, with the deadline for that message.
    // A transport that enforces a deadline through a per-connection setting applies it here. Default: nothing to do.
    virtual bool prepare_send(Deadline deadline, std::string* error) { (void)deadline; (void)error; return true; }
    // Cut the connection: called when the peer broke the protocol, so that nothing more is read from it.
    virtual void shutdown() noexcept = 0;

protected:
    Transport() = default;
};

// The transport this node has always used: the bytes go straight onto a socket. It does not own the socket.
class PlainTransport final : public Transport {
public:
    explicit PlainTransport(const Socket& socket) noexcept : socket_(socket) {}
    bool send_all(std::string_view bytes, std::string* error, Deadline deadline) override;
    bool recv_exact(std::size_t count, std::string& out, std::string* error, Deadline deadline) override;
    bool prepare_send(Deadline deadline, std::string* error) override;
    void shutdown() noexcept override;
private:
    const Socket& socket_;
};

// With a deadline, accept_one() waits only until then and reports a timeout instead of blocking for ever.
bool accept_one(const Socket& listener, Socket& out, std::string* error = nullptr,
                Deadline deadline = no_deadline(), std::string* peer_ipv4 = nullptr);
bool recv_exact(const Socket& socket, std::size_t count, std::string& out, std::string* error = nullptr,
                Deadline deadline = no_deadline());

bool send_message(Transport& transport, std::uint8_t type, std::string_view payload, std::string* error = nullptr,
                  Deadline deadline = no_deadline());
bool recv_message(Transport& transport, std::uint8_t& type, std::string& payload, std::string* error = nullptr,
                  Deadline deadline = no_deadline());

// Compatibility-only chain handshake: checks framing and exchanges hello data, but does NOT authenticate a peer.
// `send_first` must be true on exactly one of the two ends. Use exchange_authenticated_hello for key proof.
bool exchange_hello(Transport& transport, const Hello& ours, Hello& theirs, bool send_first,
                    std::string* error = nullptr, Deadline deadline = no_deadline(),
                    std::string* their_raw_hello = nullptr);

// Stronger handshake: both peers sign their fresh hello and prove control of that identity over
// the transcript containing both exact hello frames. This authenticates keys, not peer authorization.
bool exchange_authenticated_hello(Transport& transport, Hello& ours, const PrivKey& private_seed,
                                   Hello& theirs, bool send_first, std::string* error = nullptr,
                                   Deadline deadline = no_deadline());

}  // namespace taz
