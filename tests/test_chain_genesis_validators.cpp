// Slice 6b: the protocol-4 validator set is bound into the genesis commitment (domain V5) and into the chain file.
//
// A chain with a validator set commits the set's hash in its genesis commitment, so two chains with different sets can
// never share a genesis, a vote domain or a block 0. The chain file carries the set as "genesis_validators"; the loader
// rebuilds it BEFORE replaying blocks, so every certificate in the file is checked against the right set. A chain without
// a set (protocol 3) keeps its V2/V3/V4 commitment byte for byte and its file has no "genesis_validators" key.
#include "taz/chain.hpp"
#include "taz/consensus_certificate.hpp"
#include "taz/consensus_validator_set.hpp"
#include "taz/consensus_vote.hpp"
#include "taz/crypto.hpp"
#include "taz/persist.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace taz;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

struct Key { PrivKey seed{}; PubKey pub{}; Address address{}; };
static Key make_key() {
    Key k;
    if (!generate_keypair(k.seed, k.pub)) std::exit(2);
    k.address = address_from_pubkey(k.pub);
    return k;
}
struct Validators { ValidatorSetManifest manifest; std::vector<Key> keys; };   // keys[i] is validator index i (sorted by address)
static Validators make_validators() {
    std::vector<Key> keys;
    for (std::size_t i = 0; i < kProtocol4ValidatorCount; ++i) keys.push_back(make_key());
    std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) { return a.address < b.address; });
    Validators v; v.keys = keys;
    for (const Key& k : keys) v.manifest.validators.push_back({k.address, k.pub, 1});
    return v;
}

static const Key owner = make_key(), other = make_key();

static Chain fresh_chain() {
    Chain c;
    if (!c.init_genesis(owner.address, 1'000'000, other.address, 1'000)) std::exit(2);
    return c;
}
static Chain fresh_v4(const Validators& v) {
    Chain c = fresh_chain();
    const ChainResult r = c.set_validator_set(v.manifest);
    if (!r.ok) { std::cerr << "set_validator_set: " << r.error << "\n"; std::exit(2); }
    return c;
}

// A precommit by validator `index` (signed with `signer`, which is normally the validator's own key).
static VoteMessage precommit(const Chain& chain, const Validators& v, std::size_t index, std::uint64_t height, std::uint32_t round,
                             const Hash32& block_hash, const Key* signer = nullptr, const Hash32* genesis = nullptr) {
    VoteMessage vote;
    vote.chain_id = std::string(CHAIN_ID);
    vote.genesis_commitment = genesis ? *genesis : chain.genesis_commitment();
    vote.height = height; vote.round = round;
    vote.step = VoteStep::Precommit; vote.is_nil = false;
    vote.block_hash = block_hash;
    vote.timestamp_seconds = 1'796'400'000 + static_cast<std::int64_t>(index);
    vote.timestamp_nanos = static_cast<std::uint32_t>(index);
    vote.validator_address = v.keys[index].address;
    vote.validator_index = static_cast<std::uint32_t>(index);
    if (!sign_vote(vote, (signer ? *signer : v.keys[index]).seed)) std::exit(2);
    return vote;
}
// A certificate for (height, round, hash) signed by the validators in `who`, in index order.
static CommitCertificate certificate(const Chain& chain, const Validators& v, const std::vector<std::size_t>& who,
                                     std::uint64_t height, std::uint32_t round, const Hash32& hash) {
    CommitCertificate c; c.height = height; c.round = round; c.block_hash = hash;
    for (std::size_t i : who) c.votes.push_back(precommit(chain, v, i, height, round, hash));
    return c;
}
static std::vector<std::uint8_t> bytes_of(const CommitCertificate& c) {
    std::vector<std::uint8_t> out; std::string why;
    if (c.votes.size() >= kCommitCertificateQuorum) {
        if (!encode_commit_certificate(c, out, &why)) { std::cerr << "encode: " << why << "\n"; std::exit(2); }
        return out;
    }
    // The encoder refuses fewer than three votes, so a 2-of-4 certificate is made the way an attacker would: encode three,
    // then cut the third vote off and say "two" in the header. The chain must still say no.
    CommitCertificate padded = c;
    for (std::uint32_t next = static_cast<std::uint32_t>(c.votes.size()); padded.votes.size() < kCommitCertificateQuorum; ++next) {
        VoteMessage filler = c.votes.front();   // only its shape matters: these bytes are cut off again below
        filler.validator_index = next;
        filler.validator_address[0] = static_cast<std::uint8_t>(filler.validator_address[0] ^ (0x40 + next));
        padded.votes.push_back(filler);
    }
    if (!encode_commit_certificate(padded, out, &why)) { std::cerr << "encode: " << why << "\n"; std::exit(2); }
    out.resize(kCommitCertificateHeaderSize + c.votes.size() * kVoteEncodedSize);
    out[5] = static_cast<std::uint8_t>(c.votes.size());
    return out;
}

static const std::vector<std::size_t> three{0, 1, 2};
static Block next_block(const Chain& chain, const Validators& v, const std::vector<std::uint8_t>& last_certificate) {
    const Block& tip = chain.blocks().back();
    Block b;
    b.protocol_version = 4; b.chain_id = std::string(CHAIN_ID);
    b.height = tip.height + 1; b.previous_hash = tip.hash();
    b.timestamp = 1000 + static_cast<std::int64_t>(b.height);
    b.state_root = chain.state().state_root();
    b.validator_set_hash = validator_set_hash(v.manifest);
    b.last_commit_certificate = last_certificate;
    return b;
}
static bool grow(Chain& chain, const Validators& v, std::uint64_t n) {
    while (chain.height() < n) {
        std::vector<std::uint8_t> cert;
        if (chain.height() >= 1) {
            const Block& tip = chain.blocks().back();
            cert = bytes_of(certificate(chain, v, three, tip.height, tip.consensus_round, tip.hash()));
        }
        const ChainResult r = chain.accept_block(next_block(chain, v, cert));
        if (!r.ok) { std::cerr << "grow: " << r.error << "\n"; return false; }
    }
    return true;
}
static std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }
static void spit(const std::string& p, const std::string& t) { std::ofstream f(p, std::ios::binary | std::ios::trunc); f << t; }
static std::string replace_once(std::string text, const std::string& from, const std::string& to) {
    const std::size_t at = text.find(from);
    if (at == std::string::npos) { std::cerr << "test bug: '" << from << "' not in file\n"; std::exit(2); }
    return text.replace(at, from.size(), to);
}

int main() {
    namespace fs = std::filesystem;
    const Validators v = make_validators();
    const Validators w = make_validators();   // another four keys
    const std::string dir = (fs::temp_directory_path() / "taz-chain-genesis-validators-tests").string();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    std::string err;

    // 1. the commitment depends on the set; without a set it is the old one
    {
        Chain plain = fresh_chain();
        Chain a = fresh_v4(v), b = fresh_v4(w);
        CHECK(a.genesis_commitment() != plain.genesis_commitment());
        CHECK(a.genesis_commitment() != b.genesis_commitment());
        CHECK(a.blocks()[0].previous_hash == a.genesis_commitment());          // block 0 carries it
        CHECK(a.blocks()[0].protocol_version == 4);
        CHECK(a.blocks()[0].validator_set_hash == validator_set_hash(v.manifest));
        CHECK(b.blocks()[0].protocol_version == 4);
        CHECK(b.blocks()[0].validator_set_hash == validator_set_hash(w.manifest));
        CHECK(plain.blocks()[0].previous_hash == plain.genesis_commitment());
        CHECK(plain.blocks()[0].protocol_version == PROTOCOL_VERSION);
        CHECK(plain.blocks()[0].validator_set_hash == Hash32{});
        CHECK(fresh_v4(v).genesis_commitment() == a.genesis_commitment());     // deterministic
        // a set can only be added to an empty chain (no block above genesis)
        Chain grown = fresh_chain();
        CHECK(grown.append_block({}, 1001).ok);
        CHECK(!grown.set_validator_set(v.manifest).ok);
    }
    // 2. protocol 3 files are unchanged: no genesis_validators key
    {
        Chain p3 = fresh_chain();
        CHECK(p3.append_block({}, 1001).ok);
        CHECK(save_chain_json(p3, dir + "/p3.json", &err));
        CHECK(slurp(dir + "/p3.json").find("genesis_validators") == std::string::npos);
        Chain back;
        CHECK(load_chain_json(dir + "/p3.json", back, &err) && !back.protocol4() && back.height() == 1);
        CHECK(back.blocks()[0].protocol_version == PROTOCOL_VERSION);
        CHECK(back.blocks()[0].validator_set_hash == Hash32{});
    }
    // 3. a protocol-4 chain saves and loads back identically (same set, commitment, tip, finality)
    {
        Chain c = fresh_v4(v);
        CHECK(grow(c, v, 4));
        CHECK(save_chain_json(c, dir + "/v4.json", &err));
        const std::string text = slurp(dir + "/v4.json");
        CHECK(text.find("genesis_validators") != std::string::npos);
        Chain back;
        CHECK(load_chain_json(dir + "/v4.json", back, &err));
        CHECK(back.protocol4() && back.validator_set() && validator_set_hash(*back.validator_set()) == validator_set_hash(v.manifest));
        CHECK(back.blocks()[0].protocol_version == 4);
        CHECK(back.blocks()[0].validator_set_hash == validator_set_hash(v.manifest));
        CHECK(back.genesis_commitment() == c.genesis_commitment());
        CHECK(back.height() == 4 && back.blocks().back().hash() == c.blocks().back().hash());
        CHECK(back.finalized_height() == c.finalized_height() && back.finalized_height() == 3);
        // the loaded chain keeps enforcing: a block without a certificate is refused, the right one accepted
        CHECK(!back.accept_block(next_block(back, v, {})).ok);
        const Block& tip = back.blocks().back();
        CHECK(back.accept_block(next_block(back, v, bytes_of(certificate(back, v, three, tip.height, tip.consensus_round, tip.hash())))).ok);
        // pinning the genesis commitment works for a protocol-4 file
        LoadOptions pin; pin.expected_genesis_commitment = c.genesis_commitment();
        Chain pinned;
        CHECK(load_chain_json(dir + "/v4.json", pinned, &err, pin));
        pin.expected_genesis_commitment = fresh_v4(w).genesis_commitment();
        Chain wrong;
        CHECK(!load_chain_json(dir + "/v4.json", wrong, &err, pin));
    }
    // 4. a file whose validator set was swapped or damaged is refused
    {
        Chain c = fresh_v4(v);
        CHECK(grow(c, v, 3));
        CHECK(save_chain_json(c, dir + "/ok.json", &err));
        const std::string text = slurp(dir + "/ok.json");
        const std::string key0 = to_hex(v.manifest.validators[0].public_key);
        const std::string other = to_hex(w.manifest.validators[0].public_key);
        auto bad = [&](const std::string& body) {
            spit(dir + "/bad.json", body);
            Chain x;
            return !load_chain_json(dir + "/bad.json", x, &err);
        };
        CHECK(bad(replace_once(text, key0, other)));                                    // one validator swapped
        {   // the key removed: the file then claims an unbound chain
            const std::size_t k = text.find("\"genesis_validators\"");
            const std::size_t line_end = text.find("],", k);
            CHECK(k != std::string::npos && line_end != std::string::npos);
            CHECK(bad(text.substr(0, k) + text.substr(line_end + 2)));
        }
        CHECK(bad(replace_once(text, "\"genesis_validators\"", "\"genesis_validatorz\"")));   // unknown key
        // a shorter / longer / duplicated / non-hex list
        const std::size_t k = text.find("\"genesis_validators\"");
        const std::size_t open = text.find('[', k), close = text.find(']', open);
        const std::string list = text.substr(open, close - open + 1);
        auto with_list = [&](const std::string& l) { return text.substr(0, open) + l + text.substr(close + 1); };
        CHECK(bad(with_list("[]")));
        CHECK(bad(with_list("[\"" + key0 + "\"]")));
        CHECK(bad(with_list("[\"" + key0 + "\",\"" + key0 + "\",\"" + key0 + "\",\"" + key0 + "\"]")));
        CHECK(bad(with_list("[\"zz\",\"zz\",\"zz\",\"zz\"]")));
        CHECK(bad(with_list("[1,2,3,4]")));
        CHECK(list.find(key0) != std::string::npos);
        // the file's own genesis_commitment field must be the V5 value: the one an unbound chain would have is refused
        CHECK(bad(replace_once(text, to_hex(c.genesis_commitment()), to_hex(fresh_chain().genesis_commitment()))));
        // three or five keys
        CHECK(bad(with_list(list.substr(0, list.rfind(',')) + "]")));
        CHECK(bad(with_list(list.substr(0, list.size() - 1) + ",\"" + other + "\"]")));
        // not in canonical (address) order: swap the first two
        {
            const std::string k1 = to_hex(v.manifest.validators[1].public_key);
            std::string swapped = replace_once(text, key0, "@@");
            swapped = replace_once(swapped, k1, key0);
            swapped = replace_once(swapped, "@@", k1);
            CHECK(bad(swapped));
        }
        // a protocol-4 block that lost its certificate is refused on load
        CHECK(bad(replace_once(text, "last_commit_certificate", "last_commit_certificatx")));
        // the untouched file still loads
        Chain ok;
        CHECK(load_chain_json(dir + "/ok.json", ok, &err));
    }
    // 5. a protocol-3 file cannot be turned into a protocol-4 chain by adding a set to it
    {
        Chain p3 = fresh_chain();
        CHECK(p3.append_block({}, 1001).ok);
        CHECK(save_chain_json(p3, dir + "/p3b.json", &err));
        std::string text = slurp(dir + "/p3b.json");
        const std::size_t at = text.find("\"params\"");
        std::string keys = "\"genesis_validators\": [";
        for (std::size_t i = 0; i < v.manifest.validators.size(); ++i)
            keys += (i ? ",\"" : "\"") + to_hex(v.manifest.validators[i].public_key) + "\"";
        keys += "],\n  ";
        spit(dir + "/p3c.json", text.substr(0, at) + keys + text.substr(at));
        Chain x;
        CHECK(!load_chain_json(dir + "/p3c.json", x, &err));
    }
    fs::remove_all(dir, ec);
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "chain genesis validators tests: all passed\n";
    return EXIT_SUCCESS;
}
