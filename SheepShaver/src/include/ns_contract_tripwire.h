/*
 *  ns_contract_tripwire.h - NS_CONTRACT_TRIPWIRE=1: how often does main's CPU
 *  rely on each NON-ARCHITECTURAL contract during a real boot? (#2927 WP2)
 *
 *  WHY (technical): the thin-backend census (#2927) lists contracts main keeps
 *  that a real PowerPC does not have -- illegal opcodes as no-ops, no privilege
 *  checks, unmodelled SPRs reading 0, the forge KDP/EDP/IRP copies the arena
 *  68k emulator reads instead of the live NanoKernel records,
 *  EA-keyed apertures, dropped ROM/past-RAM accesses, PC-keyed interrupt holds.
 *  Each is only deletable if a real boot does not lean on it; the census was
 *  source-only, so this counts the leaning.  WHY (plain): before removing a
 *  crutch, see whether anyone is standing on it.
 *
 *  Contract: default OFF.  Off costs one load of a zero-initialised word and a
 *  not-taken branch at each C site; the armed arena census also emits JIT
 *  instrumentation. Hooks only count and log: they must preserve guest registers,
 *  memory and control state. The native census counts attempts before access;
 *  it is not a count of completed operations, and can include retries.
 *
 *  Output: one [CONTRACT] line per row at [READY] and at exit, name first:
 *    [CONTRACT] name=<row> hits=N first_pc=XXXXXXXX last_pc=XXXXXXXX [k=v...] when=READY|exit
 *  The READY table is complete on its own; exit rows need a normal exit, Quit(),
 *  or the NS_TERM_DUMP drain (a wrapper SIGTERM without it, or SIGKILL, prints none).
 *  Plus at most 16 [CONTRACT-DIFF] lines for the first per-access forge/live
 *  disagreements and 8 more for mirror-copy rows. The first DEC copy
 *  disagreement is flushed immediately and can add one line after that cap.
 *
 *  NOT established: the existing forge.access.* rows do not include native JIT
 *  hits unless that code calls a C slow path (ppc_jit_interp_one, the XLATE miss handler, the
 *  host fault handler).  The JIT bridges every privileged op and every SPR other than
 *  LR/CTR/XER/VRSAVE to the interpreter handlers where priv.* and spr.* count.  #2942
 *  compiles SRR0/SRR1 moves, mfmsr, mfsr and mfsrin natively by default (#2950 adds
 *  SPRG0-3 moves); that would
 *  blind priv.pr1.msr/.sr and part of .spr (priv.exec_all cannot detect it), so the
 *  dependency is ENFORCED: ppc-jit.cpp jit_sysreg_priv_observed() (true when
 *  NS_CONTRACT_TRIPWIRE=1, via ns_contract_tripwire_wants_sysreg_bridge()) keeps every
 *  native site on the bridge, pinned by jit-test/run-native-sysreg.sh.
 *  forge.access.* and aperture.* see the interpreter, jit_interp_one and XLATE
 *  first-touch lanes only; a zero there prints reached=no, NOT a measured zero.
 *  rom_write_drop and past_ram.* hook the only drop paths (the host write-protect
 *  skip and the JIT past-RAM claim); their zeros have no runtime witness.
 *  irq.* rows count the NanoKernel-supervisor EXT/DEC injection seam only, and
 *  their arena class excludes the ROM DR emulator range.
 *  A zero row is a measurement only if its family's witness row is non-zero
 *  (priv.exec_all for priv.*, irq.riser_window_checked for irq.held_riser_window,
 *  clean aperture.control.* rows for that side's aperture verdicts).
 */
#ifndef NS_CONTRACT_TRIPWIRE_H
#define NS_CONTRACT_TRIPWIRE_H

#include "ns_wp3_arena_census.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum NsContractId {
	NS_CT_ILLEGAL_NOP_OTHER, NS_CT_ILLEGAL_NOP_UNTAKEN_TRAP, NS_CT_ILLEGAL_NOP_TLB,
	NS_CT_PRIV_EXEC_ALL, NS_CT_PRIV_PR1_MSR, NS_CT_PRIV_PR1_SR, NS_CT_PRIV_PR1_SPR,
	NS_CT_PRIV_PR1_RFI, NS_CT_PRIV_PR1_TLB,
	NS_CT_SPR_READ_ZERO, NS_CT_SPR_WRITE_DROP,
	NS_CT_FORGE_ACCESS_KDP, NS_CT_FORGE_ACCESS_EDP, NS_CT_FORGE_ACCESS_IRP_GRANULE,
	NS_CT_FORGE_COPY_IPL_RFI, NS_CT_FORGE_COPY_IPL_DEC, NS_CT_FORGE_COPY_SWI_MAILBOX,
	NS_CT_ROM_WRITE_DROP, NS_CT_PAST_RAM_READ0, NS_CT_PAST_RAM_STORE_DROP,
	NS_CT_IRQ_DELIVERED_ARENA_PC, NS_CT_IRQ_DELIVERED_OTHER_PC, NS_CT_IRQ_RISER_CHECKED,
	NS_CT_IRQ_HELD_RISER,
	NS_CT_K3_VISIT, NS_CT_K3_COPY, NS_CT_K4_VISIT, NS_CT_K4_HANDOFF,
	NS_CT_K7_VISIT, NS_CT_K7_COPY, NS_CT_K9_VISIT, NS_CT_K9_COPY,
	NS_CT_K10_VISIT, NS_CT_K10_RESET_WORDS, NS_CT_K10_LAUNCH_CB,
	NS_CT_COUNT
};

/* Row kinds: PLAIN prints hits; CMP adds equal/differ (+ relocated-pointer differs). */
enum { NS_CT_PLAIN, NS_CT_CMP };
struct NsCtRow { const char *name; int kind; };
static const NsCtRow ns_ct_rows[NS_CT_COUNT] = {
	{"illegal_nop.other", NS_CT_PLAIN}, {"illegal_nop.untaken_trap", NS_CT_PLAIN},
	{"illegal_nop.tlb_pre_xlate", NS_CT_PLAIN},
	{"priv.exec_all", NS_CT_PLAIN}, {"priv.pr1.msr", NS_CT_PLAIN}, {"priv.pr1.sr", NS_CT_PLAIN},
	{"priv.pr1.spr", NS_CT_PLAIN}, {"priv.pr1.rfi", NS_CT_PLAIN}, {"priv.pr1.tlb", NS_CT_PLAIN},
	{"spr.read_zero", NS_CT_PLAIN}, {"spr.write_drop", NS_CT_PLAIN},
	{"forge.access.kdp_vs_live", NS_CT_CMP}, {"forge.access.edp_vs_live", NS_CT_CMP},
	{"forge.access.irp_granule_natmem_vs_emu", NS_CT_CMP},
	{"forge.copy.ipl_rfi", NS_CT_CMP}, {"forge.copy.ipl_dec", NS_CT_CMP},
	{"forge.copy.swi_mailbox", NS_CT_CMP},
	{"rom_write_drop", NS_CT_PLAIN}, {"past_ram.read0", NS_CT_PLAIN},
	{"past_ram.store_drop", NS_CT_PLAIN},
	{"irq.delivered_at_arena_pc", NS_CT_PLAIN}, {"irq.delivered_other_pc", NS_CT_PLAIN},
	{"irq.riser_window_checked", NS_CT_PLAIN}, {"irq.held_riser_window", NS_CT_PLAIN},
	{"k3.republish.visit", NS_CT_PLAIN}, {"k3.raw_page_copy", NS_CT_CMP},
	{"k4.vsa_handoff.visit", NS_CT_PLAIN}, {"k4.vsa_handoff.copy", NS_CT_CMP},
	{"k7.swi_layout.visit", NS_CT_PLAIN}, {"k7.swi_layout.copy", NS_CT_CMP},
	{"k9.hwinfo.visit", NS_CT_PLAIN}, {"k9.hwinfo.copy", NS_CT_CMP},
	{"k10.resume.visit", NS_CT_PLAIN}, {"k10.reset_words", NS_CT_CMP},
	{"k10.launch_cb", NS_CT_CMP},
};

struct NsCtCounter { uint64_t hits, equal, differ, differ_reloc; uint32_t first_pc, last_pc; };
/* One classification tally: what the evidence-only guest-map resolver said for each EA. */
struct NsCtClass { uint64_t hits, classified, same_pa, diff_pa, unmapped; uint32_t first_ea, last_ea; };
struct NsCtAperture { const char *name; NsCtClass side[2]; };   /* [0]=data [1]=fetch */
enum { NS_CT_APERTURES = 8, NS_CT_ILL_KEYS = 8, NS_CT_CLASSIFY_CAP = 65536 };
struct NsCtState {
	int on, ready_done, exit_done, reloc_unchecked;
	unsigned access_diffs_logged, copy_diffs_logged;
	NsCtCounter c[NS_CT_COUNT];
	struct { uint32_t key; uint64_t n; } ill[NS_CT_ILL_KEYS];   /* primary<<10|xo */
	uint64_t ill_overflow;
	NsCtAperture ap[NS_CT_APERTURES];
	/* Controls for the classifier, per side: ordinary fills must come back mapped at the
	 * fill's PA ("agree" = same_pa); no-translation faults must come back unmapped. */
	NsCtClass ctl_fill[2], ctl_nofill[2];
};
/* A function-local static of a trivial type is constant (zero) initialised: no guard,
 * one definition across translation units (C++14 has no inline variables). */
inline NsCtState &ns_ct_state() { static NsCtState s; return s; }
static inline bool ns_ct_on() { return __builtin_expect(ns_ct_state().on != 0, 0); }
/* For a JIT that compiles system-register moves natively (#2942): true when the tripwire
 * was armed at startup, so those instructions must stay on the interpreter bridge where
 * the priv.* / spr.* hooks live.  Reading it once at JIT setup is fine: the flag never
 * changes after ns_contract_tripwire_init(). */
static inline bool ns_contract_tripwire_wants_sysreg_bridge() { return ns_ct_state().on != 0; }

static inline void ns_ct_note(NsCtCounter &k, uint32_t pc)
{
	/* Relaxed: the host fault handler counts from the Mach exception thread. */
	if (__atomic_fetch_add(&k.hits, 1, __ATOMIC_RELAXED) == 0)
		k.first_pc = pc;
	k.last_pc = pc;
}
static inline void ns_ct_hit(int id, uint32_t pc)
{
	if (ns_ct_on())
		ns_ct_note(ns_ct_state().c[id], pc);
}
/* A privileged instruction ran; count it, and separately if MSR[PR]=1 (user mode),
 * where a real 604/G3/G4 raises a privileged-instruction program exception. */
static inline void ns_ct_priv(int id, uint32_t pc, uint32_t msr)
{
	if (!ns_ct_on()) return;
	ns_ct_note(ns_ct_state().c[NS_CT_PRIV_EXEC_ALL], pc);
	if (msr & 0x4000u)
		ns_ct_note(ns_ct_state().c[id], pc);
}
static inline void ns_ct_spr(int write, uint32_t spr, uint32_t pc)
{
	if (!ns_ct_on()) return;
	/* Totals only: per-SPR numbers by boot phase are NS_STUB_TRACE's job. */
	(void)spr;
	ns_ct_note(ns_ct_state().c[write ? NS_CT_SPR_WRITE_DROP : NS_CT_SPR_READ_ZERO], pc);
}
static inline void ns_ct_illegal_nop(uint32_t opcode, uint32_t pc)
{
	if (!ns_ct_on()) return;
	NsCtState &s = ns_ct_state();
	const uint32_t primary = opcode >> 26, xo = (opcode >> 1) & 0x3ffu;
	if (primary == 3 || (primary == 31 && xo == 4)) {
		ns_ct_note(s.c[NS_CT_ILLEGAL_NOP_UNTAKEN_TRAP], pc);
		return;
	}
	if (primary == 31 && (xo == 306 || xo == 370 || xo == 566)) {   /* tlbie/tlbia/tlbsync */
		ns_ct_note(s.c[NS_CT_ILLEGAL_NOP_TLB], pc);
		return;
	}
	ns_ct_note(s.c[NS_CT_ILLEGAL_NOP_OTHER], pc);
	const uint32_t key = (primary << 10) | (primary == 31 || primary == 19 || primary == 4 ? xo : 0);
	for (unsigned i = 0; i < NS_CT_ILL_KEYS; ++i)
		if (s.ill[i].n == 0 || s.ill[i].key == key) { s.ill[i].key = key; s.ill[i].n++; return; }
	s.ill_overflow++;
}
/* One comparison between the view an access (or a mirror copy) used and the other view
 * at the same offset.  `served`/`other` are the first <=4 bytes, for the log only.
 * `reloc`: the caller recognised the pair as one code address named by its arena copy on
 * one side and its ROM original on the other (counted in differ AND differ_reloc). */
static inline void ns_ct_cmp(int id, uint32_t pc, uint32_t ea, bool equal,
                             uint32_t served, uint32_t other, bool reloc = false)
{
	NsCtState &s = ns_ct_state();
	ns_ct_note(s.c[id], pc);
	if (equal) { s.c[id].equal++; return; }
	s.c[id].differ++;
	if (reloc) s.c[id].differ_reloc++;
	/* Separate budgets: the mirror copies differ ~10^5 times per boot and must not use
	 * up the 16 lines that name the first per-ACCESS disagreements (the key question). */
	const bool access = id <= NS_CT_FORGE_ACCESS_IRP_GRANULE;
	unsigned &logged = access ? s.access_diffs_logged : s.copy_diffs_logged;
	const bool first_dec_difference = id == NS_CT_FORGE_COPY_IPL_DEC && s.c[id].differ == 1;
	const bool within_budget = logged < (access ? 16u : 8u);
	if (within_budget || first_dec_difference) {
		// RFI can fill the shared budget before DEC ever differs. Preserve the
		// first falsifying comparison even if the process never reaches an exit dump.
		const unsigned ordinal = logged + 1;
		if (within_budget) ++logged;
		fprintf(stderr, "[CONTRACT-DIFF] #%u name=%s pc=%08x ea=%08x off=%03x served=%08x "
		        "other=%08x\n", ordinal, ns_ct_rows[id].name, pc, ea, ea & 0xfffu, served, other);
		if (first_dec_difference) fflush(stderr);
	}
}
/* Aperture slot for registry index `idx` (the guest_xlate registry has <= 7 today). */
static inline NsCtAperture *ns_ct_aperture(int idx, const char *name)
{
	if (idx < 0 || idx >= NS_CT_APERTURES) return 0;
	NsCtAperture *a = &ns_ct_state().ap[idx];
	if (!a->name) a->name = name;
	return a;
}

static inline void ns_ct_report(const char *when)
{
	NsCtState &s = ns_ct_state();
	if (!s.on) return;
	for (int i = 0; i < NS_CT_COUNT; ++i) {
		const NsCtCounter &k = s.c[i];
		fprintf(stderr, "[CONTRACT] name=%s hits=%llu first_pc=%08x last_pc=%08x",
		        ns_ct_rows[i].name, (unsigned long long)k.hits, k.first_pc, k.last_pc);
		if (ns_ct_rows[i].kind == NS_CT_CMP)
		{
			fprintf(stderr, " equal=%llu differ=%llu", (unsigned long long)k.equal,
			        (unsigned long long)k.differ);
			if (s.reloc_unchecked && i <= NS_CT_FORGE_ACCESS_IRP_GRANULE)
				fprintf(stderr, " differ_reloc_ptr=unchecked");
			else
				fprintf(stderr, " differ_reloc_ptr=%llu", (unsigned long long)k.differ_reloc);
		}
		if (i >= NS_CT_FORGE_ACCESS_KDP && i <= NS_CT_FORGE_ACCESS_IRP_GRANULE && !k.hits)
			fprintf(stderr, " reached=no(no-interpreted-access;native-JIT-not-counted)");
		/* A zero here may mean a gate, precondition, or latch prevented the
		 * observation, not that an eligible copy ran without changes. */
		if (i >= NS_CT_K3_VISIT && i <= NS_CT_K10_LAUNCH_CB) {
			if (!k.hits) fprintf(stderr, " reached=no(nonmeasurement)");
			fprintf(stderr, " cumulative=1");
		}
		fprintf(stderr, " when=%s\n", when);
	}
	/* These are native JIT attempts, separate from the interpreter/slow-path
	 * forge.access rows. A zero without native attempts is not a measurement. */
	const NsWp3ArenaCensus &arena = ns_wp3_arena_census();
	fprintf(stderr, "[WP3-ARENA-CENSUS] attempts_read=%llu attempts_write=%llu "
	        "forge_read=%llu forge_write=%llu edp_read=%llu edp_write=%llu "
	        "scope=shadow-base-sites-only witness_read=%s witness_write=%s refused_sites=%llu snapshot=%s cumulative=1 when=%s\n",
	        (unsigned long long)arena.attempts[0], (unsigned long long)arena.attempts[1],
	        (unsigned long long)arena.forge_window[0], (unsigned long long)arena.forge_window[1],
	        (unsigned long long)arena.edp_page[0], (unsigned long long)arena.edp_page[1],
	        arena.refused_sites ? "PARTIAL" : arena.attempts[0] ? "LIVE" : "UNMEASURED",
	        arena.refused_sites ? "PARTIAL" : arena.attempts[1] ? "LIVE" : "UNMEASURED",
	        (unsigned long long)arena.refused_sites, strcmp(when, "READY") == 0 ? "cpu" : "unverified", when);
	fprintf(stderr, "[WP3-ARENA-CENSUS] attempts_read=%llu attempts_write=%llu "
	        "forge_read=%llu forge_write=%llu edp_read=%llu edp_write=%llu "
	        "scope=canonical-direct-only witness_read=%s witness_write=%s refused_sites=%llu snapshot=%s cumulative=1 when=%s\n",
	        (unsigned long long)arena.canonical_attempts[0], (unsigned long long)arena.canonical_attempts[1],
	        (unsigned long long)arena.canonical_forge[0], (unsigned long long)arena.canonical_forge[1],
	        (unsigned long long)arena.canonical_edp[0], (unsigned long long)arena.canonical_edp[1],
	        arena.refused_sites ? "PARTIAL" : arena.canonical_attempts[0] ? "LIVE" : "UNMEASURED",
	        arena.refused_sites ? "PARTIAL" : arena.canonical_attempts[1] ? "LIVE" : "UNMEASURED",
	        (unsigned long long)arena.refused_sites, strcmp(when, "READY") == 0 ? "cpu" : "unverified", when);
	for (unsigned i = 0; i < NS_CT_ILL_KEYS && s.ill[i].n; ++i)
		fprintf(stderr, "[CONTRACT] name=illegal_nop.other.op%u_xo%u hits=%llu when=%s\n",
		        s.ill[i].key >> 10, s.ill[i].key & 0x3ffu, (unsigned long long)s.ill[i].n, when);
	if (s.ill_overflow)
		fprintf(stderr, "[CONTRACT] name=illegal_nop.other.more_keys hits=%llu when=%s\n",
		        (unsigned long long)s.ill_overflow, when);
	/* A side's aperture verdicts are trusted only if BOTH controls on that side are clean:
	 * every fill agreed (no diff, no unmapped) and every no-translation fault came back
	 * unmapped.  No fills sampled = UNCONTROLLED; no faults sampled = mapped path only. */
	const char *verdict[2];
	for (int d = 0; d < 2; ++d) {
		const NsCtClass &f = s.ctl_fill[d], &n = s.ctl_nofill[d];
		const bool fill_ok = f.same_pa > 0 && f.diff_pa == 0 && f.unmapped == 0;
		const bool nofill_ok = n.same_pa == 0 && n.diff_pa == 0;
		verdict[d] = !f.classified ? "UNCONTROLLED" : !(fill_ok && nofill_ok) ? "UNCLASSIFIED"
		           : !n.classified ? "CLASSIFIED-MAPPED-PATH-ONLY" : "CLASSIFIED";
	}
	static const char *const side_name[2] = {"data", "fetch"};
	for (int i = -2; i < NS_CT_APERTURES; ++i)
		for (int d = 0; d < 2; ++d) {
			const NsCtClass &a = i == -2 ? s.ctl_fill[d] : i == -1 ? s.ctl_nofill[d]
			                   : s.ap[i].side[d];
			if (i >= 0 && (!s.ap[i].name || !a.hits)) continue;
			fprintf(stderr, "[CONTRACT] name=aperture.%s.%s hits=%llu first_pc=na last_pc=na "
			        "first_ea=%08x last_ea=%08x classified=%llu same_pa=%llu diff_pa=%llu "
			        "unmapped=%llu verdict=%s when=%s\n",
			        i == -2 ? "control.fill" : i == -1 ? "control.no_translation_fault"
			                : s.ap[i].name, side_name[d], (unsigned long long)a.hits,
			        a.first_ea, a.last_ea, (unsigned long long)a.classified,
			        (unsigned long long)a.same_pa, (unsigned long long)a.diff_pa,
			        (unsigned long long)a.unmapped, i < 0 ? "control" : verdict[d], when);
		}
	fflush(stderr);
}
static inline void ns_ct_report_ready() { NsCtState &s = ns_ct_state();
	if (s.on && !s.ready_done) { s.ready_done = 1; ns_ct_report("READY"); } }
static inline void ns_ct_report_exit() { NsCtState &s = ns_ct_state();
	if (s.on && !s.exit_done) { s.exit_done = 1; ns_ct_report("exit"); } }
static inline void ns_ct_report_exit_atexit() { ns_ct_report_exit(); }

/* Call once from main() before the CPU runs.  Exactly "1" arms; anything else is off. */
static inline void ns_contract_tripwire_init()
{
	const char *e = getenv("NS_CONTRACT_TRIPWIRE");
	if (!e || strcmp(e, "1") != 0) return;
	ns_ct_state().on = 1;   /* main() registers ns_ct_report_exit_atexit as an exit dump */
	fprintf(stderr, "[CONTRACT] ARMED NS_CONTRACT_TRIPWIRE=1 report=READY,exit count-only "
	        "(no guest state written); native-JIT accesses that never reach a C slow path "
	        "are not counted (forge.access.*, aperture.*)\n");
}

#endif /* NS_CONTRACT_TRIPWIRE_H */
