#ifndef NS_NVRAM_STORE_H
#define NS_NVRAM_STORE_H
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
namespace ns_nvram {
using Bytes = std::vector<uint8_t>;
enum class Error {
    ok,
    missing,
    invalid,
    version,
    layout,
    identity,
    conflict,
    busy,
    io,
    indeterminate
};
struct Snapshot {
    std::string identity;
    uint64_t generation;
    Bytes payload;
};
// Layout admission is explicit: synthetic bytes never become a device image.
enum class Layout : uint32_t { synthetic = 1, core99_parameter_banks = 2 };
constexpr size_t parameter_bytes = 0x4000;
constexpr size_t context_digest_bytes = 64;
constexpr size_t parameter_payload_bytes = context_digest_bytes + parameter_bytes;
constexpr uint32_t synthetic_layout = 1;
constexpr size_t max_payload = 1024 * 1024;
Error encode_for_layout(const Snapshot &, Layout, Bytes &);
Error decode_for_layout(const Bytes &, const std::string &identity, Layout, Snapshot &);
Error encode(const Snapshot &, Bytes &);
Error decode(const Bytes &, const std::string &identity, Snapshot &);
// Test seam: called before each syscall stage. Return a positive errno to fail, zero normally, or
// -1 to limit read/write to three bytes (short-I/O control), or -2 to return zero bytes. The caller
// serializes all Store methods. A test can terminate its own child here to exercise actual crash
// boundaries.
using Fault = int (*)(const char *stage, void *context);
class FullStateOwner;
class Store {
  public:
    Store();
    ~Store();
    Store(const Store &) = delete;
    Store &operator=(const Store &) = delete;
    Error open_owned(const std::string &directory, const std::string &identity,
                     Fault fault = nullptr, void *context = nullptr);
    Error open_owned_layout(const std::string &directory, const std::string &identity,
                            Layout layout, Fault fault = nullptr, void *context = nullptr);
    std::shared_ptr<const Snapshot> snapshot() const {
        return poisoned_ ? nullptr : current_;
    }
    Error commit(uint64_t expected_generation, const Bytes &payload);
    // Serialized lifecycle I/O under the continuously held owner.lock. Re-read
    // the actual envelope and compare it with the committed snapshot; this is
    // not a cached success receipt or authority to initialize missing storage.
    // Refusal preserves out. Failed verification quarantines this open session.
    Error verify_current(std::shared_ptr<const Snapshot> &out);
    void close();

  private:
    friend class FullStateOwner;
    struct PreparedRestore {
        const FullStateOwner *owner = nullptr;
        std::string epoch;
        Bytes state, previous;
        bool previous_present = false;
        bool state_installed = false, previous_installed = false;
        int directory = -1;
        uint64_t state_device=0,state_inode=0,previous_device=0,previous_inode=0;
        std::shared_ptr<const Snapshot> selected;
        ~PreparedRestore();
    };
    // Exact archive restore is a separate authority from commit(expected + 1).
    // These methods retain the same owner.lock and accept only a concrete live
    // FullStateOwner; a caller cannot authorize restore with bytes or a hash.
    Error prepare_full_restore(const FullStateOwner &, std::unique_ptr<PreparedRestore> &);
    Error install_full_restore(PreparedRestore &);
    Error verify_full_restore(PreparedRestore &);
    void discard_full_restore(std::unique_ptr<PreparedRestore> &);
    Error open_full_state_resume_at(int native_directory_fd, const std::string &identity, Fault, void *);
    Error open_full_state_owned_at(int native_directory_fd, const std::string &identity,
                                   Fault, void *);
    Error open_owned_directory(int consumed_directory_fd, const std::string &identity,
                               Layout, Fault, void *, bool require_current);
    int directory_, lock_;
    std::string identity_;
    Layout layout_ = Layout::synthetic;
    std::shared_ptr<const Snapshot> current_;
    bool poisoned_;
    Fault fault_;
    void *context_;
    int fault(const char *);
    Error load(const char *, Bytes &);
    Error publish(const char *, const Bytes &, bool &renamed);
};
} // namespace ns_nvram
#endif
