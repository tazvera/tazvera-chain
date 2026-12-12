#include "taz/consensus_gossip.hpp"

#include "taz/crypto.hpp"

#include <algorithm>
#include <utility>
#include <limits>
#include <vector>

namespace taz {
namespace {

bool fail(std::string* why, const char* message) {
    if (why) *why = message;
    return false;
}

std::vector<PubKey> validator_keys(const ValidatorSetManifest& set) {
    std::vector<PubKey> keys;
    keys.reserve(set.validators.size());
    for (const auto& entry : set.validators) keys.push_back(entry.public_key);
    return keys;
}

} // namespace

ConsensusGossipCache::ConsensusGossipCache(std::string chain_id,
                                           Hash32 genesis_commitment,
                                           ValidatorSetManifest validator_set)
    : chain_id_(std::move(chain_id)),
      genesis_commitment_(genesis_commitment),
      validator_set_(std::move(validator_set)) {
    valid_ = !chain_id_.empty() && chain_id_.size() <= kMaxVoteChainIdBytes &&
             validate_validator_set(validator_set_);
}

bool ConsensusGossipCache::authenticated_validator_index(const PubKey& peer,
                                                         std::uint32_t& index) const {
    if (!valid_) return false;
    for (std::size_t i = 0; i < validator_set_.validators.size(); ++i) {
        if (validator_set_.validators[i].public_key == peer) {
            index = static_cast<std::uint32_t>(i);
            return true;
        }
    }
    return false;
}

bool ConsensusGossipCache::add_peer(SeenEntry& entry, const PubKey& peer) {
    if (entry.peers.contains(peer)) return true;
    if (entry.peers.size() >= kMaxGossipPeersPerMessage) return false;
    entry.peers.insert(peer);
    return true;
}

bool ConsensusGossipCache::vote_key_and_digest(const VoteMessage& vote,
                                               VoteKey& key,
                                               Hash32& digest,
                                               std::string* why) const {
    std::vector<std::uint8_t> encoded;
    if (!encode_vote(vote, encoded, why)) return false;
    if (encoded.size() != kMaxConsensusVoteMessageBytes)
        return fail(why, "vote message is not exactly 234 bytes");
    key = VoteKey{vote.height, vote.round, static_cast<std::uint8_t>(vote.step), vote.validator_index};
    digest = sha256(encoded);
    return true;
}

bool ConsensusGossipCache::certificate_key_and_digest(const CommitCertificate& certificate,
                                                       CertificateKey& key,
                                                       Hash32& digest,
                                                       std::string* why) const {
    std::vector<std::uint8_t> encoded;
    if (!encode_commit_certificate(certificate, encoded, why)) return false;
    if (encoded.size() < kMinConsensusCertificateMessageBytes ||
        encoded.size() > kMaxConsensusCertificateMessageBytes)
        return fail(why, "certificate message size is outside 752..986 bytes");
    key = CertificateKey{certificate.height, certificate.round, certificate.block_hash};
    digest = sha256(encoded);
    return true;
}

bool ConsensusGossipCache::accept_vote(const VoteMessage& vote,
                                       const PubKey& authenticated_peer,
                                       GossipDisposition& disposition,
                                       std::string* why) {
    disposition = GossipDisposition::Rejected;
    if (!valid_)
        return fail(why, "consensus gossip cache is invalid");

    // Slice 7b: the SENDER must be a validator proven by the handshake key the caller passes in, but the vote's SIGNER
    // need not be the sender: a vote carries its own signature, checked below against the set, so a validator may relay
    // another validator's vote (needed for any network that is not a full mesh).
    std::uint32_t peer_index = 0;
    if (!authenticated_validator_index(authenticated_peer, peer_index))
        return fail(why, "authenticated peer is not in the protocol-4 validator set");
    (void)peer_index;

    const auto keys = validator_keys(validator_set_);
    if (!validate_vote(vote, chain_id_, genesis_commitment_, keys, why)) return false;

    VoteKey key{};
    Hash32 digest{};
    if (!vote_key_and_digest(vote, key, digest, why)) return false;

    std::lock_guard guard(mutex_);
    if (vote.height < minimum_height_ ||
        (vote.height == minimum_height_ && (minimum_height_committed_ || vote.round < minimum_round_)))
        return fail(why, "vote is stale or its height is already committed");
    auto found = votes_.find(key);
    if (found != votes_.end()) {
        if (found->second.digest != digest)
            return fail(why, "conflicting vote for the same height, round, step, and validator");
        if (!add_peer(found->second, authenticated_peer))
            return fail(why, "vote relay peer-reference limit reached");
        disposition = GossipDisposition::Duplicate;
        return true;
    }
    if (votes_.size() >= kMaxRememberedConsensusVotes)
        return fail(why, "vote deduplication cache is full; advance after durable finality");
    SeenEntry entry;
    entry.digest = digest;
    if (!add_peer(entry, authenticated_peer)) return fail(why, "vote relay peer-reference limit reached");
    votes_.emplace(key, std::move(entry));
    disposition = GossipDisposition::New;
    return true;
}

bool ConsensusGossipCache::accept_certificate(const CommitCertificate& certificate,
                                              const PubKey& authenticated_peer,
                                              GossipDisposition& disposition,
                                              std::string* why) {
    disposition = GossipDisposition::Rejected;
    if (!valid_)
        return fail(why, "consensus gossip cache is invalid");

    std::uint32_t peer_index = 0;
    if (!authenticated_validator_index(authenticated_peer, peer_index))
        return fail(why, "authenticated peer is not in the protocol-4 validator set");
    (void)peer_index;
    if (!validate_commit_certificate(certificate, chain_id_, genesis_commitment_, validator_set_, why))
        return false;

    CertificateKey key{};
    Hash32 digest{};
    if (!certificate_key_and_digest(certificate, key, digest, why)) return false;

    std::lock_guard guard(mutex_);
    if (certificate.height < minimum_height_)
        return fail(why, "stale certificate is below the durable committed-height floor");
    auto certified = certified_blocks_.find(certificate.height);
    if (certified != certified_blocks_.end() && certified->second != certificate.block_hash)
        return fail(why, "conflicting valid certificates for the same height: safety violation");

    auto found = certificates_.find(key);
    if (found != certificates_.end()) {
        if (!add_peer(found->second, authenticated_peer))
            return fail(why, "certificate relay peer-reference limit reached");
        disposition = GossipDisposition::Duplicate;
        return true;
    }
    if (certificates_.size() >= kMaxRememberedCommitCertificates)
        return fail(why, "certificate deduplication cache is full; advance after durable finality");
    SeenEntry entry;
    entry.digest = digest;
    if (!add_peer(entry, authenticated_peer)) return fail(why, "certificate relay peer-reference limit reached");
    certificates_.emplace(key, std::move(entry));
    certified_blocks_.emplace(certificate.height, certificate.block_hash);
    disposition = GossipDisposition::New;
    return true;
}

bool ConsensusGossipCache::should_forward_vote(const VoteMessage& vote, const PubKey& target_peer) {
    std::uint32_t target_index = 0;
    if (!authenticated_validator_index(target_peer, target_index)) return false;
    (void)target_index;
    VoteKey key{};
    Hash32 digest{};
    if (!vote_key_and_digest(vote, key, digest, nullptr)) return false;
    std::lock_guard guard(mutex_);
    const auto found = votes_.find(key);
    if (found == votes_.end() || found->second.digest != digest) return false;
    if (found->second.peers.contains(target_peer)) return false;
    return add_peer(found->second, target_peer);
}

bool ConsensusGossipCache::should_forward_certificate(const CommitCertificate& certificate,
                                                      const PubKey& target_peer) {
    std::uint32_t target_index = 0;
    if (!authenticated_validator_index(target_peer, target_index)) return false;
    (void)target_index;
    CertificateKey key{};
    Hash32 digest{};
    if (!certificate_key_and_digest(certificate, key, digest, nullptr)) return false;
    std::lock_guard guard(mutex_);
    const auto found = certificates_.find(key);
    if (found == certificates_.end()) return false;
    if (found->second.peers.contains(target_peer)) return false;
    return add_peer(found->second, target_peer);
}

bool ConsensusGossipCache::restore_safety_record(const ConsensusSafetyRecord& record,
                                                     std::string* why) {
    if (!valid_ || record.chain_id != chain_id_ || record.genesis_commitment != genesis_commitment_ ||
        record.height == 0 ||
        record.height > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        record.round > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) ||
        record.sequence == 0)
        return fail(why, "durable safety record does not match this gossip cache or has an invalid position");

    const bool committed_hash_zero =
        std::all_of(record.committed_block.begin(), record.committed_block.end(),
                    [](std::uint8_t byte) { return byte == 0; });
    if ((record.height_committed &&
         (record.commit_round > record.round || committed_hash_zero)) ||
        (!record.height_committed && (record.commit_round != 0 || !committed_hash_zero)))
        return fail(why, "durable committed-block marker is inconsistent");

    std::lock_guard guard(mutex_);
    if (record.height < minimum_height_ ||
        (record.height == minimum_height_ && record.round < minimum_round_))
        return fail(why, "durable safety record would move the gossip cache backward");

    auto committed = certified_blocks_.find(record.height);
    if (record.height_committed && committed != certified_blocks_.end() &&
        committed->second != record.committed_block)
        return fail(why, "durable safety record conflicts with a previously observed certificate");
    if (!record.height_committed && committed != certified_blocks_.end())
        return fail(why, "durable safety record lost an already observed commit marker");

    minimum_height_ = record.height;
    minimum_round_ = record.round;
    minimum_height_committed_ = record.height_committed;

    for (auto it = votes_.begin(); it != votes_.end();) {
        const auto height = std::get<0>(it->first);
        const auto round = std::get<1>(it->first);
        if (height < minimum_height_ ||
            (height == minimum_height_ && (minimum_height_committed_ || round < minimum_round_)))
            it = votes_.erase(it);
        else ++it;
    }
    for (auto it = certificates_.begin(); it != certificates_.end();) {
        if (std::get<0>(it->first) < minimum_height_) it = certificates_.erase(it);
        else ++it;
    }
    for (auto it = certified_blocks_.begin(); it != certified_blocks_.end();) {
        if (it->first < minimum_height_) it = certified_blocks_.erase(it);
        else ++it;
    }
    if (record.height_committed)
        certified_blocks_[record.height] = record.committed_block;
    return true;
}

bool send_consensus_vote(Transport& transport, const VoteMessage& vote,
                         std::string* why, Deadline deadline) {
    std::vector<std::uint8_t> encoded;
    if (!encode_vote(vote, encoded, why)) return false;
    if (encoded.size() != kMaxConsensusVoteMessageBytes)
        return fail(why, "one vote per message: encoded vote must be exactly 234 bytes");
    const std::string payload(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    return send_message(transport, kMsgConsensusVote, payload, why, deadline);
}

bool send_consensus_certificate(Transport& transport, const CommitCertificate& certificate,
                                std::string* why, Deadline deadline) {
    std::vector<std::uint8_t> encoded;
    if (!encode_commit_certificate(certificate, encoded, why)) return false;
    if (encoded.size() < kMinConsensusCertificateMessageBytes ||
        encoded.size() > kMaxConsensusCertificateMessageBytes)
        return fail(why, "one certificate per message: encoded size must be 752..986 bytes");
    const std::string payload(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    return send_message(transport, kMsgConsensusCertificate, payload, why, deadline);
}

bool receive_consensus_gossip(Transport& transport,
                              const PubKey& authenticated_peer,
                              ConsensusGossipCache& cache,
                              ConsensusGossipMessage& out,
                              GossipDisposition& disposition,
                              std::string* why,
                              Deadline deadline) {
    if (why) why->clear();
    disposition = GossipDisposition::Rejected;
    // This reader is used only on a dedicated protocol-4 gossip stream. Unknown future types and
    // unrelated legacy types are discarded at the message boundary; legacy recv_message() is untouched.
    std::size_t ignored_messages = 0;
    for (;;) {
        std::uint8_t type = 0;
        std::string payload;
        if (!recv_message(transport, type, payload, why, deadline)) return false;

        if (type == kMsgConsensusVote) {
            if (payload.size() != kMaxConsensusVoteMessageBytes)
                return fail(why, "vote message must be exactly 234 bytes");
            std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
            VoteMessage vote;
            if (!decode_vote(bytes, vote, why)) return false;
            if (!cache.accept_vote(vote, authenticated_peer, disposition, why)) return false;
            if (disposition == GossipDisposition::Duplicate) {
                if (++ignored_messages > kMaxIgnoredConsensusMessagesPerRead)
                    return fail(why, "too many duplicate messages on the consensus gossip stream");
                continue;
            }
            out = ConsensusGossipMessage{};
            out.kind = ConsensusGossipKind::Vote;
            out.vote = std::move(vote);
            return true;
        }

        if (type == kMsgConsensusCertificate) {
            if (payload.size() < kMinConsensusCertificateMessageBytes ||
                payload.size() > kMaxConsensusCertificateMessageBytes)
                return fail(why, "certificate message must be 752..986 bytes");
            std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
            CommitCertificate certificate;
            if (!decode_commit_certificate(bytes, certificate, why)) return false;
            if (!cache.accept_certificate(certificate, authenticated_peer, disposition, why))
                return false;
            if (disposition == GossipDisposition::Duplicate) {
                if (++ignored_messages > kMaxIgnoredConsensusMessagesPerRead)
                    return fail(why, "too many duplicate messages on the consensus gossip stream");
                continue;
            }
            out = ConsensusGossipMessage{};
            out.kind = ConsensusGossipKind::Certificate;
            out.certificate = std::move(certificate);
            return true;
        }

        // Unknown message types are intentionally ignored, not interpreted as an enum or fatal error.
        if (++ignored_messages > kMaxIgnoredConsensusMessagesPerRead)
            return fail(why, "too many unrelated or unknown messages on the consensus gossip stream");
    }
}

} // namespace taz
