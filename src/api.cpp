#include "taz/api.hpp"
#include "taz/rpc.hpp"
#include "taz/export.hpp"
#include "taz/net.hpp"
#include "taz/persist.hpp"
#include "taz/types.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace taz {
namespace {

constexpr std::size_t kMaxRequestLine = 8u * 1024u;
constexpr unsigned kMaxConnections = 8;
constexpr auto kRequestTimeout = std::chrono::seconds(10);

bool hex_value(char c, std::uint8_t& out) {
    if (c >= '0' && c <= '9') out = static_cast<std::uint8_t>(c - '0');
    else if (c >= 'a' && c <= 'f') out = static_cast<std::uint8_t>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') out = static_cast<std::uint8_t>(c - 'A' + 10);
    else return false;
    return true;
}

template <std::size_t N>
bool parse_hex(std::string_view text, std::array<std::uint8_t, N>& out) {
    if (text.size() != N * 2) return false;
    for (std::size_t i = 0; i < N; ++i) {
        std::uint8_t hi = 0, lo = 0;
        if (!hex_value(text[i * 2], hi) || !hex_value(text[i * 2 + 1], lo)) return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string json_string(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (char raw : value) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out.push_back(hex[(c >> 4) & 0x0f]);
                out.push_back(hex[c & 0x0f]);
            } else out.push_back(static_cast<char>(c));
        }
    }
    out.push_back('"');
    return out;
}

struct Response {
    int status{200};
    std::string reason{"OK"};
    std::string body;
};

Response error_response(int status, std::string_view reason, std::string_view message) {
    return {status, std::string(reason), "{\"error\":" + json_string(message) + "}"};
}

std::string asset_json(const Hash32& id, const AssetRecord& asset) {
    return "{\"asset_id\":" + json_string(to_hex(id)) +
           ",\"asset_kind\":" + std::to_string(asset.asset_kind) +
           ",\"doc_hash\":" + json_string(to_hex(asset.doc_hash)) +
           ",\"created_at\":" + json_string(std::to_string(asset.created_at)) + "}";
}

Response route_get(const Chain& chain, std::string_view path, std::string_view query) {
    if (path == "/assets") {
        std::size_t limit = 100;
        bool limit_seen = false, after_seen = false;
        Hash32 after{};
        std::size_t pos = 0;
        while (pos < query.size()) {
            const std::size_t amp = query.find('&', pos);
            const std::string_view item = query.substr(pos, amp == std::string_view::npos ? query.size() - pos : amp - pos);
            const std::size_t equal = item.find('=');
            if (equal == std::string_view::npos || equal == 0)
                return error_response(400, "Bad Request", "assets query parameters must be key=value pairs");
            const std::string_view key = item.substr(0, equal);
            const std::string_view value = item.substr(equal + 1);
            if (key == "after") {
                if (after_seen || !parse_hex(value, after))
                    return error_response(400, "Bad Request", "after must be one 64-character hexadecimal asset id");
                after_seen = true;
            } else if (key == "limit") {
                if (limit_seen || value.empty())
                    return error_response(400, "Bad Request", "limit must be supplied once as an integer from 1 to 100");
                unsigned parsed_limit = 0;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), parsed_limit);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
                    parsed_limit == 0 || parsed_limit > 100)
                    return error_response(400, "Bad Request", "limit must be an integer from 1 to 100");
                limit = parsed_limit;
                limit_seen = true;
            } else {
                return error_response(400, "Bad Request", "unknown assets query parameter");
            }
            if (amp == std::string_view::npos) break;
            pos = amp + 1;
            if (pos == query.size())
                return error_response(400, "Bad Request", "assets query parameters must not be empty");
        }

        const auto& registry = chain.state().assets();
        auto it = after_seen ? registry.upper_bound(after) : registry.begin();
        std::string body = "{\"assets\":[";
        std::size_t count = 0;
        Hash32 last{};
        bool has_last = false;
        while (it != registry.end() && count < limit) {
            if (count != 0) body.push_back(',');
            body += asset_json(it->first, it->second);
            last = it->first;
            has_last = true;
            ++count;
            ++it;
        }
        body += "],\"next_after\":";
        body += it != registry.end() && has_last ? json_string(to_hex(last)) : "null";
        body.push_back('}');
        return {200, "OK", std::move(body)};
    }

    if (path == "/status") {
        return {200, "OK",
            "{\"chain_id\":" + json_string(CHAIN_ID) +
            ",\"protocol_version\":" + std::to_string(PROTOCOL_VERSION) +
            ",\"height\": " + json_string(std::to_string(chain.height())) +
            ",\"genesis\":" + json_string(to_hex(chain.genesis_commitment())) + "}"};
    }

    // What a wallet needs to build a valid transaction, from the node itself. Every value comes from types.hpp (or the
    // chain's height); nothing here is a number of its own. Numbers that can be large are strings, as in /balance and
    // /status; the protocol version is a small number, as in /status.
    if (path == "/chain") {
        return {200, "OK",
            "{\"chain_id\":" + json_string(CHAIN_ID) +
            ",\"protocol_version\":" + std::to_string(PROTOCOL_VERSION) +
            ",\"transfer_fee\":" + json_string(std::to_string(FEE_TRANSFER_V1)) +
            ",\"height\":" + json_string(std::to_string(chain.height())) + "}"};
    }

    constexpr std::string_view balance_prefix = "/balance/";
    if (path.starts_with(balance_prefix)) {
        Address address{};
        if (!parse_hex(path.substr(balance_prefix.size()), address))
            return error_response(400, "Bad Request", "address must be exactly 40 hexadecimal characters");
        return {200, "OK",
            "{\"balance\":" + json_string(std::to_string(chain.state().balance(address))) +
            ",\"nonce\":" + json_string(std::to_string(chain.state().nonce(address))) + "}"};
    }

    constexpr std::string_view assets_prefix = "/assets/";
    if (path.starts_with(assets_prefix)) {
        Address address{};
        if (!parse_hex(path.substr(assets_prefix.size()), address))
            return error_response(400, "Bad Request", "address must be exactly 40 hexadecimal characters");
        std::string body = "[";
        bool first = true;
        for (const auto& [id, asset] : chain.state().assets()) {
            if (asset.owner != address) continue;
            if (!first) body.push_back(',');
            first = false;
            body += asset_json(id, asset);
        }
        body.push_back(']');
        return {200, "OK", std::move(body)};
    }

    constexpr std::string_view asset_prefix = "/asset/";
    if (path.starts_with(asset_prefix)) {
        Hash32 id{};
        if (!parse_hex(path.substr(asset_prefix.size()), id))
            return error_response(400, "Bad Request", "asset id must be exactly 64 hexadecimal characters");
        const AssetRecord* asset = chain.state().find_asset(id);
        if (!asset) return error_response(404, "Not Found", "asset was not found");
        return {200, "OK", asset_json(id, *asset)};
    }

    constexpr std::string_view block_prefix = "/block/";
    if (path.starts_with(block_prefix)) {
        const std::string_view digits = path.substr(block_prefix.size());
        std::uint64_t height = 0;
        if (digits.empty()) return error_response(400, "Bad Request", "block height must be a decimal integer");
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), height);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size())
            return error_response(400, "Bad Request", "block height must be a decimal integer");
        if (height >= chain.blocks().size() || chain.blocks()[static_cast<std::size_t>(height)].height != height)
            return error_response(404, "Not Found", "block was not found");
        return {200, "OK", block_to_json(chain.blocks()[static_cast<std::size_t>(height)])};
    }

    return error_response(404, "Not Found", "endpoint was not found");
}

bool read_request_line(const Socket& socket, std::string& line, Deadline deadline) {
    line.clear();
    for (;;) {
        std::string byte;
        if (!recv_exact(socket, 1, byte, nullptr, deadline)) return false;
        line.push_back(byte[0]);
        if (line.size() > kMaxRequestLine) return false;
        if (line.size() >= 2 && line[line.size() - 2] == '\r' && line.back() == '\n') {
            line.resize(line.size() - 2);
            return true;
        }
    }
}



struct RequestHeaders {
    std::string host;
    std::string origin;
    bool host_seen{false};
    bool host_duplicate{false};
    bool origin_seen{false};
    bool origin_duplicate{false};
    // Only POST /tx looks at these.
    std::string content_type, content_length;
    bool content_type_seen{false}, content_type_duplicate{false};
    bool content_length_seen{false}, content_length_duplicate{false};
    bool transfer_encoding_seen{false};
};

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

bool read_request_headers(const Socket& socket, Deadline deadline, RequestHeaders& headers) {
    // Consume and validate all headers before replying; never trust a browser-supplied Host value.
    constexpr std::size_t kMaxHeaderBytes = 8u * 1024u;
    std::size_t consumed = 0;
    std::string line;
    while (consumed <= kMaxHeaderBytes) {
        line.clear();
        for (;;) {
            std::string byte;
            if (!recv_exact(socket, 1, byte, nullptr, deadline)) return false;
            line.push_back(byte[0]);
            ++consumed;
            if (consumed > kMaxHeaderBytes) return false;
            if (line.size() >= 2 && line[line.size() - 2] == '\r' && line.back() == '\n') {
                line.resize(line.size() - 2);
                break;
            }
        }
        if (line.empty()) return true;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) return false;
        const std::string_view name(line.data(), colon);
        std::size_t value_start = colon + 1;
        while (value_start < line.size() && (line[value_start] == ' ' || line[value_start] == '\t')) ++value_start;
        std::size_t value_end = line.size();
        while (value_end > value_start && (line[value_end - 1] == ' ' || line[value_end - 1] == '\t')) --value_end;
        const std::string value = line.substr(value_start, value_end - value_start);
        if (ascii_iequals(name, "host")) {
            if (headers.host_seen) headers.host_duplicate = true;
            headers.host_seen = true;
            headers.host = value;
        } else if (ascii_iequals(name, "origin")) {
            if (headers.origin_seen) headers.origin_duplicate = true;
            headers.origin_seen = true;
            headers.origin = value;
        } else if (ascii_iequals(name, "content-type")) {
            if (headers.content_type_seen) headers.content_type_duplicate = true;
            headers.content_type_seen = true;
            headers.content_type = value;
        } else if (ascii_iequals(name, "content-length")) {
            if (headers.content_length_seen) headers.content_length_duplicate = true;
            headers.content_length_seen = true;
            headers.content_length = value;
        } else if (ascii_iequals(name, "transfer-encoding")) {
            headers.transfer_encoding_seen = true;
        }
    }
    return false;
}

bool valid_loopback_host(std::string_view host, std::uint16_t port) {
    const std::string suffix = ":" + std::to_string(port);
    return host == "127.0.0.1" + suffix || host == "localhost" + suffix;
}

bool valid_origin_value(std::string_view origin) {
    const bool https = origin.starts_with("https://");
    const bool http = origin.starts_with("http://");
    const std::size_t scheme = https ? 8u : (http ? 7u : 0u);
    if (scheme == 0 || origin.size() == scheme) return false;
    for (std::size_t i = scheme; i < origin.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(origin[i]);
        if (c <= 0x20 || c == 0x7f || c == '/' || c == '?' || c == '#' ||
            c == '@' || c == '*' || c == '\\' || c == ',') return false;
    }
    return true;
}

bool origin_is_allowed(std::string_view origin, const std::vector<std::string>& allowed_origins) {
    if (!valid_origin_value(origin)) return false;
    return std::find(allowed_origins.begin(), allowed_origins.end(), origin) != allowed_origins.end();
}

bool drain_oversized_request_line(const Socket& socket, std::string_view prefix, Deadline deadline) {
    char previous = prefix.size() >= 2 ? prefix[prefix.size() - 2] : '\0';
    char last = prefix.empty() ? '\0' : prefix.back();
    while (!(previous == '\r' && last == '\n')) {
        std::string byte;
        if (!recv_exact(socket, 1, byte, nullptr, deadline)) return false;
        previous = last;
        last = byte[0];
    }
    RequestHeaders ignored;
    return read_request_headers(socket, deadline, ignored);
}

void send_response(const Socket& socket, const Response& response, std::string_view cors_origin = {},
                   bool options = false, bool allow_post = false) {
    std::string wire = "HTTP/1.1 " + std::to_string(response.status) + " " + response.reason + "\r\n";
    if (!response.body.empty()) wire += "Content-Type: application/json\r\n";
    wire += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
    wire += "Connection: close\r\n";
    if (!cors_origin.empty()) {
        wire += "Access-Control-Allow-Origin: " + std::string(cors_origin) + "\r\n";
        wire += "Vary: Origin\r\n";
    }
    if (options) {
        wire += allow_post ? "Allow: GET, POST\r\n" : "Allow: GET\r\n";
        wire += allow_post ? "Access-Control-Allow-Methods: GET, POST\r\n" : "Access-Control-Allow-Methods: GET\r\n";
        if (allow_post) wire += "Access-Control-Allow-Headers: Content-Type\r\n";
    }
    wire += "\r\n";
    wire += response.body;
    (void)send_all(socket, wire, nullptr);
}

bool is_json_media_type(std::string_view value) {
    // "application/json", any case, optionally followed by parameters such as "; charset=utf-8". Nothing else.
    const std::size_t semi = value.find(';');
    std::string_view type = value.substr(0, semi);
    while (!type.empty() && (type.back() == ' ' || type.back() == '\t')) type.remove_suffix(1);
    return ascii_iequals(type, "application/json");
}

// Read and throw away what the client is still sending, so that closing the connection after an early refusal does
// not reset it before the client has read the refusal. Bounded in bytes and in time.
void drain_body(const Socket& socket, std::uint64_t declared) {
    const Deadline until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    std::uint64_t left = declared < (8u << 20) ? declared : (8u << 20);
    while (left > 0) {
        const std::size_t chunk = left < 4096 ? static_cast<std::size_t>(left) : 4096;
        std::string ignored;
        if (!recv_exact(socket, chunk, ignored, nullptr, until)) return;
        left -= chunk;
    }
}

// For a refusal sent before the body was read: take whatever the client is still sending (at most 64 KiB, and only
// until it goes quiet for 100 ms), so that closing does not reset the connection and take the refusal with it. Windows
// does exactly that to a client whose request is still unread; Linux usually does not, which is how it hid.
void drain_quiet(const Socket& socket) {
    for (std::size_t n = 0; n < 64u * 1024u; ++n) {
        std::string ignored;
        if (!recv_exact(socket, 1, ignored, nullptr, std::chrono::steady_clock::now() + std::chrono::milliseconds(100))) return;
    }
}

// The body of a POST that carries JSON, with every way of refusing it spelled out. Shared by POST /tx and POST /rpc.
// `answered` set: the refusal has already been sent (or the client went silent) and nothing more must be said.
struct JsonBody {
    bool ok{false};
    bool answered{false};
    Response refusal;
    std::string text;
};
JsonBody read_json_body(const Socket& socket, const RequestHeaders& headers, Deadline deadline, bool& body_read, std::uint64_t max_bytes) {
    JsonBody out;
    auto refuse = [&](Response r) { out.refusal = std::move(r); return out; };
    if (headers.transfer_encoding_seen)
        return refuse(error_response(400, "Bad Request", "Transfer-Encoding is not accepted; send the body with a Content-Length"));
    if (headers.content_type_duplicate || !headers.content_type_seen || !is_json_media_type(headers.content_type))
        return refuse(error_response(415, "Unsupported Media Type", "Content-Type must be application/json"));
    if (headers.content_length_duplicate)
        return refuse(error_response(400, "Bad Request", "more than one Content-Length header"));
    if (!headers.content_length_seen)
        return refuse(error_response(411, "Length Required", "Content-Length is required"));
    const std::string& digits = headers.content_length;
    if (digits.empty() || digits.size() > 19 || digits.find_first_not_of("0123456789") != std::string::npos)
        return refuse(error_response(400, "Bad Request", "Content-Length must be a whole number of bytes"));
    const std::uint64_t length = std::stoull(digits);
    if (length > max_bytes) {
        Response r = error_response(413, "Payload Too Large", "the body is larger than " + std::to_string(max_bytes) + " bytes");
        send_response(socket, r);
        drain_body(socket, length);
        body_read = true;     // taken and thrown away: nothing is left unread
        out.answered = true;
        return out;
    }
    if (length == 0) return refuse(error_response(400, "Bad Request", "the body is empty"));
    body_read = true;
    if (!recv_exact(socket, static_cast<std::size_t>(length), out.text, nullptr, deadline)) {
        out.answered = true;  // the client stopped sending: close without an answer, like any slow request
        return out;
    }
    out.ok = true;
    return out;
}

// POST /tx. One transaction per request. Every way of saying no has a status and a sentence.
Response post_tx(const Chain& chain, Mempool& pool, std::mutex& pool_mutex, std::shared_mutex* chain_lock, const Socket& socket,
                 const RequestHeaders& headers, Deadline deadline, bool& body_read) {
    JsonBody in = read_json_body(socket, headers, deadline, body_read, kApiMaxTxBodyBytes);
    if (in.answered) return {0, {}, {}};
    if (!in.ok) return in.refusal;
    const std::string& text = in.text;
    Transaction tx;
    std::string why;
    if (!parse_transaction_text(text, tx, &why))
        return error_response(400, "Bad Request", "the body is not a valid transaction: " + why);
    Reject reject = Reject::None;
    std::size_t pending = 0;
    bool accepted = false;
    {
        // Order: chain lock first, then pool. The node that owns the chain takes them in the same order to make a block.
        std::shared_lock<std::shared_mutex> chain_guard;
        if (chain_lock != nullptr) chain_guard = std::shared_lock<std::shared_mutex>(*chain_lock);
        std::lock_guard lock(pool_mutex);
        accepted = pool.submit(tx, chain.state(), chain.height(), &why, &reject);
        pending = pool.size();
    }
    if (accepted)
        return {202, "Accepted", "{\"accepted\":true,\"txid\":" + json_string(to_hex(tx.txid())) + ",\"pending\":" + std::to_string(pending) + "}"};
    switch (reject) {
    case Reject::Duplicate: return error_response(409, "Conflict", why);
    case Reject::SenderLimit: return error_response(429, "Too Many Requests", why);
    case Reject::Full: return error_response(503, "Service Unavailable", why);
    default: return error_response(422, "Unprocessable Entity", why);   // the transaction itself is not valid
    }
}

void serve_one(const Chain& chain, const Socket& socket, std::uint16_t port,
                const std::vector<std::string>& allowed_origins, Mempool* pool, std::mutex* pool_mutex, std::shared_mutex* chain_lock) {
    const Deadline deadline = std::chrono::steady_clock::now() + kRequestTimeout;
    std::string line;
    if (!read_request_line(socket, line, deadline)) {
        // An overlong request line is a client error; a silent or slow peer is simply closed at its deadline.
        if (line.size() > kMaxRequestLine && drain_oversized_request_line(socket, line, deadline))
            send_response(socket, error_response(400, "Bad Request", "request line exceeds 8 KiB"));
        return;
    }

    RequestHeaders headers;
    if (!read_request_headers(socket, deadline, headers)) {
        send_response(socket, error_response(400, "Bad Request", "request headers are malformed, incomplete or exceed 8 KiB"));
        return;
    }
    // From here on every answer, whatever it is, is followed by taking what the client is still sending when the
    // request announced a body that this code did not read (see drain_quiet). POST /tx disarms it once it has read the body.
    struct DrainGuard {
        const Socket& socket;
        bool armed;
        ~DrainGuard() { if (armed) drain_quiet(socket); }
    } guard{socket, headers.content_length_seen || headers.transfer_encoding_seen};
    if (headers.host_duplicate || (headers.host_seen && !valid_loopback_host(headers.host, port))) {
        send_response(socket, error_response(400, "Bad Request", "Host must be 127.0.0.1 or localhost with this API port"));
        return;
    }
    if (headers.origin_duplicate) {
        send_response(socket, error_response(400, "Bad Request", "multiple Origin headers are not allowed"));
        return;
    }
    const std::string_view cors_origin = origin_is_allowed(headers.origin, allowed_origins)
        ? std::string_view(headers.origin) : std::string_view{};

    const std::size_t first_space = line.find(' ');
    const std::size_t second_space = first_space == std::string::npos
        ? std::string::npos : line.find(' ', first_space + 1);
    if (first_space == std::string::npos || second_space == std::string::npos ||
        line.find(' ', second_space + 1) != std::string::npos ||
        (line.substr(second_space + 1) != "HTTP/1.0" && line.substr(second_space + 1) != "HTTP/1.1")) {
        send_response(socket, error_response(400, "Bad Request", "malformed HTTP request line"));
        return;
    }

    const std::string_view method(line.data(), first_space);
    const std::string_view target(line.data() + first_space + 1, second_space - first_space - 1);
    const std::size_t question = target.find('?');
    const std::string_view path = target.substr(0, question);
    const std::string_view query = question == std::string_view::npos ? std::string_view{} : target.substr(question + 1);
    if (path.empty() || path.front() != '/' || path.find('#') != std::string_view::npos ||
        (question != std::string_view::npos && path != "/assets")) {
        send_response(socket, error_response(400, "Bad Request", "request path is invalid"), cors_origin);
        return;
    }
    if (method == "OPTIONS") {
        // /rpc takes POST on every server (its reads work without a pool); the other paths only where a pool takes transactions.
        send_response(socket, Response{204, "No Content", {}}, cors_origin, true, pool != nullptr || path == "/rpc");
        return;
    }
    if (path == "/rpc") {
        if (method != "POST") {
            send_response(socket, error_response(405, "Method Not Allowed", "POST a JSON-RPC 2.0 request to /rpc"), cors_origin);
            return;
        }
        // Same rule as POST /tx: a page from another origin must not drive the node through the user's browser.
        if (headers.origin_seen && cors_origin.empty()) {
            send_response(socket, error_response(403, "Forbidden", "this Origin is not allowed to use the JSON-RPC endpoint"));
            return;
        }
        bool body_read = false;
        guard.armed = true;
        JsonBody in = read_json_body(socket, headers, deadline, body_read, kApiMaxRpcBodyBytes);
        if (!in.answered) {
            if (!in.ok) {
                send_response(socket, in.refusal, cors_origin);
            } else {
                const RpcContext context{chain, pool, pool_mutex, chain_lock};
                const std::string answer = rpc_handle(in.text, context);
                send_response(socket, answer.empty() ? Response{204, "No Content", {}} : Response{200, "OK", answer}, cors_origin);
            }
        }
        if (body_read) guard.armed = false;
        return;
    }
    if (pool != nullptr && method == "POST" && path == "/tx") {
        // A page from another origin must not be able to push transactions through the user's browser.
        if (headers.origin_seen && cors_origin.empty()) {
            send_response(socket, error_response(403, "Forbidden", "this Origin is not allowed to submit transactions"));
            return;
        }
        bool body_read = false;
        guard.armed = true;   // a POST with no Content-Length may still send a body; take it before closing (Windows resets otherwise)
        const Response r = post_tx(chain, *pool, *pool_mutex, chain_lock, socket, headers, deadline, body_read);
        if (r.status != 0) send_response(socket, r, cors_origin);
        if (body_read) guard.armed = false;
        return;
    }
    constexpr std::string_view pending_prefix = "/pending/";
    if (pool != nullptr && path.starts_with(pending_prefix)) {
        if (method != "GET") {
            send_response(socket, error_response(405, "Method Not Allowed", "Only GET is allowed on /pending"), cors_origin);
            return;
        }
        Address who{};
        if (!parse_hex(path.substr(pending_prefix.size()), who)) {
            send_response(socket, error_response(400, "Bad Request", "address must be exactly 40 hexadecimal characters"), cors_origin);
            return;
        }
        Mempool::PendingInfo info;
        {
            // Chain first, then pool: the order everything else uses.
            std::shared_lock<std::shared_mutex> chain_guard;
            if (chain_lock != nullptr) chain_guard = std::shared_lock<std::shared_mutex>(*chain_lock);
            std::lock_guard lock(*pool_mutex);
            info = pool->pending_for(who, chain.state(), chain.height());
        }
        send_response(socket, {200, "OK", "{\"address\":" + json_string(to_hex(who)) + ",\"pending\":" + json_string(std::to_string(info.pending)) +
                                           ",\"next_nonce\":" + json_string(std::to_string(info.next_nonce)) + "}"}, cors_origin);
        return;
    }
    if (pool != nullptr && path == "/tx") {
        send_response(socket, error_response(405, "Method Not Allowed", "Only POST is allowed on /tx"), cors_origin);
        return;
    }
    if (method != "GET") {
        send_response(socket, error_response(405, "Method Not Allowed", pool != nullptr
            ? "Only GET is allowed here; the one write is POST /tx"
            : "Only GET is allowed; this API is read-only"), cors_origin);
        return;
    }
    Response answer;
    {
        std::shared_lock<std::shared_mutex> chain_guard;   // the node may be adding a block: read a settled chain
        if (chain_lock != nullptr) chain_guard = std::shared_lock<std::shared_mutex>(*chain_lock);
        answer = route_get(chain, path, query);
    }
    send_response(socket, answer, cors_origin);
}

}  // namespace

struct ApiServer::Impl {
    const Chain* chain{nullptr};
    Mempool* pool{nullptr};      // set only by the start() that takes one: without it the API is read-only
    std::mutex pool_mutex;
    std::mutex* pool_lock{&pool_mutex};      // the caller's, when it brought its own (ApiLocks)
    std::shared_mutex* chain_lock{nullptr};  // null: the chain is never changed while the API runs
    std::vector<std::string> allowed_origins;
    Listener listener;
    std::atomic<bool> stopping{false};
    std::atomic<unsigned> active{0};
    std::thread accept_thread;
    mutable std::mutex mutex;
    std::condition_variable idle;
    bool started{false};
    bool network_started{false};

    void accept_loop() {
        while (!stopping.load(std::memory_order_acquire)) {
            Socket peer;
            std::string error;
            if (!accept_one(listener.socket, peer, &error,
                            std::chrono::steady_clock::now() + std::chrono::milliseconds(100))) {
                continue;
            }
            const unsigned previous = active.fetch_add(1, std::memory_order_acq_rel);
            if (previous >= kMaxConnections) {
                active.fetch_sub(1, std::memory_order_acq_rel);
                peer.close();
                continue;
            }
            try {
                std::thread([this, peer = std::move(peer)]() mutable {
                    try {
                        serve_one(*chain, peer, listener.port, allowed_origins, pool, pool_lock, chain_lock);
                    } catch (...) {
                        // A malformed request or allocation failure must not terminate the node process.
                    }
                    peer.close();
                    {
                        // Notified under the lock: stop() may only see zero once this thread is done with `idle`, or
                        // it destroys the condition variable while notify_all() is still running (ThreadSanitizer).
                        std::lock_guard lock(mutex);
                        active.fetch_sub(1, std::memory_order_acq_rel);
                        idle.notify_all();
                    }
                }).detach();
            } catch (...) {
                peer.close();
                active.fetch_sub(1, std::memory_order_acq_rel);
                idle.notify_all();
            }
        }
    }
};

ApiServer::ApiServer() : impl_(std::make_unique<Impl>()) {}
ApiServer::~ApiServer() { stop(); }
ApiServer::ApiServer(ApiServer&& other) noexcept : impl_(std::move(other.impl_)) {}
ApiServer& ApiServer::operator=(ApiServer&& other) noexcept {
    if (this != &other) {
        stop();
        impl_ = std::move(other.impl_);
    }
    return *this;
}

bool ApiServer::start(const Chain& chain, std::uint16_t port, std::string* error) {
    return start(chain, port, std::vector<std::string>{}, error);
}

bool ApiServer::start(const Chain& chain, Mempool& pool, std::uint16_t port,
                      const std::vector<std::string>& allowed_origins, std::string* error) {
    if (!impl_ || impl_->started) {
        if (error) *error = "API server is already started";
        return false;
    }
    impl_->pool = &pool;
    if (!start(chain, port, allowed_origins, error)) { impl_->pool = nullptr; return false; }
    return true;
}

bool ApiServer::start(const Chain& chain, Mempool& pool, ApiLocks locks, std::uint16_t port,
                      const std::vector<std::string>& allowed_origins, std::string* error) {
    if (!impl_ || impl_->started) {
        if (error) *error = "API server is already started";
        return false;
    }
    if (locks.pool == nullptr || locks.chain == nullptr) {
        if (error) *error = "ApiLocks needs both locks";
        return false;
    }
    impl_->pool_lock = locks.pool;
    impl_->chain_lock = locks.chain;
    if (!start(chain, pool, port, allowed_origins, error)) { impl_->pool_lock = &impl_->pool_mutex; impl_->chain_lock = nullptr; return false; }
    return true;
}

bool ApiServer::start(const Chain& chain, std::uint16_t port,
                      const std::vector<std::string>& allowed_origins, std::string* error) {
    if (!impl_ || impl_->started) {
        if (error) *error = "API server is already started";
        return false;
    }
    for (const std::string& origin : allowed_origins) {
        if (!valid_origin_value(origin)) {
            if (error) *error = "CORS origins must be exact http:// or https:// origins; '*' is forbidden";
            return false;
        }
    }
    if (!net_startup(error)) return false;
    impl_->network_started = true;
    if (!listen_loopback(port, impl_->listener, error, 16)) {
        net_cleanup();
        impl_->network_started = false;
        return false;
    }
    impl_->chain = &chain;
    impl_->allowed_origins = allowed_origins;
    impl_->stopping.store(false, std::memory_order_release);
    impl_->started = true;
    try {
        impl_->accept_thread = std::thread([state = impl_.get()] { state->accept_loop(); });
    } catch (...) {
        impl_->listener.socket.close();
        impl_->started = false;
        net_cleanup();
        impl_->network_started = false;
        if (error) *error = "could not start the API accept thread";
        return false;
    }
    return true;
}

void ApiServer::wait() {
    if (impl_ && impl_->accept_thread.joinable()) impl_->accept_thread.join();
}

void ApiServer::stop() {
    if (!impl_ || !impl_->started) return;
    impl_->stopping.store(true, std::memory_order_release);
    if (impl_->accept_thread.joinable()) impl_->accept_thread.join();
    {
        std::unique_lock lock(impl_->mutex);
        impl_->idle.wait(lock, [this] { return impl_->active.load(std::memory_order_acquire) == 0; });
    }
    impl_->listener.socket.close();
    impl_->started = false;
    if (impl_->network_started) {
        net_cleanup();
        impl_->network_started = false;
    }
}

bool ApiServer::running() const noexcept {
    return impl_ && impl_->started && !impl_->stopping.load(std::memory_order_acquire);
}

std::uint16_t ApiServer::port() const noexcept {
    return impl_ ? impl_->listener.port : 0;
}

}  // namespace taz
