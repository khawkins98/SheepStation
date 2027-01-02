/*
 * Local (non-shared) OP_DEBUG_STR (0xfe67) register-query helpers for
 * SheepStation Setup and Install SheepStation OS.
 *
 * Kept separate from guest_tools_common.h so shared-headers.json v4 stays
 * byte-identical to the Wave 1.5 pinned SheepStation-Apps bundle.
 */
#ifndef GT_SETTINGS_QUERY_H
#define GT_SETTINGS_QUERY_H

#include "guest_tools_common.h"

enum {
    kGtGsStatusHeader = 0x53010000u,
    kGtGsFlagSheepSslEffective = 1u << 1,
    kGtGsCapHeader = 0x53030000u,
    kGtGsCapFlagEnhanced = 1u << 0
};

#ifndef GT_SETTINGS_QUERY_HOST_TEST
static inline Boolean gt_query_settings_regs(const char *cmd, UInt32 out_regs[4])
{
    static UInt16 stub[] = {
        0x2f02,            /* move.l d2,-(sp) */
        0x2f03,            /* move.l d3,-(sp) */
        0x2f2f, 0x000c,    /* move.l 12(sp),-(sp)  -> pstr */
        0x42a7,            /* clr.l  -(sp)         -> dummy return slot */
        0x7000,            /* moveq  #0,d0 */
        0x7200,            /* moveq  #0,d1 */
        0x7400,            /* moveq  #0,d2 */
        0x7600,            /* moveq  #0,d3 */
        kGtHostCallOpcode, /* M68K_EMUL_OP_DEBUG_STR (0xfe67) */
        0x508f,            /* addq.l #8,sp */
        0x226f, 0x0010,    /* movea.l 16(sp),a1    -> out_regs */
        0x22c0,            /* move.l d0,(a1)+ */
        0x22c1,            /* move.l d1,(a1)+ */
        0x22c2,            /* move.l d2,(a1)+ */
        0x22c3,            /* move.l d3,(a1)+ */
        0x261f,            /* move.l (sp)+,d3 */
        0x241f,            /* move.l (sp)+,d2 */
        0x4e75             /* rts */
    };
    static Boolean cache_synced = false;
    Str255 pstr;

    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
    if (cmd == NULL || !gt_host_present()) {
        return false;
    }
    gt_cstr_to_pstr(cmd, pstr);
    if (!cache_synced) {
        MakeDataExecutable(stub, sizeof stub);
        cache_synced = true;
    }
    CallUniversalProc((UniversalProcPtr)(void *)stub, kGtHandshakeProcInfo, pstr, out_regs);
    return true;
}
#endif /* !GT_SETTINGS_QUERY_HOST_TEST */

#if !defined(GT_SETTINGS_QUERY_HOST_TEST) || defined(GT_SETTINGS_QUERY_HAS_MOCK)
static inline Boolean gt_query_sheepssl_effective(void)
{
    UInt32 regs[4];
    if (!gt_query_settings_regs("[SHEEPSTATION-SETTINGS]status", regs)) {
        return false;
    }
    return (regs[0] & 0xffff0000u) == kGtGsStatusHeader &&
           (regs[0] & kGtGsFlagSheepSslEffective) != 0u;
}

static inline Boolean gt_query_machine_enhanced(void)
{
    UInt32 regs[4];
    if (!gt_query_settings_regs("[SHEEPSTATION-SETTINGS]capability", regs)) {
        return false;
    }
    return (regs[0] & 0xffff0000u) == kGtGsCapHeader &&
           (regs[0] & kGtGsCapFlagEnhanced) != 0u;
}
#endif /* !GT_SETTINGS_QUERY_HOST_TEST || GT_SETTINGS_QUERY_HAS_MOCK */

#endif /* GT_SETTINGS_QUERY_H */
