/* Issue #205 Section 2: JIT invalidation, executable page refill/remap/alias,
 * 4 KiB-inside-16 KiB MMIO boundary (fast thunk + cold Mach fault), and host
 * callee-saved register preservation across ordinary, chained, and helper-fallback
 * exits. Asset-free native fixture included by content-reuse-fixture.inc; no guest,
 * ROM, or media; no speed claim.
 *
 * Explicit opt-in negative controls (normal runs leave every env var unset):
 *   JIT_SELFTEST_DMA_MUTANT=skip-overlap-inval | coarse-page-inval | skip-page2-inval
 *   JIT_SELFTEST_ALIAS_MUTANT=skip-alias-inval | stale-remap-key
 *   JIT_SELFTEST_MMIO_BOUNDARY_MUTANT=double-offset | wrong-endian | dup-callback
 *   JIT_SELFTEST_HOST_REG_MUTANT=clobber-x23 | bypass-invoke-dreg | clobber-d11
 */

#if defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS)

#include <math.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/thread_status.h>
#endif

#if defined(__APPLE__)
#define JIT_ASM_SYM(name) "_" #name
#else
#define JIT_ASM_SYM(name) #name
#endif

extern "C" void jit_host_reg_probe_call(void (*callee)(void *, void *), void *arg0, void *arg1,
                                        const uint64_t *seed_x, const uint64_t *seed_d,
                                        uint64_t *out_x, uint64_t *out_d);
extern "C" void jit_host_reg_mutant_clobber_x23(void *arg0, void *arg1);
extern "C" void jit_host_reg_mutant_clobber_d11(void *arg0, void *arg1);

/* AAPCS64 register preservation probe: saves caller's x19..x28 and d8..d15,
 * seeds them from seed_x/seed_d, invokes callee(arg0, arg1), immediately
 * snapshots post-call x19..x28 and d8..d15 into out_x/out_d before any C++
 * epilogue can touch them, then restores caller's original registers. */
__asm__(
	".text\n"
	".p2align 4\n"
	".globl " JIT_ASM_SYM(jit_host_reg_probe_call) "\n"
	JIT_ASM_SYM(jit_host_reg_probe_call) ":\n"
	"  sub  sp, sp, #192\n"
	"  stp  x29, x30, [sp, #0]\n"
	"  stp  x19, x20, [sp, #16]\n"
	"  stp  x21, x22, [sp, #32]\n"
	"  stp  x23, x24, [sp, #48]\n"
	"  stp  x25, x26, [sp, #64]\n"
	"  stp  x27, x28, [sp, #80]\n"
	"  stp  d8,  d9,  [sp, #96]\n"
	"  stp  d10, d11, [sp, #112]\n"
	"  stp  d12, d13, [sp, #128]\n"
	"  stp  d14, d15, [sp, #144]\n"
	"  stp  x5,  x6,  [sp, #160]\n"
	"  ldp  x19, x20, [x3, #0]\n"
	"  ldp  x21, x22, [x3, #16]\n"
	"  ldp  x23, x24, [x3, #32]\n"
	"  ldp  x25, x26, [x3, #48]\n"
	"  ldp  x27, x28, [x3, #64]\n"
	"  ldp  d8,  d9,  [x4, #0]\n"
	"  ldp  d10, d11, [x4, #16]\n"
	"  ldp  d12, d13, [x4, #32]\n"
	"  ldp  d14, d15, [x4, #48]\n"
	"  mov  x16, x0\n"
	"  mov  x0,  x1\n"
	"  mov  x1,  x2\n"
	"  blr  x16\n"
	"  ldp  x9,  x10, [sp, #160]\n"
	"  stp  x19, x20, [x9, #0]\n"
	"  stp  x21, x22, [x9, #16]\n"
	"  stp  x23, x24, [x9, #32]\n"
	"  stp  x25, x26, [x9, #48]\n"
	"  stp  x27, x28, [x9, #64]\n"
	"  stp  d8,  d9,  [x10, #0]\n"
	"  stp  d10, d11, [x10, #16]\n"
	"  stp  d12, d13, [x10, #32]\n"
	"  stp  d14, d15, [x10, #48]\n"
	"  ldp  d14, d15, [sp, #144]\n"
	"  ldp  d12, d13, [sp, #128]\n"
	"  ldp  d10, d11, [sp, #112]\n"
	"  ldp  d8,  d9,  [sp, #96]\n"
	"  ldp  x27, x28, [sp, #80]\n"
	"  ldp  x25, x26, [sp, #64]\n"
	"  ldp  x23, x24, [sp, #48]\n"
	"  ldp  x21, x22, [sp, #32]\n"
	"  ldp  x19, x20, [sp, #16]\n"
	"  ldp  x29, x30, [sp, #0]\n"
	"  add  sp, sp, #192\n"
	"  ret\n"
	".p2align 4\n"
	".globl " JIT_ASM_SYM(jit_host_reg_mutant_clobber_x23) "\n"
	JIT_ASM_SYM(jit_host_reg_mutant_clobber_x23) ":\n"
	"  eor  x23, x23, #1\n"
	"  ret\n"
	".p2align 4\n"
	".globl " JIT_ASM_SYM(jit_host_reg_mutant_clobber_d11) "\n"
	JIT_ASM_SYM(jit_host_reg_mutant_clobber_d11) ":\n"
	"  fmov x9, d11\n"
	"  eor  x9, x9, #1\n"
	"  fmov d11, x9\n"
	"  ret\n"
);

static __attribute__((noinline)) void
jit_host_reg_invoke_sanctioned(void *fn_ptr, void *regs_ptr)
{
	ppc_jit_invoke((ppc_jit_entry_fn)fn_ptr, regs_ptr);
}

static __attribute__((noinline)) void
jit_host_reg_invoke_raw_bypass(void *fn_ptr, void *regs_ptr)
{
	/* Deliberate negative control: bypasses ppc_jit_invoke()'s v8..v15 clobber
	 * contract so a JIT block that allocates v8..v15 visibly mutates d8..d15. */
	register void *x0_regs __asm__("x0") = regs_ptr;
	register void *x16_fn __asm__("x16") = fn_ptr;
	__asm__ __volatile__(
		"blr %[fn]\n"
		: [regs] "+r"(x0_regs), [fn] "+r"(x16_fn)
		:
		: "x1", "x2", "x3", "x4", "x5", "x6", "x7",
		  "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
		  "x17", "x30",
		  "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7",
		  "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
		  "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31",
		  "cc", "memory"
	);
}

/* ---- Item 1: DMA writes after code vs. overlapping vs. page-crossing ---- */
static bool jit_test_dma_write_invalidation(uint8_t *ram, size_t size, powerpc_registers *regs)
{
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const char *mutant = getenv("JIT_SELFTEST_DMA_MUTANT");
	const bool mut_skip_overlap = mutant && strcmp(mutant, "skip-overlap-inval") == 0;
	const bool mut_coarse_page  = mutant && strcmp(mutant, "coarse-page-inval") == 0;
	const bool mut_skip_page2   = mutant && strcmp(mutant, "skip-page2-inval") == 0;
	const bool reuse_on = (jit_content_reuse_mode == JIT_CR_ON);

	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = (uint8_t)(word >> 24); p[1] = (uint8_t)(word >> 16);
		p[2] = (uint8_t)(word >> 8);  p[3] = (uint8_t)word;
	};
	auto li = [](uint32_t rd, uint16_t imm) { return (14u << 26) | (rd << 21) | imm; };
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	auto compile = [&](uint32_t at, ppc_jit_block &b) {
		b = {};
		return ppc_jit_aarch64_compile(at, ram, size, &b) && b.code && b.complete;
	};
	auto require = [](bool ok, const char *why) {
		if (!ok) fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] FAIL reason=dma:%s\n", why);
		return ok;
	};
	uint32_t *raw = (uint32_t *)(void *)regs;
	auto run_blk = [&](const ppc_jit_block &b, uint32_t pc, uint32_t msr) {
		raw[PPCR_GPR(3) / 4] = 0; raw[PPCR_GPR(4) / 4] = 0;
		raw[PPCR_PC / 4] = pc;    raw[PPCR_MSR / 4] = msr;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
		return raw[PPCR_GPR(3) / 4];
	};

	const uint32_t P1 = base + 0x00320000u, P2 = P1 + 0x1000u;
	const uint32_t C_EARLY = P1 + 0x0100u;  /* [P1+0x100, P1+0x108) */
	const uint32_t C_TAIL  = P1 + 0x0ff0u;  /* [P1+0xff0, P1+0xff8) */
	const uint32_t C_NEXT  = P2 + 0x0000u;  /* [P2+0x000, P2+0x008) */
	const uint32_t C_LATE  = P2 + 0x0200u;  /* [P2+0x200, P2+0x208) */
	const uint32_t W_EARLY = base + 0x00324000u;
	const uint32_t W_TAIL  = base + 0x00324040u;
	const uint32_t W_NEXT  = base + 0x00324080u;
	const uint32_t W_LATE  = base + 0x003240c0u;
	const uint32_t EXIT_PC = base + 0x00328000u;

	uint64_t fresh_compiles = 0;
	uint64_t guard_exits = 0;
	uint64_t avoidable_page_invals = 0;
	uint64_t avoidable_page_recompiles = 0;

	ppc_jit_aarch64_flush();
	put(C_EARLY, li(3, 0x0101u)); put(C_EARLY + 4u, branch(C_EARLY + 4u, EXIT_PC));
	put(C_TAIL,  li(3, 0x0102u)); put(C_TAIL  + 4u, branch(C_TAIL  + 4u, EXIT_PC));
	put(C_NEXT,  li(3, 0x0201u)); put(C_NEXT  + 4u, branch(C_NEXT  + 4u, EXIT_PC));
	put(C_LATE,  li(3, 0x0202u)); put(C_LATE  + 4u, branch(C_LATE  + 4u, EXIT_PC));
	put(W_EARLY, branch(W_EARLY, C_EARLY));
	put(W_TAIL,  branch(W_TAIL,  C_TAIL));
	put(W_NEXT,  branch(W_NEXT,  C_NEXT));
	put(W_LATE,  branch(W_LATE,  C_LATE));

	ppc_jit_block b_early = {}, b_tail = {}, b_next = {}, b_late = {};
	ppc_jit_block w_early = {}, w_tail = {}, w_next = {}, w_late = {};
	if (!require(compile(C_EARLY, b_early) && compile(C_TAIL, b_tail) &&
	             compile(C_NEXT,  b_next)  && compile(C_LATE, b_late) &&
	             compile(W_EARLY, w_early) && compile(W_TAIL, w_tail) &&
	             compile(W_NEXT,  w_next)  && compile(W_LATE, w_late), "initial-compile"))
		return false;
	if (!require(run_blk(w_early, W_EARLY, 0) == 0x0101u &&
	             run_blk(w_tail,  W_TAIL,  0) == 0x0102u &&
	             run_blk(w_next,  W_NEXT,  0) == 0x0201u &&
	             run_blk(w_late,  W_LATE,  0) == 0x0202u, "initial-markers"))
		return false;

	/* 1A: Non-overlapping DMA write AFTER translated code on the same 4 KiB page. */
	for (uint32_t off = 0x0200u; off < 0x0300u; off += 4u)
		put(P1 + off, 0xDEADBEEFu);
	ppc_jit_invalidation_effect eff_non = {};
	const uint32_t non_lo = mut_coarse_page ? P1 : (P1 + 0x0200u);
	const uint32_t non_hi = mut_coarse_page ? (P1 + 0x1000u) : (P1 + 0x0300u);
	ppc_jit_aarch64_invalidate_range_profiled(non_lo, non_hi, &eff_non);
	if (!require(eff_non.blocks_invalidated == 0 && eff_non.chains_reverted == 0 &&
	             ppc_jit_aarch64_has_block(C_EARLY) && ppc_jit_aarch64_has_block(C_TAIL),
	             "non-overlap-no-avoidable-inval"))
		return false;
	if (!require(run_blk(w_early, W_EARLY, 0) == 0x0101u &&
	             run_blk(w_tail,  W_TAIL,  0) == 0x0102u, "non-overlap-preserved"))
		return false;

	/* Measure the coarse page-invalidation contrast explicitly on P1 without changing code. */
	{
		ppc_jit_invalidation_effect eff_coarse = {};
		ppc_jit_aarch64_invalidate_range_profiled(P1, P1 + 0x1000u, &eff_coarse);
		avoidable_page_invals = eff_coarse.blocks_invalidated;
		if (!require(eff_coarse.blocks_invalidated == 2u && eff_coarse.chains_reverted == 2u,
		             "coarse-contrast-inval-count"))
			return false;
		ppc_jit_block re_early = {}, re_tail = {};
		const uint32_t *const wp0 = jit_cache_wp;
		if (!require(compile(C_EARLY, re_early) && compile(C_TAIL, re_tail), "coarse-republish"))
			return false;
		if (re_early.code != b_early.code) ++avoidable_page_recompiles;
		if (re_tail.code  != b_tail.code)  ++avoidable_page_recompiles;
		if (!require(reuse_on ? (avoidable_page_recompiles == 0u && jit_cache_wp == wp0)
		                      : (avoidable_page_recompiles == 2u), "coarse-contrast-recompiles"))
			return false;
		b_early = re_early; b_tail = re_tail;
	}

	/* 1B: Overlapping DMA write modifying translated code C_EARLY (0x0101 -> 0x0111). */
	put(C_EARLY, li(3, 0x0111u));
	ppc_jit_invalidation_effect eff_ovl = {};
	if (!mut_skip_overlap)
		ppc_jit_aarch64_invalidate_range_profiled(C_EARLY, C_EARLY + 8u, &eff_ovl);
	if (!mut_skip_overlap &&
	    !require(eff_ovl.blocks_invalidated == 1u && eff_ovl.chains_reverted == 1u &&
	             !ppc_jit_aarch64_has_block(C_EARLY) && ppc_jit_aarch64_has_block(C_TAIL),
	             "overlap-inval-exact"))
		return false;
	if (!ppc_jit_aarch64_has_block(C_EARLY)) {
		ppc_jit_block b_early2 = {};
		const uint64_t hits0 = jit_cr.hits;
		if (!require(compile(C_EARLY, b_early2) && b_early2.code != b_early.code &&
		             jit_cr.hits == hits0, "overlap-fresh-compile"))
			return false;
		++fresh_compiles;
		b_early = b_early2;
	}
	/* Dispatch through chained caller W_EARLY: catches stale chain or stale body. */
	if (!require(run_blk(w_early, W_EARLY, 0) == 0x0111u, "overlap-updated-marker"))
		return false;

	/* 1C: Page-crossing DMA write [P1+0xff0, P2+0x010) updating C_TAIL and C_NEXT
	 * while leaving C_EARLY (earlier on P1) and C_LATE (later on P2) untouched. */
	put(C_TAIL, li(3, 0x0122u));
	put(C_NEXT, li(3, 0x0221u));
	ppc_jit_invalidation_effect eff_cross = {};
	const uint32_t cross_hi = mut_skip_page2 ? P2 : (P2 + 0x0010u);
	ppc_jit_aarch64_invalidate_range_profiled(P1 + 0x0ff0u, cross_hi, &eff_cross);
	if (!mut_skip_page2 &&
	    !require(eff_cross.blocks_invalidated == 2u && eff_cross.chains_reverted == 2u &&
	             ppc_jit_aarch64_has_block(C_EARLY) && ppc_jit_aarch64_has_block(C_LATE) &&
	             !ppc_jit_aarch64_has_block(C_TAIL) && !ppc_jit_aarch64_has_block(C_NEXT),
	             "page-cross-inval-exact"))
		return false;
	if (!ppc_jit_aarch64_has_block(C_TAIL)) {
		ppc_jit_block b_tail2 = {};
		if (!require(compile(C_TAIL, b_tail2) && b_tail2.code != b_tail.code, "page-cross-tail-compile"))
			return false;
		++fresh_compiles;
		b_tail = b_tail2;
	}
	if (!ppc_jit_aarch64_has_block(C_NEXT)) {
		ppc_jit_block b_next2 = {};
		if (!require(compile(C_NEXT, b_next2) && b_next2.code != b_next.code, "page-cross-next-compile"))
			return false;
		++fresh_compiles;
		b_next = b_next2;
	}
	if (!require(run_blk(w_tail,  W_TAIL,  0) == 0x0122u &&
	             run_blk(w_next,  W_NEXT,  0) == 0x0221u &&
	             run_blk(w_early, W_EARLY, 0) == 0x0111u &&
	             run_blk(w_late,  W_LATE,  0) == 0x0202u, "page-cross-updated-markers"))
		return false;

	/* 1D: XLATE cross-page guarded chain with DMA writes: count compilations and
	 * inline guard exits separately. */
	{
		const uint32_t old_xl = ns_xlate_armed, old_s1 = ns_s1_jit_mode;
		const int old_cross = s_xl_cross_enabled;
		ns_xlate_armed = 1; ns_s1_jit_mode = 1; s_xl_cross_enabled = 1;
		ppc_jit_aarch64_flush();

		const uint32_t PA_X = base + 0x00326000u, PA_Y = base + 0x00327000u;
		const uint32_t EA_PX = 0x3d000000u, EA_PY = 0x3d001000u;
		const uint32_t EA_X = EA_PX + 0x0ff8u, EA_Y = EA_PY, EA_END = EA_PY + 0x0800u;
		const uint32_t KX = PA_X | 1u, KY = PA_Y | 1u;
		const uint32_t IR = 0x20u;
		uint32_t *memo = (uint32_t *)ns_xlate_jit_fetch_memo_entry(EA_Y);
		auto set_memo = [&](uint32_t tag, uint32_t key) {
			ns_xl_fc_record(*(ns_xl_fc_entry *)(void *)memo, tag, key, g_guest_tlb_fetch_epoch, 2u, 2u);
		};
		auto compile_xl = [&](uint32_t ea, uint32_t pa_page, uint32_t key, ppc_jit_block &blk) {
			blk = {};
			ppc_jit_aarch64_xlate_prepare(ea, key, ram + (pa_page - base));
			const bool ok = ppc_jit_aarch64_compile(ea, ram, size, &blk) && blk.code && blk.complete;
			ppc_jit_aarch64_xlate_done(ea, key);
			return ok;
		};
		auto restore_xl = [&]() {
			ns_xlate_armed = old_xl; ns_s1_jit_mode = old_s1; s_xl_cross_enabled = old_cross;
			ppc_jit_aarch64_flush();
		};
		put(PA_X + 0x0ff8u, li(3, 0x0003u));
		put(PA_X + 0x0ffcu, branch(EA_X + 4u, EA_Y));
		put(PA_Y + 0x0000u, li(4, 0x0301u));
		put(PA_Y + 0x0004u, branch(EA_Y + 4u, EA_END));

		ppc_jit_block y1 = {}, x1 = {}, y2 = {};
		if (!require(compile_xl(EA_Y, PA_Y, KY, y1) && compile_xl(EA_X, PA_X, KX, x1), "xl-dma-compile")) {
			restore_xl(); return false;
		}
		set_memo(EA_PY | 1u, KY);
		(void)run_blk(x1, EA_X, IR);
		if (!require(raw[PPCR_GPR(3) / 4] == 0x0003u && raw[PPCR_GPR(4) / 4] == 0x0301u &&
		             raw[PPCR_PC / 4] == EA_END, "xl-dma-chained-baseline")) {
			restore_xl(); return false;
		}
		/* Non-overlapping DMA after EA_Y: 0 compilations, 0 guard exits. */
		for (uint32_t off = 0x0200u; off < 0x0300u; off += 4u)
			put(PA_Y + off, 0xCAFEBABEu);
		ppc_jit_invalidation_effect eff_xl_non = {};
		ppc_jit_aarch64_invalidate_range_profiled(EA_PY + 0x0200u, EA_PY + 0x0300u, &eff_xl_non);
		(void)run_blk(x1, EA_X, IR);
		if (!require(eff_xl_non.blocks_invalidated == 0 && raw[PPCR_GPR(4) / 4] == 0x0301u &&
		             raw[PPCR_PC / 4] == EA_END, "xl-dma-non-overlap-stays-chained")) {
			restore_xl(); return false;
		}
		/* Epoch bump without invalidation: 1 guard exit, 0 compilations. */
		const uint64_t gf0 = s_xl_cross_guard_fail;
		g_guest_tlb_fetch_epoch++;
		(void)run_blk(x1, EA_X, IR);
		if (raw[PPCR_PC / 4] == EA_Y && raw[PPCR_GPR(4) / 4] == 0u)
			++guard_exits;
		if (!require(guard_exits == 1u &&
		             (s_jit_census != 1 || s_xl_cross_guard_fail == gf0 + 1u),
		             "xl-dma-guard-exit-separated")) {
			restore_xl(); return false;
		}
		set_memo(EA_PY | 1u, KY);
		/* Overlapping DMA on EA_Y (0x0301 -> 0x0302): 1 compilation, 0 stale dispatches. */
		put(PA_Y + 0x0000u, li(4, 0x0302u));
		ppc_jit_invalidation_effect eff_xl_ovl = {};
		ppc_jit_aarch64_invalidate_range_profiled(EA_Y, EA_Y + 8u, &eff_xl_ovl);
		if (!require(eff_xl_ovl.blocks_invalidated == 1u &&
		             compile_xl(EA_Y, PA_Y, KY, y2) && y2.code != y1.code, "xl-dma-overlap-recompile")) {
			restore_xl(); return false;
		}
		++fresh_compiles;
		(void)run_blk(x1, EA_X, IR);
		if (!require(raw[PPCR_GPR(3) / 4] == 0x0003u && raw[PPCR_GPR(4) / 4] == 0x0302u &&
		             raw[PPCR_PC / 4] == EA_END, "xl-dma-overlap-chained-updated")) {
			restore_xl(); return false;
		}
		restore_xl();
	}

	fprintf(stderr,
	        "[JIT-CONTENT-REUSE-SELFTEST] case=dma-inval non_overlap_inval=0 overlap_inval=1 "
	        "cross_page_inval=2 guard_exits=%llu fresh_compiles=%llu "
	        "avoidable_page_invals=%llu avoidable_page_recompiles=%llu PASS\n",
	        (unsigned long long)guard_exits, (unsigned long long)fresh_compiles,
	        (unsigned long long)avoidable_page_invals,
	        (unsigned long long)avoidable_page_recompiles);
	return true;
}

/* ---- Item 2: Executable page refill, remap, and reuse through aliases ---- */
static bool jit_test_exec_page_refill_remap_alias(uint8_t *ram, size_t size, powerpc_registers *regs)
{
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const char *mutant = getenv("JIT_SELFTEST_ALIAS_MUTANT");
	const bool mut_skip_alias_inval = mutant && strcmp(mutant, "skip-alias-inval") == 0;
	const bool mut_stale_remap_key  = mutant && strcmp(mutant, "stale-remap-key") == 0;

	const uint32_t old_xl = ns_xlate_armed, old_s1 = ns_s1_jit_mode;
	const int old_cross = s_xl_cross_enabled;
	ns_xlate_armed = 1; ns_s1_jit_mode = 1; s_xl_cross_enabled = 1;
	ppc_jit_aarch64_flush();

	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = (uint8_t)(word >> 24); p[1] = (uint8_t)(word >> 16);
		p[2] = (uint8_t)(word >> 8);  p[3] = (uint8_t)word;
	};
	auto li = [](uint32_t rd, uint16_t imm) { return (14u << 26) | (rd << 21) | imm; };
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	auto require = [](bool ok, const char *why) {
		if (!ok) fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] FAIL reason=alias:%s\n", why);
		return ok;
	};
	auto restore_xl = [&]() {
		ns_xlate_armed = old_xl; ns_s1_jit_mode = old_s1; s_xl_cross_enabled = old_cross;
		ppc_jit_aarch64_flush();
	};
	auto compile_xl = [&](uint32_t ea, uint32_t pa_page, uint32_t key, ppc_jit_block &blk) {
		blk = {};
		ppc_jit_aarch64_xlate_prepare(ea, key, ram + (pa_page - base));
		const bool ok = ppc_jit_aarch64_compile(ea, ram, size, &blk) && blk.code && blk.complete;
		ppc_jit_aarch64_xlate_done(ea, key);
		return ok;
	};
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t IR = 0x20u;
	auto run_ea = [&](const ppc_jit_block &b, uint32_t ea) {
		raw[PPCR_GPR(3) / 4] = 0; raw[PPCR_GPR(4) / 4] = 0;
		raw[PPCR_PC / 4] = ea;    raw[PPCR_MSR / 4] = IR;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
		return raw[PPCR_GPR(3) / 4];
	};

	const uint32_t PA_F  = base + 0x00330000u; /* shared physical page aliased at EA_A & EA_B */
	const uint32_t PA_F1 = base + 0x00331000u; /* remap source physical frame */
	const uint32_t PA_F2 = base + 0x00332000u; /* remap destination physical frame */
	const uint32_t PA_C  = base + 0x00333000u; /* caller page for cross-page chain */
	const uint32_t EA_A  = 0x3e000000u;
	const uint32_t EA_B  = 0x3e004000u;        /* distinct virtual alias of PA_F */
	const uint32_t EA_PX = 0x3e010000u;
	const uint32_t EA_PY = 0x3e011000u;
	const uint32_t EA_CALLER = EA_PX + 0x0ff8u;
	const uint32_t EA_TARGET = EA_PY;
	const uint32_t EA_END    = EA_PY + 0x0800u;
	const uint32_t K_F = PA_F | 1u, K_F1 = PA_F1 | 1u, K_F2 = PA_F2 | 1u, K_C = PA_C | 1u;

	uint64_t fresh_compiles = 0, guard_exits = 0;

	/* 2A: Three distinct programs refilled onto PA_F through aliases EA_A and EA_B. */
	const uint16_t markers[3] = { 0x1111u, 0x2222u, 0x3333u };
	ppc_jit_block blk_a = {}, blk_b = {};
	for (unsigned r = 0; r < 3; ++r) {
		put(PA_F + 0x0000u, li(3, markers[r]));
		put(PA_F + 0x0004u, 0x4e800020u); /* blr -> exits cleanly back to caller */
		if (r > 0) {
			/* Guest cache flush on alias EA_B plus cross-alias flush of EA_A. */
			ppc_jit_aarch64_invalidate_range(EA_B, EA_B + 0x0020u);
			if (!mut_skip_alias_inval)
				ppc_jit_aarch64_invalidate_range(EA_A, EA_A + 0x0020u);
		}
		if (!ppc_jit_aarch64_has_block(EA_A)) {
			ppc_jit_block next_a = {};
			if (!require(compile_xl(EA_A, PA_F, K_F, next_a), "refill-compile-a")) {
				restore_xl(); return false;
			}
			++fresh_compiles;
			blk_a = next_a;
		}
		if (!ppc_jit_aarch64_has_block(EA_B)) {
			ppc_jit_block next_b = {};
			if (!require(compile_xl(EA_B, PA_F, K_F, next_b), "refill-compile-b")) {
				restore_xl(); return false;
			}
			++fresh_compiles;
			blk_b = next_b;
		}
		raw[PPCR_LR / 4] = EA_END;
		const uint32_t got_a = run_ea(blk_a, EA_A);
		raw[PPCR_LR / 4] = EA_END;
		const uint32_t got_b = run_ea(blk_b, EA_B);
		if (!require(got_a == markers[r] && got_b == markers[r], "refill-alias-updated-marker")) {
			restore_xl(); return false;
		}
	}

	/* 2B: No-flush zero-and-refill control (explicitly OBSERVATIONAL, non-failing).
	 * Without icbi/invalidation, PowerPC leaves execution of modified instructions
	 * architecturally undefined; we record the emulator's behavior without asserting
	 * a hardware-required outcome. */
	put(PA_F + 0x0000u, 0x00000000u);
	put(PA_F + 0x0004u, 0x00000000u);
	put(PA_F + 0x0000u, li(3, 0x5555u));
	put(PA_F + 0x0004u, 0x4e800020u);
	raw[PPCR_LR / 4] = EA_END;
	const uint32_t obs_no_flush = run_ea(blk_a, EA_A);
	fprintf(stderr,
	        "[JIT-CONTENT-REUSE-SELFTEST] case=refill-no-flush [OBSERVATIONAL] "
	        "expected_new=5555 observed=%04x stale=%d compiles=0\n",
	        obs_no_flush, obs_no_flush != 0x5555u ? 1 : 0);

	/* 2C: Refill with unchanged physical mapping vs. remap to different physical frame
	 * behind a guarded cross-page chain (compiles vs. guard exits separated). */
	put(PA_C + 0x0ff8u, li(3, 0x000au));
	put(PA_C + 0x0ffcu, branch(EA_CALLER + 4u, EA_TARGET));
	put(PA_F1 + 0x0000u, li(4, 0x4111u));
	put(PA_F1 + 0x0004u, branch(EA_TARGET + 4u, EA_END));
	put(PA_F2 + 0x0000u, li(4, 0x4222u));
	put(PA_F2 + 0x0004u, branch(EA_TARGET + 4u, EA_END));

	uint32_t *memo = (uint32_t *)ns_xlate_jit_fetch_memo_entry(EA_TARGET);
	auto set_memo = [&](uint32_t tag, uint32_t key) {
		ns_xl_fc_record(*(ns_xl_fc_entry *)(void *)memo, tag, key, g_guest_tlb_fetch_epoch, 2u, 2u);
	};

	ppc_jit_block t1 = {}, caller = {}, t2 = {};
	if (!require(compile_xl(EA_TARGET, PA_F1, K_F1, t1) &&
	             compile_xl(EA_CALLER, PA_C,  K_C,  caller), "remap-initial-compile")) {
		restore_xl(); return false;
	}
	set_memo(EA_PY | 1u, K_F1);
	(void)run_ea(caller, EA_CALLER);
	if (!require(raw[PPCR_GPR(3) / 4] == 0x000au && raw[PPCR_GPR(4) / 4] == 0x4111u &&
	             raw[PPCR_PC / 4] == EA_END, "remap-initial-chained")) {
		restore_xl(); return false;
	}
	/* Refill unchanged physical mapping: epoch bump forces 1 guard exit (0 compiles),
	 * then refreshing memo with same K_F1 resumes chaining with 0 recompiles. */
	const uint64_t compiles_before_refill = fresh_compiles;
	g_guest_tlb_fetch_epoch++;
	(void)run_ea(caller, EA_CALLER);
	if (raw[PPCR_PC / 4] == EA_TARGET && raw[PPCR_GPR(4) / 4] == 0u)
		++guard_exits;
	if (!require(guard_exits == 1u && fresh_compiles == compiles_before_refill,
	             "refill-unchanged-guard-exit-no-compile")) {
		restore_xl(); return false;
	}
	set_memo(EA_PY | 1u, K_F1);
	(void)run_ea(caller, EA_CALLER);
	if (!require(raw[PPCR_GPR(4) / 4] == 0x4111u && raw[PPCR_PC / 4] == EA_END &&
	             fresh_compiles == compiles_before_refill, "refill-unchanged-rechained-zero-compile")) {
		restore_xl(); return false;
	}
	/* Remap EA_PY -> PA_F2 (new instructions 0x4222):
	 * Updating memo to K_F2 MUST refuse the K_F1 chain (guard exit +1, never stale 0x4111). */
	g_guest_tlb_fetch_epoch++;
	set_memo(EA_PY | 1u, mut_stale_remap_key ? K_F1 : K_F2);
	(void)run_ea(caller, EA_CALLER);
	if (raw[PPCR_PC / 4] == EA_TARGET && raw[PPCR_GPR(4) / 4] == 0u)
		++guard_exits;
	if (!require(guard_exits == 2u && raw[PPCR_GPR(4) / 4] == 0u && raw[PPCR_PC / 4] == EA_TARGET,
	             "remap-stale-target-refused")) {
		restore_xl(); return false;
	}
	/* Compile remapped target under K_F2 (1 fresh compile; relinks caller's guard literal). */
	if (!require(compile_xl(EA_TARGET, PA_F2, K_F2, t2) && t2.code != t1.code, "remap-new-compile")) {
		restore_xl(); return false;
	}
	++fresh_compiles;
	(void)run_ea(caller, EA_CALLER);
	if (!require(raw[PPCR_GPR(3) / 4] == 0x000au && raw[PPCR_GPR(4) / 4] == 0x4222u &&
	             raw[PPCR_PC / 4] == EA_END, "remap-updated-marker")) {
		restore_xl(); return false;
	}

	restore_xl();
	fprintf(stderr,
	        "[JIT-CONTENT-REUSE-SELFTEST] case=refill-remap-alias refills=3 "
	        "guard_exits=%llu fresh_compiles=%llu PASS\n",
	        (unsigned long long)guard_exits, (unsigned long long)fresh_compiles);
	return true;
}

/* ---- Item 3 (Layer B): MMIO across 4 KiB guest pages inside one 16 KiB host page
 *      comparing cold Mach-fault path and fast backpatched JIT thunk path ---- */
#if defined(NS_MMIO_BACKPATCH) && defined(_STRUCT_ARM_THREAD_STATE64)
struct JitMmioBoundaryDevState {
	uint32_t base;
	uint32_t tag;
	unsigned reads;
	unsigned writes;
	uint32_t last_read_addr;
	unsigned last_read_size;
	uint32_t last_write_addr;
	unsigned last_write_size;
	uint64_t last_write_val;
};

static uint64_t jit_mmio_bnd_read(void *opaque, uint32_t addr, unsigned size)
{
	auto *s = static_cast<JitMmioBoundaryDevState *>(opaque);
	s->reads++;
	s->last_read_addr = addr;
	s->last_read_size = size;
	const uint32_t off = addr - s->base;
	const uint32_t val = (s->tag << 16) | (off & 0xffffu);
	if (size == 1u) return val & 0xffu;
	if (size == 2u) return val & 0xffffu;
	return val;
}

static void jit_mmio_bnd_write(void *opaque, uint32_t addr, unsigned size, uint64_t v)
{
	auto *s = static_cast<JitMmioBoundaryDevState *>(opaque);
	s->writes++;
	s->last_write_addr = addr;
	s->last_write_size = size;
	s->last_write_val = v;
}

static bool jit_test_mmio_guest_page_boundary(void)
{
	JitCompilerState jit{};
	const size_t host_pg = (size_t)getpagesize();
	const char *mutant = getenv("JIT_SELFTEST_MMIO_BOUNDARY_MUTANT");
	const bool mut_double_off  = mutant && strcmp(mutant, "double-offset") == 0;
	const bool mut_wrong_end   = mutant && strcmp(mutant, "wrong-endian") == 0;
	const bool mut_dup_cb      = mutant && strcmp(mutant, "dup-callback") == 0;

	auto require = [](bool ok, const char *why) {
		if (!ok) fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] FAIL reason=mmio-boundary:%s\n", why);
		return ok;
	};
#if defined(__APPLE__) && defined(__aarch64__)
	if (!require(host_pg == 0x4000u, "apple-silicon-16k-host-page"))
		return false;
#endif
	/* Two adjacent 4 KiB guest pages inside ONE 16 KiB host page [0xF3010000, 0xF3014000). */
	const uint32_t HOST_PG_BASE = 0xF3010000u;
	const uint32_t P0_BASE = HOST_PG_BASE + 0x0000u; /* [0xF3010000, 0xF3011000) */
	const uint32_t P1_BASE = HOST_PG_BASE + 0x1000u; /* [0xF3011000, 0xF3012000) */
	const uint32_t ADDR_LO = P0_BASE + 0x0ffcu;      /* last 4B of guest page 0 */
	const uint32_t ADDR_HI = P1_BASE + 0x0000u;      /* first 4B of guest page 1 */
	if (!require((ADDR_LO & ~(uint32_t)(host_pg - 1u)) == (ADDR_HI & ~(uint32_t)(host_pg - 1u)) &&
	             (ADDR_LO & ~0xfffu) != (ADDR_HI & ~0xfffu), "same-host-page-different-guest-page"))
		return false;

	JitMmioBoundaryDevState st_p0 = { P0_BASE, 0xA100u, 0, 0, 0, 0, 0, 0, 0 };
	JitMmioBoundaryDevState st_p1 = { P1_BASE, 0xB200u, 0, 0, 0, 0, 0, 0, 0 };
	static MMIODevice dev_p0 = { "mmio-bnd-p0", NULL, jit_mmio_bnd_read, jit_mmio_bnd_write, NULL };
	static MMIODevice dev_p1 = { "mmio-bnd-p1", NULL, jit_mmio_bnd_read, jit_mmio_bnd_write, NULL };
	dev_p0.opaque = &st_p0;
	dev_p1.opaque = &st_p1;

	MMIOBusReset();
	if (!require(MMIOBusRegister(P0_BASE, 0x1000u, MMIO_TRAPPED, &dev_p0) &&
	             MMIOBusRegister(P1_BASE, 0x1000u, MMIO_TRAPPED, &dev_p1), "register-two-4k-pages"))
		return false;
	MMIOBusActivate();
	MMIOMachFaultSetSitePolicy(true);
	ppc_jit_aarch64_flush();

	/* Emit two real JIT sites: paired-REV 32-bit load (lwz) and 32-bit store (stw). */
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *const first = jit.emit.code_ptr;
	uint32_t *entry_ld = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
	a64_mov_reg(jit.emit, 19, 1);
	uint32_t *site_ld = jit.emit.code_ptr;
	a64_ldr_w_reg(jit.emit, 2, 19, 0);               /* ldr w2, [x19, w0, uxtw] */
	emit32(jit, 0x5AC00800u | (2u << 5) | 2u);       /* rev w2, w2 */
	emit32(jit, 0x2A0203E0u);                        /* mov w0, w2 */
	a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);

	uint32_t *entry_st = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
	a64_mov_reg(jit.emit, 19, 1);
	emit32(jit, 0x5AC00800u | (2u << 5) | 2u);       /* rev w2, w2 */
	uint32_t *site_st = jit.emit.code_ptr;
	a64_str_w_reg(jit.emit, 2, 19, 0);               /* str w2, [x19, w0, uxtw] */
	a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	jit_cache_wp = jit.emit.code_ptr;
	const size_t code_bytes = (size_t)(jit.emit.code_ptr - first) * 4u;
	jit_cache_flush(first, code_bytes);
	jit_cache_end_write(first, code_bytes);

	auto cleanup = [&]() {
		MMIOBusReset();
		MMIOMachFaultSetSitePolicy(mmio_patch_reach_enabled());
		ppc_jit_aarch64_flush();
	};
	auto mutate_addr = [&](uint32_t a) {
		return mut_double_off ? (a + (a & 0x3fffu)) : a;
	};

	const uint32_t want_lo = (0xA100u << 16) | 0x0ffcu;
	const uint32_t want_hi = (0xB200u << 16) | 0x0000u;
	const uint32_t st_val_lo = 0x12345678u;
	const uint32_t st_val_hi = 0x89ABCDEFu;
	static uint8_t dummy_arena[64];
	const uint64_t arena_base = (uint64_t)(uintptr_t)dummy_arena;

	/* Phase 1 (Cold Mach fault path): drive 7 warming faults alternating across
	 * ADDR_LO (guest page 0) and ADDR_HI (guest page 1), then 8th fault backpatches. */
	for (unsigned f = 1; f <= 8; ++f) {
		const bool is_hi = (f % 2u) == 0u;
		const uint32_t gaddr = mutate_addr(is_hi ? ADDR_HI : ADDR_LO);
		const uint32_t want_arch = is_hi ? want_hi : want_lo;
		auto &tgt = is_hi ? st_p1 : st_p0;
		auto &sib = is_hi ? st_p0 : st_p1;
		st_p0.reads = st_p1.reads = 0;

		arm_thread_state64_t ts = {};
		arm_thread_state64_set_pc_fptr(ts, site_ld);
		ts.__x[0] = gaddr;
		ts.__x[19] = arena_base;
		ts.__x[2] = 0xDEADDEADDEADDEADull;
		if (!require(MMIOMachFaultDispatch(gaddr, &ts), "cold-load-dispatch")) {
			cleanup(); return false;
		}
		if (f < 8u) {
			const uint32_t got_arch = mut_wrong_end ? (uint32_t)ts.__x[2]
			                                        : __builtin_bswap32((uint32_t)ts.__x[2]);
			if (!require(tgt.reads == 1u && sib.reads == 0u &&
			             tgt.last_read_addr == (is_hi ? ADDR_HI : ADDR_LO) &&
			             tgt.last_read_size == 4u && got_arch == want_arch,
			             "cold-load-exact-addr-order-count")) {
				cleanup(); return false;
			}
		} else {
			/* 8th fault backpatches site_ld without invoking device callback. */
			if (!require(tgt.reads == 0u && sib.reads == 0u &&
			             (uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)site_ld,
			             "load-backpatch-no-dup-callback")) {
				cleanup(); return false;
			}
		}
	}
	/* Also warm + backpatch site_st on fault 8. */
	for (unsigned f = 1; f <= 8; ++f) {
		const bool is_hi = (f % 2u) == 0u;
		const uint32_t gaddr = mutate_addr(is_hi ? ADDR_HI : ADDR_LO);
		const uint32_t val = is_hi ? st_val_hi : st_val_lo;
		auto &tgt = is_hi ? st_p1 : st_p0;
		auto &sib = is_hi ? st_p0 : st_p1;
		st_p0.writes = st_p1.writes = 0;

		arm_thread_state64_t ts = {};
		arm_thread_state64_set_pc_fptr(ts, site_st);
		ts.__x[0] = gaddr;
		ts.__x[19] = arena_base;
		ts.__x[2] = mut_wrong_end ? val : __builtin_bswap32(val);
		if (!require(MMIOMachFaultDispatch(gaddr, &ts), "cold-store-dispatch")) {
			cleanup(); return false;
		}
		if (f < 8u) {
			if (!require(tgt.writes == 1u && sib.writes == 0u &&
			             tgt.last_write_addr == (is_hi ? ADDR_HI : ADDR_LO) &&
			             tgt.last_write_size == 4u && tgt.last_write_val == val,
			             "cold-store-exact-addr-order-count")) {
				cleanup(); return false;
			}
		} else {
			if (!require(tgt.writes == 0u && sib.writes == 0u &&
			             (uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)site_st,
			             "store-backpatch-no-dup-callback")) {
				cleanup(); return false;
			}
		}
	}

	/* Phase 2 (Fast backpatched JIT thunk path): execute both patched blocks
	 * directly on BOTH sides of the 4 KiB guest boundary inside the 16 KiB host page. */
	auto fn_ld = (uint64_t (*)(uint64_t, uint64_t))(void *)entry_ld;
	auto fn_st = (void (*)(uint64_t, uint64_t, uint64_t))(void *)entry_st;

	for (int side = 0; side < 2; ++side) {
		const uint32_t gaddr = side ? ADDR_HI : ADDR_LO;
		const uint32_t want_arch = side ? want_hi : want_lo;
		const uint32_t st_val = side ? st_val_hi : st_val_lo;
		auto &tgt = side ? st_p1 : st_p0;
		auto &sib = side ? st_p0 : st_p1;

		st_p0.reads = st_p1.reads = 0;
		const uint32_t raw_got = (uint32_t)fn_ld(mutate_addr(gaddr), arena_base);
		if (mut_dup_cb)
			(void)fn_ld(mutate_addr(gaddr), arena_base);
		const uint32_t got = mut_wrong_end ? __builtin_bswap32(raw_got) : raw_got;
		if (!require(tgt.reads == 1u && sib.reads == 0u &&
		             tgt.last_read_addr == gaddr && tgt.last_read_size == 4u &&
		             got == want_arch, "fast-thunk-load-exact-addr-order-count")) {
			cleanup(); return false;
		}

		st_p0.writes = st_p1.writes = 0;
		fn_st(mutate_addr(gaddr), arena_base, mut_wrong_end ? __builtin_bswap32(st_val) : st_val);
		if (mut_dup_cb)
			fn_st(mutate_addr(gaddr), arena_base, st_val);
		if (!require(tgt.writes == 1u && sib.writes == 0u &&
		             tgt.last_write_addr == gaddr && tgt.last_write_size == 4u &&
		             tgt.last_write_val == st_val, "fast-thunk-store-exact-addr-order-count")) {
			cleanup(); return false;
		}
	}

	cleanup();
	fprintf(stderr,
	        "[JIT-CONTENT-REUSE-SELFTEST] case=mmio-guest-boundary host_page=0x%zx "
	        "fast_and_slow=PASS\n", host_pg);
	return true;
}
#endif

/* ---- Item 4: Host register preservation (x19..x28, low halves of v8..v15) ---- */
static bool jit_test_host_reg_preservation(uint8_t *ram, size_t size, powerpc_registers *regs)
{
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const char *mutant = getenv("JIT_SELFTEST_HOST_REG_MUTANT");
	const bool mut_x23     = mutant && strcmp(mutant, "clobber-x23") == 0;
	const bool mut_d11     = mutant && strcmp(mutant, "clobber-d11") == 0;
	const bool mut_bypass  = mutant && strcmp(mutant, "bypass-invoke-dreg") == 0;

	const uint64_t seed_x[10] = {
		0x19190000dead0019ull, 0x20200000dead0020ull,
		0x21210000dead0021ull, 0x22220000dead0022ull,
		0x23230000dead0023ull, 0x24240000dead0024ull,
		0x25250000dead0025ull, 0x26260000dead0026ull,
		0x27270000dead0027ull, 0x28280000dead0028ull
	};
	const uint64_t seed_d[8] = {
		0x40080000cafe0008ull, 0x40090000cafe0009ull,
		0x400a0000cafe000aull, 0x400b0000cafe000bull,
		0x400c0000cafe000cull, 0x400d0000cafe000dull,
		0x400e0000cafe000eull, 0x400f0000cafe000full
	};

	auto check_preserved = [&](const char *phase, const uint64_t out_x[10], const uint64_t out_d[8]) {
		for (int i = 0; i < 10; ++i) {
			if (out_x[i] != seed_x[i]) {
				fprintf(stderr,
				        "[JIT-CONTENT-REUSE-SELFTEST] FAIL reason=host-reg:%s:x%d "
				        "got=%016llx want=%016llx\n",
				        phase, 19 + i, (unsigned long long)out_x[i],
				        (unsigned long long)seed_x[i]);
				return false;
			}
		}
		for (int i = 0; i < 8; ++i) {
			if (out_d[i] != seed_d[i]) {
				fprintf(stderr,
				        "[JIT-CONTENT-REUSE-SELFTEST] FAIL reason=host-reg:%s:d%d "
				        "got=%016llx want=%016llx\n",
				        phase, 8 + i, (unsigned long long)out_d[i],
				        (unsigned long long)seed_d[i]);
				return false;
			}
		}
		return true;
	};
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = (uint8_t)(word >> 24); p[1] = (uint8_t)(word >> 16);
		p[2] = (uint8_t)(word >> 8);  p[3] = (uint8_t)word;
	};
	auto addi = [](uint32_t rd, uint32_t ra, uint16_t imm) {
		return (14u << 26) | (rd << 21) | (ra << 16) | imm;
	};
	auto fadd = [](uint32_t fd, uint32_t fa, uint32_t fb) {
		return (63u << 26) | (fd << 21) | (fa << 16) | (fb << 11) | (21u << 1);
	};
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	auto compile = [&](uint32_t at, ppc_jit_block &b) {
		b = {};
		return ppc_jit_aarch64_compile(at, ram, size, &b) && b.code && b.complete;
	};
	auto require = [](bool ok, const char *why) {
		if (!ok) fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] FAIL reason=host-reg:%s\n", why);
		return ok;
	};

	uint8_t *raw_bytes = (uint8_t *)(void *)regs;
	uint32_t *raw = (uint32_t *)(void *)regs;
	auto set_fpr = [&](unsigned f, double val) {
		memcpy(raw_bytes + PPCR_FPR(f), &val, sizeof(val));
	};
	auto get_fpr_bits = [&](unsigned f) {
		uint64_t bits = 0;
		memcpy(&bits, raw_bytes + PPCR_FPR(f), sizeof(bits));
		return bits;
	};
	auto seed_guest_fp = [&]() {
		raw[PPCR_MSR / 4] = 0x2000u; /* MSR[FP]=1 */
		raw[PPCR_FPSCR / 4] = 0u;
		for (unsigned f = 0; f < 20; ++f)
			set_fpr(f, (double)(f + 1u));
	};

	/* Direct mutant controls for x23 and d11. */
	if (mut_x23) {
		uint64_t ox[10] = {}, od[8] = {};
		jit_host_reg_probe_call(jit_host_reg_mutant_clobber_x23, NULL, NULL, seed_x, seed_d, ox, od);
		return check_preserved("mutant-x23", ox, od);
	}
	if (mut_d11) {
		uint64_t ox[10] = {}, od[8] = {};
		jit_host_reg_probe_call(jit_host_reg_mutant_clobber_d11, NULL, NULL, seed_x, seed_d, ox, od);
		return check_preserved("mutant-d11", ox, od);
	}

	const uint32_t BLK_ORD   = base + 0x00340000u;
	const uint32_t BLK_CH_A  = base + 0x00340400u;
	const uint32_t BLK_CH_B  = base + 0x00340600u;
	const uint32_t BLK_HFP   = base + 0x00340800u;
	const uint32_t BLK_HINTR = base + 0x00340c00u;
	const uint32_t EXIT_ORD  = base + 0x00342000u;
	const uint32_t EXIT_CH   = base + 0x00342100u;
	const uint32_t EXIT_HFP  = base + 0x00342200u;

	ppc_jit_aarch64_flush();

	/* 4A: Ordinary return — 10 distinct GPRs (churns x21..x28) + 10 distinct FPRs
	 * (forces allocation across v8..v15 under 24-reg unified FP/VR RA). */
	{
		uint32_t pc = BLK_ORD;
		for (unsigned r = 3; r <= 12; ++r) {
			put(pc, addi(r, r, (uint16_t)r));
			pc += 4u;
		}
		for (unsigned f = 0; f < 10; ++f) {
			put(pc, fadd(f, f, (f + 1u) % 10u));
			pc += 4u;
		}
		put(pc, branch(pc, EXIT_ORD));

		ppc_jit_block blk = {};
		if (!require(compile(BLK_ORD, blk), "compile-ordinary"))
			return false;
		for (unsigned r = 3; r <= 12; ++r) raw[PPCR_GPR(r) / 4] = 100u * r;
		seed_guest_fp();
		raw[PPCR_PC / 4] = BLK_ORD;
		uint64_t ox[10] = {}, od[8] = {};
		jit_host_reg_probe_call(mut_bypass ? jit_host_reg_invoke_raw_bypass
		                                   : jit_host_reg_invoke_sanctioned,
		                        (void *)blk.code, regs, seed_x, seed_d, ox, od);
		if (!check_preserved("ordinary", ox, od))
			return false;
		if (!require(raw[PPCR_PC / 4] == EXIT_ORD && raw[PPCR_GPR(12) / 4] == 1212u,
		             "ordinary-arch-result"))
			return false;
	}

	/* 4B: Chained exit — Block A compiles and chains directly into Block B. */
	{
		uint32_t pc_b = BLK_CH_B;
		for (unsigned r = 13; r <= 20; ++r) {
			put(pc_b, addi(r, r, 5u));
			pc_b += 4u;
		}
		for (unsigned f = 8; f < 16; ++f) {
			put(pc_b, fadd(f, f, f - 8u));
			pc_b += 4u;
		}
		put(pc_b, branch(pc_b, EXIT_CH));

		uint32_t pc_a = BLK_CH_A;
		for (unsigned r = 3; r <= 10; ++r) {
			put(pc_a, addi(r, r, 3u));
			pc_a += 4u;
		}
		for (unsigned f = 0; f < 8; ++f) {
			put(pc_a, fadd(f, f, f + 1u));
			pc_a += 4u;
		}
		put(pc_a, branch(pc_a, BLK_CH_B));

		ppc_jit_block blk_b = {}, blk_a = {};
		if (!require(compile(BLK_CH_B, blk_b) && compile(BLK_CH_A, blk_a), "compile-chained"))
			return false;
		bool chain_patched = false;
		for (int i = 0; i < chain_site_pool_next; ++i) {
			if (chain_site_pool[i].active && chain_site_pool[i].owner_code == blk_a.code &&
			    chain_site_pool[i].target_pc == BLK_CH_B && chain_site_pool[i].patched)
				chain_patched = true;
		}
		if (!require(chain_patched, "chained-site-actually-patched"))
			return false;

		for (unsigned r = 3; r <= 20; ++r) raw[PPCR_GPR(r) / 4] = 10u * r;
		seed_guest_fp();
		raw[PPCR_PC / 4] = BLK_CH_A;
		uint64_t ox[10] = {}, od[8] = {};
		jit_host_reg_probe_call(jit_host_reg_invoke_sanctioned,
		                        (void *)blk_a.code, regs, seed_x, seed_d, ox, od);
		if (!check_preserved("chained", ox, od))
			return false;
		if (!require(raw[PPCR_PC / 4] == EXIT_CH &&
		             raw[PPCR_GPR(3) / 4] == 33u && raw[PPCR_GPR(20) / 4] == 205u,
		             "chained-arch-result"))
			return false;
	}

	/* 4C: Mid-block C helper fallback (fadd +Inf + -Inf -> ns_jit_fp_slow_tramp -> returns
	 * into the same JIT block and finishes subsequent GPR + FPR work). */
	{
		uint32_t pc = BLK_HFP;
		for (unsigned r = 3; r <= 10; ++r) {
			put(pc, addi(r, r, 1u));
			pc += 4u;
		}
		for (unsigned f = 3; f < 10; ++f) {
			put(pc, fadd(f, f, f + 1u));
			pc += 4u;
		}
		put(pc, fadd(0, 1, 2)); /* +Inf + -Inf -> mid-block ns_jit_fp_slow_tramp */
		pc += 4u;
		put(pc, addi(12, 3, 7u));
		pc += 4u;
		put(pc, branch(pc, EXIT_HFP));

		ppc_jit_block blk = {};
		if (!require(compile(BLK_HFP, blk), "compile-helper-fp"))
			return false;
		for (unsigned r = 3; r <= 12; ++r) raw[PPCR_GPR(r) / 4] = r;
		seed_guest_fp();
		const uint64_t pos_inf = 0x7ff0000000000000ull;
		const uint64_t neg_inf = 0xfff0000000000000ull;
		memcpy(raw_bytes + PPCR_FPR(1), &pos_inf, 8u);
		memcpy(raw_bytes + PPCR_FPR(2), &neg_inf, 8u);
		raw[PPCR_PC / 4] = BLK_HFP;
		uint64_t ox[10] = {}, od[8] = {};
		jit_host_reg_probe_call(jit_host_reg_invoke_sanctioned,
		                        (void *)blk.code, regs, seed_x, seed_d, ox, od);
		if (!check_preserved("helper-fp", ox, od))
			return false;
		const uint64_t f0_bits = get_fpr_bits(0);
		const bool is_qnan = ((f0_bits & 0x7ff0000000000000ull) == 0x7ff0000000000000ull) &&
		                     ((f0_bits & 0x000fffffffffffffull) != 0ull);
		if (!require(raw[PPCR_PC / 4] == EXIT_HFP && raw[PPCR_GPR(12) / 4] == 11u && is_qnan,
		             "helper-fp-arch-result"))
			return false;
	}

	/* 4D: End-of-block interpreter helper fallback (emit_inline_interp_call ->
	 * ppc_jit_interp_one(mfpvr r11) -> emit_bare_epilogue). */
	{
		uint32_t pc = BLK_HINTR;
		for (unsigned r = 3; r <= 10; ++r) {
			put(pc, addi(r, r, 2u));
			pc += 4u;
		}
		for (unsigned f = 0; f < 10; ++f) {
			put(pc, fadd(f, f, (f + 1u) % 10u));
			pc += 4u;
		}
		const uint32_t mfpvr_r11 = 0x7D7F42A6u; /* mfspr r11, 287 (SPR_PVR) */
		put(pc, mfpvr_r11);
		pc += 4u;
		const uint32_t expected_next_pc = pc;

		ppc_jit_block blk = {};
		if (!require(compile(BLK_HINTR, blk), "compile-helper-interp"))
			return false;
		for (unsigned r = 3; r <= 11; ++r) raw[PPCR_GPR(r) / 4] = r;
		raw[PPCR_GPR(11) / 4] = 0u;
		seed_guest_fp();
		raw[PPCR_PC / 4] = BLK_HINTR;
		uint64_t ox[10] = {}, od[8] = {};
		jit_host_reg_probe_call(jit_host_reg_invoke_sanctioned,
		                        (void *)blk.code, regs, seed_x, seed_d, ox, od);
		if (!check_preserved("helper-interp", ox, od))
			return false;
		if (!require(raw[PPCR_PC / 4] == expected_next_pc &&
		             raw[PPCR_GPR(3) / 4] == 5u && raw[PPCR_GPR(11) / 4] != 0u,
		             "helper-interp-arch-result"))
			return false;
	}

	ppc_jit_aarch64_flush();
	fprintf(stderr,
	        "[JIT-CONTENT-REUSE-SELFTEST] case=host-reg-preserve "
	        "ordinary=PASS chained=PASS helper_fp=PASS helper_interp=PASS PASS\n");
	return true;
}

#endif /* defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS) */
