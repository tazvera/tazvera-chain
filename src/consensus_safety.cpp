#include "taz/consensus_safety.hpp"

#include "taz/crypto.hpp"
#include "taz/consensus_certificate.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>
#include <cstdio>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace taz {
namespace {

std::filesystem::path path_from_utf8(std::string_view value) {
    return std::filesystem::u8path(value.begin(), value.end());
}

constexpr std::array<std::uint8_t, 8> kMagic{'T','Z','S','A','F','E','6',0};
constexpr std::uint32_t kVersion = 2;
constexpr std::size_t kMaxRecordBytes = 4096;
std::atomic<std::uint64_t> g_temp_sequence{0};

bool fail(std::string* why, const char* message) {
    if (why) *why = message;
    return false;
}

template<class T>
void append_le(std::vector<std::uint8_t>& out, T value) {
    using U = std::make_unsigned_t<T>;
    const U bits = static_cast<U>(value);
    for (std::size_t i=0;i<sizeof(T);++i)
        out.push_back(static_cast<std::uint8_t>((bits >> (i*8U)) & static_cast<U>(0xff)));
}

template<class T>
bool take_le(std::span<const std::uint8_t> bytes, std::size_t& pos, T& value) {
    if (pos > bytes.size() || bytes.size()-pos < sizeof(T)) return false;
    using U = std::make_unsigned_t<T>;
    std::uintmax_t bits=0;
    for(std::size_t i=0;i<sizeof(T);++i)
        bits |= static_cast<std::uintmax_t>(bytes[pos+i]) << (i*8U);
    value=static_cast<T>(static_cast<U>(bits));
    pos += sizeof(T);
    return true;
}

void append_bytes(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> bytes) {
    out.insert(out.end(),bytes.begin(),bytes.end());
}

bool take_bytes(std::span<const std::uint8_t> in,std::size_t& pos,std::span<std::uint8_t> out) {
    if(pos>in.size() || in.size()-pos<out.size()) return false;
    std::copy_n(in.begin()+static_cast<std::ptrdiff_t>(pos),out.size(),out.begin());
    pos+=out.size();
    return true;
}

bool encode_record(const ConsensusSafetyRecord& r,
                  const Address& local_address,
                  std::uint32_t local_index,
                  std::vector<std::uint8_t>& out,
                  std::string* why) {
    if(r.chain_id.empty() || r.chain_id.size()>kMaxVoteChainIdBytes)
        return fail(why,"safety record chain ID length is invalid");
    if(r.height_committed) {
        if(r.commit_round>r.round ||
           std::all_of(r.committed_block.begin(),r.committed_block.end(),[](std::uint8_t b){return b==0;}))
            return fail(why,"safety record commit marker is invalid");
    } else if(r.commit_round!=0 ||
              std::any_of(r.committed_block.begin(),r.committed_block.end(),[](std::uint8_t b){return b!=0;})) {
        return fail(why,"uncommitted safety record contains commit data");
    }
    out.assign(kMagic.begin(),kMagic.end());
    append_le(out,kVersion);
    append_le(out,static_cast<std::uint16_t>(r.chain_id.size()));
    append_bytes(out,std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(r.chain_id.data()),r.chain_id.size()));
    append_bytes(out,r.genesis_commitment);
    append_bytes(out,local_address);
    append_le(out,local_index);
    append_le(out,r.height);
    append_le(out,r.round);
    const auto append_vote=[&](bool present,const VoteMessage& vote)->bool {
        out.push_back(static_cast<std::uint8_t>(present?1:0));
        if(!present) return true;
        std::vector<std::uint8_t> encoded;
        if(!encode_vote(vote,encoded,why)) return false;
        if(encoded.size()!=kVoteEncodedSize) return false;
        append_bytes(out,encoded);
        return true;
    };
    if(!append_vote(r.has_prevote,r.prevote) || !append_vote(r.has_precommit,r.precommit)) return false;
    out.push_back(static_cast<std::uint8_t>(r.has_locked_block?1:0));
    append_bytes(out,r.locked_block);
    append_le(out,r.locked_round);
    out.push_back(static_cast<std::uint8_t>(r.has_valid_block?1:0));
    append_bytes(out,r.valid_block);
    append_le(out,r.valid_round);
    out.push_back(static_cast<std::uint8_t>(r.height_committed?1:0));
    append_bytes(out,r.committed_block);
    append_le(out,r.commit_round);
    append_le(out,r.sequence);
    const Hash32 checksum=sha256(out);
    append_bytes(out,checksum);
    if(out.size()>kMaxRecordBytes) return fail(why,"safety record exceeds its size limit");
    return true;
}

bool decode_record(std::span<const std::uint8_t> bytes,
                   std::string_view expected_chain,
                   const Hash32& expected_genesis,
                   const Address& expected_local,
                   std::uint32_t expected_index,
                   const ValidatorSetManifest& validators,
                   ConsensusSafetyRecord& out,
                   std::string* why) {
    if(bytes.size()<kMagic.size()+sizeof(std::uint32_t)+sizeof(Hash32)+sizeof(Address)+
                    sizeof(std::uint32_t)+sizeof(std::uint64_t)+sizeof(std::uint32_t)+32)
        return fail(why,"safety record is truncated");
    if(bytes.size()>kMaxRecordBytes) return fail(why,"safety record exceeds its size limit");
    if(!std::equal(kMagic.begin(),kMagic.end(),bytes.begin()))
        return fail(why,"safety record magic is invalid");
    const auto payload=bytes.first(bytes.size()-32);
    Hash32 stored_checksum{};
    std::copy(bytes.end()-32,bytes.end(),stored_checksum.begin());
    if(sha256(std::vector<std::uint8_t>(payload.begin(),payload.end()))!=stored_checksum)
        return fail(why,"safety record checksum mismatch");

    std::size_t pos=kMagic.size();
    std::uint32_t version=0;
    std::uint16_t chain_len=0;
    if(!take_le(bytes,pos,version) || version!=kVersion ||
       !take_le(bytes,pos,chain_len) || chain_len==0 || chain_len>kMaxVoteChainIdBytes)
        return fail(why,"safety record version or chain ID length is invalid");
    if(pos>payload.size() || payload.size()-pos<chain_len)
        return fail(why,"safety record chain ID is truncated");
    ConsensusSafetyRecord parsed;
    parsed.chain_id.assign(reinterpret_cast<const char*>(bytes.data()+pos),chain_len);
    pos+=chain_len;
    Hash32 genesis{};
    Address local{};
    std::uint32_t local_index=0;
    if(!take_bytes(bytes,pos,genesis) || !take_bytes(bytes,pos,local) ||
       !take_le(bytes,pos,local_index) || !take_le(bytes,pos,parsed.height) ||
       !take_le(bytes,pos,parsed.round))
        return fail(why,"safety record header is truncated");
    if(parsed.chain_id!=expected_chain || genesis!=expected_genesis)
        return fail(why,"safety record belongs to a different chain or genesis");
    parsed.genesis_commitment=genesis;
    if(local!=expected_local || local_index!=expected_index)
        return fail(why,"safety record belongs to a different local validator");

    const auto take_vote=[&](bool& present,VoteMessage& vote)->bool {
        if(pos>=payload.size()) return false;
        const std::uint8_t flag=bytes[pos++];
        if(flag>1) return false;
        present=flag==1;
        if(!present) return true;
        if(payload.size()-pos<kVoteEncodedSize) return false;
        if(!decode_vote(bytes.subspan(pos,kVoteEncodedSize),vote,why)) return false;
        pos+=kVoteEncodedSize;
        return true;
    };
    if(!take_vote(parsed.has_prevote,parsed.prevote) ||
       !take_vote(parsed.has_precommit,parsed.precommit))
        return fail(why,"safety record vote data is invalid or truncated");
    if(pos>=payload.size() || bytes[pos]>1) return fail(why,"safety record lock flag is invalid");
    parsed.has_locked_block=bytes[pos++]!=0;
    if(!take_bytes(bytes,pos,parsed.locked_block) || !take_le(bytes,pos,parsed.locked_round))
        return fail(why,"safety record lock data is truncated");
    if(pos>=payload.size() || bytes[pos]>1) return fail(why,"safety record valid flag is invalid");
    parsed.has_valid_block=bytes[pos++]!=0;
    if(!take_bytes(bytes,pos,parsed.valid_block) || !take_le(bytes,pos,parsed.valid_round))
        return fail(why,"safety record valid-round data is truncated");
    if(pos>=payload.size() || bytes[pos]>1)
        return fail(why,"safety record committed flag is invalid");
    parsed.height_committed=bytes[pos++]!=0;
    if(!take_bytes(bytes,pos,parsed.committed_block) ||
       !take_le(bytes,pos,parsed.commit_round) ||
       !take_le(bytes,pos,parsed.sequence) || pos!=payload.size())
        return fail(why,"safety record commit data is truncated");
    if(parsed.sequence==0 || parsed.height==0 ||
       parsed.height>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
       parsed.round>static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        return fail(why,"persisted safety record has an invalid sequence, height, or round");
    if(!validate_validator_set(validators,why)) return false;
    std::vector<PubKey> pubs;
    for(const auto& entry:validators.validators) pubs.push_back(entry.public_key);
    const auto check_vote=[&](const VoteMessage& vote,VoteStep step) {
        return vote.height==parsed.height && vote.round==parsed.round && vote.step==step &&
               vote.validator_index==expected_index && vote.validator_address==expected_local &&
               validate_vote(vote,expected_chain,expected_genesis,pubs,why);
    };
    if(parsed.has_prevote && !check_vote(parsed.prevote,VoteStep::Prevote))
        return fail(why,"persisted PREVOTE does not match its safety record");
    if(parsed.has_precommit && !check_vote(parsed.precommit,VoteStep::Precommit))
        return fail(why,"persisted PRECOMMIT does not match its safety record");
    if(parsed.has_precommit && !parsed.has_prevote)
        return fail(why,"persisted PRECOMMIT has no preceding PREVOTE");
    if(parsed.has_locked_block && (parsed.locked_round>parsed.round ||
       std::all_of(parsed.locked_block.begin(),parsed.locked_block.end(),[](std::uint8_t b){return b==0;})))
        return fail(why,"persisted lock round or block hash is invalid");
    if(parsed.has_valid_block && (parsed.valid_round>parsed.round ||
       std::all_of(parsed.valid_block.begin(),parsed.valid_block.end(),[](std::uint8_t b){return b==0;})))
        return fail(why,"persisted valid round or block hash is invalid");
    if(parsed.has_locked_block && (!parsed.has_valid_block || parsed.valid_round<parsed.locked_round))
        return fail(why,"persisted lock is missing a matching-or-newer valid-round state");
    if(parsed.has_precommit && !parsed.precommit.is_nil &&
       (!parsed.has_locked_block || parsed.precommit.block_hash!=parsed.locked_block))
        return fail(why,"persisted non-NIL PRECOMMIT does not match the durable lock");
    if(parsed.height_committed) {
        if(parsed.commit_round>parsed.round ||
           std::all_of(parsed.committed_block.begin(),parsed.committed_block.end(),[](std::uint8_t b){return b==0;}))
            return fail(why,"persisted commit certificate marker is invalid");
    } else if(parsed.commit_round!=0 ||
              std::any_of(parsed.committed_block.begin(),parsed.committed_block.end(),[](std::uint8_t b){return b!=0;})) {
        return fail(why,"uncommitted safety record contains commit data");
    }
    out=std::move(parsed);
    return true;
}

bool read_file(const std::string& path,std::vector<std::uint8_t>& out,std::string* why) {
    std::ifstream in(path_from_utf8(path),std::ios::binary);
    if(!in) return fail(why,"could not open safety record for reading");
    in.seekg(0,std::ios::end);
    const auto end=in.tellg();
    const std::streamoff file_size=static_cast<std::streamoff>(end);
    if(file_size<0 || static_cast<std::uint64_t>(file_size)>kMaxRecordBytes)
        return fail(why,"safety record has an invalid file size");
    in.seekg(0,std::ios::beg);
    out.resize(static_cast<std::size_t>(file_size));
    if(!out.empty()) in.read(reinterpret_cast<char*>(out.data()),static_cast<std::streamsize>(out.size()));
    if(!in && !out.empty()) return fail(why,"could not read complete safety record");
    return true;
}

bool durable_replace(const std::string& path,std::span<const std::uint8_t> bytes,std::string* why) {
    namespace fs=std::filesystem;
    const fs::path target=path_from_utf8(path);
    const fs::path parent=target.has_parent_path()?target.parent_path():fs::path(".");
    const std::string suffix=".tmp."+std::to_string(
        static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()))+
        "."+std::to_string(g_temp_sequence.fetch_add(1,std::memory_order_relaxed));
    fs::path temporary=target;
    temporary += suffix;
#ifndef _WIN32
    const int fd=::open(temporary.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0) return fail(why,"could not create temporary safety record");
    bool ok=true;
    std::size_t offset=0;
    while(offset<bytes.size()) {
        const ssize_t n=::write(fd,bytes.data()+offset,bytes.size()-offset);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) { ok=false; break; }
        offset+=static_cast<std::size_t>(n);
    }
    if(ok && ::fsync(fd)!=0) ok=false;
    if(::close(fd)!=0) ok=false;
    if(!ok) { std::error_code ec; fs::remove(temporary,ec); return fail(why,"could not durably flush temporary safety record"); }
    if(::rename(temporary.c_str(),target.c_str())!=0) {
        std::error_code ec; fs::remove(temporary,ec);
        return fail(why,"could not atomically replace safety record");
    }
    const int dirfd=::open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(dirfd<0) return fail(why,"safety record replaced but parent directory could not be opened for fsync");
    const int sync_result=::fsync(dirfd);
    const int close_result=::close(dirfd);
    if(sync_result!=0 || close_result!=0)
        return fail(why,"safety record replaced but parent directory fsync failed");
#else
    const std::wstring temp_w=temporary.wstring();
    HANDLE file=::CreateFileW(temp_w.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr);
    if(file==INVALID_HANDLE_VALUE) return fail(why,"could not create temporary safety record");
    bool ok=true;
    std::size_t offset=0;
    while(offset<bytes.size()) {
        const DWORD chunk=static_cast<DWORD>(std::min<std::size_t>(bytes.size()-offset,MAXDWORD));
        DWORD written=0;
        if(!::WriteFile(file,bytes.data()+offset,chunk,&written,nullptr) || written==0) { ok=false; break; }
        offset+=written;
    }
    if(ok && !::FlushFileBuffers(file)) ok=false;
    if(!::CloseHandle(file)) ok=false;
    if(!ok) { (void)::DeleteFileW(temp_w.c_str()); return fail(why,"could not durably flush temporary safety record"); }
    if(!::MoveFileExW(temp_w.c_str(),target.wstring().c_str(),
                      MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
        (void)::DeleteFileW(temp_w.c_str());
        return fail(why,"could not atomically replace safety record");
    }
#endif
    return true;
}

} // namespace

struct DurableSafetyStore::LockHandle {
#ifndef _WIN32
    int fd{-1};
    bool initialized{false};
    bool check_marker() {
        struct stat st{};
        if(::fstat(fd,&st)!=0) return false;
        if(st.st_size==0) { initialized=false; return true; }
        if(st.st_size!=1) return false;
        char marker=0;
        if(::pread(fd,&marker,1,0)!=1 || marker!='1') return false;
        initialized=true;
        return true;
    }
    bool mark_initialized() {
        if(initialized) return true;
        const char marker='1';
        if(::pwrite(fd,&marker,1,0)!=1 || ::fsync(fd)!=0) return false;
        initialized=true;
        return true;
    }
    bool acquire(const std::string& path) {
        if(fd>=0) return true;
        fd=::open(path.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
        if(fd<0) return false;
        if(::flock(fd,LOCK_EX|LOCK_NB)!=0) { (void)::close(fd); fd=-1; return false; }
        return true;
    }
    ~LockHandle() { if(fd>=0) { (void)::flock(fd,LOCK_UN); (void)::close(fd); } }
#else
    HANDLE handle{INVALID_HANDLE_VALUE};
    OVERLAPPED overlapped{};
    bool initialized{false};
    bool check_marker() {
        LARGE_INTEGER size{};
        if(!::GetFileSizeEx(handle,&size)) return false;
        if(size.QuadPart==0) { initialized=false; return true; }
        if(size.QuadPart!=1) return false;
        LARGE_INTEGER zero{};
        if(!::SetFilePointerEx(handle,zero,nullptr,FILE_BEGIN)) return false;
        char marker=0; DWORD read=0;
        if(!::ReadFile(handle,&marker,1,&read,nullptr) || read!=1 || marker!='1') return false;
        initialized=true; return true;
    }
    bool mark_initialized() {
        if(initialized) return true;
        LARGE_INTEGER zero{};
        if(!::SetFilePointerEx(handle,zero,nullptr,FILE_BEGIN)) return false;
        const char marker='1'; DWORD written=0;
        if(!::WriteFile(handle,&marker,1,&written,nullptr) || written!=1 ||
           !::FlushFileBuffers(handle)) return false;
        initialized=true; return true;
    }
    bool acquire(const std::string& path) {
        if(handle!=INVALID_HANDLE_VALUE) return true;
        const std::wstring wide=path_from_utf8(path).wstring();
        handle=::CreateFileW(wide.c_str(),GENERIC_READ|GENERIC_WRITE,
                             FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(handle==INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION info{};
        if(!::GetFileInformationByHandle(handle,&info) ||
           (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)!=0) {
            (void)::CloseHandle(handle); handle=INVALID_HANDLE_VALUE; return false;
        }
        if(!::LockFileEx(handle,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,
                         0,MAXDWORD,MAXDWORD,&overlapped)) {
            (void)::CloseHandle(handle); handle=INVALID_HANDLE_VALUE; return false;
        }
        return true;
    }
    ~LockHandle() {
        if(handle!=INVALID_HANDLE_VALUE) {
            (void)::UnlockFileEx(handle,0,MAXDWORD,MAXDWORD,&overlapped);
            (void)::CloseHandle(handle);
        }
    }
#endif
};

DurableSafetyStore::~DurableSafetyStore() = default;

DurableSafetyStore::DurableSafetyStore(std::string path,
                                       std::string chain_id,                                       Hash32 genesis_commitment,
                                       Address local_validator,
                                       std::uint32_t local_validator_index,
                                       ValidatorSetManifest validator_set,
                                       std::function<bool()> post_write_fault)
    : path_(std::move(path)),chain_id_(std::move(chain_id)),
      genesis_commitment_(genesis_commitment),local_validator_(local_validator),
      local_validator_index_(local_validator_index),validator_set_(std::move(validator_set)),
      post_write_fault_(std::move(post_write_fault)) {}

bool DurableSafetyStore::load(std::string* why) {
    loaded_=false;
    if(path_.empty() || chain_id_.empty() || chain_id_.size()>kMaxVoteChainIdBytes)
        return fail(why,"safety store path or chain ID is invalid");
    if(!lock_) lock_=std::make_unique<LockHandle>();
    if(!lock_->acquire(path_+".lock")) return fail(why,"another process holds this validator safety record lock");
    if(!lock_->check_marker()) return fail(why,"safety lock marker is corrupt");
    if(!validate_validator_set(validator_set_,why)) return false;
    if(local_validator_index_>=validator_set_.validators.size() ||
       validator_set_.validators[local_validator_index_].address!=local_validator_)
        return fail(why,"local validator identity does not match the canonical validator set");

    std::error_code ec;
    const auto file_status=std::filesystem::symlink_status(path_from_utf8(path_),ec);
    if(ec && ec!=std::errc::no_such_file_or_directory)
        return fail(why,"could not inspect safety record path");
    ec.clear();
    if(std::filesystem::is_symlink(file_status))
        return fail(why,"safety record path must not be a symlink");
    const bool exists=std::filesystem::exists(file_status);
    if(!exists) {
        if(lock_->initialized) return fail(why,"durable safety record is missing after prior signing");
        record_=ConsensusSafetyRecord{};
        record_.chain_id=chain_id_;
        record_.genesis_commitment=genesis_commitment_;
        loaded_=true;
        return true;
    }
    std::vector<std::uint8_t> bytes;
    if(!read_file(path_,bytes,why)) return false;
    ConsensusSafetyRecord parsed;
    if(!decode_record(bytes,chain_id_,genesis_commitment_,local_validator_,
                      local_validator_index_,validator_set_,parsed,why)) return false;
    record_=std::move(parsed);
    if(!lock_->mark_initialized()) return fail(why,"could not durably mark the safety record as initialized");
    loaded_=true;
    return true;
}

bool DurableSafetyStore::advance_to(std::uint64_t height,
                                      std::uint32_t round,
                                      std::string* why) {
    if(!loaded_) return fail(why,"safety store must be loaded before advancing consensus position");
    if(height==0 || height>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
       round>static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        return fail(why,"consensus height or round is outside the supported range");
    ConsensusSafetyRecord next=record_;
    if(next.height==0) {
        next.height=height;
        next.round=round;
    } else if(height==next.height) {
        if(round==next.round) return true;
        if(next.height_committed)
            return fail(why,"a committed height cannot advance to another round");
        if(round<next.round) return fail(why,"consensus round must advance monotonically");
        next.round=round;
        next.has_prevote=false; next.prevote=VoteMessage{};
        next.has_precommit=false; next.precommit=VoteMessage{};
    } else if(height==next.height+1) {
        if(!next.height_committed)
            return fail(why,"the previous height must have a verified commit certificate before advancing");
        if(round!=0) return fail(why,"a new height must begin at round zero");
        next=ConsensusSafetyRecord{};
        next.chain_id=chain_id_;
        next.genesis_commitment=genesis_commitment_;
        next.height=height;
        next.round=0;
    } else {
        return fail(why,"consensus height cannot move backward or skip a height");
    }
    if(record_.sequence==std::numeric_limits<std::uint64_t>::max())
        return fail(why,"safety record sequence is exhausted");
    next.sequence=record_.sequence+1;
    std::vector<std::uint8_t> bytes;
    if(!encode_record(next,local_validator_,local_validator_index_,bytes,why)) return false;
    if(!durable_replace(path_,bytes,why) || (post_write_fault_ && !post_write_fault_()) || !lock_->mark_initialized()) { loaded_=false; return fail(why,"durable safety write or post-write verification failed"); }
    record_=std::move(next);
    return true;
}

bool DurableSafetyStore::persist_valid_round_proof(std::span<const VoteMessage> proof,
                                                     std::string* why) {
    if(!loaded_) return fail(why,"safety store must be loaded before recording a valid-round proof");
    if(record_.height==0 || record_.height_committed || proof.size()<kCommitCertificateQuorum ||
       proof.size()>kProtocol4ValidatorCount)
        return fail(why,"valid-round proof requires an active height and three or four votes");
    const Hash32 target=proof.front().block_hash;
    const std::uint32_t proof_round=proof.front().round;
    if(proof.front().step!=VoteStep::Prevote || proof.front().is_nil ||
       proof.front().height!=record_.height || proof_round>=record_.round ||
       std::all_of(target.begin(),target.end(),[](std::uint8_t b){return b==0;}))
        return fail(why,"valid-round proof must be a prior-round non-NIL PREVOTE polka");
    std::vector<PubKey> pubs;
    for(const auto& entry:validator_set_.validators) pubs.push_back(entry.public_key);
    std::array<bool,kProtocol4ValidatorCount> seen{};
    std::size_t external_signers=0;
    for(const auto& vote:proof) {
        if(vote.step!=VoteStep::Prevote || vote.is_nil || vote.height!=record_.height ||
           vote.round!=proof_round || vote.block_hash!=target ||
           vote.validator_index>=seen.size())
            return fail(why,"valid-round proof votes do not agree on one block and round");
        if(seen[vote.validator_index]) return fail(why,"valid-round proof contains a duplicate validator");
        seen[vote.validator_index]=true;
        if(vote.validator_index!=local_validator_index_) ++external_signers;
        if(!validate_vote(vote,chain_id_,genesis_commitment_,pubs,why)) return false;
    }
    if(external_signers<kCommitCertificateQuorum)
        return fail(why,"valid-round proof must be supported by the three other validators");
    if(record_.has_valid_block &&
       (proof_round<record_.valid_round ||
        (proof_round==record_.valid_round && target!=record_.valid_block)))
        return fail(why,"valid-round state cannot move backward or conflict at the same round");
    if(record_.has_valid_block && proof_round==record_.valid_round && target==record_.valid_block)
        return true;

    ConsensusSafetyRecord next=record_;
    next.has_valid_block=true;
    next.valid_block=target;
    next.valid_round=proof_round;
    if(record_.sequence==std::numeric_limits<std::uint64_t>::max())
        return fail(why,"safety record sequence is exhausted");
    next.sequence=record_.sequence+1;
    std::vector<std::uint8_t> bytes;
    if(!encode_record(next,local_validator_,local_validator_index_,bytes,why)) return false;
    if(!durable_replace(path_,bytes,why) || (post_write_fault_ && !post_write_fault_()) || !lock_->mark_initialized()) { loaded_=false; return fail(why,"durable safety write or post-write verification failed"); }
    record_=std::move(next);
    return true;
}

bool DurableSafetyStore::persist_vote(const VoteMessage& vote,std::string* why) {
    if(!loaded_) return fail(why,"safety store must be loaded before signing");
    std::vector<PubKey> pubs;
    for(const auto& entry:validator_set_.validators) pubs.push_back(entry.public_key);
    if(!validate_vote(vote,chain_id_,genesis_commitment_,pubs,why)) return false;
    if(vote.validator_index!=local_validator_index_ || vote.validator_address!=local_validator_)
        return fail(why,"vote signer is not this safety store's local validator");

    ConsensusSafetyRecord next=record_;
    if(next.height==0) {
        next.height=vote.height;
        next.round=vote.round;
    } else if(vote.height<next.height) {
        return fail(why,"refusing to sign an old height");
    } else if(vote.height>next.height) {
        if(vote.height!=next.height+1) return fail(why,"height may advance only one step at a time");
        if(!next.height_committed)
            return fail(why,"the previous height must have a verified commit certificate before signing the next height");
        if(vote.round!=0) return fail(why,"a new height must begin at round zero");
        next=ConsensusSafetyRecord{};
        next.chain_id=chain_id_;
        next.genesis_commitment=genesis_commitment_;
        next.height=vote.height;
        next.round=vote.round;
    } else if(vote.round<next.round) {
        return fail(why,"refusing to sign an old round");
    } else if(vote.round>next.round) {
        if(next.height_committed) return fail(why,"a committed height cannot sign in a later round");
        next.round=vote.round;
        next.has_prevote=false;
        next.prevote=VoteMessage{};
        next.has_precommit=false;
        next.precommit=VoteMessage{};
    }

    bool& present=vote.step==VoteStep::Prevote?next.has_prevote:next.has_precommit;
    VoteMessage& stored=vote.step==VoteStep::Prevote?next.prevote:next.precommit;
    if(present) {
        std::vector<std::uint8_t> old_bytes,new_bytes;
        if(!encode_vote(stored,old_bytes,why) || !encode_vote(vote,new_bytes,why)) return false;
        if(old_bytes==new_bytes) return true; // exact retransmission is idempotent
        return fail(why,"conflicting second vote for the same height, round, and step");
    }
    if(next.height_committed)
        return fail(why,"a committed height cannot sign another vote");
    if(vote.step==VoteStep::Prevote && next.has_locked_block) {
        if(vote.is_nil)
            return fail(why,"a locked validator must PREVOTE its locked block, not NIL");
        if(vote.block_hash!=next.locked_block &&
           (!next.has_valid_block || next.valid_block!=vote.block_hash ||
            next.valid_round<next.locked_round || next.valid_round>=vote.round))
            return fail(why,"conflicting PREVOTE requires a durable prior-round POL at least as new as the lock");
    }
    if(vote.step==VoteStep::Precommit && !next.has_prevote)
        return fail(why,"PRECOMMIT cannot be persisted before this round's PREVOTE");
    if(vote.step==VoteStep::Precommit && !vote.is_nil &&
       (!next.has_locked_block || vote.block_hash!=next.locked_block))
        return fail(why,"non-NIL PRECOMMIT must match the durable locked block");

    present=true;
    stored=vote;
    if(record_.sequence==std::numeric_limits<std::uint64_t>::max())
        return fail(why,"safety record sequence is exhausted");
    next.sequence=record_.sequence+1;
    std::vector<std::uint8_t> bytes;
    if(!encode_record(next,local_validator_,local_validator_index_,bytes,why)) return false;
    if(!durable_replace(path_,bytes,why) || (post_write_fault_ && !post_write_fault_()) || !lock_->mark_initialized()) { loaded_=false; return fail(why,"durable safety write or post-write verification failed"); }
    record_=std::move(next);
    return true;
}

bool DurableSafetyStore::persist_prevote_proof(
    std::span<const VoteMessage> current_round_proof,
    std::string* why) {
    if(!loaded_) return fail(why,"safety store must be loaded before updating lock state");
    if(record_.height_committed) return fail(why,"a committed height cannot accept another PREVOTE polka");
    if(current_round_proof.size()<kCommitCertificateQuorum ||
       current_round_proof.size()>kProtocol4ValidatorCount || record_.height==0)
        return fail(why,"current PREVOTE polka requires an active height and three or four votes");

    const Hash32 target=current_round_proof.front().block_hash;
    const std::uint32_t proof_round=current_round_proof.front().round;
    if(current_round_proof.front().is_nil ||
       current_round_proof.front().step!=VoteStep::Prevote ||
       current_round_proof.front().height!=record_.height ||
       proof_round!=record_.round ||
       std::all_of(target.begin(),target.end(),[](std::uint8_t b){return b==0;}))
        return fail(why,"current PREVOTE polka has the wrong height, round, or target");

    std::vector<PubKey> pubs;
    for(const auto& entry:validator_set_.validators) pubs.push_back(entry.public_key);
    std::array<bool,kProtocol4ValidatorCount> seen{};
    std::size_t external_signers=0;
    bool local_vote_matches=false;
    bool local_vote_seen=false;
    for(const auto& vote:current_round_proof) {
        if(vote.step!=VoteStep::Prevote || vote.is_nil || vote.height!=record_.height ||
           vote.round!=proof_round || vote.block_hash!=target ||
           vote.validator_index>=seen.size())
            return fail(why,"current PREVOTE polka votes do not agree on one block and round");
        if(seen[vote.validator_index])
            return fail(why,"current PREVOTE polka contains a duplicate validator");
        seen[vote.validator_index]=true;
        if(vote.validator_index!=local_validator_index_) {
            ++external_signers;
        } else {
            local_vote_seen=true;
            if(record_.has_prevote) {
                std::vector<std::uint8_t> recorded_bytes,proof_bytes;
                if(!encode_vote(record_.prevote,recorded_bytes,why) ||
                   !encode_vote(vote,proof_bytes,why)) return false;
                local_vote_matches=recorded_bytes==proof_bytes;
            }
        }
        if(!validate_vote(vote,chain_id_,genesis_commitment_,pubs,why)) return false;
    }
    if((!local_vote_seen || !local_vote_matches) &&
       external_signers<kCommitCertificateQuorum)
        return fail(why,"current polka requires three external votes if the local signature is absent or conflicts");

    if(record_.has_valid_block && record_.valid_round==proof_round &&
       record_.valid_block!=target)
        return fail(why,"conflicting PREVOTE polkas at the same height and round");
    if(record_.has_locked_block && record_.locked_round==proof_round &&
       record_.locked_block!=target)
        return fail(why,"conflicting lock certificate at the same height and round");
    if(record_.has_locked_block && record_.locked_block==target &&
       record_.locked_round==proof_round && record_.has_valid_block &&
       record_.valid_block==target && record_.valid_round==proof_round)
        return true;

    ConsensusSafetyRecord next=record_;
    // A verified 3-of-4 polka in this round is itself sufficient to move the lock.
    // A prior-round proof is required earlier, before the local validator PREVOTEs a
    // conflicting proposal; persist_vote enforces that separate rule.
    next.has_valid_block=true;
    next.valid_block=target;
    next.valid_round=proof_round;
    next.has_locked_block=true;
    next.locked_block=target;
    next.locked_round=proof_round;
    if(record_.sequence==std::numeric_limits<std::uint64_t>::max())
        return fail(why,"safety record sequence is exhausted");
    next.sequence=record_.sequence+1;
    std::vector<std::uint8_t> bytes;
    if(!encode_record(next,local_validator_,local_validator_index_,bytes,why)) return false;
    if(!durable_replace(path_,bytes,why) || (post_write_fault_ && !post_write_fault_()) ||
       !lock_->mark_initialized()) {
        loaded_=false;
        return fail(why,"durable safety write or post-write verification failed");
    }
    record_=std::move(next);
    return true;
}

bool DurableSafetyStore::mark_height_committed(std::span<const VoteMessage> commit_proof,
                                                     std::string* why) {
    if(!loaded_) return fail(why,"safety store must be loaded before recording commit");
    if(record_.height==0) return fail(why,"there is no active height to commit");
    if(record_.height_committed) {
        if(commit_proof.empty() || (commit_proof.front().height==record_.height &&
           commit_proof.front().round==record_.commit_round &&
           commit_proof.front().block_hash==record_.committed_block))
            return true;
        return fail(why,"height is already committed to a different block or round");
    }
    if(commit_proof.size()<kCommitCertificateQuorum ||
       commit_proof.size()>kProtocol4ValidatorCount)
        return fail(why,"commit certificate requires three or four PRECOMMIT votes");
    const Hash32 target=commit_proof.front().block_hash;
    const std::uint32_t proof_round=commit_proof.front().round;
    if(commit_proof.front().step!=VoteStep::Precommit || commit_proof.front().is_nil ||
       commit_proof.front().height!=record_.height || proof_round>record_.round ||
       std::all_of(target.begin(),target.end(),[](std::uint8_t b){return b==0;}))
        return fail(why,"commit certificate has the wrong height, round, or block");

    std::vector<PubKey> pubs;
    for(const auto& entry:validator_set_.validators) pubs.push_back(entry.public_key);
    std::array<bool,kProtocol4ValidatorCount> seen{};
    std::size_t external_signers=0;
    bool local_vote_seen=false;
    bool local_vote_conflicts=false;
    for(const auto& vote:commit_proof) {
        if(vote.step!=VoteStep::Precommit || vote.is_nil || vote.height!=record_.height ||
           vote.round!=proof_round || vote.block_hash!=target ||
           vote.validator_index>=seen.size())
            return fail(why,"commit certificate votes do not agree on one block and round");
        if(seen[vote.validator_index])
            return fail(why,"commit certificate contains a duplicate validator");
        seen[vote.validator_index]=true;
        if(vote.validator_index!=local_validator_index_) {
            ++external_signers;
        } else {
            local_vote_seen=true;
            if(proof_round==record_.round && record_.has_precommit) {
                std::vector<std::uint8_t> stored_bytes,proof_bytes;
                if(!encode_vote(record_.precommit,stored_bytes,why) ||
                   !encode_vote(vote,proof_bytes,why)) return false;
                local_vote_conflicts=stored_bytes!=proof_bytes;
            }
        }
        if(!validate_vote(vote,chain_id_,genesis_commitment_,pubs,why)) return false;
    }
    // Every vote in the proof is verified against its validator's key, so a vote carrying this
    // validator's index can only be one it really released for this height, round and block. The
    // record may already have moved past the proof's round - a phase timeout advanced it while the
    // certificate was in flight, and advance_to() then forgets the old round's votes - so the local
    // signature can no longer be compared byte for byte. Treating that as "untracked" and demanding
    // three external votes rejected a valid certificate, froze the node (stopped), and stalled the
    // cluster: the node kept syncing but never voted again, and the others lost their quorum. A
    // proof that carries the local vote and does not contradict the record is accepted; a proof
    // without the local vote still needs the full external quorum.
    if(local_vote_conflicts)
        return fail(why,"commit certificate contradicts the locally recorded precommit");
    if(!local_vote_seen && external_signers<kCommitCertificateQuorum)
        return fail(why,"commit certificate requires three external votes when it does not carry the local vote");

    ConsensusSafetyRecord next=record_;
    next.height_committed=true;
    next.committed_block=target;
    next.commit_round=proof_round;
    if(record_.sequence==std::numeric_limits<std::uint64_t>::max())
        return fail(why,"safety record sequence is exhausted");
    next.sequence=record_.sequence+1;
    std::vector<std::uint8_t> bytes;
    if(!encode_record(next,local_validator_,local_validator_index_,bytes,why)) return false;
    if(!durable_replace(path_,bytes,why) || (post_write_fault_ && !post_write_fault_()) ||
       !lock_->mark_initialized()) {
        loaded_=false;
        return fail(why,"durable commit marker write or post-write verification failed");
    }
    record_=std::move(next);
    return true;
}

ConsensusStateMachine::ConsensusStateMachine(std::string chain_id,
                                             Hash32 genesis_commitment,
                                             ValidatorSetManifest validator_set,
                                             std::uint32_t local_validator_index)
    : chain_id_(std::move(chain_id)),
      genesis_commitment_(genesis_commitment),
      validator_set_(std::move(validator_set)),
      local_validator_index_(local_validator_index) {
    if (validate_validator_set(validator_set_)) {
        for (const auto& entry : validator_set_.validators)
            validator_keys_.push_back(entry.public_key);
    }
}

bool ConsensusStateMachine::restore(const ConsensusSafetyRecord& record,
                                        std::string* why) {
    if(validator_keys_.size()!=kProtocol4ValidatorCount ||
       local_validator_index_>=kProtocol4ValidatorCount)
        return fail(why,"consensus state machine has an invalid validator set or local index");
    if(record.chain_id!=chain_id_ || record.genesis_commitment!=genesis_commitment_ ||
       record.height==0 || record.sequence==0 ||
       record.height>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
       record.round>static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        return fail(why,"durable consensus record belongs to a different chain or has invalid position");
    if(record.has_prevote &&
       (record.prevote.validator_index!=local_validator_index_ ||
        !validate_vote(record.prevote,chain_id_,genesis_commitment_,validator_keys_,why) ||
        record.prevote.step!=VoteStep::Prevote || record.prevote.height!=record.height ||
        record.prevote.round!=record.round))
        return fail(why,"durable PREVOTE cannot restore the local consensus state");
    if(record.has_precommit &&
       (record.precommit.validator_index!=local_validator_index_ ||
        !validate_vote(record.precommit,chain_id_,genesis_commitment_,validator_keys_,why) ||
        record.precommit.step!=VoteStep::Precommit || record.precommit.height!=record.height ||
        record.precommit.round!=record.round || !record.has_prevote))
        return fail(why,"durable PRECOMMIT cannot restore the local consensus state");    if(record.has_locked_block && (!record.has_valid_block ||
       record.valid_round<record.locked_round || record.locked_round>record.round ||
       std::all_of(record.locked_block.begin(),record.locked_block.end(),[](std::uint8_t b){return b==0;})))
        return fail(why,"durable lock and valid-round state are inconsistent");
    if(record.has_valid_block && (record.valid_round>record.round ||
       std::all_of(record.valid_block.begin(),record.valid_block.end(),[](std::uint8_t b){return b==0;})))
        return fail(why,"durable valid block or round is invalid");
    if(record.has_precommit && !record.precommit.is_nil &&
       (!record.has_locked_block || record.precommit.block_hash!=record.locked_block))
        return fail(why,"durable non-NIL PRECOMMIT does not match the lock");
    if(record.height_committed) {
        if(record.commit_round>record.round ||
           std::all_of(record.committed_block.begin(),record.committed_block.end(),[](std::uint8_t b){return b==0;}))
            return fail(why,"durable commit marker is invalid");
    } else if(record.commit_round!=0 ||
              std::any_of(record.committed_block.begin(),record.committed_block.end(),[](std::uint8_t b){return b!=0;})) {
        return fail(why,"uncommitted state contains commit data");
    }

    state_=ConsensusStateSnapshot{};
    state_.height=record.height;
    state_.round=record.round;
    state_.has_locked_block=record.has_locked_block;
    state_.locked_block=record.locked_block;
    state_.locked_round=record.locked_round;
    state_.has_valid_block=record.has_valid_block;
    state_.valid_block=record.valid_block;
    state_.valid_round=record.valid_round;
    proposal_valid_round_.reset();
    prevotes_.clear();
    precommits_.clear();

    if(record.has_prevote) {
        prevotes_[record.round][local_validator_index_]=record.prevote;
        if(!record.prevote.is_nil) {
            state_.has_proposal=true;
            state_.proposal_block=record.prevote.block_hash;
            state_.proposal_valid=true;
            if(record.has_valid_block && record.valid_block==record.prevote.block_hash &&
               record.valid_round<record.round)
                proposal_valid_round_=record.valid_round;
        }
    }
    if(record.has_precommit)
        precommits_[record.round][local_validator_index_]=record.precommit;

    if(record.height_committed) {
        state_.phase=ConsensusPhase::Commit;
        state_.precommit_decided=true;
        state_.precommit_nil=record.has_precommit && record.precommit.is_nil;
        state_.has_committed_block=true;
        state_.committed_block=record.committed_block;
        state_.commit_round=record.commit_round;
    } else if(record.has_precommit) {
        state_.phase=ConsensusPhase::Precommit;
        state_.precommit_decided=true;
        state_.precommit_nil=record.precommit.is_nil;
    } else if(record.has_prevote && record.has_locked_block &&
              record.locked_round==record.round) {
        state_.phase=ConsensusPhase::Precommit;
        state_.precommit_decided=true;
        state_.precommit_nil=false;
    } else if(record.has_prevote || (record.has_locked_block && record.locked_round==record.round)) {
        state_.phase=ConsensusPhase::Prevote;
        state_.precommit_decided=false;
        state_.precommit_nil=true;
    } else {
        state_.phase=ConsensusPhase::Propose;
        state_.precommit_decided=false;
        state_.precommit_nil=true;
    }
    return true;
}

bool ConsensusStateMachine::start_height(std::uint64_t height,std::string* why) {
    if(validator_keys_.size()!=kProtocol4ValidatorCount || local_validator_index_>=kProtocol4ValidatorCount)
        return fail(why,"consensus state machine has an invalid validator set or local index");
    if (height==0 || (state_.height!=0 && height!=state_.height+1))
        return fail(why,"consensus height must advance exactly one step");
    if (state_.height!=0 && state_.phase!=ConsensusPhase::Commit)
        return fail(why,"next height cannot start before the current height commits");
    state_=ConsensusStateSnapshot{};
    state_.height=height;
    state_.round=0;
    state_.phase=ConsensusPhase::Propose;
    prevotes_.clear();
    precommits_.clear();
    proposal_valid_round_.reset();
    return true;
}

bool ConsensusStateMachine::has_prevote_quorum(std::uint32_t round,const Hash32& block_hash) const {
    if(state_.has_valid_block && state_.valid_round==round && state_.valid_block==block_hash)
        return true;
    const auto it=prevotes_.find(round);
    if(it==prevotes_.end()) return false;
    if(local_validator_index_>=kProtocol4ValidatorCount) return false;
    std::size_t count=0;
    for(const auto& vote:it->second)
        if(vote && !vote->is_nil && vote->block_hash==block_hash) ++count;
    // A conflicting local vote is naturally excluded from this matching-block count.
    return count>=kCommitCertificateQuorum;
}

void ConsensusStateMachine::enter_round(std::uint32_t round) {
    state_.round=round;
    prevotes_.clear();
    precommits_.clear();
    state_.phase=ConsensusPhase::Propose;
    state_.has_proposal=false;
    state_.proposal_block=Hash32{};
    state_.proposal_valid=false;
    state_.precommit_nil=true;
    state_.precommit_decided=false;
    proposal_valid_round_.reset();
}

bool ConsensusStateMachine::accept_proposal(std::uint64_t height,
                                             std::uint32_t round,
                                             std::uint32_t proposer_index,
                                             std::uint32_t expected_proposer_index,
                                             const Hash32& block_hash,
                                             bool block_valid,
                                             std::optional<std::uint32_t> valid_round,
                                             std::string* why) {
    if(state_.phase!=ConsensusPhase::Propose || height!=state_.height || round!=state_.round)
        return fail(why,"proposal does not match the current PROPOSE state");
    if(proposer_index>=kProtocol4ValidatorCount || proposer_index!=expected_proposer_index)
        return fail(why,"proposal was not sent by the deterministic proposer");
    if(std::all_of(block_hash.begin(),block_hash.end(),[](std::uint8_t b){return b==0;}))
        return fail(why,"proposal block hash must not be zero");
    state_.has_proposal=true;
    state_.proposal_block=block_hash;
    state_.proposal_valid=block_valid;
    proposal_valid_round_.reset();
    if(block_valid && valid_round && *valid_round<round &&
       has_prevote_quorum(*valid_round,block_hash))
        proposal_valid_round_=valid_round;
    state_.phase=ConsensusPhase::Prevote;
    state_.precommit_nil=true;
    state_.precommit_decided=false;
    evaluate_current_round_votes();
    return true;
}

void ConsensusStateMachine::evaluate_current_round_votes() {
    const auto quorum_for=[](const VoteSlots& votes,bool nil,const Hash32& target) {
        std::size_t count=0;
        for(const auto& item:votes)
            if(item && item->is_nil==nil && (nil || item->block_hash==target)) ++count;
        return count>=kCommitCertificateQuorum;
    };

    const auto local_round=prevotes_.find(state_.round);
    const bool local_prevoted=local_round!=prevotes_.end() &&
                              local_round->second[local_validator_index_].has_value();
    const bool persisted_current_polka=state_.has_valid_block && state_.has_locked_block &&
        state_.valid_round==state_.round && state_.locked_round==state_.round;

    if(state_.phase==ConsensusPhase::Prevote && local_prevoted && persisted_current_polka) {
        state_.phase=ConsensusPhase::Precommit;
        state_.precommit_nil=false;
        state_.precommit_decided=true;
    }

    if(state_.phase==ConsensusPhase::Prevote || state_.phase==ConsensusPhase::Precommit) {
        const auto found=prevotes_.find(state_.round);
        if(found!=prevotes_.end()) {
            const VoteSlots& slots=found->second;
            const bool decision_was_made=state_.precommit_decided;
            if(quorum_for(slots,true,Hash32{})) {
                if(!decision_was_made && local_prevoted) {
                    state_.phase=ConsensusPhase::Precommit;
                    state_.precommit_nil=true;
                    state_.precommit_decided=true;
                }
            } else {
                Hash32 polka{};
                bool has_polka=false;
                for(const auto& item:slots) {
                    if(item && !item->is_nil && quorum_for(slots,false,item->block_hash)) {
                        polka=item->block_hash;
                        has_polka=true;
                        break;
                    }
                }
                if(has_polka) {
                    state_.has_valid_block=true;
                    state_.valid_block=polka;
                    state_.valid_round=state_.round;
                    state_.has_locked_block=true;
                    state_.locked_block=polka;
                    state_.locked_round=state_.round;
                    if(!decision_was_made && local_prevoted) {
                        state_.phase=ConsensusPhase::Precommit;
                        state_.precommit_nil=false;
                        state_.precommit_decided=true;
                    }
                }
            }
        }
    }

    if(state_.phase==ConsensusPhase::Precommit) {
        const auto found=precommits_.find(state_.round);
        if(found!=precommits_.end()) {
            for(const auto& item:found->second) {
                if(item && !item->is_nil && quorum_for(found->second,false,item->block_hash)) {
                    state_.phase=ConsensusPhase::Commit;
                    state_.has_committed_block=true;
                    state_.committed_block=item->block_hash;
                    state_.commit_round=state_.round;
                    break;
                }
            }
        }
    }
}

bool ConsensusStateMachine::observe_vote(const VoteMessage& vote,std::string* why) {
    if(state_.height==0 || vote.height!=state_.height || vote.round!=state_.round)
        return fail(why,"vote is not for the current height and round");
    if(validator_keys_.size()!=kProtocol4ValidatorCount ||
       !validate_vote(vote,chain_id_,genesis_commitment_,validator_keys_,why))
        return false;
    auto& rounds=vote.step==VoteStep::Prevote?prevotes_:precommits_;
    auto& slots=rounds[vote.round];
    auto& slot=slots[vote.validator_index];
    if(slot) {
        std::vector<std::uint8_t> old_bytes,new_bytes;
        if(!encode_vote(*slot,old_bytes,why) || !encode_vote(vote,new_bytes,why)) return false;
        if(old_bytes==new_bytes) return true;
        return fail(why,"validator sent conflicting votes for the same height, round, and step");
    }
    if(vote.validator_index==local_validator_index_) {
        if(vote.step==VoteStep::Prevote) {
            const bool permitted=vote.is_nil?may_prevote_nil():may_prevote(vote.block_hash);
            if(!permitted) return fail(why,"local PREVOTE violates the current proposal or lock");
        } else {
            if(!state_.precommit_decided || vote.is_nil!=state_.precommit_nil ||
               (!vote.is_nil && (!state_.has_locked_block || vote.block_hash!=state_.locked_block)))
                return fail(why,"local PRECOMMIT violates the decided block or NIL outcome");
        }
    }
    slot=vote;
    evaluate_current_round_votes();
    return true;
}

bool ConsensusStateMachine::on_timeout(std::string* why) {
    if(state_.height==0) return fail(why,"no active consensus height");
    switch(state_.phase) {
    case ConsensusPhase::Propose:
        state_.phase=ConsensusPhase::Prevote;
        state_.proposal_valid=false;
        state_.precommit_nil=true;
        evaluate_current_round_votes();
        return true;
    case ConsensusPhase::Prevote: {
        const auto it=prevotes_.find(state_.round);
        if(it==prevotes_.end() || !it->second[local_validator_index_])
            return fail(why,"local PREVOTE must be durably recorded before its phase timeout");
        state_.phase=ConsensusPhase::Precommit;
        state_.precommit_nil=true;
        state_.precommit_decided=true;
        evaluate_current_round_votes();
        return true;
    }
    case ConsensusPhase::Precommit: {
        const auto it=precommits_.find(state_.round);
        if(it==precommits_.end() || !it->second[local_validator_index_])
            return fail(why,"local PRECOMMIT must be durably recorded before advancing the round");
        if(state_.round==static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
            return fail(why,"consensus round is exhausted");
        enter_round(state_.round+1);
        return true;
    }
    case ConsensusPhase::Commit:
        return fail(why,"a committed height cannot advance by timeout");
    }
    return fail(why,"unknown consensus phase");
}

bool ConsensusStateMachine::may_prevote(const Hash32& block_hash) const noexcept {
    if(state_.phase!=ConsensusPhase::Prevote) return false;
    if(state_.has_locked_block) {
        const bool valid_unlock_proposal=state_.proposal_valid && state_.has_proposal &&
            state_.proposal_block!=state_.locked_block && proposal_valid_round_ &&
            *proposal_valid_round_>=state_.locked_round;
        if(valid_unlock_proposal) return block_hash==state_.proposal_block;
        return block_hash==state_.locked_block;
    }
    return state_.proposal_valid && state_.has_proposal && state_.proposal_block==block_hash;
}

bool ConsensusStateMachine::may_prevote_nil() const noexcept {
    return state_.phase==ConsensusPhase::Prevote && !state_.has_locked_block &&
           (!state_.has_proposal || !state_.proposal_valid);
}

bool ConsensusStateMachine::may_precommit(const Hash32& block_hash) const noexcept {
    return state_.phase==ConsensusPhase::Precommit && !state_.precommit_nil &&
           state_.has_locked_block && state_.locked_block==block_hash;
}

} // namespace taz