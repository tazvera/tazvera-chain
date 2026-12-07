// Slice 6: finality enforced on every way a block gets into a chain.
//
// A protocol-4 chain (one that has a validator set) accepts a block only if it is protocol 4, carries the validator-set
// hash, and, from height 2, carries a valid 3-of-4 commit certificate for its PARENT. The gate is Chain::accept_block:
// peer sync, replay/rebuild, fork switching and local production all go through it. A chain without a validator set is
// a protocol-3 chain and behaves exactly as before.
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
static const std::vector<std::size_t> three{0, 1, 2}, four{0, 1, 2, 3}, two{0, 1};

// The next protocol-4 block of `chain`, carrying `last_certificate` (no transactions: the state root stays).
static Block next_block(const Chain& chain, const Validators& v, const std::vector<std::uint8_t>& last_certificate, std::uint32_t round = 0) {
    const Block& tip = chain.blocks().back();
    Block b;
    b.protocol_version = 4; b.chain_id = std::string(CHAIN_ID);
    b.height = tip.height + 1; b.previous_hash = tip.hash();
    b.timestamp = 1000 + static_cast<std::int64_t>(b.height);
    b.state_root = chain.state().state_root();
    b.consensus_round = round;
    b.validator_set_hash = validator_set_hash(v.manifest);
    b.last_commit_certificate = last_certificate;
    return b;
}
// Certificate for the current tip, the way the next block must carry it.
static std::vector<std::uint8_t> cert_for_tip(const Chain& chain, const Validators& v, const std::vector<std::size_t>& who = {0, 1, 2}) {
    const Block& tip = chain.blocks().back();
    return bytes_of(certificate(chain, v, who, tip.height, tip.consensus_round, tip.hash()));
}
// Builds heights 1..n, each with its parent's certificate. Returns false (and says why) if a block is refused.
static bool grow(Chain& chain, const Validators& v, std::uint64_t n) {
    while (chain.height() < n) {
        const std::vector<std::uint8_t> cert = chain.height() >= 1 ? cert_for_tip(chain, v) : std::vector<std::uint8_t>{};
        const ChainResult r = chain.accept_block(next_block(chain, v, cert));
        if (!r.ok) { std::cerr << "grow: " << r.error << "\n"; return false; }
    }
    return true;
}
// accept_block must leave the chain exactly as it was when it says no
static bool refused(Chain& chain, const Block& b) {
    const std::uint64_t h = chain.height(); const Hash32 tip = chain.blocks().back().hash(); const std::uint64_t fin = chain.finalized_height();
    const ChainResult r = chain.accept_block(b);
    return !r.ok && chain.height() == h && chain.blocks().back().hash() == tip && chain.finalized_height() == fin;
}

int main() {
    const Validators v = make_validators();
    const Validators strangers = make_validators();   // four other keys: validators of nothing

    // 1. protocol 3 is unchanged: no validator set, no finality, v4 blocks refused, producing and truncating as before
    {
        Chain c = fresh_chain();
        CHECK(!c.protocol4() && c.validator_set() == nullptr && c.finalized_height() == 0);
        CHECK(c.append_block({}, 1001).ok && c.append_block({}, 1002).ok && c.append_block({}, 1003).ok);
        CHECK(c.height() == 3 && c.finalized_height() == 0);
        Chain probe = fresh_chain();
        CHECK(refused(probe, next_block(probe, v, {})));                       // a protocol-4 block on a protocol-3 chain
        CHECK(c.truncate_to(1).ok && c.height() == 1);                         // rolling back is allowed: nothing is final
        CHECK(!c.finalize_tip(certificate(c, v, three, 1, 0, c.blocks().back().hash())).ok);   // and there is nothing to finalize
        CHECK(!c.append_block_certified({}, 1100, 0, {}).ok);
    }
    // 2. set_validator_set: valid manifest, once, only at genesis
    {
        Chain c = fresh_chain();
        ValidatorSetManifest three_only = v.manifest; three_only.validators.pop_back();
        CHECK(!c.set_validator_set(three_only).ok && !c.protocol4());
        ValidatorSetManifest unequal = v.manifest; unequal.validators[0].voting_power = 2;
        CHECK(!c.set_validator_set(unequal).ok && !c.protocol4());
        CHECK(c.set_validator_set(v.manifest).ok && c.protocol4());
        CHECK(!c.set_validator_set(strangers.manifest).ok);                    // not replaced
        CHECK(c.validator_set() != nullptr && validator_set_hash(*c.validator_set()) == validator_set_hash(v.manifest));
        Chain late = fresh_chain();
        CHECK(late.append_block({}, 1001).ok);
        CHECK(!late.set_validator_set(v.manifest).ok && !late.protocol4());    // after a block it is too late
    }
    // 3. the rules of a protocol-4 chain, block by block
    {
        Chain c = fresh_v4(v);
        CHECK(c.finalized_height() == 0);
        CHECK(c.accept_block(next_block(c, v, {})).ok);                         // height 1 is rooted in genesis: no certificate
        CHECK(c.height() == 1 && c.finalized_height() == 0);

        // height 2 -------------------------------------------------------------------------------------------------
        CHECK(refused(c, next_block(c, v, {})));                                // no certificate at all
        const Hash32 parent = c.blocks().back().hash();
        CHECK(refused(c, next_block(c, v, bytes_of(certificate(c, v, three, 5, 0, parent)))));      // wrong height
        CHECK(refused(c, next_block(c, v, bytes_of(certificate(c, v, three, 2, 0, parent)))));      // height of the new block, not of its parent
        Hash32 other_hash = parent; other_hash[0] ^= 1;
        CHECK(refused(c, next_block(c, v, bytes_of(certificate(c, v, three, 1, 0, other_hash)))));  // another block's certificate
        CHECK(refused(c, next_block(c, v, bytes_of(certificate(c, v, two, 1, 0, parent)))));        // 2 of 4
        {   // a vote by someone who is not a validator, in validator slot 0
            CommitCertificate cert = certificate(c, v, {1, 2}, 1, 0, parent);
            cert.votes.insert(cert.votes.begin(), precommit(c, v, 0, 1, 0, parent, &strangers.keys[0]));
            CHECK(refused(c, next_block(c, v, bytes_of(cert))));
        }
        {   // three validators' votes, but one signed by a stranger's key under a validator's address
            CommitCertificate cert = certificate(c, v, three, 1, 0, parent);
            cert.votes[2] = precommit(c, v, 2, 1, 0, parent, &strangers.keys[2]);
            CHECK(refused(c, next_block(c, v, bytes_of(cert))));
        }
        {   // the same three validators, but of another genesis (replay across chains)
            Hash32 g = c.genesis_commitment(); g[3] ^= 0x55;
            CommitCertificate cert; cert.height = 1; cert.round = 0; cert.block_hash = parent;
            for (std::size_t i : three) cert.votes.push_back(precommit(c, v, i, 1, 0, parent, nullptr, &g));
            CHECK(refused(c, next_block(c, v, bytes_of(cert))));
        }
        {   // a certificate with a flipped bit in a signature, and with trailing bytes
            std::vector<std::uint8_t> good = cert_for_tip(c, v);
            std::vector<std::uint8_t> bad = good; bad[bad.size() - 1] ^= 1;
            CHECK(refused(c, next_block(c, v, bad)));
            std::vector<std::uint8_t> trailing = good; trailing.push_back(0);
            CHECK(refused(c, next_block(c, v, trailing)));
        }
        {   // block-level mistakes
            const std::vector<std::uint8_t> good = cert_for_tip(c, v);
            Block v3 = next_block(c, v, good); v3.protocol_version = 3;
            CHECK(refused(c, v3));                                                // protocol 3 on a protocol-4 chain
            Block wrong_set = next_block(c, v, good); wrong_set.validator_set_hash[0] ^= 1;
            CHECK(refused(c, wrong_set));
            Block wrong_chain = next_block(c, v, good); wrong_chain.chain_id = "someone-else";
            CHECK(refused(c, wrong_chain));
        }
        CHECK(c.height() == 1);
        // the right one -----------------------------------------------------------------------------------------------
        CHECK(c.accept_block(next_block(c, v, cert_for_tip(c, v))).ok);
        CHECK(c.height() == 2 && c.finalized_height() == 1);                      // block 1 is final: its certificate is in block 2
        CHECK(c.accept_block(next_block(c, v, cert_for_tip(c, v, four))).ok);     // all four may sign
        CHECK(c.height() == 3 && c.finalized_height() == 2);
        CHECK(c.accept_block(next_block(c, v, cert_for_tip(c, v, {0, 2, 3}), 1)).ok);   // any three; a later round is fine
        CHECK(c.height() == 4 && c.finalized_height() == 3);
    }
    // 4. the tip's own certificate: finalize_tip
    {
        Chain c = fresh_v4(v);
        CHECK(grow(c, v, 3) && c.finalized_height() == 2);
        const Block tip = c.blocks().back();
        Hash32 other_hash = tip.hash(); other_hash[1] ^= 1;
        auto unchanged = [&] { return c.finalized_height() == 2; };
        CHECK(!c.finalize_tip(certificate(c, v, three, tip.height + 1, 0, tip.hash())).ok && unchanged());   // wrong height
        CHECK(!c.finalize_tip(certificate(c, v, three, tip.height - 1, 0, tip.hash())).ok && unchanged());   // the parent's height
        CHECK(!c.finalize_tip(certificate(c, v, three, tip.height, 0, other_hash)).ok && unchanged());       // another block (a conflicting one at this height)
        CHECK(!c.finalize_tip(certificate(c, v, two, tip.height, 0, tip.hash())).ok && unchanged());         // 2 of 4
        {
            CommitCertificate cert = certificate(c, v, three, tip.height, 0, tip.hash());
            cert.votes[0] = precommit(c, v, 0, tip.height, 0, tip.hash(), &strangers.keys[0]);
            CHECK(!c.finalize_tip(cert).ok && unchanged());                                                  // an unknown validator's vote
        }
        CHECK(c.finalize_tip(certificate(c, v, three, tip.height, 0, tip.hash())).ok);
        CHECK(c.finalized_height() == 3 && c.height() == 3);
        // a new block ends the tip's separate certificate: the new tip is not final until its own comes
        CHECK(c.accept_block(next_block(c, v, cert_for_tip(c, v))).ok);
        CHECK(c.height() == 4 && c.finalized_height() == 3);
    }
    // 5. a final block cannot be rolled back; a block that is not final can (fork switching goes through truncate_to)
    {
        Chain c = fresh_v4(v);
        CHECK(grow(c, v, 4) && c.finalized_height() == 3);
        CHECK(!c.truncate_to(2).ok && c.height() == 4);                          // block 3 is final
        CHECK(!c.truncate_to(0).ok && c.height() == 4);
        const Hash32 tip4 = c.blocks().back().hash();
        CHECK(c.truncate_to(3).ok && c.height() == 3 && c.finalized_height() == 2);   // only the tip, which is not final, is dropped
        CHECK(c.truncate_to(3).ok);                                              // cutting nothing is fine
        CHECK(c.finalize_tip(certificate(c, v, three, 3, 0, c.blocks().back().hash())).ok);
        CHECK(!c.truncate_to(2).ok && c.height() == 3);                          // now the tip is final too
        // a competing block at a final height cannot be taken: the chain only grows from its tip
        Chain d = fresh_v4(v);
        CHECK(grow(d, v, 3));
        Block rival = next_block(d, v, cert_for_tip(d, v));
        CHECK(d.accept_block(rival).ok);
        Block sibling = rival; sibling.timestamp += 1;                           // same height, different hash
        CHECK(refused(d, sibling) && d.finalized_height() == 3);
        (void)tip4;
    }
    // 6. replay: a chain rebuilt from its blocks goes through the same checks, so restart cannot skip them
    {
        Chain c = fresh_v4(v);
        CHECK(grow(c, v, 4));
        const std::vector<Block> blocks = c.blocks();
        Chain again = fresh_v4(v);
        bool ok = true;
        for (std::size_t h = 1; h < blocks.size(); ++h) ok = ok && again.accept_block(blocks[h]).ok;
        CHECK(ok && again.height() == 4 && again.finalized_height() == 3 && again.blocks().back().hash() == c.blocks().back().hash());
        // one block with its certificate removed, one with a certificate bit flipped, one with a stranger's set
        for (std::size_t broken : {2u, 3u, 4u}) {
            Chain r = fresh_v4(v);
            std::vector<Block> mutated = blocks;
            mutated[broken].last_commit_certificate.clear();
            bool accepted_all = true;
            for (std::size_t h = 1; h < mutated.size(); ++h) { if (!r.accept_block(mutated[h]).ok) { accepted_all = false; break; } }
            CHECK(!accepted_all && r.height() == broken - 1);                    // stops right before the broken block
        }
        {
            Chain r = fresh_v4(v);
            std::vector<Block> mutated = blocks;
            mutated[3].last_commit_certificate.back() ^= 1;
            CHECK(r.accept_block(mutated[1]).ok && r.accept_block(mutated[2]).ok && !r.accept_block(mutated[3]).ok && r.height() == 2);
        }
        {   // the same blocks under another validator set (an attacker's own four keys) do not verify
            Chain r = fresh_v4(strangers);
            CHECK(!r.accept_block(blocks[1]).ok && r.height() == 0);             // even height 1: its validator-set hash is not this set's
        }
        {   // a protocol-3 chain given protocol-4 blocks refuses the first one: nothing is "silently treated as final"
            Chain r = fresh_chain();
            CHECK(!r.accept_block(blocks[1]).ok && r.height() == 0 && r.finalized_height() == 0);
        }
        // truncate_to rebuilds by replay: a cut inside the non-final part gives the same chain as the original prefix
        Chain t = fresh_v4(v);
        CHECK(grow(t, v, 4) && t.truncate_to(3).ok && t.blocks().back().hash() == blocks[3].hash());
    }
    // 7. local production on a protocol-4 chain: same rules as a block from a peer
    {
        Chain c = fresh_v4(v);
        CHECK(!c.append_block({}, 1001).ok && c.height() == 0);                  // the protocol-3 way would make a block no peer accepts
        PrivKey sk{}; PubKey pk{};
        CHECK(generate_keypair(sk, pk));
        CHECK(!c.append_block_signed({}, 1001, sk, pk).ok && c.height() == 0);
        CHECK(c.append_block_certified({}, 1001, 0, {}).ok && c.height() == 1);  // height 1: no certificate
        CHECK(!c.append_block_certified({}, 1002, 0, {}).ok && c.height() == 1);                         // height 2 without one
        CHECK(!c.append_block_certified({}, 1002, 0, bytes_of(certificate(c, v, two, 1, 0, c.blocks().back().hash()))).ok && c.height() == 1);
        CHECK(c.append_block_certified({}, 1002, 0, cert_for_tip(c, v)).ok && c.height() == 2 && c.finalized_height() == 1);
        CHECK(c.append_block_certified({}, 1003, 2, cert_for_tip(c, v, four)).ok && c.blocks().back().consensus_round == 2);
        // and it is a protocol-4 block with the set's hash
        CHECK(c.blocks().back().protocol_version == 4 && c.blocks().back().validator_set_hash == validator_set_hash(v.manifest));
    }
    // 8. protocol-4 persistence keeps the validator set and genesis commitment bound across restart.
    //    The protocol-3 save path remains covered here unchanged.
    {
        namespace fs = std::filesystem;
        const std::string dir = (fs::temp_directory_path() / "taz-chain-finality-tests").string();
        std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
        Chain c = fresh_v4(v);
        CHECK(grow(c, v, 2));
        const Hash32 expected_genesis = c.genesis_commitment();
        const Hash32 expected_validators = validator_set_hash(v.manifest);
        std::string err;
        CHECK(save_chain_json(c, dir + "/v4.json", &err) && fs::exists(dir + "/v4.json"));
        Chain restored;
        CHECK(load_chain_json(dir + "/v4.json", restored, &err));
        CHECK(restored.protocol4() && restored.validator_set() != nullptr);
        CHECK(restored.validator_set() && validator_set_hash(*restored.validator_set()) == expected_validators);
        CHECK(restored.genesis_commitment() == expected_genesis);
        CHECK(restored.height() == c.height() && restored.blocks().back().hash() == c.blocks().back().hash());
        Chain p3 = fresh_chain();
        CHECK(p3.append_block({}, 1001).ok);
        CHECK(save_chain_json(p3, dir + "/v3.json", &err) && fs::exists(dir + "/v3.json"));
        fs::remove_all(dir, ec);
    }
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "chain finality tests: all passed\n";
    return EXIT_SUCCESS;
}
