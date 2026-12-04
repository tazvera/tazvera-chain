#include "taz/consensus_validator_set.hpp"

#include "taz/crypto.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace taz {
namespace {
constexpr std::array<std::uint8_t, 4> kMagic{'T', 'V', 'S', 'E'};
constexpr std::uint8_t kVersion = 1;
constexpr std::string_view kHashDomain = "TAZVERA/CONSENSUS/VALIDATOR-SET/v1";

bool all_zero(std::span<const std::uint8_t> bytes) {
    return std::all_of(bytes.begin(), bytes.end(), [](std::uint8_t b) { return b == 0; });
}

bool fail(std::string* why, const char* message) {
    if (why) *why = message;
    return false;
}

bool entry_less(const ValidatorSetEntry& a, const ValidatorSetEntry& b) {
    return a.address < b.address;
}
} // namespace

bool validate_validator_set(const ValidatorSetManifest& manifest, std::string* why) {
    if (manifest.validators.size() != kProtocol4ValidatorCount)
        return fail(why, "protocol-4 genesis requires exactly four validators");

    for (const auto& entry : manifest.validators) {
        if (all_zero(entry.address)) return fail(why, "validator address must not be zero");
        if (all_zero(entry.public_key)) return fail(why, "validator public key must not be zero");
        if (address_from_pubkey(entry.public_key) != entry.address)
            return fail(why, "validator address does not match public key");
        if (entry.voting_power != 1)
            return fail(why, "initial validator voting power must be exactly one");
    }

    for (std::size_t i = 0; i < manifest.validators.size(); ++i) {
        for (std::size_t j = i + 1; j < manifest.validators.size(); ++j) {
            if (manifest.validators[i].address == manifest.validators[j].address)
                return fail(why, "duplicate validator address");
            if (manifest.validators[i].public_key == manifest.validators[j].public_key)
                return fail(why, "duplicate validator public key");
        }
    }
    return true;
}

bool encode_validator_set(const ValidatorSetManifest& manifest,
                          std::vector<std::uint8_t>& out,
                          std::string* why) {
    if (!validate_validator_set(manifest, why)) return false;

    auto entries = manifest.validators;
    std::sort(entries.begin(), entries.end(), entry_less);

    std::vector<std::uint8_t> encoded(kValidatorSetEncodedSize, 0);
    std::copy(kMagic.begin(), kMagic.end(), encoded.begin());
    encoded[4] = kVersion;
    encoded[5] = static_cast<std::uint8_t>(kProtocol4ValidatorCount);
    std::size_t offset = 6;
    for (const auto& entry : entries) {
        std::copy(entry.address.begin(), entry.address.end(), encoded.begin() + static_cast<std::ptrdiff_t>(offset));
        offset += entry.address.size();
        std::copy(entry.public_key.begin(), entry.public_key.end(), encoded.begin() + static_cast<std::ptrdiff_t>(offset));
        offset += entry.public_key.size();
        for (std::size_t i = 0; i < sizeof(entry.voting_power); ++i)
            encoded[offset + i] = static_cast<std::uint8_t>((entry.voting_power >> (8U * i)) & 0xffU);
        offset += sizeof(entry.voting_power);
    }
    out = std::move(encoded);
    return true;
}

bool decode_validator_set(std::span<const std::uint8_t> bytes,
                          ValidatorSetManifest& out,
                          std::string* why) {
    if (bytes.size() != kValidatorSetEncodedSize) return fail(why, "validator set has wrong encoded size");
    if (!std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) return fail(why, "invalid validator set magic");
    if (bytes[4] != kVersion) return fail(why, "unsupported validator set version");
    if (bytes[5] != kProtocol4ValidatorCount) return fail(why, "validator set count must be exactly four");

    ValidatorSetManifest parsed;
    std::size_t offset = 6;
    for (std::size_t i = 0; i < kProtocol4ValidatorCount; ++i) {
        ValidatorSetEntry entry;
        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(offset), entry.address.size(), entry.address.begin());
        offset += entry.address.size();
        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(offset), entry.public_key.size(), entry.public_key.begin());
        offset += entry.public_key.size();
        for (std::size_t j = 0; j < sizeof(entry.voting_power); ++j)
            entry.voting_power |= static_cast<std::uint64_t>(bytes[offset + j]) << (8U * j);
        offset += sizeof(entry.voting_power);
        parsed.validators.push_back(entry);
    }
    if (!validate_validator_set(parsed, why)) return false;

    std::vector<std::uint8_t> canonical;
    if (!encode_validator_set(parsed, canonical, why)) return false;
    if (!std::equal(canonical.begin(), canonical.end(), bytes.begin()))
        return fail(why, "validator set encoding is not canonical");
    out = std::move(parsed);
    return true;
}

Hash32 validator_set_hash(const ValidatorSetManifest& manifest) {
    std::vector<std::uint8_t> encoded;
    if (!encode_validator_set(manifest, encoded)) return {};
    std::vector<std::uint8_t> preimage;
    preimage.reserve(kHashDomain.size() + encoded.size());
    preimage.insert(preimage.end(), kHashDomain.begin(), kHashDomain.end());
    preimage.insert(preimage.end(), encoded.begin(), encoded.end());
    return sha256(preimage);
}

bool validate_validator_set_commitment(const ValidatorSetManifest& manifest,
                                       const Hash32& expected_commitment) {
    const Hash32 actual = validator_set_hash(manifest);
    return actual != Hash32{} && actual == expected_commitment;
}

} // namespace taz
