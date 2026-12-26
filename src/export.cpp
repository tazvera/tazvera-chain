#include "taz/export.hpp"
#include "taz/consensus_validator_set.hpp"
#include "taz/crypto.hpp"
#include <algorithm>

namespace taz {
namespace {
std::string json_escape(std::string_view s) {
    static constexpr char hexd[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) { out += "\\u00"; out += hexd[c >> 4]; out += hexd[c & 15]; }
                else out += static_cast<char>(c);
        }
    }
    return out;
}
std::string q(std::string_view s) { return "\"" + json_escape(s) + "\""; }
template <class T> std::string hex(const T& bytes) { return q(to_hex(std::span<const std::uint8_t>(bytes))); }
std::string num(std::uint64_t v) { return q(std::to_string(v)); }
std::string snum(std::int64_t v) { return q(std::to_string(v)); }
}

std::string transaction_to_json(const Transaction& tx) {
    std::string j = "{";
    j += "\"txid\": " + hex(tx.txid()) + ", ";
    j += "\"protocol_version\": " + num(tx.protocol_version) + ", ";
    j += "\"chain_id\": " + q(tx.chain_id) + ", ";
    j += "\"kind\": " + num(static_cast<std::uint8_t>(tx.kind)) + ", ";
    j += "\"from\": " + hex(tx.from) + ", \"to\": " + hex(tx.to) + ", ";
    j += "\"amount\": " + num(tx.amount) + ", \"fee\": " + num(tx.fee) + ", ";
    j += "\"nonce\": " + num(tx.nonce) + ", \"expiry_height\": " + num(tx.expiry_height) + ", ";
    j += "\"daily_limit\": " + num(tx.daily_limit) + ", \"hold_threshold\": " + num(tx.hold_threshold) + ", ";
    j += "\"hold_blocks\": " + num(tx.hold_blocks) + ", \"ref\": " + hex(tx.ref) + ", ";
    j += "\"new_owner\": " + hex(tx.new_owner) + ", \"veto\": " + hex(tx.veto) + ", \"guardian_threshold\": " + num(tx.guardian_threshold) + ", \"guardians\": [";
    for (std::size_t g = 0; g < tx.guardians.size(); ++g) j += std::string(g ? ", " : "") + hex(tx.guardians[g]);
    j += "], ";
    if (tx.kind == TxKind::RegisterAsset || tx.kind == TxKind::TransferAsset)
        j += "\"owner\": " + hex(tx.owner) + ", \"asset_kind\": " + num(tx.asset_kind) + ", \"doc_hash\": " + hex(tx.doc_hash) + ", ";
    j += "\"pubkey\": " + hex(tx.pubkey) + ", \"signature\": " + hex(tx.signature) + "}";
    return j;
}

std::string block_to_json(const Block& b) {
    std::string j;
    j += "    {\n";
    j += "      \"height\": " + num(b.height) + ",\n";
    j += "      \"protocol_version\": " + num(b.protocol_version) + ",\n";
    j += "      \"chain_id\": " + q(b.chain_id) + ",\n";
    j += "      \"previous_hash\": " + hex(b.previous_hash) + ",\n";
    if (b.producer != Address{}) {
        j += "      \"producer\": " + hex(b.producer) + ",\n";
        j += "      \"producer_pubkey\": " + hex(b.producer_pubkey) + ",\n";
        j += "      \"producer_signature\": " + hex(b.producer_signature) + ",\n";
    }
    if (b.protocol_version == 4) {
        j += "      \"consensus_round\": " + num(b.consensus_round) + ",\n";
        j += "      \"validator_set_hash\": " + hex(b.validator_set_hash) + ",\n";
        j += "      \"last_commit_certificate\": " + hex(b.last_commit_certificate) + ",\n";
    }
    j += "      \"timestamp\": " + snum(b.timestamp) + ",\n";
    j += "      \"state_root\": " + hex(b.state_root) + ",\n";
    j += "      \"hash\": " + hex(b.hash()) + ",\n";
    j += "      \"transactions\": [";
    for (std::size_t t = 0; t < b.transactions.size(); ++t) {
        j += std::string(t ? "," : "") + "\n        " + transaction_to_json(b.transactions[t]);
    }
    // Same bytes as before this was lifted out of to_json: a block with no transactions closes the array on
    // the same line. The export test compares files byte for byte, which is how this was caught.
    j += b.transactions.empty() ? "]\n    }" : "\n      ]\n    }";
    return j;
}

std::string to_json(const Chain& chain) {
    // Format label: v1 = plain transfers only, v2 = safety rules, v4 = guardian recovery with the veto key (Core v7 rules).
    // "v3" is deliberately never written: Core v6 used it for guardian chains WITHOUT the veto key, whose signatures
    // and state roots differ from today's rules, so the two layouts must not share a label.
    // v9: this is a second copy of the level rule (the loader has one too) and it must agree with it, or a
    // file is written with a label the loader refuses. Producers make a chain level 5.
    int level = 1;
    for (const Block& b : chain.blocks()) {
        if (b.producer != Address{} && level < 5) level = 5;
        for (const Transaction& tx : b.transactions) {
            const int need = tx.kind >= TxKind::SetGuardians ? 4 : (tx.kind != TxKind::Transfer ? 2 : 1);
            if (need > level) level = need;
        }
    }
    std::string j;
    j += "{\n  \"format\": \"tazvera-chain-export-v" + std::to_string(level) + "\",\n";
    j += "  \"chain_id\": " + q(CHAIN_ID) + ",\n";
    j += "  \"protocol_version\": " + num(PROTOCOL_VERSION) + ",\n";
    j += "  \"genesis_commitment\": " + hex(chain.genesis_commitment()) + ",\n";
    j += "  \"params\": {\"fee_transfer_v1\": " + num(FEE_TRANSFER_V1) + ", \"max_block_txs\": " + num(MAX_BLOCK_TXS)
       + ", \"limit_window_blocks\": " + num(LIMIT_WINDOW_BLOCKS) + ", \"max_hold_blocks\": " + num(MAX_HOLD_BLOCKS)
       + ", \"safety_delay_blocks\": " + num(SAFETY_DELAY_BLOCKS)
       + ", \"max_guardians\": " + num(MAX_GUARDIANS) + ", \"recovery_delay_blocks\": " + num(RECOVERY_DELAY_BLOCKS) + "},\n";
    j += "  \"genesis_balances\": [";
    bool first = true;
    for (const auto& [addr, bal] : chain.genesis_balances()) {
        j += std::string(first ? "" : ",") + "\n    {\"address\": " + hex(addr) + ", \"balance\": " + num(bal) + "}";
        first = false;
    }
    j += "\n  ],\n";
    // v9: the producer list is part of the genesis manifest and is authenticated by genesis_commitment above.
    if (!chain.producers().empty()) {
        j += "  \"genesis_producers\": [";
        bool first_p = true;
        for (const Address& p : chain.producers()) {
            j += std::string(first_p ? "" : ",") + "\n    " + hex(p);
            first_p = false;
        }
        j += "\n  ],\n";
        if (chain.slot_seconds() != 0) j += "  \"genesis_slot_seconds\": \"" + std::to_string(chain.slot_seconds()) + "\",\n";
    }
    // Slice 6b: a protocol-4 chain's validator set is part of the genesis manifest and of the commitment above.
    if (chain.validator_set()) {
        j += "  \"genesis_validators\": [";
        bool first_v = true;
        for (const ValidatorSetEntry& e : chain.validator_set()->validators) {
            j += std::string(first_v ? "" : ",") + "\n    " + hex(e.public_key);
            first_v = false;
        }
        j += "\n  ],\n";
    }
    j += "  \"blocks\": [";
    for (std::size_t i = 0; i < chain.blocks().size(); ++i) {
        // One writer for a block, shared with block-by-block sync: two copies of this would drift, and the
        // loader is strict enough that a drift shows up as "the file cannot be read".
        j += std::string(i ? "," : "") + "\n" + block_to_json(chain.blocks()[i]);
    }
    j += "\n  ]\n}\n";
    return j;
}

WalletStatement wallet_statement(const Chain& chain, const Address& address) {
    WalletStatement s;
    State st;
    for (const auto& [addr, bal] : chain.genesis_balances()) st.set_balance(addr, bal);
    auto add = [&s](std::uint64_t h, const Hash32& id, const Address& other, EntryKind k, Amount amount, Amount fee) {
        s.entries.push_back(StatementEntry{h, id, other, k, amount, fee});
    };
    for (const Block& b : chain.blocks()) {
        if (b.height == 0) continue;
        const BlockEvents events = st.begin_block(b.height);
        for (const HeldEvent& ev : events.held) {
            if (ev.refunded) { if (ev.from == address) add(b.height, ev.txid, ev.to, EntryKind::Refunded, ev.amount, 0); }
            else if (ev.to == address) add(b.height, ev.txid, ev.from, EntryKind::ReleasedIn, ev.amount, 0);
        }
        for (const RecoveryEvent& ev : events.recoveries) {
            if (ev.from == address) add(b.height, Hash32{}, ev.to, ev.moved ? EntryKind::RecoveryMoved : EntryKind::RecoveryDropped, ev.amount, 0);
            if (ev.to == address && ev.moved) add(b.height, Hash32{}, ev.from, EntryKind::RecoveryArrived, ev.amount, 0);
        }
        for (const Transaction& tx : b.transactions) {
            std::optional<HeldTransfer> target;
            if (tx.kind == TxKind::CancelHeld) { auto it = st.held().find(tx.ref); if (it != st.held().end()) target = it->second; }
            const ApplyResult res = st.apply(tx, b.height);
            if (!res.ok) continue; // cannot happen for a chain that Chain accepted
            const Hash32 id = tx.txid();
            if (tx.from == address) {
                s.total_fees += tx.fee;
                if (tx.kind == TxKind::Transfer) add(b.height, id, tx.to, res.held ? EntryKind::HeldOut : EntryKind::Sent, tx.amount, tx.fee);
                else if (tx.kind == TxKind::SetSafety) add(b.height, id, Address{}, EntryKind::SafetyChanged, 0, tx.fee);
                else if (tx.kind == TxKind::SetGuardians) add(b.height, id, Address{}, EntryKind::GuardiansChanged, 0, tx.fee);
                else if (tx.kind == TxKind::AcceptVeto) add(b.height, id, tx.to, EntryKind::VetoAccepted, 0, tx.fee);
                else if (tx.kind == TxKind::RecoveryVote) add(b.height, id, tx.to, EntryKind::RecoveryVoted, 0, tx.fee);
                else if (tx.kind == TxKind::RecoveryCancel) add(b.height, id, tx.to, EntryKind::RecoveryCancelled, 0, tx.fee);
                else if (tx.kind == TxKind::RegisterAsset) add(b.height, id, Address{}, EntryKind::AssetRegistered, 0, tx.fee);
                else if (target) add(b.height, id, target->to, EntryKind::Cancelled, target->amount, tx.fee);
            }
            if (tx.kind == TxKind::RecoveryCancel && tx.to == address && tx.from != address) add(b.height, id, tx.from, EntryKind::RecoveryCancelled, 0, 0); // stopped by the veto key
            if (tx.kind == TxKind::Transfer && tx.to == address && !res.held) add(b.height, id, tx.from, EntryKind::Received, tx.amount, 0);
        }
    }
    s.balance = st.balance(address); s.nonce = st.nonce(address);
    for (const StatementEntry& e : s.entries) {
        switch (e.kind) {
            case EntryKind::Sent: case EntryKind::HeldOut: s.total_sent += e.amount; break;
            case EntryKind::Received: case EntryKind::ReleasedIn: s.total_received += e.amount; break;
            case EntryKind::Cancelled: case EntryKind::Refunded: s.total_refunded += e.amount; break;
            case EntryKind::RecoveryArrived: s.recovered_in += e.amount; break;
            case EntryKind::RecoveryMoved: s.recovered_out += e.amount; break;
            case EntryKind::SafetyChanged: case EntryKind::GuardiansChanged: case EntryKind::RecoveryVoted:
            case EntryKind::RecoveryCancelled: case EntryKind::RecoveryDropped: case EntryKind::AssetRegistered: case EntryKind::VetoAccepted: break;
        }
    }
    for (const auto& [_, h] : st.held()) {
        if (h.from == address) s.held_outgoing += h.amount;
        if (h.to == address) s.held_incoming += h.amount;
    }
    return s;
}
}
