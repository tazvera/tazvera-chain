#include "taz/consensus_validator_set.hpp"
#include "taz/crypto.hpp"
#include "taz/chain.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace taz;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

struct KeyPair { PrivKey seed{}; PubKey key{}; Address address{}; };

KeyPair make_key() {
    KeyPair result;
    if (!generate_keypair(result.seed, result.key)) std::exit(2);
    result.address = address_from_pubkey(result.key);
    return result;
}

ValidatorSetManifest make_manifest() {
    ValidatorSetManifest manifest;
    for (std::uint64_t i = 0; i < kProtocol4ValidatorCount; ++i) {
        const auto key = make_key();
        manifest.validators.push_back({key.address, key.key, 1});
    }
    return manifest;
}

void v01_exactly_four_unique_equal_power_validators_are_accepted() {
    const auto manifest = make_manifest();
    std::vector<std::uint8_t> encoded;
    std::string why;
    CHECK(validate_validator_set(manifest, &why));
    CHECK(encode_validator_set(manifest, encoded, &why));
    CHECK(!encoded.empty());
    CHECK(validator_set_hash(manifest) != Hash32{});
}

void v02_manifest_order_is_canonical_and_hash_is_deterministic() {
    auto manifest = make_manifest();
    auto reordered = manifest;
    std::reverse(reordered.validators.begin(), reordered.validators.end());
    std::vector<std::uint8_t> first, second;
    CHECK(encode_validator_set(manifest, first));
    CHECK(encode_validator_set(reordered, second));
    CHECK(first == second);
    CHECK(validator_set_hash(manifest) == validator_set_hash(reordered));
    CHECK(validator_set_hash(manifest) == validator_set_hash(manifest));
}

void v03_missing_extra_duplicate_and_unequal_sets_are_rejected() {
    auto manifest = make_manifest();
    manifest.validators.pop_back();
    CHECK(!validate_validator_set(manifest));

    manifest = make_manifest();
    manifest.validators.push_back(manifest.validators.front());
    CHECK(!validate_validator_set(manifest));

    manifest = make_manifest();
    manifest.validators[1] = manifest.validators[0];
    CHECK(!validate_validator_set(manifest));

    manifest = make_manifest();
    manifest.validators[2].voting_power = 2;
    CHECK(!validate_validator_set(manifest));

    manifest = make_manifest();
    manifest.validators[0].voting_power = 0;
    CHECK(!validate_validator_set(manifest));
}

void v04_invalid_keys_and_address_binding_are_rejected() {
    auto manifest = make_manifest();
    manifest.validators[0].public_key = PubKey{};
    CHECK(!validate_validator_set(manifest));

    manifest = make_manifest();
    manifest.validators[0].address[0] ^= 0x80;
    CHECK(!validate_validator_set(manifest));

    manifest = make_manifest();
    manifest.validators[0].public_key = manifest.validators[1].public_key;
    CHECK(!validate_validator_set(manifest));
}

void v05_any_identity_or_power_change_changes_the_hash() {
    auto manifest = make_manifest();
    const Hash32 original = validator_set_hash(manifest);

    auto changed_identity = manifest;
    const auto replacement = make_key();
    changed_identity.validators[0].address = replacement.address;
    changed_identity.validators[0].public_key = replacement.key;
    CHECK(validator_set_hash(changed_identity) != original);

    auto changed_power = manifest;
    changed_power.validators[0].voting_power = 2;
    CHECK(validator_set_hash(changed_power) == Hash32{});
}

void v06_expected_validator_set_commitment_must_match() {
    const auto manifest = make_manifest();
    const Hash32 commitment = validator_set_hash(manifest);
    CHECK(validate_validator_set_commitment(manifest, commitment));
    Hash32 wrong = commitment;
    wrong[0] ^= 1;
    CHECK(!validate_validator_set_commitment(manifest, wrong));
}

void v07_protocol_three_genesis_contract_is_unchanged() {
    static_assert(PROTOCOL_VERSION == 3);
    const Address first{1};
    const Address second{2};
    const Hash32 legacy = genesis_commitment_of(first, 100, second, 200);
    CHECK(legacy != Hash32{});
    Chain chain;
    CHECK(chain.init_genesis(first, 100, second, 200));
    CHECK(chain.genesis_commitment() == legacy);
    CHECK(chain.blocks().front().protocol_version == 3);
}

} // namespace

int main() {
    v01_exactly_four_unique_equal_power_validators_are_accepted();
    v02_manifest_order_is_canonical_and_hash_is_deterministic();
    v03_missing_extra_duplicate_and_unequal_sets_are_rejected();
    v04_invalid_keys_and_address_binding_are_rejected();
    v05_any_identity_or_power_change_changes_the_hash();
    v06_expected_validator_set_commitment_must_match();
    v07_protocol_three_genesis_contract_is_unchanged();
    if (failures == 0) {
        std::cout << "consensus validator set tests: all passed (7 cases)\n";
        return 0;
    }
    std::cerr << "consensus validator set tests: " << failures << " failure(s)\n";
    return 1;
}
