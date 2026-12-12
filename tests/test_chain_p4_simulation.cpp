// Seeded random simulation of a protocol-4 chain (Slice 6/6b), at the Chain level.
//
// Each seed drives a long, reproducible run mixing honest certified blocks (random 3-of-4 / 4-of-4 certificates, random
// rounds, random transfers) with adversarial blocks (no certificate, certificate for the wrong block / height, only two
// votes, signed by strangers, wrong validator-set hash, protocol-3 block, wrong parent). After EVERY step:
//   - a refused block leaves the chain exactly as it was (height, tip, state root, finalized height);
//   - no value is created or lost: circulating + held + burned == the genesis total;
//   - the finalized height never goes down and trails the tip by one (or equals it after finalize_tip, until the next block);
//   - a follower node that only receives the accepted blocks reaches the same tip and state root;
// and every few steps: save -> load gives the same chain, and no cut below the finalized height is possible.
// This complements test_chain_finality.cpp (hand-written scenarios) and test_safety.cpp (protocol-3 random run).
#include "taz/chain.hpp"
#include "taz/consensus_certificate.hpp"
#include "taz/consensus_validator_set.hpp"
#include "taz/consensus_vote.hpp"
#include "taz/crypto.hpp"
#include "taz/persist.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace taz;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

#ifdef TAZ_SANITIZED_BUILD
static constexpr int kSeeds = 3, kSteps = 80;
#else
static constexpr int kSeeds = 8, kSteps = 160;
#endif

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


static const std::vector<std::vector<std::size_t>> quorums = {{0, 1, 2}, {0, 1, 3}, {0, 2, 3}, {1, 2, 3}, {0, 1, 2, 3}};

static Block next_block(const Chain& chain, const Validators& v, const std::vector<std::uint8_t>& cert, std::uint32_t round) {
    const Block& tip = chain.blocks().back();
    Block b;
    b.protocol_version = 4; b.chain_id = std::string(CHAIN_ID);
    b.height = tip.height + 1; b.previous_hash = tip.hash();
    b.timestamp = 1000 + static_cast<std::int64_t>(b.height);
    b.state_root = chain.state().state_root();
    b.consensus_round = round;
    b.validator_set_hash = validator_set_hash(v.manifest);
    b.last_commit_certificate = cert;
    return b;
}
static Transaction transfer(const Key& from, const Address& to, Amount amount, std::uint64_t nonce) {
    Transaction tx; tx.from = from.address; tx.to = to; tx.amount = amount; tx.nonce = nonce; tx.pubkey = from.pub;
    if (!sign(from.seed, tx.signable_bytes(), tx.signature)) std::exit(2);
    return tx;
}
struct Snapshot {
    std::uint64_t height, finalized; Hash32 tip, root;
    explicit Snapshot(const Chain& c) : height(c.height()), finalized(c.finalized_height()), tip(c.blocks().back().hash()), root(c.state().state_root()) {}
    bool operator==(const Snapshot& o) const { return height == o.height && finalized == o.finalized && tip == o.tip && root == o.root; }
};

int main() {
    namespace fs = std::filesystem;
    const std::string dir = (fs::temp_directory_path() / "taz-chain-p4-simulation-tests").string();
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    const Validators v = make_validators();
    const Validators strangers = make_validators();
    constexpr Amount kBig = 10'000'000;
    int good = 0, good_with_txs = 0, refused_txs = 0, round_trips = 0, tip_finalized = 0;
    int per_mutation[8] = {0, 0, 0, 0, 0, 0, 0, 0};

    for (int seed = 1; seed <= kSeeds; ++seed) {
        std::uint64_t state = 0x9e3779b97f4a7c15ULL * static_cast<std::uint64_t>(seed);
        auto rnd = [&state](std::uint64_t n) { state += 0x9e3779b97f4a7c15ULL; std::uint64_t z = state;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL; z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL; return (z ^ (z >> 31)) % n; };
        const Key acct[3] = {make_key(), make_key(), make_key()};
        Chain prod, foll;
        for (Chain* c : {&prod, &foll}) {
            CHECK(c->init_genesis(acct[0].address, kBig, acct[1].address, kBig / 2));
            CHECK(c->set_validator_set(v.manifest).ok);
        }
        const Amount total = kBig + kBig / 2;
        std::uint64_t last_finalized = 0;
        bool tip_final = false;   // finalize_tip was given for the current tip (until the next block arrives)

        for (int step = 0; step < kSteps; ++step) {
            const Snapshot before(prod);
            const Block& tip = prod.blocks().back();
            const std::uint64_t h = tip.height;
            const std::uint32_t round = static_cast<std::uint32_t>(rnd(4));
            const auto& quorum = quorums[rnd(quorums.size())];
            auto good_cert = [&](const std::vector<std::size_t>& who) {
                return h >= 1 ? bytes_of(certificate(prod, v, who, tip.height, tip.consensus_round, tip.hash())) : std::vector<std::uint8_t>{};
            };
            const bool adversarial = h >= 1 && rnd(10) >= 6;
            if (!adversarial) {
                // honest block: random transfers (some may be impossible, which must refuse the whole block cleanly)
                std::vector<Transaction> txs;
                std::uint64_t next_nonce[3] = {prod.state().nonce(acct[0].address), prod.state().nonce(acct[1].address), prod.state().nonce(acct[2].address)};
                const int n = static_cast<int>(rnd(4));
                for (int i = 0; i < n; ++i) {
                    const std::size_t f = rnd(3), t = (f + 1 + rnd(2)) % 3;
                    txs.push_back(transfer(acct[f], acct[t].address, static_cast<Amount>(1 + rnd(200'000)), next_nonce[f]++));
                }
                const ChainResult r = prod.append_block_certified(txs, 1000 + static_cast<std::int64_t>(h + 1), round, good_cert(quorum));
                if (r.ok) {
                    ++good; if (!txs.empty()) ++good_with_txs;
                    CHECK(prod.height() == before.height + 1);
                    CHECK(foll.accept_block(prod.blocks().back()).ok);   // the follower only ever sees the accepted block
                } else {
                    ++refused_txs;
                    CHECK(Snapshot(prod) == before);                      // no half-applied block
                    // an empty block must always be acceptable here: honest production never gets stuck
                    CHECK(prod.append_block_certified({}, 1000 + static_cast<std::int64_t>(h + 1), round, good_cert(quorum)).ok);
                    ++good; CHECK(foll.accept_block(prod.blocks().back()).ok);
                }
            } else {
                const std::size_t m = rnd(8);
                ++per_mutation[m];
                Block b = next_block(prod, v, good_cert(quorum), round);
                switch (m) {
                    case 0: b.last_commit_certificate.clear(); break;                                                  // no certificate
                    case 1: { Hash32 other = tip.hash(); other[0] ^= 0x01;
                              b.last_commit_certificate = bytes_of(certificate(prod, v, quorum, tip.height, tip.consensus_round, other)); break; }   // wrong block
                    case 2: b.last_commit_certificate = bytes_of(certificate(prod, v, quorum, tip.height + 1, tip.consensus_round, tip.hash())); break; // wrong height
                    case 3: b.last_commit_certificate = bytes_of(certificate(prod, v, {0, 1}, tip.height, tip.consensus_round, tip.hash())); break;     // two votes only
                    case 4: b.last_commit_certificate = bytes_of(certificate(prod, strangers, quorum, tip.height, tip.consensus_round, tip.hash())); break; // strangers
                    case 5: b.validator_set_hash = validator_set_hash(strangers.manifest); break;                      // wrong set
                    case 6: b.protocol_version = 3; break;                                                              // protocol-3 block
                    case 7: b.previous_hash[3] ^= 0x10; break;                                                          // wrong parent
                }
                const ChainResult r = prod.accept_block(b);
                CHECK(!r.ok);
                CHECK(Snapshot(prod) == before);                          // refused means untouched
            }
            if (Snapshot(prod).height != before.height) tip_final = false;   // a new block: the tip's own certificate is gone
            // sometimes a certificate for the TIP itself arrives (the finality of the tip, not of its parent)
            if (prod.height() >= 1 && rnd(4) == 0) {
                const Block& t = prod.blocks().back();
                Hash32 other = t.hash(); other[1] ^= 0x04;
                const Snapshot pre(prod);
                CHECK(!prod.finalize_tip(certificate(prod, v, quorum, t.height, t.consensus_round, other)).ok);   // wrong block
                CHECK(!prod.finalize_tip(certificate(prod, v, quorum, t.height + 1, t.consensus_round, t.hash())).ok);   // wrong height
                CHECK(Snapshot(prod) == pre);
                const CommitCertificate right = certificate(prod, v, quorum, t.height, t.consensus_round, t.hash());
                CHECK(prod.finalize_tip(right).ok && foll.finalize_tip(right).ok);
                tip_final = true; ++tip_finalized;
            }
            // invariants after every step
            CHECK(prod.state().circulating() + prod.state().held_total() + prod.state().burned_total() == total);
            CHECK(prod.finalized_height() >= last_finalized);
            CHECK(prod.finalized_height() == (tip_final ? prod.height() : (prod.height() >= 2 ? prod.height() - 1 : 0)));
            last_finalized = prod.finalized_height();
            CHECK(Snapshot(foll) == Snapshot(prod));                      // same tip and state root on a node that only got blocks

            if (step % 20 == 19) {
                // save -> load gives the same chain
                const std::string file = dir + "/chain.json"; std::string err;
                fs::remove(file, ec);
                CHECK(save_chain_json(prod, file, &err));
                Chain back;
                CHECK(load_chain_json(file, back, &err));
                CHECK(back.protocol4() && back.height() == prod.height() && back.blocks().back().hash() == prod.blocks().back().hash() &&
                      back.state().state_root() == prod.state().state_root());
                // KNOWN GAP (OPEN-DECISIONS.md, "finality of the tip across a restart"): a tip made final by finalize_tip() is
                // final only in memory; the chain file does not carry the tip's own certificate, so a reloaded chain is final
                // up to the tip's PARENT again. Never stronger than before, but one block weaker. This pins today's behaviour.
                CHECK(back.finalized_height() == (back.height() >= 2 ? back.height() - 1 : 0));
                CHECK(back.finalized_height() <= prod.finalized_height());
                ++round_trips;
                // nothing can cut below the finalized height; the finalized height itself is a legal cut
                if (prod.finalized_height() >= 1) {
                    Chain copy = prod; const Snapshot s0(copy);
                    CHECK(!copy.truncate_to(prod.finalized_height() - 1).ok);
                    CHECK(Snapshot(copy) == s0);
                    CHECK(copy.truncate_to(prod.finalized_height()).ok);
                    CHECK(copy.height() == prod.finalized_height() && copy.blocks().back().hash() == prod.blocks()[prod.finalized_height()].hash());
                }
            }
        }
    }
    // the runs must really have explored the space
    CHECK(good > kSeeds * kSteps / 3);
    CHECK(good_with_txs > kSeeds * 8);
    CHECK(round_trips >= kSeeds * (kSteps / 20));
    CHECK(tip_finalized > kSeeds * 10);
    for (int m = 0; m < 8; ++m) CHECK(per_mutation[m] >= kSeeds);
    std::cout << "p4 simulation: " << good << " accepted blocks (" << good_with_txs << " with transfers, " << refused_txs
              << " honest attempts refused whole), adversarial blocks per kind:";
    for (int m = 0; m < 8; ++m) std::cout << " " << per_mutation[m];
    std::cout << ", " << round_trips << " save/load round trips\n";
    fs::remove_all(dir, ec);
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "chain p4 simulation tests: all passed\n";
    return EXIT_SUCCESS;
}
