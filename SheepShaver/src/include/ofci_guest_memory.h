#ifndef NEWSHEEP_OFCI_GUEST_MEMORY_H
#define NEWSHEEP_OFCI_GUEST_MEMORY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Policy caps, not Open Firmware or PowerPC architectural constants. */
enum { NS_OFCI_GUEST_MEMORY_ABI = 1, NS_OFCI_MAX_OUTPUTS = 8,
       NS_OFCI_MAX_BUFFER_BYTES = 1024 * 1024, NS_OFCI_MAX_RAM_PAGES = 512 };
typedef struct NsOfGuestInvocation NsOfGuestInvocation;
typedef struct NsOfGuestWritePlan NsOfGuestWritePlan;
typedef struct NsOfGuestSpan { uint32_t ea; uint32_t length; } NsOfGuestSpan;
typedef struct NsOfGuestOutput { const void *bytes; uint32_t length; } NsOfGuestOutput;
typedef enum NsOfGuestMemoryStatus {
    NS_OF_GUEST_MEMORY_OK = 0,
    NS_OF_GUEST_MEMORY_REFUSED = 1,
    /* No ordinary guest retry/status publication is permitted. */
    NS_OF_GUEST_MEMORY_UNREPORTED_FATAL = 2
} NsOfGuestMemoryStatus;

typedef struct NsOfGuestMemoryProvider {
    uint32_t abi;
    uint32_t struct_size;
    void *opaque; /* borrowed provider owner, must outlive the bound OF context */
    NsOfGuestMemoryStatus (*begin)(void *, NsOfGuestInvocation **);
    /* Inputs only: excludes return slots and writable-only output buffers.
     * Records actual RAM input bindings for the later physical alias check.
     * Caller discards destination bytes on failure. No host pointer retained. */
    NsOfGuestMemoryStatus (*read_copy)(void *, NsOfGuestInvocation *,
                                     uint32_t ea, uint32_t length, void *destination);
    /* One plan/cohort per invocation, only after all read_copy calls finish.
     * Plans full declared output spans; does not read them or set output C.
     * Reject virtual/physical input-output and output-output overlap. */
    NsOfGuestMemoryStatus (*plan_write)(void *, NsOfGuestInvocation *,
                                      const NsOfGuestSpan *, uint32_t count,
                                      NsOfGuestWritePlan **);
    /* Fresh walks/permissions/ownership, even if memo epoch is unchanged.
     * Called before durability; caller cannot supply a substitute epoch. */
    NsOfGuestMemoryStatus (*revalidate)(void *, NsOfGuestWritePlan *);
    /* SAME count and order as plan_write. Each actual length <= planned
     * length; copies only that prefix (zero allowed), leaves tail untouched.
     * Revalidates the ENTIRE planned cohort before any guest output write.
     * REFUSED guarantees no guest output write; an unexpected fault once
     * publication starts is fatal/unreported, never recoverable success.
     * Consume once. No independent per-cell/result commit or implicit retry. */
    NsOfGuestMemoryStatus (*commit)(void *, NsOfGuestWritePlan *,
                                  const NsOfGuestOutput *, uint32_t count);
    void (*release_plan)(void *, NsOfGuestWritePlan *);
    void (*end)(void *, NsOfGuestInvocation *);
} NsOfGuestMemoryProvider;

/* All calls are serialized on the owning CPU/firmware invocation thread;
 * no nested guest execution or invocation and no device lock across persist.
 * Opaque plans bind provider owner, CPU owner/scope, architecture, physical
 * geometry/registry and firmware epochs and per-page mapping/permissions.
 * They contain no retained host pointer. Missing authenticated CPU/preboot
 * authority refuses, never derives identity mapping from a flat host alias.
 * Nonempty spans reject null/sentinel and overflow; zero-length is no access.
 * No C++ exception crosses the ABI. A poisoned/fatal invocation cannot seal.
 */
#ifdef __cplusplus
}
#endif
#endif
