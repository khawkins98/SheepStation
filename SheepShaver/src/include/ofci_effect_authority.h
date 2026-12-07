#ifndef NS_OFCI_EFFECT_AUTHORITY_H
#define NS_OFCI_EFFECT_AUTHORITY_H
#include <stdint.h>
#include <stdbool.h>
/* Borrowed, serialized owner-lane authority; never a CPU execution callback.
 * prepare reserves every resource needed by finish, but publishes no effect.
 * finish is nonthrowing/nonallocating and cannot fail. False cancels reservation.
 * No guest pointers enter this interface. The engine admits address-space and
 * lifecycle authority explicitly; an unbound interface grants no capability. */
typedef enum {
    OF_EFFECT_CLAIM=1, OF_EFFECT_RELEASE=2,
    OF_EFFECT_QUIESCE=3, OF_EFFECT_EXIT=4
} of_ci_effect_kind;
typedef struct {
    void *owner;
    /* Pure capability query; stable throughout the current invocation. */
    bool (*available)(void *, of_ci_effect_kind);
    /* 0: reserved with nonzero ticket; 1: service refused without effects.
     * claim inputs are virtual address, size, alignment; release address,size.
     * claim result is an actually reserved address, not a translated pointer. */
    int (*prepare)(void *, of_ci_effect_kind, uint32_t, uint32_t, uint32_t,
                   uint32_t *result, uint64_t *ticket);
    void (*finish)(void *, uint64_t ticket, bool delivered);
} of_ci_effect_authority;
#endif
