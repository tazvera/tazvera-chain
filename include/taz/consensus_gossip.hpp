#pragma once

#include "taz/consensus_certificate.hpp"
#include "taz/consensus_safety.hpp"
#include "taz/net.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>

namespace taz {

inline constexpr std::size_t kMaxRememberedConsensusVotes = 4096;
inline constexpr std::size_t kMaxRememberedCommitCertificates = 1024;
inline constexpr std::size_t kMaxGossipPeersPerMessage = 64;
inline constexpr std::size_t kMaxIgnoredConsensusMessagesPerRead = 32;

enum class GossipDisposition : std::uint8_t {
    New,
    Duplicate,
    Rejected,
};

enum class ConsensusGossipKind : std::uint8_t {
    Vote,
    Certificate,
};

struct ConsensusGossipMessage {
    ConsensusGossipKind kind{ConsensusGossipKind::Vote};
    VoteMessage vote{};
    CommitCertificate certificate{};
};

// Bounded, per-process deduplication and relay-loop guard for one protocol-4 validator set.
// The cache is intentionally separate from protocol-3 peer state and must be advanced/pruned
// by the caller only after the durable consensus store has advanced.
class ConsensusGossipCache {
public:
    ConsensusGossipCache(std::string chain_id,
                         Hash32 genesis_commitment,
                         ValidatorSetManifest validator_set);

    bool accept_vote(const VoteMessage& vote,
                     const PubKey& authenticated_peer,
                     GossipDisposition& disposition,
                     std::string* why = nullptr);

    bool accept_certificate(const CommitCertificate& certificate,
                            const PubKey& authenticated_peer,
                            GossipDisposition& disposition,
                            std::string* why = nullptr);

    // Returns true exactly once per target peer. The source peer is already marked on accept,
    // so a message is never echoed to its sender and cannot circulate indefinitely.
    bool should_forward_vote(const VoteMessage& vote, const PubKey& target_peer);
    bool should_forward_certificate(const CommitCertificate& certificate, const PubKey& target_peer);

    // Restore immediately after loading the durable safety record, before reading gossip; call
    // again only after the store advances. This also restores a committed block hash so a restart
    // cannot accept a conflicting certificate for an already committed height.
    bool restore_safety_record(const ConsensusSafetyRecord& record, std::string* why = nullptr);

private:
    using VoteKey = std::tuple<std::uint64_t, std::uint32_t, std::uint8_t, std::uint32_t>;
    using CertificateKey = std::tuple<std::uint64_t, std::uint32_t, Hash32>;

    struct SeenEntry {
        Hash32 digest{};
        std::set<PubKey> peers;
    };

    bool authenticated_validator_index(const PubKey& peer, std::uint32_t& index) const;
    bool add_peer(SeenEntry& entry, const PubKey& peer);
    bool vote_key_and_digest(const VoteMessage& vote, VoteKey& key, Hash32& digest,
                             std::string* why) const;
    bool certificate_key_and_digest(const CommitCertificate& certificate,
                                    CertificateKey& key, Hash32& digest,
                                    std::string* why) const;

    std::string chain_id_;
    Hash32 genesis_commitment_{};
    ValidatorSetManifest validator_set_;
    bool valid_{false};
    std::uint64_t minimum_height_{0};
    std::uint32_t minimum_round_{0};
    bool minimum_height_committed_{false};
    mutable std::mutex mutex_;
    std::map<VoteKey, SeenEntry> votes_;
    std::map<CertificateKey, SeenEntry> certificates_;
    std::map<std::uint64_t, Hash32> certified_blocks_;
};

// One vote or one certificate per logical message. The existing 64 KiB frame ceiling still applies.
bool send_consensus_vote(Transport& transport, const VoteMessage& vote,
                         std::string* why = nullptr, Deadline deadline = no_deadline());
bool send_consensus_certificate(Transport& transport, const CommitCertificate& certificate,
                                std::string* why = nullptr, Deadline deadline = no_deadline());

// Reads a dedicated protocol-4 consensus-gossip stream. Non-gossip and unknown message types
// are silently skipped; the legacy recv_message() and all protocol-3 call sites are unchanged.
// The authenticated peer key must come from exchange_authenticated_hello on this same connection.
bool receive_consensus_gossip(Transport& transport,
                              const PubKey& authenticated_peer,
                              ConsensusGossipCache& cache,
                              ConsensusGossipMessage& out,
                              GossipDisposition& disposition,
                              std::string* why = nullptr,
                              Deadline deadline = no_deadline());

} // namespace taz
