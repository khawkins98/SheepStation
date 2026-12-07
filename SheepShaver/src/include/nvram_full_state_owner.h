#ifndef NS_NVRAM_FULL_STATE_OWNER_H
#define NS_NVRAM_FULL_STATE_OWNER_H
#include "nvram_store.h"

namespace ns_nvram {
// This is an unexposed host transaction owner. It neither flushes a guest nor
// binds the runtime. Only the fixed Rust bridge can mint its actual profile
// projection; caller-authored role lists, hashes and launch leases are not inputs.
class FullStateOwner final {
public:
    class VerifiedArchive;
    class RestoreTicket;
    class ResumeTicket;
    struct Result {
        Error error = Error::ok;
        // Set from actual effects, including uncertain CAS publication. Consumers
        // must preserve preparations and the admission barrier when this is true.
        bool visible_indeterminate = false;
    };
    static Result acquire(int library_directory_fd, const std::string &profile_id,
                          std::unique_ptr<FullStateOwner> &out,
                          Fault fault = nullptr, void *context = nullptr);
    static Result acquire_resume(int library_directory_fd, const std::string &profile_id,
                                 std::unique_ptr<FullStateOwner> &out,
                                 Fault fault = nullptr, void *context = nullptr);
    ~FullStateOwner();
    FullStateOwner(const FullStateOwner &) = delete;
    FullStateOwner &operator=(const FullStateOwner &) = delete;

    Result archive(std::string &published_component);
    Result verify_archive(int archive_directory_fd,
                          std::unique_ptr<VerifiedArchive> &out);
    Result prepare_restore(std::unique_ptr<VerifiedArchive> source,
                           std::unique_ptr<RestoreTicket> &out);
    Result execute_restore(std::unique_ptr<RestoreTicket> consumed);
    Result prepare_resume(const std::string &journal_component,
                          std::unique_ptr<ResumeTicket> &out);
    Result execute_resume(std::unique_ptr<ResumeTicket> consumed);

private:
    friend class Store;
    struct Impl;
    struct NativeRestoreAuthority {
        const Store *store = nullptr;
        std::string epoch;
        Bytes state, previous;
        bool previous_present = false;
        bool resume = false, state_installed = false, previous_installed = false;
        int prepared_directory = -1;
    };
    explicit FullStateOwner(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
    // Store may inspect only this owner's live private restore authority. It
    // checks this exact held Store, baseline, archive, epoch and durable barrier;
    // no bytes/id/generation overload exists to bypass those checks.
    Result verify_archive_contents(int, std::unique_ptr<VerifiedArchive> &, bool require_destination);
    Error validate_native_restore_boundary(const Store &) const;
    const NativeRestoreAuthority *native_restore_authority(const Store &, bool require_barrier) const;
};

class FullStateOwner::VerifiedArchive final {
public:
    ~VerifiedArchive();
    VerifiedArchive(const VerifiedArchive &) = delete;
    VerifiedArchive &operator=(const VerifiedArchive &) = delete;
private:
    friend class FullStateOwner;
    struct Impl;
    explicit VerifiedArchive(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
class FullStateOwner::RestoreTicket final {
public:
    ~RestoreTicket();
    RestoreTicket(const RestoreTicket &) = delete;
    RestoreTicket &operator=(const RestoreTicket &) = delete;
private:
    friend class FullStateOwner;
    struct Impl;
    explicit RestoreTicket(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
class FullStateOwner::ResumeTicket final {
public:
    ~ResumeTicket();
    ResumeTicket(const ResumeTicket &) = delete;
    ResumeTicket &operator=(const ResumeTicket &) = delete;
private:
    friend class FullStateOwner;
    struct Impl;
    explicit ResumeTicket(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
} // namespace ns_nvram
#endif
