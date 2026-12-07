#ifndef NS_NVRAM_RECOVERY_OWNER_H
#define NS_NVRAM_RECOVERY_OWNER_H
#include "nvram_launch_owner.h"
#include "nvram_firmware_transaction.h"
#include <map>
namespace ns_nvram {
extern const char recovery_marker_name[];
extern const char recovery_factory_payload_sha256[];
enum class RecoveryFileKind { missing, regular, symlink, directory, other };
struct RecoveryFileFact {
    std::string name, sha256;
    RecoveryFileKind kind = RecoveryFileKind::missing;
    Error read_error = Error::missing;
    uint64_t bytes = 0, device = 0, inode = 0, links = 0;
    bool within_read_bound = true;
};
struct RecoverySnapshotFact {
    Error codec_error = Error::missing;
    std::shared_ptr<const Snapshot> decoded;
    bool identity_matches_intent = false, context_matches_intent = false;
    bool banks_checked = false;
    ns_nvram_firmware_txn::Result bank_result = ns_nvram_firmware_txn::Result::size;
    ns_nvram_firmware_txn::Selection selected{0,0};
};
// An inspection is evidence, never an admission/repair result. Missing authority,
// corrupt envelope, invalid banks and lineage mismatch remain separate facts.
struct RecoveryInspection {
    std::string owner_epoch;
    std::vector<RecoveryFileFact> files;
    RecoverySnapshotFact current, previous;
    Error intent_error = Error::missing;
    CreationIntent intent;
    bool identity_view_matches = false, creation_view_matches = false;
    bool receipt_matches_policy = false, generation_one_checked = false, generation_one_matches_genesis = false;
    bool marker_present = false, identity_marker_present = false, within_limits = true;
    Error marker_error = Error::missing;
};
// Schema1 facts only, with byte names hex-encoded; never a mutation authority.
std::string recovery_inspection_json(const RecoveryInspection &);
struct RecoveryArtifactRecord {
    std::string name, sha256;
    uint64_t bytes=0,device=0,inode=0;
};
struct RecoveryPlanRecord {
    uint32_t operation=1;
    std::string nonce,owner_epoch,id,context_sha256;
    std::string current_sha256,identity_sha256,creation_sha256,intent_sha256,receipt_sha256,previous_sha256;
    std::string original_plan_sha256;
    uint64_t previous_bytes=0,current_bytes=0,generation=0;
    bool previous_present=false;
    uint64_t current_device=0,current_inode=0,directory_device=0,directory_inode=0;
    uint64_t owner_device=0,owner_inode=0,transition_device=0,transition_inode=0;
    std::vector<RecoveryArtifactRecord> artifacts;
};
Error encode_recovery_plan(const RecoveryPlanRecord &,Bytes &);
Error decode_recovery_plan(const Bytes &,RecoveryPlanRecord &);
struct RecoveryHistory {
    bool archive_valid=false,completion_valid=false,current_matches_baseline=false;
    bool pending_marker=false,identity_marker=false;
    std::string nonce,original_plan_sha256;
};
class RecoveryExecution;
class ColdRecoveryOwner {
public:
    ColdRecoveryOwner() = default;
    ~ColdRecoveryOwner() { close(); }
    ColdRecoveryOwner(const ColdRecoveryOwner &) = delete;
    ColdRecoveryOwner &operator=(const ColdRecoveryOwner &) = delete;
    // Consumes explicit fd>=64, even on refusal. No namespace/Store constructor,
    // formatter, fallback to previous or implicit recovery. owner.lock alone may
    // be created as stable cooperative coordination, never device data.
    Error open(const std::string &bundle_directory, int transition_fd, Fault = nullptr, void * = nullptr);
    Error inspect(std::shared_ptr<const RecoveryInspection> &out);
    Error prepare_keep_current(Bytes &wire);
    Error prepare_resume(const std::string &nonce,Bytes &wire);
    Error execute(const Bytes &wire);
    Error inspect_history(const std::string &nonce,RecoveryHistory &out);
    void close();
private:
    friend class RecoveryExecution;
    struct Issued;
    std::map<std::string,std::shared_ptr<Issued>> issued_;
    int bundle_ = -1, directory_ = -1, transition_ = -1, lock_ = -1;
    uint64_t directory_device_ = 0, directory_inode_ = 0;
    uint64_t lock_device_ = 0, lock_inode_ = 0;
    uint64_t transition_device_ = 0, transition_inode_ = 0;
    bool healthy_ = false;
    std::string epoch_;
    Fault fault_ = nullptr; void *arg_ = nullptr;
    int fault(const char *stage) const { return fault_ ? fault_(stage,arg_) : 0; }
    Error validate_ownership();
    Error validate_library_settled() const;
    RecoveryFileFact read_file(const std::string &, size_t limit, Bytes &, size_t &budget) const;
};
} // namespace ns_nvram
#endif
