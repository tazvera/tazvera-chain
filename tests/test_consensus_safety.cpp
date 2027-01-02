#include "taz/consensus_safety.hpp"
#include "taz/crypto.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace taz;
namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (false)

struct Key { PrivKey seed{}; PubKey pub{}; Address address{}; };
struct TestSet { ValidatorSetManifest manifest; std::vector<Key> keys; };

TestSet make_set() {
    TestSet s;
    for (std::size_t i=0;i<kProtocol4ValidatorCount;++i) {
        Key k;
        if (!generate_keypair(k.seed,k.pub)) std::exit(2);
        k.address=address_from_pubkey(k.pub);
        s.keys.push_back(k);
    }
    std::sort(s.keys.begin(),s.keys.end(),[](const Key&a,const Key&b){return a.address<b.address;});
    for (const auto& k:s.keys) s.manifest.validators.push_back({k.address,k.pub,1});
    return s;
}
Hash32 genesis() { Hash32 h{}; h[0]=0x42; return h; }
Hash32 block(std::uint8_t n) { Hash32 h{}; h[0]=n; return h; }
VoteMessage make_vote(const TestSet&s,std::size_t i,VoteStep step,bool nil,
                      std::uint64_t height=8,std::uint32_t round=2,std::uint8_t target=0x51) {
    VoteMessage v;
    v.chain_id=std::string(CHAIN_ID); v.genesis_commitment=genesis();
    v.height=height; v.round=round; v.step=step; v.is_nil=nil;
    if(!nil) v.block_hash=block(target);
    v.timestamp_seconds=1796400000+static_cast<std::int64_t>(i);
    v.timestamp_nanos=static_cast<std::uint32_t>(i);
    v.validator_address=s.keys[i].address; v.validator_index=static_cast<std::uint32_t>(i);
    if(!sign_vote(v,s.keys[i].seed)) std::exit(2);
    return v;
}
fs::path temp_dir() {
    auto p=fs::temp_directory_path()/("taz_consensus_safety_"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(p); return p;
}
void cleanup_temp_dir(const fs::path& p) noexcept {
    try { (void)fs::remove_all(p); }
    catch (const fs::filesystem_error&) { /* Cleanup must not mask test assertions. */ }
}
DurableSafetyStore make_store(const fs::path&p,const TestSet&s) {
    return DurableSafetyStore(p.string(),std::string(CHAIN_ID),genesis(),
                              s.keys[0].address,0,s.manifest);
}

void s01_one_prevote_and_one_precommit_are_separate() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set(); auto store=make_store(p,set);
    CHECK(store.load());
    auto pv=make_vote(set,0,VoteStep::Prevote,false);
    auto pc=make_vote(set,0,VoteStep::Precommit,false);
    CHECK(store.persist_vote(pv));
    std::vector<VoteMessage> polka;
    for(std::size_t i=0;i<3;++i) polka.push_back(make_vote(set,i,VoteStep::Prevote,false));
    CHECK(store.persist_prevote_proof(polka));
    const auto first_sequence=store.record().sequence;
    CHECK(store.persist_vote(pv)); // exact retransmission is idempotent
    CHECK(store.record().sequence==first_sequence);
    CHECK(store.persist_vote(pc)); // PREVOTE then PRECOMMIT at the same H/R is valid
    CHECK(store.record().has_prevote && store.record().has_precommit);
    CHECK(store.record().prevote.block_hash==pv.block_hash);
    CHECK(store.record().precommit.block_hash==pc.block_hash);
    }
    cleanup_temp_dir(d);
}
void s02_conflicting_prevote_is_rejected_including_nil_conflict() {
    auto d=temp_dir();
    { auto set=make_set(); auto store=make_store(d/"safety.bin",set);
    CHECK(store.load());
    auto pv=make_vote(set,0,VoteStep::Prevote,false);
    CHECK(store.persist_vote(pv));
    auto other=make_vote(set,0,VoteStep::Prevote,false,8,2,0x52);
    CHECK(!store.persist_vote(other));
    auto same_target=make_vote(set,0,VoteStep::Prevote,false);
    ++same_target.timestamp_seconds;
    CHECK(sign_vote(same_target,set.keys[0].seed));
    CHECK(!store.persist_vote(same_target));
    auto nil=make_vote(set,0,VoteStep::Prevote,true);
    CHECK(!store.persist_vote(nil));
    }
    cleanup_temp_dir(d);
}
void s03_conflicting_precommit_is_rejected() {
    auto d=temp_dir();
    { auto set=make_set(); auto store=make_store(d/"safety.bin",set);
    CHECK(store.load());
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false)));
    std::vector<VoteMessage> polka;
    for(std::size_t i=0;i<3;++i) polka.push_back(make_vote(set,i,VoteStep::Prevote,false));
    CHECK(store.persist_prevote_proof(polka));
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Precommit,false)));
    auto other=make_vote(set,0,VoteStep::Precommit,false);
    ++other.timestamp_seconds;
    CHECK(sign_vote(other,set.keys[0].seed));
    CHECK(!store.persist_vote(other));
    }
    cleanup_temp_dir(d);
}
void s04_old_height_and_round_are_rejected_but_round_can_advance() {
    auto d=temp_dir();
    { auto set=make_set(); auto store=make_store(d/"safety.bin",set);
    CHECK(store.load());
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,2)));
    CHECK(!store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,1)));
    CHECK(!store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,7,9)));
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,3)));
    CHECK(!store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,2)));
    std::vector<VoteMessage> polka;
    std::vector<VoteMessage> commit;
    for(std::size_t i=0;i<3;++i) {
        polka.push_back(make_vote(set,i,VoteStep::Prevote,false,8,3));
        commit.push_back(make_vote(set,i,VoteStep::Precommit,false,8,3));
    }
    CHECK(store.persist_prevote_proof(polka));
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Precommit,false,8,3)));
    CHECK(store.mark_height_committed(commit));
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,9,0)));
    CHECK(!store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,3)));
    }
    cleanup_temp_dir(d);
}
void s05_restart_restores_both_votes_and_lock_state() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set();
    {
        auto store=make_store(p,set); CHECK(store.load());
        CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false)));
        std::vector<VoteMessage> proof;
        for(std::size_t i=0;i<3;++i) proof.push_back(make_vote(set,i,VoteStep::Prevote,false));
        CHECK(store.persist_prevote_proof(proof));
        CHECK(store.persist_vote(make_vote(set,0,VoteStep::Precommit,false)));
    }
    {
        auto restarted=make_store(p,set); CHECK(restarted.load());
        CHECK(restarted.record().has_prevote && restarted.record().has_precommit);
        CHECK(restarted.record().has_locked_block);
        CHECK(restarted.record().locked_block==block(0x51));
        ConsensusStateMachine restored(std::string(CHAIN_ID),genesis(),set.manifest,0);
        std::string restore_why;
        const auto& record = restarted.record();
        std::cerr << "s05 record: chain=" << record.chain_id
                  << " genesis=" << to_hex(record.genesis_commitment)
                  << " height=" << record.height
                  << " round=" << record.round
                  << " seq=" << record.sequence << "\\n";
        CHECK(restored.restore(record,&restore_why));
        if(!restore_why.empty()) std::cerr << "s05 restore: " << restore_why << "\\n";
        CHECK(restored.state().phase==ConsensusPhase::Precommit);
        CHECK(restored.may_precommit(block(0x51)));
        CHECK(!restarted.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,2,0x55)));
        CHECK(restarted.advance_to(8,3));
        CHECK(!restarted.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,3,0x55)));
    }
    }
    cleanup_temp_dir(d);
}
void s06_lock_cannot_change_without_a_new_valid_round_proof() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set(); auto store=make_store(p,set);
    CHECK(store.load());
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,2,0x51)));
    std::vector<VoteMessage> first;
    for(std::size_t i=0;i<3;++i) first.push_back(make_vote(set,i,VoteStep::Prevote,false,8,2,0x51));
    CHECK(store.persist_prevote_proof(first)); // lock A at round 2
    std::vector<VoteMessage> conflicting_same_round;
    for(std::size_t i=1;i<4;++i)
        conflicting_same_round.push_back(make_vote(set,i,VoteStep::Prevote,false,8,2,0x52));
    CHECK(!store.persist_prevote_proof(conflicting_same_round));

    CHECK(store.advance_to(8,3));
    CHECK(store.advance_to(8,4));
    std::vector<VoteMessage> stale;
    std::vector<VoteMessage> fresh;
    std::vector<VoteMessage> conflicting_local;
    for(std::size_t i=1;i<4;++i) {
        stale.push_back(make_vote(set,i,VoteStep::Prevote,false,8,1,0x52));
        fresh.push_back(make_vote(set,i,VoteStep::Prevote,false,8,3,0x52));
    }
    for(std::size_t i=0;i<3;++i)
        conflicting_local.push_back(make_vote(set,i,VoteStep::Prevote,false,8,3,0x52));

    CHECK(!store.persist_valid_round_proof(stale)); // valid round is older than lock round 2
    CHECK(!store.persist_valid_round_proof(conflicting_local)); // local's old vote is not retained
    CHECK(!store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,4,0x52)));
    CHECK(store.persist_valid_round_proof(fresh)); // three other validators prove B at round 3
    ConsensusStateMachine after_restart(std::string(CHAIN_ID),genesis(),set.manifest,0);
    CHECK(after_restart.restore(store.record()));
    CHECK(after_restart.state().phase==ConsensusPhase::Propose);
    CHECK(after_restart.accept_proposal(8,4,0,0,block(0x52),true,3));
    CHECK(after_restart.may_prevote(block(0x52)));
    CHECK(!after_restart.may_prevote(block(0x51)));
    CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,4,0x52)));
    std::vector<VoteMessage> current;
    for(std::size_t i=1;i<4;++i)
        current.push_back(make_vote(set,i,VoteStep::Prevote,false,8,4,0x52));
    CHECK(store.persist_prevote_proof(current)); // current polka durably moves lock A -> B
    CHECK(store.record().locked_block==block(0x52));
    CHECK(store.record().locked_round==4);
    ConsensusStateMachine restored(std::string(CHAIN_ID),genesis(),set.manifest,0);
    CHECK(restored.restore(store.record()));
    CHECK(restored.state().phase==ConsensusPhase::Precommit);
    CHECK(restored.may_precommit(block(0x52)));
    }
    cleanup_temp_dir(d);
}
void s07_truncated_or_corrupt_record_fails_closed() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set();
    { auto store=make_store(p,set); CHECK(store.load()); CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false))); }
    { std::ofstream out(p,std::ios::binary|std::ios::trunc); out << "TVSAFE"; }
    auto restarted=make_store(p,set);
    CHECK(!restarted.load());
    CHECK(!restarted.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,3)));
    }
    cleanup_temp_dir(d);
}
void s08_disk_write_failure_does_not_release_vote() {
    auto d=temp_dir();
    { auto impossible=d/"missing"/"safety.bin"; auto set=make_set();
    auto store=make_store(impossible,set); CHECK(!store.load());
    CHECK(!store.persist_vote(make_vote(set,0,VoteStep::Prevote,false)));
    CHECK(!fs::exists(impossible));
    }
    cleanup_temp_dir(d);
}
void s09_wrong_chain_or_genesis_record_is_rejected() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set();
    { auto store=make_store(p,set); CHECK(store.load()); CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false))); }
    DurableSafetyStore wrong(p.string(),"wrong-chain",genesis(),set.keys[0].address,0,set.manifest);
    CHECK(!wrong.load());
    }
    cleanup_temp_dir(d);
}

void s10_missing_record_after_prior_signing_fails_closed() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set();
    {
        auto store=make_store(p,set); CHECK(store.load());
        CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false)));
    }
    CHECK(fs::exists(p.string()+".lock"));
    fs::remove(p);
    auto restarted=make_store(p,set);
    CHECK(!restarted.load());
    CHECK(!restarted.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,3)));
    }
    cleanup_temp_dir(d);
}
void s11_two_process_instances_cannot_open_the_same_signer_record() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set();
    {
        auto first=make_store(p,set);
        auto second=make_store(p,set);
        CHECK(first.load());
        CHECK(!second.load());
    }
    }
    cleanup_temp_dir(d);
}

void sm01_propose_prevote_precommit_commit_transitions() {
    auto set=make_set(); ConsensusStateMachine sm(std::string(CHAIN_ID),genesis(),set.manifest,0);
    CHECK(sm.start_height(1));
    const auto target=block(0x61);
    CHECK(sm.accept_proposal(1,0,0,0,target,true));
    CHECK(sm.state().phase==ConsensusPhase::Prevote);
    CHECK(sm.may_prevote(target));
    auto local_prevote=make_vote(set,0,VoteStep::Prevote,false,1,0,0x61);
    CHECK(sm.observe_vote(local_prevote));
    CHECK(sm.observe_vote(local_prevote)); // exact message retransmission is idempotent
    CHECK(!sm.observe_vote(make_vote(set,0,VoteStep::Prevote,false,1,0,0x66)));
    for(std::size_t i=1;i<3;++i) CHECK(sm.observe_vote(make_vote(set,i,VoteStep::Prevote,false,1,0,0x61)));
    CHECK(sm.state().phase==ConsensusPhase::Precommit);
    CHECK(sm.state().has_locked_block && sm.state().locked_block==target);
    CHECK(sm.may_precommit(target));
    for(std::size_t i=0;i<3;++i) CHECK(sm.observe_vote(make_vote(set,i,VoteStep::Precommit,false,1,0,0x61)));
    CHECK(sm.state().phase==ConsensusPhase::Commit);
    CHECK(sm.state().has_committed_block && sm.state().committed_block==block(0x61));
    CHECK(sm.state().commit_round==0);
    CHECK(sm.start_height(2));
    CHECK(sm.state().phase==ConsensusPhase::Propose && sm.state().height==2);
}
void sm02_wrong_proposer_and_invalid_proposal_cannot_be_voted() {
    auto set=make_set(); ConsensusStateMachine sm(std::string(CHAIN_ID),genesis(),set.manifest,0);
    CHECK(sm.start_height(1));
    CHECK(!sm.accept_proposal(1,0,1,0,block(0x62),true));
    CHECK(sm.state().phase==ConsensusPhase::Propose);
    CHECK(sm.accept_proposal(1,0,0,0,block(0x62),false));
    CHECK(sm.state().phase==ConsensusPhase::Prevote);
    CHECK(!sm.may_prevote(block(0x62)));
    CHECK(sm.may_prevote_nil());
}
void sm03_timeouts_advance_only_the_current_phase() {
    auto set=make_set(); ConsensusStateMachine sm(std::string(CHAIN_ID),genesis(),set.manifest,0);
    CHECK(sm.start_height(1));
    CHECK(sm.on_timeout());
    CHECK(sm.state().phase==ConsensusPhase::Prevote && sm.may_prevote_nil());
    CHECK(!sm.on_timeout()); // no local vote has been recorded yet
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Prevote,true,1,0)));
    CHECK(sm.on_timeout());
    CHECK(sm.state().phase==ConsensusPhase::Precommit && sm.state().precommit_nil);
    CHECK(!sm.on_timeout()); // no local PRECOMMIT has been recorded yet
    for(std::size_t i=1;i<4;++i) CHECK(sm.observe_vote(make_vote(set,i,VoteStep::Prevote,false,1,0,0x65)));
    CHECK(sm.state().phase==ConsensusPhase::Precommit);
    CHECK(sm.state().precommit_nil); // late polka cannot revise an already-decided NIL PRECOMMIT
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Precommit,true,1,0)));
    CHECK(sm.on_timeout());
    CHECK(sm.state().phase==ConsensusPhase::Propose && sm.state().round==1);
    CHECK(!sm.start_height(2));
}
void sm04_current_polka_locks_and_prior_proof_controls_local_prevote() {
    auto set=make_set(); ConsensusStateMachine sm(std::string(CHAIN_ID),genesis(),set.manifest,0);
    CHECK(sm.start_height(1));
    CHECK(sm.on_timeout()); // round 0 propose timeout
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Prevote,true,1,0)));
    CHECK(sm.on_timeout());
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Precommit,true,1,0)));
    CHECK(sm.on_timeout()); // enter round 1

    CHECK(sm.accept_proposal(1,1,1,1,block(0x63),true));
    CHECK(sm.may_prevote(block(0x63)));
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Prevote,false,1,1,0x63)));
    for(std::size_t i=1;i<3;++i) CHECK(sm.observe_vote(make_vote(set,i,VoteStep::Prevote,false,1,1,0x63)));
    CHECK(sm.state().has_locked_block && sm.state().locked_block==block(0x63));
    CHECK(sm.state().locked_round==1);
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Precommit,false,1,1,0x63)));
    CHECK(sm.on_timeout()); // round 2

    CHECK(sm.accept_proposal(1,2,2,2,block(0x64),true,0));
    CHECK(sm.state().proposal_valid); // block is valid; the stale POLRound cannot unlock the old lock
    CHECK(sm.may_prevote(block(0x63)));
    CHECK(!sm.may_prevote(block(0x64)));
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Prevote,false,1,2,0x63)));
    for(std::size_t i=1;i<4;++i) CHECK(sm.observe_vote(make_vote(set,i,VoteStep::Prevote,false,1,2,0x64)));
    CHECK(sm.state().phase==ConsensusPhase::Precommit && !sm.state().precommit_nil);
    CHECK(sm.state().locked_block==block(0x64));
    CHECK(sm.state().locked_round==2);
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Precommit,false,1,2,0x64)));
    CHECK(sm.on_timeout()); // round 3

    CHECK(sm.accept_proposal(1,3,3,3,block(0x64),true,2));
    CHECK(sm.may_prevote(block(0x64)));
    CHECK(!sm.may_prevote(block(0x63)));
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Prevote,false,1,3,0x64)));
    for(std::size_t i=1;i<3;++i) CHECK(sm.observe_vote(make_vote(set,i,VoteStep::Prevote,false,1,3,0x64)));
    CHECK(sm.state().phase==ConsensusPhase::Precommit);
    CHECK(!sm.state().precommit_nil);
    CHECK(sm.state().locked_block==block(0x64));
    CHECK(sm.state().locked_round==3);
    CHECK(sm.observe_vote(make_vote(set,0,VoteStep::Precommit,false,1,3,0x64)));
}

void s12_postwrite_fault_never_releases_or_forgets_the_vote() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set();
    {
        DurableSafetyStore failing(p.string(),std::string(CHAIN_ID),genesis(),
                                   set.keys[0].address,0,set.manifest,[] { return false; });
        CHECK(failing.load());
        CHECK(!failing.persist_vote(make_vote(set,0,VoteStep::Prevote,false)));
        CHECK(!failing.loaded());
    }
    auto restarted=make_store(p,set);
    CHECK(restarted.load());
    CHECK(restarted.record().has_prevote);
    CHECK(!restarted.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,2,0x55)));
    }
    cleanup_temp_dir(d);
}

void s13_verified_commit_survives_restart_and_gates_next_height() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set();
    {
        auto store=make_store(p,set);
        CHECK(store.load());
        CHECK(store.advance_to(8,0));
        CHECK(store.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,0)));
        std::vector<VoteMessage> polka,certificate;
        for(std::size_t i=0;i<3;++i) {
            polka.push_back(make_vote(set,i,VoteStep::Prevote,false,8,0));
            certificate.push_back(make_vote(set,i,VoteStep::Precommit,false,8,0));
        }
        CHECK(store.persist_prevote_proof(polka));
        CHECK(store.persist_vote(make_vote(set,0,VoteStep::Precommit,false,8,0)));
        CHECK(!store.advance_to(9,0)); // height cannot advance before a verified commit
        CHECK(store.mark_height_committed(certificate));
        CHECK(store.record().height_committed);
    }
    {
        auto restarted=make_store(p,set);
        CHECK(restarted.load());
        CHECK(restarted.record().height_committed);
        CHECK(restarted.record().committed_block==block(0x51));
        ConsensusStateMachine restored(std::string(CHAIN_ID),genesis(),set.manifest,0);
        std::string restore_why;
        const auto& record = restarted.record();
        std::cerr << "s13 record: chain=" << record.chain_id
                  << " genesis=" << to_hex(record.genesis_commitment)
                  << " height=" << record.height
                  << " round=" << record.round
                  << " seq=" << record.sequence << "\\n";
        CHECK(restored.restore(record,&restore_why));
        if(!restore_why.empty()) std::cerr << "s13 restore: " << restore_why << "\\n";
        CHECK(restored.state().phase==ConsensusPhase::Commit);
        CHECK(restored.state().has_committed_block && restored.state().committed_block==block(0x51));
        CHECK(restored.state().commit_round==0);
        CHECK(restored.start_height(9));
        CHECK(restarted.advance_to(9,0));
        CHECK(restarted.record().height==9);
        CHECK(!restarted.record().height_committed);
        CHECK(!restarted.persist_vote(make_vote(set,0,VoteStep::Prevote,false,8,0)));
    }
    }
    cleanup_temp_dir(d);
}
// A commit certificate whose round the record has already moved past must still be accepted when it
// carries this validator's own vote. The node timed out of round 2 while that round's certificate was
// in flight; advance_to(8,3) moved the record on and forgot round 2's votes, so the local vote in the
// certificate can no longer be compared against a stored precommit. Treating that as "untracked" and
// demanding three external votes refused a valid 3-of-4 quorum (local vote + two others), set the
// runtime's stopped flag, and froze the node - the store-freeze stall the slice-8 fault tests hit.
void s14_older_round_commit_certificate_with_local_vote_is_accepted() {
    auto d=temp_dir();
    { auto p=d/"safety.bin"; auto set=make_set(); auto store=make_store(p,set);
      CHECK(store.load());
      CHECK(store.advance_to(8,2));
      CHECK(store.advance_to(8,3));                 // the record is now past the certificate's round
      std::vector<VoteMessage> certificate;
      for(std::size_t i=0;i<3;++i)                  // validator 0 is the local validator: local vote + two externals
          certificate.push_back(make_vote(set,i,VoteStep::Precommit,false,8,2));
      CHECK(store.mark_height_committed(certificate));
      CHECK(store.record().height_committed);
      CHECK(store.record().commit_round==2);
      CHECK(store.record().committed_block==block(0x51));
    }
    cleanup_temp_dir(d);
}
} // namespace

int main() {
    s01_one_prevote_and_one_precommit_are_separate();
    s02_conflicting_prevote_is_rejected_including_nil_conflict();
    s03_conflicting_precommit_is_rejected();
    s04_old_height_and_round_are_rejected_but_round_can_advance();
    s05_restart_restores_both_votes_and_lock_state();
    s06_lock_cannot_change_without_a_new_valid_round_proof();
    s07_truncated_or_corrupt_record_fails_closed();
    s08_disk_write_failure_does_not_release_vote();
    s09_wrong_chain_or_genesis_record_is_rejected();
    s10_missing_record_after_prior_signing_fails_closed();
    s11_two_process_instances_cannot_open_the_same_signer_record();
    s12_postwrite_fault_never_releases_or_forgets_the_vote();
    s13_verified_commit_survives_restart_and_gates_next_height();
    s14_older_round_commit_certificate_with_local_vote_is_accepted();
    sm01_propose_prevote_precommit_commit_transitions();
    sm02_wrong_proposer_and_invalid_proposal_cannot_be_voted();
    sm03_timeouts_advance_only_the_current_phase();
    sm04_current_polka_locks_and_prior_proof_controls_local_prevote();
    if(failures==0){std::cout<<"consensus safety tests: all passed (18 cases)\n";return 0;}
    std::cerr<<"consensus safety tests: "<<failures<<" failure(s)\n";return 1;
}
