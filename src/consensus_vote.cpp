#include "taz/consensus_vote.hpp"

#include "taz/crypto.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <type_traits>

namespace taz {
namespace {

constexpr std::array<std::uint8_t, 4> kMagic{'T', 'V', 'O', 'T'};
constexpr std::uint8_t kWireVersion = 1;
constexpr std::string_view kSigningDomain = "TAZVERA/CONSENSUS/VOTE/v1";

constexpr std::size_t kChainLengthOffset = 5;
constexpr std::size_t kChainOffset = 6;
constexpr std::size_t kGenesisOffset = 56;
constexpr std::size_t kHeightOffset = 88;
constexpr std::size_t kRoundOffset = 96;
constexpr std::size_t kStepOffset = 100;
constexpr std::size_t kNilOffset = 101;
constexpr std::size_t kBlockHashOffset = 102;
constexpr std::size_t kTimestampSecondsOffset = 134;
constexpr std::size_t kTimestampNanosOffset = 142;
constexpr std::size_t kValidatorOffset = 146;
constexpr std::size_t kValidatorIndexOffset = 166;
constexpr std::size_t kSignatureOffset = 170;
static_assert(kValidatorIndexOffset == kValidatorOffset + sizeof(Address));
static_assert(kSignatureOffset == kValidatorIndexOffset + sizeof(std::uint32_t));
static_assert(kSignatureOffset + sizeof(Signature) == kVoteEncodedSize);

template <std::size_t N>
bool all_zero(const std::array<std::uint8_t, N>& value) {
    return std::all_of(value.begin(), value.end(), [](std::uint8_t b) { return b == 0; });
}

bool valid_step(VoteStep step) {
    return step == VoteStep::Prevote || step == VoteStep::Precommit;
}

bool valid_shape(const VoteMessage& vote, std::string* why) {
    const auto fail = [&](const char* message) {
        if (why) *why = message;
        return false;
    };

    if (vote.chain_id.empty() || vote.chain_id.size() > kMaxVoteChainIdBytes)
        return fail("chain ID length is outside 1..50 bytes");
    if (std::find(vote.chain_id.begin(), vote.chain_id.end(), '\0') != vote.chain_id.end())
        return fail("chain ID contains a NUL byte");
    if (vote.height == 0 || vote.height > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return fail("height must be in 1..INT64_MAX");
    if (vote.round > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        return fail("round must be in 0..INT32_MAX");
    if (!valid_step(vote.step)) return fail("step must be PREVOTE or PRECOMMIT");
    if (vote.validator_index > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        return fail("validator index must be in 0..INT32_MAX");
    if (vote.timestamp_nanos >= 1000000000U) return fail("timestamp nanoseconds must be below 1e9");
    if (vote.is_nil) {
        if (!all_zero(vote.block_hash)) return fail("nil vote must have an all-zero block hash");
    } else if (all_zero(vote.block_hash)) {
        return fail("non-nil vote must have a nonzero block hash");
    }
    if (all_zero(vote.validator_address)) return fail("validator address must not be all zero");
    return true;
}

template <typename T>
void put_le(std::vector<std::uint8_t>& out, std::size_t offset, T value) {
    using U = std::make_unsigned_t<T>;
    const U bits = [] (T v) {
        if constexpr (std::is_signed_v<T>) return std::bit_cast<U>(v);
        else return static_cast<U>(v);
    }(value);
    for (std::size_t i = 0; i < sizeof(T); ++i)
        out[offset + i] = static_cast<std::uint8_t>((bits >> (i * 8U)) & static_cast<U>(0xff));
}

template <typename T>
T get_le(std::span<const std::uint8_t> bytes, std::size_t offset) {
    using U = std::make_unsigned_t<T>;
    U value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i)
        value |= static_cast<U>(bytes[offset + i]) << (i * 8U);
    if constexpr (std::is_signed_v<T>) return std::bit_cast<T>(value);
    else return static_cast<T>(value);
}

std::vector<std::uint8_t> encode_unchecked(const VoteMessage& vote) {
    std::vector<std::uint8_t> out(kVoteEncodedSize, 0);
    std::copy(kMagic.begin(), kMagic.end(), out.begin());
    out[4] = kWireVersion;
    out[kChainLengthOffset] = static_cast<std::uint8_t>(vote.chain_id.size());
    std::copy(vote.chain_id.begin(), vote.chain_id.end(), out.begin() + static_cast<std::ptrdiff_t>(kChainOffset));
    std::copy(vote.genesis_commitment.begin(), vote.genesis_commitment.end(), out.begin() + static_cast<std::ptrdiff_t>(kGenesisOffset));
    put_le(out, kHeightOffset, vote.height);
    put_le(out, kRoundOffset, vote.round);
    out[kStepOffset] = static_cast<std::uint8_t>(vote.step);
    out[kNilOffset] = static_cast<std::uint8_t>(vote.is_nil ? 1 : 0);
    std::copy(vote.block_hash.begin(), vote.block_hash.end(), out.begin() + static_cast<std::ptrdiff_t>(kBlockHashOffset));
    put_le(out, kTimestampSecondsOffset, vote.timestamp_seconds);
    put_le(out, kTimestampNanosOffset, vote.timestamp_nanos);
    std::copy(vote.validator_address.begin(), vote.validator_address.end(), out.begin() + static_cast<std::ptrdiff_t>(kValidatorOffset));
    put_le(out, kValidatorIndexOffset, vote.validator_index);
    std::copy(vote.signature.begin(), vote.signature.end(), out.begin() + static_cast<std::ptrdiff_t>(kSignatureOffset));
    return out;
}

} // namespace

std::vector<std::uint8_t> vote_sign_bytes(const VoteMessage& vote) {
    if (!valid_shape(vote, nullptr)) return {};

    // CometBFT v0.40.0 CanonicalVote ordering: type, sfixed64 height,
    // sfixed64 round, block target, timestamp, chain ID. Tazvera prefixes
    // its genesis commitment and uses its hash-only BlockID profile.
    std::vector<std::uint8_t> out;
    out.reserve(kSigningDomain.size() + vote.genesis_commitment.size() + 1U + 8U + 8U +
                1U + vote.block_hash.size() + 8U + 4U + 1U + vote.chain_id.size());
    out.insert(out.end(), kSigningDomain.begin(), kSigningDomain.end());
    out.insert(out.end(), vote.genesis_commitment.begin(), vote.genesis_commitment.end());
    out.push_back(static_cast<std::uint8_t>(vote.step));

    const auto append_le = [&out]<typename T>(T value) {
        const std::size_t offset = out.size();
        out.resize(offset + sizeof(T));
        put_le(out, offset, value);
    };
    append_le(static_cast<std::int64_t>(vote.height)); // sfixed64
    append_le(static_cast<std::int64_t>(vote.round));  // sfixed64
    out.push_back(static_cast<std::uint8_t>(vote.is_nil ? 1U : 0U));
    out.insert(out.end(), vote.block_hash.begin(), vote.block_hash.end());
    append_le(vote.timestamp_seconds);
    append_le(vote.timestamp_nanos);
    out.push_back(static_cast<std::uint8_t>(vote.chain_id.size()));
    out.insert(out.end(), vote.chain_id.begin(), vote.chain_id.end());
    return out;
}

bool encode_vote(const VoteMessage& vote, std::vector<std::uint8_t>& out, std::string* why) {
    if (!valid_shape(vote, why)) return false;
    out = encode_unchecked(vote);
    return true;
}

bool decode_vote(std::span<const std::uint8_t> bytes, VoteMessage& out, std::string* why) {
    const auto fail = [&](const char* message) {
        if (why) *why = message;
        return false;
    };
    if (bytes.size() != kVoteEncodedSize) return fail("vote must be exactly 234 bytes");
    if (!std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) return fail("bad vote magic");
    if (bytes[4] != kWireVersion) return fail("unsupported vote wire version");

    const std::size_t chain_length = bytes[kChainLengthOffset];
    if (chain_length == 0 || chain_length > kMaxVoteChainIdBytes) return fail("invalid chain ID length");
    for (std::size_t i = chain_length; i < kMaxVoteChainIdBytes; ++i)
        if (bytes[kChainOffset + i] != 0) return fail("non-canonical chain ID padding");

    VoteMessage parsed;
    parsed.chain_id.assign(reinterpret_cast<const char*>(bytes.data() + kChainOffset), chain_length);
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(kGenesisOffset), parsed.genesis_commitment.size(), parsed.genesis_commitment.begin());
    parsed.height = get_le<std::uint64_t>(bytes, kHeightOffset);
    parsed.round = get_le<std::uint32_t>(bytes, kRoundOffset);
    parsed.step = static_cast<VoteStep>(bytes[kStepOffset]);
    if (bytes[kNilOffset] > 1U) return fail("nil marker must be 0 or 1");
    parsed.is_nil = bytes[kNilOffset] == 1U;
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(kBlockHashOffset), parsed.block_hash.size(), parsed.block_hash.begin());
    parsed.timestamp_seconds = get_le<std::int64_t>(bytes, kTimestampSecondsOffset);
    parsed.timestamp_nanos = get_le<std::uint32_t>(bytes, kTimestampNanosOffset);
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(kValidatorOffset), parsed.validator_address.size(), parsed.validator_address.begin());
    parsed.validator_index = get_le<std::uint32_t>(bytes, kValidatorIndexOffset);
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(kSignatureOffset), parsed.signature.size(), parsed.signature.begin());

    if (!valid_shape(parsed, why)) return false;
    const auto canonical = encode_unchecked(parsed);
    if (!std::equal(canonical.begin(), canonical.end(), bytes.begin())) return fail("vote encoding is not canonical");
    out = parsed;
    return true;
}

bool sign_vote(VoteMessage& vote, const PrivKey& private_seed) {
    PubKey public_key{};
    if (!public_from_private(private_seed, public_key)) return false;
    vote.validator_address = address_from_pubkey(public_key);
    const auto bytes = vote_sign_bytes(vote);
    return !bytes.empty() && sign(private_seed, bytes, vote.signature);
}

bool validate_vote(const VoteMessage& vote,
                   std::string_view expected_chain_id,
                   const Hash32& expected_genesis,
                   std::span<const PubKey> known_validators,
                   std::string* why) {
    const auto fail = [&](const char* message) {
        if (why) *why = message;
        return false;
    };
    if (!valid_shape(vote, why)) return false;
    if (vote.chain_id != expected_chain_id) return fail("wrong chain ID");
    if (vote.genesis_commitment != expected_genesis) return fail("wrong genesis commitment");

    if (vote.validator_index >= known_validators.size()) return fail("validator index is outside the known validator set");
    const PubKey& signer = known_validators[vote.validator_index];
    if (address_from_pubkey(signer) != vote.validator_address)
        return fail("validator address does not match the indexed validator");
    const auto bytes = vote_sign_bytes(vote);
    if (bytes.empty() || !verify(signer, bytes, vote.signature)) return fail("invalid Ed25519 vote signature");
    return true;
}

} // namespace taz
