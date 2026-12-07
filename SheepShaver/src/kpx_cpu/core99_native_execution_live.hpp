#ifndef NEWSHEEP_CORE99_NATIVE_EXECUTION_LIVE_HPP
#define NEWSHEEP_CORE99_NATIVE_EXECUTION_LIVE_HPP
namespace newsheep { namespace nkdr { struct DataAccessRequest; } }
namespace newsheep { namespace core99 { namespace internal {
/* Borrowed, serialized owner callbacks; all are noexcept by contract. No file
 * I/O, guest execution, mapping/JIT policy changes or owner destruction here.
 * can_seal checks strict-context AND provider health/drain. seal commits the
 * one-way durable-owner transition and retires provider firmware authority.
 * pump may enqueue/consume genuine receipts; known device-error status remains
 * healthy, uncertainty/fatal returns false and execution must stop. */
struct NativeExecutionBinding {
    void *opaque;
    bool (*can_seal)(void *);
    bool (*seal)(void *);
    bool (*pump)(void *);
    // Optional typed-OF terminal request query. Runtime consumes only after
    // outer execute returns and then forbids reentry; never close/join here.
    bool (*exit_pending)(void *);
};
/* Init/teardown only under a real stopped-CPU executor fence. Binding must
 * outlive every access and be removed before the borrowed owner is destroyed.
 * No normal binding or default activation is supplied by this module. */
bool bind_native_execution_owner(const NativeExecutionBinding &);
bool unbind_native_execution_owner();
/* Sole actual-execution caller: authenticated guest_dsi_live preflight, before
 * the one canonical transaction; never classification or planning. */
bool native_execution_bound();
bool native_execution_before_live(const nkdr::DataAccessRequest &);
bool native_execution_after_live();
// Actual OF dispatch return only; missing authority cannot request a stop.
bool native_execution_ofci_exit_pending_live();
} } }
#endif
