// Failure-atomicity and diagnostic regression tests for protocol-4 validator manifests.
#include "taz/consensus_validator_set.hpp"
#include "taz/crypto.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
using namespace taz;
namespace {
int failures=0,cases=0;
#define CHECK(x) do{if(!(x)){std::cerr<<"FAIL line "<<__LINE__<<": " #x "\n";++failures;}}while(false)
#define CASE(x) do{++cases;x();}while(false)
struct Key{PrivKey secret{};PubKey pub{};Address address{};};
Key key(){Key k;if(!generate_keypair(k.secret,k.pub))std::exit(2);k.address=address_from_pubkey(k.pub);return k;}
ValidatorSetManifest manifest(){ValidatorSetManifest m;for(std::size_t i=0;i<kProtocol4ValidatorCount;++i){auto k0=key();m.validators.push_back({k0.address,k0.pub,1});}return m;}
std::vector<std::uint8_t> encoded(const ValidatorSetManifest&m){std::vector<std::uint8_t>b;CHECK(encode_validator_set(m,b));return b;}
void invalid_encode_preserves_existing_output(){auto m=manifest();m.validators.pop_back();std::vector<std::uint8_t>out{0xaa,0xbb,0xcc};const auto before=out;std::string why;CHECK(!encode_validator_set(m,out,&why));CHECK(out==before);CHECK(!why.empty());}
void invalid_decode_preserves_existing_manifest(){auto good=manifest();auto b=encoded(good);b.pop_back();auto out=manifest();const auto before=out;std::string why;CHECK(!decode_validator_set(b,out,&why));CHECK(out.validators.size()==before.validators.size());for(std::size_t i=0;i<out.validators.size();++i){CHECK(out.validators[i].address==before.validators[i].address);CHECK(out.validators[i].public_key==before.validators[i].public_key);CHECK(out.validators[i].voting_power==before.validators[i].voting_power);}CHECK(!why.empty());}
void failed_decode_does_not_replace_valid_destination(){auto good=manifest();auto out=manifest();auto before=encoded(out);auto bad=encoded(good);bad[4]=0xff;CHECK(!decode_validator_set(bad,out));CHECK(encoded(out)==before);}
void failed_encode_does_not_leak_partial_bytes(){auto m=manifest();m.validators[0].voting_power=0;std::vector<std::uint8_t>out(256,0x5a);const auto before=out;CHECK(!encode_validator_set(m,out));CHECK(out==before);}
void diagnostic_is_populated_for_wrong_size(){auto b=encoded(manifest());b.resize(b.size()-1);ValidatorSetManifest out;std::string why;CHECK(!decode_validator_set(b,out,&why));CHECK(why.find("size")!=std::string::npos);}
void diagnostic_is_populated_for_magic(){auto b=encoded(manifest());b[0]^=1;ValidatorSetManifest out;std::string why;CHECK(!decode_validator_set(b,out,&why));CHECK(why.find("magic")!=std::string::npos);}
void diagnostic_is_populated_for_version(){auto b=encoded(manifest());b[4]=2;ValidatorSetManifest out;std::string why;CHECK(!decode_validator_set(b,out,&why));CHECK(why.find("version")!=std::string::npos);}
void diagnostic_is_populated_for_count(){auto b=encoded(manifest());b[5]=3;ValidatorSetManifest out;std::string why;CHECK(!decode_validator_set(b,out,&why));CHECK(why.find("count")!=std::string::npos);}
void diagnostic_is_populated_for_noncanonical_order(){auto b=encoded(manifest());for(std::size_t i=0;i<kValidatorSetEntrySize;++i)std::swap(b[6+i],b[6+3*kValidatorSetEntrySize+i]);ValidatorSetManifest out;std::string why;CHECK(!decode_validator_set(b,out,&why));CHECK(!why.empty());}
void diagnostic_is_populated_for_address_key_mismatch(){auto m=manifest();m.validators[0].address[0]^=0x80;std::string why;CHECK(!validate_validator_set(m,&why));CHECK(why.find("address")!=std::string::npos);}
void diagnostic_is_populated_for_duplicate_identity(){auto m=manifest();m.validators[1]=m.validators[0];std::string why;CHECK(!validate_validator_set(m,&why));CHECK(why.find("duplicate")!=std::string::npos);}
void diagnostic_is_populated_for_wrong_power(){auto m=manifest();m.validators[0].voting_power=2;std::string why;CHECK(!validate_validator_set(m,&why));CHECK(why.find("power")!=std::string::npos);}
void diagnostic_is_populated_for_missing_validator(){auto m=manifest();m.validators.pop_back();std::string why;CHECK(!validate_validator_set(m,&why));CHECK(why.find("four")!=std::string::npos);}
void hash_is_stable_across_independent_encodes(){auto m=manifest();auto first=encoded(m);auto second=encoded(m);CHECK(first==second);CHECK(validator_set_hash(m)==validator_set_hash(m));}
void hash_rejects_invalid_manifest_without_mutating_it(){auto m=manifest();m.validators[0].voting_power=9;auto before=m;CHECK(validator_set_hash(m)==Hash32{});CHECK(m.validators.size()==before.validators.size());for(std::size_t i=0;i<m.validators.size();++i)CHECK(m.validators[i].voting_power==before.validators[i].voting_power);}
void commitment_rejects_zero_and_wrong_hash(){auto m=manifest();CHECK(!validate_validator_set_commitment(m,Hash32{}));auto h=validator_set_hash(m);h[7]^=0x40;CHECK(!validate_validator_set_commitment(m,h));}
void commitment_accepts_exact_hash_after_round_trip(){auto m=manifest();auto b=encoded(m);ValidatorSetManifest parsed;CHECK(decode_validator_set(b,parsed));CHECK(validate_validator_set_commitment(parsed,validator_set_hash(m)));}
void decode_accepts_exact_canonical_size_only(){auto b=encoded(manifest());ValidatorSetManifest out;auto short_b=b;short_b.pop_back();CHECK(!decode_validator_set(short_b,out));auto long_b=b;long_b.push_back(0);CHECK(!decode_validator_set(long_b,out));CHECK(decode_validator_set(b,out));}
void encode_sorts_without_mutating_input(){auto m=manifest();std::reverse(m.validators.begin(),m.validators.end());auto before=m;auto b=encoded(m);CHECK(m.validators.size()==before.validators.size());for(std::size_t i=0;i<m.validators.size();++i)CHECK(m.validators[i].address==before.validators[i].address);ValidatorSetManifest parsed;CHECK(decode_validator_set(b,parsed));CHECK(std::is_sorted(parsed.validators.begin(),parsed.validators.end(),[](const auto&a,const auto&b0){return a.address<b0.address;}));}
}
int main(){
 CASE(invalid_encode_preserves_existing_output);
 CASE(invalid_decode_preserves_existing_manifest);
 CASE(failed_decode_does_not_replace_valid_destination);
 CASE(failed_encode_does_not_leak_partial_bytes);
 CASE(diagnostic_is_populated_for_wrong_size);
 CASE(diagnostic_is_populated_for_magic);
 CASE(diagnostic_is_populated_for_version);
 CASE(diagnostic_is_populated_for_count);
 CASE(diagnostic_is_populated_for_noncanonical_order);
 CASE(diagnostic_is_populated_for_address_key_mismatch);
 CASE(diagnostic_is_populated_for_duplicate_identity);
 CASE(diagnostic_is_populated_for_wrong_power);
 CASE(diagnostic_is_populated_for_missing_validator);
 CASE(hash_is_stable_across_independent_encodes);
 CASE(hash_rejects_invalid_manifest_without_mutating_it);
 CASE(commitment_rejects_zero_and_wrong_hash);
 CASE(commitment_accepts_exact_hash_after_round_trip);
 CASE(decode_accepts_exact_canonical_size_only);
 CASE(encode_sorts_without_mutating_input);
 if(failures){std::cerr<<"validator manifest atomicity tests: "<<failures<<" failure(s) in "<<cases<<" cases\n";return 1;}
 std::cout<<"validator manifest atomicity tests: all passed ("<<cases<<" cases)\n";return 0;
}
