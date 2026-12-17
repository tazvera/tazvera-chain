// RED STUB: the interface compiles, nothing works yet. The real implementation follows in the next commit.
#include "taz/consensus_runtime.hpp"

namespace taz {
struct ConsensusRuntime::Impl {};
ConsensusRuntime::ConsensusRuntime(Chain&, ConsensusRuntimeConfig) {}
ConsensusRuntime::~ConsensusRuntime() = default;
bool ConsensusRuntime::start(const ConsensusClock&, std::string* why) { if (why) *why = "not implemented"; return false; }
void ConsensusRuntime::tick(const ConsensusClock&) {}
bool ConsensusRuntime::on_message(std::uint8_t, const std::string&, const PubKey&, const ConsensusClock&, std::string* why) { if (why) *why = "not implemented"; return false; }
std::vector<ConsensusWireMessage> ConsensusRuntime::outbox() const { return {}; }
bool ConsensusRuntime::is_validator(const PubKey&) const { return false; }
std::uint64_t ConsensusRuntime::height() const { return 0; }
std::uint32_t ConsensusRuntime::round() const { return 0; }
ConsensusPhase ConsensusRuntime::phase() const { return ConsensusPhase::Propose; }
const ConsensusSafetyRecord& ConsensusRuntime::safety_record() const { static ConsensusSafetyRecord r; return r; }
std::uint32_t ConsensusRuntime::proposer_index(std::uint64_t height, std::uint32_t round) noexcept { return static_cast<std::uint32_t>((height - 1 + round) % kProtocol4ValidatorCount); }
}  // namespace taz
