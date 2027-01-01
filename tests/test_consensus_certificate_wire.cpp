// Adversarial protocol-4 commit-certificate wire-format regression tests.
// Covers hostile framing, canonical encoding, signer identity and validation context.
#include "taz/consensus_certificate.hpp"
#include "taz/consensus_validator_set.hpp"
#include "taz/crypto.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>
using namespace taz;
namespace {
int failures=0, cases=0;
#define CHECK(x) do { if(!(x)){std::cerr<<"FAIL line "<<__LINE__<<": " #x "\n";++failures;} }while(false)
#define CASE(x) do{++cases;x();}while(false)
struct Key{PrivKey seed{};PubKey pub{};Address address{};};
struct Fixture{ValidatorSetManifest manifest;std::array<Key,kProtocol4ValidatorCount> keys{};};
Key make_key(){Key k;if(!generate_keypair(k.seed,k.pub))std::exit(2);k.address=address_from_pubkey(k.pub);return k;}
Fixture fixture(){Fixture f;for(auto&k:f.keys)k=make_key();std::sort(f.keys.begin(),f.keys.end(),[](const Key&a,const Key&b){return a.address<b.address;});for(const auto&k:f.keys)f.manifest.validators.push_back({k.address,k.pub,1});return f;}
Hash32 genesis(){Hash32 h{};h[0]=0x42;h[31]=0x24;return h;}
Hash32 target(std::uint8_t n=0x91){Hash32 h{};h[0]=n;h[31]=static_cast<std::uint8_t>(n^0xa5);return h;}
VoteMessage make_vote(const Fixture&f,std::size_t i,std::uint64_t height=12,std::uint32_t round=3,Hash32 hash=target()){
 // VoteMessage::is_nil defaults to true (a nil vote). These are real precommit votes over a
 // nonzero block hash, so the nil flag is cleared explicitly; otherwise valid_shape() rejects
 // the vote (a nil vote must have an all-zero block hash) and sign_vote() fails before any
 // case runs. The certificate cases below that build nil votes set block_hash to zero on purpose.
 VoteMessage v;v.is_nil=false;v.chain_id=std::string(CHAIN_ID);v.genesis_commitment=genesis();v.height=height;v.round=round;v.step=VoteStep::Precommit;v.block_hash=hash;v.timestamp_seconds=1800000000+static_cast<std::int64_t>(i);v.timestamp_nanos=static_cast<std::uint32_t>(i);v.validator_address=f.keys[i].address;v.validator_index=static_cast<std::uint32_t>(i);if(!sign_vote(v,f.keys[i].seed))std::exit(2);return v;
}
CommitCertificate make_cert(const Fixture&f,std::size_t n=3){CommitCertificate c;c.height=12;c.round=3;c.block_hash=target();for(std::size_t i=0;i<n;++i)c.votes.push_back(make_vote(f,i));return c;}
std::vector<std::uint8_t> bytes(const CommitCertificate&c){std::vector<std::uint8_t>b;CHECK(encode_commit_certificate(c,b));return b;}
bool decode(const std::vector<std::uint8_t>&b,CommitCertificate&c){return decode_commit_certificate(b,c);}
bool valid(const CommitCertificate&c,const Fixture&f,std::string_view chain=CHAIN_ID,const Hash32&pin=genesis()){return validate_commit_certificate(c,chain,pin,f.manifest);}
void prefixes(){auto f=fixture();auto b=bytes(make_cert(f));CommitCertificate c;for(std::size_t n=0;n<kMinCommitCertificateEncodedSize;++n){std::vector<std::uint8_t>p(b.begin(),b.begin()+static_cast<std::ptrdiff_t>(n));CHECK(!decode(p,c));}}
void suffixes(){auto f=fixture();auto b=bytes(make_cert(f));CommitCertificate c;for(std::size_t n=1;n<=16;++n){auto x=b;x.insert(x.end(),n,0);CHECK(!decode(x,c));}}
void magic_version(){auto f=fixture();auto b=bytes(make_cert(f));CommitCertificate c;for(std::size_t i=0;i<4;++i){auto x=b;x[i]^=0xff;CHECK(!decode(x,c));}for(auto v:{std::uint8_t(0),std::uint8_t(2),std::uint8_t(255)}){auto x=b;x[4]=v;CHECK(!decode(x,c));}}
void vote_count(){auto f=fixture();auto b=bytes(make_cert(f));CommitCertificate c;for(auto n:{std::uint8_t(0),std::uint8_t(1),std::uint8_t(2),std::uint8_t(5),std::uint8_t(255)}){auto x=b;x[5]=n;CHECK(!decode(x,c));}auto four=bytes(make_cert(f,4));CHECK(four.size()==kMaxCommitCertificateEncodedSize);CHECK(decode(four,c));CHECK(c.votes.size()==4);}
void zero_target(){auto f=fixture();auto c=make_cert(f);c.block_hash=Hash32{};std::vector<std::uint8_t>b;CHECK(!encode_commit_certificate(c,b));}
void integer_bounds(){auto f=fixture();auto c=make_cert(f);std::vector<std::uint8_t>b;c.height=0;CHECK(!encode_commit_certificate(c,b));c=make_cert(f);c.height=static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())+1ULL;CHECK(!encode_commit_certificate(c,b));c=make_cert(f);c.round=static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())+1U;CHECK(!encode_commit_certificate(c,b));}
void bit_flips(){auto f=fixture();auto b=bytes(make_cert(f));std::array<std::size_t,12> offsets{kCommitCertificateHeaderSize,kCommitCertificateHeaderSize+1,kCommitCertificateHeaderSize+7,kCommitCertificateHeaderSize+31,kCommitCertificateHeaderSize+63,kCommitCertificateHeaderSize+95,kCommitCertificateHeaderSize+127,kCommitCertificateHeaderSize+kVoteEncodedSize-1,kCommitCertificateHeaderSize+kVoteEncodedSize,kCommitCertificateHeaderSize+2*kVoteEncodedSize-1,b.size()-2,b.size()-1};for(auto at:offsets){auto x=b;x[at]^=1;CommitCertificate c;if(decode(x,c))CHECK(!valid(c,f));}}
void domain_binding(){auto f=fixture();auto c=make_cert(f);CHECK(valid(c,f));CHECK(!valid(c,f,"foreign-chain"));CHECK(!valid(c,f,CHAIN_ID,Hash32{}));}
void signer_index(){auto f=fixture();auto c=make_cert(f);c.votes[1].validator_index=3;CHECK(!valid(c,f));}
void signer_address(){auto f=fixture();auto c=make_cert(f);c.votes[1].validator_address=f.keys[3].address;CHECK(!valid(c,f));}
void four_signers(){auto f=fixture();auto c=make_cert(f,4);auto b=bytes(c);CHECK(b.size()==kMaxCommitCertificateEncodedSize);CommitCertificate d;CHECK(decode(b,d));CHECK(valid(d,f));}
void quorum_subsets(){auto f=fixture();for(std::size_t omit=0;omit<kProtocol4ValidatorCount;++omit){CommitCertificate c;c.height=20+omit;c.round=static_cast<std::uint32_t>(omit);c.block_hash=target(static_cast<std::uint8_t>(0x40+omit));for(std::size_t i=0;i<kProtocol4ValidatorCount;++i)if(i!=omit)c.votes.push_back(make_vote(f,i,c.height,c.round,c.block_hash));CHECK(valid(c,f));CommitCertificate d;CHECK(decode(bytes(c),d));CHECK(valid(d,f));}}
void canonical_order(){auto f=fixture();auto c=make_cert(f,4);std::reverse(c.votes.begin(),c.votes.end());auto b=bytes(c);CommitCertificate d;CHECK(decode(b,d));CHECK(d.votes.size()==4);for(std::size_t i=1;i<d.votes.size();++i)CHECK(d.votes[i-1].validator_index<d.votes[i].validator_index);}
void duplicate_signer(){auto f=fixture();auto c=make_cert(f);c.votes[2]=c.votes[0];std::vector<std::uint8_t>b;CHECK(!encode_commit_certificate(c,b));std::reverse(c.votes.begin(),c.votes.end());CHECK(!encode_commit_certificate(c,b));}
void invalid_vote_semantics(){auto f=fixture();auto c=make_cert(f);c.votes[0].step=VoteStep::Prevote;CHECK(!valid(c,f));c=make_cert(f);c.votes[0].is_nil=true;c.votes[0].block_hash=Hash32{};CHECK(!valid(c,f));c=make_cert(f);c.votes[0]=make_vote(f,0,c.height,c.round,target(0x33));CHECK(!valid(c,f));}
void round_trip(){auto f=fixture();auto c=make_cert(f,4);std::reverse(c.votes.begin(),c.votes.end());auto first=bytes(c);CommitCertificate d;CHECK(decode(first,d));std::vector<std::uint8_t>second;CHECK(encode_commit_certificate(d,second));CHECK(first==second);CHECK(valid(d,f));}
void signature_corruption(){auto f=fixture();auto c=make_cert(f);c.votes[1].signature[0]^=0x80;CHECK(!valid(c,f));}
void wrong_height_round(){auto f=fixture();auto c=make_cert(f);c.votes[2]=make_vote(f,2,c.height+1,c.round);CHECK(!valid(c,f));c=make_cert(f);c.votes[2]=make_vote(f,2,c.height,c.round+1);CHECK(!valid(c,f));}
}
int main(){
 CASE(prefixes);CASE(suffixes);CASE(magic_version);CASE(vote_count);CASE(zero_target);CASE(integer_bounds);
 CASE(bit_flips);CASE(domain_binding);CASE(signer_index);CASE(signer_address);CASE(four_signers);
 CASE(quorum_subsets);CASE(canonical_order);CASE(duplicate_signer);CASE(invalid_vote_semantics);
 CASE(round_trip);CASE(signature_corruption);CASE(wrong_height_round);
 if(failures){std::cerr<<"consensus certificate wire tests: "<<failures<<" failure(s) in "<<cases<<" cases\n";return 1;}
 std::cout<<"consensus certificate wire tests: all passed ("<<cases<<" cases)\n";return 0;
}
