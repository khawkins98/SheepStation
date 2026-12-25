/*
 *  ns_jit_exit_census.h -- #15 CPU census: default-off interpreter-exit cause
 *  tags (`why_before`), FP slow-path classification, and whole-block fallback
 *  accounting for the AArch64 JIT.
 *
 *  Credits: inspired by Ptolemy (`dadanobel/ptolemy`, GPL-2.0 reference)
 *  `why_before` (`epicycle/jit.c`, `tests/why-jit.c`) and `PT_STATS`
 *  exit-census methodology: record WHY each exit/slow-call happened (compile
 *  delegation, XLATE slow exit, cold FPSCR[NI]/VSCR[NJ] bailout, MSR
 *  unavailable gate, VM deopt, tiny/denormal single result, non-binary32 FMA)
 *  alongside pre-execution architectural context (FPSCR.RN/NI, VSCR.NJ, MSR,
 *  FP operand classes, Rc) before deciding whether to lower remaining forms.
 *
 *  Pure POD state: zero allocation on the hot path and zero emulator
 *  dependency, so cause classification, bucket aggregation, candidate-form
 *  tallies, and formatting are unit-testable off-target.
 *
 *  WHAT THIS DOES NOT ESTABLISH: counts only exits/slow-calls when
 *  `NS_JIT_EXIT_CENSUS=1` is armed at startup. When unset, the JIT emits zero
 *  additional instructions.
 */

#ifndef NEWSHEEP_NS_JIT_EXIT_CENSUS_H
#define NEWSHEEP_NS_JIT_EXIT_CENSUS_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum JitExitWhyCause : uint8_t {
	JIT_EXIT_WHY_UNHANDLED = 0,      /* compile_one() returned false (unimplemented/delegated op) */
	JIT_EXIT_WHY_XLATE_SLOW = 1,     /* XLATE data-miss slow exit (MMIO/TLB/prot/DR0/LE1/top-page) */
	JIT_EXIT_WHY_FP_NI_COLD = 2,     /* hoisted FPSCR[NI]==1 block-entry bailout */
	JIT_EXIT_WHY_VFP_NJ1_COLD = 3,   /* specialized VSCR[NJ]==1 block-entry bailout */
	JIT_EXIT_WHY_UNAVAIL_GATE = 4,   /* hoisted MSR[FP/VEC]==0 unavailable gate */
	JIT_EXIT_WHY_VM_DEOPT = 5,       /* vm_data_deopt forced interpreter exit */
	JIT_EXIT_WHY_ARENA_ODD_CTR = 6,  /* arena bcctr odd-CTR bailout */
	JIT_EXIT_WHY_CANONICAL_TERM = 7, /* canonical compiler fallback */
	JIT_EXIT_WHY_UNKNOWN = 8,        /* untagged or PC-mismatched arrival */
	JIT_EXIT_WHY_COUNT = 9
};

enum JitFpInputClass : uint8_t {
	JIT_FP_IN_NORM = 0,
	JIT_FP_IN_ZERO = 1,
	JIT_FP_IN_DENORM = 2,
	JIT_FP_IN_INF = 3,
	JIT_FP_IN_NAN = 4
};

enum JitFpSlowWhyReason : uint8_t {
	JIT_FPSLOW_TINY_DENORM_SINGLE = 0,
	JIT_FPSLOW_TINY_DENORM_DOUBLE = 1,
	JIT_FPSLOW_NON_BINARY32_FMA = 2,
	JIT_FPSLOW_NAN = 3,
	JIT_FPSLOW_INF = 4,
	JIT_FPSLOW_ZERO = 5,
	JIT_FPSLOW_OTHER = 6,
	JIT_FPSLOW_REASON_COUNT = 7
};

enum JitBlockFallbackReason : uint8_t {
	JIT_BLK_FB_DR_ARENA = 0,
	JIT_BLK_FB_VM_SHADOW = 1,
	JIT_BLK_FB_INTERP_ONLY = 2,
	JIT_BLK_FB_OTHER = 3,
	JIT_BLK_FB_COUNT = 4
};

enum {
	NS_JIT_EXIT_BUCKET_CAP = 512,
	NS_JIT_FPSLOW_BUCKET_CAP = 128
};

struct NsJitExitWhyBucket {
	uint64_t hits;
	uint32_t why_sig;
	uint32_t first_pc;
	uint32_t first_opcode;
	uint8_t cause;
	char mnemo[16];
};

struct NsJitFpSlowBucket {
	uint64_t hits;
	uint8_t kind;
	uint8_t reason;
};

struct NsJitExitCensusState {
	uint64_t total_interp_exits;
	uint64_t by_cause[JIT_EXIT_WHY_COUNT];

	/* Specific #15 / #78 census-gated candidate form counters */
	uint64_t cand_fres;
	uint64_t cand_frsqrte;
	uint64_t cand_fp_rc1;
	uint64_t cand_vrfip;
	uint64_t cand_vrfim;
	uint64_t cand_vcmpbfp;
	uint64_t cand_vcmpbfp_rc;
	uint64_t cand_tiny_denorm_single;

	/* In-block FP slow-path calls (ns_jit_fp_slow_exec) */
	uint64_t total_fp_slow;
	uint64_t fp_slow_by_reason[JIT_FPSLOW_REASON_COUNT];

	/* Whole-block JIT fallbacks (skip_jit / rgn_jit_to_interp) */
	uint64_t total_block_fallbacks;
	uint64_t block_fallbacks[JIT_BLK_FB_COUNT];

	/* Bounded why_before buckets */
	uint32_t bucket_count;
	uint64_t bucket_overflow_hits;
	NsJitExitWhyBucket buckets[NS_JIT_EXIT_BUCKET_CAP];

	uint32_t fp_slow_bucket_count;
	uint64_t fp_slow_overflow_hits;
	NsJitFpSlowBucket fp_slow_buckets[NS_JIT_FPSLOW_BUCKET_CAP];
};

static inline const char *ns_jit_exit_why_cause_name(uint8_t cause)
{
	switch (cause) {
	case JIT_EXIT_WHY_UNHANDLED:      return "compile-unhandled";
	case JIT_EXIT_WHY_XLATE_SLOW:     return "xlate-slow";
	case JIT_EXIT_WHY_FP_NI_COLD:     return "fp-ni-cold";
	case JIT_EXIT_WHY_VFP_NJ1_COLD:   return "vfp-nj1-cold";
	case JIT_EXIT_WHY_UNAVAIL_GATE:   return "unavail-gate";
	case JIT_EXIT_WHY_VM_DEOPT:       return "vm-deopt";
	case JIT_EXIT_WHY_ARENA_ODD_CTR:  return "arena-odd-ctr";
	case JIT_EXIT_WHY_CANONICAL_TERM: return "canonical-term";
	default:                          return "unknown";
	}
}

static inline const char *ns_jit_fp_in_class_name(uint8_t cls)
{
	switch (cls) {
	case JIT_FP_IN_ZERO:   return "zero";
	case JIT_FP_IN_DENORM: return "denorm";
	case JIT_FP_IN_INF:    return "inf";
	case JIT_FP_IN_NAN:    return "nan";
	default:               return "norm";
	}
}

static inline const char *ns_jit_fp_slow_reason_name(uint8_t reason)
{
	switch (reason) {
	case JIT_FPSLOW_TINY_DENORM_SINGLE: return "tiny-denorm-single";
	case JIT_FPSLOW_TINY_DENORM_DOUBLE: return "tiny-denorm-double";
	case JIT_FPSLOW_NON_BINARY32_FMA:   return "non-binary32-fma";
	case JIT_FPSLOW_NAN:                return "nan";
	case JIT_FPSLOW_INF:                return "inf";
	case JIT_FPSLOW_ZERO:               return "zero";
	default:                            return "other";
	}
}

static inline const char *ns_jit_fp_slow_kind_name(uint8_t kind)
{
	switch (kind) {
	case 0:  return "frsp";
	case 1:  return "fadds";
	case 2:  return "fsubs";
	case 3:  return "fmuls";
	case 4:  return "fdivs";
	case 5:  return "fmadds";
	case 6:  return "fmsubs";
	case 7:  return "fnmadds";
	case 8:  return "fnmsubs";
	case 9:  return "fadd";
	case 10: return "fsub";
	case 11: return "fmul";
	case 12: return "fdiv";
	case 13: return "fmadd";
	case 14: return "fmsub";
	case 15: return "fnmadd";
	case 16: return "fnmsub";
	default: return "fp-slow";
	}
}

/* Pack pre-execution architectural conditions (`why_before`) into 14 bits:
 *   [1:0]  FPSCR.RN
 *   [2]    FPSCR.NI
 *   [3]    VSCR.NJ
 *   [4]    MSR.FP
 *   [5]    MSR.VEC
 *   [6]    MSR.DR
 *   [7]    MSR.IR
 *   [8]    MSR.PR
 *   [11:9] JitFpInputClass (worst special FP input class)
 *   [12]   Rc=1
 *   [13]   PC in DR arena (0x68000000..0x68100000)
 */
static inline uint32_t ns_jit_exit_pack_why(
	uint32_t fpscr, uint32_t vscr, uint32_t msr,
	uint8_t fp_in_class, bool is_rc, bool in_arena)
{
	uint32_t sig = (fpscr & 3u);
	if (fpscr & 0x4u) sig |= (1u << 2);
	if (vscr & 0x00010000u) sig |= (1u << 3);
	if (msr & (1u << 13)) sig |= (1u << 4);  /* MSR[FP] */
	if (msr & (1u << 25)) sig |= (1u << 5);  /* MSR[VEC] */
	if (msr & (1u << 4))  sig |= (1u << 6);  /* MSR[DR] */
	if (msr & (1u << 5))  sig |= (1u << 7);  /* MSR[IR] */
	if (msr & (1u << 14)) sig |= (1u << 8);  /* MSR[PR] */
	sig |= ((uint32_t)(fp_in_class & 7u) << 9);
	if (is_rc) sig |= (1u << 12);
	if (in_arena) sig |= (1u << 13);
	return sig;
}

static inline void ns_jit_exit_census_reset(NsJitExitCensusState *st)
{
	if (!st) return;
	memset(st, 0, sizeof(*st));
}

static inline void ns_jit_exit_census_record_exit(
	NsJitExitCensusState *st,
	uint8_t cause,
	const char *mnemo,
	uint32_t opcode,
	uint32_t pc_val,
	uint32_t why_sig)
{
	if (!st) return;
	if (cause >= JIT_EXIT_WHY_COUNT) cause = JIT_EXIT_WHY_UNKNOWN;
	const char *label = (mnemo && *mnemo) ? mnemo : "unknown";

	st->total_interp_exits++;
	st->by_cause[cause]++;

	/* Track #15 / #78 census-gated candidate forms explicitly. */
	const uint32_t primary = opcode >> 26;
	if (primary == 59u) {
		const uint32_t xo5 = (opcode >> 1) & 0x1fu;
		if (xo5 == 24u) st->cand_fres++;
		if (opcode & 1u) st->cand_fp_rc1++;
	} else if (primary == 63u) {
		const uint32_t xo5 = (opcode >> 1) & 0x1fu;
		if (xo5 == 26u) st->cand_frsqrte++;
		if (opcode & 1u) st->cand_fp_rc1++;
	} else if (primary == 4u) {
		const uint32_t vx_xo = opcode & 0x7ffu;
		if (vx_xo == 650u) st->cand_vrfip++;
		else if (vx_xo == 714u) st->cand_vrfim++;
		else if (vx_xo == 966u) st->cand_vcmpbfp++;
		else if (vx_xo == 1990u) {
			st->cand_vcmpbfp++;
			st->cand_vcmpbfp_rc++;
		}
	}

	for (uint32_t i = 0; i < st->bucket_count; i++) {
		NsJitExitWhyBucket &b = st->buckets[i];
		if (b.cause == cause && b.why_sig == why_sig &&
		    strncmp(b.mnemo, label, sizeof(b.mnemo)) == 0) {
			b.hits++;
			return;
		}
	}
	if (st->bucket_count < NS_JIT_EXIT_BUCKET_CAP) {
		NsJitExitWhyBucket &b = st->buckets[st->bucket_count++];
		b.hits = 1;
		b.why_sig = why_sig;
		b.first_pc = pc_val;
		b.first_opcode = opcode;
		b.cause = cause;
		snprintf(b.mnemo, sizeof(b.mnemo), "%s", label);
	} else {
		st->bucket_overflow_hits++;
	}
}

static inline void ns_jit_exit_census_record_fp_slow(
	NsJitExitCensusState *st,
	uint8_t kind,
	uint8_t reason)
{
	if (!st) return;
	if (reason >= JIT_FPSLOW_REASON_COUNT) reason = JIT_FPSLOW_OTHER;
	st->total_fp_slow++;
	st->fp_slow_by_reason[reason]++;
	if (reason == JIT_FPSLOW_TINY_DENORM_SINGLE)
		st->cand_tiny_denorm_single++;

	for (uint32_t i = 0; i < st->fp_slow_bucket_count; i++) {
		NsJitFpSlowBucket &b = st->fp_slow_buckets[i];
		if (b.kind == kind && b.reason == reason) {
			b.hits++;
			return;
		}
	}
	if (st->fp_slow_bucket_count < NS_JIT_FPSLOW_BUCKET_CAP) {
		NsJitFpSlowBucket &b = st->fp_slow_buckets[st->fp_slow_bucket_count++];
		b.hits = 1;
		b.kind = kind;
		b.reason = reason;
	} else {
		st->fp_slow_overflow_hits++;
	}
}

static inline void ns_jit_exit_census_record_block_fallback(
	NsJitExitCensusState *st,
	uint8_t reason)
{
	if (!st) return;
	if (reason >= JIT_BLK_FB_COUNT) reason = JIT_BLK_FB_OTHER;
	st->total_block_fallbacks++;
	st->block_fallbacks[reason]++;
}

static inline void ns_jit_exit_census_format(
	FILE *out,
	const NsJitExitCensusState *st,
	uint32_t top_n)
{
	if (!out || !st) return;
	fprintf(out,
	        "[JIT-EXIT-CENSUS] summary interp_exits=%llu fp_slow_calls=%llu "
	        "block_fallbacks=%llu buckets=%u/%u overflow=%llu\n",
	        (unsigned long long)st->total_interp_exits,
	        (unsigned long long)st->total_fp_slow,
	        (unsigned long long)st->total_block_fallbacks,
	        st->bucket_count, (unsigned)NS_JIT_EXIT_BUCKET_CAP,
	        (unsigned long long)st->bucket_overflow_hits);
	fprintf(out,
	        "[JIT-EXIT-CENSUS] causes unhandled=%llu xlate_slow=%llu fp_ni_cold=%llu "
	        "vfp_nj1_cold=%llu unavail_gate=%llu vm_deopt=%llu arena_odd_ctr=%llu "
	        "canonical_term=%llu unknown=%llu\n",
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_UNHANDLED],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_XLATE_SLOW],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_FP_NI_COLD],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_VFP_NJ1_COLD],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_UNAVAIL_GATE],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_VM_DEOPT],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_ARENA_ODD_CTR],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_CANONICAL_TERM],
	        (unsigned long long)st->by_cause[JIT_EXIT_WHY_UNKNOWN]);
	fprintf(out,
	        "[JIT-EXIT-CENSUS] block_fallbacks dr_arena=%llu vm_shadow=%llu interp_only=%llu other=%llu\n",
	        (unsigned long long)st->block_fallbacks[JIT_BLK_FB_DR_ARENA],
	        (unsigned long long)st->block_fallbacks[JIT_BLK_FB_VM_SHADOW],
	        (unsigned long long)st->block_fallbacks[JIT_BLK_FB_INTERP_ONLY],
	        (unsigned long long)st->block_fallbacks[JIT_BLK_FB_OTHER]);
	fprintf(out,
	        "[JIT-EXIT-CENSUS] candidates fres=%llu frsqrte=%llu fp_rc1=%llu "
	        "vrfip=%llu vrfim=%llu vcmpbfp=%llu(rc=%llu) tiny_denorm_single=%llu\n",
	        (unsigned long long)st->cand_fres,
	        (unsigned long long)st->cand_frsqrte,
	        (unsigned long long)st->cand_fp_rc1,
	        (unsigned long long)st->cand_vrfip,
	        (unsigned long long)st->cand_vrfim,
	        (unsigned long long)st->cand_vcmpbfp,
	        (unsigned long long)st->cand_vcmpbfp_rc,
	        (unsigned long long)st->cand_tiny_denorm_single);

	uint32_t order[NS_JIT_EXIT_BUCKET_CAP];
	for (uint32_t i = 0; i < st->bucket_count; i++) order[i] = i;
	const uint32_t lim = top_n < st->bucket_count ? top_n : st->bucket_count;
	for (uint32_t a = 0; a < lim; a++) {
		uint32_t best = a;
		for (uint32_t b = a + 1; b < st->bucket_count; b++) {
			if (st->buckets[order[b]].hits > st->buckets[order[best]].hits)
				best = b;
		}
		const uint32_t tmp = order[a];
		order[a] = order[best];
		order[best] = tmp;

		const NsJitExitWhyBucket &e = st->buckets[order[a]];
		const uint32_t sig = e.why_sig;
		const double pct = st->total_interp_exits
			? 100.0 * (double)e.hits / (double)st->total_interp_exits : 0.0;
		fprintf(out,
		        "[JIT-EXIT-CENSUS] top#%u hits=%llu (%.2f%%) cause=%s form=%s "
		        "rc=%u rn=%u ni=%u nj=%u msr_fp=%u msr_vec=%u msr_dr=%u msr_pr=%u "
		        "fp_in=%s arena=%u first_pc=%08x op=%08x\n",
		        a + 1u, (unsigned long long)e.hits, pct,
		        ns_jit_exit_why_cause_name(e.cause), e.mnemo,
		        (sig >> 12) & 1u, sig & 3u, (sig >> 2) & 1u, (sig >> 3) & 1u,
		        (sig >> 4) & 1u, (sig >> 5) & 1u, (sig >> 6) & 1u, (sig >> 8) & 1u,
		        ns_jit_fp_in_class_name((uint8_t)((sig >> 9) & 7u)),
		        (sig >> 13) & 1u, e.first_pc, e.first_opcode);
	}

	if (st->total_fp_slow > 0) {
		fprintf(out,
		        "[JIT-EXIT-CENSUS] fp_slow reasons tiny_denorm_single=%llu "
		        "tiny_denorm_double=%llu non_b32_fma=%llu nan=%llu inf=%llu "
		        "zero=%llu other=%llu overflow=%llu\n",
		        (unsigned long long)st->fp_slow_by_reason[JIT_FPSLOW_TINY_DENORM_SINGLE],
		        (unsigned long long)st->fp_slow_by_reason[JIT_FPSLOW_TINY_DENORM_DOUBLE],
		        (unsigned long long)st->fp_slow_by_reason[JIT_FPSLOW_NON_BINARY32_FMA],
		        (unsigned long long)st->fp_slow_by_reason[JIT_FPSLOW_NAN],
		        (unsigned long long)st->fp_slow_by_reason[JIT_FPSLOW_INF],
		        (unsigned long long)st->fp_slow_by_reason[JIT_FPSLOW_ZERO],
		        (unsigned long long)st->fp_slow_by_reason[JIT_FPSLOW_OTHER],
		        (unsigned long long)st->fp_slow_overflow_hits);
		uint32_t fp_order[NS_JIT_FPSLOW_BUCKET_CAP];
		for (uint32_t i = 0; i < st->fp_slow_bucket_count; i++) fp_order[i] = i;
		const uint32_t fp_lim = top_n < st->fp_slow_bucket_count ? top_n : st->fp_slow_bucket_count;
		for (uint32_t a = 0; a < fp_lim; a++) {
			uint32_t best = a;
			for (uint32_t b = a + 1; b < st->fp_slow_bucket_count; b++) {
				if (st->fp_slow_buckets[fp_order[b]].hits > st->fp_slow_buckets[fp_order[best]].hits)
					best = b;
			}
			const uint32_t tmp = fp_order[a];
			fp_order[a] = fp_order[best];
			fp_order[best] = tmp;
			const NsJitFpSlowBucket &b = st->fp_slow_buckets[fp_order[a]];
			const double pct = 100.0 * (double)b.hits / (double)st->total_fp_slow;
			fprintf(out,
			        "[JIT-EXIT-CENSUS] fp_slow#%u hits=%llu (%.2f%%) kind=%s reason=%s\n",
			        a + 1u, (unsigned long long)b.hits, pct,
			        ns_jit_fp_slow_kind_name(b.kind),
			        ns_jit_fp_slow_reason_name(b.reason));
		}
	}
	fflush(out);
}

/* Round 3 Track 3.4: breakdown of XLATE slow exits (`s_xl_jit_slow` inside
 * `ns_xlate_jit_miss`) plus `ea_wrap`. Kept separate from `NsJitExitCensusState`
 * so existing `ppc-jit.o` ABI/BSS layout stays untouched when only census
 * headers or `ppc-execute.cpp` change. Zero overhead when NS_JIT_EXIT_CENSUS=0. */
struct NsJitXlateSlowCauses {
	uint64_t straddle_ram_scalar;
	uint64_t straddle_ram_wide;
	uint64_t straddle_redirect;
	uint64_t straddle_fault;
	uint64_t fault_dsi;
	uint64_t unserved;
	uint64_t ea_wrap;
};

static inline void ns_jit_exit_census_xlate_slow_reset(NsJitXlateSlowCauses *xc)
{
	if (!xc) return;
	memset(xc, 0, sizeof(*xc));
}

static inline void ns_jit_exit_census_xlate_slow_format(
	FILE *out,
	const NsJitXlateSlowCauses *xc)
{
	if (!out || !xc) return;
	fprintf(out,
	        "[JIT-EXIT-CENSUS] xlate_slow_causes straddle_ram_scalar=%llu "
	        "straddle_ram_wide=%llu straddle_redirect=%llu straddle_fault=%llu "
	        "fault_dsi=%llu unserved=%llu ea_wrap=%llu\n",
	        (unsigned long long)xc->straddle_ram_scalar,
	        (unsigned long long)xc->straddle_ram_wide,
	        (unsigned long long)xc->straddle_redirect,
	        (unsigned long long)xc->straddle_fault,
	        (unsigned long long)xc->fault_dsi,
	        (unsigned long long)xc->unserved,
	        (unsigned long long)xc->ea_wrap);
	fflush(out);
}

#endif /* NEWSHEEP_NS_JIT_EXIT_CENSUS_H */
