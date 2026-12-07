#ifndef NS_SOURCE_ROUTE_ACCESS_H
#define NS_SOURCE_ROUTE_ACCESS_H
#include <stdint.h>
/* #1440 records the actual accessor's selected backing before dereference.
 * A selected pointer is neither an architectural PA nor a completion receipt.
 * TLS confines the active token to the CPU executing the paired handler. */
enum NsSourceBacking {
    NS_SOURCE_FALLBACK=0, NS_SOURCE_ARENA_EMU=1, NS_SOURCE_TAIL=2,
    NS_SOURCE_FORGE=3, NS_SOURCE_LOWMEM=4, NS_SOURCE_SHADOW_EMU=5,
    NS_SOURCE_SUBPAGE_FALLTHROUGH=6
};
extern thread_local bool ns_source_route_access_active;
void ns_source_route_note_access(uint32_t pc,uint32_t msr,uint32_t ea,
                                uint32_t width,uintptr_t pointer,unsigned reason);
static inline uint8_t *ns_source_route_selected(uint8_t *pointer,uint32_t pc,
        uint32_t msr,uint32_t ea,uint32_t width,unsigned reason) {
    if (__builtin_expect(ns_source_route_access_active,0))
        ns_source_route_note_access(pc,msr,ea,width,(uintptr_t)pointer,reason);
    return pointer;
}
#endif
