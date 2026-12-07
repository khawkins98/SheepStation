#ifndef WP4_CONTEXT_NATIVE_H
#define WP4_CONTEXT_NATIVE_H
#include <cstdint>
#include "wp4_context_return.h"
#include "wp4_ext_trial.h"
struct powerpc_registers;
extern "C" {
extern uint64_t ns_wp4_native_fault_ordinal;
extern uint32_t ns_wp4_native_fault_armed;
unsigned ns_wp4_native_cpu_depth(const powerpc_registers *);
void ns_wp4_context_native_retired(powerpc_registers *, uint64_t, uint32_t, uint32_t,
                                  const void *, uint32_t);
}
extern "C" void ns_wp4_path_native_retired(powerpc_registers *,uint64_t,uint32_t,uint32_t,
                                         const void *,uint32_t);
namespace wp4_context_native {
// The Mach handler runs while the CPU is suspended. An ordinal before/after
// the original word distinguishes a normally retired access from equal bytes
// synthesized by fault recovery. Saturation refuses instead of wrapping to a
// formerly valid token. All operations must remain lock-free in that handler.
static_assert(__atomic_always_lock_free(sizeof(uint64_t), nullptr),
              "WP4 fault witness must be signal-safe and lock-free");
inline void note_fault()
{
    if (!__atomic_load_n(&ns_wp4_native_fault_armed, __ATOMIC_RELAXED) ||
        !wp4_ext_trial::active || !wp4_ext_trial::context_open) return;
    uint64_t old=__atomic_load_n(&ns_wp4_native_fault_ordinal,__ATOMIC_RELAXED);
    while (old!=UINT64_MAX && !__atomic_compare_exchange_n(&ns_wp4_native_fault_ordinal,
            &old,old+1,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED)) {}
}
inline uint32_t access_word(uint32_t opcode)
{
    // The pinned forms use W1, serving base X10, and zero-extended EA W0.
    return ((opcode>>26)==32 ? 0xb8604800u : 0xb8204800u) | (10u<<5) | 1u;
}
enum Refusal : uint32_t { source=1u, access=2u, generation=4u, fault=8u, outside_cache=16u };
inline uint32_t custody_refusal(uint32_t pc,uint32_t opcode,uint32_t current_word,
                    uint64_t generation,uint64_t current_generation,
                    uint64_t fault_before,uint64_t fault_after)
{
    const int step=wp4_context_return::site_at(pc);
    return ((step<0 || opcode!=wp4_context_return::sites[step].word) ? source : 0u) |
           (current_word!=access_word(opcode) ? access : 0u) |
           ((generation==UINT64_MAX || generation!=current_generation) ? Refusal::generation : 0u) |
           ((fault_before==UINT64_MAX || fault_before!=fault_after) ? fault : 0u);
}
inline bool custody(uint32_t pc,uint32_t opcode,uint32_t word,uint64_t generation,
                    uint64_t current_generation,uint64_t before,uint64_t after)
{ return !custody_refusal(pc,opcode,word,generation,current_generation,before,after); }
}
#endif
