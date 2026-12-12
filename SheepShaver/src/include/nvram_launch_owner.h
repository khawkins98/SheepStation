#ifndef NS_NVRAM_LAUNCH_OWNER_H
#define NS_NVRAM_LAUNCH_OWNER_H
#include "nvram_durable_flash.h"

namespace ns_nvram {
// Selected virtual policy only. The native provider must expose parameter banks
// alone; this erased complement is not a historical ROM or board description.
constexpr size_t creation_intent_bytes = 288;
extern const char launch_machine_contract[];
extern const char launch_context_policy[];
extern const char launch_context_digest[];
struct CreationIntent {
    std::string id, transaction, context_sha256;
};
MicronFlash::Image launch_context();
Error encode_creation_intent(const CreationIntent &, Bytes &out);
Error decode_creation_intent(const Bytes &, CreationIntent &out);
std::string launch_sha256(const Bytes &);
std::string creation_identity_json(const CreationIntent &);
std::string creation_journal_json(const CreationIntent &);

struct LaunchOptions {
    std::string directory, id, context_sha256, create_transaction;
    int transition_fd = -1;
    bool erased_genesis = false; // Explicit wire diagnostic; receipt binds its exact initial bytes.
};
// Strict scalar decoder only; caller must separately admit real engine lifecycle.
// No options returns missing. Refusal leaves both outputs untouched.
Error parse_launch_options(const std::vector<std::string> &, LaunchOptions &,
                           std::vector<std::string> &remaining);
const char *launch_error_name(Error);
// Unexposed lifecycle owner, no global constructor or native/OF publication.
// open consumes the explicit dedicated fd>=64 even on refusal. Never LOCK_UN.
// Caller fences CPU/executor and detaches borrowed callbacks before close;
// inability to detach requires retaining ownership and a fatal stop, not close.
class LaunchOwner {
public:
    LaunchOwner() = default;
    ~LaunchOwner() { close(); }
    LaunchOwner(const LaunchOwner &) = delete;
    LaunchOwner &operator=(const LaunchOwner &) = delete;
    Error open(const LaunchOptions &, Fault fault = nullptr, void *arg = nullptr);
    void close();
    // This is validated host lifecycle admission, NOT app Ready/guest acceptance.
    DurableFlash *borrow() { return admitted_ ? &flash_ : nullptr; }
    // Immutable ADMISSION snapshot; not live status after later OF/native writes.
    std::shared_ptr<const Snapshot> snapshot() const { return admitted_ ? snapshot_ : nullptr; }
    // #81: the admission check that refused the last open(), or nullptr after an admitted
    // open. A static string naming one check (e.g. "transition-fd-lock",
    // "storage-lock-not-held"), so a refusal is diagnosable from the log alone.
    // Diagnostic text only: never an admission input.
    const char *refused_check() const { return refused_check_; }
private:
    DurableFlash flash_;
    int transition_ = -1, directory_ = -1;
    bool admitted_ = false;
    const char *refused_check_ = nullptr;
    std::shared_ptr<const Snapshot> snapshot_;
    Fault fault_ = nullptr;
    void *arg_ = nullptr;
    int fault(const char *stage) const { return fault_ ? fault_(stage, arg_) : 0; }
    Error adopt_transition(const std::string &directory);
    Error census() const;
    Error read_record(const char *name, Bytes &out) const;
    Error publish_receipt(const std::string &);
};
} // namespace ns_nvram
#endif
