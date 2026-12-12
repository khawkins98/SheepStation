/*
 * testbench_report.h - Retro68 guest helper for [SHEEPSTATION-TESTBENCH] verdicts.
 *
 * Design precedent: Frodo 4.5 (Christian Bauer, cebix) testbench exit-code
 * channel, adapted to OP_DEBUG_STR (0xfe67) with SheepStation's low-memory
 * host-presence guard (Bill Cavalieri, sheepforce 2df196c6c3, design only).
 */
#ifndef TESTBENCH_REPORT_H
#define TESTBENCH_REPORT_H

#ifndef TESTBENCH_NO_FILESYSTEM
#include "guest_tools_common.h"
#else
#include "gt_host_guard.h"
#endif

#include <stdio.h>

enum {
    kTbMagicHeader = 0x54420100u, /* 'T','B',1,len */
    kTbMaxRc = 49u,
    kTbProcInfo =
        kCStackBased
        | (kFourByteCode << 4)
        | (kFourByteCode << 6)
        | (kFourByteCode << 8)
};

#ifndef TESTBENCH_DISABLE_STATIC_ASSERTS
_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4 && sizeof(UInt32) == 4,
               "Mixed Mode 68k stub requires PPC32 CFM");
_Static_assert(kTbProcInfo == 0x000003f1,
               "kCStackBased | 4B D0 result | 4B pstr | 4B out_regs");
#endif

static UInt16 kTestbenchStub[] = {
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

static inline UInt32 tb_invoke_bridge(const char *msg, UInt32 out_regs[4])
{
    static Boolean cache_synced = false;
    Str255 pstr;

    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
    if (!gt_host_present() || msg == NULL) {
        return 0u;
    }
    gt_cstr_to_pstr(msg, pstr);
    if (!cache_synced) {
        MakeDataExecutable(kTestbenchStub, sizeof kTestbenchStub);
        cache_synced = true;
    }
    return (UInt32)CallUniversalProc((UniversalProcPtr)(void *)kTestbenchStub,
                                     kTbProcInfo, pstr, out_regs);
}

static inline Boolean tb_query_nonce(char *out, size_t cap)
{
    UInt32 regs[4];
    UInt32 len, i;

    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (!gt_host_present()) {
        return false;
    }
    tb_invoke_bridge("[SHEEPSTATION-TESTBENCH]nonce", regs);
    if ((regs[0] & 0xffffff00u) != kTbMagicHeader) {
        return false;
    }
    len = regs[0] & 0xffu;
    if (len == 0u || len > 12u || (size_t)len >= cap) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        UInt32 word = regs[1u + (i / 4u)];
        unsigned shift = 24u - 8u * (i % 4u);
        out[i] = (char)((word >> shift) & 0xffu);
    }
    out[len] = '\0';
    return true;
}

static inline Boolean tb_report(unsigned rc, const char *nonce)
{
    char msg[128];
    UInt32 regs[4];
    size_t nlen;

    if (!gt_host_present() || rc > kTbMaxRc || nonce == NULL || nonce[0] == '\0') {
        return false;
    }
    nlen = strlen(nonce);
    if (nlen > 64u) {
        return false;
    }
    snprintf(msg, sizeof msg, "[SHEEPSTATION-TESTBENCH]rc=%u nonce=%s", rc, nonce);
    tb_invoke_bridge(msg, regs);
    return regs[0] == 1u;
}

#ifndef TESTBENCH_NO_FILESYSTEM
static inline Boolean tb_read_nonce_file(char *out, size_t cap)
{
    FSSpec spec;
    size_t len = 0, start = 0;
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (gt_document_beside_me("\pTestbenchNonce", &spec) != noErr) {
        return false;
    }
    if (gt_read_file_text(&spec, out, cap, &len) != noErr) {
        return false;
    }
    while (len > 0 && (out[len - 1] == '\r' || out[len - 1] == '\n' ||
                       out[len - 1] == ' ' || out[len - 1] == '\t')) {
        out[--len] = '\0';
    }
    while (start < len && (out[start] == ' ' || out[start] == '\t')) {
        ++start;
    }
    if (start > 0) {
        memmove(out, out + start, len - start + 1);
    }
    return out[0] != '\0';
}

static inline Boolean tb_report_auto(unsigned rc)
{
    char nonce[65];
    if (!tb_read_nonce_file(nonce, sizeof nonce)) {
        if (!tb_query_nonce(nonce, sizeof nonce)) {
            return false;
        }
    }
    return tb_report(rc, nonce);
}
#endif /* !TESTBENCH_NO_FILESYSTEM */

#endif /* TESTBENCH_REPORT_H */
