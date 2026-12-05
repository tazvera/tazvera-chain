#include "taz/block.hpp"
#include "taz/crypto.hpp"
namespace taz {
namespace {
void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) { for (int i=3;i>=0;--i) out.push_back(static_cast<std::uint8_t>((v>>(i*8))&0xffU)); }
void put_u64(std::vector<std::uint8_t>& out, std::uint64_t v) { for (int i=7;i>=0;--i) out.push_back(static_cast<std::uint8_t>((v>>(i*8))&0xffU)); }
void put_string(std::vector<std::uint8_t>& out, const std::string& s) { put_u32(out, static_cast<std::uint32_t>(s.size())); out.insert(out.end(),s.begin(),s.end()); }
}
Hash32 Block::hash() const {
    std::vector<std::uint8_t> out;
    constexpr std::string_view domain = "TAZVERA-BLOCK-V1";
    out.insert(out.end(),domain.begin(),domain.end()); put_u32(out,protocol_version); put_string(out,chain_id);
    put_u64(out,height); out.insert(out.end(),previous_hash.begin(),previous_hash.end());
    put_u64(out,static_cast<std::uint64_t>(timestamp)); put_u64(out,transactions.size());
    for (const auto& tx : transactions) { const auto id=tx.txid(); out.insert(out.end(),id.begin(),id.end()); }
    out.insert(out.end(),state_root.begin(),state_root.end());
    if (protocol_version == 4) {
        // Consensus metadata is committed only for protocol 4. Protocol-3 hash preimages
        // remain byte-for-byte unchanged.
        put_u32(out, consensus_round);
        out.insert(out.end(), validator_set_hash.begin(), validator_set_hash.end());
        Hash32 last_commit_hash{};
        if (!last_commit_certificate.empty()) {
            constexpr std::string_view cert_domain = "TAZVERA/CONSENSUS/LAST-COMMIT-CERT/v1";
            std::vector<std::uint8_t> cert_preimage(cert_domain.begin(), cert_domain.end());
            cert_preimage.insert(cert_preimage.end(), last_commit_certificate.begin(), last_commit_certificate.end());
            last_commit_hash = sha256(cert_preimage);
        }
        out.insert(out.end(), last_commit_hash.begin(), last_commit_hash.end());
    }
    return sha256(out);
}
}
