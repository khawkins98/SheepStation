#ifndef NEWSHEEP_CORE99_NATIVE_ROUTE_HPP
#define NEWSHEEP_CORE99_NATIVE_ROUTE_HPP
#include "guest_data_mmu.hpp"

// Compiler policy changes only with a stopped-CPU full-cache barrier. C linkage
// lets the standalone emitted-code harness exercise the production policy.
extern "C" bool ns_core99_native_engine_active();

namespace newsheep { namespace core99 {

enum class NativeGuard { LegacyExcluded, CanonicalRequired, Refused };
// CPU-thread classification only, no device calls or R/C writes. Every call
// consumes fresh architecture/PTE state; no negative memo is retained.
NativeGuard classify_native_live(uint32_t ea, uint32_t width, bool write,
                                uint32_t pc, uint32_t msr);


// CPU execution thread only. Consumes the original EA, not a pre-resolved PA or
// caller-supplied CPU snapshot. The engine must classify BEFORE
// legacy EA-MMIO/host fast paths; no default enablement ships here.
// The canonical transaction may resolve a changed mapping to ordinary RAM,
// deliver a genuine architectural fault, or refuse unavailable authority.
nkdr::DataTransactionResult execute_native_live(const nkdr::DataAccessRequest &);

} }
#endif
