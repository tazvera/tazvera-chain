#pragma once

#include "taz/types.hpp"

#include <span>
#include <string>
#include <vector>

namespace taz {

// Protocol-4 genesis starts with exactly four equal-power validators.
// This manifest is an explicit genesis input; it is not a live/on-chain validator update.
inline constexpr std::size_t kProtocol4ValidatorCount = 4;
inline constexpr std::size_t kValidatorSetEntrySize = sizeof(Address) + sizeof(PubKey) + sizeof(std::uint64_t);
inline constexpr std::size_t kValidatorSetEncodedSize = 6 + kProtocol4ValidatorCount * kValidatorSetEntrySize;

struct ValidatorSetEntry {
    Address address{};
    PubKey public_key{};
    std::uint64_t voting_power{1};
};

struct ValidatorSetManifest {
    std::vector<ValidatorSetEntry> validators;
};

// Entries are sorted by address for the unique canonical representation.
// Only four unique keys with address binding and equal nonzero power (currently 1) are valid.
bool validate_validator_set(const ValidatorSetManifest& manifest, std::string* why = nullptr);
bool encode_validator_set(const ValidatorSetManifest& manifest,
                          std::vector<std::uint8_t>& out,
                          std::string* why = nullptr);
bool decode_validator_set(std::span<const std::uint8_t> bytes,
                          ValidatorSetManifest& out,
                          std::string* why = nullptr);

// Invalid manifests return the all-zero hash. Valid manifests are committed under a dedicated domain.
Hash32 validator_set_hash(const ValidatorSetManifest& manifest);
bool validate_validator_set_commitment(const ValidatorSetManifest& manifest,
                                       const Hash32& expected_commitment);

} // namespace taz
