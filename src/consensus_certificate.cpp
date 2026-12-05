#include "taz/consensus_certificate.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>
#include <type_traits>

namespace taz {
namespace {

constexpr std::array<std::uint8_t, 4> kMagic{'T', 'V', 'C', 'C'};
constexpr std::uint8_t kWireVersion = 1;
constexpr std::size_t kHeightOffset = 6;
constexpr std::size_t kRoundOffset = kHeightOffset + sizeof(std::uint64_t);
constexpr std::size_t kBlockHashOffset = kRoundOffset + sizeof(std::uint32_t);
static_assert(kBlockHashOffset + sizeof(Hash32) == kCommitCertificateHeaderSize);

bool fail(std::string* why, const char* message) {
    if (why) *why = message;
    return false;
}

bool all_zero(const Hash32& value) {
    return std::all_of(value.begin(), value.end(), [](std::uint8_t b) { return b == 0; });
}

template <typename T>
void put_le(std::span<std::uint8_t> out, std::size_t offset, T value) {
    using U = std::make_unsigned_t<T>;
    const U bits = static_cast<U>(value);
    for (std::size_t i = 0; i < sizeof(T); ++i)
        out[offset + i] = static_cast<std::uint8_t>((bits >> (i * 8U)) & static_cast<U>(0xff));
}

template <typename T>
T get_le(std::span<const std::uint8_t> bytes, std::size_t offset) {
    using U = std::make_unsigned_t<T>;
    U value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i)
        value |= static_cast<U>(bytes[offset + i]) << (i * 8U);
    return static_cast<T>(value);
}

bool validate_shape(const CommitCertificate& certificate,
                    std::vector<VoteMessage>& ordered,
                    std::string* why) {
    if (certificate.height == 0 ||
        certificate.height > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return fail(why, "certificate height must be in 1..INT64_MAX");
    if (certificate.round > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        return fail(why, "certificate round exceeds INT32_MAX");
    if (all_zero(certificate.block_hash)) return fail(why, "certificate block hash must not be zero");
    if (certificate.votes.size() < kCommitCertificateQuorum ||
        certificate.votes.size() > kProtocol4ValidatorCount)
        return fail(why, "certificate requires three or four votes for the fixed four-validator set");

    ordered = certificate.votes;
    std::sort(ordered.begin(), ordered.end(), [](const VoteMessage& a, const VoteMessage& b) {
        return a.validator_index < b.validator_index;
    });

    for (std::size_t i = 0; i < ordered.size(); ++i) {
        const VoteMessage& vote = ordered[i];
        if (i != 0 && ordered[i - 1].validator_index == vote.validator_index)
            return fail(why, "certificate contains a duplicate validator");
        if (vote.height != certificate.height) return fail(why, "certificate votes have different heights");
        if (vote.round != certificate.round) return fail(why, "certificate votes have different rounds");
        if (vote.step != VoteStep::Precommit) return fail(why, "certificate contains a non-PRECOMMIT vote");
        if (vote.is_nil) return fail(why, "certificate contains a nil precommit");
        if (vote.block_hash != certificate.block_hash)
            return fail(why, "certificate votes target different block hashes");
        std::vector<std::uint8_t> encoded_vote;
        if (!encode_vote(vote, encoded_vote, why)) return false;
    }
    return true;
}

} // namespace

bool encode_commit_certificate(const CommitCertificate& certificate,
                               std::vector<std::uint8_t>& out,
                               std::string* why) {
    std::vector<VoteMessage> ordered;
    if (!validate_shape(certificate, ordered, why)) return false;

    std::vector<std::uint8_t> encoded(kCommitCertificateHeaderSize +
                                      ordered.size() * kVoteEncodedSize, 0);
    std::copy(kMagic.begin(), kMagic.end(), encoded.begin());
    encoded[4] = kWireVersion;
    encoded[5] = static_cast<std::uint8_t>(ordered.size());
    put_le<std::uint64_t>(encoded, kHeightOffset, certificate.height);
    put_le<std::uint32_t>(encoded, kRoundOffset, certificate.round);
    std::copy(certificate.block_hash.begin(), certificate.block_hash.end(),
              encoded.begin() + static_cast<std::ptrdiff_t>(kBlockHashOffset));

    std::size_t offset = kCommitCertificateHeaderSize;
    for (const VoteMessage& vote : ordered) {
        std::vector<std::uint8_t> vote_bytes;
        if (!encode_vote(vote, vote_bytes, why)) return false;
        std::copy(vote_bytes.begin(), vote_bytes.end(),
                  encoded.begin() + static_cast<std::ptrdiff_t>(offset));
        offset += vote_bytes.size();
    }
    out = std::move(encoded);
    return true;
}

bool decode_commit_certificate(std::span<const std::uint8_t> bytes,
                               CommitCertificate& out,
                               std::string* why) {
    if (bytes.size() < kMinCommitCertificateEncodedSize ||
        bytes.size() > kMaxCommitCertificateEncodedSize)
        return fail(why, "certificate size is outside the fixed 3-or-4-vote bounds");
    if (!std::equal(kMagic.begin(), kMagic.end(), bytes.begin()))
        return fail(why, "invalid commit-certificate magic");
    if (bytes[4] != kWireVersion) return fail(why, "unsupported commit-certificate version");
    const std::size_t count = bytes[5];
    if (count < kCommitCertificateQuorum || count > kProtocol4ValidatorCount)
        return fail(why, "certificate vote count must be three or four");
    if (bytes.size() != kCommitCertificateHeaderSize + count * kVoteEncodedSize)
        return fail(why, "certificate byte length does not match its vote count");

    CommitCertificate parsed;
    parsed.height = get_le<std::uint64_t>(bytes, kHeightOffset);
    parsed.round = get_le<std::uint32_t>(bytes, kRoundOffset);
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(kBlockHashOffset),
                parsed.block_hash.size(), parsed.block_hash.begin());

    std::size_t offset = kCommitCertificateHeaderSize;
    for (std::size_t i = 0; i < count; ++i) {
        VoteMessage vote;
        if (!decode_vote(bytes.subspan(offset, kVoteEncodedSize), vote, why)) return false;
        if (i != 0 && parsed.votes.back().validator_index >= vote.validator_index)
            return fail(why, "certificate votes are not in canonical validator-index order");
        parsed.votes.push_back(vote);
        offset += kVoteEncodedSize;
    }

    std::vector<std::uint8_t> canonical;
    if (!encode_commit_certificate(parsed, canonical, why)) return false;
    if (!std::equal(canonical.begin(), canonical.end(), bytes.begin()))
        return fail(why, "commit-certificate encoding is not canonical");
    out = std::move(parsed);
    return true;
}

bool validate_commit_certificate(const CommitCertificate& certificate,
                                 std::string_view expected_chain_id,
                                 const Hash32& expected_genesis,
                                 const ValidatorSetManifest& validator_set,
                                 std::string* why) {
    if (!validate_validator_set(validator_set, why)) return false;

    std::vector<VoteMessage> ordered;
    if (!validate_shape(certificate, ordered, why)) return false;

    std::vector<ValidatorSetEntry> canonical_validators = validator_set.validators;
    std::sort(canonical_validators.begin(), canonical_validators.end(),
              [](const ValidatorSetEntry& a, const ValidatorSetEntry& b) {
                  return a.address < b.address;
              });
    std::vector<PubKey> public_keys;
    public_keys.reserve(canonical_validators.size());
    for (const ValidatorSetEntry& entry : canonical_validators)
        public_keys.push_back(entry.public_key);

    for (const VoteMessage& vote : ordered) {
        if (!validate_vote(vote, expected_chain_id, expected_genesis, public_keys, why))
            return false;
    }
    return true;
}

bool validate_protocol4_block_metadata(const Block& block,
                                       std::string_view expected_chain_id,
                                       const Hash32& expected_genesis,
                                       const ValidatorSetManifest& validator_set,
                                       std::string* why) {
    if (block.protocol_version != 4) return fail(why, "block metadata validation requires protocol 4");
    if (block.chain_id != expected_chain_id) return fail(why, "block has wrong chain ID");
    if (block.consensus_round > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        return fail(why, "block consensus round exceeds INT32_MAX");
    if (!validate_validator_set(validator_set, why)) return false;
    if (block.validator_set_hash != validator_set_hash(validator_set))
        return fail(why, "block validator-set hash does not match the genesis validator set");

    if (block.height == 0) {
        if (block.previous_hash != expected_genesis)
            return fail(why, "protocol-4 genesis block does not carry the pinned genesis commitment");
        if (block.consensus_round != 0)
            return fail(why, "protocol-4 genesis block round must be zero");
        if (!block.last_commit_certificate.empty())
            return fail(why, "genesis block must not carry a prior commit certificate");
        return true;
    }
    if (block.height == 1) {
        if (!block.last_commit_certificate.empty())
            return fail(why, "height-1 block must not carry a prior commit certificate");
        return true;
    }
    if (block.last_commit_certificate.empty())
        return fail(why, "block is missing its previous-height commit certificate");

    CommitCertificate previous;
    if (!decode_commit_certificate(block.last_commit_certificate, previous, why)) return false;
    if (!validate_commit_certificate(previous, expected_chain_id, expected_genesis, validator_set, why))
        return false;
    if (previous.height != block.height - 1)
        return fail(why, "last commit certificate does not certify the parent height");
    if (previous.block_hash != block.previous_hash)
        return fail(why, "last commit certificate does not certify the parent block hash");
    return true;
}

} // namespace taz
