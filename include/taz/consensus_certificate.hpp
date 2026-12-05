#pragma once

#include "taz/block.hpp"
#include "taz/consensus_validator_set.hpp"
#include "taz/consensus_vote.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace taz {

inline constexpr std::size_t kCommitCertificateQuorum = (2 * kProtocol4ValidatorCount) / 3 + 1;
inline constexpr std::size_t kCommitCertificateHeaderSize = 4 + 1 + 1 + sizeof(std::uint64_t) +
                                                              sizeof(std::uint32_t) + sizeof(Hash32);
inline constexpr std::size_t kMinCommitCertificateEncodedSize =
    kCommitCertificateHeaderSize + kCommitCertificateQuorum * kVoteEncodedSize;
inline constexpr std::size_t kMaxCommitCertificateEncodedSize =
    kCommitCertificateHeaderSize + kProtocol4ValidatorCount * kVoteEncodedSize;

struct CommitCertificate {
    std::uint64_t height{0};
    std::uint32_t round{0};
    Hash32 block_hash{};
    std::vector<VoteMessage> votes;
};

bool encode_commit_certificate(const CommitCertificate& certificate,
                               std::vector<std::uint8_t>& out,
                               std::string* why = nullptr);
bool decode_commit_certificate(std::span<const std::uint8_t> bytes,
                               CommitCertificate& out,
                               std::string* why = nullptr);
bool validate_commit_certificate(const CommitCertificate& certificate,
                                 std::string_view expected_chain_id,
                                 const Hash32& expected_genesis,
                                 const ValidatorSetManifest& validator_set,
                                 std::string* why = nullptr);

// Checks the protocol-4 block's validator-set commitment and its previous-block certificate.
// Height 0 and height 1 are rooted directly in the trusted genesis and carry no last certificate.
bool validate_protocol4_block_metadata(const Block& block,
                                       std::string_view expected_chain_id,
                                       const Hash32& expected_genesis,
                                       const ValidatorSetManifest& validator_set,
                                       std::string* why = nullptr);

} // namespace taz
