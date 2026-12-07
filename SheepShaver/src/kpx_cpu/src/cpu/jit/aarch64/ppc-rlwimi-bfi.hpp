#ifndef PPC_RLWIMI_BFI_HPP
#define PPC_RLWIMI_BFI_HPP

#include <stdint.h>

/* A non-wrapping PPC mask whose low bit equals SH inserts source bits starting
 * at bit zero. ARM's 32-bit BFM can do this without a rotate and two masks.
 * Other rotations/masks retain the general emitter: this is an ISA identity,
 * not recognition of one ROM routine. The W form preserves the GPR cache's
 * zero-extension invariant and does not change NZCV. */
static inline bool a64_encode_rlwimi_bfi(uint32_t sh, uint32_t mb, uint32_t me,
                                       unsigned src, unsigned dst, uint32_t *word)
{
    if (!word || sh > 31 || mb > 31 || me > 31 || src > 30 || dst > 30 ||
        mb > me || sh != 31 - me)
        return false;
    *word = 0x33000000u | (((32 - sh) & 31u) << 16) |
            ((me - mb) << 10) | (src << 5) | dst;
    return true;
}

#endif
