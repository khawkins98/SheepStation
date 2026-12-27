#include "ppc-jit-internal.h"

#ifdef __aarch64__
/* ARM64 FP register helpers */
/* Raw struct accessors (no RA): LDR/STR Dt, [RSTATE, #fpr_off] (scaled by 8). */
void emit_load_fpr_raw(JitCompilerState &jit, int fd, int fpr_num) {
	uint32_t off = PPCR_FPR(fpr_num);
	emit32(jit, 0xFD400000 | ((off / 8) << 10) | (RSTATE << 5) | fd);
}
void emit_store_fpr_raw(JitCompilerState &jit, int fs, int fpr_num) {
	uint32_t off = PPCR_FPR(fpr_num);
	emit32(jit, 0xFD000000 | ((off / 8) << 10) | (RSTATE << 5) | fs);
}
/* FMOV Dd, Dn — scalar double register-register move. */
void emit_fmov_d(JitCompilerState &jit, int dd, int dn) { emit32(jit, 0x1E604000 | (dn << 5) | dd); }

/* ---- Unified FP/AltiVec register allocator (V16-V31, 16 slots) ----
 * Shares ARM64 caller-saved V16-V31 dynamically between PPC FPRs and PPC VRs
 * via a single LRU pool. Pure AltiVec blocks get all 16 regs for VRs, pure
 * scalar FP blocks get all 16 regs for FPRs, and mixed blocks share cleanly
 * with zero prologue cost (V0-V7 stay scratch; every mid-block C-call/stub
 * wrapper already preserves full 128-bit Q16-Q31).
 *
 * Coherence invariants:
 *  - Every block entry/exit/chain/interp-call/C-observer site calls ra_fp_reset()
 *    or ra_fp_flush_all(), which operate over all 16 unified slots.
 *  - ns_xl_flush_and_clean() flushes and marks dirty FPR/VR slots clean before
 *    every XLATE memory access.
 *  - Direct PPCR_VR memory helpers (emit_stvx_words, emit_stve_element) flush
 *    the referenced VR first; emit_lvx_words and emit_lve_element
 *    flush+invalidate the target VR before writing RSTATE.
 *  - Mid-block C-call wrappers that preserve FP/VR RA without resetting (MMIO
 *    slim thunk, emit_passive_native_call, pointer_chase_hit, and all full-bank
 *    thunks) preserve Q16-Q31.
 * Rollback switches:
 *  - NS_JIT_FP_VR_24REG=0 shrinks the unified pool from 24 regs (V8..V31) back to
 *    16 caller-saved regs (V16..V31) and omits prologue/epilogue D8..D15 saves.
 *  - NS_JIT_FP_VR_UNIFIED=0 reverts to split 8-reg pools (FPR V16..V23, VR V24..V31).
 *  - NS_JIT_VR_RA=0 is an exact rollback of VR caching to raw RSTATE LDR/STR Q. */
#define RA_VR_FIRST_REG  24


int           ra_fp_ppc_to_host[32];              /* PPC FPR -> ARM64 V8..V31, -1 = not cached */
int           ra_vr_ppc_to_host[32];              /* PPC VR  -> ARM64 V8..V31, -1 = not cached */
ra_vec_kind_t ra_vec_kind[RA_VEC_NUM_REGS];
int           ra_vec_host_to_ppc[RA_VEC_NUM_REGS];
bool          ra_vec_dirty[RA_VEC_NUM_REGS];
int           ra_vec_lru[RA_VEC_NUM_REGS];
int           ra_vec_clock;
/* Bitmask of V8..V31 VR slots known to hold denormal-free binary32 values
 * whenever VSCR[NJ]==1 (populated by NJ-flushed FP producers & vcfsx/vcfux,
 * cleared on every non-FP write, load miss, eviction, or block reset). */
uint32_t      ra_vr_nj_clean_mask;
bool          s_vscr_hoisted = false;
/* #36: Track whether ARM64 FPSR.QC (bit 27) has been cleared for the current
 * block so saturating NEON integer ops accumulate sticky saturation in hardware
 * and fold FPSR.QC -> PPCR_VSCR[SAT] (bit 0) once at block exit / slow exit. */
bool          s_vscr_sat_qc_armed = false;

int s_jit_altivec_fp_fast = -1;

/* #36 Wave 2 GO #4 (inspired by #286 retrospective, Ptolemy vmx-chain-jit.c,
 * and xenia-canary 3906ff11ef/84b05bd20a): specialize VFP self-loops and
 * multi-VFP blocks (>=2 VFP ops) for VSCR[NJ]==0 via a single pre-header/entry
 * TBNZ W15, #16, emitting lean FMLA/FADD/FSUB and sink-only deferred NaN checks
 * with clean native replay.  NS_JIT_ALTIVEC_FP_SPEC=0 rolls back exactly. */
int s_jit_altivec_fp_spec = -1;

/* Forward declarations for GO #4 deferred-NaN segment flush. */
bool     s_vfp_nj0_spec = false;
uint32_t s_vfp_spec_unfixed_mask = 0;
uint32_t s_vfp_spec_live_in_mask = 0;
uint32_t s_vfp_spec_snap_pool_mask = 0;

int s_jit_altivec_sat_qc = -1;

/* Wave 2 Lead 8B (#36 census #394, inspired by Ptolemy PT_STATS exit-census
 * methodology / dadanobel, GPL-2.0 reference): native NEON lowering for
 * 128-bit AltiVec whole-vector shifts (vsl/vsr/vslo/vsro). Default ON;
 * NS_JIT_ALTIVEC_SHIFT_128=0 rolls back to the interpreter bridge. */
int s_jit_altivec_shift_128 = -1;

/* Arm hardware FPSR.QC tracking once per block (uses X16 only, preserves NZCV). */

/* Fold sticky hardware FPSR.QC (bit 27) into guest PPCR_VSCR[SAT] (bit 0).
 * Uses X16/W17 only (never clobbers RTMP0..3, shadow regs, or ARM64 NZCV).
 * Emits exactly 5 instructions (20 bytes), 2 executed when unsaturated. */


int s_jit_fp_vr_unified = -1;
int s_jit_fp_vr_24reg = -1;



static inline void ra_vr_pool_range(int &lo, int &hi) {
	if (!jit_fp_vr_unified_enabled()) {
		lo = RA_VR_FIRST_REG - RA_VEC_FIRST_REG;
		hi = RA_VEC_NUM_REGS;
	} else {
		lo = jit_fp_vr_24reg_enabled() ? 0 : (RA_FP_FIRST_REG - RA_VEC_FIRST_REG);
		hi = RA_VEC_NUM_REGS;
	}
}

int s_jit_vr_ra = -1;

static void ra_vr_flush_and_invalidate(JitCompilerState &jit, int vr_num);


static inline void ra_vec_mark_dirty_host(int host) {
	if (host >= RA_VEC_FIRST_REG && host < RA_VEC_FIRST_REG + RA_VEC_NUM_REGS) {
		int slot = host - RA_VEC_FIRST_REG;
		ra_vec_dirty[slot] = true;
		ra_vec_lru[slot] = ++ra_vec_clock;
		ra_vr_nj_clean_mask &= ~(1u << slot);
	}
}

/* ---- PPC instruction field extraction ---- */

/* ---- Emit helpers ---- */

/* ---- Register allocator (P1) ----
 * Maps PPC GPRs to ARM64 callee-saved registers x21–x28 (8 slots).
 * Eliminates redundant LDR/STR when the same GPR is used across
 * consecutive instructions within a block.  LRU eviction on pressure.
 *
 * Design informed by Dolphin JitArm64_RegCache.cpp (same host register
 * set, same callee-saved approach) and RPCS3's GHC calling convention.
 * Key difference: Dolphin uses a per-block analysis pass to pre-allocate;
 * we allocate on-demand with LRU eviction (simpler, no analysis pass).
 *
 * INVARIANT: RA_NUM_REGS (8) >= max simultaneously-live RA operands in a
 * single emitted instruction (<=3, e.g. ADD hD,hA,hB).  lmw touches 12
 * GPRs but only one RA reg is live per emitted op — safe via eviction.
 */

int  ra_ppc_to_host[32];   /* PPC GPR → ARM64 reg, -1 = not cached */
int  ra_host_to_ppc[RA_NUM_REGS]; /* ARM64 slot → PPC GPR, -1 = free */
bool ra_dirty[RA_NUM_REGS];       /* true = cached value modified, needs writeback */
int  ra_lru[RA_NUM_REGS];         /* access counter for LRU eviction */
int  ra_clock = 0;                /* monotonic access counter */

/* #2107: compile-time-only custody for exact native integer data loads.
 * A PPC word can emit many native reads (lmw and routing prefixes); the fatal
 * handler must match the actual LDR site, not infer it from the enclosing word. */
jit_fatal_pending_load jit_fatal_pending[JIT_FATAL_LOAD_MAX];
unsigned jit_fatal_pending_count = 0;
bool jit_fatal_pending_overflow = false;
bool jit_fatal_source_active = false;
uint32_t jit_fatal_source_pc = 0, jit_fatal_source_op = 0;


/* The FP load/store instructions convert formats without doing arithmetic.
 * PEM D.6/D.7 require preserving a NaN's signaling bit and payload. FCVT
 * handles finite values as before. The integer path handles exponent-all-ones
 * encodings so even a signaling input cannot raise a host FP exception. */
void emit_fp_load_single_convert(JitCompilerState &jit, int fd)
{
	/* RTMP1 holds the guest word after byte swap. */
	emit32(jit, 0x53177800 | (RTMP1 << 5) | RTMP2); /* UBFX W2,W1,#23,#8 */
	emit32(jit, 0x5103fc00 | (RTMP2 << 5) | RTMP2); /* SUB W2,W2,#255 */
	uint32_t *special = jit.emit.code_ptr; emit32(jit, 0); /* CBZ W2,special */
	emit32(jit, 0x1e270000 | (RTMP1 << 5) | fd); /* FMOV Sfd,W1 */
	emit32(jit, 0x1e22c000 | (fd << 5) | fd);   /* FCVT Dfd,Sfd */
	uint32_t *done = jit.emit.code_ptr; emit32(jit, 0); /* B done */

	*special = 0x34000000 | ((jit.emit.code_ptr - special) << 5) | RTMP2;
	a64_movz(jit.emit, RTMP2, 0x7ff0, 3);
	emit32(jit, 0xb3635800 | (RTMP1 << 5) | RTMP2); /* BFI X2,X1,#29,#23 */
	emit32(jit, 0x531f7c00 | (RTMP1 << 5) | RTMP1); /* LSR W1,W1,#31 */
	emit32(jit, 0xb3410000 | (RTMP1 << 5) | RTMP2); /* BFI X2,X1,#63,#1 */
	emit32(jit, 0x9e670000 | (RTMP2 << 5) | fd);   /* FMOV Dfd,X2 */
	*done = 0x14000000 | (jit.emit.code_ptr - done);
}

void emit_fp_store_single_convert(JitCompilerState &jit, int fs)
{
	/* PEM D.7 defines bit extraction for exponents above 896 and a
	 * truncated right shift for 874 through 896. Keep the legacy path
	 * for nonzero encodings below the defined exponent range. RTMP1
	 * receives the guest word before byte swap, and NZCV is preserved. */
	emit32(jit, 0x9e660000 | (fs << 5) | RTMP1);       /* FMOV X1,Dfs */
	emit32(jit, 0xd374f800 | (RTMP1 << 5) | RTMP2);    /* UBFX X2,X1,#52,#11 */
	emit32(jit, 0x510da800 | (RTMP2 << 5) | RTMP2);    /* SUB W2,W2,#874 */
	uint32_t *legacy = jit.emit.code_ptr; emit32(jit, 0);    /* TBNZ W2,#31,legacy */
	emit32(jit, 0x51005c00 | (RTMP2 << 5) | RTMP2);    /* SUB W2,W2,#23 */
	uint32_t *denorm = jit.emit.code_ptr; emit32(jit, 0);    /* TBNZ W2,#31,denorm */

	emit32(jit, 0xd35de800 | (RTMP1 << 5) | RTMP3);    /* UBFX X3,X1,#29,#30 */
	emit_lsr64_imm(jit, RTMP1, RTMP1, 62);
	emit32(jit, 0x33020400 | (RTMP1 << 5) | RTMP3);    /* BFI W3,W1,#30,#2 */
	a64_mov_reg(jit.emit, RTMP1, RTMP3);
	uint32_t *normal_done = jit.emit.code_ptr; emit32(jit, 0);

	*denorm = 0x37f80000 | ((jit.emit.code_ptr - denorm) << 5) | RTMP2;
	emit32(jit, 0x4b0003e0 | (RTMP2 << 16) | RTMP2);   /* NEG W2,W2 */
	emit32(jit, 0xd35dcc00 | (RTMP1 << 5) | RTMP3);    /* UBFX X3,X1,#29,#23 */
	emit32(jit, 0x32090000 | (RTMP3 << 5) | RTMP3);    /* ORR W3,W3,#0x800000 */
	emit32(jit, 0x1ac02400 | (RTMP2 << 16) | (RTMP3 << 5) | RTMP3); /* LSRV W3,W3,W2 */
	emit_lsr64_imm(jit, RTMP1, RTMP1, 63);
	emit32(jit, 0x33010000 | (RTMP1 << 5) | RTMP3);    /* BFI W3,W1,#31,#1 */
	a64_mov_reg(jit.emit, RTMP1, RTMP3);
	uint32_t *denorm_done = jit.emit.code_ptr; emit32(jit, 0);

	*legacy = 0x37f80000 | ((jit.emit.code_ptr - legacy) << 5) | RTMP2;
	emit32(jit, 0x1e624000 | (fs << 5));                /* FCVT S0,Dfs */
	emit32(jit, 0x1e260000 | RTMP1);                    /* FMOV W1,S0 */
	*normal_done = 0x14000000 | (jit.emit.code_ptr - normal_done);
	*denorm_done = 0x14000000 | (jit.emit.code_ptr - denorm_done);
}

/* Fast scalar FP codegen optimizations: intra-block dead-FPRF elision,
 * per-block out-of-line FP slow stubs, intra-block exact-binary32 tracking for
 * single-precision fused ops, and FP load/store sequential-base XLATE
 * coalescing.  Latched rollback switch: NS_JIT_SCALAR_FP_FAST=0 restores
 * unconditional FPRF updates, inline FP slow stubs, full binary32 round-trip
 * checks, and integer-only seq-span coalescing without disabling native scalar
 * FP lowering itself. */
bool jit_scalar_fp_fast_enabled(void)
{
	static int latched = -1;
	static uint32_t latched_epoch = 0;
	if (__builtin_expect(latched < 0 || latched_epoch != g_jit_test_env_epoch, 0)) {
		latched_epoch = g_jit_test_env_epoch;
		if (s_jit_ov_scalar_fp_fast >= 0) {
			latched = s_jit_ov_scalar_fp_fast;
		} else {
			const char *env = getenv("NS_JIT_SCALAR_FP_FAST");
			latched = (env && env[0] == '0' && env[1] == '\0') ? 0 : 1;
		}
	}
	return latched != 0;
}

/* Scalar FP dead-FPRF NaN-only guard (#36 Wave 2 GO #1; inspired by #286
 * retrospective and Ptolemy dadanobel/ptolemy GPL-2.0 fp_owe reference):
 * when FPSCR[NI]==0 is hoisted once per block and an op's FPRF is dead,
 * replace the 5-insn GPR-domain FMOV/UBFX/SUB/CMP/B.HI finish with 2-insn
 * FCMP; B.VS cold_nan.  Latched rollback switch: NS_JIT_SCALAR_FP_NAN_ONLY=0
 * restores the full exponent-range check while keeping NS_JIT_SCALAR_FP_FAST. */
bool jit_scalar_fp_nan_only_enabled(void)
{
	static int latched = -1;
	static uint32_t latched_epoch = 0;
	if (__builtin_expect(latched < 0 || latched_epoch != g_jit_test_env_epoch, 0)) {
		latched_epoch = g_jit_test_env_epoch;
		if (s_jit_ov_scalar_fp_nan_only >= 0) {
			latched = s_jit_ov_scalar_fp_nan_only;
		} else {
			const char *env = getenv("NS_JIT_SCALAR_FP_NAN_ONLY");
			latched = (env && env[0] == '0' && env[1] == '\0') ? 0 : 1;
		}
	}
	return latched != 0;
}

uint32_t s_fpr_is_exact_f32_mask = 0;



#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
/* Native AArch64 scalar FP lowering (Decision #6: PPC_ENABLE_FPU_EXCEPTIONS
 * intentionally stays 0). Gates 21 Rc=0 arithmetic/compare/convert emitters
 * across opcode 63 (13: fcmpu, fcmpo, frsp, fctiw, fctiwz, fadd, fsub, fmul,
 * fdiv, fmadd, fmsub, fnmadd, fnmsub) and opcode 59 (8: fadds, fsubs, fmuls,
 * fdivs, fmadds, fmsubs, fnmadds, fnmsubs), alongside 5 ungated simple ops
 * (fmr, fneg, fabs, fnabs, fsel) and 5 NS_JIT_NATIVE_FPSCR_OPS-gated FPSCR
 * control ops (mffs, mtfsf, mtfsfi, mtfsb0, mtfsb1). Revisit only if a real
 * 9.2.2 app polls sticky FPSCR exception bits; enabling it requires bridging or
 * updating those 21 emitters to track sticky VX/OX/UX/ZX/XX bits. Latched
 * rollback switch: NS_JIT_SCALAR_FP=0 restores the #889 interpreter bridge
 * for those 21 forms without affecting pre-existing fmr/fabs/fneg/fnabs/fsel. */
bool jit_scalar_fp_enabled(void)
{
	static int latched = -1;
	static uint32_t latched_epoch = 0;
	if (__builtin_expect(latched < 0 || latched_epoch != g_jit_test_env_epoch, 0)) {
		latched_epoch = g_jit_test_env_epoch;
		if (s_jit_ov_scalar_fp >= 0) {
			latched = s_jit_ov_scalar_fp;
		} else {
			const char *env = getenv("NS_JIT_SCALAR_FP");
			latched = (env && env[0] == '0' && env[1] == '\0') ? 0 : 1;
		}
	}
	return latched != 0;
}


static inline bool jit_fp_exact_finite_binary32(double value)
{
	uint64_t bits;
	memcpy(&bits, &value, sizeof(bits));
	bits &= (UINT64_C(1) << 63) - 1;
	if (bits == 0)
		return true;
	const int exponent = (int)(bits >> 52) - 1023;
	if (exponent < -149 || exponent > 127)
		return false;
	const int low_bits = exponent < -126 ? -97 - exponent : 29;
	return (bits & ((UINT64_C(1) << low_bits) - 1)) == 0;
}

static inline void jit_fp_set_fprf(uint32_t *fpscr, int fc, bool negative)
{
	/* Matches powerpc_cpu::fp_classify() bit-for-bit on FPSCR[FPRF] (bits 16..12). */
	uint32_t fprf = 0;
	switch (fc) {
	case FP_NAN:
		fprf = 0x11u; /* C | FU */
		break;
	case FP_ZERO:
		fprf = negative ? 0x12u : 0x02u; /* (C if -0) | FE */
		break;
	case FP_INFINITE:
		fprf = negative ? 0x09u : 0x05u; /* (FL|FG) | FU */
		break;
	case FP_SUBNORMAL:
		fprf = negative ? 0x18u : 0x14u; /* C | (FL|FG) */
		break;
	default: /* FP_NORMAL */
		fprf = negative ? 0x08u : 0x04u; /* FL|FG */
		break;
	}
	*fpscr = (*fpscr & ~0x0001f000u) | (fprf << 12);
}

static inline bool jit_fp_fused_special(bool subtract, bool negate,
                                        double a, double b, double c,
                                        uint64_t *result_out)
{
	/* Exact mirror of ppc_fused_special_result() in ppc-execute.cpp:
	 * PEM §§3.3.1.7 and 3.3.6.1.1 select a NaN in architectural register
	 * order frA, frB, frC without negating it, and evaluate frA * frC +/- frB. */
	const uint64_t infinity = UINT64_C(0x7ff0000000000000);
	const uint64_t sign     = UINT64_C(0x8000000000000000);
	const uint64_t quiet    = UINT64_C(0x0008000000000000);
	uint64_t a_bits, b_bits, c_bits;
	memcpy(&a_bits, &a, sizeof(a_bits));
	memcpy(&b_bits, &b, sizeof(b_bits));
	memcpy(&c_bits, &c, sizeof(c_bits));
	const uint64_t a_abs = a_bits & ~sign;
	const uint64_t b_abs = b_bits & ~sign;
	const uint64_t c_abs = c_bits & ~sign;
	if (a_abs < infinity && b_abs < infinity && c_abs < infinity)
		return false;

	if (a_abs > infinity || b_abs > infinity || c_abs > infinity) {
		const uint64_t selected = a_abs > infinity ? a_bits :
		                          b_abs > infinity ? b_bits : c_bits;
		*result_out = selected | quiet;
		return true;
	}

	const bool invalid_product =
		(a_abs == infinity && c_abs == 0) || (a_abs == 0 && c_abs == infinity);
	const bool infinite_product = (a_abs == infinity) || (c_abs == infinity);
	const uint64_t product_sign = (a_bits ^ c_bits) & sign;
	const uint64_t addend_sign = (b_bits & sign) ^ (subtract ? sign : 0);
	if (invalid_product ||
	    (infinite_product && b_abs == infinity && product_sign != addend_sign)) {
		*result_out = infinity | quiet;
	} else {
		*result_out = infinity | ((infinite_product ? product_sign : addend_sign) ^
		                          (negate ? sign : 0));
	}
	return true;
}

bool s_fp_slow_test_clobber_x12 = false; /* fixture-only: clobber x12 inside slow exec */
uint64_t s_fp_slow_test_calls = 0;

extern "C" double ns_jit_fp_slow_exec(uint32_t kind, void *regs,
                                      double a, double b, double c)
{
#if defined(__clang__)
	_Pragma("STDC FENV_ACCESS ON")
#endif
	if (__builtin_expect(s_fp_slow_test_clobber_x12, 0)) {
		++s_fp_slow_test_calls;
		__asm__ volatile("mov x12, #0" ::: "x12");
	}
	uint32_t *fpscr = reinterpret_cast<uint32_t *>(
		static_cast<uint8_t *>(regs) + PPCR_FPSCR);
	const bool ni = (*fpscr & 0x4u) != 0;

	if (kind == JIT_FP_SLOW_FRSP) {
		float d = (float)a;
		if (ni && fpclassify(d) == FP_SUBNORMAL)
			d = copysignf(0.0f, d);
		if (__builtin_expect(jit_exit_census_armed(), 0)) {
			const uint8_t rsn = isnan(a) ? JIT_FPSLOW_NAN
				: isinf(a) ? JIT_FPSLOW_INF
				: (fpclassify(d) == FP_SUBNORMAL) ? JIT_FPSLOW_TINY_DENORM_SINGLE
				: (a == 0.0 || d == 0.0f) ? JIT_FPSLOW_ZERO
				: JIT_FPSLOW_OTHER;
			ns_jit_exit_census_record_fp_slow(&s_jit_exit_census, (uint8_t)kind, rsn);
		}
		jit_fp_set_fprf(fpscr, fpclassify(d), signbit(d) != 0);
		return (double)d;
	}

	const bool is_single = (kind >= JIT_FP_SLOW_FADDS && kind <= JIT_FP_SLOW_FNMSUBS);
	const bool is_fused = (kind >= JIT_FP_SLOW_FMADDS && kind <= JIT_FP_SLOW_FNMSUBS) ||
	                      (kind >= JIT_FP_SLOW_FMADD && kind <= JIT_FP_SLOW_FNMSUB);

	if (is_fused) {
		const uint32_t foff = is_single ? (kind - JIT_FP_SLOW_FMADDS) : (kind - JIT_FP_SLOW_FMADD);
		const bool subtract = (foff & 1u) != 0; /* fmsub / fnmsub */
		const bool negate = (foff >= 2u);       /* fnmadd / fnmsub */
		uint64_t spec_bits = 0;
		if (jit_fp_fused_special(subtract, negate, a, b, c, &spec_bits)) {
			double d;
			memcpy(&d, &spec_bits, sizeof(d));
			if (__builtin_expect(jit_exit_census_armed(), 0)) {
				const uint8_t rsn = isnan(d) ? JIT_FPSLOW_NAN
					: isinf(d) ? JIT_FPSLOW_INF
					: (d == 0.0) ? JIT_FPSLOW_ZERO
					: JIT_FPSLOW_OTHER;
				ns_jit_exit_census_record_fp_slow(&s_jit_exit_census, (uint8_t)kind, rsn);
			}
			jit_fp_set_fprf(fpscr, fpclassify(d), signbit(d) != 0);
			return d;
		}
		if (is_single) {
			float r;
			bool non_b32 = false;
			if (jit_fp_exact_finite_binary32(a) &&
			    jit_fp_exact_finite_binary32(b) &&
			    jit_fp_exact_finite_binary32(c)) {
				const float addend = (float)b;
				r = fmaf((float)a, (float)c, subtract ? -addend : addend);
			} else if (isfinite(a) && isfinite(b) && isfinite(c)) {
				non_b32 = true;
				// Round-to-odd via FE_TOWARDZERO + FE_INEXACT bit-0 jam so
				// non-binary32 fused single inputs do not double-round
				// (Dolphin `dolphin-emu/dolphin#13868` by Geotale and
				// `dolphin-emu/dolphin#13900` by JosJuice).
				const int saved_round = fegetround();
				fesetround(FE_TOWARDZERO);
				feclearexcept(FE_ALL_EXCEPT);
				const double addend = subtract ? -b : b;
				const double truncated = fma(a, c, addend);
				const int fma_except = fetestexcept(FE_ALL_EXCEPT);
				fesetround(saved_round);
				if (truncated == 0.0 && !(fma_except & FE_INEXACT)) {
					r = (float)fma(a, c, addend);
				} else {
					uint64_t bits;
					memcpy(&bits, &truncated, sizeof(bits));
					if (fma_except & FE_INEXACT)
						bits |= 1ULL;
					double odd;
					memcpy(&odd, &bits, sizeof(odd));
					r = (float)odd;
				}
			} else {
				r = (float)fma(a, c, subtract ? -b : b);
			}
			if (negate) {
				const volatile float rounded = r;
				r = -rounded;
			}
			const bool r_sub = (fpclassify(r) == FP_SUBNORMAL);
			if (ni && r_sub)
				r = copysignf(0.0f, r);
			if (__builtin_expect(jit_exit_census_armed(), 0)) {
				const uint8_t rsn = non_b32 ? JIT_FPSLOW_NON_BINARY32_FMA
					: r_sub ? JIT_FPSLOW_TINY_DENORM_SINGLE
					: isnan(r) ? JIT_FPSLOW_NAN
					: isinf(r) ? JIT_FPSLOW_INF
					: (r == 0.0f) ? JIT_FPSLOW_ZERO
					: JIT_FPSLOW_OTHER;
				ns_jit_exit_census_record_fp_slow(&s_jit_exit_census, (uint8_t)kind, rsn);
			}
			jit_fp_set_fprf(fpscr, fpclassify(r), signbit(r) != 0);
			return (double)r;
		} else {
			double r = fma(a, c, subtract ? -b : b);
			if (negate) {
				const volatile double rounded = r;
				r = -rounded;
			}
			const bool r_sub = (fpclassify(r) == FP_SUBNORMAL);
			if (ni && r_sub)
				r = copysign(0.0, r);
			if (__builtin_expect(jit_exit_census_armed(), 0)) {
				const uint8_t rsn = r_sub ? JIT_FPSLOW_TINY_DENORM_DOUBLE
					: isnan(r) ? JIT_FPSLOW_NAN
					: isinf(r) ? JIT_FPSLOW_INF
					: (r == 0.0) ? JIT_FPSLOW_ZERO
					: JIT_FPSLOW_OTHER;
				ns_jit_exit_census_record_fp_slow(&s_jit_exit_census, (uint8_t)kind, rsn);
			}
			jit_fp_set_fprf(fpscr, fpclassify(r), signbit(r) != 0);
			return r;
		}
	}

	/* Non-fused binary single (FADDS..FDIVS) or double (FADD..FDIV). */
	const uint32_t boff = is_single ? (kind - JIT_FP_SLOW_FADDS) : (kind - JIT_FP_SLOW_FADD);
	double raw;
	switch (boff) {
	case 0: raw = a + b; break;
	case 1: raw = a - b; break;
	case 2: raw = a * b; break;
	default: raw = a / b; break;
	}
	double d = is_single ? (double)(float)raw : raw;
	if (isnan(d)) {
		/* PEM §3.3.1.7 selects frA before the second source and preserves the
		 * full 64-bit FPR NaN payload with quiet bit set (even for opcode 59). */
		const uint64_t magnitude = UINT64_C(0x7fffffffffffffff);
		const uint64_t infinity  = UINT64_C(0x7ff0000000000000);
		const uint64_t quiet     = UINT64_C(0x0008000000000000);
		uint64_t first, second;
		memcpy(&first, &a, sizeof(first));
		memcpy(&second, &b, sizeof(second));
		const uint64_t selected = (first & magnitude) > infinity ? first : second;
		if ((selected & magnitude) > infinity) {
			const uint64_t q = selected | quiet;
			memcpy(&d, &q, sizeof(d));
		}
	}
	bool sub_result = false;
	if (!is_single) {
		sub_result = (fpclassify(d) == FP_SUBNORMAL);
		if (ni && sub_result)
			d = copysign(0.0, d);
	} else if (!isnan(d)) {
		const float sf = (float)d;
		sub_result = (fpclassify(sf) == FP_SUBNORMAL);
		if (ni && sub_result)
			d = copysign(0.0, d);
	}
	if (__builtin_expect(jit_exit_census_armed(), 0)) {
		const uint8_t rsn = isnan(d) ? JIT_FPSLOW_NAN
			: isinf(d) ? JIT_FPSLOW_INF
			: sub_result ? (is_single ? JIT_FPSLOW_TINY_DENORM_SINGLE : JIT_FPSLOW_TINY_DENORM_DOUBLE)
			: (d == 0.0) ? JIT_FPSLOW_ZERO
			: JIT_FPSLOW_OTHER;
		ns_jit_exit_census_record_fp_slow(&s_jit_exit_census, (uint8_t)kind, rsn);
	}
	if (is_single) {
		const float sf = (float)d;
		jit_fp_set_fprf(fpscr, fpclassify(sf), signbit(sf) != 0);
	} else {
		jit_fp_set_fprf(fpscr, fpclassify(d), signbit(d) != 0);
	}
	return d;
}

#if defined(__APPLE__)
#define NS_JIT_FP_SYM(x) "_" #x
#else
#define NS_JIT_FP_SYM(x) #x
#endif
/* Cold slow-path trampoline for subnormals/Inf/NaN/non-binary32 fused inputs.
 * Preserves hoisted RSHADOW_MSR (x12), RSHADOW_VSCR (x15), hoisted arena
 * dispatch bases (x6..x8), FPSR (incl. QC), and full 128-bit FP/VR RA
 * (Q8..Q31; AAPCS64 only preserves low 64-bit D8..D15!) across the C call so
 * mixed and arena blocks continue without corrupting W12/W15/X6..X8/FPSR.QC
 * or flushing registers. */
__asm__(
	".text\n"
	".p2align 4\n"
	".globl " NS_JIT_FP_SYM(ns_jit_fp_slow_tramp) "\n"
	NS_JIT_FP_SYM(ns_jit_fp_slow_tramp) ":\n"
	"	sub sp, sp, #480\n"
	"	stp x29, x30, [sp, #0]\n"
	"	stp x12, x13, [sp, #16]\n"
	"	stp x14, x15, [sp, #32]\n"
	"	mrs x9, fpsr\n"
	"	str x9, [sp, #48]\n"
	"	stp q8, q9, [sp, #64]\n"
	"	stp q10, q11, [sp, #96]\n"
	"	stp q12, q13, [sp, #128]\n"
	"	stp q14, q15, [sp, #160]\n"
	"	stp q16, q17, [sp, #192]\n"
	"	stp q18, q19, [sp, #224]\n"
	"	stp q20, q21, [sp, #256]\n"
	"	stp q22, q23, [sp, #288]\n"
	"	stp q24, q25, [sp, #320]\n"
	"	stp q26, q27, [sp, #352]\n"
	"	stp q28, q29, [sp, #384]\n"
	"	stp q30, q31, [sp, #416]\n"
	"	stp x6, x7, [sp, #448]\n"
	"	str x8, [sp, #464]\n"
	"	bl " NS_JIT_FP_SYM(ns_jit_fp_slow_exec) "\n"
	"	ldr x8, [sp, #464]\n"
	"	ldp x6, x7, [sp, #448]\n"
	"	ldp q8, q9, [sp, #64]\n"
	"	ldp q10, q11, [sp, #96]\n"
	"	ldp q12, q13, [sp, #128]\n"
	"	ldp q14, q15, [sp, #160]\n"
	"	ldp q16, q17, [sp, #192]\n"
	"	ldp q18, q19, [sp, #224]\n"
	"	ldp q20, q21, [sp, #256]\n"
	"	ldp q22, q23, [sp, #288]\n"
	"	ldp q24, q25, [sp, #320]\n"
	"	ldp q26, q27, [sp, #352]\n"
	"	ldp q28, q29, [sp, #384]\n"
	"	ldp q30, q31, [sp, #416]\n"
	"	ldr x9, [sp, #48]\n"
	"	msr fpsr, x9\n"
	"	ldp x14, x15, [sp, #32]\n"
	"	ldp x12, x13, [sp, #16]\n"
	"	ldp x29, x30, [sp, #0]\n"
	"	add sp, sp, #480\n"
	"	ret\n");
#undef NS_JIT_FP_SYM

bool s_dead_fprf = false;
bool s_fpscr_ni0_proven = false;

FpNiColdState s_fp_ni_cold = {};

struct FpColdEntry {
	uint32_t *special_br;   /* B.HI cold_special (full) or B.VS cold_nan (nan_only) */
	uint32_t *pre_slow_br;  /* optional B.NE slow_c (non-exact binary32 fused inputs) */
	uint32_t *done_ptr;     /* hot continuation point */
	uint32_t kind;          /* JitFpSlowKind */
	int hD;                 /* destination host FP reg */
	int hA;                 /* source A host FP reg */
	int hB;                 /* source B host FP reg (-1 if unused) */
	int hC;                 /* source C host FP reg (-1 if unused) */
	bool is_single;         /* single-precision finish (S0 -> D(hD)) */
	bool dead_fprf;         /* skip FPRF update on +/-0.0 inline path */
	bool write_hd_in_cold;  /* slow_c emits FMOV D(hD), D0 before B done */
	bool nan_only;          /* GO #1: special_br is B.VS directly to slow_c */
};
static const int FP_COLD_MAX = 256;
static FpColdEntry s_fp_cold[FP_COLD_MAX];
int s_fp_cold_count = 0;
bool s_fp_cold_active = false;

static void emit_scalar_fp_update_fprf_from_w1(JitCompilerState &jit)
{
	a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR);
	emit32(jit, 0x33141000u | (RTMP1 << 5) | RTMP3); /* BFI W3, W1, #12, #5 */
	a64_str_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR);
}

static void emit_scalar_fp_call_slow(JitCompilerState &jit, uint32_t kind, int hA, int hB, int hC)
{
	emit_fmov_d(jit, 0, hA);
	if (hB >= 0) emit_fmov_d(jit, 1, hB);
	if (hC >= 0) emit_fmov_d(jit, 2, hC);
	a64_movz(jit.emit, 0, (uint16_t)kind, 0);
	a64_mov_reg(jit.emit, 1, RSTATE);
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&ns_jit_fp_slow_tramp);
	a64_blr(jit.emit, 16);
}

/* Emit deferred per-block cold tails for scalar FP special cases (+/-0.0,
 * subnormal, Inf, NaN, and non-binary32 single FMA inputs).  Runs AFTER
 * emit_xl_cold_tails() so FP cold tails never stretch XLATE TBZ imm14 reach. */
void emit_fp_cold_tails(JitCompilerState &jit)
{
	if (s_fp_cold_count <= 0)
		return;
	auto emit_b_to = [&](uint32_t *target) {
		const int64_t off = (int64_t)((uint8_t *)target - (uint8_t *)jit.emit.code_ptr);
		if (off < -(int64_t)0x08000000 || off >= (int64_t)0x08000000)
			abort();
		emit32(jit, 0x14000000u | (((uint32_t)(off >> 2)) & 0x03ffffffu));
	};
	for (int idx = 0; idx < s_fp_cold_count; ++idx) {
		const FpColdEntry &e = s_fp_cold[idx];
		uint32_t *cold_special = jit.emit.code_ptr;
		const int64_t ds = cold_special - e.special_br;
		if (ds < -262144 || ds >= 262144)
			abort();
		if (e.nan_only) {
			/* GO #1: dead_fprf && FPSCR[NI]==0 fast finish; only NaN (and optional
			 * non-exact binary32 fused input) enters slow_c directly. */
			*e.special_br = 0x54000006u | (((uint32_t)ds & 0x7FFFFu) << 5); /* B.VS cold_nan */
			if (e.pre_slow_br) {
				const int64_t dp = cold_special - e.pre_slow_br;
				if (dp < -262144 || dp >= 262144)
					abort();
				*e.pre_slow_br = 0x54000001u | (((uint32_t)dp & 0x7FFFFu) << 5); /* B.NE cold_nan */
			}
			emit_scalar_fp_call_slow(jit, e.kind, e.hA, e.hB, e.hC);
			if (e.is_single || e.write_hd_in_cold)
				emit_fmov_d(jit, e.hD, 0);
			emit_b_to(e.done_ptr);
			continue;
		}
		*e.special_br = 0x54000008u | (((uint32_t)ds & 0x7FFFFu) << 5); /* B.HI cold_special */

		if (!e.is_single) {
			emit32(jit, 0x9240F800u | (RTMP0 << 5) | RTMP1);        /* AND X1, X0, #0x7FFFFFFFFFFFFFFF */
			uint32_t *slow_c = jit.emit.code_ptr; emit32(jit, 0);        /* CBNZ X1, slow_c */
			if (!e.dead_fprf) {
				emit32(jit, 0xD37FFC00u | (RTMP0 << 5) | RTMP1);    /* LSR X1, X0, #63 */
				a64_movz(jit.emit, RTMP2, 2, 0);
				emit32(jit, 0x0B001000u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1); /* ADD W1, W2, W1, LSL #4 */
				emit_scalar_fp_update_fprf_from_w1(jit);
			}
			emit_b_to(e.done_ptr);

			*slow_c = 0xB5000000u | (((uint32_t)(jit.emit.code_ptr - slow_c) & 0x7FFFFu) << 5) | RTMP1;
			emit_scalar_fp_call_slow(jit, e.kind, e.hA, e.hB, e.hC);
			if (e.write_hd_in_cold)
				emit_fmov_d(jit, e.hD, 0);
			emit_b_to(e.done_ptr);
		} else {
			emit32(jit, 0x12007800u | (RTMP0 << 5) | RTMP1);        /* AND W1, W0, #0x7FFFFFFF */
			uint32_t *slow_c = jit.emit.code_ptr; emit32(jit, 0);        /* CBNZ W1, slow_c */
			emit32(jit, 0x1E22C000u | (0u << 5) | (uint32_t)e.hD);  /* FCVT D(hD), S0 */
			if (!e.dead_fprf) {
				emit32(jit, 0x531F7C00u | (RTMP0 << 5) | RTMP1);    /* LSR W1, W0, #31 */
				a64_movz(jit.emit, RTMP2, 2, 0);
				emit32(jit, 0x0B001000u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1); /* ADD W1, W2, W1, LSL #4 */
				emit_scalar_fp_update_fprf_from_w1(jit);
			}
			emit_b_to(e.done_ptr);

			if (e.pre_slow_br) {
				const int64_t dp = jit.emit.code_ptr - e.pre_slow_br;
				if (dp < -262144 || dp >= 262144)
					abort();
				*e.pre_slow_br = 0x54000001u | (((uint32_t)dp & 0x7FFFFu) << 5); /* B.NE slow_c */
			}
			*slow_c = 0x35000000u | (((uint32_t)(jit.emit.code_ptr - slow_c) & 0x7FFFFu) << 5) | RTMP1;
			emit_scalar_fp_call_slow(jit, e.kind, e.hA, e.hB, e.hC);
			emit_fmov_d(jit, e.hD, 0);
			emit_b_to(e.done_ptr);
		}
	}
	s_fp_cold_count = 0;
}

/* Classify double result in D(res), update FPSCR[FPRF] unless dead, handle
 * +/-0.0 without calling C, delegate subnormal/Inf/NaN to ns_jit_fp_slow_tramp,
 * then move D0 -> D(hD) if res != hD.
 * Input regs hA/hB/hC MUST remain unmodified until done:. */
void emit_scalar_fp_finish_double(JitCompilerState &jit, int hD, int res, uint32_t kind, int hA, int hB, int hC)
{
	const bool fast = jit_scalar_fp_fast_enabled();
	const bool dead_fprf = fast && s_dead_fprf;
	const bool use_ool = fast && s_fp_cold_active && s_fp_cold_count < FP_COLD_MAX;
	const bool nan_only = dead_fprf && use_ool && s_fpscr_ni0_proven && jit_scalar_fp_nan_only_enabled();

	if (nan_only) {
		/* GO #1 (#36 / #286; Ptolemy dadanobel/ptolemy fp_owe reference):
		 * FPRF is dead and FPSCR[NI]==0 was proven once at block entry, so
		 * normal, +/-0.0, +/-Inf, and subnormal results already match PPC
		 * IEEE-754 bit-for-bit.  Only NaN needs slow_c for 64-bit PPC payload
		 * precedence; callers already called lazy_flush_cr0() (and s_live_ca). */
		emit32(jit, 0x1E602000u | ((uint32_t)res << 16) | ((uint32_t)res << 5)); /* FCMP D(res), D(res) */
		uint32_t *special = jit.emit.code_ptr; emit32(jit, 0);                        /* B.VS cold_nan */
		uint32_t *done_ptr = jit.emit.code_ptr;
		if (res != hD)
			emit_fmov_d(jit, hD, 0);
		FpColdEntry &ce = s_fp_cold[s_fp_cold_count++];
		ce.special_br = special;
		ce.pre_slow_br = NULL;
		ce.done_ptr = done_ptr;
		ce.kind = kind;
		ce.hD = hD;
		ce.hA = hA;
		ce.hB = hB;
		ce.hC = hC;
		ce.is_single = false;
		ce.dead_fprf = true;
		ce.write_hd_in_cold = (res == hD);
		ce.nan_only = true;
		return;
	}

	emit32(jit, 0x9E660000u | ((uint32_t)res << 5) | RTMP0); /* FMOV X0, D(res) */
	emit32(jit, 0xD374F800u | (RTMP0 << 5) | RTMP1);         /* UBFX X1, X0, #52, #11 */
	emit32(jit, 0x51000400u | (RTMP1 << 5) | RTMP1);         /* SUB W1, W1, #1 */
	emit32(jit, 0x711FF41Fu | (RTMP1 << 5));                 /* CMP W1, #0x7FD */
	uint32_t *special = jit.emit.code_ptr; emit32(jit, 0);        /* B.HI special */

	if (!dead_fprf) {
		/* Normal finite double: FPRF = 0x04 (+normal) or 0x08 (-normal). */
		emit32(jit, 0xD37FFC00u | (RTMP0 << 5) | RTMP1);     /* LSR X1, X0, #63 */
		a64_movz(jit.emit, RTMP2, 4, 0);
		emit32(jit, 0x0B000800u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1); /* ADD W1, W2, W1, LSL #2 */
		emit_scalar_fp_update_fprf_from_w1(jit);
	}
	if (use_ool) {
		uint32_t *done_ptr = jit.emit.code_ptr;
		if (res != hD)
			emit_fmov_d(jit, hD, 0);
		FpColdEntry &ce = s_fp_cold[s_fp_cold_count++];
		ce.special_br = special;
		ce.pre_slow_br = NULL;
		ce.done_ptr = done_ptr;
		ce.kind = kind;
		ce.hD = hD;
		ce.hA = hA;
		ce.hB = hB;
		ce.hC = hC;
		ce.is_single = false;
		ce.dead_fprf = dead_fprf;
		ce.write_hd_in_cold = (res == hD);
		ce.nan_only = false;
		return;
	}
	uint32_t *done_norm = jit.emit.code_ptr; emit32(jit, 0);     /* B done */

	/* Inline fallback (NS_JIT_SCALAR_FP_FAST=0, canonical compiler, or >FP_COLD_MAX). */
	*special = 0x54000008u | (((uint32_t)(jit.emit.code_ptr - special) & 0x7FFFFu) << 5);
	emit32(jit, 0x9240F800u | (RTMP0 << 5) | RTMP1);        /* AND X1, X0, #0x7FFFFFFFFFFFFFFF */
	uint32_t *slow_c = jit.emit.code_ptr; emit32(jit, 0);        /* CBNZ X1, slow_c */
	if (!dead_fprf) {
		emit32(jit, 0xD37FFC00u | (RTMP0 << 5) | RTMP1);    /* LSR X1, X0, #63 */
		a64_movz(jit.emit, RTMP2, 2, 0);
		emit32(jit, 0x0B001000u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1); /* ADD W1, W2, W1, LSL #4 */
		emit_scalar_fp_update_fprf_from_w1(jit);
	}
	uint32_t *done_zero = jit.emit.code_ptr; emit32(jit, 0);     /* B done */

	*slow_c = 0xB5000000u | (((uint32_t)(jit.emit.code_ptr - slow_c) & 0x7FFFFu) << 5) | RTMP1;
	emit_scalar_fp_call_slow(jit, kind, hA, hB, hC);
	if (res == hD)
		emit_fmov_d(jit, hD, 0);

	*done_norm = 0x14000000u | ((uint32_t)(jit.emit.code_ptr - done_norm) & 0x03FFFFFFu);
	*done_zero = 0x14000000u | ((uint32_t)(jit.emit.code_ptr - done_zero) & 0x03FFFFFFu);
	if (res != hD)
		emit_fmov_d(jit, hD, 0);
}

/* Classify binary32 result in S0, widen normal or +/-0.0 to D(hD) and update
 * FPSCR[FPRF] unless dead; delegate binary32 subnormal/Inf/NaN (and optional
 * pre_slow_branch non-exact fused inputs) to ns_jit_fp_slow_tramp. */
void emit_scalar_fp_finish_single(JitCompilerState &jit, int hD, uint32_t kind, int hA, int hB, int hC,
                                         uint32_t *pre_slow_branch)
{
	const bool fast = jit_scalar_fp_fast_enabled();
	const bool dead_fprf = fast && s_dead_fprf;
	const bool use_ool = fast && s_fp_cold_active && s_fp_cold_count < FP_COLD_MAX;
	const bool nan_only = dead_fprf && use_ool && s_fpscr_ni0_proven && jit_scalar_fp_nan_only_enabled();

	if (nan_only) {
		/* GO #1 (#36 / #286; Ptolemy dadanobel/ptolemy fp_owe reference):
		 * FCMP S0,S0; B.VS cold_nan MUST run BEFORE FCVT D(hD),S0 so untouched
		 * 64-bit source regs hA/hB/hC preserve full PPC NaN payload precedence
		 * in slow_c even when hD aliases an input.  FPSCR[NI]==0 is hoisted
		 * once per block, so binary32 subnormals/Inf/+/-0.0f widen directly. */
		emit32(jit, 0x1E202000u);                                /* FCMP S0, S0 */
		uint32_t *special = jit.emit.code_ptr; emit32(jit, 0);        /* B.VS cold_nan */
		emit32(jit, 0x1E22C000u | (0u << 5) | (uint32_t)hD);     /* FCVT D(hD), S0 */
		uint32_t *done_ptr = jit.emit.code_ptr;
		FpColdEntry &ce = s_fp_cold[s_fp_cold_count++];
		ce.special_br = special;
		ce.pre_slow_br = pre_slow_branch;
		ce.done_ptr = done_ptr;
		ce.kind = kind;
		ce.hD = hD;
		ce.hA = hA;
		ce.hB = hB;
		ce.hC = hC;
		ce.is_single = true;
		ce.dead_fprf = true;
		ce.write_hd_in_cold = true;
		ce.nan_only = true;
		return;
	}

	emit32(jit, 0x1E260000u | (0u << 5) | RTMP0);           /* FMOV W0, S0 */
	emit32(jit, 0x53177800u | (RTMP0 << 5) | RTMP1);        /* UBFX W1, W0, #23, #8 */
	emit32(jit, 0x51000400u | (RTMP1 << 5) | RTMP1);        /* SUB W1, W1, #1 */
	emit32(jit, 0x7103F41Fu | (RTMP1 << 5));                /* CMP W1, #0xFD */
	uint32_t *special = jit.emit.code_ptr; emit32(jit, 0);       /* B.HI special */

	if (use_ool) {
		/* Normal finite single: widen directly S0 -> D(hD), optional FPRF. */
		emit32(jit, 0x1E22C000u | (0u << 5) | (uint32_t)hD); /* FCVT D(hD), S0 */
		if (!dead_fprf) {
			emit32(jit, 0x531F7C00u | (RTMP0 << 5) | RTMP1); /* LSR W1, W0, #31 */
			a64_movz(jit.emit, RTMP2, 4, 0);
			emit32(jit, 0x0B000800u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1); /* ADD W1, W2, W1, LSL #2 */
			emit_scalar_fp_update_fprf_from_w1(jit);
		}
		uint32_t *done_ptr = jit.emit.code_ptr;
		FpColdEntry &ce = s_fp_cold[s_fp_cold_count++];
		ce.special_br = special;
		ce.pre_slow_br = pre_slow_branch;
		ce.done_ptr = done_ptr;
		ce.kind = kind;
		ce.hD = hD;
		ce.hA = hA;
		ce.hB = hB;
		ce.hC = hC;
		ce.is_single = true;
		ce.dead_fprf = dead_fprf;
		ce.write_hd_in_cold = true;
		ce.nan_only = false;
		return;
	}

	/* Normal finite single: widen S0 -> D0, FPRF = 0x04 or 0x08. */
	emit32(jit, 0x1E22C000u | (0u << 5) | 0u);              /* FCVT D0, S0 */
	if (!dead_fprf) {
		emit32(jit, 0x531F7C00u | (RTMP0 << 5) | RTMP1);    /* LSR W1, W0, #31 */
		a64_movz(jit.emit, RTMP2, 4, 0);
		emit32(jit, 0x0B000800u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1); /* ADD W1, W2, W1, LSL #2 */
		emit_scalar_fp_update_fprf_from_w1(jit);
	}
	uint32_t *done_norm = jit.emit.code_ptr; emit32(jit, 0);     /* B done */

	/* Special: handle exact +/-0.0f inline; subnormal/Inf/NaN take slow_c. */
	*special = 0x54000008u | (((uint32_t)(jit.emit.code_ptr - special) & 0x7FFFFu) << 5);
	emit32(jit, 0x12007800u | (RTMP0 << 5) | RTMP1);        /* AND W1, W0, #0x7FFFFFFF */
	uint32_t *slow_c = jit.emit.code_ptr; emit32(jit, 0);        /* CBNZ W1, slow_c */
	emit32(jit, 0x1E22C000u | (0u << 5) | 0u);              /* FCVT D0, S0 */
	if (!dead_fprf) {
		emit32(jit, 0x531F7C00u | (RTMP0 << 5) | RTMP1);    /* LSR W1, W0, #31 */
		a64_movz(jit.emit, RTMP2, 2, 0);
		emit32(jit, 0x0B001000u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1); /* ADD W1, W2, W1, LSL #4 */
		emit_scalar_fp_update_fprf_from_w1(jit);
	}
	uint32_t *done_zero = jit.emit.code_ptr; emit32(jit, 0);     /* B done */

	if (pre_slow_branch)
		*pre_slow_branch = 0x54000001u | (((uint32_t)(jit.emit.code_ptr - pre_slow_branch) & 0x7FFFFu) << 5); /* B.NE */
	*slow_c = 0x35000000u | (((uint32_t)(jit.emit.code_ptr - slow_c) & 0x7FFFFu) << 5) | RTMP1;
	emit_scalar_fp_call_slow(jit, kind, hA, hB, hC);

	*done_norm = 0x14000000u | ((uint32_t)(jit.emit.code_ptr - done_norm) & 0x03FFFFFFu);
	*done_zero = 0x14000000u | ((uint32_t)(jit.emit.code_ptr - done_zero) & 0x03FFFFFFu);
	emit_fmov_d(jit, hD, 0);
}
#endif /* !PPC_ENABLE_FPU_EXCEPTIONS */

/* #36 PROMOTE 8A: native AArch64 lowering for non-record (Rc=0) FPSCR control
 * ops (mffs, mtfsf, mtfsfi, mtfsb0, mtfsb1) without terminating the block.
 * Identified by the #36 Wave 2 exit census (adapted from Ptolemy's PT_STATS
 * exit-census methodology, dadanobel): mtfsf (228.4M) + mffs (78.9M) accounted
 * for 307.3M interpreter bridge calls (89.5% of all bridges in CINEBENCH 2003).
 *
 * Correctness bounds:
 *  - Rc=1 forms and mcrfs stay on the terminating interpreter bridge.
 *  - Protected derived bits FPSCR[FEX] (bit 30) and FPSCR[VX] (bit 29) are
 *    never written explicitly and are recomputed branchlessly via exact
 *    record_fpscr(0) rules.
 *  - Host AArch64 FPCR[23:22] (RMode) is updated inline whenever FPSCR[RN]
 *    changes, skipping serializing MRS/MSR FPCR when RN is unchanged.
 *  - FPSCR[NI]=1 invariant (required for mid-block scalar FP NI==0 hoisting):
 *    compile-time NI=1 writes (mtfsfi 7, imm with imm&4; mtfsb1 29) stay
 *    bridged; runtime mtfsf with (FM & 1) != 0 branches to a deferred cold
 *    exit at pc+4 after committing FPSCR/FPCR if bit 2 (NI) becomes 1.
 *  - NS_JIT_NATIVE_FPSCR_OPS=0 restores the #889 interpreter bridge for all 5
 *    ops without disabling NS_JIT_SCALAR_FP. Latched at first compile. */
int s_jit_native_fpscr_ops = -1;


FpscrNiColdEntry s_fpscr_ni_cold[FPSCR_NI_COLD_MAX];
int s_fpscr_ni_cold_count = 0;
size_t s_fpscr_ni_cold_est_bytes = 0;
bool s_fpscr_ni_cold_active = false;

/* B2 step 4 (W2): the arena 68LC040 emulator's data base. Published by
 * ns_m18_build_natmem_emu() in main_unix.cpp (0 unless the centralized NewWorld
 * selector chose HEAVY and built it).
 * Arena-emulator blocks (PC in the arena window) load THIS base so their 68k
 * low-mem [0..0x3000] resolves to a dedicated 68k page distinct from the PPC
 * vector page at phys 0; all other (NK) blocks keep JIT_MEM_BASE (NATMEM). */

void emit_load_vr_raw(JitCompilerState &jit, int qd, int vr_num) {
	uint32_t off = PPCR_VR(vr_num);
	/* LDR Qt, [Xn, #imm] — 128-bit vector load, unsigned offset scaled by 16.
	 * NOTE: loads ev_mixed byte order raw (see the KNOWN AltiVec BUG note above). */
	emit32(jit, 0x3DC00000 | ((off / 16) << 10) | (RSTATE << 5) | qd);
	if (jit_profile_enabled)
		jit_prof_compile_vr_q_loads++;
}

void emit_store_vr_raw(JitCompilerState &jit, int qs, int vr_num) {
	uint32_t off = PPCR_VR(vr_num);
	emit32(jit, 0x3D800000 | ((off / 16) << 10) | (RSTATE << 5) | qs);
	if (jit_profile_enabled)
		jit_prof_compile_vr_q_stores++;
}

/* ORR Vd.16B, Vs.16B, Vs.16B (128-bit vector register move). */

void ra_vr_flush_reg(JitCompilerState &jit, int vr_num) {
	emit_vfp_spec_flush_nan(jit);
	int host = ra_vr_ppc_to_host[vr_num];
	if (host >= 0) {
		int slot = host - RA_VEC_FIRST_REG;
		if (ra_vec_dirty[slot]) {
			emit_store_vr_raw(jit, host, vr_num);
			ra_vec_dirty[slot] = false;
		}
	}
}

static void ra_vr_flush_and_invalidate(JitCompilerState &jit, int vr_num) {
	emit_vfp_spec_flush_nan(jit);
	int host = ra_vr_ppc_to_host[vr_num];
	if (host >= 0)
		ra_vec_evict(jit, host - RA_VEC_FIRST_REG);
}

int ra_vr_load(JitCompilerState &jit, int vr_num, uint32_t pin_mask) {
	int host = ra_vr_ppc_to_host[vr_num];
	if (host >= 0) {
		ra_vec_lru[host - RA_VEC_FIRST_REG] = ++ra_vec_clock;
		return host;
	}
	int lo, hi;
	ra_vr_pool_range(lo, hi);
	int slot = ra_vec_alloc_slot(jit, lo, hi, pin_mask);
	host = RA_VEC_FIRST_REG + slot;
	emit_load_vr_raw(jit, host, vr_num);
	ra_vr_ppc_to_host[vr_num] = host;
	ra_vec_kind[slot] = RA_VEC_VR;
	ra_vec_host_to_ppc[slot] = vr_num;
	ra_vec_dirty[slot] = false;
	ra_vec_lru[slot] = ++ra_vec_clock;
	ra_vr_nj_clean_mask &= ~(1u << slot);
	return host;
}

static int ra_vr_store(JitCompilerState &jit, int vr_num, uint32_t pin_mask = 0) {
	int host = ra_vr_ppc_to_host[vr_num];
	if (host >= 0) {
		int slot = host - RA_VEC_FIRST_REG;
		ra_vec_dirty[slot] = true;
		ra_vec_lru[slot] = ++ra_vec_clock;
		ra_vr_nj_clean_mask &= ~(1u << slot);
		return host;
	}
	int lo, hi;
	ra_vr_pool_range(lo, hi);
	int slot = ra_vec_alloc_slot(jit, lo, hi, pin_mask);
	host = RA_VEC_FIRST_REG + slot;
	ra_vr_ppc_to_host[vr_num] = host;
	ra_vec_kind[slot] = RA_VEC_VR;
	ra_vec_host_to_ppc[slot] = vr_num;
	ra_vec_dirty[slot] = true;
	ra_vec_lru[slot] = ++ra_vec_clock;
	ra_vr_nj_clean_mask &= ~(1u << slot);
	return host;
}

/* Direct-operand VR RA helpers: return an allocated V8..V31 slot when VR RA is
 * enabled, or fall back to raw RSTATE LDR/STR Q via fallback_vreg when
 * NS_JIT_VR_RA=0. Callers using ra_vr_store_or() must call ra_vr_commit_or()
 * after writing the result into hD. */
int ra_vr_load_or(JitCompilerState &jit, int vr_num, int fallback_vreg, uint32_t pin_mask) {
	if (!jit_vr_ra_enabled()) {
		emit_load_vr_raw(jit, fallback_vreg, vr_num);
		return fallback_vreg;
	}
	return ra_vr_load(jit, vr_num, pin_mask);
}

int ra_vr_store_or(JitCompilerState &jit, int vr_num, int fallback_vreg, uint32_t pin_mask) {
	if (!jit_vr_ra_enabled())
		return fallback_vreg;
	return ra_vr_store(jit, vr_num, pin_mask);
}


#if !defined(PPC_JIT_STANDALONE_HARNESS)
void emit_xl_dirty_snap_flush(JitCompilerState &jit, const XlDirtyRegSnap &snap)
{
	if (snap.n_stores == 0)
		return;
	for (int i = 0; i < RA_NUM_REGS; ++i) {
		if (snap.gpr_ppc[i] >= 0) {
			a64_str_w_imm(jit.emit, RA_FIRST_REG + i, RSTATE, PPCR_GPR(snap.gpr_ppc[i]));
			++s_xl_cold_flush_cold_stores;
		}
	}
	for (int i = 0; i < RA_VEC_NUM_REGS; ++i) {
		if (snap.vec_ppc[i] >= 0) {
			if (snap.vec_kind[i] == RA_VEC_FPR)
				emit_store_fpr_raw(jit, RA_VEC_FIRST_REG + i, snap.vec_ppc[i]);
			else if (snap.vec_kind[i] == RA_VEC_VR)
				emit_store_vr_raw(jit, RA_VEC_FIRST_REG + i, snap.vec_ppc[i]);
			++s_xl_cold_flush_cold_stores;
		}
	}
}
#endif

static void emit_load_vr(JitCompilerState &jit, int qd, int vr_num) {
	if (!jit_vr_ra_enabled()) {
		emit_load_vr_raw(jit, qd, vr_num);
		return;
	}
	int host = ra_vr_load(jit, vr_num);
	emit_mov_q(jit, qd, host);
}

/* Store ARM64 Q register into VR[n]. See the ev_mixed byte-order note on
 * emit_load_vr -- a systematic fix would REV32.16B here before the STR Q. */
static void emit_store_vr(JitCompilerState &jit, int qs, int vr_num) {
	if (!jit_vr_ra_enabled()) {
		emit_store_vr_raw(jit, qs, vr_num);
		return;
	}
	int host = ra_vr_store(jit, vr_num);
	emit_mov_q(jit, host, qs);
}

/* Emit MOVI/MVNI with an 8-bit immediate split across a:b:c (bits 18:16) and
 * d:e:f:g:h (bits 9:5) into Vd. */

/* Emit a non-destructive 3-register NEON binary op directly on allocated VR
 * registers hA, hB -> hD (zero ORR.16B scratch copies when VR RA is enabled). */
void emit_vr_binop(JitCompilerState &jit, int va, int vb, int vd, uint32_t base_op) {
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	emit32(jit, base_op | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
	ra_vr_commit_or(jit, hD, vd);
}


/* Record an AltiVec comparison result using the interpreter's exact CR6 rule:
 * all one bits -> 8 (LT), all zero bits -> 2 (EQ), mixed -> 0 (bits 2/0 = 0).
 * Uses NEON UMAXV/UMINV directly on the live vector register (ev_mixed-invariant
 * on .4S lanes), avoiding any RSTATE.vr flush/reload store-forwarding stall.
 * Preserves vreg and every CR field other than CR6.
 * Note: vcmpbfp. has C1=0 (never sets LT) and must not reuse this helper. */
void emit_record_cr6_from_vreg(JitCompilerState &jit, int vreg)
{
	lazy_flush_cr0(jit);
	const int smax = (vreg == 2) ? 4 : 2;
	const int smin = (vreg == 3) ? 5 : 3;
	emit32(jit, 0x6EB0A800u | ((uint32_t)vreg << 5) | (uint32_t)smax); /* UMAXV s_max, vreg.4S */
	emit32(jit, 0x6EB1A800u | ((uint32_t)vreg << 5) | (uint32_t)smin); /* UMINV s_min, vreg.4S */
	emit32(jit, 0x1E260000u | ((uint32_t)smax << 5) | (uint32_t)RTMP0); /* FMOV w0, s_max */
	emit32(jit, 0x1E260000u | ((uint32_t)smin << 5) | (uint32_t)RTMP1); /* FMOV w1, s_min */

	/* cr6 = (max == 0 ? 2 : 0) | (min == 0xffffffff ? 8 : 0). */
	emit32(jit, 0x7100001Fu | ((uint32_t)RTMP0 << 5)); /* CMP max, #0 */
	emit32(jit, 0x1A9F07E0u | (0x1u << 12) | (uint32_t)RTMP0); /* CSET RTMP0, EQ */
	emit32(jit, 0x0B000000u | ((uint32_t)RTMP0 << 16) | ((uint32_t)RTMP0 << 5) | (uint32_t)RTMP0); /* LSL #1 */
	emit32(jit, 0x3100041Fu | ((uint32_t)RTMP1 << 5)); /* CMN min, #1 */
	emit32(jit, 0x1A9F07E0u | (0x1u << 12) | (uint32_t)RTMP1); /* CSET RTMP1, EQ */
	emit32(jit, 0x0B000000u | ((uint32_t)RTMP1 << 16) | (3u << 10) | ((uint32_t)RTMP0 << 5) | (uint32_t)RTMP2);

	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
	/* BFI Wcr, Wcr6, #4, #4: CR6 occupies bits 7:4. */
	emit32(jit, 0x33000000u | (28u << 16) | (3u << 10) | ((uint32_t)RTMP2 << 5) | (uint32_t)RTMP0);
	a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
}

/* LVX/LVXL and STVX/STVXL use four ordinary word accesses, matching the
 * interpreter exactly. Besides preserving the ev_mixed VR representation,
 * this is intentional fault-path design: each LDR/REV or REV/STR pair remains
 * recognizable by A64DecodeMMIOAccess and the MMIO hot-site backpatcher. A
 * tempting LDR/STR Q would bypass that machinery and turn a legal vector access
 * touching device/protected memory into an undecodable host fault. Each word
 * moves directly between memory and the VR state slot: keeping a temporary in
 * caller-saved v0 across a hot MMIO thunk BL would be unsafe. This also retains
 * the interpreter's word-by-word partial-update order. RTMP0 holds the already-
 * aligned guest EA and is advanced by four after each word. */
static void emit_lvx_words_4word(JitCompilerState &jit, int vd)
{
	for (unsigned lane = 0; lane < 4; lane++) {
		/* LVX masks EA with ~15u before lane iteration, so every 4-byte lane
		 * is 4-byte aligned and cannot straddle 2^32. Emit unguarded here
		 * (symmetric with emit_stvx_words) so vector_sites[lane][1..2] stay
		 * REV/STR for the MMIO vector partial-order selftest. */
		emit_shadow_base(jit, RTMP0, 4);
		jit_fatal_record_native_load(jit, 4, RTMP0);
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_ldr_w_reg(jit.emit, RTMP1, RSHADOW_BASE, RTMP0);
		emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV W1,W1: raw LE -> PPC word */
		a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_VR(vd) + lane * 4);
		if (lane != 3)
			emit32(jit, 0x11001000 | (RTMP0 << 5) | RTMP0); /* ADD W0,W0,#4 */
	}
}

void emit_lvx_words(JitCompilerState &jit, int vd)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (s_xl_jit_emit && ns_xl_fast_hit_enabled() && ns_jit_vec_xlate_fast_enabled()) {
		const bool lanes = jit_xlate_multi_lanes_refused(false) || !s_xl_cur_flushed;
		if (!ns_xl_overlay_forced_slow(RTMP0, 16u) && !lanes) {
			/* Allocate destination VR RA slot before branching so hot fast_path
			 * and cold keep: converge with identical compile-time VR RA state.
			 * When cold flush is off, every existing slot is clean; when cold
			 * flush is on, ra_vec_alloc_slot flushes any evicted dirty slot
			 * before the probe, and dirty_snap flushes any pre-existing dirty
			 * hD on slow exit so exact pre-state is always preserved. */
			int hD = -1;
			if (jit_vr_ra_enabled()) {
				hD = ra_vr_ppc_to_host[vd];
				if (hD < 0) {
					int lo, hi;
					ra_vr_pool_range(lo, hi);
					int slot = ra_vec_alloc_slot(jit, lo, hi, 0u);
					hD = RA_VEC_FIRST_REG + slot;
					ra_vr_ppc_to_host[vd] = hD;
					ra_vec_kind[slot] = RA_VEC_VR;
					ra_vec_host_to_ppc[slot] = vd;
					ra_vec_dirty[slot] = false;
				}
			}
			const int qdst = (hD >= 0) ? hD : 0;
			const bool ool_eligible = ns_xl_ool_legacy_enabled() && s_xl_legacy_stub != NULL;
			bool defer_cold = false;
			const uint32_t dirty_n = s_xl_cur_cold_flush ? xl_count_dirty_nonpinned_regs(s_arena_pin_active) : 0u;
			const size_t next_cold_est = xl_cold_entry_max_bytes(jit, s_arena_pin_active, s_xl_cur_flushed, true, dirty_n, s_sl_cur_ctr_host >= 0, false, s_sl_sink_cr.mem_in_body);
			if (ool_eligible && s_xl_cold_active && ns_xl_hot_cold_enabled()) {
				if (s_xl_cold_count < XL_COLD_MAX && xl_cold_fits(jit, next_cold_est)) {
					defer_cold = true;
				} else {
					++s_xl_hot_cold_refused;
				}
			}
			XlFastHitSite fh = {};
			if (defer_cold) {
				uint32_t *fh_start = jit.emit.code_ptr;
				XlColdEntry &ce = s_xl_cold[s_xl_cold_count++];
				s_xl_cold_est_bytes += next_cold_est;
				ce = {};
				ce.hot_start = fh_start;
				ce.ea_reg = RTMP0;
				ce.width = 16u;
				ce.store = false;
				ce.cur_op = s_xl_cur_op;
				ce.cur_pc = s_xl_cur_pc;
				ce.cur_flushed = s_xl_cur_flushed;
				ce.icount_pos = xl_get_icount_pos();
				ce.r24_state = gs_r24_save();
				ce.sl_ctr_reg_plus1 = (s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
				ce.arena_pin_active = s_arena_pin_active;
				ce.vscr_sat_qc_armed = s_vscr_sat_qc_armed;
				ce.in_self_loop_mem = s_sl_sink_cr.mem_in_body;
				ce.vec_fast = true;
				ce.mmio_source_active = jit_mmio_source_active;
				ce.vec_vr = (uint8_t)vd;
				ce.vec_host_q = (int8_t)hD;
				if (s_xl_cur_cold_flush)
					ce.dirty_snap.capture(s_arena_pin_active);
				else
					ce.dirty_snap.clear();
				emit_xlate_fast_hit(jit, RTMP0, 16u, false, fh, &ce);
				const uint32_t edp_on = (ns_edp_redirect_armed != 0) ? 1u : 0u;
				const uint32_t lane = s_edp_redirect_emit_lane & 3u;
				const uint32_t stage6 = (edp_on && ns_edp_stage6_armed) ? 1u : 0u;
				const uint32_t s1_on = (ns_s1_jit_mode != 0) ? 1u : 0u;
				ce.legacy_desc = (16u & 0xffu) | (lane << 8) | (edp_on << 10) |
				                 (stage6 << 11) | (s1_on << 12);
				if (s1_on)
					ns_s1_jit_sites++;
				if (edp_on)
					ns_edp_redirect_jit_emitted++;
				const uint64_t hot_bytes = (uint64_t)(jit.emit.code_ptr - fh_start) * 4u;
				++s_xl_b_sites;
				s_xl_b_overlay += hot_bytes;
				s_xlfh_bytes += hot_bytes;
				++s_xl_ool_legacy_sites;
				++s_xl_hot_cold_sites;
				s_xl_hot_cold_hot_bytes += hot_bytes;
				/* Hot hit / served target (ce.done_ptr): 128-bit load + ev_mixed REV32.16B. */
				emit32(jit, 0x3CE04800u | ((uint32_t)RTMP0 << 16) | (RSHADOW_BASE << 5) | (uint32_t)qdst);
				emit32(jit, 0x6E200800u | ((uint32_t)qdst << 5) | (uint32_t)qdst);
				if (hD < 0)
					emit_store_vr_raw(jit, 0, vd);
				ce.after_access = jit.emit.code_ptr;
				++s_xl_vec_cold_split;
			} else {
				emit_xlate_fast_hit(jit, RTMP0, 16u, false, fh);
				uint32_t *fast_path = jit.emit.code_ptr;
				for (int i = 0; i < 2; ++i)
					if (fh.to_done[i])
						*fh.to_done[i] = 0x14000000u | ((uint32_t)(fast_path - fh.to_done[i]) & 0x03ffffffu);
				emit32(jit, 0x3CE04800u | ((uint32_t)RTMP0 << 16) | (RSHADOW_BASE << 5) | (uint32_t)qdst);
				emit32(jit, 0x6E200800u | ((uint32_t)qdst << 5) | (uint32_t)qdst);
				if (hD < 0)
					emit_store_vr_raw(jit, 0, vd);
				uint32_t *fast_done = jit.emit.code_ptr; emit32(jit, 0x14000000u); /* B done */
				uint32_t *keep_from_miss = jit.emit.code_ptr;
				emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV, X9 */
				uint32_t *keep = jit.emit.code_ptr;
				if (fh.to_keep[0])
					*fh.to_keep[0] |= (((uint32_t)(keep - fh.to_keep[0])) & 0x3fffu) << 5;
				if (fh.to_keep[1])
					*fh.to_keep[1] |= (((uint32_t)(keep - fh.to_keep[1])) & 0x7ffffu) << 5;
				for (int kb = 0; kb < 2; ++kb)
					if (fh.keep_beq[kb])
						*fh.keep_beq[kb] |= (((uint32_t)(keep_from_miss - fh.keep_beq[kb])) & 0x7ffffu) << 5;
				emit_lvx_words_4word(jit, vd);
				if (hD >= 0)
					emit_load_vr_raw(jit, hD, vd);
				uint32_t *done = jit.emit.code_ptr;
				*fast_done = 0x14000000u | ((uint32_t)(done - fast_done) & 0x03ffffffu);
			}
			if (hD >= 0)
				ra_vec_mark_dirty_host(hD);
			++s_xl_vec_lvx_sites;
			s_xl_vec_probes_saved += 3u;
			return;
		}
		++s_xl_vec_refused;
	}
#endif
	ra_vr_flush_and_invalidate(jit, vd);
	emit_lvx_words_4word(jit, vd);
}

// Native full-switch operands are opt-in, with no emitted bytes when unset.
// The callback is bounded dynamically by the same active/context window as the
// interpreter collector; compiled sites do not keep crossing C after its cap.
#if defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" {
__attribute__((weak)) uint64_t ns_wp4_native_fault_ordinal=0;
__attribute__((weak)) uint32_t ns_wp4_native_fault_armed=0;
__attribute__((weak)) void ns_wp4_context_native_retired(powerpc_registers *,uint64_t,
    uint32_t,uint32_t,const void *,uint32_t) {}
__attribute__((weak)) void ns_wp4_path_native_retired(powerpc_registers *,uint64_t,
    uint32_t,uint32_t,const void *,uint32_t) {}
}
#endif
bool wp4_native_requested()
{
    static const bool requested=[]() {
        const char *e=getenv("NS_WP4_EXT_CONTEXT");
        return e && strcmp(e,"1")==0;
    }();
    if (requested) __atomic_store_n(&ns_wp4_native_fault_armed,1u,__ATOMIC_RELEASE);
    return requested;
}
bool wp4_path_requested()
{
    static const bool requested=[]() {
        const char *e=getenv("NS_WP4_EXT_PATH_CENSUS");
        return e && strcmp(e,"1")==0;
    }();
    return requested && wp4_native_requested();
}
bool wp4_native_fixture_plain; // private asset-free baseline control
bool wp4_native_site(uint32_t pc)
{ return !wp4_native_fixture_plain && wp4_native_requested() && (wp4_context_return::site_at(pc)>=0 ||
    (wp4_path_requested() && wp4_path_census::site_at(pc)>=0)); }
static void wp4_native_default_sink(const Wp4NativeRecord &r,uint32_t refusal)
{
    if (wp4_path_census::site_at(uint32_t(r.pc_opcode>>32))>=0)
        ns_wp4_path_native_retired(r.regs,r.pc_opcode,r.ea,r.value,r.served,refusal);
    else ns_wp4_context_native_retired(r.regs,r.pc_opcode,r.ea,r.value,r.served,refusal);
}
Wp4NativeSink wp4_native_sink=&wp4_native_default_sink;
// The ordinary MMIO flush counter excludes allocation lifetime. Pair it with
// this observer-only epoch so exit/init reuse cannot resurrect old custody.
uint64_t wp4_native_cache_epoch;
uint64_t wp4_native_generation()
{
    const uint64_t flush=__atomic_load_n(&jit_cache_flushes,__ATOMIC_ACQUIRE);
    return wp4_native_cache_epoch>=UINT32_MAX || flush>=UINT32_MAX ? UINT64_MAX :
        (wp4_native_cache_epoch<<32)|flush;
}
// Set only by the private NS_TEST_HEX fixture, never by product configuration.
unsigned wp4_native_fixture_drop;
void wp4_native_completed(powerpc_registers *regs,uint64_t pc_opcode,
    uint32_t ea,uint32_t value,const void *served,const uint32_t *site,
    uint64_t generation,uint64_t fault_before)
{
    const uint32_t pc=uint32_t(pc_opcode>>32),opcode=uint32_t(pc_opcode);
    const bool in_cache=jit_cache_base && uintptr_t(site)>=uintptr_t(jit_cache_base) &&
        uintptr_t(site)<uintptr_t(jit_cache_end) && uintptr_t(site)+4u<=uintptr_t(jit_cache_end) && !(uintptr_t(site)&3u);
    uint32_t word=in_cache ? *site : 0;
    uint64_t now=wp4_native_generation();
    uint64_t fault_after=__atomic_load_n(&ns_wp4_native_fault_ordinal,__ATOMIC_ACQUIRE);
    if (wp4_native_fixture_drop&1u) fault_after=fault_before;
    if (wp4_native_fixture_drop&2u) word=wp4_context_native::access_word(opcode);
    if (wp4_native_fixture_drop&4u) now=generation;
    const uint32_t refusal=(in_cache ? 0u : wp4_context_native::outside_cache) |
        (wp4_path_census::site_at(pc)>=0 ? wp4_path_census::custody_refusal :
            wp4_context_native::custody_refusal)(pc,opcode,word,
        generation,now,fault_before,fault_after);
    wp4_native_sink({regs,pc_opcode,ea,value,served,site,generation,fault_before},refusal);
}
void emit_lve_element(JitCompilerState &jit, int vd, uint32_t width)
{
	ra_vr_flush_and_invalidate(jit, vd);
	const uint32_t vr_off = PPCR_VR(vd);
	if (width == 1) {
		emit_guest_ldrb(jit, RTMP1, RTMP0);
		emit32(jit, 0x12000C02); /* AND W2, W0, #15 */
		emit32(jit, 0x52000442); /* EOR W2, W2, #3  (ev_mixed::byte_element) */
		emit32(jit, 0x8B000000 | (RTMP2 << 16) | (RSTATE << 5) | RTMP2); /* ADD X2, RSTATE, X2 */
		emit32(jit, 0x39000000 | (vr_off << 10) | (RTMP2 << 5) | RTMP1); /* STRB W1, [X2, #vr_off] */
	} else if (width == 2) {
		emit_guest_ldrh_rev(jit, RTMP1, RTMP0);
		emit32(jit, 0x12000C02); /* AND W2, W0, #15 (bit 0 already 0 -> ea & 14) */
		emit32(jit, 0x521F0042); /* EOR W2, W2, #2  (2 * ev_mixed::half_element) */
		emit32(jit, 0x8B000000 | (RTMP2 << 16) | (RSTATE << 5) | RTMP2); /* ADD X2, RSTATE, X2 */
		emit32(jit, 0x79000000 | ((vr_off / 2) << 10) | (RTMP2 << 5) | RTMP1); /* STRH W1, [X2, #vr_off] */
	} else {
		emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
		emit32(jit, 0x12000C02); /* AND W2, W0, #15 (low 2 bits already 0 -> ea & 12) */
		emit32(jit, 0x8B000000 | (RTMP2 << 16) | (RSTATE << 5) | RTMP2); /* ADD X2, RSTATE, X2 */
		a64_str_w_imm(jit.emit, RTMP1, RTMP2, vr_off);
	}
}

void emit_stve_element(JitCompilerState &jit, int vs, uint32_t width)
{
	ra_vr_flush_reg(jit, vs);
	const uint32_t vr_off = PPCR_VR(vs);
	emit32(jit, 0x12000C02); /* AND W2, W0, #15 (aligned -> ea&15 / ea&14 / ea&12) */
	if (width == 1) {
		emit32(jit, 0x52000442); /* EOR W2, W2, #3  (ev_mixed::byte_element) */
		emit32(jit, 0x8B000000 | (RTMP2 << 16) | (RSTATE << 5) | RTMP2); /* ADD X2, RSTATE, X2 */
		emit32(jit, 0x39400000 | (vr_off << 10) | (RTMP2 << 5) | RTMP1); /* LDRB W1, [X2, #vr_off] */
		emit_guest_strb(jit, RTMP1, RTMP0);
		emit_arena_stlog(jit, 1, RTMP1, 0);
	} else if (width == 2) {
		emit32(jit, 0x521F0042); /* EOR W2, W2, #2  (2 * ev_mixed::half_element) */
		emit32(jit, 0x8B000000 | (RTMP2 << 16) | (RSTATE << 5) | RTMP2); /* ADD X2, RSTATE, X2 */
		emit32(jit, 0x79400000 | ((vr_off / 2) << 10) | (RTMP2 << 5) | RTMP1); /* LDRH W1, [X2, #vr_off] */
		emit32(jit, 0x5AC00400 | (RTMP1 << 5) | RTMP1); /* REV16 W1, W1 */
		emit_guest_strh(jit, RTMP1, RTMP0);
		emit_arena_stlog(jit, 2, RTMP1, 2);
	} else {
		emit32(jit, 0x8B000000 | (RTMP2 << 16) | (RSTATE << 5) | RTMP2); /* ADD X2, RSTATE, X2 */
		a64_ldr_w_imm(jit.emit, RTMP1, RTMP2, vr_off);
		emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV W1, W1 */
		emit_guest_word_store(jit, RTMP1, RTMP0);
		emit_arena_stlog(jit, 4, RTMP1, 1);
	}
}

static const uint8_t lvshift_lane_numbers[16] __attribute__((aligned(16))) = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
};

/* Build the architectural byte sequence used by lvsl/lvsr, then return it to
 * the interpreter's ev_mixed VR layout.  RTMP0 enters with the full EA. */
void emit_lvshift(JitCompilerState &jit, int vd, bool left)
{
	emit_and_imm32(jit, RTMP0, RTMP0, 15, RTMP1);
	if (!left) {
		emit_load_imm32(jit, RTMP1, 16);
		emit32(jit, 0x4B000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP0); /* SUB W0,W1,W0 */
	}
	int hD = ra_vr_store_or(jit, vd, 0);
	emit32(jit, 0x4E010C00 | (RTMP0 << 5)); /* DUP v0.16B,W0 */
	emit_load_imm64(jit, RTMP1, (uint64_t)(uintptr_t)lvshift_lane_numbers);
	emit32(jit, 0x3DC00000 | (RTMP1 << 5) | 1); /* LDR Q1,[X1] */
	emit32(jit, 0x4E208400 | (1 << 16));         /* ADD v0.16B,v0.16B,v1.16B */
	emit32(jit, 0x6E200800u | (0u << 5) | (uint32_t)hD); /* REV32.16B hD,v0 -> ev_mixed */
	ra_vr_commit_or(jit, hD, vd);
}

/* AltiVec byte/halfword permute (vmrgh/l {b,h}, vpkuhum) -- ev_mixed-aware codegen.
 * Generic: `zip` is any ARM64 three-register byte/halfword permute (ZIP1/ZIP2 for
 * the merges, UZP2.16B for the vpkuhum low-byte pack). Mechanism below.
 * The VR is stored ev_mixed: bytes reversed WITHIN each 32-bit word (see the
 * emit_load_vr note). At the byte level that is exactly REV32.16B relative to
 * natural PPC element order, so:
 *   1. REV32.16B both raw loads  -> NEON lane k now holds PPC byte element k.
 *   2. merge with ZIP1/ZIP2 -- PPC element 0 is the MSB, which after the rev is
 *      NEON's LOWEST lane, so PPC "high" merge (elements 0..7) = ZIP1 (low lanes)
 *      and PPC "low" merge (elements 8..15) = ZIP2 (high lanes). The element WIDTH
 *      (.16B vs .8H) is carried in the zip encoding passed in.
 *   3. REV32.16B the result back to ev_mixed order before STR Q.
 * Word merges (vmrghw/vmrglw) do NOT use this: word_element is identity, so they
 * are a plain ZIP{1,2}.4S with no rev (cases 140/396). Derivation verified against
 * the interpreter by the differential harness with DISTINCT operands (jit-test). */
void emit_vmrg(JitCompilerState &jit, int va, int vb, int vd, uint32_t zip)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	emit32(jit, 0x6E200800u | ((uint32_t)hA << 5) | 0u);     /* REV32.16B v0, hA */
	emit32(jit, 0x6E200800u | ((uint32_t)hB << 5) | 1u);     /* REV32.16B v1, hB */
	emit32(jit, zip | (1u << 16) | (0u << 5) | 0u);          /* ZIP1/2/UZP2 v0, v0, v1 */
	emit32(jit, 0x6E200800u | (0u << 5) | (uint32_t)hD);     /* REV32.16B hD, v0 (back to ev_mixed) */
	ra_vr_commit_or(jit, hD, vd);
}

/* Wave 2 Lead 8B (#36 census #394, Ptolemy PT_STATS exit-census methodology /
 * dadanobel, GPL-2.0 reference): native NEON lowering for whole-vector 128-bit
 * AltiVec shifts vslo (1036), vsro (1100), vsl (452), and vsr (708).
 *
 * SheepStation ev_mixed VR layout:
 *  - Q-reg .4S lanes hold {v.w[0], v.w[1], v.w[2], v.w[3]} in host-endian
 *    order (w[0] = PPC bits 0..31 MSB, w[3] = PPC bits 96..127 LSB).
 *  - PPC byte element 15 (bits 120..127, low byte of w[3]) lives at host byte
 *    offset ev_mixed::byte_element(15) = 12, i.e. NEON lane B[12].
 *  - Both interpreter paths (execute_vector_shift / execute_vector_shift_octet
 *    with SHBO) read ONLY vB.b[12]; reading V(hB).B[12] matches the interpreter
 *    bit-for-bit even when other bytes of vB are non-uniform.
 *  - Register aliasing safety: hB is read before v1 is written and hA is read
 *    before v0/hD is written, so vD==vA, vD==vB, vA==vB, vD==vA==vB are safe
 *    under both VR RA (V8..V31) and rollback NS_JIT_VR_RA=0 (v0/v1). */
alignas(16) static const uint8_t s_vec_iota16[16] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
};

static void emit_load_const_q(JitCompilerState &jit, int vd, const void *ptr)
{
	const uintptr_t addr = (uintptr_t)ptr;
	const uintptr_t pc_page = (uintptr_t)jit.emit.code_ptr & ~(uintptr_t)0xFFFu;
	const uintptr_t tgt_page = addr & ~(uintptr_t)0xFFFu;
	const int64_t page_delta = ((int64_t)tgt_page - (int64_t)pc_page) >> 12;
	if ((addr & 0xFu) == 0 && page_delta >= -(1LL << 20) && page_delta < (1LL << 20)) {
		const uint32_t imm = (uint32_t)page_delta & 0x1FFFFFu;
		const uint32_t off12 = (uint32_t)((addr & 0xFFFu) >> 4);
		emit32(jit, 0x90000000u | ((imm & 3u) << 29) | (((imm >> 2) & 0x7FFFFu) << 5) | 16u); /* ADRP x16, page */
		emit32(jit, 0x3DC00000u | (off12 << 10) | (16u << 5) | (uint32_t)vd);                /* LDR q(vd), [x16, #off] */
	} else {
		emit_load_imm64(jit, 16, (uint64_t)addr);
		emit32(jit, 0x3DC00000u | (16u << 5) | (uint32_t)vd);                                /* LDR q(vd), [x16] */
	}
}

/* vslo (is_right=false, XO=1036) / vsro (is_right=true, XO=1100):
 * Shift 128-bit vector by sh = (vB.b[12] >> 3) & 15 octets with zero fill.
 * REV32.16B normalizes ev_mixed -> PPC byte order so 1-reg TBL with index
 * iota +/- sh returns 0 for all out-of-range lanes (>= 16), then REV32 back. */
void emit_vslo_vsro(JitCompilerState &jit, int va, int vb, int vd, bool is_right)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	emit_load_const_q(jit, 2, s_vec_iota16);                             /* q2 = {0..15} */
	emit32(jit, 0x4E190400u | ((uint32_t)hB << 5) | 1u);                 /* DUP v1.16b, v(hB).b[12] */
	emit32(jit, 0x6E200800u | ((uint32_t)hA << 5) | 0u);                 /* REV32 v0.16b, v(hA).16b */
	emit32(jit, 0x4F095421u);                                            /* SHL v1.16b, v1.16b, #1 */
	emit32(jit, 0x6F0C0421u);                                            /* USHR v1.16b, v1.16b, #4 -> (b15>>3)&15 */
	emit32(jit, is_right ? 0x6E218441u : 0x4E218441u);                   /* SUB/ADD v1.16b, v2.16b, v1.16b */
	emit32(jit, 0x4E010000u);                                            /* TBL v0.16b, {v0.16b}, v1.16b */
	emit32(jit, 0x6E200800u | (0u << 5) | (uint32_t)hD);                 /* REV32 v(hD).16b, v0.16b */
	ra_vr_commit_or(jit, hD, vd);
}

/* vsl (is_right=false, XO=452) / vsr (is_right=true, XO=708):
 * Shift 128-bit vector by sh = vB.b[12] & 7 bits with zero fill.
 * Operates directly on ev_mixed .4S word lanes (no REV32 needed): EXT builds
 * the neighbor word vector ({w1,w2,w3,0} for vsl; {0,w0,w1,w2} for vsr), and
 * ARM64 USHL.4S treats signed byte shift count +/-32 (when sh==0) as shifting
 * all 32 bits out to 0, handling sh=0..7 branchlessly. */
void emit_vsl_vsr(JitCompilerState &jit, int va, int vb, int vd, bool is_right)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	emit32(jit, 0x4E190400u | ((uint32_t)hB << 5) | 2u);                 /* DUP v2.16b, v(hB).b[12] */
	emit32(jit, 0x4F0D5442u);                                            /* SHL v2.16b, v2.16b, #5 */
	emit32(jit, 0x6F0B0442u);                                            /* USHR v2.16b, v2.16b, #5 -> b15 & 7 */
	emit32(jit, 0x4F00E403u);                                            /* MOVI v3.16b, #0 */
	if (!is_right) {
		emit32(jit, 0x6E002000u | (3u << 16) | ((uint32_t)hA << 5) | 1u); /* EXT v1.16b, v(hA).16b, v3.16b, #4 */
		emit32(jit, 0x4F01E403u);                                         /* MOVI v3.16b, #32 */
		emit32(jit, 0x6E238443u);                                         /* SUB v3.16b, v2.16b, v3.16b (sh - 32) */
	} else {
		emit32(jit, 0x6E006000u | ((uint32_t)hA << 16) | (3u << 5) | 1u); /* EXT v1.16b, v3.16b, v(hA).16b, #12 */
		emit32(jit, 0x4F01E403u);                                         /* MOVI v3.16b, #32 */
		emit32(jit, 0x6E228463u);                                         /* SUB v3.16b, v3.16b, v2.16b (32 - sh) */
		emit32(jit, 0x6E20B842u);                                         /* NEG v2.16b, v2.16b (-sh) */
	}
	emit32(jit, 0x6EA24400u | ((uint32_t)hA << 5) | 0u);                 /* USHL v0.4s, v(hA).4s, v2.4s */
	emit32(jit, 0x6EA34421u);                                            /* USHL v1.4s, v1.4s, v3.4s */
	emit32(jit, 0x4EA11C00u | (0u << 5) | (uint32_t)hD);                 /* ORR v(hD).16b, v0.16b, v1.16b */
	ra_vr_commit_or(jit, hD, vd);
}

/* AltiVec saturating WORD->HALFWORD pack (vpkswss/vpkswus/vpkuwus) -- ev_mixed-aware.
 * Like emit_vpk_h2b but element sizes shift up: source words, dest halfwords.
 *   1. REV32.16B both -> NEON .4S lanes hold the correct PPC WORD values in order
 *      (word_element is identity, so no REV16 needed on input — only the in-word byte
 *      reverse REV32 undoes).
 *   2. [SU]QXTN  v2.4H, vA.4S -> vA's 4 saturated halfwords in lanes 0-3 (low half).
 *      [SU]QXTN2 v2.8H, vB.4S -> vB's 4 in lanes 4-7 (high half).
 *   3. Output is HALFWORDS -> ev_mixed store normalize = inverse of the halfword load
 *      normalize (REV32 then REV16), i.e. REV16.16B then REV32.16B.
 * Narrow encodings (.4S->.4H, size=01): SQXTN .4H=0x0E614800/.8H=0x4E614800;
 * SQXTUN .4H=0x2E612800/.8H=0x6E612800; UQXTN .4H=0x2E614800/.8H=0x6E614800. */
void emit_vpk_w2h(JitCompilerState &jit, int va, int vb, int vd, uint32_t qxtn_lo, uint32_t qxtn2_hi)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	/* NO input normalize: raw .4S lanes already hold the correct PPC word VALUES in order
	 * (word_element is identity, and NEON's little-endian .4S read cancels the ev_mixed
	 * in-word byte reverse). A REV32 here would byte-swap the words -- the bug just fixed. */
	emit32(jit, qxtn_lo  | ((uint32_t)hA << 5) | 2u); /* [SU]QXTN  v2.4H, hA.4S (vA -> low 4 halfwords) */
	emit32(jit, qxtn2_hi | ((uint32_t)hB << 5) | 2u); /* [SU]QXTN2 v2.8H, hB.4S (vB -> high 4 halfwords) */
	/* halfword-output ev_mixed store = swap adjacent halfwords within each word, values intact. */
	emit32(jit, 0x6E600800u | (2u << 5) | (uint32_t)hD);  /* REV32.8H hD, v2 */
	ra_vr_commit_or(jit, hD, vd);
}

/* AltiVec vpkpx — pack 4+4 words into 8 1-5-5-5 pixel halfwords (vA high half, vB low half).
 * Per word a, the interpreter (execute_vector_pack_pixel) builds the 16-bit pixel as
 *   ((a>>9)&0xfc00) | ((a>>6)&0x03e0) | ((a>>3)&0x001f)
 * i.e. three bit-fields from a[24:19], a[15:11], a[7:3]. NEON has no pixel-pack, so extract
 * each field with USHR.4S + AND-mask, OR them, then narrow .4S->.4H and use the word->halfword
 * pack tail (XTN vA->low, XTN2 vB->high, REV32+REV16 halfword-output ev_mixed normalize).
 * Words need no input normalize (raw .4S already = arch word). Masks materialized once (v5/v6/v7).
 * All emit32 words capstone-verified. Scratch v0-v7 (caller-saved; FP RA owns v16-v23). */
void emit_vpkpx(JitCompilerState &jit, int va, int vb, int vd)
{
	emit_load_vr(jit, 0, va); emit_load_vr(jit, 1, vb);
	emit32(jit, 0x4F072786);                 /* MOVI v6.4s, #0xfc, LSL #8  -> 0x0000fc00 */
	emit32(jit, 0x4F002467);                 /* MOVI v7.4s, #0x03, LSL #8  -> 0x00000300 */
	emit32(jit, 0x4F071407);                 /* ORR  v7.4s, #0xe0          -> 0x000003e0 */
	emit32(jit, 0x4F0007E5);                 /* MOVI v5.4s, #0x1f          -> 0x0000001f */
	/* vA (v0) -> pixels in v2 */
	emit32(jit, 0x6F370403); emit32(jit, 0x4E261C63);   /* USHR v3.4s,v0.4s,#9 ; AND v3.16b,v3,v6 */
	emit32(jit, 0x6F3A0404); emit32(jit, 0x4E271C84);   /* USHR v4.4s,v0.4s,#6 ; AND v4.16b,v4,v7 */
	emit32(jit, 0x6F3D0402); emit32(jit, 0x4E251C42);   /* USHR v2.4s,v0.4s,#3 ; AND v2.16b,v2,v5 */
	emit32(jit, 0x4EA31C42); emit32(jit, 0x4EA41C42);   /* ORR v2.16b,v2,v3 ; ORR v2.16b,v2,v4 */
	/* vB (v1) -> pixels in v0 (vA already consumed) */
	emit32(jit, 0x6F370423); emit32(jit, 0x4E261C63);   /* USHR v3.4s,v1.4s,#9 ; AND v3.16b,v3,v6 */
	emit32(jit, 0x6F3A0424); emit32(jit, 0x4E271C84);   /* USHR v4.4s,v1.4s,#6 ; AND v4.16b,v4,v7 */
	emit32(jit, 0x6F3D0420); emit32(jit, 0x4E251C00);   /* USHR v0.4s,v1.4s,#3 ; AND v0.16b,v0,v5 */
	emit32(jit, 0x4EA31C00); emit32(jit, 0x4EA41C00);   /* ORR v0.16b,v0,v3 ; ORR v0.16b,v0,v4 */
	/* combine: vA pixels -> low 4 halfwords, vB -> high 4; then ev_mixed halfword normalize */
	emit32(jit, 0x0E612842);                 /* XTN  v2.4h, v2.4s */
	emit32(jit, 0x4E612802);                 /* XTN2 v2.8h, v0.4s */
	emit32(jit, 0x6E200842); emit32(jit, 0x4E201842); /* REV32.16b v2 ; REV16.16b v2 */
	emit_store_vr(jit, 2, vd);
}

/* AltiVec vupkhpx/vupklpx — unpack 4 1-5-5-5 pixel halfwords (high or low half of vB) to 4 words.
 * Per halfword h, the interpreter (execute_vector_unpack_pixel) builds the word as
 *   ((h&0x8000)?0xff000000:0) | ((h&0x7c00)<<6) | ((h&0x03e0)<<3) | (h&0x001f)
 * NEON: REV32.8H normalize vB to natural .8H, UXTL (low/high half via `low`) the 4 selected
 * halfwords to .4S, then extract+place the 3 colour fields with AND-mask + SHL and synthesize the
 * sign-bit alpha by `SSHR((h&0x8000)<<16, 7)` (0x8000 -> bit31 -> arithmetic-shift fills
 * 0xff000000; clear -> 0). Word output needs no store normalize (raw .4S = arch word).
 * `low`=false -> vupkhpx (arch halfwords 0-3, UXTL low lanes); true -> vupklpx (4-7, UXTL2).
 * All emit32 words capstone-verified; scratch v0-v7 (caller-saved). */
void emit_vupkpx(JitCompilerState &jit, int vb, int vd, bool low)
{
	emit_load_vr(jit, 0, vb);
	emit32(jit, 0x6E600800);                 /* REV32.8H v0,v0 -> natural halfword order */
	emit32(jit, low ? 0x6F10A400 : 0x2F10A400); /* UXTL2/UXTL v0.4s, v0.8h/4h -> 4 zero-ext halfwords */
	/* masks: v4=0x8000, v5=0x1f, v6=0x7c00, v7=0x3e0 */
	emit32(jit, 0x4F042404);                 /* MOVI v4.4s, #0x80, LSL #8  -> 0x8000 */
	emit32(jit, 0x4F0007E5);                 /* MOVI v5.4s, #0x1f */
	emit32(jit, 0x4F032786);                 /* MOVI v6.4s, #0x7c, LSL #8  -> 0x7c00 */
	emit32(jit, 0x4F002467); emit32(jit, 0x4F071407); /* MOVI v7.4s,#3,LSL#8 ; ORR v7.4s,#0xe0 -> 0x3e0 */
	emit32(jit, 0x4E261C01); emit32(jit, 0x4F265421);   /* AND v1,v0,v6 ; SHL v1.4s,#6  (R field) */
	emit32(jit, 0x4E271C02); emit32(jit, 0x4F235442);   /* AND v2,v0,v7 ; SHL v2.4s,#3  (G field) */
	emit32(jit, 0x4E251C03);                       /* AND v3,v0,v5                 (B field) */
	emit32(jit, 0x4E241C00); emit32(jit, 0x4F305400); emit32(jit, 0x4F390400); /* AND v0,v0,v4 ; SHL #16 ; SSHR #7 (alpha) */
	emit32(jit, 0x4EA11C00); emit32(jit, 0x4EA21C00); emit32(jit, 0x4EA31C00); /* ORR v0,v0,v1 ; v0|=v2 ; v0|=v3 */
	emit_store_vr(jit, 0, vd);
}

/* AltiVec even/odd BYTE multiply (vmul{o,e}{u,s}b) -- ev_mixed-aware widening.
 * Two bugs the old codegen had: it emitted a non-widening MUL.8B (must widen 8x8->16),
 * and it ignored ev_mixed even/odd element selection. Fix, on REV32.16B-normalized
 * inputs (PPC byte k -> natural lane k):
 *   1. REV32.16B both loads.
 *   2. select the even (UZP1.16B, PPC bytes 0,2,..14) or odd (UZP2.16B, 1,3,..15)
 *      lane of each pair into the low 8 lanes of each operand. (UZP2 selecting the
 *      odd lane is the same mapping vpkuhum verified.)
 *   3. [SU]MULL.8H -> 8 halfword products in natural halfword order.
 *   4. REV32.8H -> ev_mixed halfword storage (half_element swaps halfwords within
 *      each 32-bit word). `mull` is UMULL.8H (0x2E20C000) or SMULL.8H (0x0E20C000),
 *      which is the file's signed widening encoding + the U bit. */
void emit_vmul_byte(JitCompilerState &jit, int va, int vb, int vd, bool odd, uint32_t mull)
{
	uint32_t uzp = odd ? 0x4E005800u : 0x4E001800u;   /* UZP2.16B : UZP1.16B */
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	emit32(jit, 0x6E200800u | ((uint32_t)hA << 5) | 0u);  /* REV32.16B v0, hA */
	emit32(jit, 0x6E200800u | ((uint32_t)hB << 5) | 1u);  /* REV32.16B v1, hB */
	emit32(jit, uzp | (0u << 16) | (0u << 5) | 0u);       /* UZP1/2.16B v0, v0, v0 -> A even/odd in low 8 */
	emit32(jit, uzp | (1u << 16) | (1u << 5) | 1u);       /* UZP1/2.16B v1, v1, v1 -> B even/odd in low 8 */
	emit32(jit, mull | (1u << 16) | (0u << 5) | 0u);      /* [SU]MULL.8H v0, v0.8B, v1.8B */
	emit32(jit, 0x6E600800u | (0u << 5) | (uint32_t)hD);  /* REV32.8H hD, v0 (ev_mixed halfword order) */
	ra_vr_commit_or(jit, hD, vd);
}

/* AltiVec even/odd HALFWORD multiply (vmul{o,e}{u,s}h) -- ev_mixed-aware widening, the
 * halfword analog of emit_vmul_byte. Source halfwords -> 32-bit word products.
 *   1. REV32.8H normalize: swaps adjacent halfwords within each word (half_element), values
 *      intact, so NEON .8H lanes hold the correct PPC halfword values in natural order.
 *   2. UZP1.8H (even, PPC elements 0,2,..) / UZP2.8H (odd, 1,3,..) -> selected halfwords in
 *      the low 4 lanes of each operand.
 *   3. [SU]MULL.4S v0, v0.4H, v1.4H -> 4 word products (16x16->32 widen).
 *   4. Output is WORDS -> NO store normalize (raw .4S already = arch word value; word_element
 *      identity, NEON little-endian read cancels the ev_mixed in-word byte reverse).
 * UZP1.8H=0x4E401800 UZP2.8H=0x4E405800; SMULL.4S=0x0E60C000 UMULL.4S=0x2E60C000. */
void emit_vmul_hword(JitCompilerState &jit, int va, int vb, int vd, bool odd, uint32_t mull)
{
	uint32_t uzp = odd ? 0x4E405800u : 0x4E401800u;   /* UZP2.8H : UZP1.8H */
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	emit32(jit, 0x6E600800u | ((uint32_t)hA << 5) | 0u);      /* REV32.8H v0, hA -> natural halfword values */
	emit32(jit, 0x6E600800u | ((uint32_t)hB << 5) | 1u);      /* REV32.8H v1, hB */
	emit32(jit, uzp | (0u << 16) | (0u << 5) | 0u);           /* UZP1/2.8H v0,v0,v0 -> A even/odd in low 4 */
	emit32(jit, uzp | (1u << 16) | (1u << 5) | 1u);           /* UZP1/2.8H v1,v1,v1 -> B even/odd in low 4 */
	emit32(jit, mull | (1u << 16) | (0u << 5) | (uint32_t)hD);/* [SU]MULL.4S hD, v0.4H, v1.4H -> 4 words */
	ra_vr_commit_or(jit, hD, vd);                             /* word output: raw store = arch */
}

/* AltiVec vmsumuhm (VA 4/38, unsigned) and vmsumshm (VA 4/40, signed):
 * pairwise halfword multiply-sum plus word addend, modulo 2^32.
 * Raw ev_mixed swaps adjacent halfwords identically in vA and vB, and pair
 * addition commutes within each 32-bit word (matching emit_vmsumshs), so no
 * REV32.8H is needed. Operates directly on allocated hA/hB/hC/hD; alias-safe
 * because hA/hB/hC are read into v3/v4 before hD is written. */
void emit_vmsumhm(JitCompilerState &jit, int va, int vb, int vc, int vd, bool is_signed)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hC = ra_vr_load_or(jit, vc, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	int hD = ra_vr_store_or(jit, vd, 3, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
	const uint32_t mull_lo = is_signed ? 0x0E60C000u : 0x2E60C000u; /* [SU]MULL  v3.4S, hA.4H, hB.4H */
	const uint32_t mull_hi = is_signed ? 0x4E60C000u : 0x6E60C000u; /* [SU]MULL2 v4.4S, hA.8H, hB.8H */
	emit32(jit, mull_lo | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | 3u);
	emit32(jit, mull_hi | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | 4u);
	emit32(jit, 0x4EA4BC63u); /* ADDP v3.4S, v3.4S, v4.4S */
	emit32(jit, 0x4EA08400u | ((uint32_t)hC << 16) | (3u << 5) | (uint32_t)hD); /* ADD hD.4S, v3.4S, hC.4S */
	ra_vr_commit_or(jit, hD, vd);
}

/* Software fallback for NS_JIT_ALTIVEC_SAT_QC=0 and non-QC ops (vctsxs/vctuxs):
 * set sticky guest VSCR[SAT] (bit 0) iff any lane in v3 is non-zero.
 * Preserves VSCR[NJ], reserved VSCR bits, and ARM64 NZCV (lazy CR0). */
static void emit_vscr_set_sat_if_v3_nonzero(JitCompilerState &jit)
{
	emit32(jit, 0x6EB0A863); /* UMAXV  s3, v3.4S */
	emit32(jit, 0x1E260060); /* FMOV   w0, s3 (RTMP0) */
	uint32_t *skip_sat = jit.emit.code_ptr;
	emit32(jit, 0x34000000 | RTMP0); /* CBZ w0, done (patched below; preserves NZCV) */
	a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_VSCR);
	emit32(jit, 0x32000021); /* ORR    w1, w1, #1 (sticky VSCR[SAT] = bit 0) */
	a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_VSCR);
	*skip_sat = 0x34000000 | ((uint32_t)(jit.emit.code_ptr - skip_sat) << 5) | RTMP0;
}

/* Saturating vector add/sub across all 12 forms (v{add,sub}{u,s}{b,h,w}s).
 * Raw VR storage permutes byte/halfword/word lanes identically across all
 * operands. Under NS_JIT_ALTIVEC_SAT_QC=1, a single [SU]Q{ADD,SUB} directly on
 * hA/hB->hD records saturation in hardware FPSR.QC; under =0, wrapping op + EOR
 * checks saturation in software (exact for all 12 signed/unsigned widths). */
void emit_vsat_addsub(JitCompilerState &jit, int va, int vb, int vd, uint32_t qop, uint32_t wop)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	if (jit_altivec_sat_qc_enabled()) {
		emit_vscr_sat_qc_arm(jit);
		emit32(jit, qop | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
		ra_vr_commit_or(jit, hD, vd);
		return;
	}
	emit32(jit, qop | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | 2u);
	emit32(jit, wop | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | 3u);
	if (hD != 2)
		emit_mov_q(jit, hD, 2);
	ra_vr_commit_or(jit, hD, vd);
	emit32(jit, 0x6E231C43u); /* EOR v3.16B, v2.16B, v3.16B */
	emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* vmhaddshs (round=false, SSHR #15) and vmhraddshs (round=true, SRSHR #15):
 * extract high product bits before adding vC, then saturate only the final
 * SQXTN/SQXTN2 result (sets FPSR.QC iff any lane clamps). Raw halfword
 * permutation is identical across all three operands and the result. */
void emit_vmhaddshs(JitCompilerState &jit, int va, int vb, int vc, int vd, bool round)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hC = ra_vr_load_or(jit, vc, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
	const bool use_qc = jit_altivec_sat_qc_enabled();
	if (use_qc)
		emit_vscr_sat_qc_arm(jit);
	emit32(jit, 0x0E60C003u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5)); /* SMULL   v3.4S, hA.4H, hB.4H */
	emit32(jit, 0x4E60C004u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5)); /* SMULL2  v4.4S, hA.8H, hB.8H */
	emit32(jit, round ? 0x4F312463u : 0x4F310463u); /* SRSHR/SSHR v3.4S, v3.4S, #15 */
	emit32(jit, round ? 0x4F312484u : 0x4F310484u); /* SRSHR/SSHR v4.4S, v4.4S, #15 */
	emit32(jit, 0x0E601063u | ((uint32_t)hC << 16)); /* SADDW   v3.4S, v3.4S, hC.4H */
	emit32(jit, 0x4E601084u | ((uint32_t)hC << 16)); /* SADDW2  v4.4S, v4.4S, hC.8H */
	if (use_qc) {
		emit32(jit, 0x0E614860u | (uint32_t)hD); /* SQXTN   hD.4H, v3.4S */
		emit32(jit, 0x4E614880u | (uint32_t)hD); /* SQXTN2  hD.8H, v4.4S */
		ra_vr_commit_or(jit, hD, vd);
		return;
	}
	emit32(jit, 0x0E614862u); /* SQXTN   v2.4H, v3.4S */
	emit32(jit, 0x4E614882u); /* SQXTN2  v2.8H, v4.4S */
	emit32(jit, 0x0E612863u); /* XTN     v3.4H, v3.4S */
	emit32(jit, 0x4E612883u); /* XTN2    v3.8H, v4.4S */
	if (hD != 2)
		emit_mov_q(jit, hD, 2);
	ra_vr_commit_or(jit, hD, vd);
	emit32(jit, 0x6E231C43u); /* EOR v3.16B, v2.16B, v3.16B */
	emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* vmsumshs (VA 4/41): each 32-bit lane sums two signed 16x16 products plus vC.w[i]
 * in exact signed 64-bit arithmetic before clamping to int32 via SQXTN/SQXTN2
 * (sets FPSR.QC iff any lane clamps). Raw ev_mixed swaps halfword pairs
 * identically in vA and vB and pair addition commutes (no REV32). */
void emit_vmsumshs(JitCompilerState &jit, int va, int vb, int vc, int vd)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hC = ra_vr_load_or(jit, vc, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
	const bool use_qc = jit_altivec_sat_qc_enabled();
	if (use_qc)
		emit_vscr_sat_qc_arm(jit);
	emit32(jit, 0x0E60C003u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5)); /* SMULL   v3.4S, hA.4H, hB.4H */
	emit32(jit, 0x4E60C004u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5)); /* SMULL2  v4.4S, hA.8H, hB.8H */
	emit32(jit, 0x4EA02863u); /* SADDLP  v3.2D, v3.4S */
	emit32(jit, 0x4EA02884u); /* SADDLP  v4.2D, v4.4S */
	emit32(jit, 0x0EA01063u | ((uint32_t)hC << 16)); /* SADDW   v3.2D, v3.2D, hC.2S */
	emit32(jit, 0x4EA01084u | ((uint32_t)hC << 16)); /* SADDW2  v4.2D, v4.2D, hC.4S */
	if (use_qc) {
		emit32(jit, 0x0EA14860u | (uint32_t)hD); /* SQXTN   hD.2S, v3.2D */
		emit32(jit, 0x4EA14880u | (uint32_t)hD); /* SQXTN2  hD.4S, v4.2D */
		ra_vr_commit_or(jit, hD, vd);
		return;
	}
	emit32(jit, 0x0EA14862u); /* SQXTN   v2.2S, v3.2D */
	emit32(jit, 0x4EA14882u); /* SQXTN2  v2.4S, v4.2D */
	emit32(jit, 0x0EA12863u); /* XTN     v3.2S, v3.2D */
	emit32(jit, 0x4EA12883u); /* XTN2    v3.4S, v4.2D */
	if (hD != 2)
		emit_mov_q(jit, hD, 2);
	ra_vr_commit_or(jit, hD, vd);
	emit32(jit, 0x6E231C43u); /* EOR v3.16B, v2.16B, v3.16B */
	emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* Saturating halfword->byte packs: vpkshss (398, SQXTN), vpkshus (270, SQXTUN),
 * vpkuhus (142, UQXTN). All three narrow instructions set ARM64 FPSR.QC on any
 * clamp. Under NS_JIT_ALTIVEC_SAT_QC=0, exact software SAT detection runs via
 * SXTL+EOR (dest_signed) or ORR+USHR #8 (unsigned dest in [0, 255]). */
void emit_vpk_h2b_sat(JitCompilerState &jit, int va, int vb, int vd, uint32_t qxtn_lo, uint32_t qxtn2_hi, bool dest_signed)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	const bool use_qc = jit_altivec_sat_qc_enabled();
	if (use_qc)
		emit_vscr_sat_qc_arm(jit);
	emit32(jit, 0x6E600800u | ((uint32_t)hA << 5) | 0u); /* REV32   v0.8H, hA.8H */
	emit32(jit, 0x6E600800u | ((uint32_t)hB << 5) | 1u); /* REV32   v1.8H, hB.8H */
	emit32(jit, qxtn_lo  | (0u << 5) | 2u);              /* [SU]QXT[U]N  v2.8B,  v0.8H */
	emit32(jit, qxtn2_hi | (1u << 5) | 2u);              /* [SU]QXT[U]N2 v2.16B, v1.8H */
	if (!use_qc) {
		if (dest_signed) {
			emit32(jit, 0x0F08A443u); /* SXTL  v3.8H, v2.8B */
			emit32(jit, 0x4F08A444u); /* SXTL2 v4.8H, v2.16B */
			emit32(jit, 0x6E201C63u); /* EOR   v3.16B, v3.16B, v0.16B */
			emit32(jit, 0x6E211C84u); /* EOR   v4.16B, v4.16B, v1.16B */
			emit32(jit, 0x4EA41C63u); /* ORR   v3.16B, v3.16B, v4.16B */
		} else {
			emit32(jit, 0x4EA11C03u); /* ORR   v3.16B, v0.16B, v1.16B */
			emit32(jit, 0x6F180463u); /* USHR  v3.8H, v3.8H, #8 */
		}
	}
	emit32(jit, 0x6E200800u | (2u << 5) | (uint32_t)hD); /* REV32   hD.16B, v2.16B */
	ra_vr_commit_or(jit, hD, vd);
	if (!use_qc)
		emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* Saturating word->halfword packs: vpkswss (462, SQXTN), vpkswus (334, SQXTUN),
 * vpkuwus (206, UQXTN). Word lanes are already natural in ev_mixed. All three
 * narrow ops set ARM64 FPSR.QC on any clamp; =0 runs exact software SAT check
 * before writing hD (preserving hA/hB on aliases). */
void emit_vpk_w2h_sat(JitCompilerState &jit, int va, int vb, int vd, uint32_t qxtn_lo, uint32_t qxtn2_hi, bool dest_signed)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	const bool use_qc = jit_altivec_sat_qc_enabled();
	if (use_qc)
		emit_vscr_sat_qc_arm(jit);
	emit32(jit, qxtn_lo  | ((uint32_t)hA << 5) | 2u); /* [SU]QXT[U]N  v2.4H, hA.4S */
	emit32(jit, qxtn2_hi | ((uint32_t)hB << 5) | 2u); /* [SU]QXT[U]N2 v2.8H, hB.4S */
	if (!use_qc) {
		if (dest_signed) {
			emit32(jit, 0x0F10A443u); /* SXTL  v3.4S, v2.4H */
			emit32(jit, 0x4F10A444u); /* SXTL2 v4.4S, v2.8H */
			emit32(jit, 0x6E201C63u | ((uint32_t)hA << 16)); /* EOR v3.16B, v3.16B, hA.16B */
			emit32(jit, 0x6E201C84u | ((uint32_t)hB << 16)); /* EOR v4.16B, v4.16B, hB.16B */
			emit32(jit, 0x4EA41C63u); /* ORR v3.16B, v3.16B, v4.16B */
		} else {
			emit32(jit, 0x4EA01C03u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5)); /* ORR v3, hA, hB */
			emit32(jit, 0x6F300463u); /* USHR v3.4S, v3.4S, #16 */
		}
	}
	emit32(jit, 0x6E600800u | (2u << 5) | (uint32_t)hD); /* REV32   hD.8H, v2.8H */
	ra_vr_commit_or(jit, hD, vd);
	if (!use_qc)
		emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* vsum4shs (VX 4/1608): each 32-bit lane sums two signed halfwords of vA plus
 * signed word vB.w[i], clamping to int32 via SQADD.4S (sets FPSR.QC on clamp). */
void emit_vsum4shs(JitCompilerState &jit, int va, int vb, int vd)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	const bool use_qc = jit_altivec_sat_qc_enabled();
	if (use_qc) {
		emit_vscr_sat_qc_arm(jit);
		emit32(jit, 0x4E602800u | ((uint32_t)hA << 5) | 0u); /* SADDLP v0.4S, hA.8H */
		emit32(jit, 0x4EA00C00u | ((uint32_t)hB << 16) | (0u << 5) | (uint32_t)hD); /* SQADD hD.4S, v0.4S, hB.4S */
		ra_vr_commit_or(jit, hD, vd);
		return;
	}
	emit32(jit, 0x4E602800u | ((uint32_t)hA << 5) | 0u); /* SADDLP v0.4S, hA.8H */
	emit32(jit, 0x4EA00C02u | ((uint32_t)hB << 16) | (0u << 5)); /* SQADD v2.4S, v0.4S, hB.4S */
	emit32(jit, 0x4EA08403u | ((uint32_t)hB << 16) | (0u << 5)); /* ADD   v3.4S, v0.4S, hB.4S */
	if (hD != 2)
		emit_mov_q(jit, hD, 2);
	ra_vr_commit_or(jit, hD, vd);
	emit32(jit, 0x6E231C43u); /* EOR v3.16B, v2.16B, v3.16B */
	emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* vsum2sws (VX 4/1672): vD = {0, sat32(vA.w[0]+vA.w[1]+vB.w[1]), 0,
 * sat32(vA.w[2]+vA.w[3]+vB.w[3])}. Accumulates in signed 64-bit so intermediate
 * cancellation never falsely saturates; SQXTN.2S sets FPSR.QC iff either lane
 * clamps (under =0, detects SAT via SXTL.2D+EOR). */
void emit_vsum2sws(JitCompilerState &jit, int va, int vb, int vd)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	const bool use_qc = jit_altivec_sat_qc_enabled();
	if (use_qc)
		emit_vscr_sat_qc_arm(jit);
	emit32(jit, 0x4EA02803u | ((uint32_t)hA << 5)); /* SADDLP  v3.2D, hA.4S */
	emit32(jit, 0x4E805801u | ((uint32_t)hB << 16) | ((uint32_t)hB << 5)); /* UZP2 v1.4S, hB.4S, hB.4S */
	emit32(jit, 0x0EA11063u); /* SADDW   v3.2D, v3.2D, v1.2S */
	emit32(jit, 0x0EA14862u); /* SQXTN   v2.2S, v3.2D */
	if (!use_qc) {
		emit32(jit, 0x0F20A444u); /* SXTL v4.2D, v2.2S */
		emit32(jit, 0x6E231C83u); /* EOR  v3.16B, v4.16B, v3.16B */
	}
	emit32(jit, 0x4F000400u); /* MOVI    v0.4S, #0 */
	emit32(jit, 0x4E823800u | (uint32_t)hD); /* ZIP1 hD.4S, v0.4S, v2.4S */
	ra_vr_commit_or(jit, hD, vd);
	if (!use_qc)
		emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* vsum4ubs (VX 4/1544, is_signed=false) and vsum4sbs (VX 4/1800, is_signed=true):
 * Each 32-bit lane sums the four bytes of vA.w[i] (commutative within each word,
 * so no REV32 needed under ev_mixed) plus word vB.w[i], saturating via UQADD.4S
 * or SQADD.4S (both set ARM64 FPSR.QC iff any lane clamps). */
void emit_vsum4bs(JitCompilerState &jit, int va, int vb, int vd, bool is_signed)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	const uint32_t addlp_b = is_signed ? 0x4E202800u : 0x6E202800u; /* [SU]ADDLP v0.8H, hA.16B */
	const uint32_t addlp_h = is_signed ? 0x4E602800u : 0x6E602800u; /* [SU]ADDLP v0.4S, v0.8H */
	const uint32_t qadd_s  = is_signed ? 0x4EA00C00u : 0x6EA00C00u; /* [SU]QADD  .4S */
	const bool use_qc = jit_altivec_sat_qc_enabled();
	if (use_qc) {
		emit_vscr_sat_qc_arm(jit);
		emit32(jit, addlp_b | ((uint32_t)hA << 5) | 0u);
		emit32(jit, addlp_h);
		emit32(jit, qadd_s | ((uint32_t)hB << 16) | (0u << 5) | (uint32_t)hD);
		ra_vr_commit_or(jit, hD, vd);
		return;
	}
	emit32(jit, addlp_b | ((uint32_t)hA << 5) | 0u);
	emit32(jit, addlp_h);
	emit32(jit, qadd_s | ((uint32_t)hB << 16) | (0u << 5) | 2u);
	emit32(jit, 0x4EA08403u | ((uint32_t)hB << 16) | (0u << 5)); /* ADD v3.4S, v0.4S, hB.4S */
	if (hD != 2)
		emit_mov_q(jit, hD, 2);
	ra_vr_commit_or(jit, hD, vd);
	emit32(jit, 0x6E231C43u); /* EOR v3.16B, v2.16B, v3.16B */
	emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* #3239 Phase 2A: vsumsws vD, vA, vB (VX 4/1928, ALTIVECPEM Rev. 3 p. 6-166).
 * Uses exact 64-bit GPR accumulation (not NEON saturating ops, so updates
 * PPCR_VSCR[SAT] directly on the cold overflow branch; alias-safe via RA). */
void emit_vsumsws(JitCompilerState &jit, int va, int vb, int vd)
{
	int hA = ra_vr_load_or(jit, va, 0);
	int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
	emit32(jit, 0x4EA02800u | ((uint32_t)hA << 5) | 0u); /* SADDLP v0.2D, hA.4S */
	emit32(jit, 0x5EF1B800u);                            /* ADDP   d0, v0.2D */
	emit32(jit, 0x9E660000u);                            /* FMOV   x0, d0 (RTMP0) */
	emit32(jit, 0x4E1C2C01u | ((uint32_t)hB << 5));      /* SMOV   x1, hB.S[3] */
	emit32(jit, 0x8B010000u);                            /* ADD    x0, x0, x1 */
	emit32(jit, 0x93407C01u);                            /* SXTW   x1, w0 */
	emit32(jit, 0xCA010001u);                            /* EOR    x1, x0, x1 */
	uint32_t *skip_sat = jit.emit.code_ptr;
	emit32(jit, 0xB4000000u | RTMP1); /* CBZ x1, store (patched below; preserves NZCV) */
	emit32(jit, 0x937FFC01u); /* ASR    x1, x0, #63 */
	emit32(jit, 0x52007820u); /* EOR    w0, w1, #0x7fffffff (INT32_MAX / INT32_MIN) */
	a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_VSCR);
	emit32(jit, 0x32000021u); /* ORR    w1, w1, #1 (sticky VSCR[SAT] = bit 0) */
	a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_VSCR);
	*skip_sat = 0xB4000000u | ((uint32_t)(jit.emit.code_ptr - skip_sat) << 5) | RTMP1;
	emit32(jit, 0x4F000400u | (uint32_t)hD); /* MOVI   hD.4S, #0 (words 0..2 = 0) */
	emit32(jit, 0x4E1C1C00u | (uint32_t)hD); /* INS    hD.S[3], w0 (word 3 = clamped sum) */
	ra_vr_commit_or(jit, hD, vd);
}

/* ALTIVECPEM Rev. 3 s3.2.3 requires AltiVec FP arithmetic/casts to use
 * round-to-nearest-even regardless of FPSCR[RN] (informed by ibraud/SheepRazor
 * by Isaac Braud, c6634928 / 0d9adb67, Tier 2 GPL-2.0-or-later, and
 * alollini/ShapeShiftShaver tools/probe/gen_cases.py vec_round Tier 1/2
 * oracle confirmation). Local adaptation: branch past MRS/MSR FPCR when
 * (FPSCR[RN] & 3) == 0, using AND+CBZ so live lazy CR0 (NZCV) and caller
 * GPRs remain untouched. */
static void emit_vfp_rne_enter(JitCompilerState &jit)
{
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_FPSCR);
	emit32(jit, 0x12000400u | (RTMP0 << 5) | RTMP0);                    /* AND W0, W0, #3 */
	uint32_t *skip = jit.emit.code_ptr;
	emit32(jit, 0);                                                     /* CBZ W0, skip */
	emit32(jit, 0xD53B4400u | RTMP1);                                   /* MRS X1, FPCR */
	emit32(jit, 0x9268F400u | (RTMP1 << 5) | RTMP1);                    /* AND X1, X1, #0xffffffffff3fffff (RMode=0) */
	emit32(jit, 0xD51B4400u | RTMP1);                                   /* MSR FPCR, X1 */
	*skip = 0x34000000u | (((uint32_t)(jit.emit.code_ptr - skip) & 0x7FFFFu) << 5) | RTMP0;
}

static void emit_vfp_rne_leave(JitCompilerState &jit)
{
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_FPSCR);
	emit32(jit, 0x12000400u | (RTMP0 << 5) | RTMP2);                    /* AND W2, W0, #3 */
	uint32_t *skip = jit.emit.code_ptr;
	emit32(jit, 0);                                                     /* CBZ W2, skip */
	emit32(jit, 0x0B000000u | (RTMP2 << 16) | (RTMP2 << 5) | RTMP2);    /* ADD W2, W2, W2 */
	a64_movz(jit.emit, RTMP1, 0x009Cu, 0);                                   /* MOVZ W1, #0x9C */
	emit32(jit, 0x1AC02400u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP2);    /* LSRV W2, W1, W2 */
	emit32(jit, 0xD53B4400u | RTMP1);                                   /* MRS X1, FPCR */
	emit32(jit, 0xB36A0400u | (RTMP2 << 5) | RTMP1);                    /* BFI X1, X2, #22, #2 */
	emit32(jit, 0xD51B4400u | RTMP1);                                   /* MSR FPCR, X1 */
	*skip = 0x34000000u | (((uint32_t)(jit.emit.code_ptr - skip) & 0x7FFFFu) << 5) | RTMP2;
}

/* #3239 Phase 2C: vcfsx/vcfux vD, vB, UIMM (VX 4/842 and 4/778, ALTIVECPEM
 * Rev. 3 pp. 6-49..6-50).
 *
 * WHY (technical): Converts 4 signed (vcfsx) or unsigned (vcfux) 32-bit words
 * in vB to nearest-even binary32 floats and divides by 2^UIMM (uimm in 0..31).
 * AArch64 NEON SCVTF/UCVTF.4S (without #fbits when uimm==0, fixed-point with
 * #uimm when uimm in 1..31; immh:immb = 64 - uimm) matches this 1:1. Every
 * nonzero result is normal (magnitude >= 2^-31 >> 2^-126), so VSCR[NJ] has no
 * effect and VSCR[SAT]/CR/NZCV are untouched.  Alias-safe (vD == vB).
 * WHY (plain): vcfsx (~5.33M hits) + vcfux (~59K hits) were the #2 hottest
 * remaining AltiVec fallback family on Photoshop 7.0.1.
 *
 * Encodings verified with Apple clang/objdump. Scratch v0. */
void emit_vcvt_fixed_to_fp(JitCompilerState &jit, uint32_t uimm, int vb, int vd, bool is_signed)
{
	int hB = ra_vr_load_or(jit, vb, 0);
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hB));
	emit_vfp_rne_enter(jit);
	if (uimm == 0u) {
		emit32(jit, (is_signed ? 0x4E21D800u : 0x6E21D800u) | ((uint32_t)hB << 5) | (uint32_t)hD); /* [SU]CVTF hD.4S, hB.4S */
	} else {
		const uint32_t imm = (64u - uimm) << 16;
		emit32(jit, (is_signed ? 0x4F00E400u : 0x6F00E400u) | imm | ((uint32_t)hB << 5) | (uint32_t)hD); /* [SU]CVTF hD.4S, hB.4S, #uimm */
	}
	emit_vfp_rne_leave(jit);
	if (jit_vr_ra_enabled())
		ra_vr_nj_clean_mask |= ra_vec_pin_bit(hD);
	ra_vr_commit_or(jit, hD, vd);
}

/* #3239 Phase 2C: vctsxs/vctuxs vD, vB, UIMM (VX 4/970 and 4/906, ALTIVECPEM
 * Rev. 3 pp. 6-65..6-66, #3101).
 *
 * WHY (technical): Multiplies each binary32 lane of vB by 2^UIMM (uimm in
 * 0..31), truncates toward zero, and clamps to [INT32_MIN, INT32_MAX] (vctsxs)
 * or [0, UINT32_MAX] (vctuxs), returning 0 without setting SAT for NaN, and
 * setting sticky VSCR[SAT] (bit 0 at PPCR_VSCR=1304) iff any non-NaN lane
 * clamps (including +-Inf, and negative values <= -2^-uimm for vctuxs, while
 * (-2^-uimm, 0) truncates to 0 without clamping).  AArch64 NEON FCVTZS/FCVTZU
 * (plain when uimm==0, fixed-point #uimm when uimm in 1..31) produces the exact
 * clamped 32-bit integer lane values for all binary32 inputs (including NaN->0
 * and large finites at uimm=31).  Exact saturation is detected on the original
 * float input v0 via exact power-of-two float thresholds:
 *   vctsxs: (x >= +2^(31-uimm)) || (-2^(31-uimm) > x)
 *   vctuxs: (x >= +2^(32-uimm)) || (-2^(-uimm) >= x)
 * NaN evaluates false on both FCMGE/FCMGT predicates.  Testing via ORR + UMAXV
 * + FMOV + CBZ avoids touching ARM64 NZCV (preserving lazy CR0) and avoids
 * reading/relying on host FPSR flags (which FCVTZ/FCM* may set).  vB loads
 * before vD stores (alias-safe).
 * WHY (plain): vctsxs (~1.55M hits) was the #4 remaining AltiVec fallback on
 * Photoshop 7.0.1; lowering both forms natively removes those bridge calls
 * while preserving exact saturation and sticky VSCR[SAT].
 *
 * Encodings verified with Apple clang/objdump. Scratch v0-v3, RTMP0/RTMP1. */
void emit_vcvt_fp_to_fixed(JitCompilerState &jit, uint32_t uimm, int vb, int vd, bool is_signed)
{
	/* FCVTZS/FCVTZU do not set FPSR.QC (they set FPSR.IOC, which also fires on
	 * NaN, whereas AltiVec vctsxs/vctuxs must not set SAT for NaN). Keep the
	 * exact float threshold check while operating directly on allocated VRs. */
	int hB = ra_vr_load_or(jit, vb, 0);
	int hD = ra_vr_store_or(jit, vd, 1, ra_vec_pin_bit(hB));
	const int dst = (hD == hB) ? 1 : hD;
	if (uimm == 0u) {
		emit32(jit, (is_signed ? 0x4EA1B800u : 0x6EA1B800u) | ((uint32_t)hB << 5) | (uint32_t)dst); /* FCVTZ[SU] dst.4S, hB.4S */
	} else {
		const uint32_t imm = (64u - uimm) << 16;
		emit32(jit, (is_signed ? 0x4F00FC00u : 0x6F00FC00u) | imm | ((uint32_t)hB << 5) | (uint32_t)dst); /* FCVTZ[SU] dst.4S, hB.4S, #uimm */
	}
	if (is_signed) {
		const uint32_t hi_bits = (158u - uimm) << 23; /* +2^(31 - uimm) */
		emit_load_imm32(jit, RTMP0, (int32_t)hi_bits);
		emit32(jit, 0x4E040C02u); /* DUP   v2.4S, w0 (+2^(31 - uimm)) */
		emit32(jit, 0x6E22E403u | ((uint32_t)hB << 5)); /* FCMGE v3.4S, hB.4S, v2.4S (x >= hi) */
		emit32(jit, 0x6EA0F842u); /* FNEG  v2.4S, v2.4S (-2^(31 - uimm)) */
		emit32(jit, 0x6EA0E442u | ((uint32_t)hB << 16)); /* FCMGT v2.4S, v2.4S, hB.4S (lo > x) */
	} else {
		const uint32_t hi_bits = (159u - uimm) << 23; /* +2^(32 - uimm) */
		const uint32_t lo_bits = 0x80000000u | ((127u - uimm) << 23); /* -2^(-uimm) */
		emit_load_imm32(jit, RTMP0, (int32_t)hi_bits);
		emit32(jit, 0x4E040C02u); /* DUP   v2.4S, w0 (+2^(32 - uimm)) */
		emit32(jit, 0x6E22E403u | ((uint32_t)hB << 5)); /* FCMGE v3.4S, hB.4S, v2.4S (x >= hi) */
		emit_load_imm32(jit, RTMP0, (int32_t)lo_bits);
		emit32(jit, 0x4E040C02u); /* DUP   v2.4S, w0 (-2^(-uimm)) */
		emit32(jit, 0x6E20E442u | ((uint32_t)hB << 16)); /* FCMGE v2.4S, v2.4S, hB.4S (lo >= x) */
	}
	if (dst != hD)
		emit_mov_q(jit, hD, dst);
	ra_vr_commit_or(jit, hD, vd);
	emit32(jit, 0x4EA21C63u); /* ORR   v3.16B, v3.16B, v2.16B */
	emit_vscr_set_sat_if_v3_nonzero(jit);
}

/* #3239 Phase 2D: branchless binary32 denormal flush for VSCR[NJ]=1
 * (ALTIVECPEM Rev. 3 §3.2.1.2).
 *
 * WHY (technical): When VSCR[NJ] (bit 16 of PPCR_VSCR) is set, denormal
 * binary32 operands (and results for arithmetic ops) flush to same-sign zero
 * without modifying host FPCR.  Shifting left by 1 strips the sign bit;
 * lanes with biased exponent == 0 satisfy (0x01000000 > (bits << 1)), so
 * clearing bits 0..30 via USHR #1 + BIC flushes +-denormal to +-0 while
 * leaving +-0, normals, +-Inf, and QNaN/SNaN bit-exact.
 * WHY (plain): Avoids expensive/serializing MSR FPCR writes while keeping
 * Non-Java denormal handling bit-identical to vscr_nj_flush_denormal().
 *
 * Encodings verified with Apple clang/objdump. vmask01 holds 0x01000000. */
static void emit_vfp_nj_flush(JitCompilerState &jit, int vreg, int vmask01, int vtmp)
{
	emit32(jit, 0x4F215400u | ((uint32_t)vreg << 5) | (uint32_t)vtmp);                  /* SHL   vtmp.4S, vreg.4S, #1 */
	emit32(jit, 0x6EA03400u | ((uint32_t)vtmp << 16) | ((uint32_t)vmask01 << 5) | (uint32_t)vtmp); /* CMHI  vtmp.4S, vmask01.4S, vtmp.4S */
	emit32(jit, 0x6F3F0400u | ((uint32_t)vtmp << 5) | (uint32_t)vtmp);                  /* USHR  vtmp.4S, vtmp.4S, #1 */
	emit32(jit, 0x4E601C00u | ((uint32_t)vtmp << 16) | ((uint32_t)vreg << 5) | (uint32_t)vreg);    /* BIC   vreg.16B, vreg.16B, vtmp.16B */
}

/* #3239 Phase 2D: binary vector-FP ops (vaddfp 4/10, vsubfp 4/74, vmaxfp
 * 4/1034, vminfp 4/1098, vcmpgefp 4/454, vcmpgtfp 4/710).
 *
 * WHY (technical): Preserves exact ALTIVECPEM Rev. 3 semantics:
 *   1. VSCR[NJ] (bit 16 at PPCR_VSCR=1304) flushes denormal inputs before the
 *      op (and flushes denormal results after FADD/FSUB; vmaxfp/vminfp/vcmpgefp
 *      flush inputs only).  TBZ preserves ARM64 NZCV (lazy CR0).
 *   2. Exact NaN precedence A -> B with quietening (|= 0x00400000) and payload/
 *      sign preservation via branchless FCMEQ + ORR + BSL (overrides ARMv8-A's
 *      SNaN-over-QNaN rule and does not depend on FPCR.DN).  Non-NaN invalid
 *      ops (e.g. Inf - Inf) keep ARMv8-A's default positive QNaN 0x7fc00000.
 *   3. Signed zeros match natively on FADD/FSUB/FMAX/FMIN/FCMGE.
 *   4. Avoids reading/relying on host FPSR flags; alias-safe (loads vA/vB
 *      before storing vD).
 * WHY (plain): vsubfp (4.77M), vmaxfp (1.14M), vminfp (1.13M), vaddfp (450K),
 * and vcmpgefp (12K) accounted for ~7.5M Photoshop 7.0.1 AltiVec fallbacks.
 *
 * Encodings verified with Apple clang/objdump. Scratch v0-v6, RTMP0. */
/* #36: Out-of-line cold tails for AltiVec FP fast path (NS_JIT_ALTIVEC_FP_FAST=1).
 *
 * Hot path keeps VSCR hoisted in W15 (RSHADOW_VSCR) once per block, executes
 * NEON FP ops directly on allocated V16..V31 registers, guards IEEE-754 NaN
 * precedence via output FCMEQ + UMINV + FMOV + CBZ (zero serial latency on hD,
 * preserves ARM64 NZCV / lazy CR0), and routes VSCR[NJ]==1 and NaN cases to
 * per-block cold tails emitted after the block epilogue.
 *
 * Invariants:
 *  - On aliased ops (hD == hA|hB|hC), hot/NJ arithmetic writes scratch v3 so
 *    original hA/hB/hC remain intact for cold NaN A->B->C precedence selection.
 *  - cold_nj never mutates cached hA/hB/hC in place (flushes into scratch v0..v2
 *    only for inputs not already tracked in ra_vr_nj_clean_mask).
 *  - TBNZ W15,#16 reach (+/-32 KiB) is bounded both by vfp_cold_can_emit() per
 *    op and by the block-split guard in ppc_jit_aarch64_compile(). */
enum VfpColdKind : uint8_t {
	VFP_COLD_FUSED  = 0,
	VFP_COLD_BINARY = 1,
	VFP_COLD_RSQRTE = 2,
	VFP_COLD_REFP   = 3,
};

struct VfpColdEntry {
	VfpColdKind kind;
	uint8_t hA, hB, hC, hD;
	uint8_t res_reg;
	uint8_t clean_mask;
	bool    neg_sub;
	bool    flush_result;
	bool    nan_fixup;
	bool    aliased;
	uint32_t op_base;
	uint32_t *nj_branch;
	uint32_t *nan_branch;
	uint32_t *resume_pc;
};

static constexpr int VFP_COLD_MAX = 192;
static VfpColdEntry s_vfp_cold[VFP_COLD_MAX];
int          s_vfp_cold_count = 0;
size_t       s_vfp_cold_est_bytes = 0;
bool         s_vfp_cold_active = false;
uint32_t    *s_vfp_cold_first_tbz = NULL;
bool s_test_seq_nj_reach = false;

/* GO #4: VSCR.NJ==0 block specialization + sink-only deferred NaN replay state.
 * Compile-time VSCR[NJ] gate + 1-shot runtime deopt prevent pathological
 * cold_nj1 interpreter fallback storms on NJ==1 AltiVec workloads (such as
 * Apple's Velocity Engine MP3 encoder in iTunes 2.0.4, #36): blocks compiled
 * while VSCR[NJ]==1 emit Wave 1's native NS_JIT_ALTIVEC_FP_FAST=1 path
 * directly, and any block first compiled under NJ==0 that is later entered
 * under NJ==1 deopts once, invalidates itself, and recompiles natively. */
static constexpr uint32_t VFP_SPEC_DEOPT_CAP = 1024u;
static constexpr uint32_t VFP_SPEC_DEOPT_MASK = VFP_SPEC_DEOPT_CAP - 1u;
static uint32_t s_vfp_spec_deopt_pcs[VFP_SPEC_DEOPT_CAP];
static uint32_t s_vfp_spec_deopt_entries = 0;
static bool     s_vfp_spec_deopt_overflow = false;
uint64_t s_vfp_spec_deopt_count = 0;

void vfp_spec_deopt_reset(void)
{
	memset(s_vfp_spec_deopt_pcs, 0, sizeof(s_vfp_spec_deopt_pcs));
	s_vfp_spec_deopt_entries = 0;
	s_vfp_spec_deopt_overflow = false;
}



bool vfp_spec_pc_is_deopted(uint32_t pc)
{
	if (s_vfp_spec_deopt_overflow)
		return true;
	if (s_vfp_spec_deopt_entries == 0u)
		return false;
	const uint32_t key = pc | 1u;
	uint32_t slot = ((pc >> 2) * 2654435761u) & VFP_SPEC_DEOPT_MASK;
	for (uint32_t i = 0; i < VFP_SPEC_DEOPT_CAP; ++i) {
		const uint32_t cur = s_vfp_spec_deopt_pcs[slot];
		if (cur == 0u)
			return false;
		if (cur == key)
			return true;
		slot = (slot + 1u) & VFP_SPEC_DEOPT_MASK;
	}
	return false;
}

static void vfp_spec_mark_deopted(uint32_t pc)
{
	if (s_vfp_spec_deopt_overflow)
		return;
	const uint32_t key = pc | 1u;
	uint32_t slot = ((pc >> 2) * 2654435761u) & VFP_SPEC_DEOPT_MASK;
	for (uint32_t i = 0; i < VFP_SPEC_DEOPT_CAP; ++i) {
		const uint32_t cur = s_vfp_spec_deopt_pcs[slot];
		if (cur == key)
			return;
		if (cur == 0u) {
			if (s_vfp_spec_deopt_entries >= (VFP_SPEC_DEOPT_CAP * 3u) / 4u) {
				s_vfp_spec_deopt_overflow = true;
				return;
			}
			s_vfp_spec_deopt_pcs[slot] = key;
			++s_vfp_spec_deopt_entries;
			return;
		}
		slot = (slot + 1u) & VFP_SPEC_DEOPT_MASK;
	}
	s_vfp_spec_deopt_overflow = true;
}

/* 1-shot runtime deopt called from cold_nj1 before emit_inline_interp_call():
 * records pc in s_vfp_spec_deopt_pcs and invalidates [pc, pc+4) so the next
 * execution recompiles without NJ==0 specialization (using Wave 1's fast
 * native NS_JIT_ALTIVEC_FP_FAST=1 path).  Safe while executing inside cold_nj1
 * because ppc_jit_aarch64_invalidate_range only unlinks jit_bc_table and
 * reverts chain sites (never overwrites cold_nj1) and restores W->X before
 * returning. */
extern "C" void ns_jit_vfp_spec_deopt_pc(uint32_t pc)
{
	vfp_spec_mark_deopted(pc);
	const uint64_t total = ++s_vfp_spec_deopt_count;
	if (total <= 16u) {
		fprintf(stderr, "[JIT-VFP-SPEC] nj1_deopt pc=%08x total=%llu\n",
		        pc, (unsigned long long)total);
	}
	ppc_jit_aarch64_invalidate_range(pc, pc + 4u);
}

VfpNj1ColdState s_vfp_nj1_cold = {};

enum VfpSpecOpKind : uint8_t {
	VFP_SPEC_VMADDFP  = 0,
	VFP_SPEC_VNMSUBFP = 1,
	VFP_SPEC_BINARY   = 2,
};
struct VfpSpecOp {
	VfpSpecOpKind kind;
	uint8_t hA, hB, hC, hD;
	uint32_t op_base;
};
struct VfpSpecSnap {
	uint8_t host_reg;
	uint8_t ppc_vr;
	int8_t  snap_reg; /* >=0: spare host VR; -1: clean reload from [RSTATE, PPCR_VR(ppc_vr)] */
};
struct VfpSpecReplayEntry {
	uint32_t *nan_cbz;
	uint32_t *resume_pc;
	int snap_start;
	int snap_count;
	int op_start;
	int op_count;
};
static constexpr int    VFP_SPEC_OP_MAX = 256;
static constexpr int    VFP_SPEC_SNAP_MAX = 128;
static constexpr int    VFP_SPEC_REPLAY_MAX = 64;
static constexpr int    VFP_SPEC_SEG_MAX_OPS = 24;
static constexpr size_t VFP_SPEC_OP_COLD_BYTES = 96u;

static VfpSpecOp          s_vfp_spec_ops[VFP_SPEC_OP_MAX];
int                s_vfp_spec_op_count = 0;
static VfpSpecSnap        s_vfp_spec_snaps[VFP_SPEC_SNAP_MAX];
int                s_vfp_spec_snap_count = 0;
static VfpSpecReplayEntry s_vfp_spec_replays[VFP_SPEC_REPLAY_MAX];
int                s_vfp_spec_replay_count = 0;
size_t             s_vfp_spec_replay_est_bytes = 0;
uint32_t           s_vfp_spec_nan_roots_mask = 0;
uint32_t           s_vfp_spec_written_mask = 0;
uint32_t           s_vfp_spec_snap_mask = 0;
uint32_t           s_vfp_spec_pre_dirty_mask = 0;
uint32_t           s_vfp_spec_sl_written_host_mask = 0;
int                s_vfp_spec_cur_op_start = 0;
int                s_vfp_spec_cur_snap_start = 0;





static inline bool vfp_cold_can_emit(JitCompilerState &jit, size_t est_bytes) {
	if (!s_vfp_cold_active || !s_vscr_hoisted || s_vfp_cold_count >= VFP_COLD_MAX)
		return false;
	const size_t xl_pending =
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		xl_cold_pending_bytes();
#else
		0u;
#endif
	const size_t fp_ni_pending =
#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
		fp_ni_cold_pending_bytes();
#else
		0u;
#endif
	const size_t hot_span = s_vfp_cold_first_tbz
		? (size_t)((uintptr_t)jit.emit.code_ptr - (uintptr_t)s_vfp_cold_first_tbz) : 0u;
	return (hot_span + fp_ni_pending + vfp_nj1_cold_pending_bytes() + xl_pending + s_vfp_cold_est_bytes + est_bytes + 512u) < 30720u;
}

/* Returns true iff op can execute inside an open GO #4 deferred-NaN VFP segment
 * without triggering a sink check: the 6 NaN-propagating VFP ops plus pure
 * GPR-only non-memory non-branch ALU ops (ppc_op_cr_scan).  Every memory load/
 * store (including stvx), branch, non-propagating sink (vcmp*fp, vsel, vct*s),
 * vperm/vor/int-vec, scalar FP, and mtvscr/mfvscr flushes NaN checks first. */

void emit_vfp_spec_flush_nan(JitCompilerState &jit)
{
	if (s_vfp_spec_unfixed_mask == 0)
		return;
	const int op_count = s_vfp_spec_op_count - s_vfp_spec_cur_op_start;
	const int snap_count = s_vfp_spec_snap_count - s_vfp_spec_cur_snap_start;
	assert(op_count > 0);
	assert(s_vfp_spec_nan_roots_mask != 0);
	assert(s_vfp_spec_replay_count < VFP_SPEC_REPLAY_MAX);

	/* Accumulate FCMEQ across all unpropagated NaN root VRs via AND.16B into v4,
	 * then UMINV + FMOV W16 + CBZ W16, cold_replay (preserves NZCV and RTMP0..3). */
	uint32_t roots = s_vfp_spec_nan_roots_mask;
	bool first = true;
	while (roots) {
		const int h = __builtin_ctz(roots);
		roots &= roots - 1u;
		if (first) {
			emit32(jit, 0x4E20E400u | ((uint32_t)h << 16) | ((uint32_t)h << 5) | 4u); /* FCMEQ v4.4S, h, h */
			first = false;
		} else {
			emit32(jit, 0x4E20E400u | ((uint32_t)h << 16) | ((uint32_t)h << 5) | 0u); /* FCMEQ v0.4S, h, h */
			emit32(jit, 0x4E201C00u | (0u << 16) | (4u << 5) | 4u);                   /* AND v4.16B, v4, v0 */
		}
	}
	emit32(jit, 0x6EB1A884u); /* UMINV s4, v4.4S */
	emit32(jit, 0x1E260090u); /* FMOV  w16, s4 */
	uint32_t *nan_cbz = jit.emit.code_ptr;
	emit32(jit, 0x34000010u); /* CBZ w16, cold_replay */

	VfpSpecReplayEntry &re = s_vfp_spec_replays[s_vfp_spec_replay_count++];
	re.nan_cbz = nan_cbz;
	re.resume_pc = jit.emit.code_ptr;
	re.snap_start = s_vfp_spec_cur_snap_start;
	re.snap_count = snap_count;
	re.op_start = s_vfp_spec_cur_op_start;
	re.op_count = op_count;
	s_vfp_spec_replay_est_bytes += VFP_SPEC_REPLAY_OVERHEAD_BYTES + (size_t)snap_count * 4u;

	s_vfp_spec_unfixed_mask = 0;
	s_vfp_spec_nan_roots_mask = 0;
	s_vfp_spec_live_in_mask = 0;
	s_vfp_spec_written_mask = 0;
	s_vfp_spec_snap_mask = 0;
	s_vfp_spec_snap_pool_mask = 0;
	s_vfp_spec_pre_dirty_mask = 0;
	s_vfp_spec_cur_op_start = s_vfp_spec_op_count;
	s_vfp_spec_cur_snap_start = s_vfp_spec_snap_count;
}

static bool vfp_spec_ensure_live_in_snapshot(JitCompilerState &jit, int hD, int vd, uint32_t operand_host_mask)
{
	const uint32_t hbit = 1u << (uint32_t)hD;
	if (!(s_vfp_spec_live_in_mask & hbit) || (s_vfp_spec_snap_mask & hbit))
		return true;
	if (s_vfp_spec_snap_count >= VFP_SPEC_SNAP_MAX)
		return false;
	if (!(s_vfp_spec_pre_dirty_mask & hbit)) {
		/* Clean in RSTATE before segment began: cold_replay reloads [RSTATE, PPCR_VR(vd)]. */
		VfpSpecSnap &sn = s_vfp_spec_snaps[s_vfp_spec_snap_count++];
		sn.host_reg = (uint8_t)hD;
		sn.ppc_vr = (uint8_t)vd;
		sn.snap_reg = -1;
		s_vfp_spec_snap_mask |= hbit;
		return true;
	}
	int lo, hi;
	ra_vr_pool_range(lo, hi);
	for (int s = lo; s < hi; ++s) {
		const int sh = RA_VEC_FIRST_REG + s;
		const uint32_t sbit = 1u << (uint32_t)sh;
		if (ra_vec_kind[s] == RA_VEC_FREE &&
		    !(s_vfp_spec_snap_pool_mask & sbit) &&
		    !(operand_host_mask & sbit)) {
			emit_mov_q(jit, sh, hD);
			VfpSpecSnap &sn = s_vfp_spec_snaps[s_vfp_spec_snap_count++];
			sn.host_reg = (uint8_t)hD;
			sn.ppc_vr = (uint8_t)vd;
			sn.snap_reg = (int8_t)sh;
			s_vfp_spec_snap_mask |= hbit;
			s_vfp_spec_snap_pool_mask |= sbit;
			return true;
		}
	}
	return false;
}

void emit_vfp_spec_replay_tails(JitCompilerState &jit)
{
	if (s_vfp_spec_replay_count <= 0)
		return;
	auto emit_b_back = [&](uint32_t *target) {
		int32_t diff = (int32_t)(target - jit.emit.code_ptr);
		emit32(jit, 0x14000000u | ((uint32_t)diff & 0x03ffffffu));
	};
	for (int r = 0; r < s_vfp_spec_replay_count; ++r) {
		const VfpSpecReplayEntry &re = s_vfp_spec_replays[r];
		const intptr_t diff = jit.emit.code_ptr - re.nan_cbz;
		assert(diff >= -262144 && diff < 262144);
		*re.nan_cbz = 0x34000000u | (((uint32_t)diff & 0x7ffffu) << 5) | 16u; /* CBZ W16, cold_replay */

		/* Restore any live-in VRs that were overwritten in this segment. */
		for (int s = 0; s < re.snap_count; ++s) {
			const VfpSpecSnap &sn = s_vfp_spec_snaps[re.snap_start + s];
			if (sn.snap_reg >= 0)
				emit_mov_q(jit, sn.host_reg, sn.snap_reg);
			else
				emit_load_vr_raw(jit, sn.host_reg, sn.ppc_vr);
		}

		/* Replay every VFP op in program order with exact ALTIVECPEM NaN A->B->C precedence. */
		for (int k = 0; k < re.op_count; ++k) {
			const VfpSpecOp &op = s_vfp_spec_ops[re.op_start + k];
			if (op.kind == VFP_SPEC_VMADDFP || op.kind == VFP_SPEC_VNMSUBFP) {
				const bool neg_sub = (op.kind == VFP_SPEC_VNMSUBFP);
				if (neg_sub)
					emit32(jit, 0x6EA0F800u | ((uint32_t)op.hB << 5) | 3u); /* FNEG v3.4S, hB.4S */
				else
					emit_mov_q(jit, 3, op.hB);
				emit32(jit, 0x4E20CC00u | ((uint32_t)op.hC << 16) | ((uint32_t)op.hA << 5) | 3u); /* FMLA v3, hA, hC */
				if (neg_sub) {
					emit32(jit, 0x6EA0F863u); /* FNEG v3.4S, v3.4S */
					emit32(jit, 0x4E23E464u); /* FCMEQ v4.4S, v3.4S, v3.4S */
					emit32(jit, 0x4F0367E6u); /* MOVI  v6.4S, #0x7f, LSL #24 */
					emit32(jit, 0x4F065406u); /* ORR   v6.4S, #0xc0, LSL #16 (0x7fc00000) */
					emit32(jit, 0x6EE41CC3u); /* BIF   v3.16B, v6.16B, v4.16B */
				}
				emit32(jit, 0x4F024405u); /* MOVI  v5.4S, #0x40, LSL #16 */
				emit32(jit, 0x4E20E400u | ((uint32_t)op.hC << 16) | ((uint32_t)op.hC << 5) | 4u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)op.hC << 5) | 6u);
				emit32(jit, 0x6E661C64u); /* BSL v4, v3, v6 */
				emit32(jit, 0x4E20E400u | ((uint32_t)op.hB << 16) | ((uint32_t)op.hB << 5) | 7u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)op.hB << 5) | 6u);
				emit32(jit, 0x6E661C87u); /* BSL v7, v4, v6 */
				emit32(jit, 0x4E20E400u | ((uint32_t)op.hA << 16) | ((uint32_t)op.hA << 5) | 4u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)op.hA << 5) | 6u);
				emit32(jit, 0x6E661CE4u); /* BSL v4, v7, v6 */
				emit_mov_q(jit, op.hD, 4);
			} else { /* VFP_SPEC_BINARY */
				emit32(jit, op.op_base | ((uint32_t)op.hB << 16) | ((uint32_t)op.hA << 5) | 2u); /* res in v2 */
				emit32(jit, 0x4F024405u); /* MOVI  v5.4S, #0x40, LSL #16 */
				emit32(jit, 0x4E20E400u | ((uint32_t)op.hB << 16) | ((uint32_t)op.hB << 5) | 4u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)op.hB << 5) | 6u);
				emit32(jit, 0x6E661C44u); /* BSL v4, v2, v6 */
				emit32(jit, 0x4E20E400u | ((uint32_t)op.hA << 16) | ((uint32_t)op.hA << 5) | 3u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)op.hA << 5) | 6u);
				emit32(jit, 0x6E661C83u); /* BSL v3, v4, v6 */
				emit_mov_q(jit, op.hD, 3);
			}
		}
		emit_b_back(re.resume_pc);
	}
	s_vfp_spec_op_count = 0;
	s_vfp_spec_snap_count = 0;
	s_vfp_spec_replay_count = 0;
	s_vfp_spec_replay_est_bytes = 0;
}



void emit_vfp_cold_tails(JitCompilerState &jit)
{
	if (s_vfp_cold_count <= 0)
		return;
	auto patch_tbnz = [](uint32_t *br, uint32_t *target) {
		intptr_t diff = target - br;
		/* Observe the signed displacement before imm14 truncation, even in
		 * builds where the range assertion below is compiled out. */
		if (__builtin_expect(s_test_seq_nj_reach, false))
			fprintf(stderr, "[SEQ-NJ-REACH] displacement=%td\n", target - br);
		assert(diff >= -8192 && diff < 8192);
		*br = 0x37800000u | (((uint32_t)diff & 0x3fffu) << 5) | RSHADOW_VSCR;
	};
	auto patch_cbz = [](uint32_t *br, uint32_t *target) {
		intptr_t diff = target - br;
		assert(diff >= -262144 && diff < 262144);
		*br = 0x34000000u | (((uint32_t)diff & 0x7ffffu) << 5) | (uint32_t)RTMP0;
	};
	auto emit_b_back = [&](uint32_t *target) {
		int32_t diff = (int32_t)(target - jit.emit.code_ptr);
		emit32(jit, 0x14000000u | ((uint32_t)diff & 0x03ffffffu));
	};

	for (int idx = 0; idx < s_vfp_cold_count; ++idx) {
		const VfpColdEntry &e = s_vfp_cold[idx];
		uint32_t *nj_nan_br = NULL;

		if (e.nj_branch) {
			patch_tbnz(e.nj_branch, jit.emit.code_ptr);
			emit32(jit, 0x4F006425u); /* MOVI v5.4S, #0x01, LSL #24 (0x01000000) */
			if (e.kind == VFP_COLD_FUSED) {
				int fA = e.hA;
				if (!(e.clean_mask & 1u)) {
					emit_mov_q(jit, 0, e.hA);
					emit_vfp_nj_flush(jit, 0, 5, 4);
					fA = 0;
				}
				int fB = e.hB;
				if (!(e.clean_mask & 2u)) {
					if (e.hB == e.hA) {
						fB = fA;
					} else {
						emit_mov_q(jit, 1, e.hB);
						emit_vfp_nj_flush(jit, 1, 5, 4);
						fB = 1;
					}
				}
				int fC = e.hC;
				if (!(e.clean_mask & 4u)) {
					if (e.hC == e.hA) {
						fC = fA;
					} else if (e.hC == e.hB) {
						fC = fB;
					} else {
						emit_mov_q(jit, 2, e.hC);
						emit_vfp_nj_flush(jit, 2, 5, 4);
						fC = 2;
					}
				}
				if (e.neg_sub)
					emit32(jit, 0x6EA0F800u | ((uint32_t)fB << 5) | (uint32_t)e.res_reg); /* FNEG res_reg, fB */
				else
					emit_mov_q(jit, e.res_reg, fB);
				emit32(jit, 0x4E20CC00u | ((uint32_t)fC << 16) | ((uint32_t)fA << 5) | (uint32_t)e.res_reg); /* FMLA res_reg, fA, fC */
				emit_vfp_nj_flush(jit, e.res_reg, 5, 4);
				emit32(jit, 0x4E20E400u | ((uint32_t)e.res_reg << 16) | ((uint32_t)e.res_reg << 5) | 4u); /* FCMEQ v4, res_reg, res_reg */
				emit32(jit, 0x6EB1A884u); /* UMINV s4, v4.4S */
				emit32(jit, 0x1E260080u); /* FMOV  w0, s4 */
				nj_nan_br = jit.emit.code_ptr;
				emit32(jit, 0x34000000u | RTMP0); /* CBZ w0, cold_nan */
				if (e.neg_sub)
					emit32(jit, 0x6EA0F800u | ((uint32_t)e.res_reg << 5) | (uint32_t)e.hD); /* FNEG hD, res_reg */
				else if (e.aliased)
					emit_mov_q(jit, e.hD, e.res_reg);
				emit_b_back(e.resume_pc);
			} else if (e.kind == VFP_COLD_BINARY) {
				int fA = e.hA;
				if (!(e.clean_mask & 1u)) {
					emit_mov_q(jit, 0, e.hA);
					emit_vfp_nj_flush(jit, 0, 5, 4);
					fA = 0;
				}
				int fB = e.hB;
				if (!(e.clean_mask & 2u)) {
					if (e.hB == e.hA) {
						fB = fA;
					} else {
						emit_mov_q(jit, 1, e.hB);
						emit_vfp_nj_flush(jit, 1, 5, 4);
						fB = 1;
					}
				}
				emit32(jit, e.op_base | ((uint32_t)fB << 16) | ((uint32_t)fA << 5) | (uint32_t)e.res_reg);
				if (e.flush_result)
					emit_vfp_nj_flush(jit, e.res_reg, 5, 4);
				if (e.nan_fixup) {
					emit32(jit, 0x4E20E400u | ((uint32_t)e.res_reg << 16) | ((uint32_t)e.res_reg << 5) | 4u);
					emit32(jit, 0x6EB1A884u);
					emit32(jit, 0x1E260080u);
					nj_nan_br = jit.emit.code_ptr;
					emit32(jit, 0x34000000u | RTMP0);
					if (e.aliased)
						emit_mov_q(jit, e.hD, e.res_reg);
				}
				emit_b_back(e.resume_pc);
			} else if (e.kind == VFP_COLD_REFP) {
				int fB = e.hB;
				if (!(e.clean_mask & 1u)) {
					emit_mov_q(jit, 0, e.hB);
					emit_vfp_nj_flush(jit, 0, 5, 4);
					fB = 0;
				}
				emit32(jit, 0x4F03F602u); /* FMOV v2.4S, #1.0 */
				emit32(jit, 0x6E20FC00u | ((uint32_t)fB << 16) | (2u << 5) | (uint32_t)e.hD); /* FDIV hD, v2, fB */
				emit_vfp_nj_flush(jit, e.hD, 5, 4); /* 1.0f/x can produce subnormals for |x|>2^126 */
				emit_b_back(e.resume_pc);
			} else { /* VFP_COLD_RSQRTE */
				emit_mov_q(jit, 0, e.hB);
				emit_vfp_nj_flush(jit, 0, 5, 4);
				emit32(jit, 0x6EA1F801u); /* FSQRT v1.4S, v0.4S */
				emit32(jit, 0x4F03F602u); /* FMOV  v2.4S, #1.0 */
				emit32(jit, 0x6E20FC00u | (1u << 16) | (2u << 5) | (uint32_t)e.hD); /* FDIV hD, v2, v1 */
				emit_b_back(e.resume_pc);
			}
		}

		if (e.nan_branch) {
			patch_cbz(e.nan_branch, jit.emit.code_ptr);
			if (nj_nan_br)
				patch_cbz(nj_nan_br, jit.emit.code_ptr);
			if (e.kind == VFP_COLD_FUSED) {
				if (e.neg_sub) {
					emit32(jit, 0x6EA0F800u | ((uint32_t)e.res_reg << 5) | 3u); /* FNEG v3.4S, res_reg.4S */
					emit32(jit, 0x4E23E464u); /* FCMEQ v4.4S, v3.4S, v3.4S (~isnan(result)) */
					emit32(jit, 0x4F0367E6u); /* MOVI  v6.4S, #0x7f, LSL #24 */
					emit32(jit, 0x4F065406u); /* ORR   v6.4S, #0xc0, LSL #16 (0x7fc00000) */
					emit32(jit, 0x6EE41CC3u); /* BIF   v3.16B, v6.16B, v4.16B */
				} else {
					emit_mov_q(jit, 3, e.res_reg);
				}
				/* Exact ALTIVECPEM 3.2.5 NaN precedence A -> B -> C with quietening. */
				emit32(jit, 0x4F024405u); /* MOVI  v5.4S, #0x40, LSL #16 */
				emit32(jit, 0x4E20E400u | ((uint32_t)e.hC << 16) | ((uint32_t)e.hC << 5) | 4u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)e.hC << 5) | 6u);
				emit32(jit, 0x6E661C64u); /* BSL v4, v3, v6 */
				emit32(jit, 0x4E20E400u | ((uint32_t)e.hB << 16) | ((uint32_t)e.hB << 5) | 7u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)e.hB << 5) | 6u);
				emit32(jit, 0x6E661C87u); /* BSL v7, v4, v6 */
				emit32(jit, 0x4E20E400u | ((uint32_t)e.hA << 16) | ((uint32_t)e.hA << 5) | 4u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)e.hA << 5) | 6u);
				emit32(jit, 0x6E661CE4u); /* BSL v4, v7, v6 */
				emit_mov_q(jit, e.hD, 4);
				emit_b_back(e.resume_pc);
			} else { /* VFP_COLD_BINARY */
				emit32(jit, 0x4F024405u); /* MOVI  v5.4S, #0x40, LSL #16 */
				emit32(jit, 0x4E20E400u | ((uint32_t)e.hB << 16) | ((uint32_t)e.hB << 5) | 4u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)e.hB << 5) | 6u);
				emit32(jit, 0x6E661C04u | ((uint32_t)e.res_reg << 5)); /* BSL v4, res_reg, v6 */
				emit32(jit, 0x4E20E400u | ((uint32_t)e.hA << 16) | ((uint32_t)e.hA << 5) | 3u);
				emit32(jit, 0x4EA01C00u | (5u << 16) | ((uint32_t)e.hA << 5) | 6u);
				emit32(jit, 0x6E661C83u); /* BSL v3, v4, v6 */
				emit_mov_q(jit, e.hD, 3);
				emit_b_back(e.resume_pc);
			}
		}
	}
	s_vfp_cold_count = 0;
	s_vfp_cold_est_bytes = 0;
	s_vfp_cold_first_tbz = NULL;
}

void emit_vfp_binary(JitCompilerState &jit, int va, int vb, int vd, uint32_t op_v2_v0_v1,
                            bool flush_result, bool apply_nan_fixup, bool force_rne)
{
	if (s_vfp_nj0_spec && jit_vr_ra_enabled()) {
		const uint32_t op_base = op_v2_v0_v1 & 0xFFE0FC00u;
		if (!apply_nan_fixup) {
			/* Non-propagating NaN sink (vcmpgtfp/vcmpgefp/vcmpeqfp): flush deferred
			 * NaN checks BEFORE emitting the lean 1-insn NJ==0 comparison. */
			emit_vfp_spec_flush_nan(jit);
			int hA = ra_vr_load(jit, va);
			int hB = ra_vr_load(jit, vb, ra_vec_pin_bit(hA));
			int hD = ra_vr_store(jit, vd, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit32(jit, op_base | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			return;
		}
		int hA = ra_vr_load(jit, va);
		int hB = ra_vr_load(jit, vb, ra_vec_pin_bit(hA));
		const bool hd_clean_before =
			(ra_vr_ppc_to_host[vd] >= 0 && !ra_vec_dirty[ra_vr_ppc_to_host[vd] - RA_VEC_FIRST_REG]);
		int hD = ra_vr_store(jit, vd, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
		const uint32_t hA_bit = 1u << (uint32_t)hA;
		const uint32_t hB_bit = 1u << (uint32_t)hB;
		const uint32_t hD_bit = 1u << (uint32_t)hD;
		const uint32_t in_mask = hA_bit | hB_bit;
		/* If hD is an unpropagated NaN root NOT read by this op, or segment is full, flush first. */
		if ((s_vfp_spec_nan_roots_mask & hD_bit) && !(in_mask & hD_bit))
			emit_vfp_spec_flush_nan(jit);
		if (s_vfp_spec_unfixed_mask != 0 &&
		    (s_vfp_spec_op_count - s_vfp_spec_cur_op_start) >= VFP_SPEC_SEG_MAX_OPS)
			emit_vfp_spec_flush_nan(jit);
		if (s_vfp_spec_op_count < VFP_SPEC_OP_MAX && s_vfp_spec_replay_count < VFP_SPEC_REPLAY_MAX) {
			if (s_vfp_spec_unfixed_mask == 0) {
				uint32_t pre_dirty = s_vfp_spec_sl_written_host_mask;
				for (int s = 0; s < RA_VEC_NUM_REGS; ++s) {
					if (ra_vec_kind[s] == RA_VEC_VR && ra_vec_dirty[s])
						pre_dirty |= (1u << (uint32_t)(RA_VEC_FIRST_REG + s));
				}
				if (hd_clean_before && !(s_vfp_spec_sl_written_host_mask & hD_bit))
					pre_dirty &= ~hD_bit;
				s_vfp_spec_pre_dirty_mask = pre_dirty;
			}
			const uint32_t prev_live_in = s_vfp_spec_live_in_mask;
			if (!(s_vfp_spec_written_mask & hA_bit)) s_vfp_spec_live_in_mask |= hA_bit;
			if (!(s_vfp_spec_written_mask & hB_bit)) s_vfp_spec_live_in_mask |= hB_bit;
			if (vfp_spec_ensure_live_in_snapshot(jit, hD, vd, in_mask | hD_bit)) {
				/* 1-insn FADD/FSUB/FMAX/FMIN directly into hD; NaN checked at sink! */
				emit32(jit, op_base | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
				s_vfp_spec_written_mask |= hD_bit;
				s_vfp_spec_unfixed_mask |= hD_bit;
				s_vfp_spec_nan_roots_mask = (s_vfp_spec_nan_roots_mask & ~in_mask) | hD_bit;
				VfpSpecOp &so = s_vfp_spec_ops[s_vfp_spec_op_count++];
				so.kind = VFP_SPEC_BINARY;
				so.hA = (uint8_t)hA;
				so.hB = (uint8_t)hB;
				so.hC = 0;
				so.hD = (uint8_t)hD;
				so.op_base = op_base;
				s_vfp_spec_replay_est_bytes += VFP_SPEC_OP_COLD_BYTES;
				return;
			}
			s_vfp_spec_live_in_mask = prev_live_in;
		}
		/* Rare fallback (tables full or all 24 VRs live & dirty): flush segment and
		 * run per-op NJ==0 NaN-safe path (zero TBNZ). */
		emit_vfp_spec_flush_nan(jit);
	}
	if (jit_altivec_fp_fast_enabled() && jit_vr_ra_enabled() && vfp_cold_can_emit(jit, 144u)) {
		const uint32_t op_base = op_v2_v0_v1 & 0xFFE0FC00u;
		int hA = ra_vr_load(jit, va);
		int hB = ra_vr_load(jit, vb, ra_vec_pin_bit(hA));
		uint8_t clean_mask = 0;
		if (ra_vr_nj_clean_mask & ra_vec_pin_bit(hA)) clean_mask |= 1u;
		if (ra_vr_nj_clean_mask & ra_vec_pin_bit(hB)) clean_mask |= 2u;
		int hD = ra_vr_store(jit, vd, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
		if (flush_result || apply_nan_fixup)
			ra_vr_nj_clean_mask |= ra_vec_pin_bit(hD);
		const bool need_nj = !s_vfp_nj0_spec && (flush_result || (clean_mask != 3u));
		const bool aliased = apply_nan_fixup && (hD == hA || hD == hB);
		const int res_reg = aliased ? 3 : hD;
		const bool need_rne = force_rne && !s_vfp_nj0_spec;

		if (need_rne)
			emit_vfp_rne_enter(jit);
		uint32_t *nj_br = NULL;
		if (need_nj) {
			nj_br = jit.emit.code_ptr;
			if (!s_vfp_cold_first_tbz)
				s_vfp_cold_first_tbz = nj_br;
			emit32(jit, 0x37800000u | RSHADOW_VSCR); /* TBNZ w15, #16, cold_nj */
		}
		emit32(jit, op_base | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)res_reg);
		uint32_t *nan_br = NULL;
		if (apply_nan_fixup) {
			emit32(jit, 0x4E20E400u | ((uint32_t)res_reg << 16) | ((uint32_t)res_reg << 5) | 4u);
			emit32(jit, 0x6EB1A884u); /* UMINV s4, v4.4S */
			emit32(jit, 0x1E260080u); /* FMOV  w0, s4 */
			nan_br = jit.emit.code_ptr;
			emit32(jit, 0x34000000u | RTMP0); /* CBZ w0, cold_nan */
			if (aliased)
				emit_mov_q(jit, hD, res_reg);
		}
		if (nj_br || nan_br) {
			VfpColdEntry &ce = s_vfp_cold[s_vfp_cold_count++];
			ce.kind = VFP_COLD_BINARY;
			ce.hA = (uint8_t)hA;
			ce.hB = (uint8_t)hB;
			ce.hC = 0;
			ce.hD = (uint8_t)hD;
			ce.res_reg = (uint8_t)res_reg;
			ce.clean_mask = clean_mask;
			ce.neg_sub = false;
			ce.flush_result = flush_result;
			ce.nan_fixup = apply_nan_fixup;
			ce.aliased = aliased;
			ce.op_base = op_base;
			ce.nj_branch = nj_br;
			ce.nan_branch = nan_br;
			ce.resume_pc = jit.emit.code_ptr;
			s_vfp_cold_est_bytes += 144u;
		}
		if (need_rne)
			emit_vfp_rne_leave(jit);
		return;
	}

	const bool need_rne = force_rne && !s_vfp_nj0_spec;
	emit_load_vr(jit, 0, va);
	emit_load_vr(jit, 1, vb);
	if (need_rne)
		emit_vfp_rne_enter(jit);
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_VSCR);
	uint32_t *skip_nj_in = jit.emit.code_ptr;
	emit32(jit, 0x36800000u | RTMP0); /* TBZ w0, #16, skip_nj_in (preserves NZCV) */
	emit32(jit, 0x4F006425u);         /* MOVI v5.4S, #0x01, LSL #24 (0x01000000) */
	emit_vfp_nj_flush(jit, 0, 5, 4);
	emit_vfp_nj_flush(jit, 1, 5, 4);
	*skip_nj_in = 0x36800000u | ((uint32_t)(jit.emit.code_ptr - skip_nj_in) << 5) | RTMP0;

	emit32(jit, op_v2_v0_v1); /* Arithmetic or ordered comparison into v2.4S */

	if (flush_result) {
		uint32_t *skip_nj_out = jit.emit.code_ptr;
		emit32(jit, 0x36800000u | RTMP0); /* TBZ w0, #16, skip_nj_out (v5 still holds 0x01000000 if NJ=1) */
		emit_vfp_nj_flush(jit, 2, 5, 4);
		*skip_nj_out = 0x36800000u | ((uint32_t)(jit.emit.code_ptr - skip_nj_out) << 5) | RTMP0;
	}
	if (need_rne)
		emit_vfp_rne_leave(jit);

	if (apply_nan_fixup) {
		emit32(jit, 0x4F024405u); /* MOVI  v5.4S, #0x40, LSL #16 (0x00400000 quiet bit) */
		emit32(jit, 0x4E21E424u); /* FCMEQ v4.4S, v1.4S, v1.4S (~isnan(b)) */
		emit32(jit, 0x4EA51C26u); /* ORR   v6.16B, v1.16B, v5.16B (quiet(b)) */
		emit32(jit, 0x6E661C44u); /* BSL   v4.16B, v2.16B, v6.16B (isnan(b) ? quiet(b) : res) */
		emit32(jit, 0x4E20E403u); /* FCMEQ v3.4S, v0.4S, v0.4S (~isnan(a)) */
		emit32(jit, 0x4EA51C06u); /* ORR   v6.16B, v0.16B, v5.16B (quiet(a)) */
		emit32(jit, 0x6E661C83u); /* BSL   v3.16B, v4.16B, v6.16B (isnan(a) ? quiet(a) : v4) */
		emit_store_vr(jit, 3, vd);
	} else {
		emit_store_vr(jit, 2, vd);
	}
}

/* vrefp (VX 4/266, is_rsqrte=false: 1.0f / x, input+result NJ flush) and
 * vrsqrtefp (VX 4/330, is_rsqrte=true: 1.0f / sqrtf(x), input NJ flush only).
 * Matches op_vrefp and op_vrsqrtefp bit-for-bit across all rounding modes,
 * subnormals, signed zeros, infinities, and SNaN/QNaN payloads. */
void emit_vfp_unary_est(JitCompilerState &jit, int vb, int vd, bool is_rsqrte)
{
	if (s_vfp_nj0_spec && jit_vr_ra_enabled()) {
		emit_vfp_spec_flush_nan(jit);
		int hB = ra_vr_load(jit, vb);
		int hD = ra_vr_store(jit, vd, ra_vec_pin_bit(hB));
		if (is_rsqrte) {
			emit32(jit, 0x6EA1F800u | ((uint32_t)hB << 5) | 1u); /* FSQRT v1.4S, hB.4S */
			emit32(jit, 0x4F03F602u);                            /* FMOV  v2.4S, #1.0 */
			emit32(jit, 0x6E20FC00u | (1u << 16) | (2u << 5) | (uint32_t)hD); /* FDIV hD.4S, v2.4S, v1.4S */
		} else {
			emit32(jit, 0x4F03F602u);                            /* FMOV  v2.4S, #1.0 */
			emit32(jit, 0x6E20FC00u | ((uint32_t)hB << 16) | (2u << 5) | (uint32_t)hD); /* FDIV hD.4S, v2.4S, hB.4S */
		}
		return;
	}
	const size_t cold_est = is_rsqrte ? 48u : 64u;
	if (jit_altivec_fp_fast_enabled() && jit_vr_ra_enabled() && vfp_cold_can_emit(jit, cold_est)) {
		int hB = ra_vr_load(jit, vb);
		uint8_t clean_mask = (ra_vr_nj_clean_mask & ra_vec_pin_bit(hB)) ? 1u : 0u;
		int hD = ra_vr_store(jit, vd, ra_vec_pin_bit(hB));
		ra_vr_nj_clean_mask |= ra_vec_pin_bit(hD);
		uint32_t *nj_br = NULL;
		const bool need_nj = !is_rsqrte || !clean_mask;
		if (!s_vfp_nj0_spec)
			emit_vfp_rne_enter(jit);
		if (need_nj) {
			nj_br = jit.emit.code_ptr;
			if (!s_vfp_cold_first_tbz)
				s_vfp_cold_first_tbz = nj_br;
			emit32(jit, 0x37800000u | RSHADOW_VSCR); /* TBNZ w15, #16, cold_nj */
		}
		if (is_rsqrte) {
			emit32(jit, 0x6EA1F800u | ((uint32_t)hB << 5) | 1u); /* FSQRT v1.4S, hB.4S */
			emit32(jit, 0x4F03F602u);                            /* FMOV  v2.4S, #1.0 */
			emit32(jit, 0x6E20FC00u | (1u << 16) | (2u << 5) | (uint32_t)hD); /* FDIV hD.4S, v2.4S, v1.4S */
		} else {
			emit32(jit, 0x4F03F602u);                            /* FMOV  v2.4S, #1.0 */
			emit32(jit, 0x6E20FC00u | ((uint32_t)hB << 16) | (2u << 5) | (uint32_t)hD); /* FDIV hD.4S, v2.4S, hB.4S */
		}
		if (nj_br) {
			VfpColdEntry &ce = s_vfp_cold[s_vfp_cold_count++];
			ce.kind = is_rsqrte ? VFP_COLD_RSQRTE : VFP_COLD_REFP;
			ce.hA = 0;
			ce.hB = (uint8_t)hB;
			ce.hC = 0;
			ce.hD = (uint8_t)hD;
			ce.res_reg = (uint8_t)hD;
			ce.clean_mask = clean_mask;
			ce.neg_sub = false;
			ce.flush_result = !is_rsqrte;
			ce.nan_fixup = false;
			ce.aliased = false;
			ce.op_base = 0;
			ce.nj_branch = nj_br;
			ce.nan_branch = NULL;
			ce.resume_pc = jit.emit.code_ptr;
			s_vfp_cold_est_bytes += cold_est;
		}
		if (!s_vfp_nj0_spec)
			emit_vfp_rne_leave(jit);
		return;
	}

	emit_load_vr(jit, 0, vb);
	if (!s_vfp_nj0_spec)
		emit_vfp_rne_enter(jit);
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_VSCR);
	uint32_t *skip_nj = jit.emit.code_ptr;
	emit32(jit, 0x36800000u | RTMP0); /* TBZ w0, #16, skip_nj (preserves NZCV) */
	emit32(jit, 0x4F006425u);        /* MOVI v5.4S, #0x01, LSL #24 */
	emit_vfp_nj_flush(jit, 0, 5, 4);
	*skip_nj = 0x36800000u | ((uint32_t)(jit.emit.code_ptr - skip_nj) << 5) | RTMP0;

	if (is_rsqrte) {
		emit32(jit, 0x6EA1F801u); /* FSQRT v1.4S, v0.4S */
		emit32(jit, 0x4F03F602u); /* FMOV  v2.4S, #1.0 */
		emit32(jit, 0x6E21FC41u); /* FDIV  v1.4S, v2.4S, v1.4S */
	} else {
		emit32(jit, 0x4F03F602u); /* FMOV  v2.4S, #1.0 */
		emit32(jit, 0x6E20FC41u); /* FDIV  v1.4S, v2.4S, v0.4S */
		uint32_t *skip_nj_out = jit.emit.code_ptr;
		emit32(jit, 0x36800000u | RTMP0); /* TBZ w0, #16, skip_nj_out */
		emit_vfp_nj_flush(jit, 1, 5, 4);
		*skip_nj_out = 0x36800000u | ((uint32_t)(jit.emit.code_ptr - skip_nj_out) << 5) | RTMP0;
	}
	if (!s_vfp_nj0_spec)
		emit_vfp_rne_leave(jit);
	emit_store_vr(jit, 1, vd);
}

/* Inline trampoline for vexptefp (VX 4/394) and vlogefp (VX 4/458): avoids
 * breaking the JIT block and flushing GPR/FPR/VR RA while calling exact host
 * exp2f()/log2f() with VSCR[NJ] input/result denormal flush and SNaN quieting.
 *
 * G4 7447A hardware delta (clean-room Tier 1/2 reference: alollini/ShapeShiftShaver
 * ShapeShift Probe 1.3, G4-7447A-1.5GHz-Classic-9.2.2-probe1.3.txt; no code copied):
 * host libm log2f()/exp2f() satisfies ALTIVECPEM error bounds, whereas real
 * MPC7447A silicon uses 32-segment linear interpolation tables with slopes 1 or
 * 1/2 and a 12-bit fraction; per-bit deltas remain within PEM spec bounds. */
extern "C" void ns_jit_vfp_explog_c(uint32_t *lanes, uint32_t vscr, uint32_t is_log)
{
	/* ALTIVECPEM Rev. 3 s3.2.3: exp2f/log2f estimates must round to nearest-even
	 * regardless of guest FPSCR[RN]; skip fesetround when already FE_TONEAREST. */
	const int saved_round = fegetround();
	if (saved_round != FE_TONEAREST)
		fesetround(FE_TONEAREST);
	const bool nj = (vscr & 0x00010000u) != 0u;
	for (int i = 0; i < 4; ++i) {
		uint32_t bits = lanes[i];
		if ((bits & 0x7F800000u) == 0x7F800000u && (bits & 0x007FFFFFu) != 0u) {
			lanes[i] = bits | 0x00400000u;
			continue;
		}
		if (nj && (bits & 0x7F800000u) == 0u)
			bits &= 0x80000000u;
		float b;
		memcpy(&b, &bits, sizeof(b));
		float d = is_log ? log2f(b) : exp2f(b);
		uint32_t out_bits;
		memcpy(&out_bits, &d, sizeof(out_bits));
		if (nj && (out_bits & 0x7F800000u) == 0u)
			out_bits &= 0x80000000u;
		lanes[i] = out_bits;
	}
	if (saved_round != FE_TONEAREST)
		fesetround(saved_round);
}

extern "C" void ns_jit_vfp_explog_tramp(void);
#if defined(__APPLE__)
#define NS_JIT_VFP_SYM(x) "_" #x
#else
#define NS_JIT_VFP_SYM(x) #x
#endif
__asm__(
	".text\n"
	".p2align 4\n"
	".globl " NS_JIT_VFP_SYM(ns_jit_vfp_explog_tramp) "\n"
	NS_JIT_VFP_SYM(ns_jit_vfp_explog_tramp) ":\n"
	"	sub sp, sp, #496\n"
	"	stp x29, x30, [sp, #0]\n"
	"	stp x12, x13, [sp, #16]\n"
	"	stp x14, x15, [sp, #32]\n"
	"	mrs x9, nzcv\n"
	"	mrs x10, fpsr\n"
	"	stp x9, x10, [sp, #48]\n"
	"	str q0, [sp, #64]\n"
	"	stp q8, q9, [sp, #80]\n"
	"	stp q10, q11, [sp, #112]\n"
	"	stp q12, q13, [sp, #144]\n"
	"	stp q14, q15, [sp, #176]\n"
	"	stp q16, q17, [sp, #208]\n"
	"	stp q18, q19, [sp, #240]\n"
	"	stp q20, q21, [sp, #272]\n"
	"	stp q22, q23, [sp, #304]\n"
	"	stp q24, q25, [sp, #336]\n"
	"	stp q26, q27, [sp, #368]\n"
	"	stp q28, q29, [sp, #400]\n"
	"	stp q30, q31, [sp, #432]\n"
	"	stp x6, x7, [sp, #464]\n"
	"	str x8, [sp, #480]\n"
	"	mov w2, w1\n"
	"	mov w1, w0\n"
	"	add x0, sp, #64\n"
	"	bl " NS_JIT_VFP_SYM(ns_jit_vfp_explog_c) "\n"
	"	ldr x8, [sp, #480]\n"
	"	ldp x6, x7, [sp, #464]\n"
	"	ldr q0, [sp, #64]\n"
	"	ldp q8, q9, [sp, #80]\n"
	"	ldp q10, q11, [sp, #112]\n"
	"	ldp q12, q13, [sp, #144]\n"
	"	ldp q14, q15, [sp, #176]\n"
	"	ldp q16, q17, [sp, #208]\n"
	"	ldp q18, q19, [sp, #240]\n"
	"	ldp q20, q21, [sp, #272]\n"
	"	ldp q22, q23, [sp, #304]\n"
	"	ldp q24, q25, [sp, #336]\n"
	"	ldp q26, q27, [sp, #368]\n"
	"	ldp q28, q29, [sp, #400]\n"
	"	ldp q30, q31, [sp, #432]\n"
	"	ldp x9, x10, [sp, #48]\n"
	"	msr nzcv, x9\n"
	"	msr fpsr, x10\n"
	"	ldp x14, x15, [sp, #32]\n"
	"	ldp x12, x13, [sp, #16]\n"
	"	ldp x29, x30, [sp, #0]\n"
	"	add sp, sp, #496\n"
	"	ret\n");
#undef NS_JIT_VFP_SYM

/* Emit inline trampoline call to ns_jit_vfp_explog_c (libm exp2f/log2f;
 * matches ALTIVECPEM error bounds; see ns_jit_vfp_explog_c for G4 7447A
 * 32-segment linear table hardware delta). */
void emit_vfp_explog(JitCompilerState &jit, int vb, int vd, bool is_log)
{
	int hB = ra_vr_load_or(jit, vb, 0);
	int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hB));
	if (hB != 0)
		emit_mov_q(jit, 0, hB);
	if (s_vscr_hoisted)
		a64_mov_reg(jit.emit, RTMP0, RSHADOW_VSCR);
	else
		a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_VSCR);
	emit_load_imm32(jit, RTMP1, is_log ? 1 : 0);
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&ns_jit_vfp_explog_tramp);
	a64_blr(jit.emit, 16);
	if (hD != 0)
		emit_mov_q(jit, hD, 0);
	if (jit_vr_ra_enabled())
		ra_vr_nj_clean_mask |= ra_vec_pin_bit(hD);
	ra_vr_commit_or(jit, hD, vd);
}

/* #3239 Phase 2D: vmaddfp vD, vA, vB, vC (VA 4/46, ALTIVECPEM Rev. 3 p. 6-71).
 *
 * WHY (technical): Computes RndToNearFP32(vA * vC + vB) in a single fused
 * rounding via NEON FMLA, applying VSCR[NJ] denormal flushing on vA/vB/vC
 * before FMLA and on the result after, then enforcing exact AltiVec NaN
 * precedence A -> B -> C with quietening (|= 0x00400000). Preserves lazy CR0,
 * avoids reading/relying on host FPSR flags, and is alias-safe for all 15
 * ternary register equality partitions.
 *
 * The vnmsubfp form (VA 4/47, p. 6-109) shares the NJ and input-NaN
 * handling. Its arithmetic rounds (A*C)-B once, then flips the sign. */
void emit_vfp_fused(JitCompilerState &jit, int va, int vb, int vc, int vd, bool negative_subtract)
{
	if (s_vfp_nj0_spec && jit_vr_ra_enabled()) {
		int hA = ra_vr_load(jit, va);
		int hB = ra_vr_load(jit, vb, ra_vec_pin_bit(hA));
		int hC = ra_vr_load(jit, vc, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
		const bool hd_clean_before =
			(ra_vr_ppc_to_host[vd] >= 0 && !ra_vec_dirty[ra_vr_ppc_to_host[vd] - RA_VEC_FIRST_REG]);
		int hD = ra_vr_store(jit, vd, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
		const uint32_t hA_bit = 1u << (uint32_t)hA;
		const uint32_t hB_bit = 1u << (uint32_t)hB;
		const uint32_t hC_bit = 1u << (uint32_t)hC;
		const uint32_t hD_bit = 1u << (uint32_t)hD;
		const uint32_t in_mask = hA_bit | hB_bit | hC_bit;
		if ((s_vfp_spec_nan_roots_mask & hD_bit) && !(in_mask & hD_bit))
			emit_vfp_spec_flush_nan(jit);
		if (s_vfp_spec_unfixed_mask != 0 &&
		    (s_vfp_spec_op_count - s_vfp_spec_cur_op_start) >= VFP_SPEC_SEG_MAX_OPS)
			emit_vfp_spec_flush_nan(jit);
		if (s_vfp_spec_op_count < VFP_SPEC_OP_MAX && s_vfp_spec_replay_count < VFP_SPEC_REPLAY_MAX) {
			if (s_vfp_spec_unfixed_mask == 0) {
				uint32_t pre_dirty = s_vfp_spec_sl_written_host_mask;
				for (int s = 0; s < RA_VEC_NUM_REGS; ++s) {
					if (ra_vec_kind[s] == RA_VEC_VR && ra_vec_dirty[s])
						pre_dirty |= (1u << (uint32_t)(RA_VEC_FIRST_REG + s));
				}
				if (hd_clean_before && !(s_vfp_spec_sl_written_host_mask & hD_bit))
					pre_dirty &= ~hD_bit;
				s_vfp_spec_pre_dirty_mask = pre_dirty;
			}
			const uint32_t prev_live_in = s_vfp_spec_live_in_mask;
			if (!(s_vfp_spec_written_mask & hA_bit)) s_vfp_spec_live_in_mask |= hA_bit;
			if (!(s_vfp_spec_written_mask & hB_bit)) s_vfp_spec_live_in_mask |= hB_bit;
			if (!(s_vfp_spec_written_mask & hC_bit)) s_vfp_spec_live_in_mask |= hC_bit;
			if (vfp_spec_ensure_live_in_snapshot(jit, hD, vd, in_mask | hD_bit)) {
				/* Lean NJ==0 vmaddfp (1-2 insns when non-clobbering) / vnmsubfp (3 insns). */
				if (!negative_subtract) {
					if (hD == hB) {
						emit32(jit, 0x4E20CC00u | ((uint32_t)hC << 16) | ((uint32_t)hA << 5) | (uint32_t)hD); /* FMLA hD, hA, hC */
					} else if (hD != hA && hD != hC) {
						emit_mov_q(jit, hD, hB);
						emit32(jit, 0x4E20CC00u | ((uint32_t)hC << 16) | ((uint32_t)hA << 5) | (uint32_t)hD); /* FMLA hD, hA, hC */
					} else {
						emit_mov_q(jit, 3, hB);
						emit32(jit, 0x4E20CC00u | ((uint32_t)hC << 16) | ((uint32_t)hA << 5) | 3u);           /* FMLA v3, hA, hC */
						emit_mov_q(jit, hD, 3);
					}
				} else {
					const int acc = (hD != hA && hD != hC) ? hD : 3;
					emit32(jit, 0x6EA0F800u | ((uint32_t)hB << 5) | (uint32_t)acc);                          /* FNEG acc, hB */
					emit32(jit, 0x4E20CC00u | ((uint32_t)hC << 16) | ((uint32_t)hA << 5) | (uint32_t)acc);   /* FMLA acc, hA, hC */
					emit32(jit, 0x6EA0F800u | ((uint32_t)acc << 5) | (uint32_t)hD);                          /* FNEG hD, acc */
				}
				s_vfp_spec_written_mask |= hD_bit;
				s_vfp_spec_unfixed_mask |= hD_bit;
				s_vfp_spec_nan_roots_mask = (s_vfp_spec_nan_roots_mask & ~in_mask) | hD_bit;
				VfpSpecOp &so = s_vfp_spec_ops[s_vfp_spec_op_count++];
				so.kind = negative_subtract ? VFP_SPEC_VNMSUBFP : VFP_SPEC_VMADDFP;
				so.hA = (uint8_t)hA;
				so.hB = (uint8_t)hB;
				so.hC = (uint8_t)hC;
				so.hD = (uint8_t)hD;
				so.op_base = 0;
				s_vfp_spec_replay_est_bytes += VFP_SPEC_OP_COLD_BYTES;
				return;
			}
			s_vfp_spec_live_in_mask = prev_live_in;
		}
		emit_vfp_spec_flush_nan(jit);
	}
	if (jit_altivec_fp_fast_enabled() && jit_vr_ra_enabled() && vfp_cold_can_emit(jit, 192u)) {
		int hA = ra_vr_load(jit, va);
		int hB = ra_vr_load(jit, vb, ra_vec_pin_bit(hA));
		int hC = ra_vr_load(jit, vc, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
		uint8_t clean_mask = 0;
		if (ra_vr_nj_clean_mask & ra_vec_pin_bit(hA)) clean_mask |= 1u;
		if (ra_vr_nj_clean_mask & ra_vec_pin_bit(hB)) clean_mask |= 2u;
		if (ra_vr_nj_clean_mask & ra_vec_pin_bit(hC)) clean_mask |= 4u;
		int hD = ra_vr_store(jit, vd, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
		ra_vr_nj_clean_mask |= ra_vec_pin_bit(hD);
		const bool aliased = (hD == hA || hD == hB || hD == hC);
		const int res_reg = aliased ? 3 : hD;

		if (!s_vfp_nj0_spec)
			emit_vfp_rne_enter(jit);
		uint32_t *nj_br = NULL;
		if (!s_vfp_nj0_spec) {
			nj_br = jit.emit.code_ptr;
			if (!s_vfp_cold_first_tbz)
				s_vfp_cold_first_tbz = nj_br;
			emit32(jit, 0x37800000u | RSHADOW_VSCR); /* TBNZ w15, #16, cold_nj */
		}

		if (negative_subtract)
			emit32(jit, 0x6EA0F800u | ((uint32_t)hB << 5) | (uint32_t)res_reg); /* FNEG res_reg.4S, hB.4S */
		else
			emit_mov_q(jit, res_reg, hB);
		emit32(jit, 0x4E20CC00u | ((uint32_t)hC << 16) | ((uint32_t)hA << 5) | (uint32_t)res_reg); /* FMLA res_reg, hA, hC */

		/* Output-NaN fast guard: in IEEE 754, any NaN input or invalid op
		 * produces a NaN output. Keep this off hD's latency chain. */
		emit32(jit, 0x4E20E400u | ((uint32_t)res_reg << 16) | ((uint32_t)res_reg << 5) | 4u); /* FCMEQ v4, res_reg, res_reg */
		emit32(jit, 0x6EB1A884u); /* UMINV s4, v4.4S */
		emit32(jit, 0x1E260080u); /* FMOV  w0, s4 */
		uint32_t *nan_br = jit.emit.code_ptr;
		emit32(jit, 0x34000000u | RTMP0); /* CBZ w0, cold_nan */

		if (negative_subtract)
			emit32(jit, 0x6EA0F800u | ((uint32_t)res_reg << 5) | (uint32_t)hD); /* FNEG hD.4S, res_reg.4S */
		else if (aliased)
			emit_mov_q(jit, hD, res_reg);

		VfpColdEntry &ce = s_vfp_cold[s_vfp_cold_count++];
		ce.kind = VFP_COLD_FUSED;
		ce.hA = (uint8_t)hA;
		ce.hB = (uint8_t)hB;
		ce.hC = (uint8_t)hC;
		ce.hD = (uint8_t)hD;
		ce.res_reg = (uint8_t)res_reg;
		ce.clean_mask = clean_mask;
		ce.neg_sub = negative_subtract;
		ce.flush_result = true;
		ce.nan_fixup = true;
		ce.aliased = aliased;
		ce.op_base = 0;
		ce.nj_branch = nj_br;
		ce.nan_branch = nan_br;
		ce.resume_pc = jit.emit.code_ptr;
		s_vfp_cold_est_bytes += 192u;
		if (!s_vfp_nj0_spec)
			emit_vfp_rne_leave(jit);
		return;
	}

	emit_load_vr(jit, 0, va);
	emit_load_vr(jit, 1, vb);
	emit_load_vr(jit, 2, vc);
	if (!s_vfp_nj0_spec)
		emit_vfp_rne_enter(jit);
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_VSCR);
	uint32_t *skip_nj_in = jit.emit.code_ptr;
	emit32(jit, 0x36800000u | RTMP0); /* TBZ w0, #16, skip_nj_in */
	emit32(jit, 0x4F006425u);         /* MOVI v5.4S, #0x01, LSL #24 (0x01000000) */
	emit_vfp_nj_flush(jit, 0, 5, 4);
	emit_vfp_nj_flush(jit, 1, 5, 4);
	emit_vfp_nj_flush(jit, 2, 5, 4);
	*skip_nj_in = 0x36800000u | ((uint32_t)(jit.emit.code_ptr - skip_nj_in) << 5) | RTMP0;

	if (negative_subtract)
		emit32(jit, 0x6EA0F823u); /* FNEG  v3.4S, v1.4S (seed accumulator with -vB) */
	else
		emit32(jit, 0x4EA11C23u); /* MOV   v3.16B, v1.16B (seed accumulator with vB) */
	emit32(jit, 0x4E22CC03u); /* FMLA  v3.4S, v0.4S, v2.4S */

	if (negative_subtract) {
		// Inverting after rounding preserves -0 for exact cancellation.
		emit32(jit, 0x6EA0F863u); /* FNEG  v3.4S, v3.4S */
		// An invalid operation without input NaNs yields the positive default
		// QNaN. The input NaN selection below takes priority over this value.
		emit32(jit, 0x4E23E464u); /* FCMEQ v4.4S, v3.4S, v3.4S (~isnan(result)) */
		emit32(jit, 0x4F0367E6u); /* MOVI  v6.4S, #0x7f, LSL #24 */
		emit32(jit, 0x4F065406u); /* ORR   v6.4S, #0xc0, LSL #16 (0x7fc00000) */
		emit32(jit, 0x6EE41CC3u); /* BIF   v3.16B, v6.16B, v4.16B */
	}

	uint32_t *skip_nj_out = jit.emit.code_ptr;
	emit32(jit, 0x36800000u | RTMP0); /* TBZ w0, #16, skip_nj_out (v5 still holds 0x01000000 if NJ=1) */
	emit_vfp_nj_flush(jit, 3, 5, 4);
	*skip_nj_out = 0x36800000u | ((uint32_t)(jit.emit.code_ptr - skip_nj_out) << 5) | RTMP0;
	if (!s_vfp_nj0_spec)
		emit_vfp_rne_leave(jit);

	emit32(jit, 0x4F024405u); /* MOVI  v5.4S, #0x40, LSL #16 (0x00400000 quiet bit) */
	emit32(jit, 0x4E22E444u); /* FCMEQ v4.4S, v2.4S, v2.4S (~isnan(c)) */
	emit32(jit, 0x4EA51C46u); /* ORR   v6.16B, v2.16B, v5.16B (quiet(c)) */
	emit32(jit, 0x6E661C64u); /* BSL   v4.16B, v3.16B, v6.16B (isnan(c) ? quiet(c) : res) */
	emit32(jit, 0x4E21E427u); /* FCMEQ v7.4S, v1.4S, v1.4S (~isnan(b)) */
	emit32(jit, 0x4EA51C26u); /* ORR   v6.16B, v1.16B, v5.16B (quiet(b)) */
	emit32(jit, 0x6E661C87u); /* BSL   v7.16B, v4.16B, v6.16B (isnan(b) ? quiet(b) : v4) */
	emit32(jit, 0x4E20E404u); /* FCMEQ v4.4S, v0.4S, v0.4S (~isnan(a)) */
	emit32(jit, 0x4EA51C06u); /* ORR   v6.16B, v0.16B, v5.16B (quiet(a)) */
	emit32(jit, 0x6E661CE4u); /* BSL   v4.16B, v7.16B, v6.16B (isnan(a) ? quiet(a) : v7) */
	emit_store_vr(jit, 4, vd);
}

/* AltiVec field extraction */


#endif /* __aarch64__ */
