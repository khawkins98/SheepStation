/*
 *  pk_diagnostics.cpp - New Classic PseudoKernel diagnostic, tracing, and dump
 *  suite (#2847 / #2851, split from pseudo_kernel.cpp in #3736).
 *
 *  All diagnostic observers here are default-off or read-only. Core scheduler
 *  tables (g_pk_tasks, g_pk_objs, etc.) remain static in pseudo_kernel.cpp
 *  and are observed through PkKernelStatsSnapshot.
 */

#include "pk_diagnostics.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <time.h>
#include <utility>

#ifndef MACHINE_PROFILE_STANDALONE_TEST
#include "sysdeps.h"
#include "cpu/vm.hpp"
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu_emulation.h"
#include "machine_profile.h"
#include "pseudo_kernel.h"
#include "nk_kdp.h"
#include "main.h"

extern "C" void ns_jit_region_block_counts(uint64_t out[5], uint32_t *hwm);  /* ppc-cpu.cpp */
#endif

double pk_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

const char *pk_slot_name(unsigned slot)
{
	/* NKPublic.a:839-866 NanoKernelCallTable. */
	static const char *const n[17] = {
		"ReturnFromException", "RunAlternateContext", "ResetSystem", "VMDispatch",
		"PrioritizeInterrupts", "PowerDispatch", "RTASDispatch", "CacheDispatch",
		"MPDispatch", "unused9", "unused10", "unused11", "CallAdapterProcPPC",
		"unused13", "CallAdapterProc68k", "Thud", "RFI-slot16"
	};
	return slot < 17 ? n[slot] : "?";
}

void PkTrailRing::dump_n(const char *why, unsigned want, FILE *out) const
{
	/* Snapshot the end index: at exit the CPU thread may still be running and
	 * advancing `count` (run1 printed 488 MB looping on the live value). */
	const uint64_t end = count;
	const uint64_t capped = want < PK_TRAIL ? want : PK_TRAIL;
	const uint64_t n = end < capped ? end : capped;
	std::fprintf(out, "[PK-TRAIL] %s: last %llu of %llu block entries (bpc r24 opc a7)\n",
	             why ? why : "?", (unsigned long long)n, (unsigned long long)end);
	for (uint64_t i = end - n; i < end; i++) {
		const unsigned k = (unsigned)(i % PK_TRAIL);
		std::fprintf(out, "[PK-TRAIL] #%llu %08x %08x %04x %08x\n",
		             (unsigned long long)i, entries[k].bpc, entries[k].r24,
		             entries[k].r27 & 0xffffu, entries[k].r1);
	}
	std::fflush(out);
}

void pk_kernel_stats_report(const PkKernelStatsSnapshot &snap, FILE *out)
{
	std::fprintf(out, "[PK-K] ctx=%s cur=%08x ctx_switches=%llu task_switches=%llu mp_task_runs=%llu "
	             "objects=%zu next_index=0x%x blue_blocking=%llu timer_fires=%llu mpcalls:",
	             snap.ctx_is_alt ? "alt" : "system", snap.cur_task,
	             (unsigned long long)snap.ctx_switches, (unsigned long long)snap.task_switches,
	             (unsigned long long)snap.mp_task_runs, snap.objects_count, snap.next_index,
	             (unsigned long long)snap.blue_blocking, (unsigned long long)snap.timer_fires);
	for (unsigned i = 0; i < 256; i++)
		if (snap.mp_counts[i])
			std::fprintf(out, " %u=%llu", i, (unsigned long long)snap.mp_counts[i]);
	std::fprintf(out, "\n[PK-IRQ] SUMMARY posted=%llu acked=%llu mcr_delivered=%llu mcr_pending=%08x\n",
	             (unsigned long long)snap.swi_posted, (unsigned long long)snap.swi_acked,
	             (unsigned long long)snap.mcr_delivered, snap.mcr_pending);
	std::fprintf(out, "[PK-VEC] enabled=%d cb_entries=%zu cb_saves=%llu cb_restores=%llu cb_misses=%llu "
	             "cb_evictions=%llu task_saves=%llu task_restores=%llu nonzero_vrsave=%llu nonzero_vr=%llu\n",
	             snap.vec_enabled > 0 ? 1 : 0, snap.vec_cb_entries,
	             (unsigned long long)snap.vec_stats.cb_saves,
	             (unsigned long long)snap.vec_stats.cb_restores,
	             (unsigned long long)snap.vec_stats.cb_misses,
	             (unsigned long long)snap.vec_stats.cb_evictions,
	             (unsigned long long)snap.vec_stats.task_saves,
	             (unsigned long long)snap.vec_stats.task_restores,
	             (unsigned long long)snap.vec_stats.nonzero_vrsave,
	             (unsigned long long)snap.vec_stats.nonzero_vr);
	for (size_t i = 0; i < snap.tasks.size(); i++) {
		const PkTaskSummary &t = snap.tasks[i];
		std::fprintf(out, "[PK-TASK] %08x state=%d runs=%llu pc=%08x wait=%d/%08x\n",
		             t.id, t.state, (unsigned long long)t.runs, t.pc, t.wait_cls, t.wait_id);
	}
}

void pk_dev_report_snapshot(const char *why, const PkKernelStatsSnapshot &snap, FILE *out)
{
	std::fprintf(out, "[PK-ROMHI] %s: reads=%llu writes_dropped=%llu\n", why ? why : "?",
	             (unsigned long long)snap.romhi_reads, (unsigned long long)snap.romhi_writes);
	for (size_t i = 0; i < snap.dev_blocks.size(); i++) {
		const PkDevBlockSnapshot &b = snap.dev_blocks[i];
		std::fprintf(out, "[PK-DEV] %s: %s [%08x..%08x) reads=%llu writes=%llu\n",
		             why ? why : "?", b.name ? b.name : "?",
		             snap.macio_base + b.lo, snap.macio_base + b.hi,
		             (unsigned long long)b.rd, (unsigned long long)b.wr);
	}
}

#ifndef MACHINE_PROFILE_STANDALONE_TEST

int g_pk_block_hook_state = -1;
int g_pk_count_hook_state = -1;
double g_pk_t0 = 0;   /* host time of the newclassic cold dispatch */

static std::map<uint32_t, uint32_t> g_pk_chain;     /* PK-4 diagnostic */
static std::map<uint64_t, uint32_t> g_pk_k1;        /* PK-4 diagnostic: 68k->native callers */
static std::map<uint64_t, uint32_t> g_pk_mixed;     /* PK-3 diagnostic */
static int g_pk_th_armed = -1;                      /* NS_PK_TRAPHIST, see pk_trap_hist */

static PkTrailRing g_pk_trail = {};
static uint64_t g_pk_arena_blocks = 0;    /* blocks in [0x68000000,0x68100000) */
static uint64_t g_pk_68k_blocks = 0;      /* emulator-code blocks with a ROM r24 */
static uint64_t g_pk_distinct_r24 = 0;
static uint32_t g_pk_last_r24 = 0;

uint32_t pk_last_68k_pc(void)
{
	return g_pk_last_r24;
}

/* ==========================================================================
 *  Part 1: NS_PK_REF_DUMP reference capture
 * ========================================================================== */

bool PkRefDumpArmed(void)
{
	static int armed = -1;
	if (armed < 0) {
		const char *e = std::getenv("NS_PK_REF_DUMP");
		armed = (e && *e && std::strcmp(e, "0") != 0) ? 1 : 0;
		if (armed)
			std::fprintf(stderr, "[PK-REF] armed (NS_PK_REF_DUMP): read-only one-shot dumps at "
			             "e8b0/e8c0/e964/first-ROM-68k; sc selector census widened to 160\n");
	}
	return armed != 0;
}

/* Print every 8-word row of [base, base+len) that has a nonzero word. Rows are
 * keyed by offset from `origin` so KDP rows read as KDP+off / KDP-off. */
static void pk_dump_region(const char *stage, const char *name, uint32_t origin,
                           uint32_t base, uint32_t len)
{
	if (!pk_mapped(base, len)) {
		std::fprintf(stderr, "[PK-REF] stage=%s region=%s base=%08x len=%x UNMAPPED (not read)\n",
		             stage, name, base, len);
		return;
	}
	std::fprintf(stderr, "[PK-REF] stage=%s region=%s base=%08x len=%x origin=%08x\n",
	             stage, name, base, len, origin);
	for (uint32_t a = base; a < base + len; a += 32) {
		uint32_t w[8];
		bool any = false;
		for (int i = 0; i < 8; i++) {
			w[i] = ReadMacInt32(a + 4 * i);
			any |= w[i] != 0;
		}
		if (!any) continue;
		const int32_t off = (int32_t)(a - origin);
		std::fprintf(stderr, "[PK-REF] stage=%s %s%c0x%03x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		             stage, name, off < 0 ? '-' : '+', (unsigned)(off < 0 ? -off : off),
		             w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
	}
}

static void pk_dump_regs(const char *stage, const powerpc_registers *r, uint32_t bpc)
{
	std::fprintf(stderr, "[PK-REF] stage=%s bpc=%08x msr=%08x cr=%08x xer=%08x lr=%08x ctr=%08x "
	             "sprg0=%08x sprg1=%08x sprg2=%08x sprg3=%08x sdr1=%08x srr0=%08x srr1=%08x\n",
	             stage, bpc, r->msr, r->cr.get(), r->xer.get(), r->lr, r->ctr,
	             r->sprg[0], r->sprg[1], r->sprg[2], r->sprg[3], r->sdr1, r->srr0, r->srr1);
	for (int g = 0; g < 32; g += 8)
		std::fprintf(stderr, "[PK-REF] stage=%s r%d-r%d: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		             stage, g, g + 7, r->gpr[g], r->gpr[g + 1], r->gpr[g + 2], r->gpr[g + 3],
		             r->gpr[g + 4], r->gpr[g + 5], r->gpr[g + 6], r->gpr[g + 7]);
}

static void pk_ref_stage(const char *stage, const powerpc_registers *r, uint32_t bpc, bool full)
{
	pk_dump_regs(stage, r, bpc);
	/* The product NK relocates the KDP to RAM top, so the forge address is not
	 * the live one; the SDR1-derived base is what the NK itself uses. */
	const uint32_t kdp = ns_nk_live_kdp_base(r->sdr1);
	const uint32_t edp = pk_mapped(kdp + 0x634, 4) ? ReadMacInt32(kdp + 0x634) : 0;  /* PA_EmulatorData */
	const uint32_t ecb = pk_mapped(kdp + 0x658, 4) ? ReadMacInt32(kdp + 0x658) : 0;  /* PA_ECB */
	std::fprintf(stderr, "[PK-REF] stage=%s live_kdp=%08x PA_EmulatorData=%08x PA_ECB=%08x "
	             "LA_ECB=%08x trap_table=%08x t=%.3f\n", stage, kdp, edp, ecb,
	             pk_mapped(kdp + 0x654, 4) ? ReadMacInt32(kdp + 0x654) : 0,
	             pk_mapped(kdp + 0x648, 4) ? ReadMacInt32(kdp + 0x648) : 0, pk_now());
	if (!full)
		return;
	pk_dump_region(stage, "KDP", kdp, kdp - 0x1000, 0x2000);
	if (edp)
		pk_dump_region(stage, "EDP", edp, edp, 0x1000);
	pk_dump_region(stage, "LOWMEM", 0, 0, 0x200);
	std::fflush(stderr);
}

static void pk_ref_hook(powerpc_registers *r, uint32_t bpc)
{
	static bool cold = false, kcall = false, resume = false, first68k = false;
	if (!cold && bpc == PK_LA_EMULATOR_CODE + PK_ENTRY_OFFSET) {
		cold = true;
		pk_ref_stage("e8b0-cold-entry", r, bpc, true);
	} else if (!kcall && bpc == PK_LA_EMULATOR_CODE + PK_TRAP_TABLE_OFFSET) {
		kcall = true;
		pk_ref_stage("e8c0-first-kcall", r, bpc, true);
	} else if (!resume && bpc == PK_LA_EMULATOR_CODE + 0xe964) {
		resume = true;
		pk_ref_stage("e964-reset-continuation", r, bpc, true);
	}
	if (!first68k && bpc - 0x68060000u < 0x10000u && r->gpr[24] - 0x50000000u < 0x400000u) {
		first68k = true;
		pk_ref_stage("first-rom-68k", r, bpc, true);
	}
}

/* ==========================================================================
 *  PK-1 item 6: NS_PK_KTRACE kernel-boundary trace oracle (default off,
 *  read-only, any profile).
 * ========================================================================== */
static int      g_pk_kt_armed = -1;
static unsigned g_pk_kt_cap = 4000;
static bool     g_pk_kt_tail = false;   /* NS_PK_KTRACE_TAIL: compact non-trivial lines past the cap */
static uint64_t g_pk_kt_n = 0, g_pk_kt_dec = 0, g_pk_kt_ext = 0;
enum { PK_KT_WORDS = (0x2000 + 0x300) / 4 };
static uint32_t g_pk_kt_snap[PK_KT_WORDS];
static uint32_t g_pk_kt_kdp = 0, g_pk_kt_ecb = 0;
static bool     g_pk_kt_have_snap = false;
static uint32_t g_pk_kt_ret_pc = 0;
static uint64_t g_pk_kt_ret_n = 0;
static uint64_t g_pk_kt_sc_hist[256], g_pk_kt_slot_hist[17];

bool PkKtraceArmed(void)
{
	if (g_pk_kt_armed < 0) {
		const char *e = std::getenv("NS_PK_KTRACE");
		g_pk_kt_armed = (e && *e && std::strcmp(e, "0") != 0) ? 1 : 0;
		if (g_pk_kt_armed) {
			const unsigned long v = std::strtoul(e, NULL, 0);
			if (v > 1) g_pk_kt_cap = (unsigned)v;
			const char *tl = std::getenv("NS_PK_KTRACE_TAIL");
			g_pk_kt_tail = tl && *tl && std::strcmp(tl, "0") != 0;
			std::fprintf(stderr, "[PK-KT] armed (NS_PK_KTRACE): kernel-boundary trace, first %u events "
			             "printed in full with KDP-pair+ECB word diffs; totals for all events at exit\n",
			             g_pk_kt_cap);
			std::atexit(PkKtraceSummary);
		}
	}
	return g_pk_kt_armed != 0;
}

static uint32_t pk_kt_addr(unsigned i)
{
	return i < 0x2000 / 4 ? g_pk_kt_kdp - 0x1000 + 4 * i : g_pk_kt_ecb + 4 * (i - 0x2000 / 4);
}

static void pk_kt_snapshot(void)
{
	g_pk_kt_have_snap = false;
	if (!g_pk_kt_kdp || !pk_mapped(g_pk_kt_kdp - 0x1000, 0x2000) || !g_pk_kt_ecb ||
	    !pk_mapped(g_pk_kt_ecb, 0x300))
		return;
	for (unsigned i = 0; i < PK_KT_WORDS; i++)
		g_pk_kt_snap[i] = ReadMacInt32(pk_kt_addr(i));
	g_pk_kt_have_snap = true;
}

static void pk_kt_diff(uint64_t n)
{
	if (!g_pk_kt_have_snap)
		return;
	unsigned changed = 0;
	char line[1024];
	int len = std::snprintf(line, sizeof line, "[PK-KT] #%llu diff:", (unsigned long long)n);
	for (unsigned i = 0; i < PK_KT_WORDS; i++) {
		const uint32_t now = ReadMacInt32(pk_kt_addr(i));
		if (now == g_pk_kt_snap[i]) continue;
		if (changed < 16 && len < (int)sizeof line - 64) {
			if (i < 0x2000 / 4) {
				const int32_t off = (int32_t)(4 * i) - 0x1000;
				len += std::snprintf(line + len, sizeof line - len, " KDP%c%03x:%08x>%08x",
				                     off < 0 ? '-' : '+', (unsigned)(off < 0 ? -off : off),
				                     g_pk_kt_snap[i], now);
			} else
				len += std::snprintf(line + len, sizeof line - len, " ECB+%03x:%08x>%08x",
				                     4 * (i - 0x2000 / 4), g_pk_kt_snap[i], now);
		}
		changed++;
	}
	std::fprintf(stderr, "%s%s (%u words changed)\n", line, changed > 16 ? " ..." : "", changed);
}

void PkKtraceEvent(const char *kind, uint32_t code, uint32_t srr0, uint32_t lr, const uint32_t *g,
                   uint32_t kdp, uint32_t ecb)
{
	if (!PkKtraceArmed())
		return;
	const uint64_t n = ++g_pk_kt_n;
	if (!std::strcmp(kind, "DEC")) g_pk_kt_dec++;
	else if (!std::strcmp(kind, "EXT")) g_pk_kt_ext++;
	else if (!std::strcmp(kind, "SC")) g_pk_kt_sc_hist[code & 0xff]++;
	else if (!std::strcmp(kind, "KCALL") && code < 17) g_pk_kt_slot_hist[code]++;
	if (n > g_pk_kt_cap) {
		if (!g_pk_kt_tail || !std::strcmp(kind, "DEC") || !std::strcmp(kind, "EXT") ||
		    (!std::strcmp(kind, "SC") && (int32_t)code == -1) ||
		    (!std::strcmp(kind, "KCALL") && code <= 1))
			return;
		std::fprintf(stderr, "[PK-KT] #%llu %s %d srr0=%08x lr=%08x r0=%08x r3=%08x r4=%08x r5=%08x "
		             "r6=%08x r7=%08x r8=%08x r24=%08x dec=%llu (tail)\n", (unsigned long long)n, kind,
		             (int)code, srr0, lr, g[0], g[3], g[4], g[5], g[6], g[7], g[8], g[24],
		             (unsigned long long)g_pk_kt_dec);
		g_pk_kt_ret_pc = !std::strcmp(kind, "SC") ? srr0 : (!std::strcmp(kind, "KCALL") && code == 8) ? lr : 0;
		g_pk_kt_ret_n = n;
		return;
	}
	if (n > 1) pk_kt_diff(n - 1);
	if (kdp && !ecb && pk_mapped(kdp + 0x658, 4)) ecb = ReadMacInt32(kdp + 0x658);   /* PA_ECB */
	if (kdp) g_pk_kt_kdp = kdp;
	if (ecb) g_pk_kt_ecb = ecb;
	std::fprintf(stderr, "[PK-KT] #%llu %s %d srr0=%08x lr=%08x r0=%08x r3=%08x r4=%08x r5=%08x "
	             "r6=%08x r7=%08x r8=%08x r9=%08x r10=%08x r24=%08x dec=%llu ext=%llu\n",
	             (unsigned long long)n, kind, (int)code, srr0, lr, g[0], g[3], g[4], g[5], g[6], g[7],
	             g[8], g[9], g[10], g[24], (unsigned long long)g_pk_kt_dec, (unsigned long long)g_pk_kt_ext);
	g_pk_kt_ret_pc = !std::strcmp(kind, "SC") ? srr0 : (!std::strcmp(kind, "KCALL") && code == 8) ? lr : 0;
	g_pk_kt_ret_n = n;
	pk_kt_snapshot();
}

static void pk_kt_block(const powerpc_registers *r, uint32_t bpc)
{
	if (g_pk_kt_ret_pc && bpc == g_pk_kt_ret_pc) {
		std::fprintf(stderr, "[PK-KT] #%llu ret r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x r8=%08x "
		             "r9=%08x r10=%08x (first block at return pc)\n", (unsigned long long)g_pk_kt_ret_n,
		             r->gpr[3], r->gpr[4], r->gpr[5], r->gpr[6], r->gpr[7], r->gpr[8], r->gpr[9],
		             r->gpr[10]);
		g_pk_kt_ret_pc = 0;
	}
	/* T1 marker on the product side (the newclassic side prints [PK-T1]). */
	static uint32_t prev = 0;
	static bool t1 = false;
	if (!t1 && bpc - 0x68060000u < 0x10000u && r->gpr[24] - 0x50000000u < 0x400000u) {
		const uint32_t r24 = r->gpr[24];
		if (r24 != prev) {
			if (r24 - 0x50001980u < 4u && prev - 0x50000334u <= 6u) {
				t1 = true;
				std::fprintf(stderr, "[PK-KT] T1 0x50000334->0x50001980 reached after event #%llu "
				             "DSErr[$AF0]=%04x dec=%llu ext=%llu\n", (unsigned long long)g_pk_kt_n,
				             ReadMacInt16(0xaf0), (unsigned long long)g_pk_kt_dec,
				             (unsigned long long)g_pk_kt_ext);
			}
			prev = r24;
		}
	}
}

void PkKtraceMark(const char *what)
{
	if (MachineProfileIsNewClassic() && !std::strcmp(what, "SYSV")) {
		const uint16_t dserr = ReadMacInt16(0xaf0);
		std::fprintf(stderr, "[PK-SYSV] DSErr[$AF0]=%04x %s t=%.3fs\n", dserr,
		             (dserr == 0 || dserr == 0xffff) ? "clean" : "NOT-CLEAN",
		             g_pk_t0 ? pk_now() - g_pk_t0 : 0.0);
		const uint32_t em = ReadMacInt32(0x2b6);
		const uint32_t gg = pk_mapped(em + 0x5c, 4) ? ReadMacInt32(em + 0x5c) : 0;
		const bool ggok = gg && pk_mapped(gg + 8, 8);
		std::fprintf(stderr, "[PK-SYSV] OSTable[$92](_EgretDispatch)=%08x $DD4=%08x Gestalt ram=%08x lram=%08x%s\n",
		             ReadMacInt32(0x400 + 0x92 * 4), ReadMacInt32(0xdd4), ggok ? ReadMacInt32(gg + 8) : 0,
		             ggok ? ReadMacInt32(gg + 12) : 0, ggok ? "" : " (gestalt globals UNREAD)");
	}
	if (g_pk_kt_armed > 0)
		std::fprintf(stderr, "[PK-KT] MARK %s after event #%llu dec=%llu\n", what,
		             (unsigned long long)g_pk_kt_n, (unsigned long long)g_pk_kt_dec);
}

void PkKtraceSummary(void)
{
	static bool done = false;
	if (done || !PkKtraceArmed()) return;
	done = true;
	std::fprintf(stderr, "[PK-KT] SUMMARY events=%llu dec=%llu ext=%llu kcall:", (unsigned long long)g_pk_kt_n,
	             (unsigned long long)g_pk_kt_dec, (unsigned long long)g_pk_kt_ext);
	for (unsigned i = 0; i < 17; i++)
		if (g_pk_kt_slot_hist[i])
			std::fprintf(stderr, " s%u=%llu", i, (unsigned long long)g_pk_kt_slot_hist[i]);
	std::fprintf(stderr, " sc(r0&0xff):");
	for (unsigned i = 0; i < 256; i++)
		if (g_pk_kt_sc_hist[i])
			std::fprintf(stderr, " %u=%llu", i, (unsigned long long)g_pk_kt_sc_hist[i]);
	std::fprintf(stderr, "\n");
	std::fflush(stderr);
}

/* ==========================================================================
 *  Trail, heartbeat, progress, watch, traphist, AF0 watch, and fault dumps
 * ========================================================================== */

static void pk_dev_report(const char *why)
{
	PkKernelStatsSnapshot snap;
	pk_snapshot_kernel_stats(&snap);
	pk_dev_report_snapshot(why, snap, stderr);
}

enum { PK_HB_AF0_UNREAD = 0x10000u };
static void pk_heartbeat(const char *why, uint32_t af0_word)
{
	PkKernelStatsSnapshot snap;
	pk_snapshot_kernel_stats(&snap);
	const double t = g_pk_t0 ? pk_now() - g_pk_t0 : 0;
	char af0[16];
	if (af0_word == PK_HB_AF0_UNREAD) std::strcpy(af0, "unread");
	else std::snprintf(af0, sizeof af0, "%04x", af0_word);
	std::fprintf(stderr, "[PK-HB] %s t=%.1fs DSErr[$AF0]=%s arena_blocks=%llu dr68k_blocks=%llu distinct_68k_pcs=%llu "
	             "last_68k_pc=%08x slot0=%u", why, t, af0, (unsigned long long)g_pk_arena_blocks,
	             (unsigned long long)g_pk_68k_blocks, (unsigned long long)g_pk_distinct_r24,
	             g_pk_last_r24, snap.slot0_resumes);
	for (unsigned i = 1; i < 17; i++)
		if (snap.slot_counts[i])
			std::fprintf(stderr, " slot%u=%llu", i, (unsigned long long)snap.slot_counts[i]);
	unsigned nsc = 0;
	for (unsigned i = 0; i < 256; i++)
		if (snap.sc_counts[i]) nsc++;
	std::fprintf(stderr, " sc_distinct=%u (lane: interp+jit count sites)\n", nsc);
	pk_kernel_stats_report(snap, stderr);
	std::fflush(stderr);
}

void PkReadyWork(void)
{
	if (!MachineProfileIsNewClassic())
		return;
	pk_heartbeat("ready", ReadMacInt16(0xaf0));
}

static void pk_trail_dump_n(const char *why, unsigned want)
{
	g_pk_trail.dump_n(why, want, stderr);
}

static void pk_trail_dump(const char *why)
{
	static bool done = false;
	if (done || g_pk_trail.count == 0) return;
	done = true;
	pk_trail_dump_n(why, 96);
}

void pk_trail_atexit(void)
{
	pk_heartbeat("exit", PK_HB_AF0_UNREAD);
	pk_dev_report("exit");
	pk_trail_dump("process exit");
}

static uint8_t  g_pk_r24_seen[0x400000 / 2 / 8];   /* one bit per 68k halfword in ROM */
static uint32_t g_pk_prev_r24 = 0;
static bool     g_pk_t1_done = false;
static double   g_pk_next_hb = 0;
enum { PK_JUMPS = 256 };
static struct { uint32_t from, to; } g_pk_jumps[PK_JUMPS];
static uint64_t g_pk_jumps_n = 0;
static uint32_t g_pk_same_r24 = 0;
static const powerpc_registers *g_pk_regs = NULL;

static void pk_jumps_dump(const char *why)
{
	const uint64_t end = g_pk_jumps_n, n = end < 200 ? end : 200;
	std::fprintf(stderr, "[PK-PATH] %s: last %llu of %llu 68k control transfers (from -> to)\n", why,
	             (unsigned long long)n, (unsigned long long)end);
	for (uint64_t i = end - n; i < end; i++)
		std::fprintf(stderr, "[PK-PATH]   %08x -> %08x\n", g_pk_jumps[i % PK_JUMPS].from,
		             g_pk_jumps[i % PK_JUMPS].to);
}

static void pk_68k_regs(const char *why)
{
	const powerpc_registers *r = g_pk_regs;
	if (!r) return;
	std::fprintf(stderr, "[PK-68K] %s d0-d7: %08x %08x %08x %08x %08x %08x %08x %08x\n", why,
	             r->gpr[8], r->gpr[9], r->gpr[10], r->gpr[11], r->gpr[12], r->gpr[13], r->gpr[14],
	             r->gpr[15]);
	std::fprintf(stderr, "[PK-68K] %s a0-a4: %08x %08x %08x %08x %08x r21-r23: %08x %08x %08x "
	             "a7(r1)=%08x\n", why, r->gpr[16], r->gpr[17], r->gpr[18], r->gpr[19], r->gpr[20],
	             r->gpr[21], r->gpr[22], r->gpr[23], r->gpr[1]);
	std::fprintf(stderr, "[PK-68K] %s lowmem: $AF0(DSErrCode)=%04x [$C44..$C4C]=%08x %08x %08x "
	             "$2400=%08x $2408=%08x $DD8(UnivInfo)=%08x $1D4(VIA)=%08x\n", why, ReadMacInt16(0xaf0),
	             ReadMacInt32(0xc44), ReadMacInt32(0xc48), ReadMacInt32(0xc4c), ReadMacInt32(0x2400),
	             ReadMacInt32(0x2408), ReadMacInt32(0xdd8), ReadMacInt32(0x1d4));
}

static void pk_park_halt(const char *what)
{
	std::fprintf(stderr, "[PK] PARK %s t=%.3fs\n", what, pk_now() - g_pk_t0);
	pk_68k_regs("park");
	pk_jumps_dump("park");
	pk_heartbeat("park", ReadMacInt16(0xaf0));
	pk_dev_report("park");
	std::fprintf(stderr, "[PK] HALT: clean stop at a guest dead-spin\n");
	std::fflush(stderr);
	QuitEmulator();
}

void pk_halt(const char *what, const powerpc_registers *r)
{
	PkKernelStatsSnapshot snap;
	pk_snapshot_kernel_stats(&snap);
	uint64_t rgn[5] = {0, 0, 0, 0, 0};
	uint32_t hwm = 0;
	ns_jit_region_block_counts(rgn, &hwm);
	const double t = g_pk_t0 ? pk_now() - g_pk_t0 : 0;
	std::fprintf(stderr, "[PK] UNIMPLEMENTED %s pc=%08x lr=%08x ctr=%08x cr=%08x msr=%08x t=%.3fs\n",
	             what, r->pc, r->lr, r->ctr, r->cr.get(), r->msr, t);
	for (int g = 0; g < 32; g += 8)
		std::fprintf(stderr, "[PK]   r%d-r%d: %08x %08x %08x %08x %08x %08x %08x %08x\n", g, g + 7,
		             r->gpr[g], r->gpr[g + 1], r->gpr[g + 2], r->gpr[g + 3], r->gpr[g + 4],
		             r->gpr[g + 5], r->gpr[g + 6], r->gpr[g + 7]);
	std::fprintf(stderr, "[PK]   68k: pc(r24)=%08x a7(r1)=%08x opcode(r27)=%08x sr-ish(r25)=%08x\n",
	             r->gpr[24], r->gpr[1], r->gpr[27], r->gpr[25]);
	std::fprintf(stderr, "[PK] final-heartbeat t=%.3fs jNK=%llu jDR=%llu jRAM=%llu jOTH=%llu jARN=%llu "
	             "[PROGRESS hwm=%u] pk_arena_blocks=%llu pk_68k_dispatch_blocks=%llu "
	             "slot0_resumes=%u forges=%u\n", t,
	             (unsigned long long)rgn[0], (unsigned long long)rgn[1], (unsigned long long)rgn[2],
	             (unsigned long long)rgn[3], (unsigned long long)rgn[4], hwm,
	             (unsigned long long)g_pk_arena_blocks, (unsigned long long)g_pk_68k_blocks,
	             snap.slot0_resumes, snap.forges);
	for (unsigned i = 0; i < 17; i++)
		if (snap.slot_counts[i])
			std::fprintf(stderr, "[PK]   kcall slot%u (%s) x%llu\n", i, pk_slot_name(i),
			             (unsigned long long)snap.slot_counts[i]);
	pk_68k_regs("halt");
	pk_jumps_dump("halt");
	pk_heartbeat("halt", ReadMacInt16(0xaf0));
	pk_dev_report("halt");
	pk_trail_dump("halt");
	std::fprintf(stderr, "[PK] HALT: clean stop at the first unserved kernel call (PK-0 scope)\n");
	std::fflush(stderr);
	QuitEmulator();
}

static uint32_t g_pk_watch[8];
static unsigned g_pk_nwatch = 0;
static bool g_pk_watch_done[8];

static void pk_watch_init(void)
{
	static bool init = false;
	if (init) return;
	init = true;
	const char *e = std::getenv("NS_PK_WATCH68K");
	if (!e || !*e) return;
	for (const char *p = e; *p && g_pk_nwatch < 8;) {
		char *end = NULL;
		const unsigned long v = std::strtoul(p, &end, 16);
		if (end == p) break;
		g_pk_watch[g_pk_nwatch++] = (uint32_t)v;
		p = (*end == ',') ? end + 1 : end;
	}
	std::fprintf(stderr, "[PK-WATCH] armed (NS_PK_WATCH68K): %u 68k PCs\n", g_pk_nwatch);
}

static void pk_watch_check(uint32_t r24)
{
	for (unsigned i = 0; i < g_pk_nwatch; i++) {
		if (g_pk_watch_done[i] || r24 - g_pk_watch[i] >= 4u) continue;
		g_pk_watch_done[i] = true;
		const powerpc_registers *r = g_pk_regs;
		if (!r) return;
		std::fprintf(stderr, "[PK-WATCH] 68k pc=%08x hit (r24=%08x) d0-d7=%08x %08x %08x %08x %08x %08x %08x %08x "
		             "a0-a4=%08x %08x %08x %08x %08x a7=%08x t=%.3fs\n", g_pk_watch[i], r24, r->gpr[8], r->gpr[9],
		             r->gpr[10], r->gpr[11], r->gpr[12], r->gpr[13], r->gpr[14], r->gpr[15], r->gpr[16],
		             r->gpr[17], r->gpr[18], r->gpr[19], r->gpr[20], r->gpr[1], pk_now() - g_pk_t0);
		if (g_pk_watch[i] < ROMBase && pk_mapped(g_pk_watch[i] - 0x100, 0x200)) {
			const uint32_t b = g_pk_watch[i] - 0x100;
			for (uint32_t o = 0; o < 0x200; o += 32) {
				char hx[80]; int hl = 0;
				for (uint32_t k = 0; k < 32; k++)
					hl += std::snprintf(hx + hl, sizeof hx - hl, "%02x", ReadMacInt8(b + o + k));
				std::fprintf(stderr, "[PK-WATCH]   mem %08x: %s\n", b + o, hx);
			}
		}
		const uint32_t sp = r->gpr[1];
		if (pk_mapped(sp, 32))
			std::fprintf(stderr, "[PK-WATCH]   stack: %08x %08x %08x %08x %08x %08x %08x %08x\n",
			             ReadMacInt32(sp), ReadMacInt32(sp + 4), ReadMacInt32(sp + 8), ReadMacInt32(sp + 12),
			             ReadMacInt32(sp + 16), ReadMacInt32(sp + 20), ReadMacInt32(sp + 24), ReadMacInt32(sp + 28));
	}
}

static std::map<uint64_t, uint32_t> g_pk_th;
static unsigned g_pk_th_logged = 0;

static void pk_th_print(const char *why)
{
	std::vector<std::pair<uint32_t, uint64_t> > v;
	for (std::map<uint64_t, uint32_t>::iterator it = g_pk_th.begin(); it != g_pk_th.end(); ++it)
		v.push_back(std::make_pair(it->second, it->first));
	std::sort(v.rbegin(), v.rend());
	std::fprintf(stderr, "[PK-TRAPHIST] %s top ABE9 (caller:sel):", why);
	for (size_t i = 0; i < v.size() && i < 12; i++)
		std::fprintf(stderr, " %08x:%x=%u", (uint32_t)(v[i].second >> 16), (unsigned)(v[i].second & 0xffff), v[i].first);
	std::fprintf(stderr, "\n");
	std::vector<std::pair<uint32_t, uint32_t> > c;
	for (std::map<uint32_t, uint32_t>::iterator it = g_pk_chain.begin(); it != g_pk_chain.end(); ++it)
		c.push_back(std::make_pair(it->second, it->first));
	std::sort(c.rbegin(), c.rend());
	std::fprintf(stderr, "[PK-CHAIN] %s top native callers behind sc -1:", why);
	for (size_t i = 0; i < c.size() && i < 8; i++)
		std::fprintf(stderr, " %08x=%u", c[i].second, c[i].first);
	std::fprintf(stderr, "\n");
	std::vector<std::pair<uint32_t, uint64_t> > k;
	for (std::map<uint64_t, uint32_t>::iterator it = g_pk_k1.begin(); it != g_pk_k1.end(); ++it)
		k.push_back(std::make_pair(it->second, it->first));
	std::sort(k.rbegin(), k.rend());
	std::fprintf(stderr, "[PK-K1] %s top 68k->native calls (68k pc r24 : [a7]):", why);
	for (size_t i = 0; i < k.size() && i < 8; i++)
		std::fprintf(stderr, " %08x:%08x=%u", (uint32_t)(k[i].second >> 32), (uint32_t)k[i].second, k[i].first);
	std::fprintf(stderr, "\n");
}

static uint64_t g_pk_th_dispatches = 0, g_pk_th_ata = 0;

static void pk_th_atexit(void)
{
	pk_th_print("exit");
	std::fprintf(stderr, "[PK-TRAPHIST] ATAManager($AAF1) observations=%llu of %llu A-line dispatcher "
	             "observations (lane: newclassic dispatcher hook 0x5000dfa4)\n",
	             (unsigned long long)g_pk_th_ata, (unsigned long long)g_pk_th_dispatches);
}

static bool pk_th_str(uint32_t a, char *out, size_t n)
{
	if (!pk_mapped(a, 4) || a < 0x1000) return false;
	size_t k = 0;
	for (; k + 1 < n && pk_mapped(a + (uint32_t)k, 1); k++) {
		const uint8_t c = ReadMacInt8(a + (uint32_t)k);
		if (!c) break;
		if (c < 0x20 || c > 0x7e) return false;
		out[k] = (char)c;
	}
	out[k] = 0;
	return k >= 3;
}

static void pk_trap_hist(const powerpc_registers *r, uint32_t r24)
{
	if (g_pk_th_armed < 0) {
		const char *e = std::getenv("NS_PK_TRAPHIST");
		g_pk_th_armed = (e && *e && std::strcmp(e, "0") != 0) ? 1 : 0;
		if (g_pk_th_armed) {
			std::fprintf(stderr, "[PK-TRAPHIST] armed (NS_PK_TRAPHIST)\n");
			std::atexit(pk_th_atexit);
		}
	}
	if (!g_pk_th_armed || r24 - 0x5000dfa4u >= 4u) return;
	const uint32_t a7 = r->gpr[1];
	if (!pk_mapped(a7, 0x30)) return;
	const uint32_t pc = ReadMacInt32(a7 + 0xa);
	if (!pk_mapped(pc, 2)) return;
	g_pk_th_dispatches++;
	if (ReadMacInt16(pc) == 0xaaf1) {
		if (g_pk_th_ata++ < 8)
			std::fprintf(stderr, "[PK-TRAPHIST] ATAManager caller=%08x a0=%08x d0=%08x\n", pc,
			             (unsigned)r->gpr[16], (unsigned)r->gpr[8]);
		return;
	}
	if (ReadMacInt16(pc) != 0xabe9) return;
	const uint32_t sel = r->gpr[8] & 0xffff;   /* d0 */
	const uint64_t key = ((uint64_t)pc << 16) | sel;
	if (g_pk_th[key]++ == 0 && g_pk_th_logged < 48) {
		g_pk_th_logged++;
		char line[512];
		int len = std::snprintf(line, sizeof line, "[PK-TRAPHIST] new ABE9 caller=%08x sel=%x args:", pc, sel);
		for (uint32_t o = 0xe; o < 0x2e && len < (int)sizeof line - 80; o += 4) {
			const uint32_t w = ReadMacInt32(a7 + o);
			char str[48];
			if (pk_th_str(w, str, sizeof str))
				len += std::snprintf(line + len, sizeof line - len, " %08x\"%s\"", w, str);
			else
				len += std::snprintf(line + len, sizeof line - len, " %08x", w);
		}
		std::fprintf(stderr, "%s\n", line);
	}
}

bool pk_traphist_armed(void)
{
	return g_pk_th_armed > 0;
}

void pk_traphist_record_k1(uint32_t r24, uint32_t a7)
{
	const uint32_t ret = pk_mapped(a7, 8) ? ReadMacInt32(a7) : 0;
	g_pk_k1[((uint64_t)r24 << 32) | ret]++;
}

void pk_traphist_record_mixed_and_chain(uint32_t lr, uint32_t proc, uint32_t sp)
{
	g_pk_mixed[((uint64_t)lr << 32) | proc]++;
	uint32_t chain[8] = {0};
	unsigned n = 0;
	for (; n < 8 && pk_mapped(sp, 12); n++) {
		sp = ReadMacInt32(sp);
		if (!pk_mapped(sp, 12)) break;
		chain[n] = ReadMacInt32(sp + 8);
	}
	uint32_t key = 0;
	for (unsigned i = 0; i < n && !key; i++) {
		const uint32_t l = chain[i];
		if (l && !(l - 0x50100000u < 0x10000u) && !(l - 0x5017e000u < 0x2000u) &&
		    !(l - 0x500e0000u < 0x20000u))
			key = l;
	}
	if (g_pk_chain[key]++ == 0 && g_pk_chain.size() <= 24)
		std::fprintf(stderr, "[PK-CHAIN] new native caller %08x (lr=%08x proc=%08x) chain %08x %08x %08x "
		             "%08x %08x %08x %08x %08x\n", key, lr, proc, chain[0], chain[1], chain[2],
		             chain[3], chain[4], chain[5], chain[6], chain[7]);
}

static std::map<uint32_t, uint32_t> g_pk_hot;

static void pk_hot_print(void)
{
	std::vector<std::pair<uint32_t, uint32_t> > v;
	for (std::map<uint32_t, uint32_t>::iterator it = g_pk_hot.begin(); it != g_pk_hot.end(); ++it)
		v.push_back(std::make_pair(it->second, it->first));
	std::sort(v.rbegin(), v.rend());
	std::fprintf(stderr, "[PK-HOT] top 68k pages:");
	for (size_t i = 0; i < v.size() && i < 8; i++)
		std::fprintf(stderr, " %08x=%u", v[i].second, v[i].first);
	{
		std::vector<std::pair<uint32_t, uint64_t> > m;
		for (std::map<uint64_t, uint32_t>::iterator it = g_pk_mixed.begin(); it != g_pk_mixed.end(); ++it)
			m.push_back(std::make_pair(it->second, it->first));
		std::sort(m.rbegin(), m.rend());
		std::fprintf(stderr, " | native->68k (lr:proc):");
		for (size_t i = 0; i < m.size() && i < 6; i++)
			std::fprintf(stderr, " %08x:%08x=%u", (uint32_t)(m[i].second >> 32), (uint32_t)m[i].second, m[i].first);
		g_pk_mixed.clear();
	}
	std::fprintf(stderr, " | MemTop=%08x BufPtr=%08x SysZone=%08x ApplZone=%08x HeapEnd=%08x Ticks=%u "
	             "SysVersion($15A)=%04x SysMap($A58)=%04x BootDrive($210)=%04x DrvQHdr($308)=%08x\n",
	             ReadMacInt32(0x108), ReadMacInt32(0x10c), ReadMacInt32(0x2a6), ReadMacInt32(0x2aa),
	             ReadMacInt32(0x114), ReadMacInt32(0x16a), ReadMacInt16(0x15a), ReadMacInt16(0xa58),
	             ReadMacInt16(0x210), ReadMacInt32(0x30a));
	g_pk_hot.clear();
}

static void pk_68k_progress(uint32_t r24)
{
	if ((g_pk_68k_blocks & 0xfff) == 0) g_pk_hot[r24 & ~0xfffu]++;
	if (g_pk_th_armed != 0 && g_pk_regs) pk_trap_hist(g_pk_regs, r24);
	pk_watch_init();
	if (g_pk_nwatch) pk_watch_check(r24);
	const uint32_t h = (r24 - 0x50000000u) >> 1;
	if (!(g_pk_r24_seen[h >> 3] & (1u << (h & 7)))) {
		g_pk_r24_seen[h >> 3] |= (uint8_t)(1u << (h & 7));
		g_pk_distinct_r24++;
	}
	if (r24 != g_pk_prev_r24) {
		if (r24 - g_pk_prev_r24 > 10u && !(r24 - 0x500047aeu <= 2u && g_pk_prev_r24 - 0x500047aeu <= 2u)) {
			bool dup = false;
			for (uint64_t j = 1; j <= 6 && j <= g_pk_jumps_n; j++) {
				const unsigned q = (unsigned)((g_pk_jumps_n - j) % PK_JUMPS);
				if (g_pk_jumps[q].from == g_pk_prev_r24 && g_pk_jumps[q].to == r24) { dup = true; break; }
			}
			if (!dup) {
				const unsigned k = (unsigned)(g_pk_jumps_n++ % PK_JUMPS);
				g_pk_jumps[k].from = g_pk_prev_r24; g_pk_jumps[k].to = r24;
			}
		}
		if (r24 - 0x500047aeu > 2u) g_pk_same_r24 = 0;
		if (!g_pk_t1_done && r24 - 0x50001980u < 4u && g_pk_prev_r24 - 0x50000334u <= 6u) {
			g_pk_t1_done = true;
			const uint16_t dserr = ReadMacInt16(0xaf0);
			std::fprintf(stderr, "[PK-T1] REACHED 0x50001980 from 68k pc 0x%08x (r24=%08x) "
			             "DSErr[$AF0]=%04x %s t=%.3fs distinct_r24=%llu\n", g_pk_prev_r24, r24,
			             dserr, (dserr == 0 || dserr == 0xffff) ? "clean" : "NOT-CLEAN",
			             pk_now() - g_pk_t0, (unsigned long long)g_pk_distinct_r24);
		}
		g_pk_prev_r24 = r24;
	}
	g_pk_last_r24 = r24;
	if (r24 - 0x500047aeu <= 2u) {
		if (++g_pk_same_r24 == (1u << 20))
			pk_park_halt("SysError dead-spin at 0x500047ae");
	}
	if ((g_pk_68k_blocks & 0xfffff) == 0) {
		const double t = pk_now();
		if (t >= g_pk_next_hb) {
			g_pk_next_hb = t + 5.0;
			pk_heartbeat("5s", ReadMacInt16(0xaf0));
			pk_hot_print();
			if (g_pk_th_armed > 0) pk_th_print("5s");
			static uint64_t last_distinct = 0;
			static unsigned frozen = 0;
			frozen = (g_pk_distinct_r24 == last_distinct) ? frozen + 1 : 0;
			last_distinct = g_pk_distinct_r24;
			if (frozen >= 12) {
				char why[96];
				std::snprintf(why, sizeof why, "68k progress frozen 60 s (distinct_68k_pcs=%llu) last_pc=%08x",
				              (unsigned long long)g_pk_distinct_r24, r24);
				pk_park_halt(why);
			}
		}
	}
}

static void pk_research_hook(uint32_t bpc, uint32_t r24, uint32_t r27, uint32_t r1)
{
	g_pk_trail.record(bpc, r24, r27, r1);
	if (bpc - PK_ARENA_BASE < PK_ARENA_SIZE)
		g_pk_arena_blocks++;
	if (bpc - PK_ARENA_BASE < PK_ARENA_SIZE && r24 - 0x50000000u < 0x400000u) {
		static bool once = false;
		if (!once) {
			once = true;
			std::fprintf(stderr, "[PK] diag first arena-wide block with ROM r24: r24=%08x bpc=%08x "
			             "t=%.3fs (not the scored token)\n", r24, bpc, pk_now() - g_pk_t0);
		}
	}
	if (bpc - (PK_ARENA_BASE + 0x10000u) < 0x19b40u || bpc - (ROMBase + 0x310000u) < 0x19b40u) {
		static bool once = false;
		if (!once) {
			once = true;
			std::fprintf(stderr, "[PK] NK-ENTERED: block at %08x is inside a NanoKernel copy "
			             "(PK-0 invariant violated)\n", bpc);
		}
	}
	if (g_pk_nwatch && bpc - 0x68060000u < 0x10000u && r24 < RAMBase + RAMSize)
		pk_watch_check(r24);
	if (bpc - 0x68060000u < 0x10000u && r24 - 0x50000000u < 0x400000u) {
		g_pk_68k_blocks++;
		pk_68k_progress(r24);
		if (g_pk_68k_blocks == 1)
			std::fprintf(stderr, "[DR68K] first instruction (pk arena-gated): r24=0x%08x "
			             "ppc_block=0x%08x opcode(r27)=%04x t=%.3fs\n", r24, bpc,
			             r27 & 0xffff, pk_now() - g_pk_t0);
	}
}

static int g_pk_af0w = -1;
static uint16_t g_pk_af0w_last = 0xffff;
static uint32_t g_pk_b78w_last = 0;
static uint16_t g_pk_b20w_last = 0;
static unsigned g_pk_af0w_prints = 0, g_pk_lmw_prints = 0;

static void pk_af0_watch(const powerpc_registers *r, uint32_t bpc)
{
	const uint16_t af0 = ReadMacInt16(0xaf0);
	const uint32_t b78 = ReadMacInt32(0xb78);
	const uint16_t b20 = ReadMacInt16(0xb20);
	if (af0 == g_pk_af0w_last && b78 == g_pk_b78w_last && b20 == g_pk_b20w_last) return;
	static double t_first = 0;
	if (t_first == 0) t_first = g_pk_t0 ? g_pk_t0 : pk_now();
	const double t = pk_now() - t_first;
	if (b20 != g_pk_b20w_last && g_pk_lmw_prints < 32) {
		g_pk_lmw_prints++;
		std::fprintf(stderr, "[PK-LOWMEM] $B20 %04x -> %04x ($B20.5=%u $B21.3=%u $B21.4=%u) r24=%08x t=%.3fs\n",
		             g_pk_b20w_last, b20, (b20 >> 13) & 1u, (b20 >> 3) & 1u, (b20 >> 4) & 1u, r->gpr[24], t);
	}
	g_pk_b20w_last = b20;
	if (b78 != g_pk_b78w_last && g_pk_lmw_prints < 32) {
		g_pk_lmw_prints++;
		std::fprintf(stderr, "[PK-LOWMEM] $B78 %08x -> %08x bpc=%08x r24=%08x lr=%08x t=%.3fs\n",
		             g_pk_b78w_last, b78, bpc, r->gpr[24], r->lr, t);
	}
	g_pk_b78w_last = b78;
	if (af0 == g_pk_af0w_last) return;
	const uint16_t was = g_pk_af0w_last;
	g_pk_af0w_last = af0;
	if (g_pk_af0w_prints >= 24) return;
	g_pk_af0w_prints++;
	const bool err = af0 != 0 && af0 != 0xffff;
	const unsigned k = (unsigned)((g_pk_trail.count - 2) % PK_TRAIL);
	PkKernelStatsSnapshot snap;
	pk_snapshot_kernel_stats(&snap);
	std::fprintf(stderr, "[PK-LOWMEM] $AF0 %04x -> %04x%s bpc=%08x prev_bpc=%08x r24=%08x lr=%08x ctr=%08x "
	             "r1=%08x ctx=%s task=%08x t=%.3fs\n", was, af0, err ? " ERROR" : "", bpc,
	             g_pk_trail.count >= 2 ? g_pk_trail.entries[k].bpc : 0, r->gpr[24], r->lr, r->ctr, r->gpr[1],
	             snap.ctx_is_alt ? "alt" : "system", snap.cur_task, t);
	if (!err) return;
	std::fprintf(stderr, "[PK-LOWMEM]   r3-r12: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
	             r->gpr[3], r->gpr[4], r->gpr[5], r->gpr[6], r->gpr[7], r->gpr[8], r->gpr[9], r->gpr[10],
	             r->gpr[11], r->gpr[12]);
	uint32_t sp = r->gpr[1];
	for (unsigned f = 0; f < 12 && pk_mapped(sp, 12); f++) {
		std::fprintf(stderr, "[PK-LOWMEM]   frame %u sp=%08x saved_lr=%08x\n", f, sp, ReadMacInt32(sp + 8));
		const uint32_t nsp = ReadMacInt32(sp);
		if (nsp <= sp) break;
		sp = nsp;
	}
	if (pk_mapped(r->gpr[1], 64)) {
		for (uint32_t o = 0; o < 64; o += 32)
			std::fprintf(stderr, "[PK-LOWMEM]   stack+%02x: %08x %08x %08x %08x %08x %08x %08x %08x\n", o,
			             ReadMacInt32(r->gpr[1] + o), ReadMacInt32(r->gpr[1] + o + 4), ReadMacInt32(r->gpr[1] + o + 8),
			             ReadMacInt32(r->gpr[1] + o + 12), ReadMacInt32(r->gpr[1] + o + 16), ReadMacInt32(r->gpr[1] + o + 20),
			             ReadMacInt32(r->gpr[1] + o + 24), ReadMacInt32(r->gpr[1] + o + 28));
	}
	pk_trail_dump_n("$AF0 error", 64);
	pk_jumps_dump("$AF0 error");
	static bool dumped = false;
	const char *path = std::getenv("NS_PK_AF0_DUMP");
	if (!dumped && path && *path) {
		dumped = true;
		FILE *f = std::fopen(path, "wb");
		const size_t n = f ? std::fwrite(Mac2HostAddr(RAMBase), 1, RAMSize, f) : 0;
		if (f) std::fclose(f);
		std::fprintf(stderr, "[PK-LOWMEM] RAM dump %s wrote=%zu of %u (base %08x)\n", path, n, RAMSize, RAMBase);
	}
	std::fflush(stderr);
}

void PkCountHook(const powerpc_registers *r, uint32_t bpc)
{
	if (g_pk_count_hook_state < 0) {
		g_pk_count_hook_state = MachineProfileIsNewClassic() ? 1 : 0;
		if (!g_pk_count_hook_state)
			return;
		std::fprintf(stderr, "[PK] witness live at the region-count site: first block bpc=%08x "
		             "r24=%08x\n", bpc, r->gpr[24]);
	}
	g_pk_regs = r;
	pk_research_hook(bpc, r->gpr[24], r->gpr[27], r->gpr[1]);
	if (g_pk_af0w < 0) {
		const char *e = std::getenv("NS_PK_AF0_WATCH");
		g_pk_af0w = (e && *e && std::strcmp(e, "0") != 0) ? 1 : 0;
		if (g_pk_af0w)
			std::fprintf(stderr, "[PK-LOWMEM] armed (NS_PK_AF0_WATCH): $AF0 and $B78 transitions\n");
	}
	if (g_pk_af0w > 0)
		pk_af0_watch(r, bpc);
	if (g_pk_kt_armed > 0)
		pk_kt_block(r, bpc);
}

void PkHostFaultReport(uint64_t host_ea)
{
	if (!MachineProfileIsNewClassic())
		return;
	PkKernelStatsSnapshot snap;
	pk_snapshot_kernel_stats(&snap);
	uint64_t rgn[5] = {0, 0, 0, 0, 0};
	uint32_t hwm = 0;
	ns_jit_region_block_counts(rgn, &hwm);
	const double t = g_pk_t0 ? pk_now() - g_pk_t0 : 0;
	std::fprintf(stderr, "[PK] HOST-FAULT host_ea=0x%llx guest_ea~0x%08x t=%.3fs: no kernel call "
	             "reached; the guest access below is the next PK-1 item\n",
	             (unsigned long long)host_ea, (uint32_t)(host_ea & 0xffffffffu), t);
	std::fprintf(stderr, "[PK] final-heartbeat t=%.3fs jNK=%llu jDR=%llu jRAM=%llu jOTH=%llu jARN=%llu "
	             "[PROGRESS hwm=%u] pk_arena_blocks=%llu pk_68k_dispatch_blocks=%llu "
	             "slot0_resumes=%u forges=%u\n", t,
	             (unsigned long long)rgn[0], (unsigned long long)rgn[1], (unsigned long long)rgn[2],
	             (unsigned long long)rgn[3], (unsigned long long)rgn[4], hwm,
	             (unsigned long long)g_pk_arena_blocks, (unsigned long long)g_pk_68k_blocks,
	             snap.slot0_resumes, snap.forges);
	pk_68k_regs("host-fault");
	pk_jumps_dump("host-fault");
	pk_heartbeat("host-fault", ReadMacInt16(0xaf0));
	pk_dev_report("host-fault");
	pk_trail_dump("host fault");
	{
		const uint32_t blk = ReadMacInt32(PK_LA_EMULATOR_DATA + 0x708);
		if (pk_mapped(blk, 0x44))
			for (uint32_t o = 0; o < 0x44; o += 0x20)
				std::fprintf(stderr, "[PK] host-fault 68k block [EDP+0x708]=%08x +%02x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
				             blk, o, ReadMacInt32(blk + o), ReadMacInt32(blk + o + 4), ReadMacInt32(blk + o + 8),
				             ReadMacInt32(blk + o + 12), ReadMacInt32(blk + o + 16), ReadMacInt32(blk + o + 20),
				             ReadMacInt32(blk + o + 24), ReadMacInt32(blk + o + 28));
		std::fprintf(stderr, "[PK] host-fault ctx=%s preempts=%llu CB=[EDP+0x710]=%08x\n",
		             snap.ctx_is_alt ? "alt" : "system", (unsigned long long)snap.preempts,
		             ReadMacInt32(PK_LA_EMULATOR_DATA + 0x710));
		const char *path = std::getenv("NS_PK_AF0_DUMP");
		static bool dumped = false;
		if (!dumped && path && *path) {
			dumped = true;
			FILE *f = std::fopen(path, "wb");
			const size_t w = f ? std::fwrite(Mac2HostAddr(RAMBase), 1, RAMSize, f) : 0;
			if (f) std::fclose(f);
			std::fprintf(stderr, "[PK] host-fault RAM dump %s wrote=%zu of %u\n", path, w, RAMSize);
		}
	}
}

void PkBlockHook(powerpc_registers *r, uint32_t bpc)
{
	if (g_pk_block_hook_state < 0) {
		{
			const char *th = std::getenv("NS_PK_TRAPHIST");
			const bool tha = th && *th && std::strcmp(th, "0") != 0;
			const char *aw = std::getenv("NS_PK_AF0_WATCH");
			const bool awa = aw && *aw && std::strcmp(aw, "0") != 0 && !MachineProfileIsNewClassic();
			g_pk_block_hook_state = (PkRefDumpArmed() || PkKtraceArmed() || tha || awa) ? 1 : 0;
			if (awa) {
				g_pk_af0w = 1;
				std::fprintf(stderr, "[PK-LOWMEM] armed (NS_PK_AF0_WATCH, product DR lane)\n");
			}
		}
		if (!g_pk_block_hook_state)
			return;
	}
	if (PkRefDumpArmed())
		pk_ref_hook(r, bpc);
	if (g_pk_th_armed != 0 && bpc - 0x68060000u < 0x10000u)
		pk_trap_hist(r, r->gpr[24]);
	if (g_pk_kt_armed > 0)
		pk_kt_block(r, bpc);
	if (g_pk_af0w > 0 && !MachineProfileIsNewClassic())
		pk_af0_watch(r, bpc);
}

#endif /* !MACHINE_PROFILE_STANDALONE_TEST */
