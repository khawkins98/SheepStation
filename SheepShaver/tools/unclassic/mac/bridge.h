#ifndef UNCLASSIC_BRIDGE_H
#define UNCLASSIC_BRIDGE_H
#include <string.h>
#include "../../guest-tools-launcher/guest_tools_common.h"

/* Guest Tools Settings ABI. The stub saves D2/D3, pushes the Pascal
 * message and copies D0..D3 into caller memory on the guest side. */
static UInt16 stub[] = {
    0x2f02,         /* move.l d2,-(sp) */
    0x2f03,         /* move.l d3,-(sp) */
    0x2f2f, 0x000c, /* move.l 12(sp),-(sp)  -> pstr */
    0x42a7,         /* clr.l  -(sp)         -> dummy return slot */
    0x7000,         /* moveq  #0,d0 */
    0x7200,         /* moveq  #0,d1 */
    0x7400,         /* moveq  #0,d2 */
    0x7600,         /* moveq  #0,d3 */
    0xfe67,         /* M68K_EMUL_OP_DEBUG_STR */
    0x508f,         /* addq.l #8,sp */
    0x226f, 0x0010, /* movea.l 16(sp),a1    -> out_regs */
    0x22c0,         /* move.l d0,(a1)+ */
    0x22c1,         /* move.l d1,(a1)+ */
    0x22c2,         /* move.l d2,(a1)+ */
    0x22c3,         /* move.l d3,(a1)+ */
    0x261f,         /* move.l (sp)+,d3 */
    0x241f,         /* move.l (sp)+,d2 */
    0x4e75          /* rts */
};

_Static_assert(TARGET_CPU_PPC && sizeof(UInt32) == 4, "PPC32 CFM only");

static inline int terminalSession(char operation)
{
    /* On a different Mac the F-line call can cause a system error.
     * Presence only permits the probe. The reply identifies this service. */
    if (!gt_host_present()) return 0;
    UInt32 regs[4] = {0};
    Str255 msg;
    msg[0] = 13;
    memcpy(msg + 1, "[UNCLASSIC1]T", 13);
#ifdef UNCLASSIC_VOLUME
    msg[11] = 'D';
#elif defined(UNCLASSIC_SHELL)
    msg[11] = 'T';
#endif
    msg[13] = operation;
    CallUniversalProc((UniversalProcPtr)(void *)stub, 0x3f1, msg, regs);
    return regs[0] == 0x55430000u;
}

static int transfer(UInt32 regs[4], const char *out, size_t count)
{
    /* The scene client can start with a transfer, without a T request. */
    if (count > 128 || (!out && count) || !gt_host_present()) return -1;
    Str255 msg;
    msg[0] = 13 + count;
#ifdef UNCLASSIC_VOLUME
    if (count > 31) return -1;
    memcpy(msg + 1, out ? "[UNCLASSICD]W" : "[UNCLASSICD]R", 13);
#elif defined(UNCLASSIC_STORE)
    memcpy(msg + 1, out ? "[UNCLASSICS]W" : "[UNCLASSICS]R", 13);
#elif defined(UNCLASSIC_SHELL)
    memcpy(msg + 1, out ? "[UNCLASSICT]W" : "[UNCLASSICT]R", 13);
#elif defined(UNCLASSIC_NOTES)
    memcpy(msg + 1, out ? "[UNCLASSICN]W" : "[UNCLASSICN]R", 13);
#else
    memcpy(msg + 1, out ? "[UNCLASSIC1]W" : "[UNCLASSIC1]R", 13);
#endif
    if (out) memcpy(msg + 14, out, count);
    /* C stack, two pointers, 4-byte result. */
    memset(regs, 0, sizeof(UInt32) * 4);
    CallUniversalProc((UniversalProcPtr)(void *)stub, 0x3f1, msg, regs);
    if ((regs[0] & 0xffffff00u) != 0x55430000u ||
        (regs[0] & 255) > (out ? count : 12)) return -1;
    return regs[0] & 255;
}

#endif
