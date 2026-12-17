/*
 * Clean-room Mac OS 9.2.2 PEF ISA Conformance Capsule for live guest execution
 * (XLATE + NanoKernel + interrupts + VRSAVE + lwarx/stwcx.) and two-pass
 * full-JIT vs NS_JIT_INTERP_RANGE differential verification.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * guest/antiochus/cpu/{pef.py,build-pef.sh,fuzz.py,capsule.py,generate.py,oracle.py},
 * GPL-2.0-or-later):
 *   - Self-reported guest code bounds for targeted NS_JIT_INTERP_RANGE testing;
 *   - Deterministic per-family ISA capsule digests covering GPR, CR/XER, scalar
 *     FP + FPSCR, AltiVec + VRSAVE, LL/SC (lwarx/stwcx.), and branches inside a
 *     booted Mac OS 9.2.2 guest;
 *   - Crash-resilient pre-commit "FAIL <tag> interrupted" + FlushVol journal
 *     protocol with authenticated [SHEEPSTATION-TESTBENCH] rc=<0-49> reporting.
 */

#include "testbench_io.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    kPpcfVectorBit = 0x10u, /* 1 << gestaltPowerPCHasVectorInstructions (bit 4) */
    kCapsulePaddingBytes = 0x1000u
};

typedef struct CapsuleResult {
    uint64_t digest;
    uint32_t cases;
    uint32_t aux;
    Boolean passed;
    char note[64];
} CapsuleResult;

static inline __attribute__((always_inline)) uint32_t xs32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static inline __attribute__((always_inline)) uint64_t fnv1a_mix32(uint64_t h, uint32_t v)
{
    h ^= (uint64_t)v;
    h *= 1099511628211ULL;
    return h;
}

static inline __attribute__((always_inline)) uint64_t fnv1a_mix64(uint64_t h, uint64_t v)
{
    h = fnv1a_mix32(h, (uint32_t)(v >> 32));
    h = fnv1a_mix32(h, (uint32_t)(v & 0xffffffffu));
    return h;
}

static uint32_t tvec_entry_pc(const void *fn_ptr)
{
    const volatile uint32_t *tvec = (const volatile uint32_t *)fn_ptr;
    return tvec[0];
}

__attribute__((noinline)) static uint32_t cap_region_anchor_lo(void)
{
    return 0x43415041u;
}

__attribute__((noinline)) static void cap_gpr(CapsuleResult *out)
{
    uint32_t rng = 0x13579bdfu;
    uint64_t h = 14695981039346656037ULL;
    uint32_t i;
    volatile uint32_t mem_word = 0u;

    for (i = 0u; i < 128u; ++i) {
        uint32_t a = xs32(&rng);
        uint32_t b = xs32(&rng);
        uint32_t c = xs32(&rng);
        uint32_t r_add, r_sub, r_mulw, r_mulhw, r_mulhwu, r_divw, r_divwu;
        uint32_t r_rlw, r_rlwimi, r_sraw, r_cntlzw, r_brx;

        if (i == 0u) {
            a = 0x80000000u;
            b = 0xffffffffu;
            c = 0x7fffffffu;
        } else if (i == 1u) {
            a = 0x12345678u;
            b = 0x9abcdef0u;
            c = 0u;
        }

        if ((b & 0xfffu) == 0u) {
            b |= 1u;
        }
        /* Avoid INT32_MIN / -1 signed overflow UB in divw by clearing -1 when a == 0x80000000. */
        if (a == 0x80000000u && b == 0xffffffffu) {
            b = 0xfffffffeu;
        }

        __asm__ volatile(
            "add %0, %4, %5\n\t"
            "subf %1, %5, %4\n\t"
            "mullw %2, %4, %5\n\t"
            "mulhw %3, %4, %5\n\t"
            : "=&r"(r_add), "=&r"(r_sub), "=&r"(r_mulw), "=&r"(r_mulhw)
            : "r"(a), "r"(b)
        );
        __asm__ volatile(
            "mulhwu %0, %3, %4\n\t"
            "divw %1, %3, %4\n\t"
            "divwu %2, %3, %4\n\t"
            : "=&r"(r_mulhwu), "=&r"(r_divw), "=&r"(r_divwu)
            : "r"(a), "r"(b)
        );

        r_rlwimi = c;
        __asm__ volatile(
            "rlwinm %0, %3, 13, 4, 27\n\t"
            "rlwimi %1, %3, 7, 8, 23\n\t"
            "srawi %2, %3, 5\n\t"
            : "=&r"(r_rlw), "+r"(r_rlwimi), "=&r"(r_sraw)
            : "r"(a)
        );
        __asm__ volatile(
            "cntlzw %0, %1\n\t"
            : "=r"(r_cntlzw)
            : "r"(a & (1u << (i & 31u)) ? (a >> (i & 15u)) : 0u)
        );

        __asm__ volatile(
            "stwbrx %1, 0, %2\n\t"
            "lwbrx %0, 0, %2\n\t"
            : "=&r"(r_brx)
            : "r"(a), "b"(&mem_word)
            : "memory"
        );

        h = fnv1a_mix32(h, r_add);
        h = fnv1a_mix32(h, r_sub);
        h = fnv1a_mix32(h, r_mulw);
        h = fnv1a_mix32(h, r_mulhw);
        h = fnv1a_mix32(h, r_mulhwu);
        h = fnv1a_mix32(h, r_divw);
        h = fnv1a_mix32(h, r_divwu);
        h = fnv1a_mix32(h, r_rlw);
        h = fnv1a_mix32(h, r_rlwimi);
        h = fnv1a_mix32(h, r_sraw);
        h = fnv1a_mix32(h, r_cntlzw);
        h = fnv1a_mix32(h, r_brx);
    }

    out->digest = h;
    out->cases = 128u;
    out->aux = mem_word;
    out->passed = true;
    snprintf(out->note, sizeof out->note, "ok");
}

__attribute__((noinline)) static void cap_cr_xer(CapsuleResult *out)
{
    uint32_t rng = 0x2468ace1u;
    uint64_t h = 14695981039346656037ULL;
    uint32_t i;
    uint32_t last_xer = 0u;

    for (i = 0u; i < 64u; ++i) {
        uint32_t a = xs32(&rng);
        uint32_t b = xs32(&rng);
        uint32_t xer_in = (i & 1u) ? 0x20000000u : 0x00000000u; /* alternate CA input */
        uint32_t res_addco = 0u, res_adde = 0u, res_subfe = 0u;
        uint32_t cr_after = 0u, xer_after = 0u, cr_cmp = 0u;

        if (i == 0u) {
            a = 0x7fffffffu;
            b = 0x00000001u;
            xer_in = 0x20000000u;
        } else if (i == 1u) {
            a = 0x80000000u;
            b = 0xffffffffu;
            xer_in = 0x00000000u;
        }

        __asm__ volatile(
            "mtxer %7\n\t"
            "addco. %0, %5, %6\n\t"
            "mfcr %3\n\t"
            "adde %1, %5, %6\n\t"
            "subfe %2, %6, %5\n\t"
            "mfxer %4\n\t"
            : "=&r"(res_addco), "=&r"(res_adde), "=&r"(res_subfe),
              "=&r"(cr_after), "=&r"(xer_after),
              "+r"(a), "+r"(b)
            : "r"(xer_in)
            : "cr0", "xer"
        );

        __asm__ volatile(
            "mtcrf 0xff, %1\n\t"
            "cmpw 3, %2, %3\n\t"
            "cmplw 5, %2, %3\n\t"
            "mfcr %0\n\t"
            : "=&r"(cr_cmp)
            : "r"(0x5a3c9618u), "r"(a), "r"(b)
            : "cr0", "cr1", "cr2", "cr3", "cr4", "cr5", "cr6", "cr7"
        );

        last_xer = xer_after & 0xe000007fu;
        if (i == 0u && last_xer == 0u) {
            out->passed = false;
            return;
        }
        h = fnv1a_mix32(h, res_addco);
        h = fnv1a_mix32(h, res_adde);
        h = fnv1a_mix32(h, res_subfe);
        h = fnv1a_mix32(h, cr_after & 0xf0000000u);
        h = fnv1a_mix32(h, last_xer);
        h = fnv1a_mix32(h, cr_cmp);
    }

    /* Reset XER SO/OV/CA cleanly for host caller. */
    __asm__ volatile("mtxer %0\n\t" : : "r"(0u) : "xer");

    out->digest = h;
    out->cases = 64u;
    out->aux = last_xer;
    out->passed = true;
    snprintf(out->note, sizeof out->note, "ok");
}

__attribute__((noinline)) static void cap_fp_fpscr(CapsuleResult *out)
{
    static const uint64_t kPairs[][3] = {
        {0x4004000000000000ULL, 0x3ff0000000000000ULL, 0x4008000000000000ULL}, /* 2.5, 1.0, 3.0 */
        {0xc004000000000000ULL, 0x3ff8000000000000ULL, 0xbff0000000000000ULL}, /* -2.5, 1.5, -1.0 */
        {0x3ff0000000000001ULL, 0x3ca0000000000000ULL, 0x8000000000000000ULL}, /* 1+eps, 2^-53, -0.0 */
        {0x0010000000000000ULL, 0x0000000000000001ULL, 0x3ff0000000000000ULL}, /* min norm, min sub, 1.0 */
        {0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x0000000000000000ULL}, /* +Inf, -Inf, +0.0 */
        {0x7ff8000000001234ULL, 0x7ff0000000005678ULL, 0x4000000000000000ULL}, /* QNaN, SNaN, 2.0 */
    };
    uint64_t h = 14695981039346656037ULL;
    uint32_t rn, i, cases = 0u;
    uint32_t last_fpscr = 0u;

    for (rn = 0u; rn < 4u; ++rn) {
        for (i = 0u; i < (uint32_t)(sizeof(kPairs) / sizeof(kPairs[0])); ++i) {
            volatile uint64_t in_a = kPairs[i][0];
            volatile uint64_t in_b = kPairs[i][1];
            volatile uint64_t in_c = kPairs[i][2];
            volatile uint64_t out_add = 0u, out_fma = 0u, out_frsp = 0u, out_fctiw = 0u;
            volatile uint64_t out_fpscr_buf = 0u;
            volatile uint32_t out_sp = 0u;
            uint32_t cr_cmp = 0u;

            /* Select rounding mode rn via mtfsfi 7, rn (0..3). */
            if (rn == 0u) {
                __asm__ volatile("mtfsfi 7, 0\n\t");
            } else if (rn == 1u) {
                __asm__ volatile("mtfsfi 7, 1\n\t");
            } else if (rn == 2u) {
                __asm__ volatile("mtfsfi 7, 2\n\t");
            } else {
                __asm__ volatile("mtfsfi 7, 3\n\t");
            }

            /* Clear sticky FPSCR exception bits (fields 0..4) before op so
             * non-sticky/architectural FPSCR[FPRF,RN] and CR1 stay deterministic. */
            __asm__ volatile(
                "mtfsfi 0, 0\n\t"
                "mtfsfi 1, 0\n\t"
                "mtfsfi 2, 0\n\t"
                "mtfsfi 3, 0\n\t"
                "lfd 1, 0(%0)\n\t"
                "lfd 2, 0(%1)\n\t"
                "lfd 3, 0(%2)\n\t"
                "fadd 4, 1, 2\n\t"
                "stfd 4, 0(%3)\n\t"
                "fmadd 4, 1, 3, 2\n\t"
                "stfd 4, 0(%4)\n\t"
                "frsp 4, 4\n\t"
                "stfd 4, 0(%5)\n\t"
                "stfs 4, 0(%6)\n\t"
                "fctiw 4, 1\n\t"
                "stfd 4, 0(%7)\n\t"
                :
                : "b"(&in_a), "b"(&in_b), "b"(&in_c),
                  "b"(&out_add), "b"(&out_fma), "b"(&out_frsp), "b"(&out_sp), "b"(&out_fctiw)
                : "fr1", "fr2", "fr3", "fr4", "memory"
            );

            __asm__ volatile(
                "lfd 1, 0(%1)\n\t"
                "lfd 2, 0(%2)\n\t"
                "fcmpu 1, 1, 2\n\t"
                "mfcr %0\n\t"
                "mffs 4\n\t"
                "stfd 4, 0(%3)\n\t"
                : "=&r"(cr_cmp)
                : "b"(&in_a), "b"(&in_b), "b"(&out_fpscr_buf)
                : "fr1", "fr2", "fr4", "cr1", "memory"
            );

            /* Mask FPSCR to architectural RN (bits 30:31) + FPRF (bits 15:19 -> 0x0001f000)
             * + FR/FI (0x00060000) while preserving CR1 from fcmpu. */
            last_fpscr = (uint32_t)(out_fpscr_buf & 0xffffffffULL) & 0x0007f003u;
            h = fnv1a_mix64(h, out_add);
            h = fnv1a_mix64(h, out_fma);
            h = fnv1a_mix64(h, out_frsp);
            h = fnv1a_mix32(h, out_sp);
            h = fnv1a_mix32(h, (uint32_t)(out_fctiw & 0xffffffffULL));
            h = fnv1a_mix32(h, last_fpscr);
            h = fnv1a_mix32(h, (cr_cmp >> 24) & 0xfu);
            ++cases;
        }
    }

    /* Restore default round-to-nearest mode. */
    __asm__ volatile("mtfsfi 7, 0\n\t");

    out->digest = h;
    out->cases = cases;
    out->aux = last_fpscr;
    out->passed = true;
    snprintf(out->note, sizeof out->note, "ok");
}

__attribute__((noinline)) static void cap_altivec_vrsave(CapsuleResult *out)
{
    LONGINT ppcf = 0;
    OSErr gerr = Gestalt((OSType)0x70706366u, &ppcf); /* 'ppcf' */
    uint64_t h = 14695981039346656037ULL;
    uint32_t saved_vrsave = 0u;
    uint32_t read_vrsave_a = 0u, read_vrsave_b = 0u;
    __attribute__((aligned(16))) static volatile uint32_t vec_a[4] = {
        0x3f800000u, 0x40000000u, 0x40400000u, 0x40800000u /* 1.0f, 2.0f, 3.0f, 4.0f */
    };
    __attribute__((aligned(16))) static volatile uint32_t vec_b[4] = {
        0x3f000000u, 0xbf800000u, 0x40200000u, 0xc0000000u /* 0.5f, -1.0f, 2.5f, -2.0f */
    };
    __attribute__((aligned(16))) static volatile uint32_t vec_c[4] = {
        0x3e800000u, 0x40a00000u, 0xbf000000u, 0x41200000u /* 0.25f, 5.0f, -0.5f, 10.0f */
    };
    __attribute__((aligned(16))) static volatile uint32_t vec_perm_idx[4] = {
        0x0c0d0e0fu, 0x10111213u, 0x00010203u, 0x1c1d1e1fu
    };
    __attribute__((aligned(16))) static volatile uint32_t vec_vscr_in[4] = {
        0u, 0u, 0u, 0x00010000u /* VSCR[NJ]=1 */
    };
    __attribute__((aligned(16))) static volatile uint32_t vec_out_add[4];
    __attribute__((aligned(16))) static volatile uint32_t vec_out_fma[4];
    __attribute__((aligned(16))) static volatile uint32_t vec_out_perm[4];
    __attribute__((aligned(16))) static volatile uint32_t vec_out_vscr[4];
    __attribute__((aligned(16))) static volatile uint32_t vec_out_persist[4];
    uint32_t i;

    if (gerr != noErr || ((uint32_t)ppcf & kPpcfVectorBit) == 0u) {
        out->digest = 0u;
        out->cases = 0u;
        out->aux = (uint32_t)ppcf;
        out->passed = false;
        snprintf(out->note, sizeof out->note, "no_altivec_ppcf_err=%d_val=0x%08lx",
                 (int)gerr, (unsigned long)(uint32_t)ppcf);
        return;
    }

    __asm__ volatile("mfspr %0, 256\n\t" : "=r"(saved_vrsave));

    /* Set VRSAVE to mark v1..v4 live (bits 1..4 = 0x78000000) and run VMX ops via raw opcodes. */
    {
        register uint32_t r5 __asm__("r5") = (uint32_t)(uintptr_t)vec_a;
        register uint32_t r6 __asm__("r6") = (uint32_t)(uintptr_t)vec_b;
        register uint32_t r7 __asm__("r7") = (uint32_t)(uintptr_t)vec_c;
        register uint32_t r8 __asm__("r8") = (uint32_t)(uintptr_t)vec_perm_idx;
        register uint32_t r9 __asm__("r9") = (uint32_t)(uintptr_t)vec_vscr_in;
        register uint32_t r10 __asm__("r10") = 0x78000000u;

        __asm__ volatile(
            "mtspr 256, %[vrs]\n\t"
            ".long 0x7c2028ce\n\t" /* lvx v1, 0, r5 */
            ".long 0x7c4030ce\n\t" /* lvx v2, 0, r6 */
            ".long 0x7c6038ce\n\t" /* lvx v3, 0, r7 */
            ".long 0x7c8040ce\n\t" /* lvx v4, 0, r8 */
            ".long 0x7ca048ce\n\t" /* lvx v5, 0, r9 */
            ".long 0x10002e44\n\t" /* mtvscr v5 */
            ".long 0x10c1100a\n\t" /* vaddfp v6, v1, v2 */
            ".long 0x10e110ee\n\t" /* vmaddfp v7, v1, v3, v2  (vc=3, vb=2 -> v1*v3 + v2) */
            ".long 0x1101112b\n\t" /* vperm v8, v1, v2, v4 */
            ".long 0x11200604\n\t" /* mfvscr v9 */
            "mfspr %[vr_a], 256\n\t"
            : [vr_a] "=r"(read_vrsave_a)
            : "r"(r5), "r"(r6), "r"(r7), "r"(r8), "r"(r9), [vrs] "r"(r10)
            : "memory"
        );

        /* Store outputs via r5..r8 while v1, v6, v7, v8, v9 remain live across OS yield. */
        r5 = (uint32_t)(uintptr_t)vec_out_add;
        r6 = (uint32_t)(uintptr_t)vec_out_fma;
        r7 = (uint32_t)(uintptr_t)vec_out_perm;
        r8 = (uint32_t)(uintptr_t)vec_out_vscr;
        __asm__ volatile(
            ".long 0x7cc029ce\n\t" /* stvx v6, 0, r5 */
            ".long 0x7ce031ce\n\t" /* stvx v7, 0, r6 */
            ".long 0x7d0039ce\n\t" /* stvx v8, 0, r7 */
            ".long 0x7d2041ce\n\t" /* stvx v9, 0, r8 */
            :
            : "r"(r5), "r"(r6), "r"(r7), "r"(r8)
            : "memory"
        );
    }

    /* Brief cooperative Toolbox yield to verify NanoKernel preserves VRSAVE & v1..v4 across interrupts/switches. */
    {
        LONGINT dummy_ticks = 0;
        Delay(1L, &dummy_ticks);
    }

    {
        register uint32_t r5 __asm__("r5") = (uint32_t)(uintptr_t)vec_out_persist;
        __asm__ volatile(
            "mfspr %[vr_b], 256\n\t"
            ".long 0x7c2029ce\n\t" /* stvx v1, 0, r5 (check v1 survived OS yield) */
            : [vr_b] "=&r"(read_vrsave_b)
            : "r"(r5)
            : "memory"
        );
    }

    /* Restore caller VRSAVE. */
    __asm__ volatile("mtspr 256, %0\n\t" : : "r"(saved_vrsave));

    for (i = 0u; i < 4u; ++i) {
        h = fnv1a_mix32(h, vec_out_add[i]);
        h = fnv1a_mix32(h, vec_out_fma[i]);
        h = fnv1a_mix32(h, vec_out_perm[i]);
        h = fnv1a_mix32(h, vec_out_persist[i]);
    }
    h = fnv1a_mix32(h, vec_out_vscr[3]);
    h = fnv1a_mix32(h, read_vrsave_a);
    h = fnv1a_mix32(h, read_vrsave_b);

    if (read_vrsave_a != 0x78000000u || read_vrsave_b != 0x78000000u ||
        memcmp((const void *)vec_out_persist, (const void *)vec_a, 16u) != 0) {
        out->digest = h;
        out->cases = 6u;
        out->aux = read_vrsave_b;
        out->passed = false;
        snprintf(out->note, sizeof out->note, "vrsave_mismatch a=0x%08lx b=0x%08lx",
                 (unsigned long)read_vrsave_a, (unsigned long)read_vrsave_b);
        return;
    }

    out->digest = h;
    out->cases = 6u;
    out->aux = read_vrsave_b;
    out->passed = true;
    snprintf(out->note, sizeof out->note, "ok");
}

__attribute__((noinline)) static void cap_llsc(CapsuleResult *out)
{
    __attribute__((aligned(32))) volatile uint32_t words[16];
    uint64_t h = 14695981039346656037ULL;
    uint32_t rng = 0x55aa1234u;
    uint32_t i, ok_stores = 0u, blocked_stores = 0u;

    memset((void *)words, 0, sizeof words);
    words[0] = 0x10000000u;
    words[8] = 0x20000000u;

    for (i = 0u; i < 128u; ++i) {
        uint32_t oldv = 0u, newv = xs32(&rng);
        uint32_t cr_ok = 0u, cr_second = 0u, cr_moved = 0u;
        uint32_t tmp = 0u;

        /* 1. Uncontended lwarx + stwcx. must succeed (CR0[EQ] == 1). */
        __asm__ volatile(
            "lwarx %0, 0, %2\n\t"
            "stwcx. %3, 0, %2\n\t"
            "mfcr %1\n\t"
            : "=&r"(oldv), "=&r"(cr_ok)
            : "b"(&words[0]), "r"(newv)
            : "cr0", "memory"
        );
        if ((cr_ok & 0x20000000u) == 0u || words[0] != newv) {
            out->digest = h;
            out->cases = i;
            out->aux = cr_ok;
            out->passed = false;
            snprintf(out->note, sizeof out->note, "llsc_store_failed iter=%lu cr=0x%08lx",
                     (unsigned long)i, (unsigned long)cr_ok);
            return;
        }
        ++ok_stores;

        /* 2. Second stwcx. without intervening lwarx must fail (CR0[EQ] == 0) and not write. */
        __asm__ volatile(
            "stwcx. %1, 0, %2\n\t"
            "mfcr %0\n\t"
            : "=&r"(cr_second)
            : "r"(newv ^ 0xffffffffu), "b"(&words[0])
            : "cr0", "memory"
        );
        if ((cr_second & 0x20000000u) != 0u || words[0] != newv) {
            out->digest = h;
            out->cases = i;
            out->aux = cr_second;
            out->passed = false;
            snprintf(out->note, sizeof out->note, "llsc_double_stwcx_succeeded iter=%lu",
                     (unsigned long)i);
            return;
        }
        ++blocked_stores;

        /* 3. lwarx on words[0] replaced by lwarx on words[8] -> stwcx. on words[0] must fail. */
        __asm__ volatile(
            "lwarx %0, 0, %2\n\t"
            "lwarx %0, 0, %3\n\t"
            "stwcx. %4, 0, %2\n\t"
            "mfcr %1\n\t"
            : "=&r"(tmp), "=&r"(cr_moved)
            : "b"(&words[0]), "b"(&words[8]), "r"(0xdeadbeefu)
            : "cr0", "memory"
        );
        if ((cr_moved & 0x20000000u) != 0u || words[0] != newv) {
            out->digest = h;
            out->cases = i;
            out->aux = cr_moved;
            out->passed = false;
            snprintf(out->note, sizeof out->note, "llsc_moved_res_succeeded iter=%lu",
                     (unsigned long)i);
            return;
        }
        ++blocked_stores;

        h = fnv1a_mix32(h, oldv);
        h = fnv1a_mix32(h, words[0]);
        h = fnv1a_mix32(h, tmp);
    }

    out->digest = h;
    out->cases = ok_stores + blocked_stores;
    out->aux = words[0];
    out->passed = true;
    snprintf(out->note, sizeof out->note, "ok");
}

__attribute__((noinline)) static void cap_branch(CapsuleResult *out)
{
    uint64_t h = 14695981039346656037ULL;
    uint32_t rng = 0xfeedfaceu;
    uint32_t i;
    uint32_t ctr_sum = 0u;

    for (i = 0u; i < 64u; ++i) {
        uint32_t val = xs32(&rng);
        uint32_t count = (val & 7u) + 1u;
        uint32_t acc = val;
        uint32_t cond_out = 0u;

        /* bdnz loop + conditional branch on CR0 + bl/bclr call-return path. */
        __asm__ volatile(
            "mtctr %2\n\t"
            "1:\n\t"
            "addic %0, %0, 17\n\t"
            "bdnz 1b\n\t"
            "andi. %1, %0, 3\n\t"
            "beq 2f\n\t"
            "ori %0, %0, 0x8000\n\t"
            "b 3f\n\t"
            "2:\n\t"
            "xori %0, %0, 0x5555\n\t"
            "3:\n\t"
            "bl 4f\n\t"
            "b 5f\n\t"
            "4:\n\t"
            "addi %0, %0, 31\n\t"
            "blr\n\t"
            "5:\n\t"
            : "+r"(acc), "=&r"(cond_out)
            : "r"(count)
            : "ctr", "lr", "cr0"
        );

        ctr_sum += count;
        h = fnv1a_mix32(h, acc);
        h = fnv1a_mix32(h, cond_out);
    }

    out->digest = h;
    out->cases = 64u;
    out->aux = ctr_sum;
    out->passed = true;
    snprintf(out->note, sizeof out->note, "ok");
}

__attribute__((noinline)) static uint32_t cap_region_anchor_hi(void)
{
    return 0x4341505au;
}

typedef void (*CapsuleFn)(CapsuleResult *);

typedef struct CapsuleSpec {
    const char *tag;
    CapsuleFn fn;
} CapsuleSpec;

int main(void)
{
    static const CapsuleSpec kCapsules[] = {
        {"CAP_GPR", cap_gpr},
        {"CAP_CR_XER", cap_cr_xer},
        {"CAP_FP_FPSCR", cap_fp_fpscr},
        {"CAP_ALTIVEC_VRSAVE", cap_altivec_vrsave},
        {"CAP_LLSC", cap_llsc},
        {"CAP_BRANCH", cap_branch},
    };
    TbLog log;
    size_t i, n = sizeof(kCapsules) / sizeof(kCapsules[0]);
    uint32_t min_pc, max_pc, range_lo, range_hi;
    unsigned passed = 0u, failed = 0u;
    UInt32 start_ticks;

    gt_init_toolbox();
    start_ticks = TickCount();

    min_pc = tvec_entry_pc((const void *)cap_region_anchor_lo);
    max_pc = min_pc;
    {
        uint32_t hi_pc = tvec_entry_pc((const void *)cap_region_anchor_hi);
        if (hi_pc < min_pc) min_pc = hi_pc;
        if (hi_pc > max_pc) max_pc = hi_pc;
    }
    for (i = 0u; i < n; ++i) {
        uint32_t epc = tvec_entry_pc((const void *)kCapsules[i].fn);
        if (epc < min_pc) min_pc = epc;
        if (epc > max_pc) max_pc = epc;
    }
    range_lo = min_pc & ~0xfffu;
    range_hi = (max_pc + kCapsulePaddingBytes + 0xfffu) & ~0xfffu;

    (void)tb_log_open(&log, "isa_conformance.txt", 1u);
    tb_log_line(&log, "BEGIN isa_conformance count=%u host_present=%u ticks=%lu main_pc=0x%08lx",
                (unsigned)n, (unsigned)gt_host_present(), (unsigned long)start_ticks,
                (unsigned long)tvec_entry_pc((const void *)main));
    tb_log_line(&log, "CODE_RANGE lo=0x%08lx hi=0x%08lx min_pc=0x%08lx max_pc=0x%08lx",
                (unsigned long)range_lo, (unsigned long)range_hi,
                (unsigned long)min_pc, (unsigned long)max_pc);
    for (i = 0u; i < n; ++i) {
        tb_log_line(&log, "CAPSULE_PC %s entry=0x%08lx",
                    kCapsules[i].tag,
                    (unsigned long)tvec_entry_pc((const void *)kCapsules[i].fn));
    }
    tb_log_flush(&log);

    /* Touch anchors so linker retains them. */
    if (cap_region_anchor_lo() == 0u || cap_region_anchor_hi() == 0u) {
        ++failed;
    }

    for (i = 0u; i < n; ++i) {
        CapsuleResult res;
        long pos = -1;
        char detail[256];

        memset(&res, 0, sizeof res);
        (void)tb_journal_begin(&log, kCapsules[i].tag, &pos);
        kCapsules[i].fn(&res);

        snprintf(detail, sizeof detail, "%s digest=%08lx%08lx cases=%lu aux=0x%08lx note=%s",
                 kCapsules[i].tag,
                 (unsigned long)(res.digest >> 32),
                 (unsigned long)(res.digest & 0xffffffffu),
                 (unsigned long)res.cases,
                 (unsigned long)res.aux,
                 res.note);
        if (res.passed) {
            (void)tb_journal_commit(&log, pos, "PASS", detail);
            ++passed;
        } else {
            (void)tb_journal_commit(&log, pos, "FAIL", detail);
            ++failed;
        }
    }

    tb_log_line(&log, "END passed=%u failed=%u", passed, failed);
    tb_log_close(&log);

    if (gt_host_present()) {
        unsigned rc = (failed == 0u && passed == (unsigned)n) ? 0u : 1u;
        (void)tb_report_auto(rc);
    }
    return failed == 0u ? 0 : 1;
}
