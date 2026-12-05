#include "taz/rpc.hpp"
#include "taz/api.hpp"
#include "taz/persist.hpp"
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace taz {
namespace {

// ---- a small strict JSON reader: enough for a JSON-RPC envelope, nothing more -----------------------------------------
struct Json {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind{Kind::Null};
    std::string text;                                  // String: decoded; Number/Bool/Null: as written
    std::string raw;                                   // exactly as written (used to echo an id)
    std::vector<Json> items;                           // Array
    std::vector<std::string> keys;                     // Object: keys[i] belongs to members[i] (two vectors: a pair of an incomplete type is not allowed)
    std::vector<Json> members;
    const Json* find(std::string_view key) const {
        for (std::size_t i = 0; i < keys.size(); ++i) if (keys[i] == key) return &members[i];
        return nullptr;
    }
};

class Reader {
public:
    explicit Reader(std::string_view s) : s_(s) {}
    bool parse(Json& out) {
        skip();
        if (!value(out, 0)) return false;
        skip();
        return pos_ == s_.size();
    }
private:
    static constexpr int kMaxDepth = 8;
    static constexpr std::size_t kMaxNodes = 4000;
    std::string_view s_;
    std::size_t pos_{0}, nodes_{0};
    void skip() { while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_; }
    bool lit(std::string_view word) {
        if (s_.substr(pos_, word.size()) != word) return false;
        pos_ += word.size();
        return true;
    }
    bool value(Json& out, int depth) {
        if (depth > kMaxDepth || ++nodes_ > kMaxNodes || pos_ >= s_.size()) return false;
        const std::size_t start = pos_;
        const char c = s_[pos_];
        bool ok = false;
        if (c == '{') ok = object(out, depth);
        else if (c == '[') ok = array(out, depth);
        else if (c == '"') { out.kind = Json::Kind::String; ok = string(out.text); }
        else if (c == 't') { out.kind = Json::Kind::Bool; ok = lit("true"); }
        else if (c == 'f') { out.kind = Json::Kind::Bool; ok = lit("false"); }
        else if (c == 'n') { out.kind = Json::Kind::Null; ok = lit("null"); }
        else if (c == '-' || (c >= '0' && c <= '9')) { out.kind = Json::Kind::Number; ok = number(); }
        if (!ok) return false;
        out.raw = std::string(s_.substr(start, pos_ - start));
        if (out.kind == Json::Kind::Bool || out.kind == Json::Kind::Null || out.kind == Json::Kind::Number) out.text = out.raw;
        return true;
    }
    bool digits() {
        const std::size_t from = pos_;
        while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        return pos_ > from;
    }
    bool number() {
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return false;
        if (s_[pos_] == '0') ++pos_;
        else if (!digits()) return false;
        if (pos_ < s_.size() && s_[pos_] == '.') { ++pos_; if (!digits()) return false; }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (!digits()) return false;
        }
        return true;
    }
    static bool hex4(std::string_view h, unsigned& v) {
        v = 0;
        for (char c : h) {
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        ++pos_;  // opening quote
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c != '\\') { out.push_back(static_cast<char>(c)); continue; }
            if (pos_ >= s_.size()) return false;
            const char e = s_[pos_++];
            switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                unsigned v = 0;
                if (pos_ + 4 > s_.size() || !hex4(s_.substr(pos_, 4), v)) return false;
                pos_ += 4;
                if (v >= 0xD800 && v <= 0xDFFF) return false;   // surrogates are not needed here and not accepted
                if (v < 0x80) out.push_back(static_cast<char>(v));
                else if (v < 0x800) { out.push_back(static_cast<char>(0xC0 | (v >> 6))); out.push_back(static_cast<char>(0x80 | (v & 0x3F))); }
                else { out.push_back(static_cast<char>(0xE0 | (v >> 12))); out.push_back(static_cast<char>(0x80 | ((v >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (v & 0x3F))); }
                break;
            }
            default: return false;
            }
        }
        return false;
    }
    bool array(Json& out, int depth) {
        out.kind = Json::Kind::Array;
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
        for (;;) {
            Json item;
            skip();
            if (!value(item, depth + 1)) return false;
            out.items.push_back(std::move(item));
            skip();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == ']') { ++pos_; return true; }
            return false;
        }
    }
    bool object(Json& out, int depth) {
        out.kind = Json::Kind::Object;
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
        for (;;) {
            skip();
            if (pos_ >= s_.size() || s_[pos_] != '"') return false;
            std::string key;
            if (!string(key)) return false;
            for (const auto& k : out.keys) if (k == key) return false;   // a repeated key is ambiguous: refused
            skip();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            skip();
            Json v;
            if (!value(v, depth + 1)) return false;
            out.keys.push_back(std::move(key));
            out.members.push_back(std::move(v));
            skip();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == '}') { ++pos_; return true; }
            return false;
        }
    }
};

std::string quote(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out{"\""};
    for (char raw : value) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) { out += "\\u00"; out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
            else out.push_back(raw);
        }
    }
    out.push_back('"');
    return out;
}

// ---- results and errors ------------------------------------------------------------------------------------------------
constexpr int kParseError = -32700, kInvalidRequest = -32600, kNoMethod = -32601, kInvalidParams = -32602, kRefused = -32000;

struct Result {
    bool ok{false};
    std::string json;   // ok: the result; else the message
    int code{0};
    static Result good(std::string j) { return {true, std::move(j), 0}; }
    static Result bad(int c, std::string m) { return {false, std::move(m), c}; }
};

std::string quantity(std::uint64_t v) {
    char b[32];
    std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
    return b;
}

bool hex_digit(char c, unsigned& v) {
    if (c >= '0' && c <= '9') v = static_cast<unsigned>(c - '0');
    else if (c >= 'a' && c <= 'f') v = static_cast<unsigned>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v = static_cast<unsigned>(c - 'A' + 10);
    else return false;
    return true;
}
// "0x" followed by exactly `bytes` bytes of hex
bool fixed_hex(std::string_view text, std::uint8_t* out, std::size_t bytes) {
    if (text.size() != 2 + bytes * 2 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) return false;
    for (std::size_t i = 0; i < bytes; ++i) {
        unsigned hi = 0, lo = 0;
        if (!hex_digit(text[2 + i * 2], hi) || !hex_digit(text[3 + i * 2], lo)) return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}
// "0x" followed by an even number of hex digits, at most `max_bytes` bytes
bool var_hex(std::string_view text, std::size_t max_bytes, std::string& out) {
    if (text.size() < 2 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) return false;
    const std::size_t digits = text.size() - 2;
    if (digits == 0 || digits % 2 != 0 || digits / 2 > max_bytes) return false;
    out.clear();
    for (std::size_t i = 0; i < digits; i += 2) {
        unsigned hi = 0, lo = 0;
        if (!hex_digit(text[2 + i], hi) || !hex_digit(text[3 + i], lo)) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}
std::string hex0x(const std::uint8_t* data, std::size_t n) {
    constexpr char h[] = "0123456789abcdef";
    std::string out{"\"0x"};
    for (std::size_t i = 0; i < n; ++i) { out.push_back(h[data[i] >> 4]); out.push_back(h[data[i] & 15]); }
    out.push_back('"');
    return out;
}

const Json* param_array(const Json& request) {
    static const Json empty{[] { Json j; j.kind = Json::Kind::Array; return j; }()};
    const Json* p = request.find("params");
    if (p == nullptr) return &empty;
    return p->kind == Json::Kind::Array ? p : nullptr;
}

template <class F>
auto shared_chain(const RpcContext& c, F&& f) {
    std::shared_lock<std::shared_mutex> guard;
    if (c.chain_lock != nullptr) guard = std::shared_lock<std::shared_mutex>(*c.chain_lock);
    return f();
}

Result get_balance(const Json& params, const RpcContext& c) {
    if (params.items.empty() || params.items.size() > 2) return Result::bad(kInvalidParams, "params: [address, \"latest\"]");
    if (params.items.size() == 2 && !(params.items[1].kind == Json::Kind::String && params.items[1].text == "latest"))
        return Result::bad(kInvalidParams, "only the \"latest\" block is served; history is not available");
    Address who{};
    if (params.items[0].kind != Json::Kind::String || !fixed_hex(params.items[0].text, who.data(), who.size()))
        return Result::bad(kInvalidParams, "address must be 0x followed by 40 hexadecimal characters");
    const Amount balance = shared_chain(c, [&] { return c.chain.state().balance(who); });
    return Result::good(quote(quantity(balance)));
}

Result send_transaction(const Json& params, const RpcContext& c) {
    if (params.items.size() != 1 || params.items[0].kind != Json::Kind::String)
        return Result::bad(kInvalidParams, "params: [\"0x\" + hex of the transaction's JSON]");
    std::string text;
    if (!var_hex(params.items[0].text, kApiMaxTxBodyBytes, text))
        return Result::bad(kInvalidParams, "the transaction must be 0x followed by an even number of hex digits, at most " + std::to_string(kApiMaxTxBodyBytes) + " bytes once decoded");
    Transaction tx;
    std::string why;
    if (!parse_transaction_text(text, tx, &why)) return Result::bad(kInvalidParams, "not a transaction: " + why);
    if (c.pool == nullptr || c.pool_mutex == nullptr) return Result::bad(kRefused, "this node does not take transactions");
    Reject reject = Reject::None;
    bool accepted = false;
    {
        // Chain first, then pool: the order everything else uses.
        std::shared_lock<std::shared_mutex> guard;
        if (c.chain_lock != nullptr) guard = std::shared_lock<std::shared_mutex>(*c.chain_lock);
        std::lock_guard lock(*c.pool_mutex);
        accepted = c.pool->submit(tx, c.chain.state(), c.chain.height(), &why, &reject);
    }
    if (accepted) {
        const Hash32 id = tx.txid();
        return Result::good(hex0x(id.data(), id.size()));
    }
    const char* word = "invalid";
    switch (reject) {
    case Reject::Duplicate: word = "duplicate"; break;
    case Reject::SenderLimit: word = "sender limit"; break;
    case Reject::Full: word = "pool full"; break;
    default: break;
    }
    return Result::bad(kRefused, std::string(word) + ": " + why);
}

Result get_receipt(const Json& params, const RpcContext& c) {
    Hash32 id{};
    if (params.items.size() != 1 || params.items[0].kind != Json::Kind::String || !fixed_hex(params.items[0].text, id.data(), id.size()))
        return Result::bad(kInvalidParams, "params: [\"0x\" + 64 hexadecimal characters]");
    // A scan from the newest block back: there is no transaction index yet (see OPEN-DECISIONS.md).
    return shared_chain(c, [&]() -> Result {
        const auto& blocks = c.chain.blocks();
        for (std::size_t b = blocks.size(); b-- > 0;) {
            const auto& block = blocks[b];
            for (std::size_t i = 0; i < block.transactions.size(); ++i) {
                const Transaction& tx = block.transactions[i];
                if (tx.txid() != id) continue;
                const Hash32 bh = block.hash();
                return Result::good(
                    "{\"transactionHash\":" + hex0x(id.data(), id.size()) +
                    ",\"blockHash\":" + hex0x(bh.data(), bh.size()) +
                    ",\"blockNumber\":" + quote(quantity(block.height)) +
                    ",\"transactionIndex\":" + quote(quantity(i)) +
                    ",\"from\":" + hex0x(tx.from.data(), tx.from.size()) +
                    ",\"to\":" + hex0x(tx.to.data(), tx.to.size()) +
                    ",\"fee\":" + quote(quantity(tx.fee)) +
                    ",\"status\":\"0x1\"}");   // a transaction that is in a block has been applied; a failing one is never put into one
            }
        }
        return Result::good("null");
    });
}

Result dispatch(const std::string& method, const Json& request, const RpcContext& c) {
    const bool known = method == "eth_chainId" || method == "eth_blockNumber" || method == "eth_getBalance" ||
                       method == "taz_sendTransaction" || method == "taz_getTransactionReceipt";
    if (!known) {
        if (method == "eth_sendRawTransaction")
            return Result::bad(kNoMethod, "eth_sendRawTransaction is not served: an Ethereum raw transaction is not a TAZVERA transaction; use taz_sendTransaction");
        return Result::bad(kNoMethod, "method not found");
    }
    const Json* params = param_array(request);
    if (params == nullptr) return Result::bad(kInvalidParams, "params must be an array");
    if (method == "eth_chainId") return Result::good(quote(quantity(CHAIN_ID_NUMBER)));
    if (method == "eth_blockNumber") return Result::good(quote(quantity(shared_chain(c, [&] { return c.chain.height(); }))));
    if (method == "eth_getBalance") return get_balance(*params, c);
    if (method == "taz_sendTransaction") return send_transaction(*params, c);
    return get_receipt(*params, c);
}

std::string reply(const std::string& id_raw, const Result& r) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"id\":" + id_raw;
    if (r.ok) out += ",\"result\":" + r.json + "}";
    else out += ",\"error\":{\"code\":" + std::to_string(r.code) + ",\"message\":" + quote(r.json) + "}}";
    return out;
}

// One request object. Empty string: a notification, no answer.
std::string one(const Json& request, const RpcContext& c) {
    if (request.kind != Json::Kind::Object) return reply("null", Result::bad(kInvalidRequest, "a request must be a JSON object"));
    const Json* id = request.find("id");
    std::string id_raw = "null";
    if (id != nullptr) {
        if (id->kind != Json::Kind::String && id->kind != Json::Kind::Number && id->kind != Json::Kind::Null)
            return reply("null", Result::bad(kInvalidRequest, "id must be a string, a number or null"));
        id_raw = id->raw;
    }
    const Json* version = request.find("jsonrpc");
    const Json* method = request.find("method");
    if (version == nullptr || version->kind != Json::Kind::String || version->text != "2.0")
        return reply(id_raw, Result::bad(kInvalidRequest, "jsonrpc must be \"2.0\""));
    if (method == nullptr || method->kind != Json::Kind::String)
        return reply(id_raw, Result::bad(kInvalidRequest, "method must be a string"));
    const Result r = dispatch(method->text, request, c);
    if (id == nullptr) return {};   // a notification is never answered
    return reply(id_raw, r);
}

}  // namespace

std::string rpc_handle(std::string_view body, const RpcContext& context) {
    Json root;
    if (!Reader(body).parse(root)) return reply("null", Result::bad(kParseError, "parse error: the body is not valid JSON (or is nested too deeply)"));
    if (root.kind != Json::Kind::Array) return one(root, context);
    if (root.items.empty()) return reply("null", Result::bad(kInvalidRequest, "an empty batch is not a request"));
    if (root.items.size() > kRpcMaxBatch)
        return reply("null", Result::bad(kInvalidRequest, "a batch has at most " + std::to_string(kRpcMaxBatch) + " calls"));
    std::string out{"["};
    bool any = false;
    for (const Json& item : root.items) {
        const std::string answer = one(item, context);
        if (answer.empty()) continue;
        if (any) out.push_back(',');
        out += answer;
        any = true;
    }
    if (!any) return {};
    out.push_back(']');
    return out;
}

}  // namespace taz
