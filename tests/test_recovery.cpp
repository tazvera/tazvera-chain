#include "taz/chain.hpp"
#include "taz/crypto.hpp"
#include "taz/export.hpp"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
using namespace taz;
static int failures = 0;
#define CHECK(x) do { if(!(x)){ std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while(0)

struct Key { PrivKey sk{}; PubKey pk{}; Address addr{}; };
static Key new_key() { Key k; CHECK(generate_keypair(k.sk, k.pk)); k.addr = address_from_pubkey(k.pk); return k; }
static void resign(Transaction& tx, const Key& k) { CHECK(sign(k.sk, tx.signable_bytes(), tx.signature)); }
static Transaction base(const Key& f, std::uint64_t nonce) { Transaction tx; tx.from = f.addr; tx.nonce = nonce; tx.pubkey = f.pk; return tx; }
static Transaction transfer(const Key& f, const Address& to, Amount a, std::uint64_t n) {
    Transaction tx = base(f, n); tx.to = to; tx.amount = a; resign(tx, f); return tx;
}
static Transaction safety(const Key& f, Amount limit, Amount thr, std::uint64_t hold, std::uint64_t n) {
    Transaction tx = base(f, n); tx.kind = TxKind::SetSafety; tx.daily_limit = limit; tx.hold_threshold = thr; tx.hold_blocks = hold; resign(tx, f); return tx;
}
static Transaction cancel_held(const Key& f, const Hash32& ref, std::uint64_t n) {
    Transaction tx = base(f, n); tx.kind = TxKind::CancelHeld; tx.ref = ref; resign(tx, f); return tx;
}
static Transaction setg_raw(const Key& f, std::vector<Address> list, std::uint64_t thr, std::uint64_t n) {
    Transaction tx = base(f, n); tx.kind = TxKind::SetGuardians; tx.guardians = std::move(list); tx.guardian_threshold = thr; resign(tx, f); return tx;
}
static Transaction setg(const Key& f, std::vector<Address> list, std::uint64_t thr, std::uint64_t n) {
    std::sort(list.begin(), list.end()); return setg_raw(f, std::move(list), thr, n);
}
static Transaction vote(const Key& g, const Address& who, const Address& new_owner, std::uint64_t n) {
    Transaction tx = base(g, n); tx.kind = TxKind::RecoveryVote; tx.to = who; tx.new_owner = new_owner; resign(tx, g); return tx;
}
static Transaction setg_veto(const Key& f, std::vector<Address> list, std::uint64_t thr, const Address& veto, std::uint64_t n) {
    std::sort(list.begin(), list.end()); Transaction tx = base(f, n); tx.kind = TxKind::SetGuardians; tx.guardians = std::move(list); tx.guardian_threshold = thr; tx.veto = veto; resign(tx, f); return tx;
}
static Transaction accept_veto(const Key& v, const Address& account, std::uint64_t n) {
    Transaction tx = base(v, n); tx.kind = TxKind::AcceptVeto; tx.to = account; resign(tx, v); return tx;
}
static Transaction vcancel(const Key& veto, const Address& account, std::uint64_t n) {
    Transaction tx = base(veto, n); tx.kind = TxKind::RecoveryCancel; tx.to = account; resign(tx, veto); return tx;
}
static Transaction rcancel(const Key& f, std::uint64_t n) {
    Transaction tx = base(f, n); tx.kind = TxKind::RecoveryCancel; resign(tx, f); return tx;
}
static std::int64_t g_ts = 10;
static bool put(Chain& c, std::vector<Transaction> txs) { return c.append_block(txs, g_ts++).ok; }
static void empty_until(Chain& c, std::uint64_t height) { while (c.height() < height) CHECK(put(c, {})); }
static std::uint64_t nx(const Chain& c, const Key& k) { return c.state().nonce(k.addr); }
static void conserved(const Chain& c, Amount total) {
    CHECK(c.state().circulating() + c.state().held_total() + c.state().burned_total() == total);
}
static constexpr Amount F = FEE_TRANSFER_V1;
static constexpr Amount BIG = 100000000;
static constexpr Amount FUND = 2000000;
static constexpr Amount GENESIS_G0 = 5000000;

// o = the account whose key is lost, g[0..2] = trusted people, n = the new key, x = a stranger
struct World {
    Key o = new_key(), g[3] = {new_key(), new_key(), new_key()}, n = new_key(), x = new_key(), y = new_key();
    Chain c;
    Amount total = BIG + GENESIS_G0;
    explicit World(std::uint64_t threshold, bool with_guardians = true) {
        CHECK(c.init_genesis(o.addr, BIG, g[0].addr, GENESIS_G0));
        CHECK(put(c, {transfer(o, g[1].addr, FUND, 0), transfer(o, g[2].addr, FUND, 1), transfer(o, x.addr, FUND, 2), transfer(o, y.addr, FUND, 3)}));
        if (with_guardians) CHECK(put(c, {setg(o, {g[0].addr, g[1].addr, g[2].addr}, threshold, 4)}));
    }
};

static void test_shape_rules() {
    World w(2);
    Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0];
    auto bad = [&](Transaction tx, const Key& signer) { resign(tx, signer); return !c.append_block({tx}, g_ts++).ok; };
    const std::uint64_t on = nx(c, o); // = 5
    std::vector<Address> six; for (std::uint8_t i = 1; i <= 6; ++i) { Address a{}; a[0] = i; six.push_back(a); }
    Address a1{}, a2{}, a3{}; a1[0] = 1; a2[0] = 2; a3[0] = 3;
    CHECK(bad(setg_raw(o, {a2, a1}, 1, on), o));                    // not sorted
    CHECK(bad(setg_raw(o, {a1, a1}, 1, on), o));                    // duplicate
    CHECK(bad(setg_raw(o, {a1, o.addr}, 1, on), o));                // own address (sorted or not, never allowed)
    CHECK(bad(setg_raw(o, {Address{}, a1}, 1, on), o));             // empty address
    CHECK(bad(setg_raw(o, six, 3, on), o));                         // more than MAX_GUARDIANS
    CHECK(bad(setg_raw(o, {a1, a2}, 0, on), o));                    // threshold zero
    CHECK(bad(setg_raw(o, {a1, a2}, 3, on), o));                    // threshold above the number of guardians
    CHECK(bad(setg_raw(o, {}, 1, on), o));                          // threshold without guardians
    { auto t = setg_raw(o, {a1, a2}, 1, on); t.amount = 5; CHECK(bad(t, o)); }
    { auto t = setg_raw(o, {a1, a2}, 1, on); t.to = a3; CHECK(bad(t, o)); }
    { auto t = setg_raw(o, {a1, a2}, 1, on); t.new_owner = a3; CHECK(bad(t, o)); }
    { auto t = setg_raw(o, {a1, a2}, 1, on); t.ref[0] = 1; CHECK(bad(t, o)); }
    { auto t = setg_raw(o, {a1, a2}, 1, on); t.hold_blocks = 1; CHECK(bad(t, o)); }
    { auto t = setg_raw(o, {a1, a2}, 1, on); t.fee = 0; CHECK(bad(t, o)); }
    { auto t = setg_raw(o, {a1, a2}, 1, on); t.guardian_threshold = 2; CHECK(!c.append_block({t}, g_ts++).ok); } // signed for 1, changed to 2
    CHECK(bad(vote(g0, Address{}, w.n.addr, nx(c, g0)), g0));       // no account named
    CHECK(bad(vote(g0, g0.addr, w.n.addr, nx(c, g0)), g0));         // own account
    CHECK(bad(vote(g0, o.addr, Address{}, nx(c, g0)), g0));         // no new address
    CHECK(bad(vote(g0, o.addr, o.addr, nx(c, g0)), g0));            // new address equals old
    { auto t = vote(g0, o.addr, w.n.addr, nx(c, g0)); t.amount = 1; CHECK(bad(t, g0)); }
    { auto t = vote(g0, o.addr, w.n.addr, nx(c, g0)); t.guardians = {a1}; t.guardian_threshold = 1; CHECK(bad(t, g0)); }
    { auto t = vote(g0, o.addr, w.n.addr, nx(c, g0)); t.ref[1] = 1; CHECK(bad(t, g0)); }
    { auto t = vote(g0, o.addr, w.n.addr, nx(c, g0)); t.daily_limit = 1; CHECK(bad(t, g0)); }
    { auto t = rcancel(o, on); t.new_owner = a1; CHECK(bad(t, o)); }
    { auto t = rcancel(o, on); t.to = a1; CHECK(bad(t, o)); }
    { auto t = rcancel(o, on); t.guardians = {a1}; t.guardian_threshold = 1; CHECK(bad(t, o)); }
    { auto t = transfer(o, w.x.addr, 5, on); t.new_owner = a1; CHECK(bad(t, o)); }          // guardian fields inside old kinds
    { auto t = transfer(o, w.x.addr, 5, on); t.guardians = {a1}; CHECK(bad(t, o)); }
    { auto t = safety(o, 0, 0, 0, on); t.guardian_threshold = 1; CHECK(bad(t, o)); }
    { auto t = cancel_held(o, Hash32{}, on); t.new_owner = a1; CHECK(bad(t, o)); }
    CHECK(nx(c, o) == on); // nothing above changed anything
    // control cases: the correct forms are accepted, so the rejections above were about the defects
    CHECK(put(c, {setg(o, {a1, a2}, 1, on)}));                       // (a change: it waits, but it is a valid transaction)
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0))}));
    CHECK(put(c, {rcancel(o, on + 1)}));
}

static void test_happy_path() {
    World w(2); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &g1 = w.g[1], &g2 = w.g[2];
    CHECK(c.state().find(o.addr)->guardians.list.size() == 3 && c.state().find(o.addr)->guardians.threshold == 2);
    // a stranger and an account without guardians
    CHECK(!put(c, {vote(w.x, o.addr, w.n.addr, nx(c, w.x))}));
    CHECK(!put(c, {vote(g0, w.x.addr, w.n.addr, nx(c, g0))}));
    CHECK(!put(c, {vote(g0, g0.addr, w.n.addr, nx(c, g0))}));
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0))}));
    CHECK(!c.state().find(o.addr)->recovery.active && c.state().find(o.addr)->votes.size() == 1);
    CHECK(put(c, {vote(g1, o.addr, w.y.addr, nx(c, g1))}));          // a different new address: no agreement
    CHECK(!c.state().find(o.addr)->recovery.active && c.state().find(o.addr)->votes.size() == 2);
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0))}));          // the same guardian again does not count twice
    CHECK(!c.state().find(o.addr)->recovery.active && c.state().find(o.addr)->votes.size() == 2);
    CHECK(put(c, {vote(g1, o.addr, w.n.addr, nx(c, g1))}));          // g1 changes his mind: now two agree
    const std::uint64_t h = c.height();
    const Account* oa = c.state().find(o.addr);
    CHECK(oa->recovery.active && oa->recovery.target == w.n.addr && oa->recovery.ready_height == h + RECOVERY_DELAY_BLOCKS);
    CHECK(oa->votes.empty());
    // while it waits: nothing else may start, nothing changes hands
    CHECK(!put(c, {vote(g2, o.addr, w.y.addr, nx(c, g2))}));
    CHECK(!put(c, {setg(o, {g0.addr, g1.addr}, 1, nx(c, o))}));
    const Amount before = c.state().balance(o.addr);
    CHECK(before > 0);
    empty_until(c, h + RECOVERY_DELAY_BLOCKS - 1);
    CHECK(c.state().balance(o.addr) == before && c.state().balance(w.n.addr) == 0); // one block early: nothing yet
    empty_until(c, h + RECOVERY_DELAY_BLOCKS);
    CHECK(c.state().balance(o.addr) == 0 && c.state().balance(w.n.addr) == before);
    oa = c.state().find(o.addr);
    CHECK(oa && !oa->recovery.active && oa->guardians.is_default() && oa->votes.empty()); // retired key: no guardians left
    CHECK(oa->nonce == 5);                                           // nonce is kept, so old signatures stay useless
    conserved(c, w.total);
    // the new key works; the old key has nothing left
    CHECK(put(c, {transfer(w.n, w.x.addr, 1000, 0)}));
    CHECK(!put(c, {transfer(o, w.x.addr, 1000, nx(c, o))}));
    // a second recovery is impossible without new guardians
    CHECK(!put(c, {vote(g0, o.addr, w.y.addr, nx(c, g0))}));
    conserved(c, w.total);
}

static void test_single_guardian_and_all_guardians() {
    { World w(1); Chain& c = w.c; // one vote is enough
      CHECK(put(c, {vote(w.g[2], w.o.addr, w.n.addr, nx(c, w.g[2]))}));
      CHECK(c.state().find(w.o.addr)->recovery.active); }
    { World w(3); Chain& c = w.c; // all three are needed
      CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, 0 + nx(c, w.g[0]))}));
      CHECK(put(c, {vote(w.g[1], w.o.addr, w.n.addr, nx(c, w.g[1]))}));
      CHECK(!c.state().find(w.o.addr)->recovery.active);
      CHECK(put(c, {vote(w.g[2], w.o.addr, w.n.addr, nx(c, w.g[2]))}));
      CHECK(c.state().find(w.o.addr)->recovery.active); }
    { World w(2); Chain& c = w.c; // two votes in the same block count; order inside the block is fine
      CHECK(put(c, {vote(w.g[2], w.o.addr, w.n.addr, nx(c, w.g[2])), vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0]))}));
      CHECK(c.state().find(w.o.addr)->recovery.active);
      // a third vote in the same block, after agreement, makes the whole block invalid
      World v(2); Chain& d = v.c;
      CHECK(!put(d, {vote(v.g[2], v.o.addr, v.n.addr, nx(d, v.g[2])), vote(v.g[0], v.o.addr, v.n.addr, nx(d, v.g[0])), vote(v.g[1], v.o.addr, v.n.addr, nx(d, v.g[1]))}));
      CHECK(!d.state().find(v.o.addr)->recovery.active && d.state().find(v.o.addr)->votes.empty()); }
}

static void test_owner_cancel() {
    World w(2); Chain& c = w.c;
    CHECK(!put(c, {rcancel(w.o, nx(c, w.o))}));                      // nothing to cancel
    CHECK(!put(c, {rcancel(w.x, nx(c, w.x))}));                      // a stranger has nothing to cancel either
    CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0]))}));
    CHECK(!put(c, {rcancel(w.g[0], nx(c, w.g[0]))}));                // a guardian cannot cancel (he has no recovery of his own)
    CHECK(put(c, {rcancel(w.o, nx(c, w.o))}));                       // owner clears even a partial vote
    CHECK(c.state().find(w.o.addr)->votes.empty());
    CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0]))}));
    CHECK(put(c, {vote(w.g[1], w.o.addr, w.n.addr, nx(c, w.g[1]))}));
    const std::uint64_t ready = c.state().find(w.o.addr)->recovery.ready_height;
    CHECK(c.state().find(w.o.addr)->recovery.active);
    const Amount before = c.state().balance(w.o.addr);
    CHECK(put(c, {rcancel(w.o, nx(c, w.o))}));                       // the owner is back and stops it
    CHECK(!c.state().find(w.o.addr)->recovery.active);
    empty_until(c, ready + 5);
    CHECK(c.state().balance(w.o.addr) == before - F && c.state().balance(w.n.addr) == 0); // funds never moved (minus the cancel fee)
    CHECK(!c.state().find(w.o.addr)->guardians.is_default());        // guardians stay
    // the guardians can try again, and this time nobody stops it
    CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0]))}));
    CHECK(put(c, {vote(w.g[1], w.o.addr, w.n.addr, nx(c, w.g[1]))}));
    empty_until(c, c.state().find(w.o.addr)->recovery.ready_height);
    CHECK(c.state().balance(w.o.addr) == 0 && c.state().balance(w.n.addr) == before - F);
    conserved(c, w.total);
}

static void test_guardian_changes_are_delayed() {
    World w(2); Chain& c = w.c;
    const Key &o = w.o, &g0 = w.g[0], &g1 = w.g[1];
    // changing the list waits, like loosening the safety rules
    CHECK(put(c, {setg(o, {g0.addr, w.x.addr}, 1, nx(c, o))}));
    const std::uint64_t ready = c.height() + SAFETY_DELAY_BLOCKS;
    const Account* oa = c.state().find(o.addr);
    CHECK(oa->pending_guardians.active && oa->pending_guardians.ready_height == ready);
    CHECK(oa->guardians.list.size() == 3 && oa->guardians.threshold == 2);
    CHECK(!put(c, {vote(w.x, o.addr, w.n.addr, nx(c, w.x))}));        // the new helper does not count yet
    // sending the current list again cancels the waiting change
    CHECK(put(c, {setg(o, {g0.addr, g1.addr, w.g[2].addr}, 2, nx(c, o))}));
    CHECK(!c.state().find(o.addr)->pending_guardians.active);
    // removing all guardians also waits
    CHECK(put(c, {setg(o, {}, 0, nx(c, o))}));
    CHECK(c.state().find(o.addr)->pending_guardians.active && c.state().find(o.addr)->guardians.list.size() == 3);
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0))}));            // so the old guardians still work meanwhile
    const std::uint64_t ready2 = c.state().find(o.addr)->pending_guardians.ready_height;
    empty_until(c, ready2 - 1);
    CHECK(c.state().find(o.addr)->guardians.list.size() == 3 && c.state().find(o.addr)->votes.size() == 1);
    empty_until(c, ready2);
    CHECK(c.state().find(o.addr)->guardians.is_default() && c.state().find(o.addr)->votes.empty()); // votes belonged to the old list
    CHECK(!put(c, {vote(g1, o.addr, w.n.addr, nx(c, g1))}));
    CHECK(ready2 > ready);
}

// The thief scenario: a stolen key swaps in the thief's helpers, but the real guardians were already
// voting and their recovery finishes first (RECOVERY_DELAY_BLOCKS < SAFETY_DELAY_BLOCKS).
static void test_thief_cannot_outrun_guardians() {
    static_assert(RECOVERY_DELAY_BLOCKS < SAFETY_DELAY_BLOCKS);
    World w(2); Chain& c = w.c;
    CHECK(put(c, {setg(w.o, {w.x.addr}, 1, nx(c, w.o))}));            // thief names himself (waits)
    CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0]))}));
    CHECK(put(c, {vote(w.g[1], w.o.addr, w.n.addr, nx(c, w.g[1]))}));
    const std::uint64_t swap_ready = c.state().find(w.o.addr)->pending_guardians.ready_height;
    const std::uint64_t rec_ready = c.state().find(w.o.addr)->recovery.ready_height;
    CHECK(rec_ready < swap_ready);
    const Amount before = c.state().balance(w.o.addr);
    empty_until(c, rec_ready);
    CHECK(c.state().balance(w.n.addr) == before && c.state().balance(w.o.addr) == 0);
    CHECK(!c.state().find(w.o.addr)->pending_guardians.active);       // the thief's swap died with the old key
    empty_until(c, swap_ready + 2);
    CHECK(c.state().find(w.o.addr)->guardians.is_default());
    conserved(c, w.total);
}

// begin_block can hit a state that a conserving chain never reaches (new address that cannot hold the funds),
// so this is tested on State directly.
static void test_overflow_and_empty_edges() {
    constexpr Amount MAXA = std::numeric_limits<Amount>::max();
    Key o = new_key(), g0 = new_key(), g1 = new_key(), n = new_key();
    auto fresh = [&](Amount ob, Amount nb) {
        State s; s.set_balance(o.addr, ob); s.set_balance(g0.addr, 100000); s.set_balance(g1.addr, 100000); if (nb) s.set_balance(n.addr, nb);
        CHECK(s.apply(setg(o, {g0.addr, g1.addr}, 2, 0), 1).ok);
        CHECK(s.apply(vote(g0, o.addr, n.addr, 0), 2).ok); CHECK(s.apply(vote(g1, o.addr, n.addr, 0), 3).ok);
        return s;
    };
    {   // the new address cannot hold the funds: nothing moves, the recovery ends, the guardians stay
        State s = fresh(100000000, MAXA - 5);
        const auto ev = s.begin_block(3 + RECOVERY_DELAY_BLOCKS);
        CHECK(ev.recoveries.size() == 1 && !ev.recoveries[0].moved && ev.recoveries[0].amount == 100000000 - F);
        CHECK(s.balance(n.addr) == MAXA - 5 && s.balance(o.addr) == 100000000 - F);
        CHECK(!s.find(o.addr)->recovery.active && s.find(o.addr)->guardians.list.size() == 2);
    }
    {   // an empty account is recovered: nothing is stored for the new address (canonical state)
        State s = fresh(F, 0);
        const std::size_t accounts = s.account_count();
        const auto ev = s.begin_block(3 + RECOVERY_DELAY_BLOCKS);
        CHECK(ev.recoveries.size() == 1 && ev.recoveries[0].moved && ev.recoveries[0].amount == 0);
        CHECK(s.find(n.addr) == nullptr && s.account_count() == accounts);
        CHECK(s.find(o.addr)->guardians.is_default());
    }
    {   // not due yet / exactly due
        State s = fresh(5000000, 0);
        CHECK(s.begin_block(3 + RECOVERY_DELAY_BLOCKS - 1).recoveries.empty());
        CHECK(s.begin_block(3 + RECOVERY_DELAY_BLOCKS).recoveries.size() == 1);
        CHECK(s.begin_block(3 + RECOVERY_DELAY_BLOCKS + 1).recoveries.empty()); // and only once
    }
    {   // the same State rebuilt twice has the same root (determinism)
        CHECK(fresh(5000000, 0).state_root() == fresh(5000000, 0).state_root());
    }
}

static void test_held_funds_and_statements() {
    World w(2); Chain& c = w.c;
    CHECK(put(c, {safety(w.o, 0, 500000, 20, nx(c, w.o))}));
    CHECK(put(c, {transfer(w.o, w.x.addr, 600000, nx(c, w.o))}));       // held for 20 blocks
    CHECK(c.state().held_total() == 600000);
    CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0]))}));
    CHECK(put(c, {vote(w.g[1], w.o.addr, w.n.addr, nx(c, w.g[1]))}));
    const std::uint64_t ready = c.state().find(w.o.addr)->recovery.ready_height;
    const Amount xb = c.state().balance(w.x.addr);
    empty_until(c, ready - 1);
    CHECK(c.state().held().empty() && c.state().balance(w.x.addr) == xb + 600000); // the hold was released long before
    const Amount before = c.state().balance(w.o.addr);
    empty_until(c, ready);
    CHECK(c.state().balance(w.n.addr) == before && c.state().balance(w.o.addr) == 0);
    conserved(c, w.total);
    // statements agree with the real state for everybody
    for (const Address& who : {w.o.addr, w.n.addr, w.x.addr, w.y.addr, w.g[0].addr, w.g[1].addr, w.g[2].addr, Address{9}}) {
        const auto s = wallet_statement(c, who);
        CHECK(s.balance == c.state().balance(who)); CHECK(s.nonce == c.state().nonce(who));
    }
    const auto so = wallet_statement(c, w.o.addr), sn = wallet_statement(c, w.n.addr), sg = wallet_statement(c, w.g[0].addr);
    CHECK(so.recovered_out == before && so.recovered_in == 0 && so.entries.back().kind == EntryKind::RecoveryMoved);
    CHECK(so.entries.back().counterparty == w.n.addr && so.entries.back().height == ready);
    CHECK(sn.recovered_in == before && sn.entries.size() == 1 && sn.entries[0].kind == EntryKind::RecoveryArrived);
    CHECK(sn.entries[0].counterparty == w.o.addr);
    bool saw_vote = false, saw_set = false;
    for (const auto& e : sg.entries) if (e.kind == EntryKind::RecoveryVoted) { saw_vote = true; CHECK(e.counterparty == w.o.addr && e.fee == F); }
    for (const auto& e : so.entries) if (e.kind == EntryKind::GuardiansChanged) saw_set = true;
    CHECK(saw_vote && saw_set);
    // fees: the owner paid for 3 transfers' worth of setup + setg + safety + transfer; the statement counts them all
    CHECK(so.total_fees == 7 * F);
    // a cancelled recovery shows up for the owner
    World v(2); CHECK(put(v.c, {vote(v.g[0], v.o.addr, v.n.addr, nx(v.c, v.g[0]))})); CHECK(put(v.c, {rcancel(v.o, nx(v.c, v.o))}));
    CHECK(wallet_statement(v.c, v.o.addr).entries.back().kind == EntryKind::RecoveryCancelled);
}

static void test_state_roots_and_export() {
    World a(2);
    CHECK(to_json(a.c).find("tazvera-chain-export-v4") != std::string::npos);
    World p(2, false); CHECK(to_json(p.c).find("tazvera-chain-export-v1") != std::string::npos); // no guardians used => still v1
    CHECK(put(p.c, {safety(p.o, 0, 0, 0, nx(p.c, p.o))})); CHECK(to_json(p.c).find("tazvera-chain-export-v2") != std::string::npos);
    // different guardian data => different roots
    World x(2);
    State s1, s2; s1.set_balance(x.o.addr, 5000000); s2.set_balance(x.o.addr, 5000000);
    for (State* s : {&s1, &s2}) { s->set_balance(x.g[0].addr, 100000); s->set_balance(x.g[1].addr, 100000); }
    CHECK(s1.state_root() == s2.state_root());
    CHECK(s1.apply(setg(x.o, {x.g[0].addr, x.g[1].addr}, 1, 0), 1).ok); CHECK(s2.apply(setg(x.o, {x.g[0].addr, x.g[1].addr}, 2, 0), 1).ok);
    CHECK(s1.state_root() != s2.state_root());                           // the threshold is part of the root
    State s3 = s1; CHECK(s3.state_root() == s1.state_root());
    CHECK(s3.apply(vote(x.g[0], x.o.addr, x.n.addr, 0), 2).ok);
    CHECK(s3.state_root() != s1.state_root());                           // a vote (or a scheduled recovery) is part of the root
    State s4 = s1; CHECK(s4.apply(vote(x.g[0], x.o.addr, x.y.addr, 0), 2).ok);
    CHECK(s3.state_root() != s4.state_root());                           // and so is WHICH new address was voted for
    // large numbers stay exact in the JSON
    CHECK(to_json(a.c).find("\"guardian_threshold\": \"2\"") != std::string::npos);
}


// A signature must cover every field that changes what the transaction does (found by mutation testing).
static void test_signatures_cover_fields() {
    World w(2); Chain& c = w.c; const Key& g0 = w.g[0];
    auto rejected = [&](Transaction tx) { return !c.append_block({tx}, g_ts++).ok; };
    { auto t = vote(g0, w.o.addr, w.n.addr, nx(c, g0)); t.new_owner = w.y.addr; CHECK(rejected(t)); }        // new address changed after signing
    { auto t = vote(g0, w.o.addr, w.n.addr, nx(c, g0)); t.to = w.x.addr; CHECK(rejected(t)); }               // account changed after signing
    { auto t = vote(g0, w.o.addr, w.n.addr, nx(c, g0)); t.nonce += 1; CHECK(rejected(t)); }
    { auto t = setg(w.o, {w.g[0].addr, w.g[1].addr}, 1, nx(c, w.o)); t.guardians[1] = w.x.addr; CHECK(rejected(t)); }
    { auto t = setg(w.o, {w.g[0].addr, w.g[1].addr}, 1, nx(c, w.o)); t.guardian_threshold = 2; CHECK(rejected(t)); }
    { auto t = rcancel(w.o, nx(c, w.o)); t.nonce += 1; CHECK(rejected(t)); }
    CHECK(put(c, {vote(g0, w.o.addr, w.n.addr, nx(c, g0))}));                                              // control: the untouched forms work
    // different kinds have different signatures even over the same fields
    auto a = vote(g0, w.o.addr, w.n.addr, nx(c, g0)); auto b = rcancel(g0, nx(c, g0));
    CHECK(a.signable_bytes() != b.signable_bytes());
}

// Two recoveries that come due in the same block are carried out in a fixed order: ascending address.
static void test_same_block_order_is_fixed() {
    Key a = new_key(), b = new_key(), g = new_key(), r = new_key();
    Key p = a, q = b; if (q.addr < p.addr) std::swap(p, q); // p has the smaller address
    State s; s.set_balance(p.addr, 3000000); s.set_balance(q.addr, 5000000); s.set_balance(g.addr, 1000000);
    CHECK(s.apply(setg(p, {g.addr}, 1, 0), 1).ok); CHECK(s.apply(setg(q, {g.addr}, 1, 0), 1).ok);
    CHECK(s.apply(vote(g, p.addr, q.addr, 0), 2).ok);   // p's funds go to q
    CHECK(s.apply(vote(g, q.addr, r.addr, 1), 2).ok);   // q's funds go to r
    const Amount pb = s.balance(p.addr), qb = s.balance(q.addr);
    const auto ev = s.begin_block(2 + RECOVERY_DELAY_BLOCKS);
    CHECK(ev.recoveries.size() == 2 && ev.recoveries[0].from == p.addr && ev.recoveries[1].from == q.addr);
    CHECK(s.balance(r.addr) == pb + qb && s.balance(q.addr) == 0 && s.balance(p.addr) == 0); // p first, so q forwards both
}

static void test_root_covers_recovery_data() {
    Key o = new_key(), g0 = new_key(), g1 = new_key(), n = new_key(), m = new_key();
    auto base_state = [&] { State s; s.set_balance(o.addr, 5000000); s.set_balance(g0.addr, 1000000); s.set_balance(g1.addr, 1000000);
        CHECK(s.apply(setg(o, {g0.addr, g1.addr}, 2, 0), 1).ok); return s; };
    { State s1 = base_state(), s2 = base_state(); // same votes at different heights => scheduled at different heights
      CHECK(s1.apply(vote(g0, o.addr, n.addr, 0), 2).ok); CHECK(s1.apply(vote(g1, o.addr, n.addr, 0), 3).ok);
      CHECK(s2.apply(vote(g0, o.addr, n.addr, 0), 2).ok); CHECK(s2.apply(vote(g1, o.addr, n.addr, 0), 4).ok);
      CHECK(s1.state_root() != s2.state_root()); }
    { State s1 = base_state(), s2 = base_state(); // an unfinished vote for different new addresses
      CHECK(s1.apply(vote(g0, o.addr, n.addr, 0), 2).ok); CHECK(s2.apply(vote(g0, o.addr, m.addr, 0), 2).ok);
      CHECK(s1.state_root() != s2.state_root()); }
    { State s1 = base_state(), s2 = base_state(); // a waiting change of the guardian list
      CHECK(s1.apply(setg(o, {g0.addr}, 1, 1), 2).ok); CHECK(s2.apply(setg(o, {g1.addr}, 1, 1), 2).ok);
      CHECK(s1.state_root() != s2.state_root()); }
}


// The veto key: when set, ONLY it may cancel a recovery, so a thief holding the account's everyday key cannot block the guardians.
static void test_veto_key() {
    World w(2, false); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &g1 = w.g[1];
    Key v = new_key();
    const std::vector<Address> three{g0.addr, g1.addr, w.g[2].addr};
    CHECK(put(c, {transfer(o, v.addr, 1000000, nx(c, o))}));
    auto bad = [&](Transaction tx, const Key& signer) { resign(tx, signer); return !c.append_block({tx}, g_ts++).ok; };
    const std::uint64_t on = nx(c, o);
    // shape rules for the veto field
    { auto t = setg_veto(o, three, 2, o.addr, on); CHECK(bad(t, o)); }                       // veto = the account itself
    { auto t = setg_veto(o, three, 2, g0.addr, on); CHECK(bad(t, o)); }                      // veto is also a guardian
    { auto t = setg_veto(o, {}, 0, v.addr, on); CHECK(bad(t, o)); }                          // veto without guardians
    { auto t = transfer(o, w.x.addr, 5, on); t.veto = v.addr; CHECK(bad(t, o)); }            // veto field inside other kinds
    { auto t = safety(o, 0, 0, 0, on); t.veto = v.addr; CHECK(bad(t, o)); }
    { auto t = vote(g0, o.addr, w.n.addr, nx(c, g0)); t.veto = v.addr; CHECK(bad(t, g0)); }
    { auto t = rcancel(o, on); t.veto = v.addr; CHECK(bad(t, o)); }
    { auto t = vcancel(v, v.addr, nx(c, v)); CHECK(bad(t, v)); }                             // naming yourself: use the empty form
    { auto t = vcancel(v, o.addr, nx(c, v)); t.amount = 1; CHECK(bad(t, v)); }
    CHECK(put(c, {setg_veto(o, three, 2, v.addr, on)}));                                      // control
    CHECK(put(c, {accept_veto(v, o.addr, nx(c, v))}));
    CHECK(c.state().find(o.addr)->guardians.veto == v.addr);
    // a signature covers the veto address and the account named in a veto cancel
    { auto t = setg_veto(o, three, 2, v.addr, on + 1); t.veto = w.x.addr; CHECK(!c.append_block({t}, g_ts++).ok); }
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0)), vote(g1, o.addr, w.n.addr, nx(c, g1))}));
    const std::uint64_t ready = c.state().find(o.addr)->recovery.ready_height;
    CHECK(c.state().find(o.addr)->recovery.active);
    // the owner's own key (i.e. a thief) can no longer cancel; nor can a stranger or a guardian
    CHECK(!put(c, {rcancel(o, nx(c, o))}));
    CHECK(!put(c, {vcancel(w.x, o.addr, nx(c, w.x))}));
    CHECK(!put(c, {vcancel(g0, o.addr, nx(c, g0))}));
    CHECK(!put(c, {vcancel(v, w.x.addr, nx(c, v))}));                                         // veto of o has no say over x
    { auto t = vcancel(v, o.addr, nx(c, v)); t.to = w.x.addr; CHECK(!c.append_block({t}, g_ts++).ok); } // retargeted after signing
    // a thief tries to remove the veto: it only waits, so the guardians finish first
    CHECK(!put(c, {setg_veto(o, three, 2, Address{}, nx(c, o))}));                            // refused while a recovery waits
    // R2: legitimate veto postpones once; recovery still completes afterward
    const Amount before = c.state().balance(o.addr), vb = c.state().balance(v.addr);
    CHECK(put(c, {vcancel(v, o.addr, nx(c, v))}));
    CHECK(c.state().find(o.addr)->recovery.active);
    CHECK(c.state().find(o.addr)->recovery.veto_postponed);
    CHECK(c.state().balance(v.addr) == vb - F && c.state().balance(o.addr) == before);
    CHECK(!put(c, {vcancel(v, o.addr, nx(c, v))})); // second postpone refused
    empty_until(c, c.state().find(o.addr)->recovery.ready_height);
    CHECK(c.state().balance(w.n.addr) == before); // guardians still win after postpone
    CHECK(c.state().find(o.addr)->guardians.is_default());
    conserved(c, w.total);
    conserved(c, w.total);
    // statements: both the veto key and the protected account show the cancel
    const auto sv = wallet_statement(c, v.addr), so = wallet_statement(c, o.addr);
    bool v_saw = false, o_saw = false;
    for (const auto& e : sv.entries) if (e.kind == EntryKind::RecoveryCancelled && e.counterparty == o.addr && e.fee == F) v_saw = true;
    for (const auto& e : so.entries) if (e.kind == EntryKind::RecoveryCancelled && e.counterparty == v.addr && e.fee == 0) o_saw = true;
    CHECK(v_saw && o_saw);
    for (const Address& who : {o.addr, v.addr, w.n.addr}) { const auto s = wallet_statement(c, who); CHECK(s.balance == c.state().balance(who)); CHECK(s.nonce == c.state().nonce(who)); }
}

// One veto key may guard several accounts; a cancel signed for one must not work on another (found by mutation testing).
static void test_veto_cancel_signature_covers_account() {
    Key o = new_key(), p = new_key(), g = new_key(), v = new_key(), n = new_key();
    State s; for (const Key* k : {&o, &p, &g, &v}) s.set_balance(k->addr, 5000000);
    CHECK(s.apply(setg_veto(o, {g.addr}, 1, v.addr, 0), 1).ok); CHECK(s.apply(setg_veto(p, {g.addr}, 1, v.addr, 0), 1).ok);
    CHECK(s.apply(accept_veto(v, o.addr, 0), 1).ok); CHECK(s.apply(accept_veto(v, p.addr, 1), 1).ok);
    CHECK(s.apply(vote(g, o.addr, n.addr, 0), 2).ok); CHECK(s.apply(vote(g, p.addr, n.addr, 1), 2).ok);
    CHECK(s.find(o.addr)->recovery.active && s.find(p.addr)->recovery.active);
    auto t = vcancel(v, o.addr, 2); t.to = p.addr;                   // signed for o, aimed at p
    State copy = s; CHECK(!copy.apply(t, 3).ok); CHECK(copy.find(p.addr)->recovery.active);
    CHECK(s.apply(vcancel(v, o.addr, 2), 3).ok);                      // R2: postpones o only
    CHECK(s.find(o.addr)->recovery.active && s.find(o.addr)->recovery.veto_postponed);
    CHECK(s.find(p.addr)->recovery.active && !s.find(p.addr)->recovery.veto_postponed);
}

static void test_veto_changes_are_delayed_and_in_root() {
    World w(2, false); Chain& c = w.c; Key v = w.x, v2 = new_key();
    const std::vector<Address> two{w.g[0].addr, w.g[1].addr};
    CHECK(put(c, {setg_veto(w.o, two, 2, v.addr, nx(c, w.o))}));                              // first time: immediate
    CHECK(put(c, {accept_veto(v, w.o.addr, nx(c, v))}));
    CHECK(put(c, {setg_veto(w.o, two, 2, v2.addr, nx(c, w.o))}));                             // change of veto: waits
    const Account* oa = c.state().find(w.o.addr);
    CHECK(oa->guardians.veto == v.addr && oa->pending_guardians.active && oa->pending_guardians.config.veto == v2.addr);
    CHECK(put(c, {setg_veto(w.o, two, 2, v.addr, nx(c, w.o))}));                              // sending the current one again cancels
    CHECK(!c.state().find(w.o.addr)->pending_guardians.active);
    CHECK(put(c, {setg(w.o, two, 2, nx(c, w.o))}));                                           // dropping the veto also waits (a loosening)
    CHECK(c.state().find(w.o.addr)->guardians.veto == v.addr);
    const std::uint64_t ready = c.state().find(w.o.addr)->pending_guardians.ready_height;
    empty_until(c, ready - 1); CHECK(c.state().find(w.o.addr)->guardians.veto == v.addr);
    empty_until(c, ready);     CHECK(c.state().find(w.o.addr)->guardians.veto == Address{});
    // the veto address is part of the state root
    State s1, s2; s1.set_balance(w.o.addr, 5000000); s2.set_balance(w.o.addr, 5000000);
    CHECK(s1.apply(setg_veto(w.o, two, 2, v.addr, 0), 1).ok); CHECK(s2.apply(setg_veto(w.o, two, 2, v2.addr, 0), 1).ok);
    CHECK(s1.state_root() != s2.state_root());
}

// Many blocks of random mixed transactions; every block must keep the supply exact, a follower node
// that only receives blocks must reach the same root, and statements must match the state.
// A thief who ALREADY holds the account key can add his own veto key to an account that has guardians but no veto.
// This pins what really happens (it is a known limit of delayed list changes, see README "Known limits"):
//  (a) guardians who vote within SAFETY_DELAY_BLOCKS - RECOVERY_DELAY_BLOCKS still win;
//  (b) guardians who are too late lose every later recovery, and the owner cannot remove the thief's veto.
static void test_thief_adds_veto_late() {
    { // (a) guardians react at once: the recovery completes before the thief's veto takes effect
        World w(2); Chain& c = w.c; const Key& thief_veto = w.x;
        CHECK(put(c, {setg_veto(w.o, {w.g[0].addr, w.g[1].addr, w.g[2].addr}, 2, thief_veto.addr, nx(c, w.o))}));
        CHECK(c.state().find(w.o.addr)->pending_guardians.active);
        CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0])), vote(w.g[1], w.o.addr, w.n.addr, nx(c, w.g[1]))}));
        empty_until(c, c.state().find(w.o.addr)->recovery.ready_height);
        CHECK(c.state().balance(w.n.addr) > 0);                                      // the guardians won
        CHECK(c.state().find(w.o.addr)->guardians.is_default());
        conserved(c, w.total);
    }
    { // (b) guardians sleep for SAFETY_DELAY: thief veto activates, but R2 only postpones once
        World w(2); Chain& c = w.c; const Key& thief_veto = w.x;
        CHECK(put(c, {setg_veto(w.o, {w.g[0].addr, w.g[1].addr, w.g[2].addr}, 2, thief_veto.addr, nx(c, w.o))}));
        empty_until(c, c.height() + SAFETY_DELAY_BLOCKS);
        CHECK(put(c, {accept_veto(thief_veto, w.o.addr, nx(c, thief_veto))}));
        CHECK(c.state().find(w.o.addr)->guardians.veto == thief_veto.addr);
        CHECK(put(c, {vote(w.g[0], w.o.addr, w.n.addr, nx(c, w.g[0])), vote(w.g[1], w.o.addr, w.n.addr, nx(c, w.g[1]))}));
        CHECK(c.state().find(w.o.addr)->recovery.active);
        const auto ready1 = c.state().find(w.o.addr)->recovery.ready_height;
        CHECK(put(c, {vcancel(thief_veto, w.o.addr, nx(c, thief_veto))})); // postpone, not permanent cancel
        CHECK(c.state().find(w.o.addr)->recovery.active);
        CHECK(c.state().find(w.o.addr)->recovery.veto_postponed);
        CHECK(c.state().find(w.o.addr)->recovery.ready_height >= ready1 + VETO_POSTPONE_BLOCKS
              || c.state().find(w.o.addr)->recovery.ready_height > ready1);
        CHECK(!put(c, {vcancel(thief_veto, w.o.addr, nx(c, thief_veto))})); // second veto fails
        empty_until(c, c.state().find(w.o.addr)->recovery.ready_height);
        CHECK(c.state().balance(w.n.addr) > 0); // recovery still completes
        conserved(c, w.total);
    }
}

static void test_random_run() {
    constexpr int K = 5;
    Key k[K]; for (auto& x : k) x = new_key();
    Chain prod, foll; const Amount total = 3 * BIG;
    for (Chain* c : {&prod, &foll}) CHECK(c->init_genesis(k[0].addr, BIG * 2, k[1].addr, BIG));
    std::uint64_t seed = 987654321; auto rnd = [&seed](std::uint64_t n) { seed = seed * 6364136223846793005ULL + 1442695040888963407ULL; return (seed >> 33) % n; };
    int blocks_ok = 0, scheduled = 0, executed = 0, cancelled = 0, swaps = 0, vetos = 0;
    auto accept = [&](const std::vector<Transaction>& txs) {
        if (!prod.append_block(txs, g_ts).ok) { conserved(prod, total); ++g_ts; return false; }
        ++g_ts; ++blocks_ok;
        CHECK(foll.accept_block(prod.blocks().back()).ok);
        CHECK(foll.state().state_root() == prod.state().state_root());
        conserved(prod, total); return true;
    };
    // fund everybody so that fees can be paid
    CHECK(accept({transfer(k[0], k[2].addr, 3000000, 0), transfer(k[0], k[3].addr, 3000000, 1), transfer(k[0], k[4].addr, 3000000, 2), transfer(k[1], k[4].addr, 1000000, 0)}));
    for (int step = 0; step < 3500; ++step) {
        std::vector<Transaction> txs; std::uint64_t local[K]; for (int i = 0; i < K; ++i) local[i] = nx(prod, k[i]);
        const int n = static_cast<int>(rnd(3));
        for (int i = 0; i < n; ++i) {
            const std::size_t f = rnd(K), t = (f + 1 + rnd(K - 1)) % K; const auto roll = rnd(100);
            if (roll < 30) txs.push_back(transfer(k[f], k[t].addr, 10000 + rnd(2000000), local[f]++));
            else if (roll < 36) { const Amount th = rnd(2) ? 0 : 400000 + rnd(1000000); txs.push_back(safety(k[f], rnd(2) ? 0 : 3000000 + rnd(30000000), th, th ? 1 + rnd(8) : 0, local[f]++)); }
            else if (roll < 42 && !prod.state().held().empty()) {
                auto it = prod.state().held().begin(); std::advance(it, static_cast<long>(rnd(prod.state().held().size())));
                for (int q = 0; q < K; ++q) if (k[q].addr == it->second.from) txs.push_back(cancel_held(k[q], it->first, local[q]++));
            } else if (roll < 50) { // name guardians: a random subset of the others
                std::vector<Address> list; for (int q = 0; q < K; ++q) if (static_cast<std::size_t>(q) != f && rnd(3) != 0) list.push_back(k[q].addr);
                if (list.empty()) continue;
                if (rnd(5) == 0) txs.push_back(setg(k[f], {}, 0, local[f]++));
                else {
                    Address veto{}; // sometimes name a separate veto key that is not in the list
                    if (rnd(3) == 0) for (int q = 0; q < K; ++q) if (static_cast<std::size_t>(q) != f && std::find(list.begin(), list.end(), k[q].addr) == list.end()) { veto = k[q].addr; break; }
                    txs.push_back(setg_veto(k[f], list, 1 + rnd(list.size()), veto, local[f]++));
                }
                ++swaps;
            } else if (roll < 90) { // a guardian votes for a protected account that has guardians (sometimes wrongly)
                const std::size_t who = rnd(K); const Account* wa = prod.state().find(k[who].addr);
                if (!wa || wa->guardians.is_default() || wa->recovery.active) continue;
                const std::size_t gi = rnd(wa->guardians.list.size() + 1); // one past the end = a non-guardian sometimes
                std::size_t voter = f;
                if (gi < wa->guardians.list.size()) for (int q = 0; q < K; ++q) if (k[q].addr == wa->guardians.list[gi]) voter = static_cast<std::size_t>(q);
                if (voter == who) continue;
                Address target = k[rnd(K)].addr; if (rnd(4) != 0) target = k[(who + 1 + (step / 700) % (K - 1)) % K].addr; // mostly agree
                if (target == k[who].addr) continue;
                txs.push_back(vote(k[voter], k[who].addr, target, local[voter]++));
            } else {
                const Account* fa = prod.state().find(k[f].addr);
                if (fa && fa->guardians.veto != Address{}) txs.push_back(rcancel(k[f], local[f]++)); // wrong key on purpose: must be refused
                else txs.push_back(rcancel(k[f], local[f]++));
                // the veto key of some account cancels it
                const std::size_t who = rnd(K); const Account* wa = prod.state().find(k[who].addr);
                if (wa && wa->veto_offer != Address{} && !wa->recovery.active)
                    for (int q = 0; q < K; ++q) if (k[q].addr == wa->veto_offer && static_cast<std::size_t>(q) != f) txs.push_back(accept_veto(k[q], k[who].addr, local[q]++));
                if (wa && wa->guardians.veto != Address{} && (wa->recovery.active || !wa->votes.empty()))
                    for (int q = 0; q < K; ++q) if (k[q].addr == wa->guardians.veto && static_cast<std::size_t>(q) != f) { txs.push_back(vcancel(k[q], k[who].addr, local[q]++)); ++vetos; }
            }
        }
        std::size_t pend_before = 0; for (auto& x : k) if (auto* a = prod.state().find(x.addr)) if (a->recovery.active) ++pend_before;
        if (!accept(txs)) continue;
        std::size_t pend_after = 0; for (auto& x : k) if (auto* a = prod.state().find(x.addr)) if (a->recovery.active) ++pend_after;
        for (const Transaction& tx : prod.blocks().back().transactions) if (tx.kind == TxKind::RecoveryCancel) ++cancelled;
        if (pend_after > pend_before) scheduled += static_cast<int>(pend_after - pend_before);
        if (pend_after < pend_before) executed += static_cast<int>(pend_before - pend_after);
    }
    CHECK(blocks_ok > 300); CHECK(scheduled > 3); CHECK(executed > 1); CHECK(swaps > 5); CHECK(vetos > 0);
    for (const auto& kk : k) { const auto s = wallet_statement(prod, kk.addr); CHECK(s.balance == prod.state().balance(kk.addr)); CHECK(s.nonce == prod.state().nonce(kk.addr)); }
    if (const char* path = std::getenv("TAZ_EXPORT_RANDOM")) { std::ofstream(path, std::ios::binary) << to_json(prod); }
    std::cout << "random run: " << blocks_ok << " blocks, recoveries scheduled " << scheduled << ", ended " << executed << ", cancels " << cancelled << ", guardian settings " << swaps << ", veto cancels tried " << vetos << "\n";
}

// a recovered address is closed: held money going to it returns to the sender, and it can be neither used nor targeted
static void test_retired_address() {
    World w(2); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &g1 = w.g[1], &y = w.y;
    CHECK(put(c, {safety(y, 0, 1000, 5, nx(c, y))}));
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0)), vote(g1, o.addr, w.n.addr, nx(c, g1))}));
    const std::uint64_t ready = c.state().find(o.addr)->recovery.ready_height;
    empty_until(c, ready - 2);
    CHECK(put(c, {transfer(y, o.addr, 5000, nx(c, y))}));   // held; it comes due after the recovery has run
    CHECK(c.state().held_total() == 5000);
    const Amount y_after_send = c.state().balance(y.addr);
    empty_until(c, ready + 6);
    CHECK(c.state().is_retired(o.addr));
    CHECK(c.state().held_total() == 0 && c.state().balance(o.addr) == 0);
    CHECK(c.state().balance(y.addr) == y_after_send + 5000);
    CHECK(!put(c, {transfer(y, o.addr, 1, nx(c, y))}));      // nothing new can be sent there
    CHECK(!put(c, {rcancel(o, nx(c, o))}));                  // the old key can do nothing
    CHECK(put(c, {setg(y, {g0.addr}, 1, nx(c, y))}));
    empty_until(c, c.height() + SAFETY_DELAY_BLOCKS + 1);
    CHECK(!put(c, {vote(g0, y.addr, o.addr, nx(c, g0))}));   // a retired address cannot be a new owner
    conserved(c, w.total);
}

// a transfer the old key left in hold is cancelled by the recovery and its money follows the owner
static void test_recovery_cancels_outgoing_holds() {
    World w(2); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &g1 = w.g[1], &x = w.x;
    CHECK(put(c, {safety(o, 0, 1000, 5, nx(c, o))}));
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0)), vote(g1, o.addr, w.n.addr, nx(c, g1))}));
    const std::uint64_t ready = c.state().find(o.addr)->recovery.ready_height;
    empty_until(c, ready - 2);
    const Amount x_before = c.state().balance(x.addr);
    CHECK(put(c, {transfer(o, x.addr, 5000, nx(c, o))}));
    CHECK(c.state().held_total() == 5000);
    const Amount left = c.state().balance(o.addr);
    empty_until(c, ready + 6);
    CHECK(c.state().held_total() == 0 && c.state().balance(x.addr) == x_before);
    CHECK(c.state().balance(w.n.addr) == left + 5000 && c.state().balance(o.addr) == 0);
    for (const Address& a : {o.addr, w.n.addr, x.addr}) CHECK(wallet_statement(c, a).balance == c.state().balance(a));
    conserved(c, w.total);
}

// a named veto key has no power until it has signed for itself
static void test_veto_must_accept() {
    World w(2, false); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &x = w.x, &y = w.y;
    CHECK(put(c, {setg_veto(o, {g0.addr}, 1, y.addr, nx(c, o))}));
    CHECK(c.state().find(o.addr)->guardians.veto == Address{} && c.state().find(o.addr)->veto_offer == y.addr);
    CHECK(!put(c, {vcancel(y, o.addr, nx(c, y))}));              // not accepted yet: no power
    CHECK(!put(c, {accept_veto(x, o.addr, nx(c, x))}));          // somebody else cannot accept
    CHECK(put(c, {accept_veto(y, o.addr, nx(c, y))}));
    CHECK(c.state().find(o.addr)->guardians.veto == y.addr && c.state().find(o.addr)->veto_offer == Address{});
    CHECK(!put(c, {accept_veto(y, o.addr, nx(c, y))}));          // only once
    CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0))}));
    CHECK(!put(c, {rcancel(o, nx(c, o))}));                      // now only the veto key acts
    CHECK(put(c, {vcancel(y, o.addr, nx(c, y))}));
    conserved(c, w.total);
}

// edges of the veto acceptance
static void test_veto_accept_edges() {
    // (a) nobody can accept while a recovery waits; the owner (no active veto yet) can still cancel it; then the veto key may accept
    { World w(2, false); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &y = w.y;
      CHECK(put(c, {setg_veto(o, {g0.addr}, 1, y.addr, nx(c, o))}));
      CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0))}));
      CHECK(c.state().find(o.addr)->recovery.active);
      CHECK(!put(c, {accept_veto(y, o.addr, nx(c, y))}));          // refused while a recovery is waiting
      CHECK(put(c, {rcancel(o, nx(c, o))}));                       // an offer is not a veto: the owner still cancels
      CHECK(put(c, {accept_veto(y, o.addr, nx(c, y))}));
      CHECK(c.state().find(o.addr)->guardians.veto == y.addr);
      conserved(c, w.total); }
    // (b) a recovery that completes clears an open offer; the old address then accepts nothing
    { World w(2, false); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &y = w.y;
      CHECK(put(c, {setg_veto(o, {g0.addr}, 1, y.addr, nx(c, o))}));
      CHECK(put(c, {vote(g0, o.addr, w.n.addr, nx(c, g0))}));
      empty_until(c, c.state().find(o.addr)->recovery.ready_height + 1);
      CHECK(c.state().is_retired(o.addr));
      CHECK(!c.state().find(o.addr) || c.state().find(o.addr)->veto_offer == Address{});
      CHECK(!put(c, {accept_veto(y, o.addr, nx(c, y))}));
      conserved(c, w.total); }
    // (c) the offer is part of the state root: the same chain with a different offered key has a different root
    { World w(2, false); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0], &x = w.x, &y = w.y;
      State s1 = c.state(), s2 = c.state(); const std::uint64_t h = c.height() + 1, n = nx(c, o);
      CHECK(s1.apply(setg_veto(o, {g0.addr}, 1, y.addr, n), h).ok); CHECK(s2.apply(setg_veto(o, {g0.addr}, 1, x.addr, n), h).ok);
      CHECK(s1.state_root() != s2.state_root());
      State s3 = s1; CHECK(s3.state_root() == s1.state_root());
      CHECK(s1.apply(accept_veto(y, o.addr, nx(c, y)), h).ok);
      CHECK(s1.state_root() != s3.state_root()); }                 // accepting changes the root (offer -> active veto)
    // (d) the veto key pays the fee: a key without money cannot accept until it has some; its statement shows the acceptance
    { World w(2, false); Chain& c = w.c; const Key &o = w.o, &g0 = w.g[0]; const Key z = new_key();
      CHECK(put(c, {setg_veto(o, {g0.addr}, 1, z.addr, nx(c, o))}));
      CHECK(!put(c, {accept_veto(z, o.addr, 0)}));                 // insufficient balance
      CHECK(c.state().find(o.addr)->veto_offer == z.addr);
      CHECK(put(c, {transfer(o, z.addr, FUND, nx(c, o))}));
      CHECK(put(c, {accept_veto(z, o.addr, 0)}));
      CHECK(c.state().find(o.addr)->guardians.veto == z.addr);
      const WalletStatement ws = wallet_statement(c, z.addr); std::size_t n = 0;
      for (const auto& e : ws.entries) if (e.kind == EntryKind::VetoAccepted) ++n;
      CHECK(n == 1 && ws.balance == c.state().balance(z.addr));
      conserved(c, w.total); }
}

int main() {
    test_shape_rules(); test_happy_path(); test_single_guardian_and_all_guardians(); test_owner_cancel();
    test_guardian_changes_are_delayed(); test_thief_cannot_outrun_guardians(); test_overflow_and_empty_edges();
    test_held_funds_and_statements(); test_state_roots_and_export(); test_signatures_cover_fields();
    test_same_block_order_is_fixed(); test_root_covers_recovery_data(); test_veto_key(); test_veto_cancel_signature_covers_account(); test_veto_changes_are_delayed_and_in_root(); test_thief_adds_veto_late(); test_retired_address(); test_recovery_cancels_outgoing_holds(); test_random_run(); test_veto_must_accept(); test_veto_accept_edges();
    if (failures) { std::cerr << failures << " test(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "Recovery tests passed. This is not a security audit.\n"; return EXIT_SUCCESS;
}
