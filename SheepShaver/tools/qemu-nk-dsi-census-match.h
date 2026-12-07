/*
 *  Operation NewSheep diagnostic tooling. Not stock SheepShaver.
 *
 *  qemu-nk-dsi-census-match.h -- the address-matching and zero-verdict logic of
 *  qemu-nk-dsi-census-plugin.c, split out with NO QEMU or glib dependency so
 *  SheepShaver/tools/test_qemu_nk_dsi_census_match.py can compile and exercise
 *  the exact code the plugin runs, on a CI host that has no qemu-plugin.h.
 *
 *  WHY TWO ALIASES (#1983). The plugin used to key every NK copy site at
 *  `SS_addr - 0x4F400000` (0x500f50f4 -> 0x00cf50f4), the relocated image's
 *  guest-PHYSICAL address. That is right for code the oracle runs with MSR[IR]=0
 *  (the NK DSI handler at 0x00f132c0, which is why the handler hook always
 *  counted). It is wrong for ROM code that runs with MSR[IR]=1: on the QEMU
 *  mac99 oracle ROMBase is logical 0xffc00000 -> physical 0x00c00000 (i1621-qemu-
 *  v0227 README), so that code reports vaddr/SRR0 `SS_addr + 0xAFC00000`
 *  (0xffcf50f4). qemu_plugin_insn_vaddr() and SRR0 are EFFECTIVE addresses,
 *  so a physical-only key cannot see an IR=1 execution at all, and the
 *  retained "0 DSIs / site_exec_total=0 at the 57 sites" result (I1170-*)
 *  could not have counted one. Plainly: the census was looking at the wrong
 *  address and would have reported "never ran" for code that ran constantly.
 *  The TCG plugin API gives no guest-physical address for an instruction
 *  (only qemu_plugin_insn_haddr, a HOST pointer), so we match both effective
 *  aliases instead of translating.
 *
 *  WHAT THIS DOES NOT ESTABLISH. It covers exactly two aliases: IR=0 at
 *  `SS - 0x4F400000` and IR=1 at `SS - 0x50000000 + ir1_rom_base`. A run whose
 *  ROM is mapped at a third logical base, or a different ROM whose code is not
 *  at these SS offsets at all (the site table is for ROM 9.0.1 / NK v02.27),
 *  matches NEITHER. That is why a zero here is only printed as a number when
 *  the positive control below also fired: the control is keyed through the
 *  SAME two aliases, so a third mapping or a different ROM starves it too and
 *  the zero comes out UNMEASURED rather than as a finding. Under IR=1 the
 *  0x00cf.... alias is not guaranteed to be ROM at all; it is kept because the
 *  NK can run copy code with translation off, and per-alias counters are
 *  printed so a reader can see which one fired.
 */
#ifndef NS_QEMU_NK_DSI_CENSUS_MATCH_H
#define NS_QEMU_NK_DSI_CENSUS_MATCH_H

#include <inttypes.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* SheepShaver maps the 4 MiB ROM at 0x50000000. */
#define NK_CENSUS_SS_ROM_BASE        0x50000000u
/* IR=0 alias: the relocated image's guest-physical base on the mac99 oracle
 * (SS 0x50000000 -> pa 0x00c00000, i.e. SS - 0x4F400000). */
#define NK_CENSUS_QEMU_ROM_PHYS_BASE 0x00c00000u
/* IR=1 alias default: the oracle's logical ROMBase (0xffc00000 -> pa 0x00c00000,
 * i1621-qemu-v0227 README; also the "SS-virt = QEMU-virt - 0xafc00000" rule the
 * retained MMTRACK oracle trace was captured under). Overridable by plugin arg. */
#define NK_CENSUS_QEMU_ROM_IR1_BASE  0xffc00000u

/* The 57 admitted NK copy-family sites, in SheepShaver ROM addresses
 * (SheepShaver/src/include/ns_nk_copy_dsisr_trace.h's ns_nk_copy_dsisr_sites[]).
 * ANTI-WIDENING NOTE (mirrors the site table's own contract): a closed,
 * exact-match list transcribed for cross-reference only -- not a PC range.
 * Adding an entry requires re-deriving it from the ROM disassembly in
 * ns_nk_copy_dsisr_trace.h, never from "this PC looks adjacent". */
static const uint32_t nk_census_sites[] = {
    0x500f4e68,0x500f4e6c,0x500f4e74,0x500f4e78,0x500f4e90,0x500f4e94,
    0x500f4ea0,0x500f4ea4,0x500f4ea8,0x500f4eac,0x500f4eb4,0x500f4eb8,
    0x500f4ebc,0x500f4ec0,0x500f4ee8,0x500f4eec,0x500f4ef0,0x500f4ef4,
    0x500f4f0c,0x500f4f10,0x500f4f1c,0x500f4f20,0x500f4f24,0x500f4f28,
    0x500f4f2c,0x500f4f30,0x500f4f34,0x500f4f38,0x500f4f74,0x500f4f78,
    0x500f4f98,0x500f4fac,0x500f4fc0,0x500f4ffc,0x500f5000,0x500f5004,
    0x500f500c,0x500f5014,0x500f501c,0x500f5024,0x500f502c,0x500f5060,
    0x500f5070,0x500f508c,0x500f5090,0x500f509c,0x500f50b4,0x500f50f0,
    0x500f50f4,0x500f50f8,0x500f50fc,0x500f5104,0x500f5108,0x500f510c,
    0x500f5110,0x500f5144,0x500f514c,
};
#define NK_CENSUS_N_SITES (sizeof(nk_census_sites) / sizeof(nk_census_sites[0]))

/* Positive control: a ROM site KNOWN to execute on the oracle, keyed through
 * the same two aliases as the sites. 0x500e2544 is the CFM connection worker
 * (addresses.tsv: "~507x oracle" per boot), and the retained oracle trace
 * docs/planning/newsheep/oracle-corpus/MMTRACK-processmgr-connect-0x500e2544.txt
 * shows the oracle executing it at 0xffce2544, i.e. under the IR=1 alias
 * (VERIFIED from that file; it is not re-measured by this change). If it reads
 * zero, the aliases or the ROM are wrong for this run, and every zero in the
 * census is UNMEASURED. Overridable with the plugin's control_ss= argument. */
#define NK_CENSUS_CONTROL_SS_DEFAULT 0x500e2544u

enum nk_census_alias {
    NK_ALIAS_NONE = -1,
    NK_ALIAS_IR0 = 0,   /* translation off: effective == guest-physical */
    NK_ALIAS_IR1 = 1,   /* translation on: the ROM's logical mapping      */
    NK_ALIAS_COUNT = 2
};

static inline const char *nk_census_alias_name(int alias)
{
    return alias == NK_ALIAS_IR0 ? "ir0" : alias == NK_ALIAS_IR1 ? "ir1" : "none";
}

/* The effective address a SheepShaver ROM address executes at under `alias`. */
static inline uint32_t nk_census_alias_addr(uint32_t ss_addr, int alias,
                                            uint32_t ir1_rom_base)
{
    uint32_t off = ss_addr - NK_CENSUS_SS_ROM_BASE;
    return (alias == NK_ALIAS_IR1 ? ir1_rom_base : NK_CENSUS_QEMU_ROM_PHYS_BASE) + off;
}

/* Exact-match `va` against `table` under both aliases. Returns the table index
 * or -1; `*alias_out` gets which alias matched. The comparison is done in 64
 * bits on purpose, so a va with upper bits set never matches: narrowing `va`
 * to 32 bits first would forge a hit (ppc32 effective addresses are 32 bits,
 * so such a value is not one of ours). Exact match only, never a range: the
 * table is a closed, ROM-derived list (see the plugin's anti-widening note). */
static inline int nk_census_match(const uint32_t *table, size_t n, uint64_t va,
                                  uint32_t ir1_rom_base, int *alias_out)
{
    if (alias_out)
        *alias_out = NK_ALIAS_NONE;
    for (size_t i = 0; i < n; i++) {
        for (int a = 0; a < NK_ALIAS_COUNT; a++) {
            if ((uint64_t)nk_census_alias_addr(table[i], a, ir1_rom_base) == va) {
                if (alias_out)
                    *alias_out = a;
                return (int)i;
            }
        }
    }
    return -1;
}

/* Run totals the zero verdicts are computed from. */
struct nk_census_counts {
    uint64_t dsi_entries;   /* NK DSI handler entries (hook 0x00f132c0)          */
    uint64_t control_exec;  /* positive control's executions, both aliases       */
    uint64_t site_exec;     /* executions at the 57 sites, both aliases          */
    uint64_t site_dsi;      /* DSI entries whose SRR0 is one of the 57 sites     */
};

/* Zero rule (docs/HOW-WE-WORK.md): a zero is only a count when a liveness
 * witness in the same window is non-zero. Each function returns NULL when the
 * value may be printed as a number, or a short reason when a ZERO must instead
 * print UNMEASURED. A non-zero value is always a measurement: a hit cannot be
 * produced by a blind key. */
static inline const char *nk_census_site_exec_unmeasured(const struct nk_census_counts *c)
{
    if (c->site_exec > 0)
        return NULL;
    if (c->control_exec == 0)
        return "control-zero";
    return NULL;
}

static inline const char *nk_census_site_dsi_unmeasured(const struct nk_census_counts *c)
{
    if (c->site_dsi > 0)
        return NULL;
    if (c->control_exec == 0)
        return "control-zero";
    if (c->dsi_entries == 0)
        return "dsi-handler-zero";
    /* No execution means no chance to fault: 0 DSIs at code that never ran
     * says nothing about whether it would fault (#1621 Q2 validity rule). */
    if (c->site_exec == 0)
        return "sites-not-executed";
    return NULL;
}

/* Print `value`, or UNMEASURED(reason). Returns snprintf's result. */
static inline int nk_census_format_count(char *buf, size_t cap, uint64_t value,
                                         const char *unmeasured_reason)
{
    if (unmeasured_reason)
        return snprintf(buf, cap, "UNMEASURED(%s)", unmeasured_reason);
    return snprintf(buf, cap, "%" PRIu64, value);
}

/* Bounded printf-append: never writes past `cap` and keeps *len <= cap - 1,
 * so a long nonzero_sites list truncates instead of overrunning. */
static inline void nk_census_appendf(char *buf, size_t cap, size_t *len,
                                     const char *fmt, ...)
{
    if (*len + 1 >= cap)
        return;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(buf + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (k < 0)
        return;
    *len += (size_t)k;
    if (*len >= cap)
        *len = cap - 1;
}

/* The two atexit lines, exactly as the plugin prints them. A zero with no live
 * witness prints UNMEASURED(reason), never 0. `site_exec` is indexed
 * [site][alias]. Returns the string length. */
static inline size_t nk_census_format_report(
    char *buf, size_t cap, const struct nk_census_counts *c,
    const uint64_t control_by_alias[NK_ALIAS_COUNT],
    const uint64_t site_dsi_by_alias[NK_ALIAS_COUNT],
    const uint64_t (*site_exec)[NK_ALIAS_COUNT], const uint32_t *sites,
    size_t n_sites, uint32_t control_ss, uint32_t ir1_rom_base)
{
    char dsi[64], exe[64];
    size_t len = 0;
    if (cap == 0)
        return 0;
    buf[0] = '\0';
    nk_census_format_count(dsi, sizeof(dsi), c->site_dsi, nk_census_site_dsi_unmeasured(c));
    nk_census_format_count(exe, sizeof(exe), c->site_exec, nk_census_site_exec_unmeasured(c));

    nk_census_appendf(buf, cap, &len,
        "[NK-DSI-CENSUS] atexit: hits=%" PRIu64 " site_hits=%s"
        " site_hits_ir0=%" PRIu64 " site_hits_ir1=%" PRIu64
        " (a zero prints UNMEASURED unless the control, the DSI handler and"
        " the sites all ran in this run; #1983)\n",
        c->dsi_entries, dsi, site_dsi_by_alias[NK_ALIAS_IR0],
        site_dsi_by_alias[NK_ALIAS_IR1]);
    nk_census_appendf(buf, cap, &len,
        "[SITE-EXEC-CENSUS] atexit: control_ss=0x%08" PRIx32
        " control_exec_ir0=%" PRIu64 " control_exec_ir1=%" PRIu64
        " ir1_rom_base=0x%08" PRIx32 " site_exec_total=%s nonzero_sites=",
        control_ss, control_by_alias[NK_ALIAS_IR0], control_by_alias[NK_ALIAS_IR1],
        ir1_rom_base, exe);
    int any = 0;
    for (size_t i = 0; i < n_sites; i++) {
        for (int a = 0; a < NK_ALIAS_COUNT; a++) {
            if (site_exec[i][a] > 0) {
                nk_census_appendf(buf, cap, &len, "0x%08" PRIx32 "@%s:%" PRIu64 " ",
                                  sites[i], nk_census_alias_name(a), site_exec[i][a]);
                any = 1;
            }
        }
    }
    if (!any)
        nk_census_appendf(buf, cap, &len, "(none)");
    nk_census_appendf(buf, cap, &len, "\n");
    return len;
}

/* ---------------------------------------------------------------------------
 * #1621 design Q2 / #1970 step 1 (2026-09-24): the per-boot rates a faithful
 * lane takes. The #1983 census counted only first-level entries at 0x00f132c0.
 * These keys add what Q2 asks for. All are NK code the oracle runs with
 * MSR[IR]=0 at the relocated image's physical address, the same regime as
 * 0x00f132c0 (whose count is non-zero on every retained run), so a zero at them
 * is a count only when 0x00f132c0 also fired in the run (nk_q2_nk_unmeasured).
 * Offsets VERIFIED by capstone of rom901.bin (ROM - 0x50000000 + 0x00c00000);
 * v02.27 only, like the 57-site table.
 *   0x00f13460  first-level DSI entry, DSISR-decoded sibling of 0x00f132c0
 *   0x00f135a0  MRDataStorageInt: a DSI taken INSIDE a MemRetry leaf (nested)
 *   0x00f14c20  PutPTE entry (reached from the nested handler's no-PTE path)
 * Leaf classes for a nested DSI's SRR0 (exact ends read from the disassembly:
 * the vector tables end with `b 0x50316864` at 0x00f1861c; 0x00f18620 is
 * other code):
 *   vector  [0x00f17e20, 0x00f18620)   lvx/stvx/lve*x/stve*x per VR
 *   scalar  [0x00f158f8, 0x00f15ee0)   NS_MRT_LEAF's range
 * NOT established: that no other NK path installs PTEs. The HTAB store watch
 * (nk_q2_htab_word0) counts V-bit transitions in word 0 of each PTE written
 * by NK code, independent of which routine did it.
 * ------------------------------------------------------------------------- */
#define NK_Q2_FIRST_DSI_A   0x00f132c0u
#define NK_Q2_FIRST_DSI_B   0x00f13460u
#define NK_Q2_NESTED_DSI    0x00f135a0u
#define NK_Q2_PUTPTE        0x00f14c20u
#define NK_Q2_VEC_LEAF_LO   0x00f17e20u
#define NK_Q2_VEC_LEAF_END  0x00f18620u
#define NK_Q2_SCALAR_LEAF_LO  0x00f158f8u
#define NK_Q2_SCALAR_LEAF_END 0x00f15ee0u
/* NK image code range whose stores the HTAB watch instruments. */
#define NK_Q2_NK_CODE_LO    0x00f10000u
#define NK_Q2_NK_CODE_END   0x00f40000u

enum nk_q2_leaf { NK_LEAF_VECTOR = 0, NK_LEAF_SCALAR = 1, NK_LEAF_OTHER = 2,
                  NK_LEAF_COUNT = 3 };

static inline const char *nk_q2_leaf_name(int c)
{
    return c == NK_LEAF_VECTOR ? "vector" : c == NK_LEAF_SCALAR ? "scalar" : "other";
}

static inline int nk_q2_classify_leaf(uint64_t srr0)
{
    if (srr0 >= NK_Q2_VEC_LEAF_LO && srr0 < NK_Q2_VEC_LEAF_END)
        return NK_LEAF_VECTOR;
    if (srr0 >= NK_Q2_SCALAR_LEAF_LO && srr0 < NK_Q2_SCALAR_LEAF_END)
        return NK_LEAF_SCALAR;
    return NK_LEAF_OTHER;
}

/* 32-bit PowerPC SDR1: HTABORG = bits 0-15, HTABMASK = low 9 bits; the table
 * is (HTABMASK + 1) * 64 KiB. Returns 0 for an SDR1 of 0 (not set yet). */
static inline int nk_q2_htab_from_sdr1(uint32_t sdr1, uint32_t *base, uint32_t *size)
{
    if (sdr1 == 0)
        return 0;
    *base = sdr1 & 0xffff0000u;
    *size = ((sdr1 & 0x1ffu) + 1u) << 16;
    return 1;
}

/* A 4-byte store at guest-physical `pa` writes word 0 (V|VSID|H|API) of a PTE
 * iff it lies inside the HTAB and is 8-byte aligned. Returns the PTE slot or -1. */
static inline int64_t nk_q2_htab_word0(uint64_t pa, unsigned size_bytes,
                                       uint32_t base, uint32_t size)
{
    if (size_bytes != 4 || size == 0 || pa < base || pa >= (uint64_t)base + size)
        return -1;
    if ((pa - base) & 7u)
        return -1;
    return (int64_t)((pa - base) >> 3);
}

/* Zero rule for the NK-regime keys above: printable only if the first-level
 * handler (same IR=0 regime, known live) fired in this run. */
static inline const char *nk_q2_nk_unmeasured(uint64_t value, uint64_t first_level_a)
{
    if (value > 0)
        return NULL;
    return first_level_a == 0 ? "nk-handler-zero" : NULL;
}

#endif /* NS_QEMU_NK_DSI_CENSUS_MATCH_H */
