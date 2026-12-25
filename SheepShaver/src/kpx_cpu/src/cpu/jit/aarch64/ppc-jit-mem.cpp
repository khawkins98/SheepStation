#include "ppc-jit-internal.h"

#ifdef __aarch64__
/* Load the guest-memory base into RMEMBASE for the block starting at block_pc.
 * For REAL (JIT_MEM_BASE==0) this is a single MOVZ #0 so [RMEMBASE, EA]==[EA].
 * Under HEAVY, arena-emulator blocks load NATMEM_EMU instead of NATMEM. */
/* #1620 T1a W-J lane of the block being translated (set here, read by emit_shadow_base's
 * redirect tail to pick its executed-access counter). Compile policy x selected base, so
 * arena (NATMEM_EMU) and non-arena (NATMEM) accesses and the canonical lane never share a
 * counter. Bookkeeping only: it never changes the selected base or the emitted address. */
unsigned s_edp_redirect_emit_lane = 0;

#if !defined(PPC_JIT_STANDALONE_HARNESS)
#endif

/* #3174 (NS_JIT_DR0_KEEP_COMPACT): true while the block being translated loaded
 * RMEMBASE = JIT_MEM_BASE (every non-arena block).  Read only by the compact DR=0
 * keep target in emit_shadow_base; any other x19 writer (canonical fixture) clears it. */
bool s_dr0c_block_base_is_jit_mem = false;
void emit_load_mem_base(JitCompilerState &jit, uint32_t block_pc) {
	uint64_t base = JIT_MEM_BASE;
	if (ns_m18_natmem_emu_base &&
	    block_pc >= NS_M18_ARENA_LO && block_pc < NS_M18_ARENA_HI)
		base = ns_m18_natmem_emu_base;   // arena emulator block -> 68k-low-mem base
	s_dr0c_block_base_is_jit_mem = base == (uint64_t)JIT_MEM_BASE;
	{
		const bool canonical = s_jit_compile_policy && s_jit_compile_policy->canonical;
		const bool arena = ns_m18_natmem_emu_base && base == ns_m18_natmem_emu_base;
		s_edp_redirect_emit_lane = (canonical ? 2u : 0u) + (arena ? 1u : 0u);
	}
	emit_load_imm64(jit, RMEMBASE, base);
}

/* Selector-4 installs one bounded logical/physical shadow interval.  x9-x11 are
 * reserved codegen temporaries: x9 preserves NZCV, x10 is the selected base,
 * and x11 is scratch.  Every guest data access resolves independently because
 * unrelated BAT aliases must retain the legacy NATMEM base. */

/* View-split probe (#1151, default-off via NS_M18_SHADOW_JIT_PROBE).  Question:
 * does a JIT-compiled block ever take the shadow-SELECTED read path at runtime
 * (base = natmem_emu_base + ea, the UNtranslated arena-logical cell) under an
 * active SUBPAGE shadow?  Under SUBPAGE no host alias was installed, so that read
 * disagrees with the interpreter arena path (which applies +pa-ea); if a JIT
 * block takes it, the JIT/interp subpage view-split is LIVE.  The probe is a
 * single extra STR of the (live) EA to a global, emitted only in the already-
 * taken selected path; it never alters the selected base or any flag.  A nonzero
 * probe_ea after a boot = fired; the EA says interior vs sub-host-page fringe. */
extern "C" { volatile uint32_t ns_m18_shadow_jit_probe_ea = 0xFFFFFFFFu; }
int s_shadow_jit_probe = -1;
/* Opt-in route census. These are runtime attempts at the emitted address
 * selection, not completed guest memory accesses: a later split or fault may
 * still change or stop the access. The publisher installs one boot-lifetime
 * geometry before setting active_flag, so the post row has one mode. */
static int s_shadow_access_census = -1;
static uint64_t s_shadow_jit_attempts[2][2]; /* [pre=0/post=1][read=0/write=1] */
static uint64_t s_shadow_jit_selected[2];   /* [read=0/write=1], post only */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#endif
static void ns_shadow_access_jit_summary(void)
{
	const uint64_t pre = s_shadow_jit_attempts[0][0] + s_shadow_jit_attempts[0][1];
	const uint64_t post = s_shadow_jit_attempts[1][0] + s_shadow_jit_attempts[1][1];
	const uint64_t selected = s_shadow_jit_selected[0] + s_shadow_jit_selected[1];
	fprintf(stderr, "[SHADOW-ACCESS] lane=jit-native-base phase=pre status=%s attempts=%llu "
	        "reads=%llu writes=%llu selected=not-applicable\n",
	        pre ? "LIVE" : "NON-MEASUREMENT", (unsigned long long)pre,
	        (unsigned long long)s_shadow_jit_attempts[0][0],
	        (unsigned long long)s_shadow_jit_attempts[0][1]);
	fprintf(stderr, "[SHADOW-ACCESS] lane=jit-native-base phase=post mode=%s status=%s "
	        "attempts=%llu reads=%llu writes=%llu selected=%llu "
	        "selected_reads=%llu selected_writes=%llu "
	        "fallback=%llu scope=base-selection-attempts\n",
	        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE ? "SUBPAGE" :
	        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_HOST_ALIAS ? "HOST_ALIAS" :
	        "UNKNOWN", post ? "LIVE" : "NON-MEASUREMENT",
	        (unsigned long long)post,
	        (unsigned long long)s_shadow_jit_attempts[1][0],
	        (unsigned long long)s_shadow_jit_attempts[1][1],
	        (unsigned long long)selected,
	        (unsigned long long)s_shadow_jit_selected[0],
	        (unsigned long long)s_shadow_jit_selected[1],
	        (unsigned long long)(post - selected));
}

bool ns_shadow_access_census_enabled()
{
	if (__builtin_expect(s_shadow_access_census < 0, false)) {
		const char *e = getenv("NS_M18_SHADOW_ACCESS_CENSUS");
		s_shadow_access_census = (e && strcmp(e, "1") == 0) ? 1 : 0;
		if (s_shadow_access_census) {
			atexit(ns_shadow_access_jit_summary);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			atexit(ns_shadow_ijit_scalar_summary);
#endif
		}
	}
	return s_shadow_access_census == 1;
}

/* x9 holds saved NZCV and x10 holds the candidate data base here. Preserve
 * x10/x11 while using them for a non-atomic counter bump; ADD leaves NZCV
 * intact. Only the emulation thread executes these emitted data accesses. */
static void emit_shadow_access_bump(JitCompilerState &jit, uint64_t *cell)
{
	a64_stp_pre(jit.emit, RSHADOW_BASE, RSHADOW_TMP, A64_SP, -16);
	emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)cell);
	emit32(jit, 0xF9400000u | (RSHADOW_BASE << 5) | RSHADOW_TMP); /* LDR X11,[X10] */
	emit32(jit, 0x91000400u | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* ADD X11,X11,#1 */
	emit32(jit, 0xF9000000u | (RSHADOW_BASE << 5) | RSHADOW_TMP); /* STR X11,[X10] */
	a64_ldp_post(jit.emit, RSHADOW_BASE, RSHADOW_TMP, A64_SP, 16);
}
void ns_m18_shadow_jit_probe_summary(void)
{
	const uint32_t ea = ns_m18_shadow_jit_probe_ea;
	if (ea == 0xFFFFFFFFu) {
		fprintf(stderr, "[SHADOW-JIT-PROBE] never fired: no JIT-compiled DR-on "
		        "shadow-window access executed (view-split is cosmetic)\n");
		return;
	}
	const NsVmShadowActiveGeometry &g = ns_m18_vm_shadow_geometry;
	const uint32_t host_page = 0x4000u;
	const uint32_t in_lo = (g.ea + host_page - 1u) & ~(host_page - 1u);
	const uint32_t in_hi = (g.ea + g.size) & ~(host_page - 1u);
	const char *where = (ea >= in_lo && ea < in_hi) ? "INTERIOR(16K-aliasable)"
	                  : (ea >= g.ea + g.size)        ? "PHYS-TAIL"
	                  :                                 "FRINGE(sub-host-page)";
	fprintf(stderr, "[SHADOW-JIT-PROBE] FIRED sample_ea=%08x zone=%s "
	        "geom.ea=%08x size=%08x union_end=%08x mode=%u -> JIT/interp view-split is LIVE\n",
	        ea, where, g.ea, g.size, g.union_end, g.mode);
}


#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* ==========================================================================
 * #1621 S0 legacy/canonical JIT lane census (NS_M18_FLATMAP_CENSUS_LANES=jit,
 * DEFAULT OFF).  Census, arming, draining and report: ppc-execute.cpp (search
 * "NS_M18_FLATMAP_CENSUS_LANES"); counter layout: fmc_lanes_core.h.
 *
 * Technical: every JIT data access forms its host address as [x10, Wea] in
 * emit_shadow_base.  When the lane is armed at TRANSLATION time, this appends,
 * after that function's last instruction (x10 = the final base, flags already
 * restored, x9 dead -- see its contract):
 *     MRS  X9,NZCV ; LDR W11,[RSTATE,#MSR] ; TBZ W11,#4,dr0 ; STP X10,X11,[SP,#-16]!
 *     [width>1] AND W11,Wea,#0xfff ; CMP W11,#(0x1000-width) ; B.LS 1f
 *               LDR X10,=&straddle[lane][rw] ; LDR X11,[X10] ; ADD ; STR ; LDR X10,[SP]
 *  1: CMP X10,X19 ; LDR X10,=cells[same][rw] ; B.EQ 2f ; LDR X10,=cells[alt][rw]
 *  2: UBFX W11,Wea,#12,#20 ; ADD X10,X10,X11,LSL #2 ; LDR W11,[X10] ; ADD ; STR
 *     UBFX W11,Wea,#12,#20 ; SUB X10,X10,X11,LSL #2 ; LDUR X11,[X10,#-8] ; ADD ; STUR
 *     LDP X10,X11,[SP],#16 ; MSR NZCV,X9 ; B done
 * dr0: STP X10,X11,[SP,#-16]! ; LDR X10,=&dr0[lane][rw] ; LDR X11,[X10] ; ADD ; STR
 *     LDP X10,X11,[SP],#16 ; MSR NZCV,X9
 * done:
 * i.e. a per-4 KiB-page uint32 bump plus the array's 64-bit total (the drain's
 * denominator), keyed by whether x10 is the block's own base (x19) or not.
 * WHY emitted, not a C call: the legacy JIT's whole point is no call per access,
 * and a call frame here would perturb exactly the timing the census must not.
 * WHY after emit_shadow_base and not inside it: every earlier branch in that
 * function has already joined, so one sequence sees every access's final base.
 * Plain: count each JIT memory access by the guest page it touches, without
 * changing where it goes.
 * CONTRACT: x10/x11 are restored from the stack and NZCV from x9, so the access
 * the caller emits next sees exactly the state emit_shadow_base left.  SP is
 * 16-byte aligned in every block frame (emit_nks_count relies on the same).
 * NOT covered: the canonical scalar terminator (its own C call counts it: the
 * ijit lane), host arithmetic on the bases, and an ea register that is one of
 * x9-x11 (refused and counted).  COST WHEN ARMED: ~30-40 instructions per access
 * (printed as words/site).  Gate off: nothing is emitted -- the NS_JIT_EMIT_DIGEST
 * before/after proof in the PR checks exactly that.
 * ========================================================================== */
extern "C" uint32_t *ns_fl_jit_cells(unsigned lane, unsigned rw);
extern "C" uint64_t ns_fl_jit_dr0[][2];
extern "C" uint64_t ns_fl_jit_straddle[][2];
extern "C" uint64_t ns_fl_jit_sites, ns_fl_jit_sites_refused, ns_fl_jit_words;

void emit_fmc_jit_lane(JitCompilerState &jit, int ea_reg, uint32_t width, bool store)
{
	const bool canonical = (s_edp_redirect_emit_lane & 2u) != 0;
	const bool arena = (s_edp_redirect_emit_lane & 1u) != 0;
	const unsigned same = canonical ? fmc::LANE_JIT_CANON_SAME
		: arena ? fmc::LANE_JIT_ARENA_SAME : fmc::LANE_JIT_BLUE_SAME;
	const unsigned rw = store ? 1u : 0u;
	uint32_t *cells_same = ns_fl_jit_cells(same, rw);
	uint32_t *cells_alt = ns_fl_jit_cells(same + 1u, rw);
	if (!cells_same || !cells_alt || ea_reg == RSHADOW_NZCV || ea_reg == RSHADOW_BASE ||
	    ea_reg == RSHADOW_TMP || width == 0) {
		ns_fl_jit_sites_refused++;
		return;
	}
	uint32_t *const start = jit.emit.code_ptr;
	auto off = [](uint32_t *from, uint32_t *to) -> int32_t {
		return (int32_t)((uint8_t *)to - (uint8_t *)from);
	};
	auto bump64 = [&](uint64_t *cell) {   /* x10 = cell; x11 scratch */
		emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)cell);
		emit32(jit, 0xF9400000u | (RSHADOW_BASE << 5) | RSHADOW_TMP); /* LDR X11,[X10] */
		emit32(jit, 0x91000400u | (RSHADOW_TMP << 5) | RSHADOW_TMP);  /* ADD X11,X11,#1 */
		emit32(jit, 0xF9000000u | (RSHADOW_BASE << 5) | RSHADOW_TMP); /* STR X11,[X10] */
	};
	emit32(jit, 0xD53B4200u | RSHADOW_NZCV);                            /* MRS X9,NZCV */
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#MSR] */
	uint32_t *to_dr0 = jit.emit.code_ptr; emit32(jit, 0);                    /* TBZ W11,#4,dr0 */
	a64_stp_pre(jit.emit, RSHADOW_BASE, RSHADOW_TMP, A64_SP, -16);
	if (width > 1 && width <= 0x1000) {
		emit32(jit, 0x12000000u | (11u << 10) | ((uint32_t)ea_reg << 5) | RSHADOW_TMP); /* AND W11,Wea,#0xfff */
		emit32(jit, 0x7100001Fu | ((0x1000u - width) << 10) | (RSHADOW_TMP << 5));      /* CMP W11,#(0x1000-w) */
		uint32_t *no_straddle = jit.emit.code_ptr; emit32(jit, 0);                            /* B.LS 1f */
		bump64(&ns_fl_jit_straddle[same][rw]);
		emit32(jit, 0xF9400000u | (31u << 5) | RSHADOW_BASE);            /* LDR X10,[SP] (restore base) */
		*no_straddle = 0x54000000u | (((off(no_straddle, jit.emit.code_ptr) >> 2) & 0x7ffff) << 5) | A64_CC_LS;
	}
	emit32(jit, 0xEB00001Fu | (RMEMBASE << 16) | (RSHADOW_BASE << 5));  /* CMP X10,X19 */
	emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)cells_same);
	uint32_t *is_same = jit.emit.code_ptr; emit32(jit, 0);                   /* B.EQ 2f */
	emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)cells_alt);
	*is_same = 0x54000000u | (((off(is_same, jit.emit.code_ptr) >> 2) & 0x7ffff) << 5) | A64_CC_EQ;
	emit32(jit, 0x53000000u | (12u << 16) | (31u << 10) | ((uint32_t)ea_reg << 5) | RSHADOW_TMP); /* UBFX W11,Wea,#12,#20 */
	emit32(jit, 0x8B000000u | (RSHADOW_TMP << 16) | (2u << 10) | (RSHADOW_BASE << 5) | RSHADOW_BASE); /* ADD X10,X10,X11,LSL #2 */
	emit32(jit, 0xB9400000u | (RSHADOW_BASE << 5) | RSHADOW_TMP);        /* LDR W11,[X10] */
	emit32(jit, 0x11000400u | (RSHADOW_TMP << 5) | RSHADOW_TMP);         /* ADD W11,W11,#1 */
	emit32(jit, 0xB9000000u | (RSHADOW_BASE << 5) | RSHADOW_TMP);        /* STR W11,[X10] */
	emit32(jit, 0x53000000u | (12u << 16) | (31u << 10) | ((uint32_t)ea_reg << 5) | RSHADOW_TMP); /* UBFX again */
	emit32(jit, 0xCB000000u | (RSHADOW_TMP << 16) | (2u << 10) | (RSHADOW_BASE << 5) | RSHADOW_BASE); /* SUB X10,X10,X11,LSL #2 */
	emit32(jit, 0xF8400000u | ((0x1F8u) << 12) | (RSHADOW_BASE << 5) | RSHADOW_TMP); /* LDUR X11,[X10,#-8] */
	emit32(jit, 0x91000400u | (RSHADOW_TMP << 5) | RSHADOW_TMP);         /* ADD X11,X11,#1 */
	emit32(jit, 0xF8000000u | ((0x1F8u) << 12) | (RSHADOW_BASE << 5) | RSHADOW_TMP); /* STUR X11,[X10,#-8] */
	a64_ldp_post(jit.emit, RSHADOW_BASE, RSHADOW_TMP, A64_SP, 16);
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                            /* MSR NZCV,X9 */
	uint32_t *to_done = jit.emit.code_ptr; emit32(jit, 0);                   /* B done */
	uint32_t *dr0 = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, RSHADOW_BASE, RSHADOW_TMP, A64_SP, -16);
	bump64(&ns_fl_jit_dr0[same][rw]);
	a64_ldp_post(jit.emit, RSHADOW_BASE, RSHADOW_TMP, A64_SP, 16);
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                            /* MSR NZCV,X9 */
	uint32_t *done = jit.emit.code_ptr;
	*to_dr0 = 0x36000000u | (4u << 19) | (((off(to_dr0, dr0) >> 2) & 0x3fff) << 5) | RSHADOW_TMP;
	*to_done = 0x14000000u | ((off(to_done, done) >> 2) & 0x03ffffff);
	ns_fl_jit_sites++;
	ns_fl_jit_words += (uint64_t)(jit.emit.code_ptr - start);
}
#endif

#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* ---- B-prime (#2847 E1, #1621 S3/S4): the legacy JIT's translation overlay -------------
 * Contract and limits: ppc-execute.cpp "B-prime ... the legacy JIT's translation lane".
 * Emitted only when XLATE is armed at TRANSLATION time (s_xl_jit_emit), so every unarmed run
 * generates byte-identical code (NS_JIT_EMIT_DIGEST).  Per data access, MSR[DR]=1:
 *     LDR  W11,[RSTATE,#MSR] ; TBZ W11,#4,legacy
 *     UBFX W10,Wea,#12,#10 ; X16 = &ns_xlate_jit_tlb[store] ; ADD X16,X16,X10,LSL #4
 *     LDR  W17,[X16]                      tag
 *     UBFX W11,W11,#14,#1 ; AND W10,Wea,#0xfffff000 ; ORR W10,W10,W11,LSL #1 ; ORR W10,W10,#1
 *     CMP  W17,W10 ; B.NE miss
 *     AND  W17,Wea,#0xfff ; CMP W17,#(0x1000-width) ; B.HI miss     (page straddle)
 *     LDR  X10,[X16,#8] ; CBZ X10,legacy (an aperture page keeps its route) ; B join
 * miss: STR X30,[SP,#-16]! ; W16=ea W17=width|store<<8 ; BLR stub ; LDR X30,[SP],#16
 *     CMP X10,#1 ; B.EQ legacy ; CBNZ X10,join
 *     MSR NZCV,X9 ; <inline interpreter bridge for this instruction>  (ends the block)
 * join: MSR NZCV,X9 ; B done
 * legacy: <the existing base selection, unchanged>
 * done:
 * CONTRACT: scratch x10/x11/x16/x17 (x9 holds the saved NZCV, as in the rest of this
 * function); x30 is saved around the call; the stub preserves every other register and the
 * whole vector file.  The slow exit relies on the compile loop having written the register
 * cache back before this instruction (ns_xl_flush_and_clean), so the bridge re-runs the
 * instruction from its architectural pre-state; an instruction that reaches this overlay
 * without that write-back gets a fail-stop instead of a slow exit (never observed by
 * construction: the same classifier selects both). */
static uint32_t *s_xl_keep_branch = NULL;   /* B.EQ legacy placeholder of the last overlay */
static uint32_t *s_xl_aperture_branch = NULL; /* CBZ X10,legacy placeholder (aperture hit) */
bool s_xl_jit_emit = false;      /* latched per block from ns_xlate_armed */
bool s_xl_cur_flushed = false;   /* pre-state guaranteed on XLATE slow exit */
bool s_xl_cur_cold_flush = false;/* dirty GPR/FPR/VR flushed in cold slow exit */
uint32_t s_xl_cur_op = 0, s_xl_cur_pc = 0;
uint8_t s_xl_cur_rev_gpr_plus1 = 0, s_xl_cur_rev_host = 0;

/* #36 Item #5: move ns_xl_flush_and_clean() out of the hot path into the cold XLATE
 * slow-exit arm (NS_JIT_XLATE_COLD_FLUSH, default ON, =0 restores hot pre-mem flush).
 * Every 32-bit update-form load/store defers rA writeback until after emit_guest_*
 * succeeds, and each cold slow-exit arm flushes the exact pre-instruction dirty
 * GPR/FPR/VR snapshot before calling ppc_jit_interp_one. */
#ifndef NS_JIT_XLATE_COLD_FLUSH_DEFAULT
#endif
int s_xl_cold_flush = -1;
int s_xl_cold_flush_mutant = XL_COLD_FLUSH_MUT_NONE;
uint64_t s_xl_cold_flush_sites = 0, s_xl_cold_flush_hot_stores_saved = 0,
                s_xl_cold_flush_cold_stores = 0, s_xl_cold_flush_fallback = 0;
int8_t s_sl_cur_ctr_host = -1;
uint64_t s_sl_ctr_cold_flush_blocks = 0;
uint64_t s_xl_jit_sites = 0, s_xl_jit_sites_forced_slow = 0, s_xl_jit_sites_unflushed = 0,
                s_xl_chain_suppressed = 0, s_xl_chain_intrapage = 0,
                s_xl_chain_deferred = 0;   /* P1: same-page sites recorded for a later back-patch */
uint32_t s_xl_compile_key = 0xffffffffu;   /* key of the RAM-PC block being compiled */
/* E5 (#1621 B-prime): a RAM-PC chain site re-patched by patch_chain_sites().  Under XLATE the only
 * RAM-PC sites are E1c's compile-time intra-page chains, which were exact for the target
 * incarnation they linked to.  When that target is invalidated (a key mismatch: the same EA was
 * dispatched under another (frame, mode), e.g. NK code at IR=0 and a CFM fragment at IR=1 sharing
 * EA 0x00f24xxx), revert_site() leaves the site active and unpatched, so the target's NEXT compile
 * -- under whatever key it now has -- would re-link the owner here with no key check.  This
 * counts and names every such re-patch; cross = the owner's key differs from the new block's key
 * (or the two PCs are in different pages).
 * FIX (E5): a cross re-patch is REFUSED; the owner's epilogue stays the restored LDP and the edge
 * returns to the dispatcher, whose prepare() check keys the target.  WHY (technical): a back-patch
 * outside the compile-time check is exactly the "deferred back-patch" E1c ruled out, and the e3
 * golden park's exit dump shows its result: the NK's BAT-switch path at IR=0 ran the IR=1 frame of
 * EA 00f241bc (PA 012841bc, `bl 00f29858`), so LR=00f241c0 and the NK fetched its own font data
 * at 00f29858..00f29880 (an AltiVec word -> F20 in task 'time' with no vector save area ->
 * "Recursive spinlock" panic).  Plain terms: a shortcut between two pieces of translated code was
 * re-attached to a different program that happened to live at the same address.
 * Limits: a same-key, same-page re-patch is still allowed (it re-links to the same frame's code);
 * a refused site stays registered and unpatched (pool slot not recycled), so its owner pays one
 * dispatcher round trip per execution until the owner itself is recompiled.  This does not cover
 * edges outside RAM PCs, which XLATE never keys.
 * P1: since the deferred same-page sites (xl_chain_deferred, chain emission), this check also
 * decides every FIRST back-patch of such a site, so repatch_ram/repatch_cross/repatch_refused
 * count first patches too (not only re-patches after invalidation). */
/* ---- #2871 perf3: cross-page RAM chains with an inline translation-key guard ----------------
 * WHY (technical).  Under Coherent Memory every RAM-PC block is keyed by (frame page, mode) and,
 * before this, a chain between two DIFFERENT pages never formed: the dispatcher's key check
 * (ppc_jit_aarch64_xlate_lookup) covers only the page it validated, and the next page may map
 * elsewhere.  So every fall-through or branch across a 4 KiB boundary returned to the
 * dispatcher.  perf3 (2026-11-08, n=2+2 on the installed 9.2.2 disk) measured Coherent at ~1.2x
 * Routed's CPU-seconds to READY with ~41 M more RAM-PC dispatches (jRAM ~141.6 M vs ~101 M) and
 * ~35 M more dispatches in total; Routed chains those edges freely.
 * The guard asks, inline, the SAME question the dispatcher asks, from the SAME table:
 *   kind 1 (owner compiled at IR=1, key mode 1 or 2): MSR[IR] must be 1, and the fetch-class
 *     memo entry for the target page (ppc-execute.cpp ns_xlate_jit_fetch_class) must be a hit
 *     at the current g_guest_tlb_fetch_epoch -- tag = target page | PR | valid, epoch equal --
 *     with key equal to the key the target block was compiled under (a literal in the site,
 *     written when the chain is linked).  The memo's contract is that such a hit is exactly
 *     what the full translation would return now (every TLB/aperture change bumps the epoch),
 *     and the target block is live with that key (any invalidation reverts the site).  So the
 *     chain runs the block the dispatcher would have chosen.
 *   kind 2 (owner compiled at IR=0, key mode 0): MSR[IR] must be 0.  At IR=0 a RAM page's key
 *     is its own address (key = page | 0) -- a pure function of the PC -- so a target compiled
 *     under that key is the dispatcher's choice whenever IR=0.  Refused for targets below
 *     s1::LOW_END while S1 is armed (S1 changes the low IR=0 fetch view; the dispatcher diverts).
 * Any mismatch falls through to the ordinary epilogue (the dispatcher), which also refreshes the
 * memo, so a site whose check failed passes again once the dispatcher has re-asked.
 * Plain terms: when code runs off the end of one page into the next, jump straight there if a
 * quick table look says the next page is still mapped exactly where it was when we compiled it.
 * Limits (deliberate):
 *  - Only static edges emitted by emit_epilogue_with_pc between two RAM PCs (< 0x50000000);
 *    RAM<->arena/ROM edges stay forbidden.  Every earlier refusal (S1 chain rule, NK gap,
 *    chain-break, retry-line targets) still wins, because the guard is only emitted in the
 *    final chaining branch.
 *  - Like every existing chain (arena, intra-page), a chained run skips the dispatcher's other
 *    per-dispatch work (the MMIO-registry mirror clear and pending JIT flush latches); that
 *    exposure is unchanged in kind, not widened to a new class of state.
 *  - A site recorded through any other path (content reuse, retry certificates) has
 *    xl_guard = 0 and is refused for a cross-page edge by ns_xl_repatch_refused (fails closed).
 *  - NS_XLATE_CROSS_PAGE_CHAIN=0 restores the old refusal (latched at first use). */
uint64_t s_xl_cross_sites_ir1 = 0, s_xl_cross_sites_ir0 = 0, s_xl_cross_direct = 0,
                s_xl_cross_linked = 0, s_xl_cross_link_refused = 0;
uint64_t s_xl_cross_guard_fail = 0;   /* census only: dynamic guard fall-throughs */
int s_xl_cross_enabled = -1;
bool ns_xl_cross_ccmp_enabled()
{
	static const bool enabled = [] {
		const char *e = getenv("NS_XLATE_CROSS_PAGE_CCMP");
		const bool on = e && !strcmp(e, "1");
		if (on) fprintf(stderr, "[XLATE] cross-page CCMP armed=1\n");
		return on;
	}();
	return enabled;
}
/* Guard kind for an edge from the block being compiled (key s_xl_compile_key) to target_pc;
 * 0 = not a guarded cross-page edge (the old rules apply). */
/* May a site of this kind link to a target block compiled under `key`? */
/* Emits the guard; every returned placeholder is a conditional branch to the slow stub that
 * emit_xl_cross_chain_tail() writes after the epilogue.  Scratch: w0-w3, x16, x17 (the block
 * has written its register cache back; nothing caller-saved is live at an exit).  Clobbers
 * NZCV; the caller flushed lazy CR0 first. */
void emit_xl_cross_chain_guard(JitCompilerState &jit, XlCrossGuard &g, uint32_t target_pc)
{
	g.n_fail = 0; g.lit_load = NULL;
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | 17u);  /* LDR W17,[RSTATE,#MSR] */
	g.fail[g.n_fail++] = jit.emit.code_ptr;
	emit32(jit, g.kind == 1 ? 0x36280011u : 0x37280011u);   /* TBZ/TBNZ W17,#5,slow (MSR[IR]); imm patched */
	if (g.kind != 1)
		return;
	/* #36 Item 10.7: ADRP + LDP loads {tag, key} -> X1 and epoch_cls_ctr -> X3 in one pair,
	 * then packs expected {tag, key} into X0 for a single 64-bit CMP + B.NE. */
	static_assert(offsetof(ns_xl_fc_entry, tag) == 0 &&
	              offsetof(ns_xl_fc_entry, key) == 4 &&
	              offsetof(ns_xl_fc_entry, epoch_cls_ctr) == 8,
	              "emit_xl_cross_chain_guard LDP {tag,key} and epoch_cls_ctr layout");
	auto try_emit_adrp = [&](int rd, uintptr_t target) -> bool {
		const int64_t page_delta = ((int64_t)(target & ~(uintptr_t)0xfffu) -
		                            (int64_t)((uintptr_t)jit.emit.code_ptr & ~(uintptr_t)0xfffu)) >> 12;
		if (page_delta < -(1ll << 20) || page_delta >= (1ll << 20))
			return false;
		const uint32_t imm = (uint32_t)page_delta;
		emit32(jit, 0x90000000u | ((imm & 3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5) | (uint32_t)rd);
		return true;
	};
	/* tag = ns_xl_fc_tag(target_pc, msr): immediates from ns_xlate_fetch_memo.h */
	emit32(jit, 0x53000000u | ((uint32_t)NS_XL_FC_TAG_PR_MSR_BIT << 16) | ((uint32_t)NS_XL_FC_TAG_PR_MSR_BIT << 10) |
	       (17u << 5) | 17u);                                             /* UBFX W17,W17,#14,#1 (PR) */
	emit_load_imm32(jit, 0, (int32_t)((target_pc & NS_XL_FC_TAG_PAGE_MASK) | NS_XL_FC_TAG_VALID));
	emit32(jit, 0x2A000000u | (17u << 16) | ((uint32_t)NS_XL_FC_TAG_PR_BIT << 10) | (0u << 5) | 0u); /* ORR W0,W0,W17,LSL #1 */
	const uintptr_t memo_addr = (uintptr_t)ns_xlate_jit_fetch_memo_entry(target_pc);
	const uint32_t memo_pgoff = (uint32_t)(memo_addr & 0xfffu);
	if (try_emit_adrp(16, memo_addr)) {
		if ((memo_pgoff & 7u) == 0 && memo_pgoff <= 504u) {
			emit32(jit, 0xA9400000u | ((memo_pgoff >> 3) << 15) | (3u << 10) | (16u << 5) | 1u); /* LDP X1,X3,[X16,#off] */
		} else {
			emit32(jit, 0x91000000u | (memo_pgoff << 10) | (16u << 5) | 16u); /* ADD X16,X16,#pgoff */
			emit32(jit, 0xA9400000u | (3u << 10) | (16u << 5) | 1u);          /* LDP X1,X3,[X16] */
		}
	} else {
		emit_load_imm64(jit, 16, (uint64_t)memo_addr);
		emit32(jit, 0xA9400000u | (3u << 10) | (16u << 5) | 1u);              /* LDP X1,X3,[X16] */
	}
	g.lit_load = jit.emit.code_ptr; emit32(jit, 0x18000002u);                       /* LDR W2,=key literal */
	emit32(jit, 0xAA000000u | (2u << 16) | (32u << 10) | (0u << 5) | 0u);     /* ORR X0,X0,X2,LSL #32 */
	const bool combine = ns_xl_cross_ccmp_enabled();
	if (!combine) {
		emit32(jit, 0xEB00003Fu); /* CMP X1,X0 ({key,tag}) */
		g.fail[g.n_fail++] = jit.emit.code_ptr; emit32(jit, 0x54000001u); /* B.NE slow */
	}
	emit32(jit, 0x92400000u | ((uint32_t)(NS_XL_FC_EPOCH_BITS - 1) << 10) | (3u << 5) | 3u); /* AND X3,X3,#0xffffffffffff */
	const uintptr_t epoch_addr = (uintptr_t)&g_guest_tlb_fetch_epoch;
	const uint32_t epoch_pgoff = (uint32_t)(epoch_addr & 0xfffu);
	if ((epoch_pgoff & 7u) == 0 && try_emit_adrp(2, epoch_addr)) {
		emit32(jit, 0xF9400000u | ((epoch_pgoff >> 3) << 10) | (2u << 5) | 2u); /* LDR X2,[X2,#pgoff] */
	} else {
		emit_load_imm64(jit, 2, (uint64_t)epoch_addr);
		emit32(jit, 0xF9400000u | (2u << 5) | 2u);                             /* LDR X2,[X2] */
	}
	if (combine) {
		// IR=1 only. A tag/key miss now also reads the host epoch. Force Z=0
		// on that miss so an equal epoch can never admit the wrong page.
		emit32(jit, 0xEB00003Fu); /* CMP X1,X0 */
		emit32(jit, 0xFA420060u); /* CCMP X3,X2,#0,EQ */
	} else {
		emit32(jit, 0xEB02007Fu); /* CMP X3,X2 */
	}
	g.fail[g.n_fail++] = jit.emit.code_ptr; emit32(jit, 0x54000001u);               /* B.NE slow */
}
/* After the epilogue's RET: slow: LDP x27,x28 ; B patch_loc+1 ; key literal ; [census bump].
 * The literal must sit at patch_loc[JIT_XL_CROSS_LIT_WORDS] because ns_xl_repatch_refused
 * finds it from the site alone; the optional census bump therefore goes after it. */
static inline bool jit_census_on(void);
void emit_xl_cross_chain_tail(JitCompilerState &jit, XlCrossGuard &g, uint32_t *patch_loc, uint32_t key, bool is_call)
{
	uint32_t *slow = jit.emit.code_ptr;
	emit32(jit, JIT_EPILOGUE_FIRST_LDP);                                        /* LDP x27,x28,[sp],#16 */
	const int32_t back = (int32_t)((uint8_t *)(patch_loc + (is_call ? 2 : 1)) - (uint8_t *)jit.emit.code_ptr);
	emit32(jit, 0x14000000u | (((uint32_t)back >> 2) & 0x03ffffffu));          /* B patch_loc+1 (or +2 for call) */
	uint32_t *lit = jit.emit.code_ptr;
	emit32(jit, key);
	const int expected_lit_words = JIT_XL_CROSS_LIT_WORDS + (is_call ? 1 : 0);
	if (lit != patch_loc + expected_lit_words) {
		fprintf(stderr, "[XLATE] FATAL cross-page chain literal at +%ld, expected +%d\n",
		        (long)(lit - patch_loc), expected_lit_words);
		abort();
	}
	if (jit_census_on()) {
		/* The census counts fall-throughs out of line so the literal offset stays fixed:
		 * the B.cond targets become this bump, which then joins the slow stub. */
		uint32_t *bump = jit.emit.code_ptr;
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&s_xl_cross_guard_fail);
		emit32(jit, 0xF9400000u | (16u << 5) | 17u);                               /* LDR X17,[X16] */
		emit32(jit, 0x91000400u | (17u << 5) | 17u);                               /* ADD X17,X17,#1 */
		emit32(jit, 0xF9000000u | (16u << 5) | 17u);                               /* STR X17,[X16] */
		const int32_t to_slow = (int32_t)((uint8_t *)slow - (uint8_t *)jit.emit.code_ptr);
		emit32(jit, 0x14000000u | (((uint32_t)to_slow >> 2) & 0x03ffffffu));      /* B slow */
		slow = bump;
	}
	for (int i = 0; i < g.n_fail; ++i) {
		uint32_t *b = g.fail[i];
		const uint32_t off = (uint32_t)(((uint8_t *)slow - (uint8_t *)b) >> 2);
		if ((*b & 0xFF000000u) == 0x54000000u)                                 /* B.cond imm19 */
			*b |= (off & 0x7ffffu) << 5;
		else                                                                   /* TBZ/TBNZ imm14 */
			*b |= (off & 0x3fffu) << 5;
	}
	if (g.lit_load) {
		const uint32_t off = (uint32_t)(((uint8_t *)lit - (uint8_t *)g.lit_load) >> 2);
		*g.lit_load |= (off & 0x7ffffu) << 5;
	}
}
uint64_t s_xl_repatch_ram = 0, s_xl_repatch_cross = 0, s_xl_repatch_refused = 0;
bool ns_xl_repatch_refused(const struct jit_chain_site *site, uint32_t target_pc,
                                  uint32_t **defer_lit_out, uint32_t *defer_tk_out)
{
	if (!ns_xl_is_ram_pc(site->owner_pc) && !ns_xl_is_ram_pc(target_pc))
		return false;
	if (site->xl_guard != 0) {
		/* #2871 perf3: a guarded cross-page site links to any target compiled under a key its
		 * guard can check (ns_xl_cross_target_key_ok); for kind 1 the key is written to the
		 * site's literal BEFORE the caller writes the B, so the guard compares against the
		 * key of exactly this target incarnation.  (The owner's key is irrelevant here: the
		 * guard re-checks the target's translation on every execution.) */
		const uint32_t tk = ns_xl_insert_key(target_pc);
		if (!ns_xl_cross_target_key_ok(site->xl_guard, target_pc, tk)) {
			++s_xl_cross_link_refused;
			return true;
		}
		if (site->xl_guard == 1) {
			uint32_t *lit = site->patch_loc + JIT_XL_CROSS_LIT_WORDS + (site->is_call ? 1 : 0);
			if (defer_lit_out && defer_tk_out) {
				/* Defer literal write to patch_chain_sites()'s active W^X write window
				 * so we never call jit_cache_end_write() mid-batch (which would drop
				 * APRR write permission before the caller writes *site->patch_loc). */
				*defer_lit_out = lit;
				*defer_tk_out = tk;
			} else {
				jit_cache_begin_write();
				*lit = tk;
				jit_cache_flush(lit, sizeof(uint32_t));
				jit_cache_end_write(lit, sizeof(uint32_t));
			}
		}
		++s_xl_cross_linked;
		return false;
	}
	++s_xl_repatch_ram;
	const struct jit_bc_entry *owner = jit_bc_find_entry(site->owner_pc);
	const uint32_t owner_key = owner ? owner->xl_key : 0xffffffffu;
	const bool same_page = (site->owner_pc & 0xfffff000u) == (target_pc & 0xfffff000u);
	const bool cross = s_xl_compile_key == 0xffffffffu || owner_key != s_xl_compile_key || !same_page;
	if (cross)
		++s_xl_repatch_cross;
	if (s_xl_repatch_ram <= 16 || (cross && s_xl_repatch_cross <= 16))
		fprintf(stderr, "[XLATE] CHAIN-REPATCH #%llu owner=%08x target=%08x owner_key=%08x "
		        "target_key=%08x cross=%d\n", (unsigned long long)s_xl_repatch_ram, site->owner_pc,
		        target_pc, owner_key, s_xl_compile_key, cross ? 1 : 0);
	if (cross)
		++s_xl_repatch_refused;
	return cross;
}
static inline void ns_xl_census_note_invalidated(uint32_t pc);   /* E1d, defined at compile() */
/* #2871 perf2 NS_JIT_COMPILE_CENSUS (defined with the E1d census at compile()). */
int s_jit_census = -1;   /* NS_JIT_COMPILE_CENSUS: -1 unresolved, 0 off, 1 on */
uint64_t s_xl_b_overlay, s_xl_b_overlay_slow, s_xl_b_legacy, s_xl_b_sites,
                s_xl_b_flushclean, s_xl_b_flushclean_sites;   /* E1d emitted-bytes census */
extern "C" void ns_xlate_jit_unflushed_stop(void)
{
	ns_xlate_fail_stop("jit-slow-exit-without-writeback");
}
#if defined(__APPLE__)
#define NS_XL_SYM(x) "_" #x
#else
#define NS_XL_SYM(x) #x
#endif
/* #36 Item 10.2b + Wave 3 W3-B1: 2-tier -mgeneral-regs-only leaf fast-fill rollback knobs
 * (NS_JIT_XLATE_LEAF_FASTFILL, default ON, =0 forces Tier-2 full Q+FPCR+FPSR path;
 * NS_JIT_XLATE_LEAF_STRADDLE, default ON, =0 routes 4 KiB page straddles back to Tier-2).
 * Inspired by #36 Item 10.2 retrospective and Dolphin/Ptolemy two-tier TLB fast-fill. */
#ifndef NS_JIT_XLATE_LEAF_FASTFILL_DEFAULT
#endif
#ifndef NS_JIT_XLATE_LEAF_STRADDLE_DEFAULT
#endif
int s_xl_leaf_fastfill = -1;
int s_xl_leaf_straddle = -1;
/* 2-tier XLATE data-TLB miss stub (#36 Item 10.2b):
 * - Tier-1 (80-90% C-TLB hit fast-fill): saves ONLY caller-saved GPRs (x0-x17), x29/x30,
 *   and NZCV (176 B) and calls ns_xlate_jit_leaf_fill(w16, w17, x20) in its dedicated
 *   -mgeneral-regs-only TU (zero extern calls, zero FP/SIMD/FPCR/FPSR; objdump-verified).
 *   On non-zero return (valid host base > 1), restores GPRs + NZCV and returns in x10
 *   without touching Q0-Q31 or executing serializing MRS/MSR FPCR/FPSR!
 * - Tier-2 (fallback on 0: C-TLB miss, MMIO, aperture, straddle, fault, or
 *   NS_JIT_XLATE_LEAF_FASTFILL=0): allocates 528 B more, saves FPSR/FPCR and Q0-Q31,
 *   reloads w16/w17 from [x29, #-16], calls full ns_xlate_jit_miss(w0, w1, x20), restores
 *   Q0-Q31 and FPSR/FPCR, and joins the shared GPR + NZCV epilogue returning in x10. */
__asm__(
	".text\n.p2align 2\n.globl " NS_XL_SYM(ns_xlate_jit_miss_stub) "\n"
	NS_XL_SYM(ns_xlate_jit_miss_stub) ":\n"
	"sub sp, sp, #176\n"
	"stp x0, x1, [sp, #0]\n stp x2, x3, [sp, #16]\n stp x4, x5, [sp, #32]\n"
	"stp x6, x7, [sp, #48]\n stp x8, x9, [sp, #64]\n stp x10, x11, [sp, #80]\n"
	"stp x12, x13, [sp, #96]\n stp x14, x15, [sp, #112]\n stp x16, x17, [sp, #128]\n"
	"stp x29, x30, [sp, #144]\n"
	"mrs x0, nzcv\n str x0, [sp, #160]\n"
	"add x29, sp, #144\n"
	"mov w0, w16\n mov w1, w17\n mov x2, x20\n"
	"bl " NS_XL_SYM(ns_xlate_jit_leaf_fill) "\n"
	"cbz x0, 1f\n"
	"mov x10, x0\n"
	"2:\n"
	"ldr x0, [sp, #160]\n msr nzcv, x0\n"
	"ldp x0, x1, [sp, #0]\n ldp x2, x3, [sp, #16]\n ldp x4, x5, [sp, #32]\n"
	"ldp x6, x7, [sp, #48]\n ldp x8, x9, [sp, #64]\n ldr x11, [sp, #88]\n"
	"ldp x12, x13, [sp, #96]\n ldp x14, x15, [sp, #112]\n ldp x16, x17, [sp, #128]\n"
	"ldp x29, x30, [sp, #144]\n"
	"add sp, sp, #176\n"
	"ret\n"
	"1:\n"
	"sub sp, sp, #528\n"
	"mrs x0, fpsr\n mrs x1, fpcr\n stp x0, x1, [sp, #0]\n"
	"stp q0, q1, [sp, #16]\n stp q2, q3, [sp, #48]\n stp q4, q5, [sp, #80]\n"
	"stp q6, q7, [sp, #112]\n stp q8, q9, [sp, #144]\n stp q10, q11, [sp, #176]\n"
	"stp q12, q13, [sp, #208]\n stp q14, q15, [sp, #240]\n stp q16, q17, [sp, #272]\n"
	"stp q18, q19, [sp, #304]\n stp q20, q21, [sp, #336]\n stp q22, q23, [sp, #368]\n"
	"stp q24, q25, [sp, #400]\n stp q26, q27, [sp, #432]\n stp q28, q29, [sp, #464]\n"
	"stp q30, q31, [sp, #496]\n"
	"ldp x0, x1, [x29, #-16]\n mov x2, x20\n"
	"bl " NS_XL_SYM(ns_xlate_jit_miss) "\n"
	"mov x10, x0\n"
	"ldp q0, q1, [sp, #16]\n ldp q2, q3, [sp, #48]\n ldp q4, q5, [sp, #80]\n"
	"ldp q6, q7, [sp, #112]\n ldp q8, q9, [sp, #144]\n ldp q10, q11, [sp, #176]\n"
	"ldp q12, q13, [sp, #208]\n ldp q14, q15, [sp, #240]\n ldp q16, q17, [sp, #272]\n"
	"ldp q18, q19, [sp, #304]\n ldp q20, q21, [sp, #336]\n ldp q22, q23, [sp, #368]\n"
	"ldp q24, q25, [sp, #400]\n ldp q26, q27, [sp, #432]\n ldp q28, q29, [sp, #464]\n"
	"ldp q30, q31, [sp, #496]\n"
	"ldp x0, x1, [sp, #0]\n msr fpsr, x0\n msr fpcr, x1\n"
	"add sp, sp, #528\n"
	"b 2b\n");

/* Round 3 Track 3.4: caller-saved-only cold stub for 2-page mapped-RAM lmw/stmw
 * straddles (`NS_JIT_XLATE_STRADDLE`).
 * Saves ONLY caller-saved X0..X18, X29, X30, NZCV, FPSR, FPCR, Q0..Q31 (704 B);
 * callee-saved X19 (RMEMBASE), X20 (RSTATE), and X21..X28 (RA) remain untouched
 * across `ns_xlate_multi_straddle_c(ea=W0, desc=W11, rstate=X20)`, keeping
 * pinned W6/W7 and all live RA registers coherent. Stores return (0=ok,
 * 1=slow_exit, 2=keep) into regs_frame[11] (W11) before restoring all saved state. */
__asm__(
	".text\n.p2align 2\n.globl " NS_XL_SYM(ns_xlate_multi_straddle_stub) "\n"
	NS_XL_SYM(ns_xlate_multi_straddle_stub) ":\n"
	"sub sp, sp, #704\n"
	"stp x0, x1, [sp, #0]\n"
	"stp x2, x3, [sp, #16]\n"
	"stp x4, x5, [sp, #32]\n"
	"stp x6, x7, [sp, #48]\n"
	"stp x8, x9, [sp, #64]\n"
	"stp x10, x11, [sp, #80]\n"
	"stp x12, x13, [sp, #96]\n"
	"stp x14, x15, [sp, #112]\n"
	"stp x16, x17, [sp, #128]\n"
	"stp x18, x29, [sp, #144]\n"
	"str x30, [sp, #160]\n"
	"mrs x0, nzcv\n"
	"str x0, [sp, #168]\n"
	"mrs x0, fpsr\n"
	"mrs x1, fpcr\n"
	"stp x0, x1, [sp, #176]\n"
	"stp q0, q1, [sp, #192]\n"
	"stp q2, q3, [sp, #224]\n"
	"stp q4, q5, [sp, #256]\n"
	"stp q6, q7, [sp, #288]\n"
	"stp q8, q9, [sp, #320]\n"
	"stp q10, q11, [sp, #352]\n"
	"stp q12, q13, [sp, #384]\n"
	"stp q14, q15, [sp, #416]\n"
	"stp q16, q17, [sp, #448]\n"
	"stp q18, q19, [sp, #480]\n"
	"stp q20, q21, [sp, #512]\n"
	"stp q22, q23, [sp, #544]\n"
	"stp q24, q25, [sp, #576]\n"
	"stp q26, q27, [sp, #608]\n"
	"stp q28, q29, [sp, #640]\n"
	"stp q30, q31, [sp, #672]\n"
	"ldr w0, [sp, #0]\n"
	"ldr w1, [sp, #88]\n"
	"mov x2, x20\n"
	"bl " NS_XL_SYM(ns_xlate_multi_straddle_c) "\n"
	"str x0, [sp, #88]\n"
	"ldp q0, q1, [sp, #192]\n"
	"ldp q2, q3, [sp, #224]\n"
	"ldp q4, q5, [sp, #256]\n"
	"ldp q6, q7, [sp, #288]\n"
	"ldp q8, q9, [sp, #320]\n"
	"ldp q10, q11, [sp, #352]\n"
	"ldp q12, q13, [sp, #384]\n"
	"ldp q14, q15, [sp, #416]\n"
	"ldp q16, q17, [sp, #448]\n"
	"ldp q18, q19, [sp, #480]\n"
	"ldp q20, q21, [sp, #512]\n"
	"ldp q22, q23, [sp, #544]\n"
	"ldp q24, q25, [sp, #576]\n"
	"ldp q26, q27, [sp, #608]\n"
	"ldp q28, q29, [sp, #640]\n"
	"ldp q30, q31, [sp, #672]\n"
	"ldp x0, x1, [sp, #176]\n"
	"msr fpsr, x0\n"
	"msr fpcr, x1\n"
	"ldr x0, [sp, #168]\n"
	"msr nzcv, x0\n"
	"ldr x30, [sp, #160]\n"
	"ldp x0, x1, [sp, #0]\n"
	"ldp x2, x3, [sp, #16]\n"
	"ldp x4, x5, [sp, #32]\n"
	"ldp x6, x7, [sp, #48]\n"
	"ldp x8, x9, [sp, #64]\n"
	"ldp x10, x11, [sp, #80]\n"
	"ldp x12, x13, [sp, #96]\n"
	"ldp x14, x15, [sp, #112]\n"
	"ldp x16, x17, [sp, #128]\n"
	"ldp x18, x29, [sp, #144]\n"
	"add sp, sp, #704\n"
	"ret\n");
static_assert(NS_XLATE_JIT_TLB_LD_ENTRIES == (1u << kXlTlbLdIndexBits) &&
              kXlTlbLdIndexBits >= 8u && kXlTlbLdIndexBits <= 16u,
              "LD TLB entries must be a power of two in [256, 65536]");
static_assert(NS_XLATE_JIT_TLB_ST_ENTRIES == (1u << kXlTlbStIndexBits) &&
              kXlTlbStIndexBits >= 8u && kXlTlbStIndexBits <= 16u,
              "ST TLB entries must be a power of two in [256, 65536]");
/* Returns the B-to-done placeholder (patched by emit_shadow_base at its end), or NULL when
 * nothing was emitted. */
static uint32_t *emit_xlate_overlay(JitCompilerState &jit, int ea_reg, uint32_t width, bool store, uint32_t **out_legacy_tbz)
{
	auto off19 = [](uint32_t *from, uint32_t *to) -> uint32_t {
		return ((uint32_t)(((uint8_t *)to - (uint8_t *)from) >> 2) & 0x7ffffu) << 5;
	};
	++s_xl_jit_sites;
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#MSR] */
	uint32_t *dr0 = jit.emit.code_ptr; emit32(jit, 0);                                     /* TBZ W11,#4,legacy */
	*out_legacy_tbz = dr0;
	const bool forced_slow = ea_reg == RSHADOW_NZCV || ea_reg == RSHADOW_BASE ||
	                         ea_reg == RSHADOW_TMP || ea_reg == 16 || ea_reg == 17 ||
	                         ea_reg == 30 || width == 0 || width > 0x80u;
	uint32_t *to_miss1 = NULL, *to_miss2 = NULL, *hit_join = NULL, *hit_aperture = NULL;
	if (!forced_slow) {
		(void)ns_xl_leaf_fastfill_enabled();
		emit32(jit, xl_tlb_ubfx_insn(store, (uint32_t)ea_reg, RSHADOW_BASE)); /* UBFX W10,Wea,#12,#11(ld)/#9(st) */
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)(store ? &ns_xlate_jit_tlb.st[0] : &ns_xlate_jit_tlb.ld[0]));
		emit32(jit, 0x8B000000u | (RSHADOW_BASE << 16) | (4u << 10) | (16u << 5) | 16u); /* ADD X16,X16,X10,LSL #4 */
		emit32(jit, 0xB9400000u | (16u << 5) | 17u);                                      /* LDR W17,[X16] */
		emit32(jit, 0x53000000u | (14u << 16) | (14u << 10) | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* UBFX W11,W11,#14,#1 */
		emit32(jit, 0x12000000u | (20u << 16) | (19u << 10) | (ea_reg << 5) | RSHADOW_BASE); /* AND W10,Wea,#0xfffff000 (20 ones, ROR 20) */
		emit32(jit, 0x2A000000u | (RSHADOW_TMP << 16) | (1u << 10) | (RSHADOW_BASE << 5) | RSHADOW_BASE); /* ORR W10,W10,W11,LSL #1 */
		emit32(jit, 0x32000000u | (RSHADOW_BASE << 5) | RSHADOW_BASE);                     /* ORR W10,W10,#1 */
		emit32(jit, 0x6B00001Fu | (RSHADOW_BASE << 16) | (17u << 5));                      /* CMP W17,W10 */
		to_miss1 = jit.emit.code_ptr; emit32(jit, 0);                                            /* B.NE miss */
		emit32(jit, 0x12000000u | (11u << 10) | (ea_reg << 5) | 17u);                      /* AND W17,Wea,#0xfff */
		emit32(jit, 0x7100001Fu | ((0x1000u - width) << 10) | (17u << 5));                 /* CMP W17,#(0x1000-width) */
		to_miss2 = jit.emit.code_ptr; emit32(jit, 0);                                            /* B.HI miss */
		emit32(jit, 0xF9400000u | (1u << 10) | (16u << 5) | RSHADOW_BASE);                 /* LDR X10,[X16,#8] */
		hit_aperture = jit.emit.code_ptr; emit32(jit, 0);                                        /* CBZ X10,legacy (aperture page) */
		hit_join = jit.emit.code_ptr; emit32(jit, 0);                                            /* B join */
	} else {
		++s_xl_jit_sites_forced_slow;
	}
	uint32_t *miss = jit.emit.code_ptr;
	uint32_t *keep = NULL, *served = NULL;
	if (!forced_slow) {
		emit32(jit, 0xF81F0FFEu);                                                    /* STR X30,[SP,#-16]! */
		emit32(jit, 0x2A0003E0u | (ea_reg << 16) | 16u);                             /* MOV W16,Wea */
		emit32(jit, 0x52800000u | ((width | (store ? 0x100u : 0u)) << 5) | 17u);     /* MOVZ W17,#flags */
		emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)&ns_xlate_jit_miss_stub);
		emit32(jit, 0xD63F0000u | (RSHADOW_BASE << 5));                              /* BLR X10 */
		emit32(jit, 0xF84107FEu);                                                    /* LDR X30,[SP],#16 */
		emit32(jit, 0xF100041Fu | (RSHADOW_BASE << 5));                              /* CMP X10,#1 */
		keep = jit.emit.code_ptr; emit32(jit, 0);                                          /* B.EQ legacy */
		served = jit.emit.code_ptr; emit32(jit, 0);                                        /* CBNZ X10,join */
	}
	/* Slow exit: re-run this instruction in the interpreter (precise DSI, straddle, ROM). */
	uint32_t *slow_start = jit.emit.code_ptr;
	assert(!s_sl_sink_cr.mem_in_body);
	const uint8_t r24_slow_saved = gs_r24_save();
	if (s_arena_pin_active && __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_DROP_XLATE_SLOW_STORE, 1))
		emit_arena_pin_flush(jit, true);
	else
		gs_r24_set(jit, GS_R24_MEM_X20);
	if (s_r1r2_pin_active)
		emit_r1r2_pin_flush_raw(jit);
	if (s_xl_cur_cold_flush && __builtin_expect(s_xl_cold_flush_mutant != XL_COLD_FLUSH_MUT_DROP_SLOW_FLUSH, 1)) {
		XlDirtyRegSnap snap;
		snap.capture(s_arena_pin_active);
		emit_xl_dirty_snap_flush(jit, snap);
	}
	if (s_xl_cur_rev_gpr_plus1 > 0 && __builtin_expect(!s_rev_cancel_mutant_drop_slow_rev, 1)) {
		const uint32_t rev_rT = (uint32_t)(s_xl_cur_rev_gpr_plus1 - 1u);
		if (s_xl_cur_rev_host == 0xffu) {
			a64_ldr_w_imm(jit.emit, RTMP2, RSTATE, PPCR_GPR(rev_rT));
			emit32(jit, 0x5AC00800u | (RTMP2 << 5) | RTMP2); /* REV W2, W2 */
		} else {
			emit32(jit, 0x5AC00800u | ((uint32_t)s_xl_cur_rev_host << 5) | RTMP2); /* REV W2, W(hT) */
		}
		a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_GPR(rev_rT));
	}
	if (s_sl_cur_ctr_host >= 0)
		a64_str_w_imm(jit.emit, s_sl_cur_ctr_host, RSTATE, PPCR_CTR);
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                                         /* MSR NZCV,X9 */
	if (s_vscr_sat_qc_armed)
		emit_vscr_sat_qc_flush_always(jit);
	if (s_xl_cur_flushed) {
		emit_inline_interp_call(jit, s_xl_cur_op, s_xl_cur_pc, JIT_EXIT_WHY_XLATE_SLOW);
	} else {
		++s_xl_jit_sites_unflushed;
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&ns_xlate_jit_unflushed_stop);
		emit32(jit, 0xD63F0200u);                                                    /* BLR X16 (never returns) */
		emit_bare_epilogue(jit);
	}
	uint32_t *join = jit.emit.code_ptr;
	gs_r24_restore(jit, r24_slow_saved);
	s_xl_b_overlay_slow += (uint64_t)(join - slow_start) * 4u;                   /* E1d */
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                                         /* MSR NZCV,X9 */
	uint32_t *to_done = jit.emit.code_ptr; emit32(jit, 0);                                 /* B done */
	if (!forced_slow) {
		*to_miss1 = 0x54000001u | off19(to_miss1, miss);                        /* B.NE */
		*to_miss2 = 0x54000008u | off19(to_miss2, miss);                        /* B.HI */
		*hit_join = 0x14000000u | ((uint32_t)((join - hit_join)) & 0x03ffffffu);
		*served = 0xB5000000u | off19(served, join) | RSHADOW_BASE;             /* CBNZ X10 */
		/* B.EQ legacy is patched by the caller once the legacy code starts. */
		*out_legacy_tbz = dr0;
		s_xl_keep_branch = keep;
		s_xl_aperture_branch = hit_aperture;
	} else {
		s_xl_keep_branch = NULL;
		s_xl_aperture_branch = NULL;
	}
	return to_done;
}

/* ---- #3174 WP6: the shortened translated-access hit path (NS_JIT_XLATE_FAST_HIT) -------------
 * Design and evidence: docs/planning/2026-11-20-XLATE-FAST-HIT.md.  Replaces the overlay above
 * (kept intact; NS_JIT_XLATE_FAST_HIT=0 emits it exactly as before) for every site the overlay
 * would serve, with the SAME route decision for every (MSR, EA, width, table state):
 *
 *     LDR  W11,[RSTATE,#MSR] ; TBZ W11,#4,keep            MSR[DR]=0 keeps today's route
 *     UBFX W10,Wea,#12,#10
 *     ADRP X16,table                                      (MOVZ/MOVK when out of ADRP range)
 *     ADD  X16,X16,X10,LSL #4 ; LDP X17,X10,[X16]         X17 = tag | ftag<<32, X10 = base
 *     ADD  W9,Wea,#(width-1)                              (omitted for width 1)
 *     ORR  W9,W9,#0xfff ; BFXIL W9,W11,#14,#1             comparator = last-byte page|0xffe|PR
 *     EOR  X17,X9,X17,LSR #32 ; CBNZ X17,miss             ftag == comparator, NZCV untouched
 *     CBZ  X10,keep ; B done                              base 0 = aperture/device page
 * miss: MRS X9,NZCV ; <the overlay's miss call, unchanged> ; B.EQ legacy ; CBNZ X10,served
 *     MSR NZCV,X9 ; <inline interpreter bridge for this instruction>   (ends the block)
 * served: MSR NZCV,X9 ; B done
 * keep: MRS X9,NZCV
 * legacy: <the existing base selection, unchanged; ends with MSR NZCV,X9>
 * done: <the caller's access, [X10, Wea, UXTW]>
 *
 * Hit path: 13 host instructions (12 for a byte access) against 23 for the overlay.  What each
 * removed overlay instruction did and what covers it now:
 *  - MRS/MSR NZCV (x9 save and restore, 2): nothing on the hit path writes NZCV (EOR+CBNZ/CBZ
 *    instead of CMP+B.NE), so any host flags live across the access survive untouched.  Every
 *    path that does write NZCV (the miss call's CMP, the legacy selection) starts with its own
 *    MRS.  NOT established: that any guest flag is live there today; lazy CR0 is disabled
 *    (lazy_update_cr0 is eager), so this is defensive, and the fixture's flag-clobbering mutant
 *    stays green until that changes (jit-test/run-xlate-fast-hit.py section 3a).
 *  - MOVZ/MOVK of the table address (3 -> 1): ADRP; the table is page-aligned (ppc-execute.cpp)
 *    so the entry is reached with no low-12 add; checked at emission, absolute fallback counted.
 *  - UBFX PR / AND page / ORR PR / ORR valid (4 -> ORR+BFXIL, 2): the ftag encoding
 *    (guest_xlate.h ns_xlate_jit_ftag) puts PR in bit 0 and constant ones in bits 1..11.
 *  - AND/CMP/B.HI page-straddle check (3 -> the ADD, 1): the comparator uses the page of the
 *    last byte; see ns_xlate_jit_ftag for why a straddling access can never match.
 *  - LDR X10,[X16,#8] (folded into the LDP) and the hit's B join + B done (2 branches -> 1).
 * Kept, and why: the per-access MSR load and DR test (MSR may change between blocks and inside
 * a block through a bridged instruction; a per-block test would need every MSR writer audited,
 * and DR=0 must stay as cheap as today); the CBZ on base 0 (aperture and whole-page device
 * entries keep the legacy route, which depends on the block's own x19 and on translation-time
 * lanes, so no constant base can stand for it).
 * What a hit skips is exactly what an overlay hit skipped: the legacy base selection and the
 * lanes emitted inside it (shadow, S1, NK split, EDP redirect, FMC census).  Misses, fills,
 * keep-route answers and slow exits are the overlay's own code, so [XLATE] REPORT jit{...}
 * counts the same events.
 * CONTRACT: scratch x9/x10/x11/x16/x17 (as the overlay plus x9, which the overlay used for the
 * saved NZCV and nothing reads after this function); x30 saved around the call; NZCV preserved
 * on every path.  Sites the overlay forces slow (an EA register among the scratch registers, a
 * width of 0 or above 0x80) keep the overlay unchanged.
 * NOT established: anything the overlay did not establish.  The fast path reads the same mirror
 * and so inherits its limits (a flush clears it; registry changes clear it at the next dispatch). */
int s_xl_fast_hit = -1;        /* NS_JIT_XLATE_FAST_HIT, latched at first emission */
uint64_t s_xlfh_sites = 0, s_xlfh_sites_adrp = 0, s_xlfh_sites_abs = 0, s_xlfh_bytes = 0,
                s_xlfh_overlay_sites = 0, s_xlfh_overlay_bytes = 0;
/* Fixture-only mutation knob (xlate-fast-hit-fixture.inc, NS_TEST_JIT_XLATE_FAST_HIT): names ONE
 * check the next emissions replace with a NOP (or, for STRADDLE, emit without the last-byte
 * ADD), so the fixture can show that check's negative control turns red without it.  Production
 * never sets it; it is read at emission, never by generated code. */
int s_xlfh_test_drop = -1;
/* #3174 compact real-mode (MSR[DR]=0) keep target (NS_JIT_DR0_KEEP_COMPACT, default ON,
 * =0 opts out).  At MSR[DR]=0 the legacy tail's answer is X19 for a non-arena block
 * whatever the VM-shadow flag says (both CBZ and the shadow body's own DR test land on
 * `MOV X10,X19`) and S1's DR=0 low arm loads JIT_MEM_BASE, which equals X19 for every
 * non-arena block.  So the fast hit's TBZ (DR=0) branches directly to `MOV X10,X19 ; B done`,
 * with no NZCV save/restore (neither instruction writes flags).  Plain terms: real-mode
 * accesses (NanoKernel exception entry/exit) stop walking 14 instructions to arrive at a
 * constant.  NOT established: arena blocks (X19 = NATMEM_EMU, where S1's DR=0 arm differs),
 * nor with NK split, EDP redirect, FMC/shadow census, VM-on shadow, canonical policy, or
 * fixture mutants armed — those refuse compaction at translation time and keep the legacy
 * tail verbatim. */
#ifndef NS_JIT_DR0_KEEP_COMPACT_DEFAULT
#endif
int s_dr0c = -1;
uint64_t s_dr0c_sites = 0, s_dr0c_refused_arena = 0, s_dr0c_refused_lane = 0;
/* #3174 Direction 2 Stage 1: block-level W12 MSR hoist on the XLATE fast-hit path
 * (NS_JIT_MSR_HOIST, default ON, =0 opts out).  No JIT-compiled PPC instruction
 * mutates PPCR_MSR mid-block (mtmsr/rfi/sc/taken-trap all exit), X12/W12 is unused
 * by RA and all emitters, and ns_xlate_jit_miss_stub / lay_mmio_thunk / fptb /
 * ns_jit_fp_slow_tramp preserve x12.  For blocks with >= 2 memory ops, load W12 once after chain_entry_start + poll
 * + pre-body observers (before insn_code_offset[0]) so ABI, chained, and intra-block
 * paths all see fresh MSR; reload W12 on emit_emulop_fline_bridge unhandled fallthrough.
 * NOT established: blocks with < 2 memory ops (no hoist, zero extra insns), nor when
 * fixture fast-hit drop mutants are armed. */
static_assert((sizeof(ns_xlate_jit_tlb.ld) & 0xfffu) == 0 &&
              offsetof(ns_xlate_jit_tlb_tables_t, st) == sizeof(ns_xlate_jit_tlb.ld) &&
              kXlTlbStOffPages >= 1u && kXlTlbStOffPages < 4096u,
              "st table must follow 4 KiB-aligned ld table within ADD LSL#12 range");
static_assert(NS_XLATE_JIT_TLB_LD_ENTRIES != 2048u || kXlTlbStFromLdAddInsn == 0x914021AEu,
              "2048-entry load table must emit ADD X14, X13, #0x8000 (0x914021AE)");
#ifndef NS_JIT_MSR_HOIST_DEFAULT
#endif
#ifndef NS_JIT_XLATE_FAST_TIGHT_DEFAULT
#endif
int s_xl_msr_hoist = -1;
int s_xl_fast_tight = -1;
int s_xl_fast_tight_mutant = 0; /* fixture-only: 1=ea_wrap_cold_drop, 2=tlb_hoist_clobber */
bool s_xl_msr_hoisted = false;
bool s_xl_tlb_ld_hoisted = false;
bool s_xl_tlb_st_hoisted = false;
uint64_t s_xl_fast_tight_sites = 0, s_xl_fast_tight_tlb_hoisted = 0,
                s_xl_fast_tight_wrap_absorbed = 0;
int s_xl_msr_hoist_test_drop = 0; /* fixture-only: 1=drop LDR W12, 2=hoist before chain_entry_start */
bool s_xl_msr_hoist_test_clobber_mid = false; /* fixture-only: clobber W12 then call reload before insn 1 */
uint64_t s_xl_msr_hoist_blocks = 0, s_xl_msr_hoist_sites = 0,
                s_xl_msr_hoist_reloads = 0, s_xl_msr_hoist_refused = 0;

/* #3492 Candidate 1: single-base XLATE fast path for multi-word lmw/stmw (rd <= 30).
 * WHY (technical): each lmw/stmw previously ran emit_shadow_base() + emit_xlate_fast_hit()
 * on every word (up to 32 times per instruction). Running emit_xlate_fast_hit(RTMP0, width,
 * store, fh) ONCE for the entire contiguous [EA, EA + (32-rd)*4) span checks page straddle,
 * MSR[DR], MSR[PR], TLB tag, and aperture in one shot; on hit/fill, a single ADD X10,X10,W0,UXTW
 * serves all (32-rd) words via scaled immediate LDR/STR [X10, #off]. On DR=0/aperture/keep,
 * execution falls through to the existing per-word fallback using the exact same RA-preserving
 * register moves so neither branch diverges the GPR RA cache. Plain terms: translate an lmw/stmw
 * once instead of once per register.
 * Gated OFF when any per-word observer/test/canonical lane is armed; NOT gated off on Stage 6
 * EDP redirect (which is checked up front by emit_stage6_edp_transfer_preflight). */
#ifndef NS_JIT_MULTI_XLATE_FAST_DEFAULT
#endif
int s_xl_multi_fast = -1;
uint64_t s_xl_multi_lmw_sites = 0, s_xl_multi_stmw_sites = 0,
                s_xl_multi_words_saved = 0, s_xl_multi_refused = 0;

int s_xl_straddle = -1;
uint64_t s_xl_straddle_lmw_sites = 0, s_xl_straddle_stmw_sites = 0,
                s_xl_straddle_hits = 0, s_xl_straddle_slow = 0;
int s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;

/* #36: single-probe 128-bit XLATE fast path for AltiVec lvx/lvxl/stvx/stvxl.
 * WHY (technical): each lvx/stvx previously flushed/invalidated VR RA and ran four
 * separate 32-bit word XLATE probes + 4x REV W + 4x STR/LDR W (~43-45 hot insns plus
 * a 4x32 <-> 128 store-to-load forwarding stall). Because lvx/stvx masks EA & ~15,
 * all 16 bytes lie strictly inside one 4 KiB page and can never straddle or wrap 2^32.
 * Running emit_xlate_fast_hit(RTMP0, 16, store, fh) once verifies DR=1, PR, TLB tag,
 * and non-aperture RAM; on hit/fill, LDR/STR Q [X10, W0, UXTW] + REV32.16B transfers
 * all 16 bytes in ev_mixed order directly into/from the VR RA slot (~9 hot insns, 0
 * stalls). On DR=0/aperture/non-RAM keep, execution routes to the 4-word MMIO-decodable
 * fallback (preserving A64DecodeMMIOAccess, hot MMIO backpatching, partial-update order,
 * and exact VR RA convergence). Gated off when any opt-in observer/policy lane is armed. */
#ifndef NS_JIT_VEC_XLATE_FAST_DEFAULT
#endif
int s_xl_vec_fast = -1;
uint64_t s_xl_vec_lvx_sites = 0, s_xl_vec_stvx_sites = 0,
                s_xl_vec_probes_saved = 0, s_xl_vec_cold_split = 0, s_xl_vec_refused = 0;

/* #3493 Track 1 Step 3B: compile-time contiguous sequential-base XLATE coalescing
 * (NS_JIT_SEQ_SPAN_COALESCE, default ON, =0 opts out). Scans consecutive straight-line
 * D-form loads or stores sharing (rA != 0, is_store) within a <=128 B span (Pattern 1)
 * or a non-update + update lwz/lwzu or stw/stwu pair (Pattern 2), emitting ONE upfront
 * emit_xlate_fast_hit(EA_lo, span, is_store, fh) + direct LDUR/STUR fast path and
 * zero-RA-divergence keep: per-op fallback (same architecture as #3529 lmw/stmw). */
#ifndef NS_JIT_SEQ_SPAN_COALESCE_DEFAULT
#endif
int s_xl_seq_coalesce = -1;
int s_xl_seq_coalesce_mutant = SEQ_COAL_MUT_NONE;
uint64_t s_xl_seq_runs = 0, s_xl_seq_ops_saved = 0,
                s_xl_seq_update_pairs = 0, s_xl_seq_alu_bridged = 0, s_xl_seq_refused = 0;
/* #15: out-of-line legacy base selection stub (NS_JIT_XLATE_OOL_LEGACY, default ON, =0 opts out).
 * On Coherent Memory XLATE fast-hit sites, the legacy fallback (VM shadow check + EDP redirect +
 * Stage 6 edge tail) is cold on DR=1 translated hits yet emitted ~298.7 B inline per site.
 * Move it into one pure-AArch64 leaf stub laid once per code-cache generation (s_xl_legacy_stub),
 * called with BL (+/-128 MiB) or ADRP+ADD+BLR / imm64+BLR fallback.
 * CONTRACT: entry expects X9 = saved NZCV, X16 = zero-extended 32-bit EA,
 * W17 = width | (lane << 8) | (edp_armed << 10) | (stage6 << 11) | (s1_on << 12),
 * X19 = RMEMBASE, X20 = RSTATE.
 * Exit sets X10 = selected base, restores NZCV from X9, and clobbers only X9/X10/X11/X16/X17
 * (preserves X0..X8, W12/RSHADOW_MSR, X13..X15, X18..X29, Q0..Q31, FPSR, FPCR; caller saves X30).
 * NOT used when diagnostic lanes (shadow_census, shadow_jit_probe, FMC) are armed or
 * outside fast_hit (overlay and non-XLATE paths stay unchanged). */
#ifndef NS_JIT_XLATE_OOL_LEGACY_DEFAULT
#endif
int s_xl_ool_legacy = -1;
int s_xl_ool_legacy_force_far = 0; /* fixture-only: 1=force ADRP+ADD+BLR, 2=force imm64+BLR */
uint32_t *s_xl_legacy_stub = NULL;
uint64_t s_xl_legacy_stub_words = 0;
uint64_t s_xl_ool_legacy_sites = 0, s_xl_ool_legacy_bl = 0,
                s_xl_ool_legacy_blr = 0, s_xl_ool_legacy_refused = 0;
void emit_xl_legacy_stub_call(JitCompilerState &jit)
{
	const int64_t off = (int64_t)((uint8_t *)s_xl_legacy_stub - (uint8_t *)jit.emit.code_ptr);
	if (__builtin_expect(s_xl_ool_legacy_force_far == 0, 1) &&
	    off >= -(int64_t)0x08000000 && off < (int64_t)0x08000000) {
		emit32(jit, 0x94000000u | (((uint32_t)(off >> 2)) & 0x03ffffffu)); /* BL s_xl_legacy_stub */
		++s_xl_ool_legacy_bl;
		return;
	}
	const uintptr_t target = (uintptr_t)s_xl_legacy_stub;
	const int64_t page_delta = (int64_t)(target >> 12) - (int64_t)((uintptr_t)jit.emit.code_ptr >> 12);
	if (__builtin_expect(s_xl_ool_legacy_force_far != 2, 1) &&
	    page_delta >= -(1ll << 20) && page_delta < (1ll << 20)) {
		const uint32_t imm = (uint32_t)page_delta & 0x1fffffu;
		emit32(jit, 0x90000000u | ((imm & 3u) << 29) | ((imm >> 2) << 5) | RSHADOW_BASE); /* ADRP X10,stub@page */
		const uint32_t pageoff = (uint32_t)(target & 0xfffu);
		if (pageoff != 0)
			emit32(jit, 0x91000000u | (pageoff << 10) | (RSHADOW_BASE << 5) | RSHADOW_BASE); /* ADD X10,X10,#off */
	} else {
		emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)s_xl_legacy_stub);
	}
	emit32(jit, 0xD63F0000u | (RSHADOW_BASE << 5)); /* BLR X10 */
	++s_xl_ool_legacy_blr;
}
/* #15: full hot/cold split for XLATE fast-hit sites + shared miss/slow-exit trampolines
 * (NS_JIT_XLATE_HOT_COLD, default ON, =0 opts out to inline cold tail).
 * Moves the cold miss call, interpreter slow exit, DR=0 compact arm, and OOL legacy call
 * out of the hot block body into a per-block cold section emitted after the block epilogue.
 * The hot body keeps only the 10-11 insn hit path and falls straight through to LDR/STR
 * (zero taken branches on hit).  TBZ imm14 (+/-32 KiB) reach is guaranteed by capping the
 * pending span + cold reserve below 28 KiB and refusing deferral on oversized blocks. */
#ifndef NS_JIT_XLATE_HOT_COLD_DEFAULT
#endif
int s_xl_hot_cold = -1;
uint32_t *s_xl_miss_tramp = NULL;
uint32_t *s_xl_slow_exit_stub = NULL;
uint32_t *s_xl_slow_exit_r1r2_stub = NULL;
uint32_t *s_xl_ea_wrap_tramp = NULL;
uint32_t *s_xl_multi_straddle_tramp = NULL;
uint64_t s_xl_hot_cold_sites = 0, s_xl_hot_cold_hot_bytes = 0, s_xl_hot_cold_cold_bytes = 0,
                s_xl_hot_cold_slow_stub = 0, s_xl_hot_cold_miss_bl = 0, s_xl_hot_cold_refused = 0;
XlColdEntry s_xl_cold[XL_COLD_MAX];
int s_xl_cold_count = 0;
size_t s_xl_cold_est_bytes = 0;
bool s_xl_cold_active = false;
XlWrapSlowColdEntry s_xl_wrap_slow_cold[XL_WRAP_SLOW_COLD_MAX];
int s_xl_wrap_slow_cold_count = 0;
size_t s_xl_wrap_slow_cold_est_bytes = 0;
void emit_xl_multi_straddle_call(JitCompilerState &jit)
{
	if (s_xl_multi_straddle_tramp) {
		const int64_t off = (int64_t)((uint8_t *)s_xl_multi_straddle_tramp - (uint8_t *)jit.emit.code_ptr);
		if (off >= -(int64_t)0x08000000 && off < (int64_t)0x08000000) {
			emit32(jit, 0x94000000u | (((uint32_t)(off >> 2)) & 0x03ffffffu)); /* BL s_xl_multi_straddle_tramp */
			return;
		}
	}
	emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)&ns_xlate_multi_straddle_stub);
	emit32(jit, 0xD63F0000u | (RSHADOW_BASE << 5)); /* BLR X10 */
}
void emit_xl_miss_call(JitCompilerState &jit)
{
	(void)ns_xl_leaf_fastfill_enabled();
	if (ns_xl_hot_cold_enabled() && s_xl_miss_tramp) {
		const int64_t off = (int64_t)((uint8_t *)s_xl_miss_tramp - (uint8_t *)jit.emit.code_ptr);
		if (off >= -(int64_t)0x08000000 && off < (int64_t)0x08000000) {
			emit32(jit, 0x94000000u | (((uint32_t)(off >> 2)) & 0x03ffffffu)); /* BL s_xl_miss_tramp */
			++s_xl_hot_cold_miss_bl;
			return;
		}
	}
	emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)&ns_xlate_jit_miss_stub);
	emit32(jit, 0xD63F0000u | (RSHADOW_BASE << 5)); /* BLR X10 */
}
/* Shared slow-exit flush + MSR NZCV restore + interpreter bridge used by
 * deferred cold_tails, deferred wrap_slow_cold_tails, and inline fallback paths.
 * Expects live guest NZCV saved in RSHADOW_NZCV (X9) on entry. */
void emit_xl_slow_exit_with_snap(JitCompilerState &jit, bool arena_pin_active, bool r1r2_pin_active,
                                        const XlDirtyRegSnap &snap,
                                        uint8_t sl_ctr_reg_plus1, bool vscr_sat_qc_armed,
                                        uint32_t cur_op, uint32_t cur_pc, bool cur_flushed,
                                        int icount_pos, uint8_t rev_gpr_plus1, uint8_t rev_host_reg,
                                        bool in_self_loop_mem)
{
	if (arena_pin_active && __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_DROP_XLATE_SLOW_STORE, 1))
		emit_arena_pin_flush(jit, true);
	else
		gs_r24_set(jit, GS_R24_MEM_X20);
	/* If rev_fix reverses r1 or r2 in RSTATE, flush W6/W7 before rev_fix so
	 * rev_fix wins and s_xl_slow_exit_r1r2_stub cannot clobber the reversed word. */
	const bool rev_touches_r1r2 = (rev_gpr_plus1 == 2u || rev_gpr_plus1 == 3u);
	if (r1r2_pin_active && rev_touches_r1r2)
		emit_r1r2_pin_flush_raw(jit);
	if (snap.n_stores > 0 && __builtin_expect(s_xl_cold_flush_mutant != XL_COLD_FLUSH_MUT_DROP_SLOW_FLUSH, 1))
		emit_xl_dirty_snap_flush(jit, snap);
	if (rev_gpr_plus1 > 0 && __builtin_expect(!s_rev_cancel_mutant_drop_slow_rev, 1)) {
		const uint32_t rev_rT = (uint32_t)(rev_gpr_plus1 - 1u);
		if (rev_host_reg == 0xffu) {
			a64_ldr_w_imm(jit.emit, RTMP2, RSTATE, PPCR_GPR(rev_rT));
			emit32(jit, 0x5AC00800u | (RTMP2 << 5) | RTMP2); /* REV W2, W2 */
		} else {
			emit32(jit, 0x5AC00800u | ((uint32_t)rev_host_reg << 5) | RTMP2); /* REV W2, W(hT) */
		}
		a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_GPR(rev_rT));
	}
	if (sl_ctr_reg_plus1 > 0)
		a64_str_w_imm(jit.emit, (int)sl_ctr_reg_plus1 - 1, RSTATE, PPCR_CTR);
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                                         /* MSR NZCV,X9 */
	if (in_self_loop_mem && s_sl_sink_cr.mem_committed) {
		/* Iter-0 pre-loop entry carries unreachable sentinel NZCV=0x50000000; skip
		 * CR materialization so pre-loop RSTATE.cr[sink_crd] (e.g. 0x0 or 0xC)
		 * stays intact. On iter >= 1, materialize iter (k-1)'s sunk CR[sink_crd]. */
		emit32(jit, 0x531C7D20u); /* UBFX W0, W9, #28, #4 (preserves NZCV) */
		emit32(jit, 0x51001400u); /* SUB  W0, W0, #5     (preserves NZCV) */
		uint32_t *cbz_loc = jit.emit.code_ptr;
		emit32(jit, 0x34000000u | RTMP0); /* CBZ W0, skip_cr_mat */
		if (__builtin_expect(!s_sl_sink_cr_mem_mutant_drop_mat, 1))
			emit_cr_field_from_nzcv_core_pub(jit, s_sl_sink_cr.mem_crd, s_sl_sink_cr.mem_lt_cond);
		*cbz_loc = 0x34000000u | (((uint32_t)(jit.emit.code_ptr - cbz_loc) & 0x7ffffu) << 5) | RTMP0;
	}
	if (vscr_sat_qc_armed)
		emit_vscr_sat_qc_flush_always(jit);
	const bool defer_r1r2 = r1r2_pin_active && !rev_touches_r1r2;
	emit_xl_slow_exit_body(jit, cur_op, cur_pc, cur_flushed, icount_pos, defer_r1r2);
}
void emit_xl_inline_slow_exit_body(JitCompilerState &jit)
{
	assert(!s_sl_sink_cr.mem_in_body);
	const uint8_t r24_slow_saved = gs_r24_save();
	XlDirtyRegSnap snap;
	if (s_xl_cur_cold_flush)
		snap.capture(s_arena_pin_active);
	else
		snap.clear();
	const uint8_t sl_ctr_reg_plus1 = (s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
	emit_xl_slow_exit_with_snap(jit, s_arena_pin_active, s_r1r2_pin_active, snap, sl_ctr_reg_plus1,
	                            s_vscr_sat_qc_armed, s_xl_cur_op, s_xl_cur_pc,
	                            s_xl_cur_flushed, -1, s_xl_cur_rev_gpr_plus1,
	                            s_xl_cur_rev_host);
	gs_r24_restore(jit, r24_slow_saved);
}
void emit_xl_wrap_slow_exit_inline(JitCompilerState &jit)
{
	assert(!s_sl_sink_cr.mem_in_body);
	/* ns_ea_wrap_stub preserves NZCV; capture it before flushes clobber flags. */
	emit32(jit, 0xD53B4200u | RSHADOW_NZCV);                                         /* MRS X9,NZCV */
	emit_xl_inline_slow_exit_body(jit);
}
/* The overlay's own refusal (emit_xlate_overlay forced_slow), shared so both emitters agree. */
void emit_xlate_fast_hit(JitCompilerState &jit, int ea_reg, uint32_t width, bool store, XlFastHitSite &s,
                                XlColdEntry *defer_out, bool multi_straddle)
{
	auto off19 = [](uint32_t *from, uint32_t *to) -> uint32_t {
		return ((uint32_t)(((uint8_t *)to - (uint8_t *)from) >> 2) & 0x7ffffu) << 5;
	};
	const int drop = s_xlfh_test_drop;
	++s_xl_jit_sites;
	++s_xlfh_sites;
	const bool tight = ns_xl_fast_tight_enabled() && drop < 0;
	const bool dr_folded = tight;
	const uint32_t msr_reg = s_xl_msr_hoisted ? RSHADOW_MSR : RSHADOW_TMP;
	if (dr_folded) {
		++s_xl_fast_tight_sites;
		if (s_xl_msr_hoisted) {
			++s_xl_msr_hoist_sites;
		} else {
			emit_xl_pack_msr_to_w12(jit);
		}
	} else {
		if (s_xl_msr_hoisted) {
			++s_xl_msr_hoist_sites;
		} else {
			emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#MSR] */
		}
		s.to_keep[0] = jit.emit.code_ptr;
		emit32(jit, drop == XLFH_DROP_DR ? 0xD503201Fu : 0x36200000u | msr_reg);            /* TBZ W11/W12,#4,keep */
		if (drop == XLFH_DROP_DR) s.to_keep[0] = NULL;
	}
	const bool use_store_tbl = store && drop != XLFH_DROP_TABLE;
	emit32(jit, xl_tlb_ubfx_insn(use_store_tbl, (uint32_t)ea_reg, RSHADOW_BASE)); /* UBFX W10,Wea,#12,#11(ld)/#9(st) */
	const bool tlb_hoisted = tight && (use_store_tbl ? s_xl_tlb_st_hoisted : s_xl_tlb_ld_hoisted);
	uint32_t tbl_base_reg = 16u;
	if (tlb_hoisted) {
		tbl_base_reg = use_store_tbl ? RSHADOW_TLB_ST : RSHADOW_TLB_LD;
		++s_xlfh_sites_adrp;
		++s_xl_fast_tight_tlb_hoisted;
	} else {
		const uintptr_t table = (uintptr_t)(use_store_tbl ? &ns_xlate_jit_tlb.st[0] : &ns_xlate_jit_tlb.ld[0]);
		const int64_t page_delta = (int64_t)(table >> 12) - (int64_t)((uintptr_t)jit.emit.code_ptr >> 12);
		if (drop != XLFH_FORCE_ABS && (table & 0xfffu) == 0 && page_delta >= -(1ll << 20) &&
		    page_delta < (1ll << 20)) {
			const uint32_t imm = (uint32_t)page_delta & 0x1fffffu;
			emit32(jit, 0x90000000u | ((imm & 3u) << 29) | ((imm >> 2) << 5) | 16u);  /* ADRP X16,table */
			++s_xlfh_sites_adrp;
		} else {
			emit_load_imm64(jit, 16, (uint64_t)table);                                  /* fallback, counted */
			++s_xlfh_sites_abs;
		}
	}
	emit32(jit, 0x8B000000u | (RSHADOW_BASE << 16) | (4u << 10) | (tbl_base_reg << 5) | 16u); /* ADD X16,Xbase,X10,LSL #4 */
	emit32(jit, 0xA9400000u | (RSHADOW_BASE << 10) | (16u << 5) | 17u);              /* LDP X17,X10,[X16] */
	if (dr_folded) {
		if (width > 1)
			emit32(jit, 0x11000000u | ((width - 1u) << 10) | ((uint32_t)ea_reg << 5) | RSHADOW_NZCV); /* ADD W9,Wea,#(width-1) */
		else
			emit32(jit, 0x2A0003E0u | ((uint32_t)ea_reg << 16) | RSHADOW_NZCV);      /* MOV W9,Wea */
		emit32(jit, 0x33002D89u);                                                    /* BFXIL W9,W12,#0,#12 */
	} else {
		int cmp_src = ea_reg;
		if (width > 1 && drop != XLFH_DROP_STRADDLE) {
			emit32(jit, 0x11000000u | ((width - 1u) << 10) | ((uint32_t)ea_reg << 5) | RSHADOW_NZCV); /* ADD W9,Wea,#(width-1) */
			cmp_src = RSHADOW_NZCV;
		}
		emit32(jit, 0x32000000u | (11u << 10) | ((uint32_t)cmp_src << 5) | RSHADOW_NZCV); /* ORR W9,Wsrc,#0xfff */
		emit32(jit, drop == XLFH_DROP_PR ? 0xD503201Fu :
		       0x33000000u | (14u << 16) | (14u << 10) | (msr_reg << 5) | RSHADOW_NZCV); /* BFXIL W9,W11/W12,#14,#1 */
	}
	if (drop == XLFH_MUT_FLAGS)
		emit32(jit, 0xEB400000u | (17u << 16) | (32u << 10) | (RSHADOW_NZCV << 5) | 31u); /* mutant: CMP X9,X17,LSR #32 */
	else
		emit32(jit, 0xCA400000u | (17u << 16) | (32u << 10) | (RSHADOW_NZCV << 5) | 17u); /* EOR X17,X9,X17,LSR #32 */
	if (drop == XLFH_DROP_TAG)
		emit32(jit, 0x92402E31u);                                                        /* mutant: AND X17,X17,#0xfff (drop page tag) */
	uint32_t *to_miss = jit.emit.code_ptr;
	emit32(jit, 0);                                                                      /* CBNZ X17,miss */
	s.to_keep[1] = NULL;
	if (defer_out) {
		/* Hot/cold split: hit falls straight through to caller's LDR/STR (no B done). */
		defer_out->to_keep[0] = s.to_keep[0];
		defer_out->to_keep[1] = NULL;
		defer_out->to_miss = to_miss;
		defer_out->miss_is_bne = (drop == XLFH_MUT_FLAGS);
		defer_out->dr_folded = dr_folded;
		defer_out->drop_aperture = (drop == XLFH_DROP_APERTURE);
		defer_out->done_ptr = jit.emit.code_ptr;
		return;
	}
	s.to_done[0] = jit.emit.code_ptr; emit32(jit, 0x14000000u);                           /* B done */
	/* miss: the overlay's call sequence, after saving NZCV (its CMP writes the flags). */
	uint32_t *miss = jit.emit.code_ptr;
	if (drop == XLFH_MUT_FLAGS)
		*to_miss = 0x54000001u | off19(to_miss, miss);                          /* mutant: B.NE miss */
	else
		*to_miss = 0xB5000000u | off19(to_miss, miss) | 17u;
	if (dr_folded) {
		s.to_keep[0] = jit.emit.code_ptr;
		emit32(jit, 0x36200000u | RSHADOW_MSR);                                      /* TBZ W12,#4,dr0c_or_keep */
	}
	if (drop == XLFH_MUT_FLAGS)
		emit32(jit, 0xCA400000u | (17u << 16) | (32u << 10) | (RSHADOW_NZCV << 5) | 17u); /* EOR X17,X9,X17,LSR #32 */
	emit32(jit, 0xD53B4200u | RSHADOW_NZCV);                                         /* MRS X9,NZCV */
	if (drop != XLFH_DROP_APERTURE) {
		emit32(jit, 0xF108023Fu);                                                    /* CMP X17,#0x200 */
		s.keep_beq[1] = jit.emit.code_ptr; emit32(jit, 0x54000000u);                      /* B.EQ legacy (aperture hit) */
	} else {
		s.keep_beq[1] = NULL;
	}
	s.to_straddle[0] = NULL;
	s.to_straddle[1] = NULL;
	if (multi_straddle) {
		/* Cold pre-miss straddle check (Directive 2.3): routes 2-page lmw/stmw
		 * straddles straight to straddle_helper in 1 SIMD spill instead of
		 * paying ns_xlate_jit_miss_stub's 704 B spill first. */
		emit32(jit, 0x12000000u | (11u << 10) | ((uint32_t)ea_reg << 5) | 17u);      /* AND W17,Wea,#0xfff */
		emit32(jit, 0x7100001Fu | (((0x1000u - width) & 0xfffu) << 10) | (17u << 5)); /* CMP W17,#(0x1000-width) */
		s.to_straddle[0] = jit.emit.code_ptr;
		emit32(jit, 0x54000008u);                                                    /* B.HI straddle_helper */
	}
	emit32(jit, 0xF81F0FFEu);                                                        /* STR X30,[SP,#-16]! */
	emit32(jit, 0x2A0003E0u | ((uint32_t)ea_reg << 16) | 16u);                       /* MOV W16,Wea */
	const uint32_t miss_flags = width | (store ? 0x100u : 0u) | (multi_straddle ? 0x200u : 0u);
	emit32(jit, 0x52800000u | (miss_flags << 5) | 17u);                              /* MOVZ W17,#flags */
	emit_xl_miss_call(jit);
	emit32(jit, 0xF84107FEu);                                                        /* LDR X30,[SP],#16 */
	emit32(jit, 0xF100041Fu | (RSHADOW_BASE << 5));                                  /* CMP X10,#1 */
	s.keep_beq[0] = jit.emit.code_ptr; emit32(jit, 0x54000000u);                          /* B.EQ legacy */
	if (multi_straddle) {
		emit32(jit, 0xF100081Fu | (RSHADOW_BASE << 5));                              /* CMP X10,#2 */
		s.to_straddle[1] = jit.emit.code_ptr;
		emit32(jit, 0x54000000u);                                                    /* B.EQ straddle_helper */
	}
	uint32_t *served_cbnz = jit.emit.code_ptr; emit32(jit, 0);                            /* CBNZ X10,served */
	/* Slow exit: re-run this instruction in the interpreter (precise DSI, straddle, ROM). */
	emit_xl_inline_slow_exit_body(jit);
	uint32_t *served = jit.emit.code_ptr;
	*served_cbnz = 0xB5000000u | off19(served_cbnz, served) | RSHADOW_BASE;
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                                         /* MSR NZCV,X9 */
	s.to_done[1] = jit.emit.code_ptr; emit32(jit, 0x14000000u);                           /* B done */
}
#else
#endif

/* Stage 5 counts attempted native arena data operations before either XLATE
 * path branches away. Preserve EA, scratch registers and NZCV even for unusual
 * EA register allocations; this observer must never affect guest execution.
 * Counts include attempts later retried or bridged, not retired accesses. */
/* Test-only override is set by the in-process XLATE fixture, never by a
 * product option. It lets that fixture exercise the arena-only emission. */
bool s_wp3_arena_fixture_force = false;
/* Set only by the in-process fixture to prove its missing-observer control. */
bool s_wp3_arena_fixture_drop = false;
bool wp3_arena_census_armed()
{
	static int armed = -1;
	if (armed < 0) {
		const char *e = getenv("NS_CONTRACT_TRIPWIRE");
		armed = e && strcmp(e, "1") == 0;
	}
	return armed != 0;
}
void emit_wp3_arena_attempt(JitCompilerState &jit, int ea_reg, uint32_t width, bool store, uint32_t pc,
                                    bool canonical)
{
	if (!wp3_arena_census_armed() || (s_wp3_arena_fixture_force && s_wp3_arena_fixture_drop) ||
	    (!s_wp3_arena_fixture_force && !jit_pc_in_arena_emulator(pc))) return;
	NsWp3ArenaCensus &c = ns_wp3_arena_census();
	if (!width || width > 0xfffu || ea_reg == 31) { ++c.refused_sites; return; }
	const int side = store ? 1 : 0;
	a64_stp_pre(jit.emit, 9, 10, A64_SP, -16);
	a64_stp_pre(jit.emit, 11, 16, A64_SP, -16);
	emit32(jit, 0x2A0003E0u | ((uint32_t)ea_reg << 16) | 16u); /* MOV W16,Wea */
	emit32(jit, 0xD53B4200u | 9u); /* MRS X9,NZCV */
	emit_shadow_access_bump(jit, canonical ? &c.canonical_attempts[side] : &c.attempts[side]);
	auto overlap = [&](uint32_t lo, uint32_t hi, uint64_t *counter) {
		emit32(jit, 0x91000000u | (width << 10) | (16u << 5) | 11u); /* ADD X11,X16,#width */
		emit_load_imm32(jit, 10, (int32_t)lo);
		emit32(jit, 0xEB00001Fu | (10u << 16) | (11u << 5)); /* CMP X11,X10 */
		uint32_t *below = jit.emit.code_ptr; emit32(jit, 0); /* B.LS done */
		emit_load_imm32(jit, 10, (int32_t)hi);
		emit32(jit, 0x6B00001Fu | (10u << 16) | (16u << 5)); /* CMP W16,W10 */
		uint32_t *above = jit.emit.code_ptr; emit32(jit, 0); /* B.HS done */
		emit_shadow_access_bump(jit, counter);
		uint32_t *done = jit.emit.code_ptr;
		*below = 0x54000009u | ((((uint32_t)(done - below)) & 0x7ffffu) << 5);
		*above = 0x54000002u | ((((uint32_t)(done - above)) & 0x7ffffu) << 5);
	};
	overlap(0x68ff0000u, 0x69000000u, canonical ? &c.canonical_forge[side] : &c.forge_window[side]);
	overlap(0x68fff000u, 0x69000000u, canonical ? &c.canonical_edp[side] : &c.edp_page[side]);
	emit32(jit, 0xD51B4200u | 9u); /* MSR NZCV,X9 */
	a64_ldp_post(jit.emit, 11, 16, A64_SP, 16);
	a64_ldp_post(jit.emit, 9, 10, A64_SP, 16);
}

#if !defined(PPC_JIT_STANDALONE_HARNESS)
static void emit_stage6_edp_edge_tail(JitCompilerState &jit, int ea_reg, uint32_t width)
{
	// W11 holds EA - EDP and the wholly in-page case has branched away.
	// Adding width-1 folds the two crossing ranges into [0,PAGE+width-1).
	// Keep X9 and X10 intact for the non-crossing continuation.
	auto cond = [](uint32_t *from, uint32_t *to, unsigned cc) {
		*from = 0x54000000u | ((static_cast<uint32_t>(to - from) & 0x7ffffu) << 5) | cc;
	};
	emit32(jit, 0x11000000u | ((width - 1) << 10) | (RSHADOW_TMP << 5) | RSHADOW_TMP);
	// The upper bound uses two immediates because PAGE+width-1
	// is too large for the unshifted CMP, and not a multiple of 4 KiB.
	emit32(jit, 0x7140001Fu | (1u << 10) | (RSHADOW_TMP << 5));
	uint32_t *lower_edge = jit.emit.code_ptr; emit32(jit, 0);
	emit32(jit, 0x51400000u | (1u << 10) | (RSHADOW_TMP << 5) | RSHADOW_TMP);
	emit32(jit, 0x7100001Fu | ((width - 1) << 10) | (RSHADOW_TMP << 5));
	uint32_t *not_crossing = jit.emit.code_ptr; emit32(jit, 0);
	cond(lower_edge, jit.emit.code_ptr, A64_CC_CC);
	emit_load_imm64(jit, RSHADOW_TMP, (uint64_t)(uintptr_t)&ns_edp_redirect_jit_base);
	emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP);
	uint32_t *not_active = jit.emit.code_ptr; emit32(jit, 0);
	emit32(jit, 0x2A0003E0u | ((uint32_t)ea_reg << 16)); /* MOV W0,Wea */
	emit_load_imm32(jit, 1, (int32_t)width);
	emit_load_imm64(jit, RSHADOW_TMP, (uint64_t)(uintptr_t)&ns_edp_stage6_reject_span);
	emit32(jit, 0xD63F0000u | (RSHADOW_TMP << 5)); /* BLR X11, never returns */
	cond(not_crossing, jit.emit.code_ptr, A64_CC_CS);
	*not_active = 0xB4000000u | ((static_cast<uint32_t>(jit.emit.code_ptr - not_active) & 0x7ffffu) << 5) | RSHADOW_TMP;
}
#endif

void emit_stage6_edp_transfer_preflight(JitCompilerState &jit, int ea_reg, uint32_t width)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (!ns_edp_stage6_armed || width <= 1)
		return;
	// String and multiple-word lowerings must check the total operand
	// before their first register/memory write, as the interpreter does.
	emit32(jit, 0xD53B4200u | RSHADOW_NZCV);
	emit_load_imm32(jit, RSHADOW_TMP, (int32_t)NS_EDP_REDIRECT_FORGE_EDP);
	emit32(jit, 0x4B000000u | (RSHADOW_TMP << 16) | (ea_reg << 5) | RSHADOW_TMP);
	emit32(jit, 0x7100001Fu | ((NS_EDP_REDIRECT_PAGE - width) << 10) | (RSHADOW_TMP << 5));
	uint32_t *inside = jit.emit.code_ptr; emit32(jit, 0);
	emit_stage6_edp_edge_tail(jit, ea_reg, width);
	*inside = 0x54000000u | ((static_cast<uint32_t>(jit.emit.code_ptr - inside) & 0x7ffffu) << 5) | A64_CC_LS;
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);
#else
	(void)ea_reg;
	(void)width;
#endif
}

#if !defined(PPC_JIT_STANDALONE_HARNESS)
#endif

void emit_shadow_base(JitCompilerState &jit, int ea_reg, uint32_t width, bool store
#if !defined(PPC_JIT_STANDALONE_HARNESS)
                             , XlEaWrapInfo *wrap_io
#endif
)
{
	emit_wp3_arena_attempt(jit, ea_reg, width, store, s_arena_compile_pc);
	/* The compile-byte limit latches this flag at admission boundaries after
	 * the first word; use the same accessor for that first word and standalone
	 * translation paths. */
	const bool shadow_census = ns_shadow_access_census_enabled();
	const bool shadow_jit_probe = ns_shadow_jit_probe_enabled();
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #3174 WP6: the shortened hit path (emit_xlate_fast_hit).  It emits the MRS itself, after
	 * the hit path, so a hit never saves or restores NZCV; the overlay below keeps the old
	 * shape (MRS first).  Decided per site from the same latch and refusal as the overlay. */
	XlFastHitSite fh = {};
	const bool fast_hit = s_xl_jit_emit && !ns_xl_overlay_forced_slow(ea_reg, width) &&
	                      ns_xl_fast_hit_enabled();
	uint32_t *fh_start = jit.emit.code_ptr;
	if (fast_hit) {
		const bool ool_eligible = ns_xl_ool_legacy_enabled() && s_xl_legacy_stub != NULL &&
		                          !shadow_census && !shadow_jit_probe &&
		                          ns_fl_jit_armed == 0;
		bool defer_cold = false;
		const uint32_t dirty_n = s_xl_cur_cold_flush ? xl_count_dirty_nonpinned_regs(s_arena_pin_active) : 0u;
		const size_t next_cold_est = xl_cold_entry_max_bytes(jit, 
			s_arena_pin_active, s_xl_cur_flushed, false, dirty_n, s_sl_cur_ctr_host >= 0,
			s_xl_cur_rev_gpr_plus1 > 0, s_sl_sink_cr.mem_in_body);
		if (ool_eligible && s_xl_cold_active && ns_xl_hot_cold_enabled()) {
			const size_t hot_span = (s_xl_cold_count > 0)
			    ? (size_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)s_xl_cold[0].hot_start)
			    : 0u;
			if (s_xl_cold_count < XL_COLD_MAX &&
			    hot_span + s_xl_cold_est_bytes + next_cold_est + 4096u < 28672u) {
				defer_cold = true;
			} else {
				++s_xl_hot_cold_refused;
			}
		}
		if (defer_cold) {
			XlColdEntry &ce = s_xl_cold[s_xl_cold_count++];
			s_xl_cold_est_bytes += next_cold_est;
			ce = {};
			ce.hot_start = fh_start;
			ce.ea_reg = ea_reg;
			ce.width = width;
			ce.store = store;
			ce.cur_op = s_xl_cur_op;
			ce.cur_pc = s_xl_cur_pc;
			ce.cur_flushed = s_xl_cur_flushed;
			ce.icount_pos = xl_get_icount_pos();
			ce.r24_state = gs_r24_save();
			ce.sl_ctr_reg_plus1 = (s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
			ce.rev_gpr_plus1 = s_xl_cur_rev_gpr_plus1;
			ce.rev_host_reg = s_xl_cur_rev_host;
			ce.arena_pin_active = s_arena_pin_active;
			ce.r1r2_pin_active = s_r1r2_pin_active;
			ce.in_self_loop_mem = s_sl_sink_cr.mem_in_body;
			if (s_xl_cur_cold_flush)
				ce.dirty_snap.capture(s_arena_pin_active);
			else
				ce.dirty_snap.clear();
			ce.vscr_sat_qc_armed = s_vscr_sat_qc_armed;
			if (wrap_io) {
				ce.wrap_active = true;
				ce.wrap_rt = wrap_io->rt;
				ce.wrap_bswap = wrap_io->bswap;
				wrap_io->cold_entry = &ce;
				++s_xl_fast_tight_wrap_absorbed;
			}
			const bool dr0c_lanes = ns_edp_redirect_armed != 0 || ns_fl_jit_armed != 0 ||
			                        shadow_census || shadow_jit_probe ||
			                        ns_m18_vm_shadow_active_flag != 0 || s_xlfh_test_drop >= 0 ||
			                        (s_jit_compile_policy && s_jit_compile_policy->canonical);
			emit_xlate_fast_hit(jit, ea_reg, width, store, fh, &ce);
			if ((ce.to_keep[0] || ce.dr_folded) && ns_dr0_keep_compact_enabled()) {
				if (!s_dr0c_block_base_is_jit_mem) {
					++s_dr0c_refused_arena;
				} else if (dr0c_lanes) {
					++s_dr0c_refused_lane;
				} else {
					ce.dr0_compact = true;
					++s_dr0c_sites;
				}
			}
			const uint32_t edp_on = (ns_edp_redirect_armed != 0) ? 1u : 0u;
			const uint32_t lane = s_edp_redirect_emit_lane & 3u;
			const uint32_t stage6 = (edp_on && ns_edp_stage6_armed && width > 1u) ? 1u : 0u;
			const uint32_t s1_on = (ns_s1_jit_mode != 0) ? 1u : 0u;
			ce.legacy_desc = (width & 0xffu) | (lane << 8) | (edp_on << 10) |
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
			return;
		}
		emit_xlate_fast_hit(jit, ea_reg, width, store, fh);
		/* #3174: compact DR=0 keep target (see ns_dr0_keep_compact_enabled).  Placed
		 * after the served path's unconditional B done, so nothing falls into it.  Every
		 * guard is decided at TRANSLATION time; the only runtime condition is TBZ DR. */
		if (fh.to_keep[0] && ns_dr0_keep_compact_enabled()) {
			const bool lanes = ns_edp_redirect_armed != 0 || ns_fl_jit_armed != 0 ||
			                   shadow_census || shadow_jit_probe ||
			                   ns_m18_vm_shadow_active_flag != 0 || s_xlfh_test_drop >= 0 ||
			                   (s_jit_compile_policy && s_jit_compile_policy->canonical);
			if (!s_dr0c_block_base_is_jit_mem) {
				++s_dr0c_refused_arena;
			} else if (lanes) {
				++s_dr0c_refused_lane;
			} else {
				uint32_t *dr0c = jit.emit.code_ptr;
				emit32(jit, 0xAA0003E0u | (RMEMBASE << 16) | RSHADOW_BASE);              /* MOV X10,X19 */
				fh.to_done[2] = jit.emit.code_ptr; emit32(jit, 0x14000000u);                  /* B done */
				*fh.to_keep[0] |= (((uint32_t)(dr0c - fh.to_keep[0])) & 0x3fffu) << 5;  /* TBZ imm14 */
				fh.to_keep[0] = NULL;
				++s_dr0c_sites;
			}
		}
		uint32_t *keep = jit.emit.code_ptr;
		emit32(jit, 0xD53B4200u | RSHADOW_NZCV);                                /* keep: MRS X9,NZCV */
		uint32_t *legacy_body = jit.emit.code_ptr;
		if (fh.to_keep[0])
			*fh.to_keep[0] |= (((uint32_t)(keep - fh.to_keep[0])) & 0x3fffu) << 5;    /* TBZ imm14 */
		if (fh.to_keep[1])
			*fh.to_keep[1] |= (((uint32_t)(keep - fh.to_keep[1])) & 0x7ffffu) << 5;   /* CBZ imm19 */
		for (int k = 0; k < 2; ++k)
			if (fh.keep_beq[k])
				*fh.keep_beq[k] |= (((uint32_t)(legacy_body - fh.keep_beq[k])) & 0x7ffffu) << 5; /* B.EQ */
		++s_xl_b_sites;                                       /* E1d emitted-bytes census */
		s_xl_b_overlay += (uint64_t)(legacy_body - fh_start) * 4u;
	} else
#endif
	/* MRS x9,NZCV.  Generated address routing is architecturally invisible. */
	emit32(jit, 0xD53B4200u | RSHADOW_NZCV);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* B-prime: the XLATE overlay (above).  Its legacy branches land on the code below. */
	uint32_t *xl_done = NULL, *xl_dr0 = NULL, *xl_keep = NULL, *xl_legacy = NULL;
	bool ool_legacy = false;
	if (fast_hit) {
		xl_legacy = jit.emit.code_ptr;
		if (ns_xl_ool_legacy_enabled()) {
			if (s_xl_legacy_stub != NULL && !shadow_census && !shadow_jit_probe &&
			    ns_fl_jit_armed == 0) {
				ool_legacy = true;
			} else {
				++s_xl_ool_legacy_refused;
			}
		}
	} else if (__builtin_expect(s_xl_jit_emit, false)) {
		++s_xlfh_overlay_sites;
		uint32_t *xl_start = jit.emit.code_ptr;
		xl_done = emit_xlate_overlay(jit, ea_reg, width, store, &xl_dr0);
		xl_legacy = jit.emit.code_ptr;
		++s_xl_b_sites;                                       /* E1d emitted-bytes census */
		s_xl_b_overlay += (uint64_t)(xl_legacy - xl_start) * 4u;
		xl_keep = s_xl_keep_branch;
		uint32_t *legacy = jit.emit.code_ptr;
		*xl_dr0 = 0x36000000u | (4u << 19) |
		          ((((uint32_t)((uint8_t *)legacy - (uint8_t *)xl_dr0) >> 2) & 0x3fffu) << 5) | RSHADOW_TMP;
		if (xl_keep)
			*xl_keep = 0x54000000u |
			           ((((uint32_t)((uint8_t *)legacy - (uint8_t *)xl_keep) >> 2) & 0x7ffffu) << 5);
		if (s_xl_aperture_branch)
			*s_xl_aperture_branch = 0xB4000000u | RSHADOW_BASE |
			    ((((uint32_t)((uint8_t *)legacy - (uint8_t *)s_xl_aperture_branch) >> 2) & 0x7ffffu) << 5);
	}
	if (ool_legacy) {
		const uint32_t edp_on = (ns_edp_redirect_armed != 0) ? 1u : 0u;
		const uint32_t lane = s_edp_redirect_emit_lane & 3u;
		const uint32_t stage6 = (edp_on && ns_edp_stage6_armed && width > 1u) ? 1u : 0u;
		const uint32_t s1_on = (ns_s1_jit_mode != 0) ? 1u : 0u;
		const uint32_t desc = (width & 0xffu) | (lane << 8) | (edp_on << 10) |
		                      (stage6 << 11) | (s1_on << 12);
		if (s1_on)
			ns_s1_jit_sites++;
		if (edp_on)
			ns_edp_redirect_jit_emitted++;
		emit32(jit, 0xF81F0FFEu);                                       /* STR X30,[SP,#-16]! */
		emit32(jit, 0x2A0003E0u | ((uint32_t)ea_reg << 16) | 16u);      /* MOV W16,Wea */
		emit32(jit, 0x52800000u | (desc << 5) | 17u);                   /* MOVZ W17,#desc */
		emit_xl_legacy_stub_call(jit);
		emit32(jit, 0xF84107FEu);                                       /* LDR X30,[SP],#16 */
		++s_xl_ool_legacy_sites;
	} else {
#endif
	emit_load_imm64(jit, RSHADOW_TMP,
	        (uint64_t)(uintptr_t)&ns_m18_vm_shadow_active_flag);
	emit32(jit, 0xB9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* LDR W11,[X11] */
	uint32_t *inactive = jit.emit.code_ptr; emit32(jit, 0); /* CBZ W11,fallback */
	if (__builtin_expect(shadow_census, false))
		emit_shadow_access_bump(jit, &s_shadow_jit_attempts[1][store ? 1 : 0]);
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) |
	        (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#PPCR_MSR] */
	uint32_t *dr0 = jit.emit.code_ptr; emit32(jit, 0); /* TBZ W11,#4,fallback */

	/* Intersection test: [EA,EA+width) overlaps [geometry.ea,union_end). */
	emit32(jit, 0x91000000u | (width << 10) | (ea_reg << 5) | RSHADOW_BASE); /* ADD X10,Xea,#width */
	emit_load_imm64(jit, RSHADOW_TMP,
	        (uint64_t)(uintptr_t)&ns_m18_vm_shadow_geometry);
	emit32(jit, 0xB9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* LDR W11,[geom+0] */
	emit32(jit, 0xEB00001Fu | (RSHADOW_TMP << 16) | (RSHADOW_BASE << 5)); /* CMP X10,X11 */
	uint32_t *below = jit.emit.code_ptr; emit32(jit, 0); /* B.LS fallback */
	emit_load_imm64(jit, RSHADOW_TMP,
	        (uint64_t)(uintptr_t)&ns_m18_vm_shadow_geometry);
	emit32(jit, 0xB9400000u | (3u << 10) | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* union_end @+12 */
	emit32(jit, 0x6B00001Fu | (RSHADOW_TMP << 16) | (ea_reg << 5)); /* CMP Wea,W11 */
	uint32_t *above = jit.emit.code_ptr; emit32(jit, 0); /* B.HS fallback */
	emit_load_imm64(jit, RSHADOW_TMP, (uint64_t)(uintptr_t)&ns_m18_natmem_emu_base);
	emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_BASE); /* LDR X10,[X11] */
	if (__builtin_expect(shadow_census, false))
		emit_shadow_access_bump(jit, &s_shadow_jit_selected[store ? 1 : 0]);
	if (__builtin_expect(s_shadow_jit_probe == 1, false)) {
		/* Probe: record the live EA that took the selected path. x11 is dead here
		 * (held &natmem_emu_base, already consumed); x10 (base result) and x9
		 * (saved NZCV) are untouched, so this cannot change routing. */
		emit_load_imm64(jit, RSHADOW_TMP,
		        (uint64_t)(uintptr_t)&ns_m18_shadow_jit_probe_ea);
		emit32(jit, 0xB9000000u | (RSHADOW_TMP << 5) | ea_reg); /* STR Wea,[X11] */
	}
	uint32_t *selected = jit.emit.code_ptr; emit32(jit, 0); /* B restore */

	uint32_t *inactive_count = jit.emit.code_ptr;
	if (__builtin_expect(shadow_census, false)) {
		emit_shadow_access_bump(jit, &s_shadow_jit_attempts[0][store ? 1 : 0]);
	}
	uint32_t *fallback = jit.emit.code_ptr;
	emit32(jit, 0xAA0003E0u | (RMEMBASE << 16) | RSHADOW_BASE); /* MOV X10,X19 */
	uint32_t *restore = jit.emit.code_ptr;
	auto off = [](uint32_t *from, uint32_t *to) -> int32_t {
		return (int32_t)((uint8_t *)to - (uint8_t *)from);
	};
	/* #1621 S1a (NS_M18_BLUE_VIEW=low; emitted only when armed at TRANSLATION time,
	 * so gate-off code is byte-identical -- NS_JIT_EMIT_DIGEST).  Both base paths
	 * join here with NZCV saved in x9, so the flags are free.  For an EA below
	 * 0x00c00000 the base becomes the S1 alias (NATMEM_EMU, whose low range the
	 * arm remapped onto physical +0x4000) when MSR[DR]=1, and physical NATMEM when
	 * DR=0, for EVERY block class: arena blocks' own base is NATMEM_EMU, so without
	 * the DR=0 arm a real-mode arena access would land 16 KiB off.  Placed before
	 * the #1882 split and the EDP redirect, whose ranges ([0x00eff000,..) and the
	 * forge page) are disjoint from this one.
	 *
	 *   MOV  W11,#0x00c00000 ; CMP Wea,W11 ; B.HS done
	 *   LDR  W11,[RSTATE,#PPCR_MSR] ; TBZ W11,#4,dr0
	 *   LDR  X11,=&ns_m18_natmem_emu_base ; LDR X10,[X11] ; B done
	 * dr0: MOV X10,#JIT_MEM_BASE
	 * done:
	 *
	 * An access that starts below 0x00c00000 and runs past it continues into the
	 * alias view's flat mirror, as every other lane does.  CONTRACT: scratch x10/x11
	 * only; x9 (saved NZCV) untouched.  Refused (counted, nothing emitted) for an ea
	 * register that is one of the scratch registers. */
	if (__builtin_expect(ns_s1_jit_mode != 0, false)) {
		if (ea_reg == RSHADOW_NZCV || ea_reg == RSHADOW_BASE || ea_reg == RSHADOW_TMP) {
			ns_s1_jit_sites_refused++;
		} else {
			ns_s1_jit_sites++;
			emit_load_imm32(jit, RSHADOW_TMP, (int32_t)s1::LOW_END);
			emit32(jit, 0x6B00001Fu | (RSHADOW_TMP << 16) | (ea_reg << 5)); /* CMP Wea,W11 */
			uint32_t *s1_high = jit.emit.code_ptr; emit32(jit, 0); /* B.HS done */
			emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) |
			        (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#PPCR_MSR] */
			uint32_t *s1_dr0 = jit.emit.code_ptr; emit32(jit, 0); /* TBZ W11,#4,dr0 */
			emit_load_imm64(jit, RSHADOW_TMP, (uint64_t)(uintptr_t)&ns_m18_natmem_emu_base);
			emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_BASE); /* LDR X10,[X11] */
			uint32_t *s1_alias_done = jit.emit.code_ptr; emit32(jit, 0); /* B done */
			uint32_t *s1_phys = jit.emit.code_ptr;
			emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)JIT_MEM_BASE);
			uint32_t *s1_done = jit.emit.code_ptr;
			*s1_high = 0x54000000u | (((off(s1_high, s1_done) >> 2) & 0x7ffff) << 5) | A64_CC_CS;
			*s1_dr0 = 0x36000000u | (4u << 19) | (((off(s1_dr0, s1_phys) >> 2) & 0x3fff) << 5) | RSHADOW_TMP;
			*s1_alias_done = 0x14000000u | ((off(s1_alias_done, s1_done) >> 2) & 0x03ffffff);
		}
	}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (__builtin_expect(ns_edp_redirect_armed != 0, false) &&
	    width >= 1 && width <= 0x80 && ea_reg != RSHADOW_NZCV &&
	    ea_reg != RSHADOW_BASE && ea_reg != RSHADOW_TMP) {
		/* #1620 T1a W-J (NS_M18_EDP_REDIRECT, default off; emitted only when armed at
		 * TRANSLATION time, so gate-off code is byte-identical). Every legacy and canonical
		 * JIT data access forms its host address as [x10,ea] here; #1620 T0.1 counted ~47M
		 * such forge-EDP accesses between relocation and publish (legacy arena + natmem).
		 * After the base has been selected (either path joins at `restore`), override it
		 * for an operand wholly inside the forge EDP page with the published redirect base,
		 * so x10 + ea is the live EDP page. Before activation the base cell is 0 and the
		 * CBZ keeps the selected base.
		 *
		 *   MOV  W11,#0x68fff000 ; SUB W11,Wea,W11 ; CMP W11,#(0x1000-width) ; B.HI keep
		 *   LDR  X11,=&ns_edp_redirect_jit_base ; LDR X11,[X11] ; CBZ X11,keep
		 *   MOV  X10,X11 ; MSR NZCV,X9                 flags restored before X9 is reused
		 *   LDR  X11,=&count[lane] ; LDR X9,[X11] ; ADD X9,X9,#1 ; STR X9,[X11] ; B done
		 * keep: MSR NZCV,X9
		 * done:
		 *
		 * CONTRACT: scratch is x9/x10/x11 only, as in the rest of this function; X9 (the saved
		 * NZCV) is consumed by MSR before it is reused as a counter scratch, and nothing reads
		 * x9 after emit_shadow_base. ADD/LDR/STR do not touch NZCV. NOT redirected: operands
		 * that straddle a page edge (the Stage 6 tail stops before access), and an EA register
		 * that is one of the scratch registers (never produced by the callers; refused).
		 * COST WHEN ARMED: ~9 instructions on every JIT data access (taken or not), plus a
		 * non-atomic counter bump on a redirected one. The counter is a total, not exact
		 * under host threads. */
		const unsigned path = NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + (s_edp_redirect_emit_lane & 3u);
		emit_load_imm32(jit, RSHADOW_TMP, (int32_t)NS_EDP_REDIRECT_FORGE_EDP);
		emit32(jit, 0x4B000000u | (RSHADOW_TMP << 16) | (ea_reg << 5) | RSHADOW_TMP); /* SUB W11,Wea,W11 */
		emit32(jit, 0x7100001Fu | ((NS_EDP_REDIRECT_PAGE - width) << 10) | (RSHADOW_TMP << 5)); /* CMP W11,#imm */
		uint32_t *outside = jit.emit.code_ptr; emit32(jit, 0); /* B.HI keep */
		emit_load_imm64(jit, RSHADOW_TMP, (uint64_t)(uintptr_t)&ns_edp_redirect_jit_base);
		emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* LDR X11,[X11] */
		uint32_t *inactive_redirect = jit.emit.code_ptr; emit32(jit, 0); /* CBZ X11,keep */
		emit32(jit, 0xAA0003E0u | (RSHADOW_TMP << 16) | RSHADOW_BASE); /* MOV X10,X11 */
		emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV,x9 */
		emit_load_imm64(jit, RSHADOW_TMP,
		        (uint64_t)(uintptr_t)&ns_edp_redirect_count[path][0]);
		emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_NZCV); /* LDR X9,[X11] */
		emit32(jit, 0x91000400u | (RSHADOW_NZCV << 5) | RSHADOW_NZCV); /* ADD X9,X9,#1 */
		emit32(jit, 0xF9000000u | (RSHADOW_TMP << 5) | RSHADOW_NZCV); /* STR X9,[X11] */
		uint32_t *redirected_done = jit.emit.code_ptr; emit32(jit, 0); /* B done */
		uint32_t *outside_target = jit.emit.code_ptr;
		if (ns_edp_stage6_armed && width > 1)
			emit_stage6_edp_edge_tail(jit, ea_reg, width);
		uint32_t *keep = jit.emit.code_ptr;
		emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV,x9 */
		uint32_t *done = jit.emit.code_ptr;
		*outside = 0x54000000u | (((off(outside, outside_target) >> 2) & 0x7ffff) << 5) | A64_CC_HI;
		*inactive_redirect = 0xB4000000u | (((off(inactive_redirect, keep) >> 2) & 0x7ffff) << 5) |
		                     RSHADOW_TMP;
		*redirected_done = 0x14000000u | ((off(redirected_done, done) >> 2) & 0x03ffffff);
		ns_edp_redirect_jit_emitted++;
	} else
#endif
	{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		/* Armed but not instrumentable (width/ea register): count the site so a JIT access
		 * that stays on the forge page is visible in the exit report, never silent. */
		if (__builtin_expect(ns_edp_redirect_armed != 0, false))
			ns_edp_redirect_jit_refused_sites++;
#endif
		emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV,x9 */
	}
	*inactive = 0x34000000u | (((off(inactive, inactive_count) >> 2) & 0x7ffff) << 5) | RSHADOW_TMP;
	*dr0 = 0x36000000u | (4u << 19) | (((off(dr0, fallback) >> 2) & 0x3fff) << 5) | RSHADOW_TMP;
	*below = 0x54000000u | (((off(below, fallback) >> 2) & 0x7ffff) << 5) | A64_CC_LS;
	*above = 0x54000000u | (((off(above, fallback) >> 2) & 0x7ffff) << 5) | A64_CC_CS;
	*selected = 0x14000000u | ((off(selected, restore) >> 2) & 0x03ffffff);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1621 S0 (NS_M18_FLATMAP_CENSUS_LANES=jit): read at TRANSLATION time, so an
	 * unarmed translation emits nothing here (byte-identical; NS_JIT_EMIT_DIGEST). */
	if (__builtin_expect(ns_fl_jit_armed != 0, false))
		emit_fmc_jit_lane(jit, ea_reg, width, store);
	} /* end !ool_legacy */
	if (xl_done)
		*xl_done = 0x14000000u | ((uint32_t)(jit.emit.code_ptr - xl_done) & 0x03ffffffu);
	for (int i = 0; i < 3; ++i)   /* #3174 WP6: hit + served B done (+[2] DR=0 compact) */
		if (fh.to_done[i])
			*fh.to_done[i] = 0x14000000u | ((uint32_t)(jit.emit.code_ptr - fh.to_done[i]) & 0x03ffffffu);
	if (xl_legacy)
		s_xl_b_legacy += (uint64_t)(jit.emit.code_ptr - xl_legacy) * 4u;   /* E1d */
	if (fast_hit)
		s_xlfh_bytes += (uint64_t)(jit.emit.code_ptr - fh_start) * 4u;
	else if (s_xl_jit_emit)
		s_xlfh_overlay_bytes += (uint64_t)(jit.emit.code_ptr - fh_start) * 4u;
#endif
}

static bool jit_fatal_load_form_for(uint32_t op, uint8_t width,
	jit_fatal_load_form *form)
{
	const uint32_t primary = op >> 26;
	switch (primary) {
	case 32: if (width == 4) { *form = JIT_FATAL_LOAD_D; return true; } break; /* lwz */
	case 34: if (width == 1) { *form = JIT_FATAL_LOAD_D; return true; } break; /* lbz */
	case 40: case 42:
		if (width == 2) { *form = JIT_FATAL_LOAD_D; return true; } break; /* lhz/lha */
	case 33: if (width == 4) { *form = JIT_FATAL_LOAD_UPDATE; return true; } break;
	case 35: if (width == 1) { *form = JIT_FATAL_LOAD_UPDATE; return true; } break;
	case 41: case 43:
		if (width == 2) { *form = JIT_FATAL_LOAD_UPDATE; return true; } break;
	case 46: if (width == 4) { *form = JIT_FATAL_LOAD_MULTI; return true; } break; /* lmw */
	case 31:
		switch (PPC_XO(op)) {
		case 20: case 23: case 534:
			if (width == 4) { *form = JIT_FATAL_LOAD_X; return true; } break;
		case 87:
			if (width == 1) { *form = JIT_FATAL_LOAD_X; return true; } break;
		case 279: case 343: case 790:
			if (width == 2) { *form = JIT_FATAL_LOAD_X; return true; } break;
		case 55: if (width == 4) { *form = JIT_FATAL_LOAD_UPDATE; return true; } break;
		case 119: if (width == 1) { *form = JIT_FATAL_LOAD_UPDATE; return true; } break;
		case 311: case 375:
			if (width == 2) { *form = JIT_FATAL_LOAD_UPDATE; return true; } break;
		}
		break;
	}
	return false;
}

void jit_fatal_record_native_load(JitCompilerState &jit, uint8_t width, int ea_host)
{
	if (!jit_fatal_source_active) return;
	jit_fatal_load_form form;
	if (!jit_fatal_load_form_for(jit_fatal_source_op, width, &form)) return;
	if (jit_fatal_pending_count >= JIT_FATAL_LOAD_MAX) {
		jit_fatal_pending_overflow = true;
		return;
	}
	const uint8_t base_ppc = (uint8_t)((jit_fatal_source_op >> 16) & 31u);
	const uint8_t index_ppc = form == JIT_FATAL_LOAD_X
		? (uint8_t)((jit_fatal_source_op >> 11) & 31u) : 0xff;
	auto host_for = [](uint8_t ppc) -> uint8_t {
		const int host = ra_ppc_to_host[ppc];
		return ((host >= RA_FIRST_REG && host < RA_FIRST_REG + RA_NUM_REGS) ||
		        host == RA_R1_HOST || host == RA_R2_HOST)
			? (uint8_t)host : 0xff;
	};
	jit_fatal_load_site site = {};
	site.guest_pc = jit_fatal_source_pc;
	site.source_op = jit_fatal_source_op;
	site.width = width;
	site.ea_host = ea_host >= 0 && ea_host < 29 ? (uint8_t)ea_host : 0xff;
	site.form = (uint8_t)form;
	site.base_ppc = base_ppc;
	site.index_ppc = index_ppc;
	site.base_host = form == JIT_FATAL_LOAD_D || form == JIT_FATAL_LOAD_X
		? (base_ppc ? host_for(base_ppc) : 0xfe) : 0xff;
	site.index_host = form == JIT_FATAL_LOAD_X ? host_for(index_ppc) : 0xff;
	jit_fatal_pending[jit_fatal_pending_count++] = {jit.emit.code_ptr, site};
}

#if defined(NS_MMIO_BACKPATCH) && !defined(PPC_JIT_STANDALONE_HARNESS)
#endif
#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" guest_xlate_status_t ns_xlate_jit_resolve_byte(
	uint32_t byte_ea, bool store, uint32_t msr, uint8_t **out_host, uint32_t *out_fault_bits);
#endif


#if defined(__APPLE__)
#define NS_EA_SYM(x) "_" #x
#else
#define NS_EA_SYM(x) #x
#endif

/* Fallback handler for 32-bit guest EA wraps past 2^32 (Issue #3730).
 * Executes width in {2,4,8} byte-by-byte at (uint32_t)(ea + i) using host-LE
 * byte packing (matching raw LDR/STR before/after PowerPC REV), preserving all
 * non-target GPRs, FPRs/VRs (q0-q31), NZCV, and FPSR/FPCR.
 * Under active XLATE (ns_xlate_armed != 0 && MSR[DR] != 0), pre-resolves all
 * width bytes BEFORE any memory or register write; returns 1 (without aborting
 * or mutating state) if any byte faults/unresolves so the caller can slow-exit
 * cleanly to the interpreter. Returns 0 on completion. */
extern "C" uint64_t ns_ea_wrap_c(uint64_t *regs_frame, uint32_t desc)
{
	const uint32_t rt = desc & 0x1fu;
	const uint32_t ea_reg = (desc >> 5) & 0x1fu;
	const uint32_t wcode = (desc >> 10) & 0x3u;
	const uint32_t width = 2u << wcode;
	const bool is_store = ((desc >> 12) & 1u) != 0;
	const bool bswap = ((desc >> 13) & 1u) != 0;
	if (width > 8u)
		return 1u;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	ns_jit_exit_census_note_ea_wrap();
#endif
	const uint32_t ea32 = (uint32_t)regs_frame[ea_reg];
	uint8_t *const membase = (uint8_t *)(uintptr_t)regs_frame[RMEMBASE];
	uint8_t *const rstate = (uint8_t *)(uintptr_t)regs_frame[RSTATE];
	const uint32_t msr = *(const uint32_t *)(rstate + PPCR_MSR);

#if !defined(PPC_JIT_STANDALONE_HARNESS)
	uint8_t *xlate_hosts[8] = {};
	bool xlate_aperture[8] = {};
	const bool xlate_dr = (ns_xlate_armed != 0 && (msr & 0x10u) != 0);
	if (xlate_dr) {
		for (uint32_t i = 0; i < width; ++i) {
			const uint32_t byte_ea = (uint32_t)(ea32 + i);
			uint8_t *host = nullptr;
			uint32_t fault_bits = 0;
			const guest_xlate_status_t xs =
				ns_xlate_jit_resolve_byte(byte_ea, is_store, msr, &host, &fault_bits);
			if (xs == GUEST_XLATE_OK && host != nullptr) {
				xlate_hosts[i] = host;
			} else if (xs == GUEST_XLATE_APERTURE) {
				xlate_aperture[i] = true;
			} else {
				return 1u;
			}
		}
	}
#endif

	auto access_byte = [&](uint32_t idx, uint32_t byte_ea, uint8_t *val_io) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		if (xlate_dr && !xlate_aperture[idx]) {
			uint8_t *const host = xlate_hosts[idx];
			if (is_store)
				*const_cast<volatile uint8_t *>(host) = *val_io;
			else
				*val_io = *const_cast<const volatile uint8_t *>(host);
			return;
		}
#else
		(void)idx;
#endif
#if defined(NS_MMIO_BACKPATCH) && !defined(PPC_JIT_STANDALONE_HARNESS)
		if (__builtin_expect(mmio_bus_active != 0, 0) && MMIOBusSpanIntersects(byte_ea, 1u)) {
			if (is_store)
				MMIOBusWrite(byte_ea, 1u, *val_io);
			else
				*val_io = (uint8_t)MMIOBusRead(byte_ea, 1u);
			return;
		}
#endif
		uint8_t *base = membase;
		if (__builtin_expect(ns_m18_vm_shadow_active_flag != 0, 0) && (msr & 0x10u) != 0) {
			const auto &g = ns_m18_vm_shadow_geometry;
			if ((uint64_t)byte_ea + 1u > (uint64_t)g.ea && byte_ea < g.union_end &&
			    ns_m18_natmem_emu_base != 0) {
				base = (uint8_t *)(uintptr_t)ns_m18_natmem_emu_base;
			}
		}
		if (__builtin_expect(ns_s1_jit_mode != 0, 0) && byte_ea < s1::LOW_END) {
			base = ((msr & 0x10u) != 0 && ns_m18_natmem_emu_base != 0)
				? (uint8_t *)(uintptr_t)ns_m18_natmem_emu_base
				: (uint8_t *)(uintptr_t)JIT_MEM_BASE;
		}
		volatile uint8_t *p = (volatile uint8_t *)(base + byte_ea);
		if (is_store)
			*p = *val_io;
		else
			*val_io = *p;
	};

	if (is_store) {
		const uint64_t val = regs_frame[rt];
		for (uint32_t i = 0; i < width; ++i) {
			uint8_t b = (uint8_t)((val >> (i * 8u)) & 0xffu);
			access_byte(i, (uint32_t)(ea32 + i), &b);
		}
	} else {
		uint64_t val = 0;
		for (uint32_t i = 0; i < width; ++i) {
			uint8_t b = 0;
			access_byte(i, (uint32_t)(ea32 + i), &b);
			val |= ((uint64_t)b << (i * 8u));
		}
		if (width == 2u) {
			uint16_t v = (uint16_t)val;
			val = bswap ? (uint32_t)__builtin_bswap16(v) : (uint32_t)v;
		} else if (width == 4u) {
			uint32_t v = (uint32_t)val;
			val = bswap ? (uint32_t)__builtin_bswap32(v) : v;
		} else if (bswap) {
			val = __builtin_bswap64(val);
		}
		regs_frame[rt] = val;
	}
	return 0u;
}

/* Saves x0-x29, x30, NZCV, FPSR/FPCR and q0-q31 (allowing C to update regs_frame[rt]
 * on wrapped loads without disturbing live guest GPR/FPR/VR or NZCV state). */
__asm__(
	".text\n.p2align 2\n.globl " NS_EA_SYM(ns_ea_wrap_stub) "\n"
	NS_EA_SYM(ns_ea_wrap_stub) ":\n"
	"	sub sp, sp, #784\n"
	"	stp x0, x1, [sp, #0]\n"
	"	stp x2, x3, [sp, #16]\n"
	"	stp x4, x5, [sp, #32]\n"
	"	stp x6, x7, [sp, #48]\n"
	"	stp x8, x9, [sp, #64]\n"
	"	stp x10, x11, [sp, #80]\n"
	"	stp x12, x13, [sp, #96]\n"
	"	stp x14, x15, [sp, #112]\n"
	"	stp x16, x17, [sp, #128]\n"
	"	stp x18, x19, [sp, #144]\n"
	"	stp x20, x21, [sp, #160]\n"
	"	stp x22, x23, [sp, #176]\n"
	"	stp x24, x25, [sp, #192]\n"
	"	stp x26, x27, [sp, #208]\n"
	"	stp x28, x29, [sp, #224]\n"
	"	str x30, [sp, #240]\n"
	"	mrs x0, nzcv\n"
	"	str x0, [sp, #248]\n"
	"	mrs x0, fpsr\n"
	"	str x0, [sp, #256]\n"
	"	mrs x0, fpcr\n"
	"	str x0, [sp, #264]\n"
	"	stp q0, q1, [sp, #272]\n"
	"	stp q2, q3, [sp, #304]\n"
	"	stp q4, q5, [sp, #336]\n"
	"	stp q6, q7, [sp, #368]\n"
	"	stp q8, q9, [sp, #400]\n"
	"	stp q10, q11, [sp, #432]\n"
	"	stp q12, q13, [sp, #464]\n"
	"	stp q14, q15, [sp, #496]\n"
	"	stp q16, q17, [sp, #528]\n"
	"	stp q18, q19, [sp, #560]\n"
	"	stp q20, q21, [sp, #592]\n"
	"	stp q22, q23, [sp, #624]\n"
	"	stp q24, q25, [sp, #656]\n"
	"	stp q26, q27, [sp, #688]\n"
	"	stp q28, q29, [sp, #720]\n"
	"	stp q30, q31, [sp, #752]\n"
	"	mov x0, sp\n"
	"	ldr w1, [sp, #88]\n"
	"	bl " NS_EA_SYM(ns_ea_wrap_c) "\n"
	"	str x0, [sp, #88]\n"
	"	ldp q0, q1, [sp, #272]\n"
	"	ldp q2, q3, [sp, #304]\n"
	"	ldp q4, q5, [sp, #336]\n"
	"	ldp q6, q7, [sp, #368]\n"
	"	ldp q8, q9, [sp, #400]\n"
	"	ldp q10, q11, [sp, #432]\n"
	"	ldp q12, q13, [sp, #464]\n"
	"	ldp q14, q15, [sp, #496]\n"
	"	ldp q16, q17, [sp, #528]\n"
	"	ldp q18, q19, [sp, #560]\n"
	"	ldp q20, q21, [sp, #592]\n"
	"	ldp q22, q23, [sp, #624]\n"
	"	ldp q24, q25, [sp, #656]\n"
	"	ldp q26, q27, [sp, #688]\n"
	"	ldp q28, q29, [sp, #720]\n"
	"	ldp q30, q31, [sp, #752]\n"
	"	ldr x0, [sp, #264]\n"
	"	msr fpcr, x0\n"
	"	ldr x0, [sp, #256]\n"
	"	msr fpsr, x0\n"
	"	ldr x0, [sp, #248]\n"
	"	msr nzcv, x0\n"
	"	ldr x30, [sp, #240]\n"
	"	ldp x0, x1, [sp, #0]\n"
	"	ldp x2, x3, [sp, #16]\n"
	"	ldp x4, x5, [sp, #32]\n"
	"	ldp x6, x7, [sp, #48]\n"
	"	ldp x8, x9, [sp, #64]\n"
	"	ldp x10, x11, [sp, #80]\n"
	"	ldp x12, x13, [sp, #96]\n"
	"	ldp x14, x15, [sp, #112]\n"
	"	ldp x16, x17, [sp, #128]\n"
	"	ldp x18, x19, [sp, #144]\n"
	"	ldp x20, x21, [sp, #160]\n"
	"	ldp x22, x23, [sp, #176]\n"
	"	ldp x24, x25, [sp, #192]\n"
	"	ldp x26, x27, [sp, #208]\n"
	"	ldp x28, x29, [sp, #224]\n"
	"	add sp, sp, #784\n"
	"	ret\n");

void emit_ea_wrap_cold_call(JitCompilerState &jit, int rt, int ea, uint32_t width, bool is_store, bool bswap)
{
	const uint32_t wcode = (width == 2u) ? 0u : ((width == 4u) ? 1u : 2u);
	const uint32_t desc = ((uint32_t)(rt & 31)) |
	                      ((uint32_t)(ea & 31) << 5) |
	                      (wcode << 10) |
	                      ((is_store ? 1u : 0u) << 12) |
	                      ((!is_store && bswap ? 1u : 0u) << 13);
	a64_movz(jit.emit, RSHADOW_TMP, (uint16_t)desc, 0);
	emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)&ns_ea_wrap_stub);
	a64_blr(jit.emit, RSHADOW_BASE);
}

/* Emit flag-preserving check for 32-bit guest EA wrap past 2^32 (width in {2,4,8}).
 * Defensively zero-extends Wea into W11 so bit 32 carry in X11 depends only on the
 * architectural 32-bit guest EA, never dirty upper bits. */


/* Byte-swapped load helpers keep REV{16,,64} directly at site[1] so MMIO
 * backpatching classifies them as NOP_SWAP rather than B-separated RAW_LOAD. */
static inline void emit_guest_ldr_x(JitCompilerState &jit, int rt, int ea) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (xl_can_absorb_ea_wrap(jit, ea, 8)) {
		XlEaWrapInfo wi = { rt, false, NULL };
		emit_shadow_base(jit, ea, 8, false, &wi);
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_ldr_x_reg(jit.emit, rt, RSHADOW_BASE, ea);
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, 8);
	emit_shadow_base(jit, ea, 8);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_ldr_x_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, 8, false);
}

uint32_t *emit_wp4_native_begin(JitCompilerState &jit, bool path)
{
    // Keep a 32-byte host-only bracket across the ORIGINAL access. Save the
    // scratch registers even on the skipped arm; CBZ and all loads preserve
    // lazy NZCV. No guest register or memory is written by this observation.
    a64_stp_pre(jit.emit, 16,17,A64_SP,-32);
    a64_str_imm(jit.emit, 31,A64_SP,24);
    uint32_t *skip[5]; unsigned skips=2;
    emit_load_imm64(jit, 16,(uint64_t)(uintptr_t)&wp4_ext_trial::active);
    emit32(jit, 0x39400000u | (16u<<5) | 17u);
    skip[0]=jit.emit.code_ptr; emit32(jit, 0);
    emit_load_imm64(jit, 16,(uint64_t)(uintptr_t)&wp4_ext_trial::context_open);
    emit32(jit, 0x39400000u | (16u<<5) | 17u);
    skip[1]=jit.emit.code_ptr; emit32(jit, 0);
    if (path) {
        // Reserve before the original access: faulted and refused attempts count
        // too. Plain SUB/CBZ/loads preserve lazy NZCV; only host quotas change.
        emit_load_imm64(jit, 16,(uint64_t)(uintptr_t)&wp4_ext_trial::path_open);
        emit32(jit, 0x39400000u | (16u<<5) | 17u);
        skip[skips++]=jit.emit.code_ptr;emit32(jit, 0);
        for (auto quota : {&wp4_ext_trial::path_attempts_left,&wp4_ext_trial::path_window_left}) {
            emit_load_imm64(jit, 16,(uint64_t)(uintptr_t)quota);
            a64_ldr_w_imm(jit.emit, 17,16,0);skip[skips++]=jit.emit.code_ptr;emit32(jit, 0);
        }
        // Both quotas were positive. Decrement only after both admission checks.
        for (auto quota : {&wp4_ext_trial::path_attempts_left,&wp4_ext_trial::path_window_left}) {
            emit_load_imm64(jit, 16,(uint64_t)(uintptr_t)quota);
            a64_ldr_w_imm(jit.emit, 17,16,0);emit32(jit, 0x51000400u | (17u<<5) | 17u);
            a64_str_w_imm(jit.emit, 17,16,0);
        }
    }
    emit_load_imm64(jit, 16,(uint64_t)(uintptr_t)&ns_wp4_native_fault_ordinal);
    a64_ldr_imm(jit.emit, 17,16,0); a64_str_imm(jit.emit, 17,A64_SP,16);
    a64_movz(jit.emit, 17,1,0); a64_str_imm(jit.emit, 17,A64_SP,24);
    for (unsigned i=0;i<skips;++i) { auto branch=skip[i];
        *branch=0x34000000u | (((jit.emit.code_ptr-branch)&0x7ffffu)<<5) | 17u; }
    emit32(jit, 0xA9400000u | (17u<<10) | (31u<<5) | 16u);
    return jit.emit.code_ptr;
}
void emit_wp4_native_bank_save(JitCompilerState &jit)
{
    emit32(jit, 0xD10003FFu | (784u<<10));
    for (unsigned reg=0;reg<31;++reg) emit32(jit, 0xF90003E0u | (reg<<10) | reg);
    emit32(jit, 0xD53B4210u); emit32(jit, 0xF90003F0u | (31u<<10));
    emit32(jit, 0xD53B4410u); emit32(jit, 0xF90003F0u | (32u<<10));
    emit32(jit, 0xD53B4430u); emit32(jit, 0xF90003F0u | (33u<<10));
    for (unsigned q=0;q<32;++q) emit32(jit, 0x3D8003E0u | ((17u+q)<<10) | q);
}
void emit_wp4_native_bank_restore(JitCompilerState &jit)
{
    for (unsigned q=0;q<32;++q) emit32(jit, 0x3DC003E0u | ((17u+q)<<10) | q);
    emit32(jit, 0xF94003F0u | (31u<<10)); emit32(jit, 0xD51B4210u);
    emit32(jit, 0xF94003F0u | (32u<<10)); emit32(jit, 0xD51B4410u);
    emit32(jit, 0xF94003F0u | (33u<<10)); emit32(jit, 0xD51B4430u);
    for (unsigned reg=0;reg<31;++reg) emit32(jit, 0xF94003E0u | (reg<<10) | reg);
    emit32(jit, 0x910003FFu | (784u<<10));
}
void emit_wp4_native_complete(JitCompilerState &jit, uint32_t pc,uint32_t opcode,uint32_t *site,
                                      bool store,int value,int ea)
{
    a64_stp_pre(jit.emit, 16,17,A64_SP,-16);
    a64_ldr_imm(jit.emit, 16,A64_SP,40); // enabled word in the outer 32-byte bracket
    uint32_t *skip=jit.emit.code_ptr; emit32(jit, 0);
    a64_ldp_post(jit.emit, 16,17,A64_SP,16);
    // Same full-bank ABI barrier as routing receipts: live cached GPR/FP,
    // NZCV, FPCR/FPSR and LR all survive an arbitrary C callback.
    emit_wp4_native_bank_save(jit);
    a64_ldr_imm(jit.emit, 0,A64_SP,RSTATE*8);
    emit_load_imm64(jit, 1,(uint64_t(pc)<<32)|opcode);
    a64_ldr_w_imm(jit.emit, 2,A64_SP,ea*8);
    a64_ldr_w_imm(jit.emit, 3,A64_SP,value*8);
    if (store) emit32(jit, 0x5AC00800u | (3u<<5) | 3u);
    a64_ldr_imm(jit.emit, 4,A64_SP,RSHADOW_BASE*8); a64_add_reg(jit.emit, 4,4,2);
    emit_load_imm64(jit, 5,(uint64_t)(uintptr_t)site);
    emit_load_imm64(jit, 6,wp4_native_generation());
    a64_ldr_imm(jit.emit, 7,A64_SP,800);
    emit_load_imm64(jit, 16,(uint64_t)(uintptr_t)&wp4_native_completed); a64_blr(jit.emit, 16);
    emit_wp4_native_bank_restore(jit);
    uint32_t *done=jit.emit.code_ptr; emit32(jit, 0);
    *skip=0xB4000000u | (((jit.emit.code_ptr-skip)&0x7ffffu)<<5) | 16u;
    a64_ldp_post(jit.emit, 16,17,A64_SP,16);
    *done=0x14000000u | ((jit.emit.code_ptr-done)&0x03ffffffu);
    emit32(jit, 0x910003FFu | (32u<<10));
}

static void emit_routing_call(JitCompilerState &jit, uintptr_t fn,int value,int ea,uint64_t site,unsigned lane)
{
    // Full machine bank, not an allocator flush. C ABI preserves only the low
    // half of v8-v15; retaining all Q registers also protects live JIT FP state.
    emit32(jit, 0xD10003FFu | (784u<<10));
    for (unsigned r=0;r<31;++r) emit32(jit, 0xF90003E0u | (r<<10) | r);
    emit32(jit, 0xD53B4210u); emit32(jit, 0xF90003F0u | (31u<<10));
    emit32(jit, 0xD53B4410u); emit32(jit, 0xF90003F0u | (32u<<10));
    emit32(jit, 0xD53B4430u); emit32(jit, 0xF90003F0u | (33u<<10));
    for (unsigned q=0;q<32;++q) emit32(jit, 0x3D8003E0u | ((17u+q)<<10) | q);
    a64_ldr_imm(jit.emit, 0,A64_SP,RSTATE*8);
    a64_ldr_imm(jit.emit, 1,A64_SP,RSHADOW_BASE*8);
    a64_ldr_imm(jit.emit, 2,A64_SP,ea*8);
    emit32(jit, 0x2A0203E2u); // MOV W2,W2: STR uses UXTW, not stale upper EA bits.
    a64_add_reg(jit.emit, 1,1,2);
    a64_ldr_imm(jit.emit, 3,A64_SP,value*8);
    emit_load_imm64(jit, 4,(uint64_t(s_arena_compile_pc)<<32)|s_arena_compile_opcode);
    emit_load_imm64(jit, 5,site); emit_load_imm32(jit, 6,lane);
    emit_load_imm64(jit, 16,fn); emit32(jit, 0xD63F0200u); // BLR X16
    for (unsigned q=0;q<32;++q) emit32(jit, 0x3DC003E0u | ((17u+q)<<10) | q);
    emit32(jit, 0xF94003F0u | (31u<<10)); emit32(jit, 0xD51B4210u);
    emit32(jit, 0xF94003F0u | (32u<<10)); emit32(jit, 0xD51B4410u);
    emit32(jit, 0xF94003F0u | (33u<<10)); emit32(jit, 0xD51B4430u);
    for (unsigned r=0;r<31;++r) emit32(jit, 0xF94003E0u | (r<<10) | r);
    emit32(jit, 0x910003FFu | (784u<<10));
}

void emit_traced_word_store(JitCompilerState &jit, int value,int ea,unsigned lane,
                                   uint32_t wp4_pc,uint32_t wp4_opcode)
{
    emit_shadow_base(jit, ea,4,true);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
    const bool routing=arena_stlog_armed() && arena_stlog_pc_allowed(s_arena_compile_pc) &&
        arena_routing_enabled();
    const uint64_t site=(uintptr_t)jit.emit.code_ptr;
    if (routing) emit_routing_call(jit, (uintptr_t)&arena_routing_before,value,ea,site,lane);
#endif
    uint32_t *wp4_site=wp4_pc ? emit_wp4_native_begin(jit) : nullptr;
    jit_mmio_site_pc_note(jit.emit.code_ptr);
    a64_str_w_reg(jit.emit, value,RSHADOW_BASE,ea); // unchanged one-word fault/backpatch site
    if (wp4_site) emit_wp4_native_complete(jit, wp4_pc,wp4_opcode,wp4_site,true,value,ea);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
    if (routing) emit_routing_call(jit, (uintptr_t)&arena_routing_after,value,ea,site,lane);
#endif
}

/* A PPC-count cap alone cannot bound bytes: lmw/stmw expand to 32 accesses.
 * Source certificate: compile_one <=105340 bytes before optional observers,
 * caller hooks/fallback <=1024, scalar terminator <=512,
 * prologue <=1024 and finalizer <=256. Before admitting another PPC word,
 * leave one complete iteration plus finalizer; never flush midway through it.
 * Logger/routing margins remain separate; runtime filters do not bound code. */
static constexpr size_t JIT_COMPILE_FINAL_BOUND = 256u;
static_assert(1024u < 512u*1024u-JIT_COMPILE_ITERATION_BOUND-JIT_COMPILE_FINAL_BOUND,
    "first instruction and prologue must fit the minimum block reserve");
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
// Only the admitted compile-only fixture may tighten (never enlarge) B.
size_t bound_fixture_byte_limit=0;
unsigned bound_fixture_probe_calls=0;
uint32_t bound_fixture_last_probe_pc=0;
bool bound_fixture_byte_stopped=false;
bool ppc_jit_routing_bound_canonical=false;
#endif
JitCompileEmissionPolicy jit_compile_emission_policy()
{
    const bool primary=arena_stlog_armed();
    const bool prehistory=arena_prehistory_armed(); // independent, never short-circuit
    bool routing=false;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
    routing=primary && arena_routing_enabled();
#endif
    const bool logging=primary || prehistory;
    return {logging,routing,logging?16:PPC_JIT_AARCH64_MAX_BLOCK_INSNS,
        (512u+(logging?64u:0u)+(routing?128u:0u))*1024u};
}

size_t jit_compile_byte_limit(size_t reserve)
{
    size_t limit=reserve-JIT_COMPILE_ITERATION_BOUND-JIT_COMPILE_FINAL_BOUND;
    /* The armed arena observer adds at most 512 bytes at each of 32 native
     * access sites per PPC word (lmw/stmw). Reserve their sum so an observer
     * cannot overrun the code cache; disarmed blocks keep the original limit. */
    if (wp3_arena_census_armed()) limit -= 32u * 512u;
    // One pinned D-form word adds <1 KiB, including its full-bank callback.
    if (wp4_native_requested()) limit -= wp4_path_requested()?1536u:1024u;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* Latch at every byte-limit admission. The first word always has the full
	 * 512 KiB reserve; later words need this headroom before translation. */
	const bool shadow_census = ns_shadow_access_census_enabled();
	/* This observer adds three 9-word counter sites per emitted data access:
	 * PRE, POST, and selected. One PPC string/multiple word can emit 32 such
	 * accesses, adding at most 32*3*9*4 = 3456 bytes in one iteration. Keep
	 * that below the sealed iteration limit when the opt-in census is armed. */
	if (__builtin_expect(shadow_census, false))
		limit -= 4u * 1024u;
    /* #1937 NS_FP_TBSTORE_WATCH extension armed: emit_fptb_native_note adds 13 words to each
     * of the eight lfd/stfd emitters (native mode) and the bridge tag adds at most 9 words to
     * the inline-interpreter call (both modes), i.e. <=452 bytes beyond the source certificate
     * above for one PPC word.  Reserve 4 KiB so the "one complete iteration plus finalizer"
     * invariant holds while armed.  Gate off (both flags 0 at translation time): unchanged. */
    if (__builtin_expect(ns_fptb_hook_jit != 0 || ns_fptb_tag_bridge != 0, false))
        limit-=4u*1024u;
#endif
    /* #1951 NS_ICOUNT_EXACT armed: every exit gains a charge of at most 10 words (40 bytes;
     * emit_icount_charge), and one PPC word emits at most a handful of exits (a bclr's
     * Mixed Mode bail, BTB hits and ordinary exit are the most: 5).  4 KiB of extra
     * iteration headroom keeps the "one complete iteration plus finalizer" invariant with a
     * wide margin.  Gate off: unchanged limit. */
    if (__builtin_expect(ns_icount_armed(), false))
        limit-=4u*1024u;
    /* #1286/#2053 NS_VEC_GATE / NS_FP_GATE armed: pjit_unavail_gate_emit_check() adds a
     * write-back (<=8 GPR + 8 FPR stores, CR0 materialize), LDR+TBNZ and one inline bridge
     * (<=~40 words with the #1937 tag) in front of at most one word per iteration (the FP and
     * AltiVec sets are disjoint), i.e. well under 1 KiB. Reserve 4 KiB. Gate off: unchanged. */
    if (__builtin_expect(ns_vec_gate::any_enabled(), false))
        limit-=4u*1024u;
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
    if(bound_fixture_byte_limit && bound_fixture_byte_limit<limit)
        return bound_fixture_byte_limit;
#endif
    return limit;
}

bool jit_compile_cache_available(size_t *available)
{
    const uintptr_t base=(uintptr_t)jit_cache_base;
    const uintptr_t end=(uintptr_t)jit_cache_end;
    const uintptr_t wp=(uintptr_t)jit_cache_wp;
    if (!available || !base || !wp || end<base || wp<base || wp>end ||
        ((base|end|wp)&3u) || end-base!=(size_t)jit_cache_size)
        return false;
    *available=end-wp;
    return true;
}

static void emit_stvx_words_4word(JitCompilerState &jit, int vs)
{
	for (unsigned lane = 0; lane < 4; lane++) {
		a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_VR(vs) + lane * 4);
		emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV W1,W1: PPC word -> raw LE */
		emit_traced_word_store(jit, RTMP1, RTMP0, lane);
		emit_arena_stlog(jit, 4, RTMP1, 1);
		if (lane != 3)
			emit32(jit, 0x11001000 | (RTMP0 << 5) | RTMP0); /* ADD W0,W0,#4 */
	}
}

void emit_stvx_words(JitCompilerState &jit, int vs)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (s_xl_jit_emit && ns_xl_fast_hit_enabled() && ns_jit_vec_xlate_fast_enabled()) {
		const bool lanes = jit_xlate_multi_lanes_refused(true) || !s_xl_cur_flushed;
		if (!ns_xl_overlay_forced_slow(RTMP0, 16u) && !lanes) {
			/* Read cached hS directly via non-destructive REV32 V0.16B, V(hS).16B
			 * (never mutating hS in place); when uncached, load into scratch V0 to
			 * avoid evicting hot VRs in streaming store loops. Under cold flush,
			 * vs may still be dirty in hS, so the cold 4-word keep: arm flushes hS
			 * to RSTATE when vs_dirty holds (zero hot-path flush on RAM hit). */
			const int hS = jit_vr_ra_enabled() ? ra_vr_ppc_to_host[vs] : -1;
			const bool vs_dirty = (hS >= 0 && ra_vec_dirty[hS - RA_VEC_FIRST_REG]);
			if (hS >= 0)
				ra_vec_lru[hS - RA_VEC_FIRST_REG] = ++ra_vec_clock;
			const bool ool_eligible = ns_xl_ool_legacy_enabled() && s_xl_legacy_stub != NULL;
			bool defer_cold = false;
			const uint32_t dirty_n = s_xl_cur_cold_flush ? xl_count_dirty_nonpinned_regs(s_arena_pin_active) : 0u;
			const size_t next_cold_est = xl_cold_entry_max_bytes(jit, s_arena_pin_active, s_xl_cur_flushed, true, dirty_n, s_sl_cur_ctr_host >= 0, false, s_sl_sink_cr.mem_in_body);
			if (ool_eligible && s_xl_cold_active && ns_xl_hot_cold_enabled()) {
				const size_t hot_span = (s_xl_cold_count > 0)
				    ? (size_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)s_xl_cold[0].hot_start)
				    : 0u;
				if (s_xl_cold_count < XL_COLD_MAX &&
				    hot_span + s_xl_cold_est_bytes + next_cold_est + 4096u < 28672u) {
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
				ce.store = true;
				ce.cur_op = s_xl_cur_op;
				ce.cur_pc = s_xl_cur_pc;
				ce.cur_flushed = s_xl_cur_flushed;
				ce.icount_pos = xl_get_icount_pos();
				ce.r24_state = gs_r24_save();
				ce.sl_ctr_reg_plus1 = (s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
				ce.arena_pin_active = s_arena_pin_active;
				ce.r1r2_pin_active = s_r1r2_pin_active;
				ce.vscr_sat_qc_armed = s_vscr_sat_qc_armed;
				ce.in_self_loop_mem = s_sl_sink_cr.mem_in_body;
				ce.vec_fast = true;
				ce.mmio_source_active = jit_mmio_source_active;
				ce.vec_vr = (uint8_t)vs;
				ce.vec_host_q = vs_dirty ? (int8_t)hS : -1;
				if (s_xl_cur_cold_flush)
					ce.dirty_snap.capture(s_arena_pin_active);
				else
					ce.dirty_snap.clear();
				emit_xlate_fast_hit(jit, RTMP0, 16u, true, fh, &ce);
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
				/* Hot hit / served target (ce.done_ptr): ev_mixed -> BE into V0, then STR Q0. */
				if (hS >= 0) {
					emit32(jit, 0x6E200800u | ((uint32_t)hS << 5) | 0u);
				} else {
					emit_load_vr_raw(jit, 0, vs);
					emit32(jit, 0x6E200800u);
				}
				emit32(jit, 0x3CA04800u | ((uint32_t)RTMP0 << 16) | (RSHADOW_BASE << 5) | 0u);
				ce.after_access = jit.emit.code_ptr;
				++s_xl_vec_cold_split;
			} else {
				emit_xlate_fast_hit(jit, RTMP0, 16u, true, fh);
				uint32_t *fast_path = jit.emit.code_ptr;
				for (int i = 0; i < 2; ++i)
					if (fh.to_done[i])
						*fh.to_done[i] = 0x14000000u | ((uint32_t)(fast_path - fh.to_done[i]) & 0x03ffffffu);
				if (hS >= 0) {
					emit32(jit, 0x6E200800u | ((uint32_t)hS << 5) | 0u);
				} else {
					emit_load_vr_raw(jit, 0, vs);
					emit32(jit, 0x6E200800u);
				}
				emit32(jit, 0x3CA04800u | ((uint32_t)RTMP0 << 16) | (RSHADOW_BASE << 5) | 0u);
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
				if (vs_dirty)
					emit_store_vr_raw(jit, hS, vs);
				emit_stvx_words_4word(jit, vs);
				uint32_t *done = jit.emit.code_ptr;
				*fast_done = 0x14000000u | ((uint32_t)(done - fast_done) & 0x03ffffffu);
			}
			++s_xl_vec_stvx_sites;
			s_xl_vec_probes_saved += 3u;
			return;
		}
		++s_xl_vec_refused;
	}
#endif
	ra_vr_flush_reg(jit, vs);
	emit_stvx_words_4word(jit, vs);
}

/* #3239 Phase 2B: AltiVec element loads/stores (lvebx/lvehx/lvewx,
 * stvebx/stvehx/stvewx; XO 7/39/71 and 135/167/199, ALTIVECPEM Rev. 3 pp. 6-14
 * through 6-17 and 6-25 through 6-27).
 *
 * WHY (technical): Each form clears the low alignment bits of EA (none for
 * byte, ~1u for halfword, ~3u for word) and transfers one big-endian element
 * between guest memory and the indexed lane of VR[v], leaving other lanes of
 * vD untouched on load (matching execute_vector_load/store 1:1).  In ev_mixed
 * VR storage, words are in natural order while bytes/halfwords are reversed
 * within each 32-bit word, so the host byte offset inside VR[v] is:
 *   width 1 (byte):     (ea & 15) ^ 3
 *   width 2 (halfword): (ea & 14) ^ 2  (ea already aligned to 2)
 *   width 4 (word):     (ea & 12)      (ea already aligned to 4)
 * Using the standard emit_guest_ldr{b,h,_w} / emit_guest_str{b,h} /
 * emit_traced_word_store + emit_arena_stlog seams keeps Coherent Memory XLATE,
 * MMIO backpatching, arena store logging, and NS_VEC_GATE (vec_unavailable_nk.h
 * already lists XO 7/39/71/135/167/199) 100% intact.  RTMP0 holds the aligned
 * guest EA; RTMP2 is never live across the guest memory access; ARM64 NZCV is
 * untouched (preserving lazy CR0).
 * WHY (plain): lvewx (~7.40M hits) and stvewx (~2.54M hits) accounted for
 * ~9.93M (24.33%) of all AltiVec interpreter fallbacks on Photoshop 7.0.1.
 *
 * Encodings verified with Apple clang/objdump. Scratch RTMP0..RTMP2. */
/* Scalar 32-bit word-store wrapper: catches 32-bit EA wrap past 2^32 before
 * emit_traced_word_store (keeping emit_traced_word_store unchanged for aligned
 * emit_stvx_words callers and tools/test_same_store_native.py). */
#ifdef NS_MMIO_BACKPATCH
/* =====================================================================
 *  M1 MMIO backpatch (MACHINE-LAYER-PLAN.md §2b polling strategy / Task 9)
 *
 *  Hot fault sites (the JIT load/store insns that Mach-fault into device
 *  space) are rewritten in place to call a single generic thunk that banks
 *  the live register file, hands a frame pointer + the site address to a C
 *  dispatcher, and restores. The dispatcher decodes the ORIGINAL insn from a
 *  side table (recorded at patch time), reads the guest EA from frame[rm],
 *  and routes to MMIOBusRead/Write. One thunk serves every form because the
 *  decode is data-driven.
 *
 *  Every Task-9 addition lives behind #ifdef NS_MMIO_BACKPATCH: ppc-jit.cpp is
 *  also compiled standalone by rom-harness/Makefile (no bus symbols / include
 *  path), which does NOT define this — there the weak no-op stubs in
 *  mmio_machfault.cpp win and the fault path stays cold-only.
 *
 *  Encodings are the VERIFIED ones from docs/superpowers/plans/
 *  m1-task9-thunk-encodings.md (clang-cross-checked). Helpers ported from
 *  spikes/m1-thunk-prework/thunk_ref.c — do not re-derive.
 * ===================================================================== */

/* Patched-site registry.  Entries are dropped only when their host code is gone:
 * at a full code-cache reset and at JIT exit (mmio_site_registry_drop, #3259).
 * They cannot be dropped when a block is merely
 * invalidated: #2601 content reuse can revive that exact native body, and a
 * revived BL whose registry entry was gone would abort in the thunk.  So the
 * registry fills with every incarnation patched in one cache generation.
 * Pre-#3174 the cap was 256 and a full registry refused every later patch for
 * the rest of the generation (counted as registry_full= in [MMIO-SITE-PATCH]).
 * The reach policy raises the cap to MMIO_SITE_MAX; legacy keeps 256. */
#define MMIO_SITE_LEGACY_MAX 256
#define MMIO_SITE_CENSUS_EAS 32
struct mmio_site_entry mmio_sites[MMIO_SITE_MAX];
struct mmio_site_census_entry {
	uint64_t total_hits, mmio_hits, raw_hits, unregistered_hits, overflow_hits;
	uint32_t ea[MMIO_SITE_CENSUS_EAS];
	uint64_t ea_hits[MMIO_SITE_CENSUS_EAS];
	unsigned ea_used;
};
static struct mmio_site_census_entry mmio_site_census[MMIO_SITE_MAX];
int n_mmio_sites = 0;
static uint64_t mmio_thunk_nonmmio = 0;     /* thunk re-executed with a non-device EA
                                             * (telemetry; CPU thread only — plain is fine) */
uint32_t *mmio_thunk_entry = NULL;   /* emitted once at init, re-emitted on flush */
/* #3174 thunk placement.  A patched site is ONE instruction (BL thunk; see the
 * N1 note at ppc_jit_backpatch_mmio), and BL reaches +-128 MiB.  The cache is
 * 256 MiB by default (jitcachesize allows up to 1 GiB), so with only the thunk
 * at cache start every site laid beyond base+128 MiB was refused forever
 * (out_of_range=).  A far-call form (MOVZ/MOVK + BLR, as the RAM-target stub's
 * sites use) needs several words and cannot replace one LDR/STR in place.
 * Instead, under the reach policy the compiler lays another copy of the
 * (position-independent) thunk between blocks whenever the write pointer has
 * moved MMIO_THUNK_STRIDE past the last copy.  Every block then starts within
 * MMIO_THUNK_STRIDE of a preceding thunk and is at most one compile reserve
 * long, so each of its sites is within BL range of that copy.  Copies are
 * identical: the dispatcher identifies the site from x30-4, not from which copy
 * was entered.  Copies are dropped with the code at a full reset. */
#define MMIO_THUNK_STRIDE ((size_t)64 << 20)
#define MMIO_THUNK_MAX 32                   /* 1 GiB max cache / 64 MiB + base */
static uint32_t *mmio_thunks[MMIO_THUNK_MAX];
int n_mmio_thunks = 0;
size_t mmio_thunk_bytes = 0;         /* size of one copy, set at first lay */
static uint64_t mmio_thunks_laid = 0;       /* copies laid beyond the base, whole run */
static uint64_t mmio_far_patches = 0;       /* patches that used a non-base copy */
static uint64_t mmio_refusal_multi = 0;     /* refused faults failing 2+ predicates (#3209/#3221) */
static uint64_t mmio_refusal_any[MMIO_PATCH_REFUSED_COUNT] = {};  /* non-exclusive per-reason totals */
static int mmio_patch_reach = -1;           /* NS_JIT_MMIO_PATCH_REACH, resolved at init */
static int mmio_patch_raw_load = -1;        /* NS_JIT_MMIO_PATCH_RAW_LOAD, resolved at init */
/* Raw-load patch count is tracked by mmio_machfault.cpp (site_raw_load_patched ->
 * [MMIO-SITE-PATCH] raw_load_patched=) from *mode_out so standalone Mach tests
 * and JIT runs share one source of truth (#3216/#3221). */
static unsigned mmio_site_census_generation = 0;
bool mmio_site_census_atexit_registered = false;
struct mmio_site_direct_entry {
	A64MemAccess acc;
	uint32_t expected_addr;
	uint32_t match_limit;   /* 0 for exact single-address guard (ATA Data); size - 4 for 32-bit ATI BAR2 range */
	int region_index;
	uint64_t registry_generation;
	uint64_t hits, misses;
	bool armed;
};
static struct mmio_site_direct_entry mmio_site_direct[MMIO_SITE_MAX];
bool mmio_site_direct_atexit_registered = false;

static int mmio_site_direct_mode = -1;
static int mmio_site_census_mode = -1;

bool mmio_site_direct_enabled(void)
{
	if (__builtin_expect(mmio_site_direct_mode < 0, 0)) {
		/* NewWorld continuously benefits from the guarded fast path, while the
		 * profile resolver preserves an explicit =0 differential and leaves the
		 * paravirtual machine unchanged. Keeping this in the graduated catalog
		 * also makes CONFIG-FP prove which behavior the run actually selected. */
		mmio_site_direct_mode = MachineFrontierGate("NS_JIT_MMIO_SITE_DIRECT") ? 1 : 0;
		if (mmio_site_direct_mode)
			fprintf(stderr, "[MMIO-SITE-DIRECT] guarded ATA Data treatment enabled\n");
	}
	return mmio_site_direct_mode != 0;
}

bool mmio_site_census_enabled(void)
{
	if (__builtin_expect(mmio_site_census_mode < 0, 0)) {
		const char *e = getenv("NS_JIT_MMIO_SITE_CENSUS");
		mmio_site_census_mode = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		if (mmio_site_census_mode)
			fprintf(stderr, "[MMIO-SITE-CENSUS] armed (32 exact EAs per patched site)\n");
	}
	return mmio_site_census_mode != 0;
}

bool mmio_site_binary_search_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		/* Direct specialization still has to identify the translated site before
		 * checking its guard. Default its sorted companion through the same
		 * profile policy so an absent variable cannot silently restore the linear
		 * lookup on NewWorld. */
		enabled = MachineFrontierGate("NS_JIT_MMIO_SITE_BINARY_SEARCH") ? 1 : 0;
		if (enabled)
			fprintf(stderr, "[MMIO] sorted site metadata + binary lookup treatment enabled\n");
	}
	return enabled != 0;
}

static struct mmio_site_entry *mmio_site_find(uint32_t *site)
{
	if (mmio_site_binary_search_enabled()) {
		int lo = 0, hi = n_mmio_sites;
		const uintptr_t needle = (uintptr_t)site;
		while (lo < hi) {
			const int mid = lo + (hi - lo) / 2;
			const uintptr_t candidate = (uintptr_t)mmio_sites[mid].site;
			if (candidate < needle)
				lo = mid + 1;
			else
				hi = mid;
		}
		return (lo < n_mmio_sites && mmio_sites[lo].site == site)
		       ? &mmio_sites[lo] : NULL;
	}
	for (int i = 0; i < n_mmio_sites; i++)
		if (mmio_sites[i].site == site)
			return &mmio_sites[i];
	return NULL;
}

/* #3242 site id: an O(1) way from a thunk call to its registry record.
 *
 * Why not pass the id in a register.  A patched site is exactly ONE word (BL
 * thunk; the N1 rule at ppc_jit_backpatch_mmio), the thunk banks x0..x28 and the
 * guest Q registers because any of them can be live, and BL already spends x30.
 * x30-4 therefore IS the site's identity and the only free channel; a per-site
 * stub that loaded an index would need its own spill slot and placement within
 * BL range of every site.  What cost time (~1.5% of the install copy, #3174
 * census) was not the identity but turning it into a record: a binary search over
 * up to 4096 sorted entries (~10 dependent, poorly predicted compares per call,
 * ~200 M calls per install).
 *
 * So: a direct-mapped table keyed by a hash of the site address holds the
 * record's index + 1.  It is ONLY a hint.  A hint is used when the index is
 * below the live count AND that record's site pointer equals this site -- the
 * exact predicate the searches use to declare a match, so a used hint returns a
 * record the search would also accept.  Anything else (empty slot, two sites
 * sharing a slot, an index shifted by a sorted insert, a registry cleared at a
 * full reset) falls back to mmio_site_find and refills the slot.  The table is
 * also cleared at every full reset so no hint outlives the cache generation it
 * was learned in, although the bounds+identity check alone already rejects one.
 *
 * Does NOT establish: that the host word at `site` is still the BL the registry
 * describes (neither did the search), or which record wins if one site address
 * were registered twice in a generation (the search returns the first; a hint
 * may name another).  Duplicates cannot arise today: a patched site is a BL and
 * never faults again, and the write pointer only rewinds at a full reset, which
 * empties the registry.  If either rule changes, this hint needs a generation
 * or uniqueness check.
 *
 * Written only from the emulation thread (refill in dispatch, clear at reset);
 * the Mach-thread patcher never touches it.  NS_JIT_MMIO_SITE_ID=0 restores the
 * search on every call, exactly as before; the counters run in both modes. */
#define MMIO_SITE_ID_BITS 13                     /* 8192 slots, 2x MMIO_SITE_MAX */
static uint16_t mmio_site_id_hint[1u << MMIO_SITE_ID_BITS];
/* The slot holds record index + 1 in 16 bits and the table is sized at twice the registry.  If
 * MMIO_SITE_MAX grows past either bound the hint cannot return a wrong record (the identity
 * check still holds) but it silently thrashes; fail the build instead so the sizes move together. */
static_assert(MMIO_SITE_MAX + 1 <= 0xffffu, "mmio_site_id_hint stores index+1 in uint16_t");
static_assert((1u << MMIO_SITE_ID_BITS) >= 2u * MMIO_SITE_MAX, "hint table sized for MMIO_SITE_MAX");
static int mmio_site_id_mode = -1;               /* NS_JIT_MMIO_SITE_ID, resolved at init */
static uint64_t mmio_site_id_lookups = 0, mmio_site_id_hits = 0, mmio_site_id_misses = 0;

bool mmio_site_id_enabled(void)
{
	if (mmio_site_id_mode < 0) {
		const char *e = getenv("NS_JIT_MMIO_SITE_ID");
		mmio_site_id_mode = (e && strcmp(e, "0") == 0) ? 0 : 1;
		fprintf(stderr, "[MMIO-SITE-PATCH] site_id=%s%s\n",
		        mmio_site_id_mode ? "on" : "off",
		        mmio_site_id_mode ? " (default; NS_JIT_MMIO_SITE_ID=0 restores the search)"
		                          : " (NS_JIT_MMIO_SITE_ID=0)");
	}
	return mmio_site_id_mode != 0;
}

static inline unsigned mmio_site_id_slot(const uint32_t *site)
{
	/* Fibonacci hash of the word address: sites in one block are adjacent words
	 * and blocks are laid densely, so low address bits alone would alias every
	 * 32 KiB; the multiply spreads them over all slots for one MUL. */
	return (unsigned)((((uint64_t)(uintptr_t)site >> 2) * 0x9E3779B97F4A7C15ull)
	                  >> (64 - MMIO_SITE_ID_BITS));
}

static void mmio_site_id_clear(void)
{
	memset(mmio_site_id_hint, 0, sizeof mmio_site_id_hint);
}

/* The thunk's lookup.  Same answer as mmio_site_find (see the contract above). */
static struct mmio_site_entry *mmio_site_find_dispatch(uint32_t *site)
{
	mmio_site_id_lookups++;
	if (!mmio_site_id_enabled())
		return mmio_site_find(site);
	const unsigned slot = mmio_site_id_slot(site);
	const unsigned hint = mmio_site_id_hint[slot];
	if (hint != 0 && hint - 1 < (unsigned)n_mmio_sites && mmio_sites[hint - 1].site == site) {
		mmio_site_id_hits++;
		return &mmio_sites[hint - 1];
	}
	mmio_site_id_misses++;
	struct mmio_site_entry *entry = mmio_site_find(site);
	if (entry)
		mmio_site_id_hint[slot] = (uint16_t)(entry - mmio_sites + 1);
	return entry;
}

extern "C" void ppc_jit_mmio_site_id_stats(int *mode, uint64_t *lookups, uint64_t *hits,
                                           uint64_t *misses)
{
	if (mode) *mode = mmio_site_id_mode;
	if (lookups) *lookups = mmio_site_id_lookups;
	if (hits) *hits = mmio_site_id_hits;
	if (misses) *misses = mmio_site_id_misses;
}

static void mmio_site_census_note(struct mmio_site_entry *entry, uint32_t gaddr,
	                              bool in_trap_range)
{
	if (!mmio_site_census_enabled())
		return;
	struct mmio_site_census_entry *census =
		&mmio_site_census[entry - mmio_sites];
	census->total_hits++;
	if (!in_trap_range)
		census->raw_hits++;
	else if (MMIOBusLookup(gaddr) >= 0)
		census->mmio_hits++;
	else
		census->unregistered_hits++;
	for (unsigned i = 0; i < census->ea_used; i++) {
		if (census->ea[i] == gaddr) {
			census->ea_hits[i]++;
			return;
		}
	}
	/* Exact rather than sampled: if a site exceeds this deliberate bound, report
	 * overflow and make its monomorphism verdict inconclusive. That prevents a
	 * convenient top-address estimate from licensing an unsafe direct stub. */
	if (census->ea_used == MMIO_SITE_CENSUS_EAS) {
		census->overflow_hits++;
		return;
	}
	census->ea[census->ea_used] = gaddr;
	census->ea_hits[census->ea_used] = 1;
	census->ea_used++;
}

static void mmio_site_census_dump(const char *reason)
{
	if (!mmio_site_census_enabled())
		return;
	for (int i = 0; i < n_mmio_sites; i++) {
		const struct mmio_site_entry *entry = &mmio_sites[i];
		const struct mmio_site_census_entry *census = &mmio_site_census[i];
		if (!census->total_hits)
			continue;
		A64MemAccess acc;
		if (!A64DecodeMMIOAccess(entry->orig_insn, &acc))
			continue;
		fprintf(stderr,
		        "[MMIO-SITE-CENSUS] gen=%u reason=%s site=%p op=%s width=%u "
		        "total=%llu mmio=%llu raw=%llu unregistered=%llu "
		        "distinct=%u overflow=%llu\n",
		        mmio_site_census_generation, reason, (void *)entry->site,
		        acc.is_load ? "read" : "write", 1u << acc.size_log2,
		        (unsigned long long)census->total_hits,
		        (unsigned long long)census->mmio_hits,
		        (unsigned long long)census->raw_hits,
		        (unsigned long long)census->unregistered_hits, census->ea_used,
		        (unsigned long long)census->overflow_hits);
		for (unsigned j = 0; j < census->ea_used; j++) {
			char name[32] = "raw";
			uint32_t base = 0, size = 0;
			MMIORegionStats stats;
			const int region = MMIOBusLookup(census->ea[j]);
			if (region >= 0)
				MMIOBusGetStats(region, name, &base, &size, &stats);
			fprintf(stderr,
			        "[MMIO-SITE-EA] gen=%u site=%p ea=0x%08x hits=%llu "
			        "device=%s offset=0x%08x\n",
			        mmio_site_census_generation, (void *)entry->site, census->ea[j],
			        (unsigned long long)census->ea_hits[j], name,
			        region >= 0 ? census->ea[j] - base : 0);
		}
	}
}

void mmio_site_census_atexit(void)
{
	/* After ppc_jit_aarch64_exit the last session was already dumped and dropped
	 * (mmio_site_registry_drop); a second, empty "exit" dump would only repeat it. */
	if (jit_cache_base)
		mmio_site_census_dump("exit");
}

static bool mmio_region_has_no_contained_child(int region, uint32_t base,
                                               uint32_t size)
{
	const uint64_t end = (uint64_t)base + size;
	for (int i = 0; i < MMIO_MAX_REGIONS; i++) {
		if (i == region)
			continue;
		char other_name[32];
		uint32_t other_base = 0, other_size = 0;
		MMIORegionStats other_stats;
		if (!MMIOBusGetStats(i, other_name, &other_base, &other_size, &other_stats))
			break;
		if (!MMIOBusRegionIsActive(i))
			continue;
		const uint64_t other_end = (uint64_t)other_base + other_size;
		if (other_base < end && other_end > base && other_size <= size)
			return false;
	}
	return true;
}

static bool mmio_site_direct_match(struct mmio_site_entry *entry, uint32_t gaddr,
	                               unsigned bytes, int *region_out,
	                               uint64_t *generation_out)
{
	if (!mmio_site_direct_enabled())
		return false;
	struct mmio_site_direct_entry *direct =
		&mmio_site_direct[entry - mmio_sites];
	const uint64_t registry_generation = MMIOBusRegistryGenerationFast();
	if (direct->armed && direct->registry_generation != registry_generation)
		direct->armed = false;
	if (!direct->armed && (bytes == 2 || bytes == 4)) {
		const int region = MMIOBusLookup(gaddr);
		char name[32];
		uint32_t base, size;
		MMIORegionStats stats;
		if (region >= 0 && MMIOBusGetStats(region, name, &base, &size, &stats)) {
			if (bytes == 2 && strcmp(name, "dev-ata") == 0 && gaddr == base) {
				/* Technique: profile-guided guarded MMIO-site specialization, inspired by
				 * Dolphin's compile-time-known MMIO handler emission (Core/HW/MMIO.h and
				 * Core/PowerPC/JitArm64/Jit_Util.cpp). The census proved this exact
				 * 16-bit ATA Data shape across installer, repair, and ordinary 9.2 boot.
				 * Keep the runtime address guard:
				 * shared JIT sites elsewhere can still re-enter with RAM or another
				 * device, and every such miss must retain the generic path. */
				direct->expected_addr = gaddr;
				direct->match_limit = 0u;
				direct->region_index = region;
				direct->registry_generation = registry_generation;
				direct->armed = true;
			} else if (bytes == 4 && strcmp(name, "ati-rage128-bar2-census") == 0 &&
			           size >= 4u && (uint32_t)(gaddr - base) <= size - 4u &&
			           mmio_region_has_no_contained_child(region, base, size)) {
				/* Guarded 32-bit region-range specialization for ATI Rage 128 BAR2.
				 * Apple's ATI NDRV accesses multiple BAR2 offsets through shared
				 * lwbrx/stwbrx helpers, so guard [base, base + size - 4] with an
				 * underflow-safe unsigned range check and verify no contained child
				 * region shadows BAR2. Restricted by exact region name so 32-bit PC
				 * observers (OpenPIC, selftests) keep their generic path. */
				direct->expected_addr = base;
				direct->match_limit = size - 4u;
				direct->region_index = region;
				direct->registry_generation = registry_generation;
				direct->armed = true;
			}
		}
	}
	if (!direct->armed)
		return false;
	if ((uint32_t)(gaddr - direct->expected_addr) > direct->match_limit) {
		direct->misses++;
		return false;
	}
	direct->hits++;
	*region_out = direct->region_index;
	*generation_out = direct->registry_generation;
	return true;
}

static void mmio_site_direct_dump(const char *reason)
{
	if (!mmio_site_direct_enabled())
		return;
	uint64_t hits = 0, misses = 0;
	unsigned armed = 0;
	for (int i = 0; i < n_mmio_sites; i++) {
		const struct mmio_site_direct_entry *direct = &mmio_site_direct[i];
		if (!direct->armed)
			continue;
		armed++;
		hits += direct->hits;
		misses += direct->misses;
		fprintf(stderr,
		        "[MMIO-SITE-DIRECT] gen=%u reason=%s site=%p op=%s width=%u "
		        "addr=0x%08x region=%d hits=%llu misses=%llu\n",
		        mmio_site_census_generation, reason, (void *)mmio_sites[i].site,
		        direct->acc.is_load ? "read" : "write", 1u << direct->acc.size_log2,
		        direct->expected_addr, direct->region_index,
		        (unsigned long long)direct->hits,
		        (unsigned long long)direct->misses);
	}
	fprintf(stderr,
	        "[MMIO-SITE-DIRECT] summary gen=%u reason=%s armed=%u hits=%llu misses=%llu\n",
	        mmio_site_census_generation, reason, armed,
	        (unsigned long long)hits, (unsigned long long)misses);
}

void mmio_site_direct_atexit(void)
{
	if (jit_cache_base)   /* see mmio_site_census_atexit */
		mmio_site_direct_dump("exit");
}

/* Drop every patched-site record, keeping the census/direct dumps first.
 *
 * Invariant: mmio_sites[0..n_mmio_sites) and its parallel census/direct rows
 * describe only instructions in the LIVE code cache.  The dispatcher identifies
 * a site by host address alone and its lookups (sorted and linear) return the
 * first match, so a record that outlives its code would be found ahead of a
 * fresh one when new code lands at the same address: the thunk would replay the
 * new access with the old width, direction, register or load mode (#3259; the
 * session lane of NS_MMIO_THUNK_SELFTEST read 2 bytes for a 4-byte load).  Stale
 * records also count toward the registry capacity (registry_full=).
 * So every point that discards the code must call this: jit_cache_full_reset
 * (rewind of the same mapping) and ppc_jit_aarch64_exit (the mapping is freed;
 * the opcode and fixture harnesses then start another session in the process).
 * Dump before clearing: this is the only point where the old site identities are
 * complete and attributable; the generation bump keeps the two sessions' dump
 * lines apart.  Any further per-site side table (for example a site-id hint
 * table) must be cleared here too, or it would survive the same boundaries.
 * Not covered: the fault-count table in mmio_machfault.cpp, which is keyed by
 * jit_cache_flushes (not advanced by exit/init), and the latched patch policies;
 * neither describes a site's access shape (see ppc_jit_aarch64_exit).
 * Caller contract: no JIT code is executing, so the Mach handler (the only
 * inserter, ppc_jit_backpatch_mmio) cannot run concurrently. */
void mmio_site_registry_drop(const char *reason)
{
	mmio_site_census_dump(reason);
	mmio_site_direct_dump(reason);
	mmio_site_census_generation++;
	n_mmio_sites = 0;
	mmio_site_id_clear();   /* #3242: no lookup hint outlives the records it indexes (reset and exit) */
}

/* Is host pc inside the executable JIT code cache? (the faulting host PC is the
 * candidate patch site; only sites we generated are patchable.) */
extern "C" bool ppc_jit_pc_in_cache(const void *pc)
{
	return jit_cache_base && (const uint8_t *)pc >= jit_cache_base
	       && (const uint8_t *)pc < (const uint8_t *)jit_cache_end;
}

/* NS_JIT_MMIO_REFUSAL_CENSUS owner lookup (#3174).  Runs on the Mach handler
 * thread while the emulation thread -- the only writer of jit_bc_pool and the
 * fatal maps -- is suspended at the faulting site, once per census key.  The
 * source instruction is named only from a fatal map of the CURRENT cache
 * generation; anything else stays UNMEASURED rather than guessed. */
extern "C" int ppc_jit_mmio_site_owner(const void *host_pc, uint32_t *block_pc,
                                       uint32_t *native_off, uint32_t *src_pc,
                                       uint32_t *src_op)
{
	const uintptr_t native = (uintptr_t)host_pc;
	for (int i = 0; i < jit_bc_pool_next; i++) {
		const jit_bc_entry *entry = &jit_bc_pool[i];
		if (!entry->code || !entry->code_end ||
		    native < (uintptr_t)entry->code || native >= (uintptr_t)entry->code_end)
			continue;
		const size_t off = native - (uintptr_t)entry->code;
		*block_pc = entry->pc;
		*native_off = (uint32_t)off;
		const jit_fatal_map *map = entry->fatal_map;
		if (!map || map->generation != __atomic_load_n(&jit_cache_flushes, __ATOMIC_ACQUIRE))
			return 1;
		for (uint32_t n = 0; n < map->count; n++) {
			const jit_fatal_word &word = map->words[n];
			if (off >= word.native_begin && off < word.native_end) {
				*src_pc = word.guest_pc;
				*src_op = word.source_op;
				return 2;
			}
		}
		return 1;
	}
	return 0;
}

extern "C" bool ppc_jit_aarch64_native_owner(
	const void *host_pc, uint32_t *out_guest_pc, uint32_t *out_guest_insns,
	size_t *out_native_offset, size_t *out_native_size)
{
	const uint32_t *native = (const uint32_t *)host_pc;
	for (int i = 0; i < jit_bc_pool_next; i++) {
		const struct jit_bc_entry *entry = &jit_bc_pool[i];
		if (!entry->code || !entry->code_end || native < entry->code ||
		    native >= entry->code_end)
			continue;
		if (out_guest_pc) *out_guest_pc = entry->pc;
		if (out_guest_insns) *out_guest_insns = (uint32_t)entry->n_insns;
		if (out_native_offset)
			*out_native_offset = (size_t)((const uint8_t *)native -
			                              (const uint8_t *)entry->code);
		if (out_native_size)
			*out_native_size = (size_t)((const uint8_t *)entry->code_end -
			                            (const uint8_t *)entry->code);
		return true;
	}
	return false;
}

/* #15 PT_PROF: capture sorted [code, code_end) -> guest_pc map from jit_bc_pool
 * so chained-block host ARM PC samples resolve to exact guest PPC block PCs even
 * after jit_cache_free(). Not signal-safe; called only during teardown/dump. */
struct JitHostPcRange {
	uintptr_t start;
	uintptr_t end;
	uint32_t guest_pc;
};
static JitHostPcRange *s_jit_host_pc_map = NULL;
static size_t s_jit_host_pc_map_len = 0;
static uintptr_t s_jit_host_cache_lo = 0;
static uintptr_t s_jit_host_cache_hi = 0;

static int jit_host_pc_range_cmp(const void *a, const void *b)
{
	const JitHostPcRange *ra = (const JitHostPcRange *)a;
	const JitHostPcRange *rb = (const JitHostPcRange *)b;
	if (ra->start < rb->start) return -1;
	if (ra->start > rb->start) return 1;
	return 0;
}

extern "C" bool ppc_jit_aarch64_host_in_code_cache(uint64_t host_pc)
{
	if (jit_cache_base && jit_cache_size) {
		const uintptr_t lo = (uintptr_t)jit_cache_base;
		const uintptr_t hi = lo + jit_cache_size;
		if ((uintptr_t)host_pc >= lo && (uintptr_t)host_pc < hi)
			return true;
	}
	if (s_jit_host_cache_lo && (uintptr_t)host_pc >= s_jit_host_cache_lo &&
	    (uintptr_t)host_pc < s_jit_host_cache_hi)
		return true;
	return false;
}

extern "C" void ppc_jit_aarch64_host_pc_map_capture(void)
{
	if (jit_cache_base && jit_cache_size) {
		s_jit_host_cache_lo = (uintptr_t)jit_cache_base;
		s_jit_host_cache_hi = s_jit_host_cache_lo + jit_cache_size;
	}
	if (jit_bc_pool_next <= 0)
		return;
	JitHostPcRange *arr = (JitHostPcRange *)malloc(
		(size_t)jit_bc_pool_next * sizeof(JitHostPcRange));
	if (!arr)
		return;
	size_t n = 0;
	for (int i = 0; i < jit_bc_pool_next; i++) {
		const struct jit_bc_entry *entry = &jit_bc_pool[i];
		if (!entry->code || !entry->code_end || entry->code_end <= entry->code)
			continue;
		arr[n].start = (uintptr_t)entry->code;
		arr[n].end = (uintptr_t)entry->code_end;
		arr[n].guest_pc = entry->pc;
		n++;
	}
	if (n > 1)
		qsort(arr, n, sizeof(JitHostPcRange), jit_host_pc_range_cmp);
	free(s_jit_host_pc_map);
	s_jit_host_pc_map = arr;
	s_jit_host_pc_map_len = n;
}

extern "C" bool ppc_jit_aarch64_host_pc_lookup(uint64_t host_pc, uint32_t *out_guest_pc)
{
	if (!s_jit_host_pc_map && jit_bc_pool_next > 0)
		ppc_jit_aarch64_host_pc_map_capture();
	const uintptr_t p = (uintptr_t)host_pc;
	size_t lo = 0, hi = s_jit_host_pc_map_len;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2u;
		const JitHostPcRange &r = s_jit_host_pc_map[mid];
		if (p < r.start) {
			hi = mid;
		} else if (p >= r.end) {
			lo = mid + 1u;
		} else {
			if (out_guest_pc)
				*out_guest_pc = r.guest_pc;
			return true;
		}
	}
	return false;
}

extern "C" void ppc_jit_aarch64_fatal_map_dump(const void *host_pc, FILE *stream)
{
	if (!jit_fatal_map_armed) return;
	const uintptr_t native = (uintptr_t)host_pc;
	for (int i = 0; i < jit_bc_pool_next; i++) {
		const jit_bc_entry *entry = &jit_bc_pool[i];
		if (!entry->code || !entry->code_end ||
		    native < (uintptr_t)entry->code || native >= (uintptr_t)entry->code_end)
			continue;
		const size_t off = native - (uintptr_t)entry->code;
		const jit_fatal_map *map = entry->fatal_map;
		const uint64_t generation = __atomic_load_n(&jit_cache_flushes, __ATOMIC_ACQUIRE);
		if (!map || map->generation != generation) {
			fprintf(stream, "[JIT-FATAL-MAP] UNMEASURED block=%08x native=+0x%zx "
			        "reason=%s retained_bytes=%zu cap=%zu missing_blocks=%llu\n",
			        entry->pc, off, map ? "generation-mismatch" : "sidecar-unavailable",
			        jit_fatal_map_bytes, JIT_FATAL_MAP_CAP,
			        (unsigned long long)jit_fatal_map_unmeasured);
			return;
		}
		for (uint32_t n = 0; n < map->count; n++) {
			const jit_fatal_word &word = map->words[n];
			if (off < word.native_begin || off >= word.native_end) continue;
			fprintf(stream, "[JIT-FATAL-MAP] MAPPED block=%08x native=+0x%zx "
			        "source=%08x op=%08x interval=+0x%x..+0x%x "
			        "ordinal=%u/%u generation=%llu\n",
			        entry->pc, off, word.guest_pc, word.source_op,
			        word.native_begin, word.native_end, n + 1, map->count,
			        (unsigned long long)generation);
			/* Compile-time neighbors name the pointer chain without a post-crash
			 * guest-memory read. At most four extra words reach the signal log. */
			const uint32_t first = n > 2 ? n - 2 : 0;
			const uint32_t last = n + 2 < map->count ? n + 2 : map->count - 1;
			for (uint32_t j = first; j <= last; j++)
				if (j != n)
					fprintf(stream, "[JIT-FATAL-MAP] neighbor pc=%08x op=%08x "
					        "native=+0x%x..+0x%x\n", map->words[j].guest_pc,
					        map->words[j].source_op, map->words[j].native_begin,
					        map->words[j].native_end);
			return;
		}
		fprintf(stream, "[JIT-FATAL-MAP] UNMEASURED block=%08x native=+0x%zx "
		        "reason=prologue-or-tail source_words=%u generation=%llu\n",
		        entry->pc, off, map->count, (unsigned long long)generation);
		return;
	}
	fprintf(stream, "[JIT-FATAL-MAP] UNMEASURED reason=no-live-block\n");
}

extern "C" void ppc_jit_aarch64_fatal_operands_dump(
	const void *host_pc, const uint64_t *host_x, FILE *stream)
{
	if (!jit_fatal_map_armed || !host_x) return;
	const uintptr_t native = (uintptr_t)host_pc;
	for (int i = 0; i < jit_bc_pool_next; i++) {
		const jit_bc_entry *entry = &jit_bc_pool[i];
		if (!entry->code || !entry->code_end ||
		    native < (uintptr_t)entry->code || native >= (uintptr_t)entry->code_end)
			continue;
		const jit_fatal_map *map = entry->fatal_map;
		if (!map || map->generation !=
		    __atomic_load_n(&jit_cache_flushes, __ATOMIC_ACQUIRE)) {
			fprintf(stream, "[JIT-FATAL-LOAD] UNMEASURED reason=source-map-unavailable\n");
			return;
		}
		const size_t off = native - (uintptr_t)entry->code;
		const jit_fatal_load_site *sites = jit_fatal_map_sites(map);
		for (uint32_t n = 0; n < map->load_site_count; n++) {
			const jit_fatal_load_site &site = sites[n];
			if (off != site.native_offset) continue;
			/* A source interval includes routing and observer instructions. Only
			 * the exact emitted guest-data LDR licenses EA/operand attribution. */
			if (*(const volatile uint32_t *)host_pc != site.native_word ||
			    site.ea_host >= 29) {
				fprintf(stream, "[JIT-FATAL-LOAD] UNMEASURED reason=native-site-mismatch "
				        "source=%08x op=%08x\n", site.guest_pc, site.source_op);
				return;
			}
			const uint32_t ea = (uint32_t)host_x[site.ea_host];
			fprintf(stream, "[JIT-FATAL-LOAD] source=%08x op=%08x native=+0x%zx "
			        "width=%u guest_ea=%08x(x%u)", site.guest_pc,
			        site.source_op, off, site.width, ea, site.ea_host);
			if (site.form == JIT_FATAL_LOAD_UPDATE ||
			    site.form == JIT_FATAL_LOAD_MULTI) {
				fprintf(stream, " base=UNMEASURED(%s)",
				        site.form == JIT_FATAL_LOAD_UPDATE ? "update-form" : "multi-load");
				fprintf(stream, "\n");
				return;
			}
			bool base_ok = false;
			uint32_t base = 0;
			if (site.base_host == 0xfe) base_ok = true; /* PPC rA=0 means zero */
			else if ((site.base_host >= RA_FIRST_REG &&
			          site.base_host < RA_FIRST_REG + RA_NUM_REGS) ||
			         site.base_host == RA_R1_HOST || site.base_host == RA_R2_HOST) {
				base = (uint32_t)host_x[site.base_host];
				base_ok = true;
			}
			if (base_ok && site.base_host == 0xfe)
				fprintf(stream, " rA=%u:%08x(literal-zero)", site.base_ppc, base);
			else if (base_ok)
				fprintf(stream, " rA=%u:%08x(x%u)", site.base_ppc,
				        base, site.base_host);
			else
				fprintf(stream, " rA=%u:UNMEASURED(uncached)", site.base_ppc);
			uint32_t expected = base;
			bool expected_ok = base_ok;
			if (site.form == JIT_FATAL_LOAD_X) {
				if ((site.index_host >= RA_FIRST_REG &&
				     site.index_host < RA_FIRST_REG + RA_NUM_REGS) ||
				    site.index_host == RA_R1_HOST || site.index_host == RA_R2_HOST) {
					const uint32_t index = (uint32_t)host_x[site.index_host];
					expected += index;
					fprintf(stream, " rB=%u:%08x(x%u)", site.index_ppc,
					        index, site.index_host);
				} else {
					expected_ok = false;
					fprintf(stream, " rB=%u:UNMEASURED(uncached)", site.index_ppc);
				}
			} else {
				const int16_t disp = (int16_t)(site.source_op & 0xffffu);
				expected += (uint32_t)(int32_t)disp;
				fprintf(stream, " displacement=%d", (int)disp);
			}
			if (expected_ok)
				fprintf(stream, " computed_ea=%08x ea_matches=%u",
				        expected, (unsigned)(expected == ea));
			else
				fprintf(stream, " computed_ea=UNMEASURED");
			fprintf(stream, "\n");
			return;
		}
		fprintf(stream, "[JIT-FATAL-LOAD] UNMEASURED "
		        "reason=no-supported-native-load-site status=%u site_count=%u\n",
		        map->load_site_unmeasured, map->load_site_count);
		return;
	}
	fprintf(stream, "[JIT-FATAL-LOAD] UNMEASURED reason=no-live-block\n");
}

/* #3493 Wave 12 Track 2: inline steady-state direct-guarded MMIO thunk
 * dispatch (default ON =1; =0 restores legacy multi-helper dispatch path).
 * Preserves exact site-id / direct / census counters, ns_core99_native_engine_active
 * fail-stop guard, and MMIOAccessPCScope attribution. */
static int s_jit_mmio_fast_dispatch = -1;
static bool jit_mmio_fast_dispatch_enabled(void)
{
	if (__builtin_expect(s_jit_mmio_fast_dispatch < 0, 0)) {
		const char *e = getenv("NS_JIT_MMIO_FAST_DISPATCH");
		const bool from_env = (e && *e);
		s_jit_mmio_fast_dispatch = (!from_env || strcmp(e, "0") != 0) ? 1 : 0;
		fprintf(stderr, "[MMIO-DISPATCH] fast=%d (NS_JIT_MMIO_FAST_DISPATCH, #3493; %s)\n",
		        s_jit_mmio_fast_dispatch, from_env ? "env" : "default");
	}
	return s_jit_mmio_fast_dispatch != 0;
}

/* The C dispatcher the thunk BLRs into. Runs on the CPU/emul thread (no §2g
 * constraints — stdio/abort are fine).
 *   frame[0..28] == x0..x28 (the thunk banked them); x18 banked for slot
 *   regularity. The thunk passes x0 = frame base, x1 = site address (x30-4). */
extern "C" void ppc_jit_mmio_thunk_dispatch(uint64_t *frame, uint32_t *site)
{
	// Active policy cannot publish any raw memory/MMIO site. Lifecycle must
	// flush pre-policy sites; a surviving site is a fatal missed barrier, never
	// permission to replay by EA or guess original PPC semantics from A64.
	if (__builtin_expect(ns_core99_native_engine_active(), 0)) {
		fprintf(stderr, "[CORE99-NATIVE-GUARD] FATAL stale MMIO backpatch\n");
		abort();
	}
	/* Steady-state direct-guarded fast path (16-bit ATA Data and 32-bit ATI
	 * BAR2): avoids redundant policy-getter branches, A64MemAccess struct copy,
	 * mmio_site_direct_match out-params, and cross-TU A64MMIOThunkLoadValue /
	 * A64SwapForWidth calls. Any miss falls through below without mutating any
	 * counter. */
	if (__builtin_expect(jit_mmio_fast_dispatch_enabled() &&
	                     mmio_site_id_mode == 1 && mmio_site_direct_mode == 1 &&
	                     mmio_site_census_mode == 0, 1)) {
		const unsigned slot = mmio_site_id_slot(site);
		const unsigned hint = mmio_site_id_hint[slot];
		if (__builtin_expect(hint != 0 && hint - 1 < (unsigned)n_mmio_sites &&
		                     mmio_sites[hint - 1].site == site, 1)) {
			const unsigned idx = hint - 1;
			struct mmio_site_entry *const entry = &mmio_sites[idx];
			struct mmio_site_direct_entry *const direct = &mmio_site_direct[idx];
			const A64MemAccess &acc = direct->acc;
			const uint32_t gaddr = (uint32_t)frame[acc.rm];
			if (__builtin_expect(direct->armed &&
			                     (uint32_t)(gaddr - direct->expected_addr) <= direct->match_limit &&
			                     (acc.size_log2 == 1 || acc.size_log2 == 2) &&
			                     direct->registry_generation == MMIOBusRegistryGenerationFast(), 1)) {
				mmio_site_id_lookups++;
				mmio_site_id_hits++;
				direct->hits++;
				/* Only push/pop thread-local access PC on the direct fast path
				 * when a PC consumer (trace/ring/selftest) is armed; 8-bit ATA
				 * Status and 32-bit OpenPIC never arm direct and always take
				 * the generic routes below. */
				MMIOAccessPCState pc_saved;
				const bool push_pc = __builtin_expect(
					__atomic_load_n(&ns_device_access_pc_16b_consumers, __ATOMIC_RELAXED) != 0, 0);
				if (push_pc) {
					const uint32_t access_pc =
						(entry->guest_pc_status == MMIO_SITE_PC_EXACT) ? entry->guest_pc : 0u;
					const char *const access_kind =
						(entry->guest_pc_status == MMIO_SITE_PC_EXACT) ? "direct" :
						(entry->guest_pc_status == MMIO_SITE_PC_AMBIGUOUS) ? "ambiguous" : "unmapped";
					ns_device_access_pc_push(access_pc, access_kind, &pc_saved);
				}
				if (acc.size_log2 == 2) {
					if (acc.is_load) {
						const uint32_t arch = (uint32_t)MMIOBusReadResolved(
							direct->region_index, direct->registry_generation, gaddr, 4u);
						if (acc.rt != 31)
							frame[acc.rt] = (entry->mode == MMIO_PATCH_MODE_RAW_LOAD)
								? (uint64_t)__builtin_bswap32(arch) : (uint64_t)arch;
					} else {
						const uint32_t raw = (acc.rt == 31) ? 0u : (uint32_t)frame[acc.rt];
						MMIOBusWriteResolved(
							direct->region_index, direct->registry_generation, gaddr, 4u,
							(uint64_t)__builtin_bswap32(raw));
					}
				} else {
					if (acc.is_load) {
						const uint16_t arch = (uint16_t)MMIOBusReadResolved(
							direct->region_index, direct->registry_generation, gaddr, 2u);
						if (acc.rt != 31)
							frame[acc.rt] = (entry->mode == MMIO_PATCH_MODE_RAW_LOAD)
								? (uint64_t)__builtin_bswap16(arch) : (uint64_t)arch;
					} else {
						const uint16_t raw = (acc.rt == 31) ? 0u : (uint16_t)frame[acc.rt];
						MMIOBusWriteResolved(
							direct->region_index, direct->registry_generation, gaddr, 2u,
							(uint64_t)__builtin_bswap16(raw));
					}
				}
				if (push_pc)
					ns_device_access_pc_pop(&pc_saved);
				return;
			}
		}
	}
	struct mmio_site_entry *entry = mmio_site_find_dispatch(site);   /* #3242 */
	const uint32_t orig = entry ? entry->orig_insn : 0;
	A64MemAccess acc;
	if (!orig) {
		fprintf(stderr, "PPC-JIT-A64: MMIO thunk at unpatched site %p\n", (void *)site);
		abort();
	}
	if (mmio_site_direct_enabled())
		acc = mmio_site_direct[entry - mmio_sites].acc;
	else if (!A64DecodeMMIOAccess(orig, &acc)) {
		fprintf(stderr, "PPC-JIT-A64: MMIO thunk decode failed at site %p\n", (void *)site);
		abort();
	}
	uint32_t gaddr = (uint32_t)frame[acc.rm];          /* EA reg (rm) holds the guest address */
	unsigned bytes = 1u << acc.size_log2;
	/* The census is an exact observer, including accesses that the graduated
	 * direct path consumes. Record before specialization only when explicitly
	 * armed; otherwise this lookup would put diagnostic work back on the hot path. */
	const bool census_enabled = mmio_site_census_enabled();
	bool in_trap_range = census_enabled ? MMIOBusInRange(gaddr) : false;
	if (census_enabled)
		mmio_site_census_note(entry, gaddr, in_trap_range);
	int resolved_region = -1;
	uint64_t resolved_generation = 0;
	const bool direct_match =
		mmio_site_direct_match(entry, gaddr, bytes, &resolved_region,
		                       &resolved_generation);
	if (direct_match) {
		const uint32_t access_pc =
			(entry->guest_pc_status == MMIO_SITE_PC_EXACT) ? entry->guest_pc : 0u;
		const char *const access_kind =
			(entry->guest_pc_status == MMIO_SITE_PC_EXACT) ? "direct" :
			(entry->guest_pc_status == MMIO_SITE_PC_AMBIGUOUS) ? "ambiguous" : "unmapped";
		MMIOAccessPCScope pc_scope(access_pc, access_kind);
		if (acc.is_load) {
			uint64_t arch = MMIOBusReadResolved(
				resolved_region, resolved_generation, gaddr, bytes);
			if (acc.rt != 31)
				frame[acc.rt] = A64MMIOThunkLoadValue(arch, acc.size_log2, entry->mode);
		} else {
			uint64_t raw = (acc.rt == 31) ? 0 : frame[acc.rt];
			uint64_t arch = (acc.size_log2 == 0) ? (raw & 0xFF)
			                                     : A64SwapForWidth(raw, acc.size_log2);
			MMIOBusWriteResolved(
				resolved_region, resolved_generation, gaddr, bytes, arch);
		}
		return;
	}
	if (!census_enabled)
		in_trap_range = MMIOBusInRange(gaddr);
	if (!in_trap_range) {
		/* Backpatched sites are SHARED code: another guest path re-executes the
		 * same host instruction with a non-device base register (M6a: the 68k
		 * world re-runs NK blocks with low-memory pointers). Replay the original
		 * access raw against guest memory instead of dispatching to the bus
		 * (whose lookup_or_die would abort on an unregistered address).
		 * The decoded base register is part of the original access.  In ordinary
		 * blocks it is x10 selected by emit_shadow_base(); replaying against a
		 * compile-time NATMEM constant would silently bypass an active DR shadow. */
		mmio_thunk_nonmmio++;
		if (mmio_thunk_nonmmio == 1)
			fprintf(stderr, "[MMIO] backpatch thunk: non-MMIO EA fallback engaged (first: 0x%08x) - raw access path\n",
			        gaddr);
		if (acc.rn >= 29)
			abort();
		mmio_thunk_raw_access(frame, &acc,
		        (uint8_t *)(uintptr_t)frame[acc.rn]);
		/* mmio_thunk_raw_access assembles a load big-endian (the post-REV value
		 * a NOP_SWAP site expects).  A RAW_LOAD site kept its next word, so it
		 * must get the LDR's own little-endian image: the original instruction
		 * exactly, which is what a guard miss has to reproduce (#3174). */
		if (acc.is_load && acc.rt != 31)
			frame[acc.rt] = A64MMIOThunkLoadValue(frame[acc.rt], acc.size_log2,
			                                      entry->mode);
		return;
	}
	{
		const uint32_t access_pc =
			(entry->guest_pc_status == MMIO_SITE_PC_EXACT) ? entry->guest_pc : 0u;
		const char *const access_kind =
			(entry->guest_pc_status == MMIO_SITE_PC_EXACT) ? "thunk" :
			(entry->guest_pc_status == MMIO_SITE_PC_AMBIGUOUS) ? "ambiguous" : "unmapped";
		MMIOAccessPCScope pc_scope(access_pc, access_kind);
		if (acc.is_load) {
			uint64_t arch = MMIOBusRead(gaddr, bytes);
			/* NOP_SWAP: the paired REV was NOPed, deliver the ARCHITECTURAL value;
			 * RAW_LOAD (lwbrx/lhbrx shape, #3174): no REV follows, deliver the raw
			 * image the LDR would have loaded.  Either way zero-extended to the access
			 * width exactly as the real LDRB/LDRH/LDR{w} would (hot/cold parity: the
			 * cold path's A64SwapForWidth also truncates and injects the raw image). */
			if (acc.rt != 31)
				frame[acc.rt] = A64MMIOThunkLoadValue(arch, acc.size_log2, entry->mode);
		} else {
			uint64_t raw = (acc.rt == 31) ? 0 : frame[acc.rt];
			/* width>1: the JIT's REV still runs before the BL, so frame[rt] is raw BE */
			uint64_t arch = (acc.size_log2 == 0) ? (raw & 0xFF)
			                                     : A64SwapForWidth(raw, acc.size_log2);
			MMIOBusWrite(gaddr, bytes, arch);
		}
	}
}

/* ---- Verified AArch64 encoder helpers (ported from thunk_ref.c §1) ----
 * Each returns the 32-bit word; sp == reg 31 in the load/store base position.
 * The asserts are the cheap insurance the plan asked for; keep them. */
static uint32_t mmio_stp_x(int rt, int rt2, int imm_bytes) {   /* STP Xt,Xt2,[sp,#imm] */
	assert(imm_bytes % 8 == 0); int imm7 = imm_bytes / 8;
	assert(imm7 >= -64 && imm7 <= 63);
	return 0xA9000000u | ((uint32_t)(imm7 & 0x7F) << 15) | ((uint32_t)rt2 << 10)
	     | (31u << 5) | (uint32_t)rt;
}
static uint32_t mmio_ldp_x(int rt, int rt2, int imm_bytes) {   /* LDP Xt,Xt2,[sp,#imm] */
	assert(imm_bytes % 8 == 0); int imm7 = imm_bytes / 8;
	assert(imm7 >= -64 && imm7 <= 63);
	return 0xA9400000u | ((uint32_t)(imm7 & 0x7F) << 15) | ((uint32_t)rt2 << 10)
	     | (31u << 5) | (uint32_t)rt;
}
static uint32_t mmio_str_x_imm(int rt, int imm_bytes) {        /* STR Xt,[sp,#imm] */
	assert(imm_bytes % 8 == 0 && imm_bytes >= 0);
	uint32_t imm12 = (uint32_t)(imm_bytes / 8); assert(imm12 < 4096);
	return 0xF9000000u | (imm12 << 10) | (31u << 5) | (uint32_t)rt;
}
static uint32_t mmio_ldr_x_imm(int rt, int imm_bytes) {        /* LDR Xt,[sp,#imm] */
	assert(imm_bytes % 8 == 0 && imm_bytes >= 0);
	uint32_t imm12 = (uint32_t)(imm_bytes / 8); assert(imm12 < 4096);
	return 0xF9400000u | (imm12 << 10) | (31u << 5) | (uint32_t)rt;
}
static uint32_t mmio_stp_q(int qt, int qt2, int imm_bytes) {   /* STP Qt,Qt2,[sp,#imm] */
	assert(imm_bytes % 16 == 0); int imm7 = imm_bytes / 16;
	assert(imm7 >= -64 && imm7 <= 63);
	return 0xAD000000u | ((uint32_t)(imm7 & 0x7F) << 15) | ((uint32_t)qt2 << 10)
	     | (31u << 5) | (uint32_t)qt;
}
static uint32_t mmio_ldp_q(int qt, int qt2, int imm_bytes) {   /* LDP Qt,Qt2,[sp,#imm] */
	assert(imm_bytes % 16 == 0); int imm7 = imm_bytes / 16;
	assert(imm7 >= -64 && imm7 <= 63);
	return 0xAD400000u | ((uint32_t)(imm7 & 0x7F) << 15) | ((uint32_t)qt2 << 10)
	     | (31u << 5) | (uint32_t)qt;
}
static uint32_t mmio_sub_sp_imm(int imm) {                     /* SUB sp,sp,#imm12 */
	assert(imm >= 0 && imm < 4096);
	return 0xD1000000u | ((uint32_t)imm << 10) | (31u << 5) | 31u;
}
static uint32_t mmio_add_sp_imm(int imm) {                     /* ADD sp,sp,#imm12 */
	assert(imm >= 0 && imm < 4096);
	return 0x91000000u | ((uint32_t)imm << 10) | (31u << 5) | 31u;
}

/* NZCV & FPSR preservation encodings (clang/objdump verified):
 *   `mrs x9, nzcv` -> 0xD53B4209 ; `msr nzcv, x9` -> 0xD51B4209
 *   `mrs x9, fpsr` -> 0xD53B4429 ; `msr fpsr, x9` -> 0xD51B4429 */
#define MMIO_MRS_X9_NZCV  0xD53B4209u
#define MMIO_MSR_NZCV_X9  0xD51B4209u
#define MMIO_MRS_X9_FPSR  0xD53B4429u
#define MMIO_MSR_FPSR_X9  0xD51B4429u

#define MMIO_FRAME_SUB_LEGACY  768 /* 16-multiple; 256 GPR+NZCV+FPSR + 32*16 Q = 768 (+16 fp/lr = 784) */
#define MMIO_FRAME_SUB_SLIM    640 /* 16-multiple; 256 GPR+NZCV+FPSR + 24*16 Q = 640 (+16 fp/lr = 656) */
#define MMIO_QBASE             256 /* Q region; slots 232 (NZCV) and 240 (FPSR) sit before Q */
#define MMIO_NZCV_SLOT         232
#define MMIO_FPSR_SLOT         240

/* #3493 Wave 10 Track 2 (widened for 24-reg unified FP/VR RA V8..V31 + FPSR):
 * slim MMIO thunk saving/restoring live full 128-bit q8..q31 (12 STP + 12 LDP,
 * 640 B frame; AAPCS64 preserves only low 64-bit d8..d15, not upper 64 bits of
 * q8..q15) instead of all 32 Q registers (q0..q31, 768 B frame). Audited safe:
 * A64DecodeMMIOAccess() matches only scalar GPR loads/stores; FP/VR RA allocates
 * v8..v31; v0..v7 are single-instruction ALU scratch (never live across scalar
 * memory ops). Default ON (=1); =0 restores legacy full 32-Q-reg bank. */
static int s_jit_mmio_slim_thunk = -1;
static bool jit_mmio_slim_thunk_enabled(void)
{
	if (__builtin_expect(s_jit_mmio_slim_thunk < 0, 0)) {
		const char *e = getenv("NS_JIT_MMIO_SLIM_THUNK");
		const bool from_env = (e && *e);
		s_jit_mmio_slim_thunk = (!from_env || strcmp(e, "0") != 0) ? 1 : 0;
		fprintf(stderr, "[MMIO-THUNK] slim=%d frame=%d qregs=%d (NS_JIT_MMIO_SLIM_THUNK, #3493; %s)\n",
		        s_jit_mmio_slim_thunk,
		        s_jit_mmio_slim_thunk ? MMIO_FRAME_SUB_SLIM : MMIO_FRAME_SUB_LEGACY,
		        s_jit_mmio_slim_thunk ? 24 : 32,
		        from_env ? "env" : "default");
	}
	return s_jit_mmio_slim_thunk != 0;
}

/* Emit the generic thunk at the current cache write pointer. Called once at init
 * AND re-called by ppc_jit_aarch64_flush (the flush resets jit_cache_wp to base,
 * which would otherwise let the next compiled block overwrite the thunk in place
 * while mmio_thunk_entry still points there). Reserving the thunk at cache start
 * keeps every later patch site within BL ±128 MB range. */
static uint32_t *lay_mmio_thunk(JitCompilerState &jit)
{
	const bool slim = jit_mmio_slim_thunk_enabled();
	const int frame_sub = slim ? MMIO_FRAME_SUB_SLIM : MMIO_FRAME_SUB_LEGACY;
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;          /* (rev 2 C3) emit32 writes through jit_code_ptr */
	uint32_t *const entry = jit.emit.code_ptr;
	/* prologue: push fp/lr (16 B), then SUB the 368-byte (slim) or 624-byte (legacy) frame */
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);   /* stp x29,x30,[sp,#-16]!  = 0xA9BF7BFD */
	emit32(jit, mmio_sub_sp_imm(frame_sub));
	/* bank x0..x27 (14 STP pairs) + x28 (single STR) */
	for (int r = 0; r < 28; r += 2) emit32(jit, mmio_stp_x(r, r + 1, r * 8));
	emit32(jit, mmio_str_x_imm(28, 224));
	/* bank q8..q31 (slim: live 24-reg FP+VR RA slots) or q0..q31 (legacy rollback) */
	int qoff = MMIO_QBASE;
	if (slim) {
		for (int q = 8; q < 32; q += 2, qoff += 32) emit32(jit, mmio_stp_q(q, q + 1, qoff));
	} else {
		for (int q = 0; q < 8; q += 2, qoff += 32)  emit32(jit, mmio_stp_q(q, q + 1, qoff));
		for (int q = 8; q < 32; q += 2, qoff += 32) emit32(jit, mmio_stp_q(q, q + 1, qoff));
	}
	/* args: x0 = frame base (= sp), x1 = site = x30 - 4 */
	emit32(jit, 0x910003E0u);                  /* mov x0, sp  (ADD x0,sp,#0; the ORR-MOV form = XZR) */
	emit32(jit, 0xD10013C1u);                  /* sub x1, x30, #4 */
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&ppc_jit_mmio_thunk_dispatch);
	/* NZCV save/restore across the call. The plan body's "hold flags in x9 across
	 * the BLR" is WRONG: x9 is caller-saved, the dispatcher may clobber it. Spill
	 * the flags to the frame's 8-byte pad (offset 232) — that slot is ours and sits
	 * above the dispatcher's frame, so it survives the call. */
	emit32(jit, MMIO_MRS_X9_NZCV);             /* mrs x9, nzcv */
	emit32(jit, mmio_str_x_imm(9, MMIO_NZCV_SLOT));
	emit32(jit, MMIO_MRS_X9_FPSR);             /* mrs x9, fpsr (preserve FPSR.QC) */
	emit32(jit, mmio_str_x_imm(9, MMIO_FPSR_SLOT));
	a64_blr(jit.emit, 16);                          /* blr x16  = 0xD63F0200 */
	emit32(jit, mmio_ldr_x_imm(9, MMIO_FPSR_SLOT));
	emit32(jit, MMIO_MSR_FPSR_X9);             /* msr fpsr, x9 */
	emit32(jit, mmio_ldr_x_imm(9, MMIO_NZCV_SLOT));
	emit32(jit, MMIO_MSR_NZCV_X9);             /* msr nzcv, x9 */
	/* restore — exact mirror of the save (offsets identical) */
	for (int r = 0; r < 28; r += 2) emit32(jit, mmio_ldp_x(r, r + 1, r * 8));
	emit32(jit, mmio_ldr_x_imm(28, 224));
	qoff = MMIO_QBASE;
	if (slim) {
		for (int q = 8; q < 32; q += 2, qoff += 32) emit32(jit, mmio_ldp_q(q, q + 1, qoff));
	} else {
		for (int q = 0; q < 8; q += 2, qoff += 32)  emit32(jit, mmio_ldp_q(q, q + 1, qoff));
		for (int q = 8; q < 32; q += 2, qoff += 32) emit32(jit, mmio_ldp_q(q, q + 1, qoff));
	}
	emit32(jit, mmio_add_sp_imm(frame_sub));
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);   /* ldp x29,x30,[sp],#16 = 0xA8C17BFD */
	a64_ret(jit.emit);
	jit_cache_wp = jit.emit.code_ptr;          /* (rev 2 C3) publish the advanced write pointer */
	size_t thunk_bytes = (jit.emit.code_ptr - entry) * 4;
	mmio_thunk_bytes = thunk_bytes;
	guest_probe_note_stub(entry, jit.emit.code_ptr, 0xFFFFFF01u);
	jit_cache_flush(entry, thunk_bytes);
	jit_cache_end_write(entry, thunk_bytes);
	return entry;
}

/* The base copy: laid at cache start at init and after every full reset. */
void emit_mmio_thunk(JitCompilerState &jit)
{
	mmio_thunk_entry = lay_mmio_thunk(jit);
	mmio_thunks[0] = mmio_thunk_entry;
	n_mmio_thunks = 1;
}

bool mmio_patch_reach_enabled(void)
{
	if (mmio_patch_reach < 0) {
		/* Default on; literal 0 restores the pre-#3174 behaviour as a rollback
		 * and matched control: one thunk at cache start, a 256-site registry,
		 * and the never-cleared refuse-when-full fault table. */
		const char *e = getenv("NS_JIT_MMIO_PATCH_REACH");
		mmio_patch_reach = (e && strcmp(e, "0") == 0) ? 0 : 1;
		MMIOMachFaultSetSitePolicy(mmio_patch_reach != 0);
		fprintf(stderr, "[MMIO-SITE-PATCH] policy=%s stride_mib=%zu site_capacity=%d%s\n",
		        mmio_patch_reach ? "reach" : "legacy", MMIO_THUNK_STRIDE >> 20,
		        mmio_patch_reach ? MMIO_SITE_MAX : MMIO_SITE_LEGACY_MAX,
		        mmio_patch_reach ? " (default; NS_JIT_MMIO_PATCH_REACH=0 restores legacy)"
		                         : " (NS_JIT_MMIO_PATCH_REACH=0)");
	}
	return mmio_patch_reach != 0;
}

/* #3174: patch width>1 loads that are not followed by their paired REV (the
 * lwbrx/lhbrx shape; on Mac OS 9.2.2 the NanoKernel's OpenPIC interrupt-
 * acknowledge read, ~806k faults per install) as MMIO_PATCH_MODE_RAW_LOAD.
 * Default on; literal 0 restores the pre-change refusal (swap_contract=) as a
 * rollback and matched control.  Latched with the reach policy at JIT init. */
bool mmio_patch_raw_load_enabled(void)
{
	if (mmio_patch_raw_load < 0) {
		const char *e = getenv("NS_JIT_MMIO_PATCH_RAW_LOAD");
		mmio_patch_raw_load = (e && strcmp(e, "0") == 0) ? 0 : 1;
		MMIOMachFaultSetRawLoadPolicy(mmio_patch_raw_load != 0);
		const char *c = getenv("NS_JIT_MMIO_REFUSAL_CENSUS");
		const bool census = c && strcmp(c, "1") == 0;
		MMIOMachFaultSetRefusalCensus(census);
		fprintf(stderr, "[MMIO-SITE-PATCH] raw_load=%s%s%s\n",
		        mmio_patch_raw_load ? "on" : "off",
		        mmio_patch_raw_load ? " (default; NS_JIT_MMIO_PATCH_RAW_LOAD=0 refuses)"
		                            : " (NS_JIT_MMIO_PATCH_RAW_LOAD=0)",
		        census ? " refusal_census=armed" : "");
	}
	return mmio_patch_raw_load != 0;
}

static int mmio_site_capacity(void)
{
	return mmio_patch_reach_enabled() ? MMIO_SITE_MAX : MMIO_SITE_LEGACY_MAX;
}

/* Called by both compilers BEFORE they open a write region and before their
 * capacity check, so a copy is only ever laid between blocks.  `reserve` is the
 * compile reserve: if laying a copy would leave less than that, the compile is
 * about to rewind the cache anyway (which re-lays the base copy), so skip. */
void mmio_thunk_ensure_near(JitCompilerState &jit, size_t reserve)
{
	if (!mmio_thunk_entry || !mmio_patch_reach_enabled() || n_mmio_thunks <= 0)
		return;
	jit_cache_skip_stub_island(mmio_thunk_bytes + reserve);
	const uint8_t *wp = (const uint8_t *)jit_cache_wp;
	const uint8_t *last = (const uint8_t *)mmio_thunks[n_mmio_thunks - 1];
	if (wp < last || (size_t)(wp - last) < MMIO_THUNK_STRIDE)
		return;
	if (n_mmio_thunks >= MMIO_THUNK_MAX ||
	    (size_t)((const uint8_t *)jit_cache_end - wp) < mmio_thunk_bytes + reserve)
		return;
	mmio_thunks[n_mmio_thunks++] = lay_mmio_thunk(jit);
	mmio_thunks_laid++;
}

extern "C" void ppc_jit_mmio_patch_stats(uint64_t *thunks_laid, uint64_t *far_patches,
                                         unsigned *sites_live, unsigned *site_capacity)
{
	if (thunks_laid) *thunks_laid = mmio_thunks_laid;
	if (far_patches) *far_patches = mmio_far_patches;
	if (sites_live) *sites_live = (unsigned)n_mmio_sites;
	if (site_capacity) *site_capacity = (unsigned)mmio_site_capacity();
}

extern "C" void ppc_jit_mmio_refusal_overlap_stats(uint64_t *multi,
                                                   uint64_t per_reason[MMIO_PATCH_REFUSED_COUNT])
{
	if (multi) *multi = mmio_refusal_multi;
	if (per_reason) memcpy(per_reason, mmio_refusal_any, sizeof mmio_refusal_any);
}

extern "C" uint64_t ppc_jit_mmio_code_generation(void)
{
	/* Read on the Mach handler thread while the emulation thread (the only
	 * writer, in jit_cache_full_reset / metadata rollover) is suspended. */
	return __atomic_load_n(&jit_cache_flushes, __ATOMIC_ACQUIRE);
}

/* Backpatch a hot fault site (called on the Mach handler thread — §2g-safe by
 * construction: the only thread that EXECUTES JIT code is the emul thread, and it
 * is Mach-suspended at exactly this site while we patch; pthread_jit_write_protect_np
 * is per-thread; after sys_icache_invalidate the resumed thread re-fetches the BL).
 *
 * (rev 2 N1) Single-instruction patch only: stores always select
 * MMIO_PATCH_MODE_SINGLE (a64_mmio_decode.h), replacing STR -> BL lay_mmio_thunk
 * in place so CBZ skip-store offsets in stwcx. remain exact. lay_mmio_thunk
 * saves/restores x0..x28 (including RTMP2/W2), NZCV, FPSR, and SIMD state,
 * never takes emit_inline_interp_call, and returns to site + 4 — the exact
 * stwcx. post-store join where reserve_valid is cleared and CR0 is built from W2.
 * Never change the patched insn count or clobber x2 across the thunk. lwarx/stwcx.
 * sites lose reservation semantics if patched — acceptable (no S3 device-space
 * consumer uses atomics; the cold fault path has the same property). */
extern "C" bool ppc_jit_backpatch_mmio(uint32_t *site, const A64MemAccess *acc, int *refusal,
                                       int *mode_out)
{
	int ignored, ignored_mode;
	if (!refusal) refusal = &ignored;
	if (!mode_out) mode_out = &ignored_mode;
	*refusal = MMIO_PATCH_REFUSED_NONE;
	*mode_out = MMIO_PATCH_MODE_NONE;
	/* Evaluate all refusal predicates instead of short-circuiting on the first
	 * failure (#3209/#3221): every applicable reason is counted in
	 * mmio_refusal_any[] and multi-reason faults bump mmio_refusal_multi so
	 * fixed primary precedence cannot silently undercount a later bucket such
	 * as swap_contract=.  The primary *refusal keeps the mutually-exclusive
	 * [MMIO-SITE-PATCH] partition exact. */
	unsigned reasons = 0;
	const bool has_thunk = mmio_thunk_entry != NULL && n_mmio_thunks > 0;
	if (!has_thunk)
		reasons |= 1u << MMIO_PATCH_REFUSED_NO_THUNK;
	if (n_mmio_sites >= mmio_site_capacity())
		reasons |= 1u << MMIO_PATCH_REFUSED_REGISTRY_FULL;
	/* Nearest laid copy within BL range (+-128 MiB).  Under legacy only the base
	 * copy exists, which is exactly the pre-#3174 check. */
	int64_t off = 0;
	int chosen = -1;
	if (has_thunk && site) {
		for (int i = 0; i < n_mmio_thunks; i++) {
			const int64_t d = (int64_t)((uint8_t *)mmio_thunks[i] - (uint8_t *)site);
			if (d < -(1 << 27) || d >= (1 << 27)) continue;
			if (chosen < 0 || (d < 0 ? -d : d) < (off < 0 ? -off : off)) {
				chosen = i;
				off = d;
			}
		}
		if (chosen < 0)
			reasons |= 1u << MMIO_PATCH_REFUSED_OUT_OF_RANGE;
	}
	/* Width>1 load: NOP_SWAP when site[1] is its paired REV (BL + NOP; thunk
	 * delivers the architectural value), RAW_LOAD when it is not (BL only; thunk
	 * delivers the LDR's own raw image and site[1] still runs), or refused
	 * swap_contract under NS_JIT_MMIO_PATCH_RAW_LOAD=0.  See MMIOPatchMode. */
	int mode_refusal = MMIO_PATCH_REFUSED_NONE;
	int mode = MMIO_PATCH_MODE_NONE;
	if (site && acc) {
		mode = A64MMIOPatchModeFor(acc, site[1], mmio_patch_raw_load_enabled(), &mode_refusal);
		if (mode == MMIO_PATCH_MODE_NONE) {
			if (mode_refusal <= MMIO_PATCH_REFUSED_NONE || mode_refusal >= MMIO_PATCH_REFUSED_COUNT)
				mode_refusal = MMIO_PATCH_REFUSED_SWAP_CONTRACT;
			reasons |= 1u << mode_refusal;
		}
	} else if (reasons == 0) {
		mode_refusal = MMIO_PATCH_REFUSED_UNAVAILABLE;
		reasons |= 1u << MMIO_PATCH_REFUSED_UNAVAILABLE;
	}
	if (reasons != 0) {
		for (int r = MMIO_PATCH_REFUSED_UNAVAILABLE; r < MMIO_PATCH_REFUSED_COUNT; r++) {
			if (reasons & (1u << r))
				mmio_refusal_any[r]++;
		}
		if ((reasons & (reasons - 1u)) != 0)
			mmio_refusal_multi++;
		if (reasons & (1u << MMIO_PATCH_REFUSED_NO_THUNK))
			*refusal = MMIO_PATCH_REFUSED_NO_THUNK;
		else if (reasons & (1u << MMIO_PATCH_REFUSED_REGISTRY_FULL))
			*refusal = MMIO_PATCH_REFUSED_REGISTRY_FULL;
		else if (reasons & (1u << MMIO_PATCH_REFUSED_OUT_OF_RANGE))
			*refusal = MMIO_PATCH_REFUSED_OUT_OF_RANGE;
		else
			*refusal = mode_refusal;
		return false;                                            /* stay cold */
	}
	uint32_t bl = 0x94000000u | (uint32_t)((off >> 2) & 0x3FFFFFFu);
	const bool nop_rev = mode == MMIO_PATCH_MODE_NOP_SWAP;
	if (chosen > 0)
		mmio_far_patches++;
	int insert_at = n_mmio_sites;
	if (mmio_site_binary_search_enabled()) {
		const uintptr_t needle = (uintptr_t)site;
		/* The site pointer is the identity shared by all parallel metadata. Move
		 * census/direct state with it so sorting cannot attach learned behavior
		 * to a different generated instruction. */
		while (insert_at > 0 &&
		       (uintptr_t)mmio_sites[insert_at - 1].site > needle) {
			mmio_sites[insert_at] = mmio_sites[insert_at - 1];
			if (mmio_site_census_enabled())
				mmio_site_census[insert_at] = mmio_site_census[insert_at - 1];
			if (mmio_site_direct_enabled())
				mmio_site_direct[insert_at] = mmio_site_direct[insert_at - 1];
			insert_at--;
		}
	}
	mmio_sites[insert_at].site = site;
	mmio_sites[insert_at].orig_insn = *site;
	mmio_sites[insert_at].mode = mode;
	{
		uint32_t gpc = 0;
		const int st = ppc_jit_mmio_site_guest_pc((const void *)site, &gpc);
		mmio_sites[insert_at].guest_pc = (st == MMIO_SITE_PC_EXACT) ? gpc : 0u;
		mmio_sites[insert_at].guest_pc_status = (uint8_t)st;
	}
	if (mmio_site_census_enabled())
		memset(&mmio_site_census[insert_at], 0, sizeof(mmio_site_census[insert_at]));
	if (mmio_site_direct_enabled()) {
		memset(&mmio_site_direct[insert_at], 0, sizeof(mmio_site_direct[insert_at]));
		mmio_site_direct[insert_at].acc = *acc;
		mmio_site_direct[insert_at].region_index = -1;
	}
	__atomic_add_fetch(&n_mmio_sites, 1, __ATOMIC_RELEASE);     /* dispatch scans <= n */
	jit_cache_begin_write();        /* pthread_jit_write_protect_np is PER-THREAD: ok here */
	site[0] = bl;
	if (nop_rev) site[1] = 0xD503201Fu;                         /* NOP the paired REV */
	size_t patch_bytes = nop_rev ? 8 : 4;
	jit_cache_flush(site, patch_bytes);                         /* Linux manual cache maintenance */
	jit_cache_end_write(site, patch_bytes);                     /* Darwin W^X + cache maintenance */
	*mode_out = mode;
	return true;
}

/* Standalone self-test: emit real callable blocks containing the production JIT
 * memory forms, backpatch them, and assert architectural values. The vector lane
 * extends the original scalar test through the exact four-word LVX/STVX emitters,
 * including sequential EAs, per-word byte order, direct architectural VR
 * writeback, and caller-saved-thunk survival. Env-gated and exit()s with verdict. */
static const uint32_t mmio_selftest_vload = 0xF3050100u;
static const uint32_t mmio_selftest_vstore = 0xF3050200u;
static const uint32_t mmio_selftest_words[4] = {
	0x01234567u, 0x89ABCDEFu, 0x10325476u, 0x98BADCFEu
};
static uint32_t mmio_selftest_read_addr[4], mmio_selftest_write_addr[4];
static uint32_t mmio_selftest_write_value[4];
static unsigned mmio_selftest_reads, mmio_selftest_writes;

/* Scalar (non-vector) reads/writes: #3174 far and byte-reversed lanes. */
static uint32_t mmio_selftest_scalar_addr, mmio_selftest_scalar_read_addr;
static unsigned mmio_selftest_scalar_bytes, mmio_selftest_scalar_writes;
static unsigned mmio_selftest_scalar_read_bytes, mmio_selftest_scalar_reads;
static uint64_t mmio_selftest_scalar_value;
/* #3161 access-time guest PC observed inside selftest device callbacks. */
static uint32_t mmio_selftest_read_pc, mmio_selftest_write_pc;
static const char *mmio_selftest_read_pc_kind, *mmio_selftest_write_pc_kind;

uint64_t mmio_selftest_read(void *, uint32_t addr, unsigned bytes)
{
	mmio_selftest_read_pc = ns_device_access_guest_pc(&mmio_selftest_read_pc_kind);
	if (bytes == 4 && addr >= mmio_selftest_vload &&
	    addr < mmio_selftest_vload + 16 && ((addr - mmio_selftest_vload) & 3) == 0) {
		unsigned lane = (addr - mmio_selftest_vload) / 4;
		if (mmio_selftest_reads < 4)
			mmio_selftest_read_addr[mmio_selftest_reads] = addr;
		mmio_selftest_reads++;
		return mmio_selftest_words[lane];
	}
	mmio_selftest_scalar_read_addr = addr;
	mmio_selftest_scalar_read_bytes = bytes;
	mmio_selftest_scalar_reads++;
	return 0xCAFEBABEu;   /* asymmetric bytes: a swapped result cannot pass for it */
}

void mmio_selftest_write(void *, uint32_t addr, unsigned bytes, uint64_t value)
{
	mmio_selftest_write_pc = ns_device_access_guest_pc(&mmio_selftest_write_pc_kind);
	if (bytes != 4 || addr < mmio_selftest_vstore || addr >= mmio_selftest_vstore + 16) {
		/* scalar far-lane and byte-reversed-lane stores (#3174); vector lanes are
		 * 4-byte stores inside [vstore, vstore+16) */
		mmio_selftest_scalar_addr = addr;
		mmio_selftest_scalar_bytes = bytes;
		mmio_selftest_scalar_value = value;
		mmio_selftest_scalar_writes++;
		return;
	}
	if (bytes == 4 && mmio_selftest_writes < 4) {
		mmio_selftest_write_addr[mmio_selftest_writes] = addr;
		mmio_selftest_write_value[mmio_selftest_writes] = (uint32_t)value;
	}
	mmio_selftest_writes++;
}

/* #3174 byte-reversed lane.  The JIT emits lwbrx/lhbrx as a bare LDR/LDRH with
 * no REV after it, and stwbrx/sthbrx as a bare STR/STRH with no REV before it.
 * These blocks reproduce those shapes (the load's next word is a register MOV,
 * as lwbrx's `mov hD, RTMP1`), patch them, and require that each patched site
 * delivers exactly what the unpatched instruction delivers:
 *   - device hit: one device access at the right address and width; a load
 *     returns the device value byte-reversed (what the LDR of big-endian device
 *     bytes yields); a store hands the device the byte-reversed register;
 *   - direct-guard hit and miss (the 2-byte shape at the dev-ata base) and the
 *     generic bus path (4-byte);
 *   - guard miss to RAM: the value/bytes the same block produced BEFORE it was
 *     patched, measured on real hardware, with no device access;
 * plus an in-band negative control: the same site with the pre-#3174 value
 * convention (architectural delivery while the next word still runs) must be
 * caught as a wrong-endian result.  Under NS_JIT_MMIO_PATCH_RAW_LOAD=0 the two
 * load sites must be refused swap_contract (the behaviour being changed), and
 * the stores, which were never refused, are still checked.
 * `want_thunk` (far lane) is the copy every BL must target; NULL skips that. */
static void mmio_thunk_selftest_brx(JitCompilerState &jit, const char *where, const uint32_t *want_thunk)
{
#define BRX_FAIL(...) do { fprintf(stderr, "THUNK-SELFTEST: FAIL (brx %s: ", where); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, ")\n"); exit(1); } while (0)
	const uint32_t gaddr = mmio_selftest_base;   /* dev-ata base: direct-guard shape */
	const uint32_t ram_ea = 0x40;
	static uint8_t arena[256];
	for (unsigned i = 0; i < sizeof arena; i++) arena[i] = (uint8_t)(0x10 + i);
	const uint64_t base = (uint64_t)(uintptr_t)arena;
	const bool raw_on = mmio_patch_raw_load_enabled();

	/* fn(ea, base[, value]):  stp x29,x30 ; stp x19,x20 ; mov x19,x1 ;
	 *   load:  site: ldr{h} w2,[x19,w0,uxtw] ; mov x0,x2   (no REV: lwbrx/lhbrx)
	 *   store: site: str{h} w2,[x19,w0,uxtw]               (no REV: stwbrx/sthbrx)
	 *   ldp x19,x20 ; ldp x29,x30 ; ret */
	uint32_t *entries[4], *sites[4];
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *const first = jit.emit.code_ptr;
	for (unsigned k = 0; k < 4; k++) {
		entries[k] = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
		a64_mov_reg(jit.emit, 19, 1);
		sites[k] = jit.emit.code_ptr;
		switch (k) {
		case 0: a64_ldr_w_reg(jit.emit, 2, 19, 0); a64_mov_reg(jit.emit, 0, 2); break;   /* lwbrx shape */
		case 1: a64_ldrh_reg(jit.emit, 2, 19, 0);  a64_mov_reg(jit.emit, 0, 2); break;   /* lhbrx shape */
		case 2: a64_str_w_reg(jit.emit, 2, 19, 0); break;                      /* stwbrx shape */
		case 3: a64_strh_reg(jit.emit, 2, 19, 0);  break;                      /* sthbrx shape */
		}
		a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);
	}
	jit_cache_wp = jit.emit.code_ptr;
	const size_t bytes = (jit.emit.code_ptr - first) * 4;
	jit_cache_flush(first, bytes);
	jit_cache_end_write(first, bytes);
	uint64_t (*load_w)(uint64_t, uint64_t) = (uint64_t (*)(uint64_t, uint64_t))(void *)entries[0];
	uint64_t (*load_h)(uint64_t, uint64_t) = (uint64_t (*)(uint64_t, uint64_t))(void *)entries[1];
	void (*store_w)(uint64_t, uint64_t, uint64_t) =
		(void (*)(uint64_t, uint64_t, uint64_t))(void *)entries[2];
	void (*store_h)(uint64_t, uint64_t, uint64_t) =
		(void (*)(uint64_t, uint64_t, uint64_t))(void *)entries[3];

	/* Ground truth from the unpatched instructions themselves, on RAM. */
	const uint64_t want_w_ram = load_w(ram_ea, base);
	const uint64_t want_h_ram = load_h(ram_ea, base);
	uint8_t saved[8], want_sw_ram[4], want_sh_ram[2];
	memcpy(saved, arena + ram_ea, 8);
	store_w(ram_ea, base, 0x11223344u);
	memcpy(want_sw_ram, arena + ram_ea, 4);
	memcpy(arena + ram_ea, saved, 8);
	store_h(ram_ea, base, 0x1122u);
	memcpy(want_sh_ram, arena + ram_ea, 2);
	memcpy(arena + ram_ea, saved, 8);
	if (want_w_ram != 0x53525150u || want_h_ram != 0x5150u)
		BRX_FAIL("unpatched RAM baseline %llx/%llx", (unsigned long long)want_w_ram,
		         (unsigned long long)want_h_ram);

	A64MemAccess acc[4];
	const uint32_t next[4] = { sites[0][1], sites[1][1], sites[2][1], sites[3][1] };
	unsigned patched = 0;
	for (unsigned k = 0; k < 4; k++) {
		if (!A64DecodeMMIOAccess(*sites[k], &acc[k]) || acc[k].is_load != (k < 2) ||
		    acc[k].size_log2 != ((k & 1) ? 1u : 2u) ||
		    A64IsPairedSwap(next[k], acc[k].size_log2, acc[k].rt))
			BRX_FAIL("site %u is not the byte-reversed shape (insn %08x next %08x)",
			         k, *sites[k], next[k]);
		int refusal = -1, mode = -1;
		const bool ok = ppc_jit_backpatch_mmio(sites[k], &acc[k], &refusal, &mode);
		const bool want_ok = k >= 2 || raw_on;
		const int want_mode = k >= 2 ? MMIO_PATCH_MODE_SINGLE : MMIO_PATCH_MODE_RAW_LOAD;
		if (ok != want_ok || (ok && (mode != want_mode || refusal != MMIO_PATCH_REFUSED_NONE)) ||
		    (!ok && refusal != MMIO_PATCH_REFUSED_SWAP_CONTRACT))
			BRX_FAIL("site %u patch ok=%d mode=%d refusal=%d (raw_load=%s)",
			         k, ok, mode, refusal, raw_on ? "on" : "off");
		if (!ok)
			continue;
		patched++;
		/* One word only: the next instruction must survive untouched. */
		const int32_t imm26 = (int32_t)(*sites[k] << 6) >> 6;
		if ((*sites[k] & 0xFC000000u) != 0x94000000u || sites[k][1] != next[k] ||
		    (want_thunk && sites[k] + imm26 != want_thunk))
			BRX_FAIL("site %u word %08x next %08x->%08x", k, *sites[k], next[k], sites[k][1]);
	}

	/* One call, one check: value, device access count, address and width. */
	auto check_load = [&](const char *what, uint64_t got, uint64_t want, unsigned reads,
	                      uint32_t addr, unsigned width) -> bool {
		const bool ok = got == want && mmio_selftest_scalar_reads == reads &&
			(reads == 0 || (mmio_selftest_scalar_read_addr == addr &&
			                mmio_selftest_scalar_read_bytes == width));
		if (!ok)
			fprintf(stderr, "THUNK-SELFTEST: brx %s %s got=%llx want=%llx reads=%u addr=%08x "
			        "width=%u\n", where, what, (unsigned long long)got, (unsigned long long)want,
			        mmio_selftest_scalar_reads, mmio_selftest_scalar_read_addr,
			        mmio_selftest_scalar_read_bytes);
		return ok;
	};
	if (raw_on) {
		/* Device bytes are big-endian 0xCAFEBABE; the LDR of them yields the
		 * byte-reversed value, which is what lwbrx/lhbrx define. */
		const struct { uint64_t (*fn)(uint64_t, uint64_t); uint32_t addr; unsigned width;
		               uint64_t want; const char *what; } dev_loads[] = {
			{ load_w, gaddr + 8,  4, 0xBEBAFECAu, "lwbrx device" },
			{ load_w, gaddr + 12, 4, 0xBEBAFECAu, "lwbrx device second register" },
			{ load_h, gaddr,      2, 0xBEBAu,     "lhbrx direct-guard hit" },
			{ load_h, gaddr + 2,  2, 0xBEBAu,     "lhbrx direct-guard miss" },
		};
		for (const auto &c : dev_loads) {
			mmio_selftest_scalar_reads = 0;
			if (!check_load(c.what, c.fn(c.addr, base), c.want, 1, c.addr, c.width))
				BRX_FAIL("%s", c.what);
		}
		mmio_selftest_scalar_reads = 0;
		if (!check_load("lwbrx guard miss (RAM)", load_w(ram_ea, base), want_w_ram, 0, 0, 0) ||
		    !check_load("lhbrx guard miss (RAM)", load_h(ram_ea, base), want_h_ram, 0, 0, 0))
			BRX_FAIL("guard miss differs from the unpatched instruction");
		if (mmio_site_direct_enabled()) {
			struct mmio_site_entry *he = mmio_site_find(sites[1]);
			const struct mmio_site_direct_entry *hd = he ? &mmio_site_direct[he - mmio_sites] : NULL;
			if (!hd || hd->hits != 1 || hd->misses != 1)
				BRX_FAIL("lhbrx direct guard hit/miss not measured");
		}
		/* Negative control: give the lwbrx site the NOP_SWAP convention (the
		 * architectural value) while its next word still runs.  The checks above
		 * must reject both the device and the RAM result, else they could not
		 * have caught a wrong-endian thunk. */
		struct mmio_site_entry *we = mmio_site_find(sites[0]);
		if (!we || we->mode != MMIO_PATCH_MODE_RAW_LOAD)
			BRX_FAIL("lwbrx site registry entry missing or mode %d", we ? we->mode : -1);
		we->mode = MMIO_PATCH_MODE_NOP_SWAP;
		mmio_selftest_scalar_reads = 0;
		const uint64_t wrong_dev = load_w(gaddr + 8, base);
		const bool dev_caught = !check_load("negative-control device", wrong_dev, 0xBEBAFECAu,
		                                    1, gaddr + 8, 4);
		mmio_selftest_scalar_reads = 0;
		const uint64_t wrong_ram = load_w(ram_ea, base);
		const bool ram_caught = !check_load("negative-control RAM", wrong_ram, want_w_ram, 0, 0, 0);
		we->mode = MMIO_PATCH_MODE_RAW_LOAD;
		if (!dev_caught || !ram_caught || wrong_dev != 0xCAFEBABEu)
			BRX_FAIL("negative control not caught (device %d RAM %d)", dev_caught, ram_caught);
		fprintf(stderr, "THUNK-SELFTEST: brx %s negative control caught wrong-endian "
		        "device=%08llx ram=%08llx\n", where, (unsigned long long)wrong_dev,
		        (unsigned long long)wrong_ram);
	}

	/* Stores (patched before #3174 too): the device gets the byte-reversed register. */
	const struct { void (*fn)(uint64_t, uint64_t, uint64_t); uint32_t addr; unsigned width;
	               uint64_t value, want; const char *what; } dev_stores[] = {
		{ store_w, gaddr + 8, 4, 0x11223344u, 0x44332211u, "stwbrx device" },
		{ store_h, gaddr,     2, 0x1122u,     0x2211u,     "sthbrx direct-guard hit" },
		{ store_h, gaddr + 2, 2, 0x1122u,     0x2211u,     "sthbrx direct-guard miss" },
	};
	for (const auto &c : dev_stores) {
		mmio_selftest_scalar_writes = 0;
		c.fn(c.addr, base, c.value);
		if (mmio_selftest_scalar_writes != 1 || mmio_selftest_scalar_addr != c.addr ||
		    mmio_selftest_scalar_bytes != c.width || mmio_selftest_scalar_value != c.want)
			BRX_FAIL("%s writes=%u addr=%08x bytes=%u value=%llx", c.what,
			         mmio_selftest_scalar_writes, mmio_selftest_scalar_addr,
			         mmio_selftest_scalar_bytes, (unsigned long long)mmio_selftest_scalar_value);
	}
	mmio_selftest_scalar_writes = 0;
	store_w(ram_ea, base, 0x11223344u);
	const bool sw_ok = memcmp(arena + ram_ea, want_sw_ram, 4) == 0 &&
	                   arena[ram_ea + 4] == saved[4];
	memcpy(arena + ram_ea, saved, 8);
	store_h(ram_ea, base, 0x1122u);
	const bool sh_ok = memcmp(arena + ram_ea, want_sh_ram, 2) == 0 &&
	                   arena[ram_ea + 2] == saved[2];
	memcpy(arena + ram_ea, saved, 8);
	if (!sw_ok || !sh_ok || mmio_selftest_scalar_writes != 0)
		BRX_FAIL("store guard miss (RAM) differs from the unpatched instruction");

	if (raw_on)
		fprintf(stderr, "THUNK-SELFTEST: brx lane %s raw_load=on patched=%u\n", where, patched);
	else
		fprintf(stderr, "THUNK-SELFTEST: brx lane %s raw_load=off refused=swap_contract "
		        "patched=%u\n", where, patched);
#undef BRX_FAIL
}

/* #3174 far lane: a site laid 200 MiB into the cache, beyond the base thunk's
 * BL range.  Reach policy: the compiler hook lays a near copy, the site patches
 * to it, and a real REV16 + STRH store plus an LDRH + REV16 load each deliver
 * the value once, at the right address and width, on the direct-guard hit and on
 * the guard miss.  Legacy policy (NS_JIT_MMIO_PATCH_REACH=0): the same site must
 * be refused out_of_range, which is the pre-#3174 behaviour being fixed. */
#define MMIO_SELFTEST_FAR_OFFSET ((size_t)200 << 20)
static void mmio_thunk_selftest_far(JitCompilerState &jit)
{
	if (jit_cache_size < MMIO_SELFTEST_FAR_OFFSET + ((size_t)16 << 20)) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane: cache %zu bytes too small)\n",
		        jit_cache_size);
		exit(1);
	}
	const uint32_t gaddr = mmio_selftest_base;
	jit_cache_wp = (uint32_t *)(jit_cache_base + MMIO_SELFTEST_FAR_OFFSET);
	const int thunks_before = n_mmio_thunks;
	mmio_thunk_ensure_near(jit, jit_compile_emission_policy().reserve);
	const bool reach = mmio_patch_reach_enabled();
	if (n_mmio_thunks != thunks_before + (reach ? 1 : 0)) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane: thunks %d -> %d, policy=%s)\n",
		        thunks_before, n_mmio_thunks, reach ? "reach" : "legacy");
		exit(1);
	}

	/* Store block, called as fn(gaddr, arch16):
	 *     stp x29,x30,[sp,#-16]!
	 *     rev16 w1,w1                ; the JIT's store-side swap runs before the STR
	 * site:strh w1,[x19,w0,uxtw]     ; -> patched to BL near thunk
	 *     ldp x29,x30,[sp],#16 ; ret
	 * Load block, called as fn(gaddr): as the first lane, at the far address. */
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *store_entry = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	emit32(jit, 0x5AC00400u | (1 << 5) | 1);   /* rev16 w1,w1 */
	uint32_t *store_site = jit.emit.code_ptr;
	a64_strh_reg(jit.emit, 1, 19, 0);               /* strh w1,[x19,w0,uxtw] */
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	uint32_t *load_entry = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	uint32_t *load_site = jit.emit.code_ptr;
	a64_ldrh_reg(jit.emit, 1, 19, 0);
	emit32(jit, 0x5AC00400u | (1 << 5) | 1);   /* rev16 w1,w1 */
	emit32(jit, 0x2A0103E0u);                  /* mov w0,w1 */
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	jit_cache_wp = jit.emit.code_ptr;
	size_t bytes = (jit.emit.code_ptr - store_entry) * 4;
	jit_cache_flush(store_entry, bytes);
	jit_cache_end_write(store_entry, bytes);

	A64MemAccess store_acc, load_acc;
	if (!A64DecodeMMIOAccess(*store_site, &store_acc) || store_acc.is_load ||
	    store_acc.size_log2 != 1 || !A64DecodeMMIOAccess(*load_site, &load_acc) ||
	    !load_acc.is_load) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane: emitted forms do not decode)\n");
		exit(1);
	}
	int refusal = -1;
	const bool store_ok = ppc_jit_backpatch_mmio(store_site, &store_acc, &refusal, NULL);
	if (!reach) {
		int load_refusal = -1;
		const bool load_ok = ppc_jit_backpatch_mmio(load_site, &load_acc, &load_refusal, NULL);
		if (store_ok || load_ok || refusal != MMIO_PATCH_REFUSED_OUT_OF_RANGE ||
		    load_refusal != MMIO_PATCH_REFUSED_OUT_OF_RANGE) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane legacy: want out_of_range, "
			        "got store=%d/%d load=%d/%d)\n", store_ok, refusal, load_ok, load_refusal);
			exit(1);
		}
		fprintf(stderr, "THUNK-SELFTEST: far lane policy=legacy refused=out_of_range\n");
		return;
	}
	if (!store_ok || refusal != MMIO_PATCH_REFUSED_NONE ||
	    !ppc_jit_backpatch_mmio(load_site, &load_acc, &refusal, NULL)) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane: patch refused, reason %d)\n", refusal);
		exit(1);
	}
	/* The BL must reach the near copy, not the base (which is out of range). */
	const uint32_t *near_copy = mmio_thunks[n_mmio_thunks - 1];
	for (uint32_t *site : { store_site, load_site }) {
		const int32_t imm26 = (int32_t)(*site << 6) >> 6;
		const uint32_t *target = site + imm26;
		if ((*site & 0xFC000000u) != 0x94000000u || target != near_copy) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane: site %p word %08x does not BL "
			        "the near copy %p)\n", (void *)site, *site, (const void *)near_copy);
			exit(1);
		}
	}
	if (mmio_far_patches < 2) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane: far_patches=%llu)\n",
		        (unsigned long long)mmio_far_patches);
		exit(1);
	}
	void (*store_fn)(uint64_t, uint64_t) =
		(void (*)(uint64_t, uint64_t))(void *)store_entry;
	uint64_t (*load_fn)(uint64_t) = (uint64_t (*)(uint64_t))(void *)load_entry;
	/* Guard hit (direct ATA Data shape) then guard miss (base+2, generic path). */
	const struct { uint32_t addr; uint16_t value; } stores[2] = {
		{ gaddr, 0x1234 }, { gaddr + 2, 0x5678 } };
	for (unsigned i = 0; i < 2; i++) {
		mmio_selftest_scalar_writes = 0;
		store_fn(stores[i].addr, stores[i].value);
		if (mmio_selftest_scalar_writes != 1 ||
		    mmio_selftest_scalar_addr != stores[i].addr ||
		    mmio_selftest_scalar_bytes != 2 ||
		    mmio_selftest_scalar_value != stores[i].value) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (far store %u: writes=%u addr=%08x "
			        "bytes=%u value=%llx)\n", i, mmio_selftest_scalar_writes,
			        mmio_selftest_scalar_addr, mmio_selftest_scalar_bytes,
			        (unsigned long long)mmio_selftest_scalar_value);
			exit(1);
		}
	}
	for (uint32_t addr : { gaddr, gaddr + 2 }) {
		mmio_selftest_scalar_reads = 0;
		mmio_selftest_scalar_read_addr = 0;
		mmio_selftest_scalar_read_bytes = 0;
		const uint64_t got = load_fn(addr) & 0xFFFFFFFFu;
		if (got != 0xBABEu || mmio_selftest_scalar_reads != 1 ||
		    mmio_selftest_scalar_read_addr != addr ||
		    mmio_selftest_scalar_read_bytes != 2) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (far load at %08x got 0x%llx reads=%u "
			        "addr=%08x bytes=%u)\n", addr, (unsigned long long)got,
			        mmio_selftest_scalar_reads, mmio_selftest_scalar_read_addr,
			        mmio_selftest_scalar_read_bytes);
			exit(1);
		}
	}
	if (mmio_site_direct_enabled()) {
		struct mmio_site_entry *se = mmio_site_find(store_site);
		struct mmio_site_entry *le = mmio_site_find(load_site);
		const struct mmio_site_direct_entry *sd = se ? &mmio_site_direct[se - mmio_sites] : NULL;
		const struct mmio_site_direct_entry *ld = le ? &mmio_site_direct[le - mmio_sites] : NULL;
		if (!sd || !ld || sd->hits != 1 || sd->misses != 1 || ld->hits != 1 || ld->misses != 1) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (far lane: direct guard hit/miss not measured)\n");
			exit(1);
		}
	}
	fprintf(stderr, "THUNK-SELFTEST: far lane policy=reach copy=+%zu MiB patched=2\n",
	        (size_t)(((const uint8_t *)near_copy - jit_cache_base) >> 20));
	mmio_thunk_selftest_brx(jit, "far", near_copy);
}

/* #3242 site-id lane.  `site` is the scalar LDRH at the dev-ata base (called as
 * fn(ea)); `other` is a different registered site whose access differs (a 4-byte
 * vector word with another EA register), so a record mix-up shows as a wrong
 * device address or width.  Every thunk call must deliver 0xBABE from ONE 2-byte
 * device read at the EA, whatever the hint slot holds:
 *   - warm hint: a hit;
 *   - slot poisoned with `other`'s index (a live record for a different site):
 *     the identity check must refuse it -> a miss, correct access, slot refilled;
 *   - slot poisoned with an index past the live count (a record from a cleared
 *     generation): the bounds check must refuse it -> a miss, correct access.
 * Under NS_JIT_MMIO_SITE_ID=0 every call must search (hits=misses=0) and
 * lookups= must still count them, so both arms are comparable. */
static void mmio_thunk_selftest_site_id(uint32_t *site, uint64_t (*fn)(uint64_t),
                                        uint32_t *other)
{
#define SID_FAIL(...) do { fprintf(stderr, "THUNK-SELFTEST: FAIL (site id: "); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, ")\n"); exit(1); } while (0)
	const uint32_t gaddr = mmio_selftest_base;
	struct mmio_site_entry *self_e = mmio_site_find(site), *other_e = mmio_site_find(other);
	if (!self_e || !other_e || self_e == other_e)
		SID_FAIL("registry entries missing");
	const unsigned slot = mmio_site_id_slot(site);
	const uint16_t self_hint = (uint16_t)(self_e - mmio_sites + 1);
	const bool on = mmio_site_id_enabled();
	auto call = [&](const char *what, uint64_t want_hits, uint64_t want_misses) {
		const uint64_t l0 = mmio_site_id_lookups, h0 = mmio_site_id_hits,
		               m0 = mmio_site_id_misses;
		mmio_selftest_scalar_reads = 0;
		const uint64_t got = fn(gaddr) & 0xFFFFFFFFu;
		if (got != 0xBABEu || mmio_selftest_scalar_reads != 1 ||
		    mmio_selftest_scalar_read_addr != gaddr || mmio_selftest_scalar_read_bytes != 2)
			SID_FAIL("%s got=%llx reads=%u addr=%08x bytes=%u", what,
			         (unsigned long long)got, mmio_selftest_scalar_reads,
			         mmio_selftest_scalar_read_addr, mmio_selftest_scalar_read_bytes);
		if (mmio_site_id_lookups - l0 != 1 || mmio_site_id_hits - h0 != want_hits ||
		    mmio_site_id_misses - m0 != want_misses)
			SID_FAIL("%s lookups+%llu hits+%llu misses+%llu want +1/+%llu/+%llu", what,
			         (unsigned long long)(mmio_site_id_lookups - l0),
			         (unsigned long long)(mmio_site_id_hits - h0),
			         (unsigned long long)(mmio_site_id_misses - m0),
			         (unsigned long long)want_hits, (unsigned long long)want_misses);
	};
	if (!on) {
		call("search (off)", 0, 0);
		if (mmio_site_id_hits || mmio_site_id_misses)
			SID_FAIL("off arm used the hint");
		fprintf(stderr, "THUNK-SELFTEST: site id lane site_id=off lookups=%llu\n",
		        (unsigned long long)mmio_site_id_lookups);
		return;
	}
	call("warm", 1, 0);
	if (mmio_site_id_hint[slot] != self_hint)
		SID_FAIL("slot %u holds %u, want %u", slot, mmio_site_id_hint[slot], self_hint);
	mmio_site_id_hint[slot] = (uint16_t)(other_e - mmio_sites + 1);
	call("poisoned with another live site", 0, 1);
	if (mmio_site_id_hint[slot] != self_hint)
		SID_FAIL("slot not refilled after identity miss");
	/* A full reset sets the live count to 0 but leaves old records in the array;
	 * plant one here that names THIS site but carries `other`'s access, so only
	 * the bounds check (not the identity check) can refuse it. */
	if (n_mmio_sites >= MMIO_SITE_MAX)
		SID_FAIL("no spare record past the live count");
	const struct mmio_site_entry saved_past = mmio_sites[n_mmio_sites];
	mmio_sites[n_mmio_sites] = *other_e;
	mmio_sites[n_mmio_sites].site = site;
	mmio_site_id_hint[slot] = (uint16_t)(n_mmio_sites + 1);
	call("poisoned with a stale record past the live count", 0, 1);
	mmio_sites[n_mmio_sites] = saved_past;
	call("refilled", 1, 0);
	fprintf(stderr, "THUNK-SELFTEST: site id lane site_id=on identity_miss=caught "
	        "bounds_miss=caught lookups=%llu hits=%llu misses=%llu\n",
	        (unsigned long long)mmio_site_id_lookups, (unsigned long long)mmio_site_id_hits,
	        (unsigned long long)mmio_site_id_misses);
#undef SID_FAIL
}

/* #3209/#3221 refusal-overlap lane: verify that when a site fails more than one
 * backpatch predicate at once (here registry_full + swap_contract), the primary
 * refusal preserves precedence while mmio_refusal_multi and mmio_refusal_any[]
 * count EVERY failing predicate so swap_contract= cannot silently undercount. */
static void mmio_thunk_selftest_refusal_overlap(JitCompilerState &jit)
{
#define OVL_FAIL(...) do { fprintf(stderr, "THUNK-SELFTEST: FAIL (refusal-overlap: "); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, ")\n"); exit(1); } while (0)
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *site = jit.emit.code_ptr;
	a64_ldr_w_reg(jit.emit, 2, 19, 0);              /* unpaired width-4 load (lwbrx shape) */
	a64_mov_reg(jit.emit, 0, 2);                    /* not a paired REV */
	jit_cache_wp = jit.emit.code_ptr;
	const size_t bytes = (jit.emit.code_ptr - site) * 4;
	jit_cache_flush(site, bytes);
	jit_cache_end_write(site, bytes);

	A64MemAccess acc;
	if (!A64DecodeMMIOAccess(*site, &acc) || !acc.is_load || acc.size_log2 != 2)
		OVL_FAIL("unpaired load did not decode");

	const int saved_n = n_mmio_sites;
	const int saved_raw = mmio_patch_raw_load;
	uint64_t multi0 = 0, any0[MMIO_PATCH_REFUSED_COUNT] = {};
	ppc_jit_mmio_refusal_overlap_stats(&multi0, any0);

	n_mmio_sites = mmio_site_capacity();
	mmio_patch_raw_load = 0;
	int refusal = -1, mode = -1;
	const bool ok = ppc_jit_backpatch_mmio(site, &acc, &refusal, &mode);
	n_mmio_sites = saved_n;
	mmio_patch_raw_load = saved_raw;

	uint64_t multi1 = 0, any1[MMIO_PATCH_REFUSED_COUNT] = {};
	ppc_jit_mmio_refusal_overlap_stats(&multi1, any1);
	mmio_refusal_multi = multi0;
	memcpy(mmio_refusal_any, any0, sizeof mmio_refusal_any);
	if (ok || mode != MMIO_PATCH_MODE_NONE || refusal != MMIO_PATCH_REFUSED_REGISTRY_FULL ||
	    multi1 != multi0 + 1 ||
	    any1[MMIO_PATCH_REFUSED_REGISTRY_FULL] != any0[MMIO_PATCH_REFUSED_REGISTRY_FULL] + 1 ||
	    any1[MMIO_PATCH_REFUSED_SWAP_CONTRACT] != any0[MMIO_PATCH_REFUSED_SWAP_CONTRACT] + 1)
		OVL_FAIL("ok=%d mode=%d refusal=%d d_multi=%llu d_reg=%llu d_swap=%llu",
		         ok, mode, refusal, (unsigned long long)(multi1 - multi0),
		         (unsigned long long)(any1[MMIO_PATCH_REFUSED_REGISTRY_FULL] - any0[MMIO_PATCH_REFUSED_REGISTRY_FULL]),
		         (unsigned long long)(any1[MMIO_PATCH_REFUSED_SWAP_CONTRACT] - any0[MMIO_PATCH_REFUSED_SWAP_CONTRACT]));
	fprintf(stderr, "THUNK-SELFTEST: refusal-overlap lane multi=caught swap_contract=counted\n");
#undef OVL_FAIL
}

#if defined(_STRUCT_ARM_THREAD_STATE64)
/* #3216/#3221 fault -> real patch -> thunk end-to-end sequence in one test.
 * Drives three real emitted blocks (paired-REV load, unpaired raw-load lwbrx,
 * and store) through MMIOMachFaultDispatch for 7 warming faults -> 8th-fault
 * real ppc_jit_backpatch_mmio rewrite -> direct CPU execution of the patched
 * BL into the real emitted MMIO thunk (both device hit and RAM guard miss),
 * then verifies the [MMIO-SITE-PATCH] receipt arithmetic. */
static void mmio_thunk_selftest_fault_to_thunk(JitCompilerState &jit)
{
#define F2T_FAIL(...) do { fprintf(stderr, "THUNK-SELFTEST: FAIL (fault-to-thunk: "); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, ")\n"); exit(1); } while (0)
	MMIOMachFaultSetSitePolicy(mmio_patch_reach_enabled());
	const bool raw_on = mmio_patch_raw_load_enabled();
	const uint32_t gaddr = mmio_selftest_base;
	const uint32_t ram_ea = 0x60;
	static uint8_t arena[256];
	for (unsigned i = 0; i < sizeof arena; i++) arena[i] = (uint8_t)(0x20 + i);
	const uint64_t base = (uint64_t)(uintptr_t)arena;

	uint32_t *entries[3], *sites[3];
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *const first = jit.emit.code_ptr;
	for (unsigned k = 0; k < 3; k++) {
		entries[k] = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
		a64_mov_reg(jit.emit, 19, 1);
		if (k == 0) {
			sites[k] = jit.emit.code_ptr;
			a64_ldrh_reg(jit.emit, 2, 19, 0);               /* ldrh w2,[x19,w0,uxtw] */
			emit32(jit, 0x5AC00400u | (2 << 5) | 2);   /* rev16 w2,w2 (paired swap) */
			emit32(jit, 0x2A0203E0u);                  /* mov w0,w2 */
		} else if (k == 1) {
			sites[k] = jit.emit.code_ptr;
			a64_ldr_w_reg(jit.emit, 2, 19, 0);              /* ldr w2,[x19,w0,uxtw] (lwbrx shape) */
			a64_mov_reg(jit.emit, 0, 2);                    /* mov x0,x2 (no REV) */
		} else {
			emit32(jit, 0x5AC00400u | (2 << 5) | 2);   /* rev16 w2,w2 (store-side swap) */
			sites[k] = jit.emit.code_ptr;
			a64_strh_reg(jit.emit, 2, 19, 0);               /* strh w2,[x19,w0,uxtw] */
		}
		a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);
	}
	jit_cache_wp = jit.emit.code_ptr;
	const size_t bytes = (jit.emit.code_ptr - first) * 4;
	jit_cache_flush(first, bytes);
	jit_cache_end_write(first, bytes);

	uint64_t (*load_h)(uint64_t, uint64_t) = (uint64_t (*)(uint64_t, uint64_t))(void *)entries[0];
	uint64_t (*load_w)(uint64_t, uint64_t) = (uint64_t (*)(uint64_t, uint64_t))(void *)entries[1];
	void (*store_h)(uint64_t, uint64_t, uint64_t) =
		(void (*)(uint64_t, uint64_t, uint64_t))(void *)entries[2];

	/* Ground truth from the unpatched blocks on RAM before any fault/patch. */
	const uint64_t want_h_ram = load_h(ram_ea, base) & 0xFFFFFFFFu;
	const uint64_t want_w_ram = load_w(ram_ea, base) & 0xFFFFFFFFu;
	uint8_t saved_ram[4], want_sh_ram[2];
	memcpy(saved_ram, arena + ram_ea, sizeof saved_ram);
	store_h(ram_ea, base, 0x5566u);
	memcpy(want_sh_ram, arena + ram_ea, sizeof want_sh_ram);
	memcpy(arena + ram_ea, saved_ram, sizeof saved_ram);
	if (want_h_ram != 0x8081u || want_w_ram != 0x83828180u)
		F2T_FAIL("unpatched RAM baseline h=%llx w=%llx",
		         (unsigned long long)want_h_ram, (unsigned long long)want_w_ram);

	const uint32_t addrs[3] = { gaddr, gaddr + 8, gaddr + 2 };
	const unsigned widths[3] = { 2, 4, 2 };
	for (unsigned k = 0; k < 3; k++) {
		const uint32_t orig = *sites[k];
		const uint32_t next_orig = sites[k][1];
		/* Faults 1..7: warming on the cold fault path, site stays unpatched. */
		for (unsigned f = 1; f <= 7; f++) {
			arm_thread_state64_t ts;
			memset(&ts, 0, sizeof ts);
			arm_thread_state64_set_pc_fptr(ts, sites[k]);
			ts.__x[0] = addrs[k];
			ts.__x[19] = base;
			ts.__x[2] = (k == 2) ? __builtin_bswap16(0x4321u) : 0xDEADDEADDEADDEADull;
			mmio_selftest_scalar_reads = 0;
			mmio_selftest_scalar_read_addr = 0;
			mmio_selftest_scalar_read_bytes = 0;
			mmio_selftest_scalar_writes = 0;
			mmio_selftest_scalar_addr = 0;
			mmio_selftest_scalar_bytes = 0;
			mmio_selftest_scalar_value = 0;
			if (!MMIOMachFaultDispatch(addrs[k], &ts))
				F2T_FAIL("site %u fault %u dispatch failed", k, f);
			if ((uintptr_t)arm_thread_state64_get_pc(ts) != (uintptr_t)(sites[k] + 1) ||
			    *sites[k] != orig || sites[k][1] != next_orig)
				F2T_FAIL("site %u fault %u mutated early", k, f);
			if (k < 2) {
				const uint64_t want_raw = (k == 0) ? 0xBEBAu : 0xBEBAFECAu;
				if (mmio_selftest_scalar_reads != 1 ||
				    mmio_selftest_scalar_read_addr != addrs[k] ||
				    mmio_selftest_scalar_read_bytes != widths[k] ||
				    ts.__x[2] != want_raw)
					F2T_FAIL("site %u fault %u cold load reads=%u addr=%08x bytes=%u x2=%llx",
					         k, f, mmio_selftest_scalar_reads,
					         mmio_selftest_scalar_read_addr,
					         mmio_selftest_scalar_read_bytes,
					         (unsigned long long)ts.__x[2]);
			} else {
				if (mmio_selftest_scalar_writes != 1 ||
				    mmio_selftest_scalar_addr != addrs[k] ||
				    mmio_selftest_scalar_bytes != widths[k] ||
				    mmio_selftest_scalar_value != 0x4321u)
					F2T_FAIL("site %u fault %u cold store writes=%u addr=%08x bytes=%u val=%llx",
					         k, f, mmio_selftest_scalar_writes,
					         mmio_selftest_scalar_addr, mmio_selftest_scalar_bytes,
					         (unsigned long long)mmio_selftest_scalar_value);
			}
		}

		/* Fault 8: real ppc_jit_backpatch_mmio (or swap_contract refusal when raw_load=off). */
		arm_thread_state64_t ts8;
		memset(&ts8, 0, sizeof ts8);
		arm_thread_state64_set_pc_fptr(ts8, sites[k]);
		ts8.__x[0] = addrs[k];
		ts8.__x[19] = base;
		ts8.__x[2] = (k == 2) ? __builtin_bswap16(0x4321u) : 0xDEADDEADDEADDEADull;
		mmio_selftest_scalar_reads = 0;
		mmio_selftest_scalar_read_addr = 0;
		mmio_selftest_scalar_read_bytes = 0;
		mmio_selftest_scalar_writes = 0;
		mmio_selftest_scalar_addr = 0;
		mmio_selftest_scalar_bytes = 0;
		mmio_selftest_scalar_value = 0;
		if (!MMIOMachFaultDispatch(addrs[k], &ts8))
			F2T_FAIL("site %u fault 8 dispatch failed", k);
		const bool expect_patch = (k != 1) || raw_on;
		if (!expect_patch) {
			if ((uintptr_t)arm_thread_state64_get_pc(ts8) != (uintptr_t)(sites[k] + 1) ||
			    *sites[k] != orig || sites[k][1] != next_orig ||
			    mmio_selftest_scalar_reads != 1 ||
			    mmio_selftest_scalar_read_addr != addrs[k] ||
			    mmio_selftest_scalar_read_bytes != 4 || ts8.__x[2] != 0xBEBAFECAu)
				F2T_FAIL("site 1 raw_load=off fault 8 was not cleanly refused");
			continue;
		}
		if ((uintptr_t)arm_thread_state64_get_pc(ts8) != (uintptr_t)sites[k] ||
		    mmio_selftest_scalar_reads != 0 || mmio_selftest_scalar_writes != 0 ||
		    (*sites[k] & 0xFC000000u) != 0x94000000u)
			F2T_FAIL("site %u fault 8 did not patch cleanly (word=%08x)", k, *sites[k]);
		if (k == 0 && sites[k][1] != 0xD503201Fu)
			F2T_FAIL("site 0 paired REV16 was not NOPed (next=%08x)", sites[k][1]);
		if (k != 0 && sites[k][1] != next_orig)
			F2T_FAIL("site %u next word mutated (%08x -> %08x)", k, next_orig, sites[k][1]);

		/* Execute the real patched block on CPU -> BL -> real thunk -> device & RAM! */
		if (k == 0) {
			mmio_selftest_scalar_reads = 0;
			const uint64_t got = load_h(addrs[k], base) & 0xFFFFFFFFu;
			if (got != 0xBABEu || mmio_selftest_scalar_reads != 1 ||
			    mmio_selftest_scalar_read_addr != addrs[k] ||
			    mmio_selftest_scalar_read_bytes != 2)
				F2T_FAIL("site 0 thunk device load got=%llx reads=%u addr=%08x bytes=%u",
				         (unsigned long long)got, mmio_selftest_scalar_reads,
				         mmio_selftest_scalar_read_addr, mmio_selftest_scalar_read_bytes);
			mmio_selftest_scalar_reads = 0;
			const uint64_t got_ram = load_h(ram_ea, base) & 0xFFFFFFFFu;
			if (got_ram != want_h_ram || mmio_selftest_scalar_reads != 0)
				F2T_FAIL("site 0 thunk RAM fallback got=%llx want=%llx reads=%u",
				         (unsigned long long)got_ram, (unsigned long long)want_h_ram,
				         mmio_selftest_scalar_reads);
		} else if (k == 1) {
			mmio_selftest_scalar_reads = 0;
			const uint64_t got = load_w(addrs[k], base) & 0xFFFFFFFFu;
			if (got != 0xBEBAFECAu || mmio_selftest_scalar_reads != 1 ||
			    mmio_selftest_scalar_read_addr != addrs[k] ||
			    mmio_selftest_scalar_read_bytes != 4)
				F2T_FAIL("site 1 thunk device raw load got=%llx reads=%u addr=%08x bytes=%u",
				         (unsigned long long)got, mmio_selftest_scalar_reads,
				         mmio_selftest_scalar_read_addr, mmio_selftest_scalar_read_bytes);
			mmio_selftest_scalar_reads = 0;
			const uint64_t got_ram = load_w(ram_ea, base) & 0xFFFFFFFFu;
			if (got_ram != want_w_ram || mmio_selftest_scalar_reads != 0)
				F2T_FAIL("site 1 thunk RAM fallback got=%llx want=%llx reads=%u",
				         (unsigned long long)got_ram, (unsigned long long)want_w_ram,
				         mmio_selftest_scalar_reads);
		} else {
			mmio_selftest_scalar_writes = 0;
			store_h(addrs[k], base, 0x4321u);
			if (mmio_selftest_scalar_writes != 1 ||
			    mmio_selftest_scalar_addr != addrs[k] ||
			    mmio_selftest_scalar_bytes != 2 ||
			    mmio_selftest_scalar_value != 0x4321u)
				F2T_FAIL("site 2 thunk device store writes=%u addr=%08x bytes=%u val=%llx",
				         mmio_selftest_scalar_writes, mmio_selftest_scalar_addr,
				         mmio_selftest_scalar_bytes,
				         (unsigned long long)mmio_selftest_scalar_value);
			mmio_selftest_scalar_writes = 0;
			store_h(ram_ea, base, 0x5566u);
			const bool sh_ok = memcmp(arena + ram_ea, want_sh_ram, 2) == 0 &&
			                   arena[ram_ea + 2] == saved_ram[2];
			memcpy(arena + ram_ea, saved_ram, sizeof saved_ram);
			if (!sh_ok || mmio_selftest_scalar_writes != 0)
				F2T_FAIL("site 2 thunk RAM fallback differs (writes=%u)",
				         mmio_selftest_scalar_writes);
		}
	}

	char report[2048];
	memset(report, 0, sizeof report);
	FILE *mem = fmemopen(report, sizeof report, "w");
	if (!mem)
		F2T_FAIL("fmemopen failed");
	MMIOMachFaultReport(mem, "selftest");
	fclose(mem);
	const char *want_counts = raw_on
		? "faults=24 patched=3 unpatched=21 warming=21 table_full=0 out_of_range=0 "
		  "registry_full=0 swap_contract=0 "
		: "faults=24 patched=2 unpatched=22 warming=21 table_full=0 out_of_range=0 "
		  "registry_full=0 swap_contract=1 ";
	const char *want_tail = raw_on ? " raw_load=on raw_load_patched=1\n"
	                               : " raw_load=off raw_load_patched=0\n";
	if (!strstr(report, want_counts) || !strstr(report, want_tail))
		F2T_FAIL("receipt mismatch: %s", report);
	fprintf(stderr, "THUNK-SELFTEST: fault-to-thunk lane raw_load=%s patched=%u faults=24 "
	        "raw_load_patched=%u swap_contract=%u census=%s\n",
	        raw_on ? "on" : "off", raw_on ? 3u : 2u, raw_on ? 1u : 0u, raw_on ? 0u : 1u,
	        mmio_site_census_enabled() ? "on" : "off");
#undef F2T_FAIL
}
#endif /* _STRUCT_ARM_THREAD_STATE64 */

/* #3161 access-time guest PC lane: compile real PPC blocks via compile_one()
 * with MMIO accesses at non-zero block offsets (+8, +12), then verify exact
 * access-time PC through Mach-fault warming (1..7), backpatch, guarded direct
 * site, generic thunk, cache flush reset (no stale site), and post-flush
 * recompile at a different guest PC. */
void mmio_thunk_selftest_access_pc_lane(JitCompilerState &jit, bool require_direct)
{
#define APC_FAIL(...) do { fprintf(stderr, "THUNK-SELFTEST: FAIL (access-pc: "); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, ")\n"); exit(1); } while (0)
	struct ScopedConsumer {
		ScopedConsumer() { ns_device_access_pc_16b_consumer_acquire(); }
		~ScopedConsumer() { ns_device_access_pc_16b_consumer_release(); }
	} apc_consumer_guard;
	if (require_direct && !mmio_site_direct_enabled())
		APC_FAIL("require_direct=1 but mmio_site_direct_enabled() is false");
	ppc_jit_aarch64_flush();
	const uint32_t gaddr = mmio_selftest_base;
	const uint32_t block_pc = 0x00F10000u;
	const uint32_t load_gpc = block_pc + 8u;
	const uint32_t store_gpc = block_pc + 12u;
	const uint32_t op_nop = 0x60000000u;     /* ori 0,0,0 */
	const uint32_t op_lhz = 0xA0640000u;     /* lhz r3, 0(r4) */
	const uint32_t op_sth = 0xB0640002u;     /* sth r3, 2(r4) */

	jit_mmio_site_pc_tx tx1;
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *blk1 = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	a64_stp_pre(jit.emit, 19, RSTATE, A64_SP, -16);
	a64_stp_pre(jit.emit, 21, 22, A64_SP, -16);
	a64_stp_pre(jit.emit, 23, 24, A64_SP, -16);
	a64_stp_pre(jit.emit, 25, 26, A64_SP, -16);
	a64_stp_pre(jit.emit, 27, 28, A64_SP, -16);
	a64_mov_reg(jit.emit, RSTATE, A64_X0);
	a64_mov_reg(jit.emit, RMEMBASE, A64_X1);
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
	s_live_nzcv_kind = JIT_NZCV_NONE;
	s_live_nzcv_crd = 0;
	s_live_nzcv_code_ptr = NULL;
	s_live_mftb_code_ptr = NULL;
	s_live_mftb_reuses = 0;
	s_dead_cr_mask = 0;
	s_live_ca = JIT_CA_MEM;
	s_dead_xer_ca = false;
	vfp_spec_reset_state();
	ra_reset();
	ra_fp_reset(jit);
	bool all_exit = false;
	if (!compile_one(jit, op_nop, block_pc + 0u, &all_exit) ||
	    !compile_one(jit, op_nop, block_pc + 4u, &all_exit) ||
	    !compile_one(jit, op_lhz, load_gpc, &all_exit) ||
	    !compile_one(jit, op_sth, store_gpc, &all_exit))
		APC_FAIL("compile_one failed for block 1");
	lazy_flush_cr0(jit);
	ra_flush_all(jit);
	a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);
	a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
	a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
	a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
	a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	const size_t blk1_bytes = (size_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)blk1);
	jit_cache_flush(blk1, blk1_bytes);
	jit_cache_end_write(blk1, blk1_bytes);
	jit_cache_wp = jit.emit.code_ptr;
	tx1.commit();

	uint32_t *load_site = NULL, *store_site = NULL;
	A64MemAccess load_acc = {}, store_acc = {};
	for (uint32_t *p = blk1; p < jit.emit.code_ptr; p++) {
		A64MemAccess cand;
		if (!A64DecodeMMIOAccess(*p, &cand)) continue;
		if (cand.is_load && !load_site) { load_site = p; load_acc = cand; }
		else if (!cand.is_load && !store_site) { store_site = p; store_acc = cand; }
	}
	if (!load_site || !store_site)
		APC_FAIL("did not find both compiled MMIO sites");

	uint32_t mapped_pc = 0;
	if (ppc_jit_mmio_site_guest_pc(load_site, &mapped_pc) != MMIO_SITE_PC_EXACT ||
	    mapped_pc != load_gpc)
		APC_FAIL("load_site map mismatch got=%08x want=%08x", mapped_pc, load_gpc);
	if (ppc_jit_mmio_site_guest_pc(store_site, &mapped_pc) != MMIO_SITE_PC_EXACT ||
	    mapped_pc != store_gpc)
		APC_FAIL("store_site map mismatch got=%08x want=%08x", mapped_pc, store_gpc);

	/* Drive load_site through Mach-fault warming (1..7) -> backpatch on fault 8. */
#if defined(_STRUCT_ARM_THREAD_STATE64)
	for (unsigned f = 1; f <= 7; f++) {
		arm_thread_state64_t ts;
		memset(&ts, 0, sizeof ts);
		arm_thread_state64_set_pc_fptr(ts, load_site);
		ts.__x[load_acc.rm] = gaddr;
		mmio_selftest_read_pc = 0;
		mmio_selftest_read_pc_kind = NULL;
		if (!MMIOMachFaultDispatch(gaddr, &ts))
			APC_FAIL("load_site warming fault %u failed", f);
		if (mmio_selftest_read_pc != load_gpc || !mmio_selftest_read_pc_kind ||
		    strcmp(mmio_selftest_read_pc_kind, "fault") != 0)
			APC_FAIL("warming fault %u got pc=%08x kind=%s want=%08x/fault",
			         f, mmio_selftest_read_pc,
			         mmio_selftest_read_pc_kind ? mmio_selftest_read_pc_kind : "null",
			         load_gpc);
	}
	{
		arm_thread_state64_t ts8;
		memset(&ts8, 0, sizeof ts8);
		arm_thread_state64_set_pc_fptr(ts8, load_site);
		ts8.__x[load_acc.rm] = gaddr;
		if (!MMIOMachFaultDispatch(gaddr, &ts8) ||
		    (uintptr_t)arm_thread_state64_get_pc(ts8) != (uintptr_t)load_site)
			APC_FAIL("load_site fault 8 did not backpatch");
	}
#else
	if (!ppc_jit_backpatch_mmio(load_site, &load_acc, NULL, NULL))
		APC_FAIL("load_site backpatch refused");
#endif
	if (!ppc_jit_backpatch_mmio(store_site, &store_acc, NULL, NULL))
		APC_FAIL("store_site backpatch refused");

	alignas(16) uint8_t cpu_state[2048] = {};
	void (*blk1_fn)(void *, uintptr_t) = (void (*)(void *, uintptr_t))(void *)blk1;
	/* Execute block with r4=gaddr: lhz hits guarded direct (when enabled), sth hits generic thunk. */
	memcpy(cpu_state + PPCR_GPR(4), &gaddr, sizeof(gaddr));
	mmio_selftest_read_pc = mmio_selftest_write_pc = 0;
	mmio_selftest_read_pc_kind = mmio_selftest_write_pc_kind = NULL;
	blk1_fn(cpu_state, 0);
	const char *want_direct_kind = mmio_site_direct_enabled() ? "direct" : "thunk";
	if (mmio_selftest_read_pc != load_gpc || !mmio_selftest_read_pc_kind ||
	    strcmp(mmio_selftest_read_pc_kind, want_direct_kind) != 0)
		APC_FAIL("direct load got pc=%08x kind=%s want=%08x/%s",
		         mmio_selftest_read_pc,
		         mmio_selftest_read_pc_kind ? mmio_selftest_read_pc_kind : "null",
		         load_gpc, want_direct_kind);
	if (mmio_selftest_write_pc != store_gpc || !mmio_selftest_write_pc_kind ||
	    strcmp(mmio_selftest_write_pc_kind, "thunk") != 0)
		APC_FAIL("thunk store got pc=%08x kind=%s want=%08x/thunk",
		         mmio_selftest_write_pc,
		         mmio_selftest_write_pc_kind ? mmio_selftest_write_pc_kind : "null",
		         store_gpc);

	/* Execute block with r4=gaddr+4: lhz misses direct guard and hits generic thunk. */
	const uint32_t gaddr_miss = gaddr + 4u;
	memcpy(cpu_state + PPCR_GPR(4), &gaddr_miss, sizeof(gaddr_miss));
	mmio_selftest_read_pc = mmio_selftest_write_pc = 0;
	mmio_selftest_read_pc_kind = mmio_selftest_write_pc_kind = NULL;
	blk1_fn(cpu_state, 0);
	if (mmio_selftest_read_pc != load_gpc || !mmio_selftest_read_pc_kind ||
	    strcmp(mmio_selftest_read_pc_kind, "thunk") != 0)
		APC_FAIL("generic-thunk load got pc=%08x kind=%s want=%08x/thunk",
		         mmio_selftest_read_pc,
		         mmio_selftest_read_pc_kind ? mmio_selftest_read_pc_kind : "null",
		         load_gpc);
	if (mmio_selftest_write_pc != store_gpc || !mmio_selftest_write_pc_kind ||
	    strcmp(mmio_selftest_write_pc_kind, "thunk") != 0)
		APC_FAIL("generic-thunk store got pc=%08x kind=%s want=%08x/thunk",
		         mmio_selftest_write_pc,
		         mmio_selftest_write_pc_kind ? mmio_selftest_write_pc_kind : "null",
		         store_gpc);

	/* Cache flush drops all site PC metadata; recompile at a new PC reports the new PC. */
	ppc_jit_aarch64_flush();
	if (ppc_jit_mmio_site_guest_pc(load_site, &mapped_pc) != MMIO_SITE_PC_UNMAPPED)
		APC_FAIL("stale load_site survived flush");

	const uint32_t block_pc2 = 0x00F20000u;
	const uint32_t load_gpc2 = block_pc2 + 8u;
	jit_mmio_site_pc_tx tx2;
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *blk2 = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	a64_stp_pre(jit.emit, 19, RSTATE, A64_SP, -16);
	a64_stp_pre(jit.emit, 21, 22, A64_SP, -16);
	a64_stp_pre(jit.emit, 23, 24, A64_SP, -16);
	a64_stp_pre(jit.emit, 25, 26, A64_SP, -16);
	a64_stp_pre(jit.emit, 27, 28, A64_SP, -16);
	a64_mov_reg(jit.emit, RSTATE, A64_X0);
	a64_mov_reg(jit.emit, RMEMBASE, A64_X1);
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
	s_live_nzcv_kind = JIT_NZCV_NONE;
	s_live_nzcv_crd = 0;
	s_live_nzcv_code_ptr = NULL;
	s_live_mftb_code_ptr = NULL;
	s_live_mftb_reuses = 0;
	s_dead_cr_mask = 0;
	s_live_ca = JIT_CA_MEM;
	s_dead_xer_ca = false;
	vfp_spec_reset_state();
	ra_reset();
	ra_fp_reset(jit);
	if (!compile_one(jit, op_nop, block_pc2 + 0u, &all_exit) ||
	    !compile_one(jit, op_nop, block_pc2 + 4u, &all_exit) ||
	    !compile_one(jit, op_lhz, load_gpc2, &all_exit))
		APC_FAIL("compile_one failed for block 2");
	lazy_flush_cr0(jit);
	ra_flush_all(jit);
	a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);
	a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
	a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
	a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
	a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	const size_t blk2_bytes = (size_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)blk2);
	jit_cache_flush(blk2, blk2_bytes);
	jit_cache_end_write(blk2, blk2_bytes);
	jit_cache_wp = jit.emit.code_ptr;
	tx2.commit();

	uint32_t *load_site2 = NULL;
	A64MemAccess load_acc2 = {};
	for (uint32_t *p = blk2; p < jit.emit.code_ptr; p++) {
		A64MemAccess cand;
		if (A64DecodeMMIOAccess(*p, &cand) && cand.is_load) {
			load_site2 = p;
			load_acc2 = cand;
			break;
		}
	}
	if (!load_site2 || !ppc_jit_backpatch_mmio(load_site2, &load_acc2, NULL, NULL))
		APC_FAIL("post-flush block 2 backpatch failed");
	memcpy(cpu_state + PPCR_GPR(4), &gaddr, sizeof(gaddr));
	mmio_selftest_read_pc = 0;
	mmio_selftest_read_pc_kind = NULL;
	void (*blk2_fn)(void *, uintptr_t) = (void (*)(void *, uintptr_t))(void *)blk2;
	blk2_fn(cpu_state, 0);
	if (mmio_selftest_read_pc != load_gpc2)
		APC_FAIL("post-flush recompile got pc=%08x want=%08x",
		         mmio_selftest_read_pc, load_gpc2);

	const char *outside_kind = NULL;
	const uint32_t outside_pc = ns_device_access_guest_pc(&outside_kind);
	if (!outside_kind ||
	    (!require_direct && (outside_pc != 0 || strcmp(outside_kind, "none") != 0)) ||
	    (require_direct && strcmp(outside_kind, "none") != 0 && strcmp(outside_kind, "arch") != 0))
		APC_FAIL("outside-scope pc leaked pc=%08x kind=%s",
		         outside_pc, outside_kind ? outside_kind : "null");
	fprintf(stderr, "THUNK-SELFTEST: access-pc lane load=%08x store=%08x post_flush=%08x direct=%s\n",
	        load_gpc, store_gpc, load_gpc2, want_direct_kind);
#undef APC_FAIL
}

/* #3493 Wave 10 Track 2 (widened for 24-reg FP/VR RA V8..V31 + FPSR): verify
 * full 128-bit q8..q31 (including upper 64 bits of q8..q15), caller-saved GPRs,
 * and NZCV survive round-trip through lay_mmio_thunk() under both
 * NS_JIT_MMIO_SLIM_THUNK=1 (640 B frame, 12 STP + 12 LDP) and =0 (768 B frame,
 * 16 STP + 16 LDP), and that slim shrinks mmio_thunk_bytes by exactly 32 bytes
 * (8 Q-reg STP/LDP insns for q0..q7). */
static void mmio_thunk_selftest_slim_roundtrip(JitCompilerState &jit)
{
	const int saved_slim = s_jit_mmio_slim_thunk;
	size_t bytes_by_mode[2] = { 0, 0 };
	alignas(16) uint8_t q_in[24 * 16], q_out[24 * 16];
	for (unsigned i = 0; i < sizeof(q_in); ++i)
		q_in[i] = (uint8_t)(0xA1u ^ (i * 13u + 7u));
	const uint32_t gaddr = mmio_selftest_base + 4u; /* misses dev-ata base guard -> generic thunk */

	for (int mode = 1; mode >= 0; --mode) {
		s_jit_mmio_slim_thunk = mode;
		ppc_jit_aarch64_flush(); /* re-lays mmio_thunk_entry with selected mode */
		bytes_by_mode[mode] = mmio_thunk_bytes;

		jit_cache_begin_write();
		jit.emit.code_ptr = jit_cache_wp;
		uint32_t *entry = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		/* Save AAPCS64 callee-saved D8..D15 around the q8..q31 roundtrip test. */
		emit32(jit, 0x6DBF27E8u); emit32(jit, 0x6DBF2FEAu); emit32(jit, 0x6DBF37ECu); emit32(jit, 0x6DBF3FEEu);
		/* fn(x0=gaddr, x2=q_in, x3=q_out, x4=out_words[6]):
		 * Load q8..q31 from [x2], load sentinels into x5..x8, set NZCV=0xA0000000. */
		for (int q = 8, off = 0; q < 32; q += 2, off += 32)
			emit32(jit, 0xAD400000u | (((uint32_t)(off / 16) & 0x7Fu) << 15) |
			       ((uint32_t)(q + 1) << 10) | (2u << 5) | (uint32_t)q);
		emit_load_imm64(jit, 5, 0x1111222233334444ull);
		emit_load_imm64(jit, 6, 0x5555666677778888ull);
		emit_load_imm64(jit, 7, 0x9999AAAABBBBCCCCull);
		emit_load_imm64(jit, 8, 0xDDDDEEEEFFFF0001ull);
		emit_load_imm64(jit, 9, 0xA0000000ull);
		emit32(jit, MMIO_MSR_NZCV_X9); /* msr nzcv, x9 */
		uint32_t *site = jit.emit.code_ptr;
		a64_ldrh_reg(jit.emit, 1, 19, 0);               /* ldrh w1,[x19,w0,uxtw] -> BL thunk */
		emit32(jit, 0x5AC00400u | (1 << 5) | 1);   /* rev16 w1,w1 -> NOP */
		emit32(jit, MMIO_MRS_X9_NZCV);             /* mrs x9, nzcv */
		/* Store [w1, x5, x6, x7, x8, nzcv] to [x4, #0..#40] and q8..q31 to [x3]. */
		a64_str_imm(jit.emit, 1, 4, 0);
		a64_str_imm(jit.emit, 5, 4, 8);
		a64_str_imm(jit.emit, 6, 4, 16);
		a64_str_imm(jit.emit, 7, 4, 24);
		a64_str_imm(jit.emit, 8, 4, 32);
		a64_str_imm(jit.emit, 9, 4, 40);
		for (int q = 8, off = 0; q < 32; q += 2, off += 32)
			emit32(jit, 0xAD000000u | (((uint32_t)(off / 16) & 0x7Fu) << 15) |
			       ((uint32_t)(q + 1) << 10) | (3u << 5) | (uint32_t)q);
		emit32(jit, 0x6CC13FEEu); emit32(jit, 0x6CC137ECu); emit32(jit, 0x6CC12FEAu); emit32(jit, 0x6CC127E8u);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);
		jit_cache_wp = jit.emit.code_ptr;
		const size_t entry_bytes = (jit.emit.code_ptr - entry) * 4;
		jit_cache_flush(entry, entry_bytes);
		jit_cache_end_write(entry, entry_bytes);

		A64MemAccess acc = { true, 1, 1, 19, 0 };
		if (!ppc_jit_backpatch_mmio(site, &acc, NULL, NULL)) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (slim mode=%d backpatch refused)\n", mode);
			exit(1);
		}
		memset(q_out, 0, sizeof(q_out));
		uint64_t out_w[6] = {};
		void (*fn)(uint64_t, uint64_t, const void *, void *, void *) =
			(void (*)(uint64_t, uint64_t, const void *, void *, void *))(void *)entry;
		fn(gaddr, 0, q_in, q_out, out_w);
		if ((out_w[0] & 0xFFFFFFFFu) != 0xBABEu ||
		    out_w[1] != 0x1111222233334444ull ||
		    out_w[2] != 0x5555666677778888ull ||
		    out_w[3] != 0x9999AAAABBBBCCCCull ||
		    out_w[4] != 0xDDDDEEEEFFFF0001ull ||
		    (out_w[5] & 0xF0000000ull) != 0xA0000000ull ||
		    memcmp(q_in, q_out, sizeof(q_in)) != 0) {
			fprintf(stderr,
			        "THUNK-SELFTEST: FAIL (slim roundtrip mode=%d w1=%llx nzcv=%llx q_eq=%d)\n",
			        mode, (unsigned long long)out_w[0], (unsigned long long)out_w[5],
			        memcmp(q_in, q_out, sizeof(q_in)) == 0 ? 1 : 0);
			exit(1);
		}
	}
	if (bytes_by_mode[1] + 32u != bytes_by_mode[0]) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (slim bytes=%zu legacy bytes=%zu delta!=32)\n",
		        bytes_by_mode[1], bytes_by_mode[0]);
		exit(1);
	}
	s_jit_mmio_slim_thunk = saved_slim;
	ppc_jit_aarch64_flush();
	fprintf(stderr, "THUNK-SELFTEST: slim roundtrip PASS (slim=%zuB legacy=%zuB q8..q31+GPR+NZCV)\n",
	        bytes_by_mode[1], bytes_by_mode[0]);
}

/* #3493 Wave 12 Track 2: verify NS_JIT_MMIO_FAST_DISPATCH=1 and =0 parity on
 * direct-guarded 16-bit loads/stores, direct-guard misses, site-id/direct
 * counters, MMIOAccessPCScope attribution, and census-armed fallback. */
static void mmio_thunk_selftest_fast_dispatch(JitCompilerState &jit)
{
	struct ScopedConsumer {
		ScopedConsumer() { ns_device_access_pc_16b_consumer_acquire(); }
		~ScopedConsumer() { ns_device_access_pc_16b_consumer_release(); }
	} apc_consumer_guard;
	const int saved_fast = s_jit_mmio_fast_dispatch;
	const int saved_id = mmio_site_id_mode;
	const int saved_direct = mmio_site_direct_mode;
	const int saved_census = mmio_site_census_mode;
	const uint32_t gaddr = mmio_selftest_base; /* dev-ata base: arms direct guard */
	const uint32_t gpc_ld = 0x00F12000u, gpc_st = 0x00F12004u;

	for (int fast_mode = 1; fast_mode >= 0; --fast_mode) {
		s_jit_mmio_fast_dispatch = fast_mode;
		mmio_site_id_mode = 1;
		mmio_site_direct_mode = 1;
		mmio_site_census_mode = 0;
		ppc_jit_aarch64_flush();

		jit_cache_begin_write();
		jit.emit.code_ptr = jit_cache_wp;
		uint32_t *entry_ld = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		uint32_t *site_ld = jit.emit.code_ptr;
		{
			jit_mmio_source_scope sc(gpc_ld);
			jit_mmio_site_pc_note(site_ld);
		}
		a64_ldrh_reg(jit.emit, 1, 19, 0);               /* ldrh w1,[x19,w0,uxtw] */
		emit32(jit, 0x5AC00400u | (1 << 5) | 1);   /* rev16 w1,w1 */
		emit32(jit, 0x2A0103E0u);                  /* mov w0,w1 */
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);

		uint32_t *entry_st = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		uint32_t *site_st = jit.emit.code_ptr;
		{
			jit_mmio_source_scope sc(gpc_st);
			jit_mmio_site_pc_note(site_st);
		}
		a64_strh_reg(jit.emit, 1, 19, 0);               /* strh w1,[x19,w0,uxtw] (raw pre-swapped) */
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);
		jit_cache_wp = jit.emit.code_ptr;
		const size_t bytes = (jit.emit.code_ptr - entry_ld) * 4;
		jit_cache_flush(entry_ld, bytes);
		jit_cache_end_write(entry_ld, bytes);

		A64MemAccess acc_ld = { true, 1, 1, 19, 0 };
		A64MemAccess acc_st = { false, 1, 1, 19, 0 };
		if (!ppc_jit_backpatch_mmio(site_ld, &acc_ld, NULL, NULL) ||
		    !ppc_jit_backpatch_mmio(site_st, &acc_st, NULL, NULL)) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (fast-dispatch mode=%d backpatch)\n", fast_mode);
			exit(1);
		}
		uint64_t (*fn_ld)(uint64_t) = (uint64_t (*)(uint64_t))(void *)entry_ld;
		void (*fn_st)(uint64_t, uint64_t) = (void (*)(uint64_t, uint64_t))(void *)entry_st;

		/* Warm (arms hint + direct) then steady-state hit + miss. */
		const uint64_t look0 = mmio_site_id_lookups;
		const uint64_t hit0 = mmio_site_id_hits;
		const uint64_t v1 = fn_ld(gaddr) & 0xFFFFu; /* warm */
		mmio_selftest_read_pc = 0; mmio_selftest_read_pc_kind = NULL;
		const uint64_t v2 = fn_ld(gaddr) & 0xFFFFu; /* steady-state direct hit */
		const uint32_t ld_pc_hit = mmio_selftest_read_pc;
		const char *ld_kind_hit = mmio_selftest_read_pc_kind;
		mmio_selftest_read_pc = 0; mmio_selftest_read_pc_kind = NULL;
		const uint64_t v3 = fn_ld(gaddr + 4u) & 0xFFFFu; /* direct miss -> generic thunk */
		const uint32_t ld_pc_miss = mmio_selftest_read_pc;
		const char *ld_kind_miss = mmio_selftest_read_pc_kind;

		/* Store warm + steady-state direct hit (raw 0x3412 -> arch 0x1234). */
		fn_st(gaddr, 0x3412u);
		mmio_selftest_scalar_value = 0;
		mmio_selftest_write_pc = 0; mmio_selftest_write_pc_kind = NULL;
		fn_st(gaddr, 0x3412u);

		struct mmio_site_entry *eld = mmio_site_find(site_ld);
		struct mmio_site_entry *est = mmio_site_find(site_st);
		const struct mmio_site_direct_entry *dld = eld ? &mmio_site_direct[eld - mmio_sites] : NULL;
		const struct mmio_site_direct_entry *dst = est ? &mmio_site_direct[est - mmio_sites] : NULL;
		const bool counters_ok = (mmio_site_id_lookups - look0 == 5) &&
		                         (mmio_site_id_hits - hit0 == 3) &&
		                         dld && dld->hits == 2 && dld->misses == 1 &&
		                         dst && dst->hits == 2 && dst->misses == 0;
		if (v1 != 0xBABEu || v2 != 0xBABEu || v3 != 0xBABEu ||
		    mmio_selftest_scalar_value != 0x1234u ||
		    ld_pc_hit != gpc_ld || !ld_kind_hit || strcmp(ld_kind_hit, "direct") != 0 ||
		    ld_pc_miss != gpc_ld || !ld_kind_miss || strcmp(ld_kind_miss, "thunk") != 0 ||
		    mmio_selftest_write_pc != gpc_st || !mmio_selftest_write_pc_kind ||
		    strcmp(mmio_selftest_write_pc_kind, "direct") != 0 || !counters_ok) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (fast-dispatch mode=%d parity)\n", fast_mode);
			exit(1);
		}
		/* Census-armed observer parity: fast path must yield to census path. */
		mmio_site_census_mode = 1;
		const uint64_t ct0 = mmio_site_census[eld - mmio_sites].total_hits;
		(void)fn_ld(gaddr);
		if (mmio_site_census[eld - mmio_sites].total_hits != ct0 + 1) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (fast-dispatch mode=%d census bypass)\n", fast_mode);
			exit(1);
		}
	}
	mmio_site_census_mode = saved_census;
	mmio_site_direct_mode = saved_direct;
	mmio_site_id_mode = saved_id;
	s_jit_mmio_fast_dispatch = saved_fast;
	ppc_jit_aarch64_flush();
	fprintf(stderr, "THUNK-SELFTEST: fast-dispatch parity PASS (modes 1+0, counters, access-pc, census)\n");
}

/* Wave 2 (#15): verify guarded 32-bit region-range specialization for
 * "ati-rage128-bar2-census" across multiple BAR2 offsets, RAW_LOAD (lwbrx) vs
 * NOP_SWAP (lwz) vs store (stwbrx/stw), out-of-range fallback (RAM below base,
 * different MMIO device above end, and straddling tail), census parity, and
 * contained-child refusal / registry-generation invalidation. */
struct mmio_ati_selftest_state {
	uint32_t last_read_addr, last_write_addr;
	uint32_t last_write_val;
	unsigned reads, writes;
	uint32_t read_pc, write_pc;
	const char *read_pc_kind, *write_pc_kind;
};

static uint64_t mmio_ati_selftest_read(void *opaque, uint32_t addr, unsigned bytes)
{
	auto *st = (struct mmio_ati_selftest_state *)opaque;
	st->read_pc = ns_device_access_guest_pc(&st->read_pc_kind);
	st->last_read_addr = addr;
	st->reads++;
	if (bytes != 4)
		return 0xDEADBEEFu;
	return ((addr - 0x88000000u) ^ 0xA55A1234u);
}

static void mmio_ati_selftest_write(void *opaque, uint32_t addr, unsigned bytes,
                                    uint64_t value)
{
	auto *st = (struct mmio_ati_selftest_state *)opaque;
	st->write_pc = ns_device_access_guest_pc(&st->write_pc_kind);
	st->last_write_addr = addr;
	st->last_write_val = (uint32_t)value;
	st->writes++;
	(void)bytes;
}

static void mmio_thunk_selftest_ati_bar2_direct(JitCompilerState &jit)
{
#define BAR2_FAIL(...) do { fprintf(stderr, "THUNK-SELFTEST: FAIL (ati-bar2-direct: "); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, ")\n"); exit(1); } while (0)
	const uint32_t bar2_base = 0x88000000u;
	const uint32_t bar2_size = 0x00004000u;
	struct mmio_ati_selftest_state st = {};
	struct mmio_ati_selftest_state child_st = {};
	const MMIODevice ata_dev = {
		"dev-ata", 0, mmio_selftest_read, mmio_selftest_write, 0
	};
	const MMIODevice ati_dev = {
		"ati-rage128-bar2-census", &st,
		mmio_ati_selftest_read, mmio_ati_selftest_write, 0
	};
	const MMIODevice child_dev = {
		"ati-bar2-child", nullptr,
		mmio_ati_selftest_read, mmio_ati_selftest_write, 0
	};
	MMIOBusReset();
	if (!MMIOBusRegister(mmio_selftest_base, 0x1000, MMIO_TRAPPED, &ata_dev))
		BAR2_FAIL("MMIOBusRegister dev-ata");
	if (!MMIOBusRegister(bar2_base, bar2_size, MMIO_TRAPPED_SPARSE, &ati_dev))
		BAR2_FAIL("MMIOBusRegister ati-rage128-bar2-census");
	const int child_slot = MMIOBusReserveSparse(bar2_base + 0x1000u, 0x100u, &child_dev);
	if (child_slot < 0)
		BAR2_FAIL("child MMIOBusReserveSparse");
	MMIOBusActivate();
	struct ScopedConsumer {
		ScopedConsumer() { ns_device_access_pc_16b_consumer_acquire(); }
		~ScopedConsumer() { ns_device_access_pc_16b_consumer_release(); }
	} apc_consumer_guard;
	const int saved_fast = s_jit_mmio_fast_dispatch;
	const int saved_id = mmio_site_id_mode;
	const int saved_direct = mmio_site_direct_mode;
	const int saved_census = mmio_site_census_mode;
	const int saved_raw = mmio_patch_raw_load;

	static uint8_t ram_arena[256];
	for (unsigned i = 0; i < sizeof ram_arena; i++)
		ram_arena[i] = (uint8_t)(0x20 + i);
	const uint64_t ram_base = (uint64_t)(uintptr_t)ram_arena;
	const uint32_t ram_ea = 0x40u;

	for (int fast_mode = 1; fast_mode >= 0; --fast_mode) {
		s_jit_mmio_fast_dispatch = fast_mode;
		mmio_site_id_mode = 1;
		mmio_site_direct_mode = 1;
		mmio_site_census_mode = 0;
		mmio_patch_raw_load = 1;
		ppc_jit_aarch64_flush();

		const uint32_t gpc_raw = 0x00F13000u;
		const uint32_t gpc_nop = 0x00F13004u;
		const uint32_t gpc_st  = 0x00F13008u;

		jit_cache_begin_write();
		jit.emit.code_ptr = jit_cache_wp;
		uint32_t *first = jit.emit.code_ptr;

		/* fn_raw(ea, base): lwbrx shape (LDR W2,[X19,W0,UXTW] ; MOV X0,X2) */
		uint32_t *entry_raw = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
		a64_mov_reg(jit.emit, 19, 1);
		uint32_t *site_raw = jit.emit.code_ptr;
		{ jit_mmio_source_scope sc(gpc_raw); jit_mmio_site_pc_note(site_raw); }
		a64_ldr_w_reg(jit.emit, 2, 19, 0);
		a64_mov_reg(jit.emit, 0, 2);
		a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);

		/* fn_nop(ea, base): lwz shape (LDR W2,[X19,W0,UXTW] ; REV W2,W2 ; MOV X0,X2) */
		uint32_t *entry_nop = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
		a64_mov_reg(jit.emit, 19, 1);
		uint32_t *site_nop = jit.emit.code_ptr;
		{ jit_mmio_source_scope sc(gpc_nop); jit_mmio_site_pc_note(site_nop); }
		a64_ldr_w_reg(jit.emit, 2, 19, 0);
		emit32(jit, 0x5AC00800u | (2 << 5) | 2); /* rev w2,w2 */
		a64_mov_reg(jit.emit, 0, 2);
		a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);

		/* fn_st(ea, base, raw_val): stwbrx/stw shape (STR W2,[X19,W0,UXTW]) */
		uint32_t *entry_st = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
		a64_mov_reg(jit.emit, 19, 1);
		uint32_t *site_st = jit.emit.code_ptr;
		{ jit_mmio_source_scope sc(gpc_st); jit_mmio_site_pc_note(site_st); }
		a64_str_w_reg(jit.emit, 2, 19, 0);
		a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);

		jit_cache_wp = jit.emit.code_ptr;
		const size_t code_bytes = (size_t)(jit.emit.code_ptr - first) * 4u;
		jit_cache_flush(first, code_bytes);
		jit_cache_end_write(first, code_bytes);

		A64MemAccess acc_raw = { true, 2, 2, 19, 0 };
		A64MemAccess acc_nop = { true, 2, 2, 19, 0 };
		A64MemAccess acc_st  = { false, 2, 2, 19, 0 };
		int mode_raw = 0, mode_nop = 0, mode_st = 0;
		if (!ppc_jit_backpatch_mmio(site_raw, &acc_raw, NULL, &mode_raw) ||
		    !ppc_jit_backpatch_mmio(site_nop, &acc_nop, NULL, &mode_nop) ||
		    !ppc_jit_backpatch_mmio(site_st, &acc_st, NULL, &mode_st) ||
		    mode_raw != MMIO_PATCH_MODE_RAW_LOAD ||
		    mode_nop != MMIO_PATCH_MODE_NOP_SWAP ||
		    mode_st != MMIO_PATCH_MODE_SINGLE)
			BAR2_FAIL("mode=%d backpatch modes raw=%d nop=%d st=%d",
			          fast_mode, mode_raw, mode_nop, mode_st);

		uint64_t (*fn_raw)(uint64_t, uint64_t) = (uint64_t (*)(uint64_t, uint64_t))(void *)entry_raw;
		uint64_t (*fn_nop)(uint64_t, uint64_t) = (uint64_t (*)(uint64_t, uint64_t))(void *)entry_nop;
		void (*fn_st)(uint64_t, uint64_t, uint64_t) =
			(void (*)(uint64_t, uint64_t, uint64_t))(void *)entry_st;

		/* 1. RAW_LOAD (lwbrx): warm at +0x07b8, then hit +0x1740 and +0x3ffc. */
		memset(&st, 0, sizeof st);
		const uint64_t r1 = fn_raw(bar2_base + 0x07b8u, ram_base);
		const uint64_t r2 = fn_raw(bar2_base + 0x1740u, ram_base);
		const uint64_t r3 = fn_raw(bar2_base + 0x3ffcu, ram_base);
		if (r1 != (uint64_t)__builtin_bswap32(0x07b8u ^ 0xA55A1234u) ||
		    r2 != (uint64_t)__builtin_bswap32(0x1740u ^ 0xA55A1234u) ||
		    r3 != (uint64_t)__builtin_bswap32(0x3ffcu ^ 0xA55A1234u) ||
		    st.reads != 3u || st.read_pc != gpc_raw ||
		    !st.read_pc_kind || strcmp(st.read_pc_kind, "direct") != 0)
			BAR2_FAIL("mode=%d raw_load hits r1=%llx r2=%llx r3=%llx reads=%u pc=%08x/%s",
			          fast_mode, (unsigned long long)r1, (unsigned long long)r2,
			          (unsigned long long)r3, st.reads, st.read_pc,
			          st.read_pc_kind ? st.read_pc_kind : "null");

		/* Out-of-range misses: below base (RAM replay), straddling end, other MMIO. */
		const uint64_t r_ram = fn_raw(ram_ea, ram_base);
		uint32_t want_ram_le = 0;
		memcpy(&want_ram_le, ram_arena + ram_ea, 4u);
		if (r_ram != (uint64_t)want_ram_le || st.reads != 3u)
			BAR2_FAIL("mode=%d raw_load ram fallback got=%llx want=%08x reads=%u",
			          fast_mode, (unsigned long long)r_ram, want_ram_le, st.reads);

		const uint64_t r_straddle = fn_raw(bar2_base + bar2_size - 2u, ram_base);
		if (r_straddle != (uint64_t)__builtin_bswap32((bar2_size - 2u) ^ 0xA55A1234u) ||
		    st.reads != 4u || !st.read_pc_kind || strcmp(st.read_pc_kind, "thunk") != 0)
			BAR2_FAIL("mode=%d straddle miss got=%llx reads=%u kind=%s",
			          fast_mode, (unsigned long long)r_straddle, st.reads,
			          st.read_pc_kind ? st.read_pc_kind : "null");

		mmio_selftest_scalar_reads = 0;
		const uint64_t r_ata = fn_raw(mmio_selftest_base, ram_base);
		if (r_ata != (uint64_t)__builtin_bswap32(0xCAFEBABEu) ||
		    mmio_selftest_scalar_reads != 1u || st.reads != 4u)
			BAR2_FAIL("mode=%d other-mmio miss got=%llx ata_reads=%u bar2_reads=%u",
			          fast_mode, (unsigned long long)r_ata,
			          mmio_selftest_scalar_reads, st.reads);

		struct mmio_site_entry *eraw = mmio_site_find(site_raw);
		const struct mmio_site_direct_entry *draw =
			eraw ? &mmio_site_direct[eraw - mmio_sites] : NULL;
		if (!draw || !draw->armed || draw->hits != 3u || draw->misses != 3u)
			BAR2_FAIL("mode=%d raw counters hits=%llu misses=%llu",
			          fast_mode, draw ? (unsigned long long)draw->hits : 0ull,
			          draw ? (unsigned long long)draw->misses : 0ull);

		/* 2. NOP_SWAP (lwz): architectural value zero-extended across two BAR2 offsets. */
		const uint64_t n1 = fn_nop(bar2_base + 0x07b8u, ram_base);
		const uint64_t n2 = fn_nop(bar2_base + 0x1740u, ram_base);
		if (n1 != (uint64_t)(0x07b8u ^ 0xA55A1234u) ||
		    n2 != (uint64_t)(0x1740u ^ 0xA55A1234u))
			BAR2_FAIL("mode=%d nop_swap n1=%llx n2=%llx",
			          fast_mode, (unsigned long long)n1, (unsigned long long)n2);

		/* 3. Store (stwbrx/stw): raw value swapped to architectural across two offsets. */
		fn_st(bar2_base + 0x1000u, ram_base, 0x78563412u);
		if (st.writes != 1u || st.last_write_addr != bar2_base + 0x1000u ||
		    st.last_write_val != 0x12345678u)
			BAR2_FAIL("mode=%d store warm addr=%08x val=%08x",
			          fast_mode, st.last_write_addr, st.last_write_val);
		fn_st(bar2_base + 0x1004u, ram_base, 0xDEADBEEFu);
		if (st.writes != 2u || st.last_write_addr != bar2_base + 0x1004u ||
		    st.last_write_val != 0xEFBEADDEu || st.write_pc != gpc_st ||
		    !st.write_pc_kind || strcmp(st.write_pc_kind, "direct") != 0)
			BAR2_FAIL("mode=%d store hit addr=%08x val=%08x pc=%08x/%s",
			          fast_mode, st.last_write_addr, st.last_write_val,
			          st.write_pc, st.write_pc_kind ? st.write_pc_kind : "null");

		struct mmio_site_entry *est = mmio_site_find(site_st);
		const struct mmio_site_direct_entry *dst =
			est ? &mmio_site_direct[est - mmio_sites] : NULL;
		if (!dst || !dst->armed || dst->hits != 2u || dst->misses != 0u)
			BAR2_FAIL("mode=%d store counters hits=%llu misses=%llu",
			          fast_mode, dst ? (unsigned long long)dst->hits : 0ull,
			          dst ? (unsigned long long)dst->misses : 0ull);

		/* 4. Census-armed parity: yields to census path, hits range without misses. */
		mmio_site_census_mode = 1;
		const uint64_t ct0 = mmio_site_census[eraw - mmio_sites].total_hits;
		const uint64_t misses0 = draw->misses;
		const uint64_t r_cen = fn_raw(bar2_base + 0x0100u, ram_base);
		if (r_cen != (uint64_t)__builtin_bswap32(0x0100u ^ 0xA55A1234u) ||
		    mmio_site_census[eraw - mmio_sites].total_hits != ct0 + 1u ||
		    draw->misses != misses0)
			BAR2_FAIL("mode=%d census parity r=%llx ct=%llu misses=%llu",
			          fast_mode, (unsigned long long)r_cen,
			          (unsigned long long)mmio_site_census[eraw - mmio_sites].total_hits,
			          (unsigned long long)draw->misses);
	}

	/* 5. Contained-child region must invalidate armed direct guard and block re-arm. */
	{
		s_jit_mmio_fast_dispatch = 1;
		mmio_site_id_mode = 1;
		mmio_site_direct_mode = 1;
		mmio_site_census_mode = 0;
		mmio_patch_raw_load = 1;
		ppc_jit_aarch64_flush();

		jit_cache_begin_write();
		jit.emit.code_ptr = jit_cache_wp;
		uint32_t *entry_c = jit.emit.code_ptr;
		a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
		a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
		a64_mov_reg(jit.emit, 19, 1);
		uint32_t *site_c = jit.emit.code_ptr;
		a64_ldr_w_reg(jit.emit, 2, 19, 0);
		a64_mov_reg(jit.emit, 0, 2);
		a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);
		jit_cache_wp = jit.emit.code_ptr;
		const size_t cbytes = (size_t)(jit.emit.code_ptr - entry_c) * 4u;
		jit_cache_flush(entry_c, cbytes);
		jit_cache_end_write(entry_c, cbytes);

		A64MemAccess acc_c = { true, 2, 2, 19, 0 };
		if (!ppc_jit_backpatch_mmio(site_c, &acc_c, NULL, NULL))
			BAR2_FAIL("child backpatch");
		uint64_t (*fn_c)(uint64_t, uint64_t) = (uint64_t (*)(uint64_t, uint64_t))(void *)entry_c;
		(void)fn_c(bar2_base + 0x07b8u, ram_base);
		struct mmio_site_entry *ec = mmio_site_find(site_c);
		const struct mmio_site_direct_entry *dc = ec ? &mmio_site_direct[ec - mmio_sites] : NULL;
		if (!dc || !dc->armed)
			BAR2_FAIL("child pre-register did not arm");
		if (!MMIOBusSetReservedActive(child_slot, true, &child_st))
			BAR2_FAIL("child MMIOBusSetReservedActive(true)");
		/* Accessing child must route to child_dev, disarm outer BAR2, and stay disarmed. */
		(void)fn_c(bar2_base + 0x1000u, ram_base);
		(void)fn_c(bar2_base + 0x07b8u, ram_base);
		if (child_st.reads != 1u || dc->armed)
			BAR2_FAIL("child invalidation failed child_reads=%u armed=%d",
			          child_st.reads, (int)dc->armed);
		if (!MMIOBusSetReservedActive(child_slot, false, nullptr))
			BAR2_FAIL("child MMIOBusSetReservedActive(false)");
	}

	MMIOBusReset();
	mmio_patch_raw_load = saved_raw;
	mmio_site_census_mode = saved_census;
	mmio_site_direct_mode = saved_direct;
	mmio_site_id_mode = saved_id;
	s_jit_mmio_fast_dispatch = saved_fast;
	ppc_jit_aarch64_flush();
	fprintf(stderr, "THUNK-SELFTEST: ati-bar2-direct PASS (modes 1+0, raw+nop+store, range+miss+census+child)\n");
#undef BAR2_FAIL
}

void mmio_thunk_selftest(void)
{ JitCompilerState jit{};
	/* Cross-check the two NZCV encodings (not in the prework's 18-helper table). */
	if (MMIO_MRS_X9_NZCV != 0xD53B4209u || MMIO_MSR_NZCV_X9 != 0xD51B4209u) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (NZCV encoding constant mismatch)\n");
		exit(1);
	}
	/* Name/base deliberately match the direct treatment's discovery contract so
	 * this standalone lane exercises one guarded hit and one generic mismatch. */
	static const MMIODevice dev = { "dev-ata", 0,
	                                mmio_selftest_read, mmio_selftest_write, 0 };
	const uint32_t gaddr = mmio_selftest_base;
	if (!MMIOBusRegister(mmio_selftest_base, 0x1000, MMIO_TRAPPED, &dev)) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (MMIOBusRegister)\n");
		exit(1);
	}
	MMIOBusActivate();

	/* Emit a callable block:
	 *     stp x29,x30,[sp,#-16]!     ; save lr (the BL below clobbers x30)
	 * site:ldrh w1,[x19,w0,uxtw]     ; -> patched to BL thunk
	 *     rev16 w1,w1                ; -> patched to NOP
	 *     mov w0,w1                  ; surface result in the return register
	 *     ldp x29,x30,[sp],#16
	 *     ret
	 * Called as fn(gaddr): x0=gaddr=EA(rm=0); the thunk reads frame[0], writes the
	 * architectural value to frame[1]; restore puts it in x1; mov w0,w1 returns it. */
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *entry = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	uint32_t *site = jit.emit.code_ptr;
	a64_ldrh_reg(jit.emit, 1, 19, 0);               /* ldrh w1,[x19,w0,uxtw] */
	emit32(jit, 0x5AC00400u | (1 << 5) | 1);   /* rev16 w1,w1 (matches A64IsPairedSwap) */
	emit32(jit, 0x2A0103E0u);                  /* mov w0,w1 (ORR Wd,WZR,Wm) */
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	jit_cache_wp = jit.emit.code_ptr;
	size_t entry_bytes = (jit.emit.code_ptr - entry) * 4;
	jit_cache_flush(entry, entry_bytes);
	jit_cache_end_write(entry, entry_bytes);

	A64MemAccess acc = { true, 1, 1, 19, 0 };   /* load, H, rt=1, rn=19, rm=0 */
	if (!ppc_jit_backpatch_mmio(site, &acc, NULL, NULL)) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (backpatch refused)\n");
		exit(1);
	}
	uint64_t (*fn)(uint64_t) = (uint64_t (*)(uint64_t))(void *)entry;
	mmio_selftest_scalar_reads = 0;
	mmio_selftest_scalar_read_addr = 0;
	mmio_selftest_scalar_read_bytes = 0;
	uint64_t got = fn(gaddr) & 0xFFFFFFFFu;
	if (got != 0xBABEu || mmio_selftest_scalar_reads != 1 ||
	    mmio_selftest_scalar_read_addr != gaddr || mmio_selftest_scalar_read_bytes != 2) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (got 0x%08llx, want 0xBABE, reads=%u addr=%08x bytes=%u)\n",
		        (unsigned long long)got, mmio_selftest_scalar_reads,
		        mmio_selftest_scalar_read_addr, mmio_selftest_scalar_read_bytes);
		exit(1);
	}
	if (mmio_site_direct_enabled()) {
		struct mmio_site_entry *self_entry = mmio_site_find(site);
		const struct mmio_site_direct_entry *direct = self_entry
			? &mmio_site_direct[self_entry - mmio_sites] : NULL;
		if (!direct || !direct->armed || direct->hits != 1 || direct->misses != 0) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (direct hit was not measured)\n");
			exit(1);
		}
	}
	mmio_selftest_scalar_reads = 0;
	mmio_selftest_scalar_read_addr = 0;
	mmio_selftest_scalar_read_bytes = 0;
	uint64_t got_miss = fn(gaddr + 4) & 0xFFFFFFFFu;
	if (got_miss != 0xBABEu || mmio_selftest_scalar_reads != 1 ||
	    mmio_selftest_scalar_read_addr != gaddr + 4 || mmio_selftest_scalar_read_bytes != 2) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (direct-guard miss got 0x%08llx reads=%u addr=%08x bytes=%u)\n",
		        (unsigned long long)got_miss, mmio_selftest_scalar_reads,
		        mmio_selftest_scalar_read_addr, mmio_selftest_scalar_read_bytes);
		exit(1);
	}
	if (mmio_site_direct_enabled()) {
		struct mmio_site_entry *self_entry = mmio_site_find(site);
		const struct mmio_site_direct_entry *direct = self_entry
			? &mmio_site_direct[self_entry - mmio_sites] : NULL;
		if (!direct || direct->hits != 1 || direct->misses != 1) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (direct miss was not measured)\n");
			exit(1);
		}
	}
	if (mmio_site_census_enabled()) {
		struct mmio_site_entry *self_entry = mmio_site_find(site);
		const struct mmio_site_census_entry *census = self_entry
			? &mmio_site_census[self_entry - mmio_sites] : NULL;
		if (!census || census->total_hits != 2 || census->mmio_hits != 2 ||
		    census->raw_hits != 0 || census->unregistered_hits != 0) {
			fprintf(stderr,
			        "THUNK-SELFTEST: FAIL (census omitted direct-path access)\n");
			exit(1);
		}
	}

	/* Emit one callable block using the production vector helpers:
	 *   arg0/x0 = architectural state, arg1/w1 = load EA, arg2/w2 = store EA.
	 * Every guest-memory instruction is pre-backpatched before execution, so x19
	 * need not name a mapped fastmem arena in this standalone path. */
	alignas(16) uint8_t state[PPCR_VR(1)] = {};
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	entry = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	a64_stp_pre(jit.emit, RMEMBASE, RSTATE, A64_SP, -16);
	a64_mov_reg(jit.emit, RSTATE, RTMP0);
	a64_mov_reg(jit.emit, RTMP0, RTMP1);
	emit_lvx_words(jit, 0);
	a64_mov_reg(jit.emit, RTMP0, RTMP2);
	emit_stvx_words(jit, 0);
	a64_ldp_post(jit.emit, RMEMBASE, RSTATE, A64_SP, 16);
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	jit_cache_wp = jit.emit.code_ptr;
	entry_bytes = (jit.emit.code_ptr - entry) * 4;
	jit_cache_flush(entry, entry_bytes);
	jit_cache_end_write(entry, entry_bytes);

	uint32_t *vector_sites[8];
	A64MemAccess vector_acc[8];
	unsigned vector_n = 0;
	for (uint32_t *p = entry; p < jit.emit.code_ptr; p++) {
		A64MemAccess candidate;
		if (A64DecodeMMIOAccess(*p, &candidate) && vector_n < 8) {
			vector_sites[vector_n] = p;
			vector_acc[vector_n] = candidate;
			vector_n++;
		}
	}
	if (vector_n != 8) {
		fprintf(stderr, "THUNK-SELFTEST: FAIL (vector sites=%u, want 8)\n", vector_n);
		exit(1);
	}
	/* Pin the partial-update order. Each load word reaches its architectural
	 * VR slot before the next guest access; each store word is sourced and
	 * byte-swapped immediately before its guest side effect. Thus a terminal
	 * fault on lane N retains exactly the earlier lane updates, matching the
	 * interpreter's word loop. The hot-load patch may NOP site[1], but then the
	 * thunk supplies the architectural value consumed by the same site[2]. */
	for (unsigned lane = 0; lane < 4; lane++) {
		uint32_t want_vr_store = 0xB9000000u |
			(((PPCR_VR(0) + lane * 4) / 4) << 10) | (RSTATE << 5) | RTMP1;
		uint32_t want_vr_load = 0xB9400000u |
			(((PPCR_VR(0) + lane * 4) / 4) << 10) | (RSTATE << 5) | RTMP1;
		uint32_t want_rev = 0x5AC00800u | (RTMP1 << 5) | RTMP1;
		/* Shadow-base selection now sits between the architectural VR load/REV
		 * and the guest store.  Walk only back to the preceding guest access and
		 * require the same ordered pair; this retains the partial-update contract
		 * without assuming a fixed resolver instruction count. */
		bool saw_store_rev = false, saw_store_load = false;
		uint32_t *floor = (lane == 0) ? entry : vector_sites[3 + lane];
		for (uint32_t *p = vector_sites[4 + lane]; p-- > floor; ) {
			if (!saw_store_rev && *p == want_rev)
				saw_store_rev = true;
			else if (saw_store_rev && *p == want_vr_load) {
				saw_store_load = true;
				break;
			}
		}
		if (!vector_acc[lane].is_load || vector_sites[lane][1] != want_rev ||
		    vector_sites[lane][2] != want_vr_store ||
		    vector_acc[4 + lane].is_load || !saw_store_rev || !saw_store_load) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (vector partial-order lane %u)\n", lane);
			exit(1);
		}
	}
	for (unsigned i = 0; i < vector_n; i++) {
		if (!ppc_jit_backpatch_mmio(vector_sites[i], &vector_acc[i], NULL, NULL)) {
			fprintf(stderr, "THUNK-SELFTEST: FAIL (vector backpatch %u refused)\n", i);
			exit(1);
		}
	}
	mmio_selftest_reads = mmio_selftest_writes = 0;
	void (*vector_fn)(void *, uint32_t, uint32_t) =
		(void (*)(void *, uint32_t, uint32_t))(void *)entry;
	vector_fn(state, mmio_selftest_vload, mmio_selftest_vstore);
	for (unsigned lane = 0; lane < 4; lane++) {
		uint32_t state_word;
		memcpy(&state_word, state + PPCR_VR(0) + lane * 4, sizeof(state_word));
		if (mmio_selftest_reads != 4 || mmio_selftest_writes != 4 ||
		    mmio_selftest_read_addr[lane] != mmio_selftest_vload + lane * 4 ||
		    mmio_selftest_write_addr[lane] != mmio_selftest_vstore + lane * 4 ||
		    state_word != mmio_selftest_words[lane] ||
		    mmio_selftest_write_value[lane] != mmio_selftest_words[lane]) {
			fprintf(stderr,
			        "THUNK-SELFTEST: FAIL (vector lane %u read=%08x state=%08x "
			        "write=%08x/%08x counts=%u/%u)\n",
			        lane, mmio_selftest_read_addr[lane], state_word,
			        mmio_selftest_write_addr[lane], mmio_selftest_write_value[lane],
			        mmio_selftest_reads, mmio_selftest_writes);
			exit(1);
		}
	}
	mmio_thunk_selftest_site_id(site, fn, vector_sites[0]);
	mmio_thunk_selftest_brx(jit, "near", NULL);
#if defined(_STRUCT_ARM_THREAD_STATE64)
	mmio_thunk_selftest_fault_to_thunk(jit);
#endif
	mmio_thunk_selftest_refusal_overlap(jit);
	mmio_thunk_selftest_far(jit);
	mmio_thunk_selftest_access_pc_lane(jit, false);
	mmio_thunk_selftest_slim_roundtrip(jit);
	mmio_thunk_selftest_fast_dispatch(jit);
	mmio_thunk_selftest_ati_bar2_direct(jit);
	fprintf(stderr, "THUNK-SELFTEST: PASS\n");
	exit(0);
}

/* #3259 session lane (NS_MMIO_THUNK_SELFTEST=session).  The opcode and fixture
 * harnesses run several JIT sessions in one process (ppc_jit_aarch64_exit, then
 * ppc_jit_aarch64_init).  The patched-site registry must describe only the live
 * cache: a record left by session 1 names host code that was unmapped, and the
 * dispatcher's lookups (sorted and linear) both return the FIRST record with a
 * matching site address, so a stale record would win over a fresh one.
 *   session 1: lay a 2-byte LDRH+REV16 load, patch it, read 0xBABE;
 *   exit + init in this process (same cache size, so mmap usually returns the
 *     same base; the lane says whether it did);
 *   weak check (always): no record survives and the session-1 site is not found;
 *   strong check (when the base was reused): lay a 4-byte LDR+REV load at the
 *     SAME host address, patch it, and require a 4-byte device read returning
 *     0xCAFEBABE.  A stale 2-byte record would read 2 bytes and return 0xBABE.
 * What it does not cover: the fault-count table in mmio_machfault.cpp (keyed by
 * jit_cache_flushes, which exit/init does not advance) and any other per-session
 * state outside the MMIO registry. */
bool mmio_selftest_session_reinit = false;   /* inner init must not recurse */
#define MMIO_SELFTEST_SESSION_OFF ((size_t)1 << 20)

static uint32_t *mmio_selftest_session_block(JitCompilerState &jit, uint32_t *at, bool word, uint32_t **site_out)
{
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *const from = jit.emit.code_ptr;
	while (jit.emit.code_ptr < at)
		emit32(jit, 0xD503201Fu);                       /* pad with NOPs up to `at` */
	uint32_t *entry = jit.emit.code_ptr;
	a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
	*site_out = jit.emit.code_ptr;
	if (word) {
		a64_ldr_w_reg(jit.emit, 1, 19, 0);                   /* ldr w1,[x19,w0,uxtw] */
		emit32(jit, 0x5AC00800u | (1 << 5) | 1);        /* rev w1,w1 (paired swap, width 4) */
	} else {
		a64_ldrh_reg(jit.emit, 1, 19, 0);                    /* ldrh w1,[x19,w0,uxtw] */
		emit32(jit, 0x5AC00400u | (1 << 5) | 1);        /* rev16 w1,w1 */
	}
	emit32(jit, 0x2A0103E0u);                           /* mov w0,w1 */
	a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
	a64_ret(jit.emit);
	jit_cache_wp = jit.emit.code_ptr;
	size_t bytes = (jit.emit.code_ptr - from) * 4;
	jit_cache_flush(from, bytes);
	jit_cache_end_write(from, bytes);
	return entry;
}

void mmio_thunk_selftest_session(void)
{ JitCompilerState jit{};
#define SESS_FAIL(...) do { fprintf(stderr, "THUNK-SELFTEST: FAIL (session: "); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, ")\n"); exit(1); } while (0)
	static const MMIODevice dev = { "dev-ata", 0,
	                                mmio_selftest_read, mmio_selftest_write, 0 };
	if (!MMIOBusRegister(mmio_selftest_base, 0x1000, MMIO_TRAPPED, &dev))
		SESS_FAIL("MMIOBusRegister");
	MMIOBusActivate();
	const uint32_t gaddr = mmio_selftest_base + 0x10;  /* off the dev-ata base: generic path */

	/* A fixed offset past everything init lays (thunk, RAM-target stub), so the
	 * session-2 block can be placed at the same host address after its own init. */
	uint32_t *site1 = NULL;
	uint32_t *entry1 = mmio_selftest_session_block(jit, 
		(uint32_t *)(jit_cache_base + MMIO_SELFTEST_SESSION_OFF), false, &site1);
	A64MemAccess acc1;
	if (!A64DecodeMMIOAccess(*site1, &acc1) || !ppc_jit_backpatch_mmio(site1, &acc1, NULL, NULL))
		SESS_FAIL("session-1 patch refused");
	mmio_selftest_scalar_reads = 0;
	uint64_t got1 = ((uint64_t (*)(uint64_t))(void *)entry1)(gaddr) & 0xFFFFFFFFu;
	if (got1 != 0xBABEu || mmio_selftest_scalar_read_bytes != 2)
		SESS_FAIL("session-1 got 0x%llx bytes=%u", (unsigned long long)got1,
		          mmio_selftest_scalar_read_bytes);
	unsigned live1 = 0;
	ppc_jit_mmio_patch_stats(NULL, NULL, &live1, NULL);
	const uint8_t *base1 = jit_cache_base;
	const size_t site1_off = (const uint8_t *)site1 - base1;
	const size_t entry1_off = (const uint8_t *)entry1 - base1;
	const size_t kb = jit_cache_size / 1024;

	ppc_jit_aarch64_exit();
	mmio_selftest_session_reinit = true;
	if (!ppc_jit_aarch64_init(kb))
		SESS_FAIL("re-init failed");
	mmio_selftest_session_reinit = false;

	unsigned live2 = 0;
	ppc_jit_mmio_patch_stats(NULL, NULL, &live2, NULL);
	const bool same_base = jit_cache_base == base1;
	/* site1 is a dangling session-1 address; it is only compared, never read. */
	const bool stale_found = mmio_site_find(site1) != NULL;
	fprintf(stderr, "THUNK-SELFTEST: session live_before_exit=%u live_after_init=%u "
	        "stale_site_found=%d same_base=%d\n", live1, live2, stale_found ? 1 : 0,
	        same_base ? 1 : 0);
	if (live1 != 1)
		SESS_FAIL("session-1 live=%u, want 1", live1);
	/* Keep going on a weak failure so the strong lane can show what a surviving
	 * record does to the dispatcher; the verdict below fails either way. */
	const bool weak_ok = live2 == 0 && !stale_found;
	if (!weak_ok)
		fprintf(stderr, "THUNK-SELFTEST: session weak check FAILED (registry survived "
		        "exit+init: live=%u stale_site_found=%d)\n", live2, stale_found ? 1 : 0);
	if (!same_base) {
		if (!weak_ok)
			SESS_FAIL("registry survived exit+init");
		fprintf(stderr, "THUNK-SELFTEST: session strong lane UNMEASURED "
		        "(cache base moved %p -> %p)\n", (const void *)base1,
		        (const void *)jit_cache_base);
		fprintf(stderr, "THUNK-SELFTEST: PASS\n");
		exit(0);
	}
	uint32_t *want_entry = (uint32_t *)(jit_cache_base + entry1_off);
	if (jit_cache_wp > want_entry)
		SESS_FAIL("session-2 write pointer already past the session-1 block");
	uint32_t *site2 = NULL;
	uint32_t *entry2 = mmio_selftest_session_block(jit, want_entry, true, &site2);
	if ((size_t)((const uint8_t *)site2 - jit_cache_base) != site1_off || site2 != site1)
		SESS_FAIL("session-2 site %p is not the session-1 address %p", (void *)site2,
		          (void *)site1);
	A64MemAccess acc2;
	if (!A64DecodeMMIOAccess(*site2, &acc2) || acc2.size_log2 != 2 ||
	    !ppc_jit_backpatch_mmio(site2, &acc2, NULL, NULL))
		SESS_FAIL("session-2 patch refused");
	mmio_selftest_scalar_reads = 0;
	mmio_selftest_scalar_read_bytes = 0;
	uint64_t got2 = ((uint64_t (*)(uint64_t))(void *)entry2)(gaddr) & 0xFFFFFFFFu;
	fprintf(stderr, "THUNK-SELFTEST: session strong lane site=%p got=0x%llx bytes=%u\n",
	        (void *)site2, (unsigned long long)got2, mmio_selftest_scalar_read_bytes);
	if (got2 != 0xCAFEBABEu || mmio_selftest_scalar_read_bytes != 4 ||
	    mmio_selftest_scalar_reads != 1)
		SESS_FAIL("dispatcher used a stale record: got 0x%llx bytes=%u reads=%u",
		          (unsigned long long)got2, mmio_selftest_scalar_read_bytes,
		          mmio_selftest_scalar_reads);
	if (!weak_ok)
		SESS_FAIL("registry survived exit+init");
	fprintf(stderr, "THUNK-SELFTEST: session strong lane same_address=1 width=4 PASS\n");
	fprintf(stderr, "THUNK-SELFTEST: PASS\n");
	exit(0);
#undef SESS_FAIL
}
#endif /* NS_MMIO_BACKPATCH */


#endif /* __aarch64__ */
