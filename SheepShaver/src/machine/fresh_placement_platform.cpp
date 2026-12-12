/* The only allocation-history creators. They perform the real kernel effects;
 * neither a successful-looking caller boolean nor an arbitrary address grants
 * a root. This is historical provenance, not a later host-map oracle. */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include "fresh_placement_history.hpp"
#include "vm_alloc.h"

namespace newsheep { namespace placement {
int acquire_main_ram(uint32_t guest, void *host, size_t size)
{
    History &h = history();
    const bool first = !h.roots_n_ && !h.init_n_ && !h.poisoned_ &&
        size && uint64_t(guest) + size <= UINT64_C(0x100000000) &&
        uintptr_t(host) <= UINTPTR_MAX - size;
    if (!first) h.poison();
    const int result = vm_acquire_fixed(host, size);
    if (result < 0) { h.poison(); return result; }
    // vm_acquire_fixed returns success only after VM_PAGE_DEFAULT (RW).
    if (first) {
        h.roots_[0] = {guest, uintptr_t(host), size, 1};
        h.roots_n_ = 1;
    }
    return result;
}
}}
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
namespace newsheep { namespace placement {
bool map_arena(void *rw_host, void *rx_host, size_t size, int *stage, int *error)
{
    History &h = history();
    const bool eligible = !h.poisoned_ && !h.init_n_ && h.roots_n_ == 1 &&
        size == 0x100000 && h.owns(0x00f00000, uintptr_t(rw_host), size) &&
        !History::overlap(h.roots_[0].host, h.roots_[0].size, uintptr_t(rx_host), size) &&
        uintptr_t(rx_host) <= UINTPTR_MAX - size;
    if (!eligible) h.poison();
    /* EMULATED_PPC reads guest 68k/PPC opcodes from the arena alias as data
     * only (compiled native code executes strictly from MAP_JIT). Hardened
     * Runtime with allow-jit-only (no allow-unsigned-executable-memory) sends
     * SIGKILL on the first fault of any non-MAP_JIT VM_PROT_EXECUTE page. */
    memory_object_size_t esz = size;
    mem_entry_name_port_t ent = MACH_PORT_NULL;
    kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &esz, 0,
        MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
        &ent, MACH_PORT_NULL);
    int step = 1;
    if (kr == KERN_SUCCESS && esz >= size) {
        mach_vm_address_t rw = (mach_vm_address_t)rw_host;
        step = 2;
        kr = mach_vm_map(mach_task_self(), &rw, size, 0,
            VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, ent, 0, FALSE,
            VM_PROT_READ | VM_PROT_WRITE,
            VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
        if (kr == KERN_SUCCESS) {
            mach_vm_address_t rx = (mach_vm_address_t)rx_host;
            step = 3;
            kr = mach_vm_map(mach_task_self(), &rx, size, 0,
                VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, ent, 0, FALSE,
                VM_PROT_READ,
                VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
        }
    } else if (kr == KERN_SUCCESS) kr = KERN_NO_SPACE;
    if (ent != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), ent);
    if (stage) *stage = step;
    if (error) *error = kr;
    if (kr != KERN_SUCCESS) { h.poison(); return false; }
    if (eligible) {
        h.roots_[1] = {0x00f00000, uintptr_t(rw_host), size, 2};
        h.roots_n_ = 2;
    }
    return true;
}
}}
#endif
