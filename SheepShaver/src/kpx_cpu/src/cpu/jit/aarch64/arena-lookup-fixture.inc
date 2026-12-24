/* #2927 C4 stages 3b and 3c: taken-bclr and taken-bcctr inline lookup of ARENA targets from
 * ARENA sources, private NS_TEST_JIT_ARENA_LOOKUP fixture (no guest, ROM or media).
 *
 * It maps 1 MiB of host memory at NATMEM_OFFSET + 0x68000000 (the arena's executable alias, from
 * which jit_fetch_ptr fetches arena words) and sets ns_m18_natmem_emu_base for its duration, so
 * real arena PCs compile as HEAVY arena blocks: no entry poll, r24 preloaded into x21 after the
 * chain entry, RMEMBASE = NATMEM_EMU, the production g_direct_arena[] table.  It runs the
 * generated code and checks WHICH exit the taken arm took.  Nothing here touches guest memory.
 *
 * Shape: the source S = `addi r24,r24,2 ; <bclr form>` (so r24 is dirty in x21 at the branch);
 * the target T = `addi r4,r4,1 ; ori r5,r24,0 ; b W` with W never compiled, so a call ends at W.
 *   HIT    r4 == 1, PC == W, r5 == r24 == entry r24 + 2 (x21 at T is the flushed r24)
 *   MISS   r4 == 0, PC == T, r24 == entry r24 + 2 (the dispatcher sees PC = target and the
 *          flushed r24, which is what ns_progress_hwm_record / the Ticks latch read)
 * Forms: blr (the exact-blr shortcut), bgelr cr2 (the 68k dispatch shape, general case-16 path),
 * blrl, bdnzlr; stage 3c: bctr, bgectr cr2, bctrl, bsoctrl cr2 (target in CTR, LR seeded with a
 * sentinel; the four bcctr shapes the 9.2.2 boot runs from arena sources).  Cases per form:
 *   hit           T compiled, nothing pending -> HIT (+LR for LK; bdnzlr: CTR decremented once)
 *   not-taken     conditional forms with the condition false -> not-taken exit, no probe count
 *   flags         spcflags bits 0..3, 5..10, 31 and the unknown bits 12, 20, 30 -> MISS (flags);
 *                 bit 11 (flush request) -> MISS (flush); bit 4 (JIT_EXEC_RETURN) alone -> HIT
 *   flush         the real VM-shadow publish request and the real XLATE alias re-check request
 *                 (the BAT/SDR1 route, ns_xlate_request_jit_flush(2)) -> MISS (flush)
 *   mask          observer mask bits 0, 31, 32, 63 and NS_DOBS_GUEST_TICKS, each alone, armed
 *                 AFTER compile -> MISS (mask)
 *   range-kill    ppc_jit_aarch64_invalidate_range(T, T+4) -> MISS (tag); recompiled with a new
 *                 body, the new body runs (r4 == 3)
 *   pc-kill       jit_bc_invalidate_pc(T) -> MISS (tag)
 *   incomplete    entry chain_code NULL -> MISS (tag)
 *   flush-table   jit_bc_flush() (metadata rollover; the source's bytes stay mapped) -> MISS;
 *                 ppc_jit_aarch64_flush() empties g_direct_arena (white-box)
 *   index         only T+12 compiled -> MISS; with T too, T's body runs, not T+12's
 *   range         targets 0x67fffffc and 0x68100000 (one word outside each end; a block at
 *                 0x68000000 is compiled so a low-end off-by-one would HIT it) and a RAM target
 *                 -> MISS (range)
 *   dispatch-eq   the miss's register file, then T run through its ABI entry as the
 *                 dispatcher would, equals the hit's register file (x21/r24 included)
 *   bcctr only    hit keeps CTR and (non-LK) LR; a miss runs the bridge: PC = T, CTR kept,
 *                 LR = pc+4 only for LK (also when not taken); CTR = T|2 still hits T (NIA
 *                 masks bits 0-1); CTR = T|1 (Mixed Mode) never hits and moves no counter
 * Plus, once: source/kind white-box (0x68000000 and 0x680ffffc are arena sites, 0x67fffffc and
 * 0x68100000 are not; a RAM source with an arena target emits no arena probe and moves no arena
 * counter); rollback (NS_JIT_JUMP_CACHE_ARENA latched 0: no arena site, refused_switch counted,
 * MISS, and the emitted words equal the words emitted with the whole jump cache off, i.e. main's
 * pre-3b arena exit); VM-shadow refusal (published flag: no site, refused_vm_shadow counted);
 * the real check_spcflags reaches the UI-AUTH service point; and the #2995/#3003
 * guest-clock cases on arena targets (stream through the producer with every entry a would-be
 * hit: misses by mask until P, fires once at P, hits after; control with the bit forced clear:
 * the hit hides P; a direct arena chain reads no mask and neither fires nor releases; bound:
 * past NS_GUEST_TICKS_ROUTE_BOUND the bit is abandoned and arena entries hit).
 * Stage 3c adds: bcctr kind white-box (ends, outside, site observer, its own switch refuses
 * bcctr alone, the 3b switch refuses both), bcctr refusal under every refusing environment,
 * bcctr rollback words (NS_JIT_JUMP_CACHE_ARENA_BCCTR=0 and NS_JIT_JUMP_CACHE_ARENA=0 both equal
 * the cache-off words), bcctr VM-shadow refusal, and the guest-clock stream and control through
 * a bcctr edge.
 * Every miss must advance exactly its reason's counter of the probe that ran (bclr or bcctr
 * words, never both), every hit that probe's hit counter.
 * Says nothing about interrupt delivery or speed in a boot (no dispatcher runs here), nor about
 * NewClassic (refused by its own predicate; the runner covers it by environment). */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include <sys/mman.h>
extern "C" uint64_t ns_ui_auth_service_calls(void);   /* ppc-cpu.cpp */
#endif
bool ppc_jit_aarch64_test_arena_lookup(uint8_t *ram, size_t size, powerpc_registers *regs,
                                       bool (*check_spcflags)(int depth))
{ JitCompilerState jit{};
#if defined(PPC_JIT_STANDALONE_HARNESS) || !defined(NATMEM_OFFSET)
	(void)ram; (void)size; (void)regs; (void)check_spcflags;
	fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] needs the full binary (NATMEM arena alias)\n");
	return false;
#else
	const uint32_t AB = 0x68000000u, ASZ = 0x00100000u;
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	uint8_t *const want = (uint8_t *)(uintptr_t)((uint64_t)NATMEM_OFFSET + AB);
	void *map = mmap(want, ASZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (map == MAP_FAILED || map != (void *)want) {
		if (map != MAP_FAILED) munmap(map, ASZ);
		fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] FAIL reason=arena-alias-unavailable\n");
		return false;
	}
	uint8_t *const arena = (uint8_t *)map;
	const uint32_t S = AB + 0x00060000u, T = AB + 0x00070000u, W = T + 0x100u;
	const uint32_t S_RAM = base + 0x00300000u, RAM_T = base + 0x00310000u;
	const uint32_t P = 0x50012e72u;   /* shaped like the real v02.28 Ticks producer r24 */
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = (at >= AB && at < AB + ASZ) ? arena + (at - AB) : ram + (at - base);
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	bool ok = true;
	char why[128];
	auto require = [&](bool c, const char *w) {
		if (!c) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] FAIL reason=%s\n", w);
		ok = ok && c;
		return c;
	};
	/* saved global state, all restored below */
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4], saved_r24 = raw[PPCR_GPR(24) / 4];
	const uint64_t saved_emu = ns_m18_natmem_emu_base;
	const int saved_enabled = s_ilk_enabled, saved_arena = s_ilk_arena_enabled;
	const int saved_arena_bcctr = s_ilk_arena_bcctr_enabled;
	const int saved_arena_flat = s_ilk_arena_flat_enabled;
	const int saved_mutant = s_arena_flat_mutant;
	const int saved_pin = s_arena_pin_gprs_enabled;
	const int saved_pin_mutant = s_arena_pin_mutant;
	const int saved_lr_fwd = s_lr_forward_enabled;
	const int saved_arena_xl = s_arena_xl_hoist_enabled;
	const int saved_disp_opt = s_arena_disp_opt_enabled;
	const int saved_bcctr_ft = s_arena_bcctr_ft_enabled;
	const bool saved_bcctr_noxl = s_arena_bcctr_ft_allow_no_xlate;
	const uint32_t saved_shadow = ns_m18_vm_shadow_active_flag;
	s_arena_flat_mutant = ARENA_FLAT_MUT_NONE;
	s_arena_pin_mutant = ARENA_PIN_MUT_NONE;
	if (const char *m = getenv("NS_TEST_JIT_ARENA_LOOKUP_MUTANT"); m && *m) {
		if (!strcmp(m, "arena_flat_drop_inval_range")) s_arena_flat_mutant = ARENA_FLAT_MUT_DROP_INVAL_RANGE;
		else if (!strcmp(m, "arena_flat_drop_inval_pc")) s_arena_flat_mutant = ARENA_FLAT_MUT_DROP_INVAL_PC;
		else if (!strcmp(m, "arena_flat_admit_incomplete")) s_arena_flat_mutant = ARENA_FLAT_MUT_ADMIT_INCOMPLETE;
		else if (!strcmp(m, "arena_flat_drop_flush")) s_arena_flat_mutant = ARENA_FLAT_MUT_DROP_FLUSH;
		else if (!strcmp(m, "pin_drop_codestart_preload")) s_arena_pin_mutant = ARENA_PIN_MUT_DROP_CODESTART_PRELOAD;
		else if (!strcmp(m, "pin_drop_post_ldp_store")) s_arena_pin_mutant = ARENA_PIN_MUT_DROP_POST_LDP_STORE;
		else if (!strcmp(m, "pin_drop_miss_store")) s_arena_pin_mutant = ARENA_PIN_MUT_DROP_MISS_STORE;
		else if (!strcmp(m, "pin_drop_xlate_slow_store")) s_arena_pin_mutant = ARENA_PIN_MUT_DROP_XLATE_SLOW_STORE;
		else if (!strcmp(m, "pin_update_form_slow_clobber")) s_arena_pin_mutant = ARENA_PIN_MUT_UPDATE_FORM_SLOW_CLOBBER;
		else if (!strcmp(m, "pin_drop_blr_flush_or_materialize")) s_arena_pin_mutant = ARENA_PIN_MUT_DROP_BLR_FLUSH;
		else if (!strcmp(m, "pin_allow_cross_arena_chain")) s_arena_pin_mutant = ARENA_PIN_MUT_ALLOW_CROSS_ARENA_CHAIN;
		else if (!strcmp(m, "lr_fwd_stale")) s_arena_pin_mutant = ARENA_PIN_MUT_LR_FWD_STALE;
		else if (!strcmp(m, "pin_drop_xl_preload")) s_arena_pin_mutant = ARENA_PIN_MUT_DROP_XL_PRELOAD;
		else if (!strcmp(m, "pin_drop_emulop_xl_reload")) s_arena_pin_mutant = ARENA_PIN_MUT_DROP_EMULOP_XL_RELOAD;
		else {
			fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] FAIL reason=unknown-mutant-%s\n", m);
			munmap(map, ASZ);
			return false;
		}
		fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] mutant=%s (%d/%d)\n", m, s_arena_flat_mutant, s_arena_pin_mutant);
	}
	(void)jit_indirect_lookup_arena_flat_enabled();
	(void)jit_arena_pin_gprs_enabled();
	(void)jit_lr_forward_enabled();
	(void)jit_arena_xl_hoist_enabled();
	(void)jit_arena_dispatch_opt_enabled();
	(void)jit_arena_bcctr_ft_enabled();
	uint32_t saved_fires = 0, saved_g60 = 0;
	int saved_unseen = 0;
	ns_test_guest_ticks_state(&saved_fires, &saved_g60, &saved_unseen);
	const uint32_t saved_target = ns_test_guest_ticks_target();
	volatile uint64_t *mask = const_cast<volatile uint64_t *>(ns_dispatch_observe_mask_addr());
	const uint64_t saved_mask = *mask;
	*mask = 0;   /* no dispatcher runs here; see the stage-2 fixture */
	ns_test_guest_ticks_publish(0u, 1);   /* no producer: the ticks bit is not wanted */
	(void)ns_test_dispatch_observe_settle();
	*mask = 0;
	ns_m18_natmem_emu_base = (uint64_t)NATMEM_OFFSET;   /* HEAVY on: arena blocks use this base */
	s_ilk_enabled = 1;
	s_ilk_arena_enabled = 1;
	s_ilk_arena_bcctr_enabled = 1;
	ppc_jit_aarch64_flush();

	enum Outcome { HIT, MISS, NOTTAKEN, OTHER };
	auto compile = [&](uint32_t pc, ppc_jit_block &b) {
		b = {};
		return ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
	};
	/* [0] = the arena bclr probe's words (3b), [1] = the arena bcctr probe's (3c) */
	struct Counts { uint64_t hits[2], miss[2][5]; };
	auto snap = [&]() {
		Counts c;
		c.hits[0] = jit_ilk_arena_hits_total(); c.hits[1] = jit_ilk_arena_bcctr_hits_total();
		for (int i = 0; i < 5; ++i) { c.miss[0][i] = s_ilk_arena_miss[i]; c.miss[1][i] = s_ilk_arena_bcctr_miss[i]; }
		return c;
	};
	auto unchanged = [&](const Counts &a) {
		const Counts b = snap();
		bool same = true;
		for (int k = 0; k < 2; ++k) {
			same = same && b.hits[k] == a.hits[k];
			for (int i = 0; i < 5; ++i) same = same && b.miss[k][i] == a.miss[k][i];
		}
		return same;
	};
	/* the probe whose words moved() expects to move: the bclr one unless a bcctr case sets it */
	bool ctr_probe = false;
	auto moved = [&](const Counts &a, int reason) {   /* exactly one counter, by one; -1 = hit */
		const Counts b = snap();
		uint64_t total = 0;
		for (int k = 0; k < 2; ++k) {
			total += b.hits[k] - a.hits[k];
			for (int i = 0; i < 5; ++i) total += b.miss[k][i] - a.miss[k][i];
		}
		const int k = ctr_probe ? 1 : 0;
		const bool which = reason < 0 ? b.hits[k] == a.hits[k] + 1 : b.miss[k][reason] == a.miss[k][reason] + 1;
		return total == 1 && which;
	};
	const uint32_t R24 = 0x50001000u, CR2_LT = 1u << (31 - 8);

	/* An environment that must refuse every arena probe (no-chain, icount verify, a 68k dispatcher
	 * observer, the input-edge trace, NewClassic): the runner arms one; no arena site may appear. */
	const bool refused_env = jit_indirect_lookup_bclr_kind(S, false) != JIT_ILK_ARENA;
	if (refused_env) {
		/* bgelr cr2 (3b) and bgectr cr2 (3c): neither may emit an arena site */
		const uint32_t ops[] = { 0x4c880020u, 0x4ca80420u };
		for (uint32_t op : ops) {
			ppc_jit_aarch64_flush();
			put(S, 0x3b180002u); put(S + 4, op);
			put(T, 0x38840001u); put(T + 4, 0x63050000u); put(T + 8, branch(T + 8, W));
			ppc_jit_block src = {}, tgt = {};
			const uint64_t sites0 = s_ilk_arena_sites_bclr + s_ilk_arena_sites_bcctr;
			const bool built = ppc_jit_aarch64_compile(T, ram, size, &tgt) && ppc_jit_aarch64_compile(S, ram, size, &src) && src.code;
			require(built && s_ilk_arena_sites_bclr + s_ilk_arena_sites_bcctr == sites0 &&
			        jit_indirect_lookup_bcctr_kind(S, false) != JIT_ILK_ARENA, "refused-environment-emitted-a-site");
		}
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] refused-by-environment PASS\n");
	}
	if (!refused_env) {   /* every case below; the body is not re-indented */

	/* ---- white-box: which bclr sites are arena sites -------------------------------------- */
	{
		const uint64_t r0 = s_ilk_arena_refused[JIT_ILK_AREFUSE_NOT_HEAVY];
		require(jit_indirect_lookup_bclr_kind(AB, false) == JIT_ILK_ARENA &&
		        jit_indirect_lookup_bclr_kind(AB + ASZ - 4u, false) == JIT_ILK_ARENA, "kind-arena-ends");
		require(jit_indirect_lookup_bclr_kind(AB - 4u, false) != JIT_ILK_ARENA &&
		        jit_indirect_lookup_bclr_kind(AB + ASZ, false) != JIT_ILK_ARENA, "kind-outside-not-arena");
		require(jit_indirect_lookup_bclr_kind(S, true) == JIT_ILK_NONE &&
		        s_ilk_arena_refused[JIT_ILK_AREFUSE_SITE_OBSERVER] > 0, "kind-site-observer-refused");
		ns_m18_natmem_emu_base = 0;
		require(jit_indirect_lookup_bclr_kind(S, false) == JIT_ILK_NONE &&
		        s_ilk_arena_refused[JIT_ILK_AREFUSE_NOT_HEAVY] == r0 + 1, "kind-not-heavy-refused");
		ns_m18_natmem_emu_base = (uint64_t)NATMEM_OFFSET;
		/* stage 3c: the same decision for bcctr, refusals counted in the bcctr array only */
		const uint64_t b_obs = s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_SITE_OBSERVER];
		const uint64_t b_sw = s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_SWITCH];
		const uint64_t l_obs = s_ilk_arena_refused[JIT_ILK_AREFUSE_SITE_OBSERVER];
		const uint64_t l_sw = s_ilk_arena_refused[JIT_ILK_AREFUSE_SWITCH];
		require(jit_indirect_lookup_bcctr_kind(AB, false) == JIT_ILK_ARENA &&
		        jit_indirect_lookup_bcctr_kind(AB + ASZ - 4u, false) == JIT_ILK_ARENA, "bcctr-kind-arena-ends");
		require(jit_indirect_lookup_bcctr_kind(AB - 4u, false) != JIT_ILK_ARENA &&
		        jit_indirect_lookup_bcctr_kind(AB + ASZ, false) != JIT_ILK_ARENA, "bcctr-kind-outside-not-arena");
		require(jit_indirect_lookup_bcctr_kind(S, true) == JIT_ILK_NONE &&
		        s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_SITE_OBSERVER] == b_obs + 1 &&
		        s_ilk_arena_refused[JIT_ILK_AREFUSE_SITE_OBSERVER] == l_obs, "bcctr-kind-site-observer-refused");
		s_ilk_arena_bcctr_enabled = 0;   /* 3c's own switch: bcctr refused, bclr still an arena site */
		require(jit_indirect_lookup_bcctr_kind(S, false) == JIT_ILK_NONE &&
		        s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_SWITCH] == b_sw + 1 &&
		        jit_indirect_lookup_bclr_kind(S, false) == JIT_ILK_ARENA &&
		        s_ilk_arena_refused[JIT_ILK_AREFUSE_SWITCH] == l_sw, "bcctr-switch-off-alone");
		s_ilk_arena_bcctr_enabled = 1;
		s_ilk_arena_enabled = 0;         /* the 3b switch turns both arena probes off */
		require(jit_indirect_lookup_bcctr_kind(S, false) == JIT_ILK_NONE &&
		        jit_indirect_lookup_bclr_kind(S, false) == JIT_ILK_NONE, "arena-switch-off-both");
		s_ilk_arena_enabled = 1;
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] source kind PASS\n");
	}

	/* ctr: a bcctr form (stage 3c), target in CTR; cr_t / cr_nt: CR making a conditional form
	 * taken / not taken.  The bcctr forms are the four shapes the 9.2.2 boot executes from arena
	 * sources (s0 census): bctr, bgectr cr2 (BO=5, the 68k opcode dispatch), bctrl, and the
	 * condition-only LK form bsoctrl cr2 (0x4d8b0421, BO=12 BI=11). */
	struct Form { const char *name; uint32_t op; bool lk; bool cond; bool dnz; bool ctr; uint32_t cr_t, cr_nt; };
	const uint32_t CR2_SO = 1u << (31 - 11);
	const Form forms[] = {
		{ "blr",     0x4e800020u, false, false, false, false, 0, 0 },        /* exact-blr shortcut */
		{ "bgelr",   0x4c880020u, false, true,  false, false, 0, CR2_LT },   /* bgelr cr2: the 68k dispatch shape */
		{ "blrl",    0x4e800021u, true,  false, false, false, 0, 0 },
		{ "bdnzlr",  0x4e000020u, false, true,  true,  false, 0, 0 },
		{ "bctr",    0x4e800420u, false, false, false, true,  0, 0 },
		{ "bgectr",  0x4ca80420u, false, true,  false, true,  0, CR2_LT },   /* bgectr cr2 */
		{ "bctrl",   0x4e800421u, true,  false, false, true,  0, 0 },
		{ "bsoctrl", 0x4d8b0421u, true,  true,  false, true,  CR2_SO, 0 },   /* bsoctrl cr2 */
	};
	const uint32_t LR0 = 0x12345678u;   /* LR before a bcctr form: written only by LK */
	uint32_t hit_regs[PPCR_SPCFLAGS / 4];
	for (const Form &f : forms) {
		if (!ok) break;   /* a failed case can leave a stale block that must not run */
		ctr_probe = f.ctr;
		auto sites = [&]() { return f.ctr ? s_ilk_arena_sites_bcctr : s_ilk_arena_sites_bclr; };
		auto check = [&](bool c, const char *what) {
			snprintf(why, sizeof why, "%s-%s", f.name, what);
			return require(c, why);
		};
		const uint32_t BR = S + 4u;   /* the bclr's own PC */
		auto run = [&](const ppc_jit_block &b, uint32_t target, uint32_t flags, bool taken = true) {
			raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_GPR(5) / 4] = 0; raw[PPCR_PC / 4] = S;
			raw[PPCR_GPR(24) / 4] = R24;
			raw[PPCR_CR / 4] = f.cond ? (taken ? f.cr_t : f.cr_nt) : 0;
			raw[PPCR_LR / 4] = f.ctr ? LR0 : target;
			raw[PPCR_CTR / 4] = f.ctr ? target : f.dnz ? (taken ? 5u : 1u) : 0x9abcdef0u;
			raw[PPCR_SPCFLAGS / 4] = flags;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			const uint32_t r4 = raw[PPCR_GPR(4) / 4], pc = raw[PPCR_PC / 4], r24 = raw[PPCR_GPR(24) / 4];
			if (r24 != R24 + 2u) return OTHER;   /* the source's r24 update must be in the file */
			if (r4 == 1 && pc == W && raw[PPCR_GPR(5) / 4] == R24 + 2u) return HIT;
			if (r4 == 0 && pc == (target & ~3u)) return MISS;
			if (r4 == 0 && pc == BR + 4u) return NOTTAKEN;
			return OTHER;
		};
		auto seed = [&](uint32_t t_increment) {
			ppc_jit_aarch64_flush();
			put(S, 0x3b180002u);                        /* addi r24,r24,2 */
			put(BR, f.op);
			put(T, 0x38840000u | t_increment);          /* addi r4,r4,n */
			put(T + 4, 0x63050000u);                    /* ori r5,r24,0 (reads x21) */
			put(T + 8, branch(T + 8, W));
			put(T + 12, 0x38840002u);                   /* T+12: addi r4,r4,2 (index case) */
			put(T + 16, 0x63050000u);
			put(T + 20, branch(T + 20, W));
			put(AB, 0x38840007u);                       /* 0x68000000: addi r4,r4,7 ; b W */
			put(AB + 4, branch(AB + 4, W));
		};
		ppc_jit_block src = {}, tgt = {}, low = {};
		Counts c;
		/* hit */
		seed(1);
		const uint64_t sites0 = sites(), other0 = f.ctr ? s_ilk_arena_sites_bclr : s_ilk_arena_sites_bcctr;
		ok = ok && check(compile(T, tgt) && compile(S, src), "compile") &&
		     check(sites() == sites0 + 1 && (f.ctr ? s_ilk_arena_sites_bclr : s_ilk_arena_sites_bcctr) == other0,
		           "one-arena-site");
		c = snap();
		ok = ok && check(run(src, T, 0) == HIT, "hit") && check(moved(c, -1), "hit-counted");
		memcpy(hit_regs, raw, sizeof hit_regs);
		if (f.lk) ok = ok && check(raw[PPCR_LR / 4] == BR + 4u, "lk-writes-lr");
		if (f.dnz) ok = ok && check(raw[PPCR_CTR / 4] == 4u, "ctr-decremented-once-on-hit");
		if (f.ctr) ok = ok && check(raw[PPCR_CTR / 4] == T && (f.lk || raw[PPCR_LR / 4] == LR0),
		                            "bcctr-hit-keeps-ctr-and-lr");
		/* the dispatcher's path: a miss, then T through its ABI entry, must leave the same file */
		{
			s_ilk_arena_enabled = 0;   /* compile-time only: this source gets no probe */
			ppc_jit_block plain = {};
			ppc_jit_aarch64_flush();
			ok = ok && check(compile(T, tgt) && compile(S, plain), "dispatch-eq-compile");
			s_ilk_arena_enabled = 1;
			ok = ok && check(run(plain, T, 0) == MISS, "dispatch-eq-miss");
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)tgt.code, regs);   /* the dispatcher's call of T */
			bool same = memcmp(hit_regs, raw, sizeof hit_regs) == 0;
			if (!same)
				for (unsigned w = 0; w < PPCR_SPCFLAGS / 4; ++w)
					if (hit_regs[w] != raw[w]) {
						fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] diff word=%u hit=%08x dispatched=%08x\n",
						        w, hit_regs[w], raw[w]);
						break;
					}
			ok = ok && check(same, "hit-equals-miss-then-dispatch");
			seed(1);
			ok = ok && check(compile(T, tgt) && compile(S, src), "recompile");
		}
		if (f.cond) {
			c = snap();
			ok = ok && check(run(src, T, 0, false) == NOTTAKEN, "not-taken") && check(unchanged(c), "not-taken-no-probe");
			if (f.ctr && f.lk)   /* ISA: LK writes LR whether or not the branch is taken */
				ok = ok && check(raw[PPCR_LR / 4] == BR + 4u, "not-taken-lk-writes-lr");
		}
		if (f.ctr) {
			/* a miss (here: a flag pending) runs today's bridge: PC = CTR & ~3, LR = pc+4 only
			 * for LK, CTR untouched -- the state the dispatcher saw before 3c */
			c = snap();
			ok = ok && check(run(src, T, 1u << 1) == MISS, "bcctr-miss") && check(moved(c, JIT_ILK_MISS_FLAGS), "bcctr-miss-counted") &&
			     check(raw[PPCR_CTR / 4] == T && raw[PPCR_LR / 4] == (f.lk ? BR + 4u : LR0), "bcctr-miss-ctr-lr");
			/* CTR bit 1 is not a flag: NIA = CTR & ~3, the same block, a hit */
			c = snap();
			ok = ok && check(run(src, T | 2u, 0) == HIT && moved(c, -1), "bcctr-ctr-bit1-masked");
			/* ...and the PC the hit PUBLISHES is the masked T.  T's own exits overwrite PPCR_PC,
			 * so the case above cannot see it; but a host fault in T's first instructions is
			 * resolved from PPCR_PC, so T|2 there would be wrong.  T's chain entry is pointed at
			 * a stub that returns without storing a PC (a bare epilogue: the source's frame is
			 * still pushed at a chain entry), so PPCR_PC after the call is what the hit stored. */
			if (ok) {
				struct jit_bc_entry *e = g_direct_arena[(T - AB) >> 2];
				ok = ok && check(e && e->chain_code, "bcctr-pc-stub-entry");
				if (ok) {
					uint32_t *saved_cc = e->chain_code;
					jit_cache_begin_write();
					jit.emit.code_ptr = jit_cache_wp;
					uint32_t *stub = jit.emit.code_ptr;
					emit_bare_epilogue(jit);
					const size_t stub_bytes = (size_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)stub);
					jit_cache_wp = jit.emit.code_ptr;
					jit_cache_flush(stub, stub_bytes);
					jit_cache_end_write(stub, stub_bytes);
					e->chain_code = stub;
					s_direct_arena_chain_block.chain_table[(T - AB) >> 2] = stub;
					fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] RUNNING case=%s-published-pc\n", f.name);
					c = snap();
					raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S; raw[PPCR_GPR(24) / 4] = R24;
					raw[PPCR_CR / 4] = f.cond ? f.cr_t : 0; raw[PPCR_LR / 4] = LR0; raw[PPCR_CTR / 4] = T | 2u;
					raw[PPCR_SPCFLAGS / 4] = 0;
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)src.code, regs);
					raw[PPCR_SPCFLAGS / 4] = saved_flags;
					ok = ok && check(moved(c, -1) && raw[PPCR_GPR(4) / 4] == 0 && raw[PPCR_PC / 4] == T,
					                 "bcctr-hit-publishes-masked-pc");
					fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] DONE case=%s-published-pc\n", f.name);
					e->chain_code = saved_cc;
					s_direct_arena_chain_block.chain_table[(T - AB) >> 2] = saved_cc;
				}
			}
			/* a miss with CTR = T|2 (flag pending): the bridge publishes PC = T */
			c = snap();
			ok = ok && check(run(src, T | 2u, 1u << 1) == MISS && raw[PPCR_PC / 4] == T &&
			                 moved(c, JIT_ILK_MISS_FLAGS), "bcctr-miss-ctr-bit1-pc");
			/* odd CTR (Mixed Mode): the bridge before the probe reads anything -- no hit, no
			 * probe counter moves, T's body never runs */
			fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] RUNNING case=%s-odd-ctr\n", f.name);
			c = snap();
			const Outcome odd = run(src, T | 1u, 0);
			ok = ok && check(odd != HIT && raw[PPCR_GPR(4) / 4] == 0 && unchanged(c), "odd-ctr-stays-in-c");
			fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] DONE case=%s-odd-ctr\n", f.name);
		}
		/* flags: every bit but JIT_EXEC_RETURN; bit 11 is the flush wake.  Bits 12, 20 and 30 are
		 * UNKNOWN flags (no SPCFLAG_ define): held set they must still give a bounded miss with
		 * PC = target and return to C (a probe that spun on one would hang here; the runner's
		 * timeout fails that as an assertion), the degrade-to-C behaviour #3014's review VERIFIED
		 * on whole boots with bit 12 held set. */
		const uint32_t flag_bits[] = { 1u << 0, 1u << 1, 1u << 2, 1u << 3, 1u << 5, 1u << 6, 1u << 7,
		                               1u << 8, 1u << 9, 1u << 10, 1u << 12, 1u << 20, 1u << 30,
		                               1u << 31 };
		for (uint32_t bit : flag_bits) {
			char what[32];
			snprintf(what, sizeof what, "flag-%08x", bit);
			c = snap();
			ok = ok && check(run(src, T, bit) == MISS, what) && check(moved(c, JIT_ILK_MISS_FLAGS), what);
		}
		c = snap();
		ok = ok && check(run(src, T, 1u << 11) == MISS, "flag-bit11") && check(moved(c, JIT_ILK_MISS_FLUSH), "flag-bit11-counted");
		c = snap();
		ok = ok && check(run(src, T, 1u << 4) == HIT, "exec-return-alone-hits") && check(moved(c, -1), "exec-return-counted");
		{   /* the real requests: VM-shadow publish, and the XLATE alias re-check (BAT/SDR1 route) */
			const uint32_t saved_latch = ns_m18_vm_shadow_jit_flush_pending;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ns_m18_vm_shadow_request_jit_flush();
			uint32_t raised = raw[PPCR_SPCFLAGS / 4];
			c = snap();
			ok = ok && check((raised & (1u << 11)) != 0 && run(src, T, raised) == MISS, "vm-shadow-request") &&
			     check(moved(c, JIT_ILK_MISS_FLUSH), "vm-shadow-request-counted");
			ns_m18_vm_shadow_jit_flush_pending = saved_latch;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ns_xlate_request_jit_flush(2u);
			raised = raw[PPCR_SPCFLAGS / 4];
			c = snap();
			ok = ok && check((raised & (1u << 11)) != 0 && run(src, T, raised) == MISS, "alias-recheck-request") &&
			     check(moved(c, JIT_ILK_MISS_FLUSH), "alias-recheck-request-counted");
			ns_xlate_request_jit_flush(0u);
		}
		/* mask: the full 64-bit word, read at run time (armed after compile) */
		const uint64_t mask_bits[] = { 1ull << 0, 1ull << 31, 1ull << 32, 1ull << 63, (uint64_t)NS_DOBS_GUEST_TICKS };
		for (uint64_t mb : mask_bits) {
			char what[40];
			snprintf(what, sizeof what, "mask-%016llx", (unsigned long long)mb);
			*mask = mb;
			c = snap();
			ok = ok && check(run(src, T, 0) == MISS, what) && check(moved(c, JIT_ILK_MISS_MASK), what);
			*mask = 0;
		}
		c = snap();
		ok = ok && check(run(src, T, 0) == HIT && moved(c, -1), "hit-after-mask-cleared");
		/* range kill, then a new body */
		ppc_jit_aarch64_invalidate_range(T, T + 4u);
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "range-kill") && check(moved(c, JIT_ILK_MISS_TAG), "range-kill-counted");
		put(T, 0x38840003u);
		ok = ok && check(compile(T, tgt), "range-kill-recompile");
		raw[PPCR_GPR(4) / 4] = 0;
		run(src, T, 0);
		ok = ok && check(raw[PPCR_GPR(4) / 4] == 3u && raw[PPCR_PC / 4] == W, "range-kill-new-body-runs");
		/* single-PC kill */
		jit_bc_invalidate_pc(T);
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "pc-kill") && check(moved(c, JIT_ILK_MISS_TAG), "pc-kill-counted");
		/* incomplete entry: chain_code NULL (a probe that followed it would crash here) */
		seed(1);
		ok = ok && check(compile(T, tgt) && compile(S, src), "incomplete-compile");
		{
			struct jit_bc_entry *e = g_direct_arena[(T - AB) >> 2];
			ok = ok && check(e && e->chain_code, "incomplete-entry-present");
			if (ok) {
				uint32_t *saved_code = e->code, *saved_end = e->code_end, *saved_cc = e->chain_code;
				const int saved_n = e->n_insns;
				jit_bc_insert(T, saved_code, saved_end, saved_cc, false, saved_n);
				fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] RUNNING case=%s-incomplete\n", f.name);
				c = snap();
				ok = ok && check(run(src, T, 0) == MISS, "incomplete") && check(moved(c, JIT_ILK_MISS_TAG), "incomplete-counted");
				fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] DONE case=%s-incomplete\n", f.name);
				jit_bc_insert(T, saved_code, saved_end, saved_cc, true, saved_n);
			}
		}
		/* metadata flush: the table is cleared, the source's bytes stay mapped */
		jit_bc_flush();
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "meta-flush") && check(moved(c, JIT_ILK_MISS_TAG), "meta-flush-counted");
		/* index: only T+12 compiled; then T too */
		seed(1);
		ok = ok && check(compile(T + 12u, tgt) && compile(S, src), "index-compile");
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "index-neighbour-miss") && check(moved(c, JIT_ILK_MISS_TAG), "index-counted");
		ok = ok && check(compile(T, tgt), "index-compile-T");
		ok = ok && check(run(src, T, 0) == HIT, "index-own-body");
		/* range: one word outside each end of the arena, and a RAM target; the low end is armed
		 * with a compiled block at 0x68000000 so a base off by one word would HIT it */
		ok = ok && check(compile(AB, low), "range-low-block");
		{
			const uint32_t outside[] = { AB - 4u, AB + ASZ, RAM_T };
			for (uint32_t tg : outside) {
				char what[40];
				snprintf(what, sizeof what, "range-%08x", tg);
				c = snap();
				ok = ok && check(run(src, tg, 0) == MISS, what) && check(moved(c, JIT_ILK_MISS_RANGE), what);
			}
		}
		/* full flush empties the table (white-box) */
		ppc_jit_aarch64_flush();
		{
			bool empty = true;
			for (uint32_t i = 0; i < JIT_DIRECT_ARENA_SIZE && empty; ++i)
				empty = g_direct_arena[i] == NULL && s_direct_arena_chain_block.chain_table[i] == NULL;
			ok = ok && check(empty, "full-flush-empties-table");
		}
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] form=%s PASS\n", f.name);
	}
	ctr_probe = false;

	/* ---- a RAM source with an arena target: no arena probe, no arena counter -------------- */
	if (ok) {
		ppc_jit_aarch64_flush();
		put(S_RAM, 0x4e800020u);
		put(T, 0x38840001u); put(T + 4, 0x63050000u); put(T + 8, branch(T + 8, W));
		ppc_jit_block src = {}, tgt = {};
		const uint64_t sites0 = s_ilk_arena_sites_bclr;
		require(compile(T, tgt) && compile(S_RAM, src) && s_ilk_arena_sites_bclr == sites0, "ram-source-no-arena-site");
		const Counts c = snap();
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S_RAM; raw[PPCR_LR / 4] = T; raw[PPCR_SPCFLAGS / 4] = 0;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)src.code, regs);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		require(raw[PPCR_GPR(4) / 4] == 0 && raw[PPCR_PC / 4] == T && unchanged(c), "ram-source-takes-todays-exit");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] ram source PASS\n");
	}

	/* the arena seed used by the remaining cases: bgelr cr2 (the production shape), or with
	 * `ctr` bgectr cr2 (stage 3c's production shape); CR = 0 makes either taken */
	auto seed_bgelr = [&](bool ctr = false) {
		ppc_jit_aarch64_flush();
		put(S, 0x3b180002u); put(S + 4, ctr ? 0x4ca80420u : 0x4c880020u);
		put(T, 0x38840001u); put(T + 4, 0x63050000u); put(T + 8, branch(T + 8, W));
	};
	auto entry = [&](const ppc_jit_block &b, uint32_t r24, bool dispatch) {
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S; raw[PPCR_CR / 4] = 0;
		raw[PPCR_GPR(24) / 4] = r24; raw[PPCR_LR / 4] = T; raw[PPCR_CTR / 4] = T; raw[PPCR_SPCFLAGS / 4] = 0;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		const uint32_t r4 = raw[PPCR_GPR(4) / 4], npc = raw[PPCR_PC / 4];
		if (r4 == 1 && npc == W) return HIT;
		if (r4 == 0 && npc == T) {
			if (dispatch)   /* the dispatcher's ns_progress_hwm_record call for T's entry */
				ns_test_guest_ticks_dispatch(raw[PPCR_GPR(24) / 4], npc);
			return MISS;
		}
		return OTHER;
	};

	/* ---- rollback: the arena switch off emits no probe, and main's pre-3b exit ------------- */
	if (ok) {
		seed_bgelr();
		ppc_jit_block on = {}, off = {}, cacheoff = {}, tgt = {};
		require(compile(T, tgt) && compile(S, on), "rollback-on-compile");
		std::vector<uint32_t> w_off, w_cacheoff;
		const uint64_t sites0 = s_ilk_arena_sites_bclr, r0 = s_ilk_arena_refused[JIT_ILK_AREFUSE_SWITCH];
		s_ilk_arena_enabled = 0;
		ppc_jit_aarch64_flush();
		require(compile(T, tgt) && compile(S, off), "rollback-off-compile");
		require(s_ilk_arena_sites_bclr == sites0 && s_ilk_arena_refused[JIT_ILK_AREFUSE_SWITCH] == r0 + 1,
		        "rollback-no-site-refused-counted");
		w_off.assign((const uint32_t *)off.code, (const uint32_t *)off.code + off.code_size / 4);
		const Counts c = snap();
		require(entry(off, R24, false) == MISS && unchanged(c), "rollback-takes-todays-exit");
		s_ilk_arena_enabled = 1;
		s_ilk_enabled = 0;   /* the whole jump cache off: what main emitted for every arena bclr */
		ppc_jit_aarch64_flush();
		require(compile(T, tgt) && compile(S, cacheoff), "rollback-cacheoff-compile");
		w_cacheoff.assign((const uint32_t *)cacheoff.code, (const uint32_t *)cacheoff.code + cacheoff.code_size / 4);
		s_ilk_enabled = 1;
		/* words are position-dependent only through PC-relative branches inside the block, which
		 * have the same offsets in both compiles; absolute addresses (counters, tables) are the
		 * same statics */
		require(w_off == w_cacheoff && !w_off.empty(), "rollback-words-equal-cache-off");
		require(on.code_size != off.code_size, "rollback-on-differs");
		fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] rollback words=%zu (probe on: %u bytes, off: %u bytes)\n",
		        w_off.size(), (unsigned)on.code_size, (unsigned)off.code_size);
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] rollback PASS\n");
	}
	/* ---- rollback of 3c alone: NS_JIT_JUMP_CACHE_ARENA_BCCTR=0 emits main's arena bcctr ----- */
	if (ok) {
		seed_bgelr(true);
		ppc_jit_block on = {}, off = {}, cacheoff = {}, arenaoff = {}, tgt = {};
		require(compile(T, tgt) && compile(S, on), "bcctr-rollback-on-compile");
		std::vector<uint32_t> w_off, w_cacheoff, w_arenaoff;
		const uint64_t sites0 = s_ilk_arena_sites_bcctr, r0 = s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_SWITCH];
		s_ilk_arena_bcctr_enabled = 0;
		ppc_jit_aarch64_flush();
		require(compile(T, tgt) && compile(S, off), "bcctr-rollback-off-compile");
		require(s_ilk_arena_sites_bcctr == sites0 && s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_SWITCH] == r0 + 1,
		        "bcctr-rollback-no-site-refused-counted");
		w_off.assign((const uint32_t *)off.code, (const uint32_t *)off.code + off.code_size / 4);
		const Counts c = snap();
		require(entry(off, R24, false) == MISS && unchanged(c), "bcctr-rollback-takes-todays-exit");
		s_ilk_arena_bcctr_enabled = 1;
		s_ilk_arena_enabled = 0;   /* the 3b switch: both arena probes off, same words */
		ppc_jit_aarch64_flush();
		require(compile(T, tgt) && compile(S, arenaoff), "bcctr-rollback-arenaoff-compile");
		w_arenaoff.assign((const uint32_t *)arenaoff.code, (const uint32_t *)arenaoff.code + arenaoff.code_size / 4);
		s_ilk_arena_enabled = 1;
		s_ilk_enabled = 0;   /* the whole jump cache off: what main emitted for every arena bcctr */
		ppc_jit_aarch64_flush();
		require(compile(T, tgt) && compile(S, cacheoff), "bcctr-rollback-cacheoff-compile");
		w_cacheoff.assign((const uint32_t *)cacheoff.code, (const uint32_t *)cacheoff.code + cacheoff.code_size / 4);
		s_ilk_enabled = 1;
		require(w_off == w_cacheoff && w_arenaoff == w_cacheoff && !w_off.empty(), "bcctr-rollback-words-equal-cache-off");
		require(on.code_size != off.code_size, "bcctr-rollback-on-differs");
		fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] bcctr rollback words=%zu (probe on: %u bytes, off: %u bytes)\n",
		        w_off.size(), (unsigned)on.code_size, (unsigned)off.code_size);
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] bcctr rollback PASS\n");
	}

	/* ---- VM-shadow published: no probe compiles (#2982 keeps the MRT hooks per entry) ------ */
	for (int ctr = 0; ctr < 2 && ok; ++ctr) {   /* bgelr cr2, then bgectr cr2 (3c) */
		seed_bgelr(ctr != 0);
		ppc_jit_block src = {}, tgt = {};
		uint64_t *const refused = ctr ? s_ilk_arena_bcctr_refused : s_ilk_arena_refused;
		const uint64_t sites0 = s_ilk_arena_sites_bclr + s_ilk_arena_sites_bcctr, r0 = refused[JIT_ILK_AREFUSE_VM_SHADOW];
		ns_m18_vm_shadow_active_flag = 1;
		const bool built = compile(T, tgt) && compile(S, src);
		ns_m18_vm_shadow_active_flag = saved_shadow;
		require(built && s_ilk_arena_sites_bclr + s_ilk_arena_sites_bcctr == sites0 &&
		        refused[JIT_ILK_AREFUSE_VM_SHADOW] == r0 + 1, ctr ? "bcctr-vm-shadow-no-site" : "vm-shadow-no-site");
		const Counts c = snap();
		require(entry(src, R24, false) == MISS && unchanged(c), ctr ? "bcctr-vm-shadow-todays-exit" : "vm-shadow-todays-exit");
		if (ok && ctr) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] vm-shadow refusal PASS\n");
	}

	/* ---- UI-AUTH's service point: the real check_spcflags reaches ns_ui_auth_service ------- */
	if (ok && check_spcflags) {
		const uint64_t calls0 = ns_ui_auth_service_calls();
		raw[PPCR_SPCFLAGS / 4] = 1u << 1;   /* SPCFLAG_CPU_TRIGGER_INTERRUPT: the 60 Hz tick's wake */
		const bool cont = check_spcflags(1);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		const uint64_t calls1 = ns_ui_auth_service_calls();
		raw[PPCR_SPCFLAGS / 4] = 1u << 4;   /* JIT_EXEC_RETURN alone (standing): no service, no clock */
		(void)check_spcflags(1);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		require(cont && calls1 == calls0 + 1 && ns_ui_auth_service_calls() == calls1,
		        "check-spcflags-reaches-ui-auth-service-on-trigger-only");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] ui-auth service point PASS\n");
	}

	/* ---- guest clock (#2995/#3003 cases on arena targets) --------------------------------- */
	auto fires = [&]() { uint32_t fi, g; int u; ns_test_guest_ticks_state(&fi, &g, &u); return fi; };
	auto bit = [&]() { return (*mask & NS_DOBS_GUEST_TICKS) != 0; };
	if (ok) {
		/* stream: every arena entry would hit; P must still be seen, exactly once */
		seed_bgelr();
		ppc_jit_block src = {}, tgt = {};
		require(compile(T, tgt) && compile(S, src), "clock-compile");
		ns_test_guest_ticks_publish(P, 1);
		(void)ns_test_dispatch_observe_settle();
		require(bit(), "clock-bit-held");
		const uint32_t walk[] = { P - 4u, P - 2u, P, P + 2u, P + 4u };   /* r24 at T */
		for (uint32_t at : walk) {
			const Counts c = snap();
			const Outcome o = entry(src, at - 2u, true);
			snprintf(why, sizeof why, "clock-stream-%+d", (int)(at - P));
			if (at < P)
				require(o == MISS && moved(c, JIT_ILK_MISS_MASK) && fires() == 0 && bit(), why);
			else if (at == P)
				require(o == MISS && moved(c, JIT_ILK_MISS_MASK) && fires() == 1 && !bit() && *mask == 0, why);
			else
				require(o == HIT && moved(c, -1) && fires() == 1, why);
		}
		ns_test_guest_ticks_dispatch(P, T);
		require(fires() == 1, "clock-fires-exactly-once");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] clock stream PASS\n");
	}
	if (ok) {
		/* stage 3c: the same stream where every entry arrives through a taken arena bcctr
		 * (bgectr cr2).  Whether the real producer is ever entered that way does not matter:
		 * the bcctr probe reads the same mask word, so it must miss until P exactly like bclr. */
		seed_bgelr(true);
		ppc_jit_block src = {}, tgt = {};
		require(compile(T, tgt) && compile(S, src), "clock-bcctr-compile");
		ns_test_guest_ticks_publish(P, 1);
		(void)ns_test_dispatch_observe_settle();
		const uint32_t f0 = fires();
		require(bit(), "clock-bcctr-bit-held");
		ctr_probe = true;
		const uint32_t walk[] = { P - 4u, P - 2u, P, P + 2u };
		for (uint32_t at : walk) {
			const Counts c = snap();
			const Outcome o = entry(src, at - 2u, true);
			snprintf(why, sizeof why, "clock-bcctr-stream-%+d", (int)(at - P));
			if (at < P)
				require(o == MISS && moved(c, JIT_ILK_MISS_MASK) && fires() == f0 && bit(), why);
			else if (at == P)
				require(o == MISS && moved(c, JIT_ILK_MISS_MASK) && fires() == f0 + 1 && !bit() && *mask == 0, why);
			else
				require(o == HIT && moved(c, -1) && fires() == f0 + 1, why);
		}
		ctr_probe = false;
		/* control: the bit forced clear while unseen -- a bcctr hit hides P too */
		seed_bgelr(true);
		require(compile(T, tgt) && compile(S, src), "clock-bcctr-control-compile");
		ns_test_guest_ticks_publish(P, 1);
		*mask = 0;
		const uint32_t f1 = fires();
		require(entry(src, P - 2u, true) == HIT && fires() == f1, "clock-bcctr-control-hit-hides-producer");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] clock stream bcctr PASS\n");
	}
	if (ok) {
		/* control: with the bit forced clear while unseen, an arena hit hides P (why it exists) */
		seed_bgelr();
		ppc_jit_block src = {}, tgt = {};
		require(compile(T, tgt) && compile(S, src), "clock-control-compile");
		ns_test_guest_ticks_publish(P, 1);
		*mask = 0;
		require(entry(src, P - 2u, true) == HIT && fires() == 0, "clock-control-hit-hides-producer");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] clock control PASS\n");
	}
	if (ok) {
		/* a direct arena->arena chain reads no mask (pre-existing): it neither fires nor releases;
		 * the next probe entry still falls back and fires */
		ns_test_guest_ticks_publish(P, 1);
		ppc_jit_aarch64_flush();
		const uint32_t SC = AB + 0x00050000u;
		put(SC, branch(SC, T));
		put(T, 0x38840001u); put(T + 4, 0x63050000u); put(T + 8, branch(T + 8, W));
		ppc_jit_block chain = {}, tgt = {};
		require(compile(T, tgt) && compile(SC, chain), "clock-chain-compile");
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = SC; raw[PPCR_GPR(24) / 4] = P; raw[PPCR_SPCFLAGS / 4] = 0;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)chain.code, regs);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		require(raw[PPCR_GPR(4) / 4] == 1 && raw[PPCR_PC / 4] == W, "clock-chain-ran-target");
		require(fires() == 0 && bit(), "clock-chain-no-fire-bit-kept");
		seed_bgelr();
		ppc_jit_block src = {};
		require(compile(T, tgt) && compile(S, src) && entry(src, P - 2u, true) == MISS && fires() == 1 && !bit(),
		        "clock-next-probe-entry-fires");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] clock chain PASS\n");
	}
	if (ok) {
		/* bound: past NS_GUEST_TICKS_ROUTE_BOUND the bit is abandoned and arena entries hit; the
		 * latch then sees only C-dispatched entries (under 3b: effectively dead) */
		const unsigned long long B = ns_test_guest_ticks_route_bound();
		seed_bgelr();
		ppc_jit_block src = {}, tgt = {};
		require(compile(T, tgt) && compile(S, src), "clock-bound-compile");
		ns_test_guest_ticks_publish(P, 1);
		(void)ns_test_guest_ticks_route_check(B - 4096u);
		require(bit() && entry(src, P - 4u, true) == MISS && fires() == 0, "clock-bound-held-below");
		(void)ns_test_guest_ticks_route_check(B);
		require(!bit() && ns_test_guest_ticks_route_abandoned(-1), "clock-bound-abandoned");
		require(entry(src, P - 2u, true) == HIT && fires() == 0, "clock-bound-arena-hit-hides-producer");
		(void)ns_test_guest_ticks_route_abandoned(0);
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] clock bound PASS\n");
	}

	if (ok) {
		/* #3493 Step 1: flat mode emits strictly fewer bytes than legacy mode and both HIT identically. */
		const int prev_flat = s_ilk_arena_flat_enabled;
		seed_bgelr();
		ppc_jit_block b_flat = {}, b_leg = {}, tgt = {};
		s_ilk_arena_flat_enabled = 1;
		require(compile(T, tgt) && compile(S, b_flat), "flat-toggle-on-compile");
		const Counts c1 = snap();
		const uint64_t fp0 = jit_fastpath_hits();
		require(entry(b_flat, R24, false) == HIT && moved(c1, -1), "flat-toggle-on-hit");
		/* Telemetry regression check: jit_fastpath_hits() and [HB] ilk_arena_hits= must both
		 * include s_direct_arena_chain_block hits (not 0 when flat mode serves the hit). */
		const uint64_t fp1 = jit_fastpath_hits();
		const uint64_t want_arena_hb = jit_ilk_arena_hits_total() + jit_ilk_arena_bcctr_hits_total();
		char hb_buf[256] = {}, hb_want[64] = {};
		ppc_jit_aarch64_indirect_lookup_hb(hb_buf, sizeof hb_buf);
		snprintf(hb_want, sizeof hb_want, " ilk_arena_hits=%llu", (unsigned long long)want_arena_hb);
		require(fp1 == fp0 + 1 && want_arena_hb > 0 && strstr(hb_buf, hb_want) != NULL,
		        "flat-telemetry-hb-and-fastpath");
		s_ilk_arena_flat_enabled = 0;
		ppc_jit_aarch64_flush();
		require(compile(T, tgt) && compile(S, b_leg), "flat-toggle-off-compile");
		const Counts c0 = snap();
		require(entry(b_leg, R24, false) == HIT && moved(c0, -1), "flat-toggle-off-hit");
		require(b_flat.code_size < b_leg.code_size, "flat-smaller-than-legacy");
		s_ilk_arena_flat_enabled = prev_flat;
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] flat vs legacy PASS (flat=%u bytes legacy=%u bytes)\n",
		                (unsigned)b_flat.code_size, (unsigned)b_leg.code_size);
	}

	if (ok) {
		/* #3493 Step 2 + #36: arena GPR pinning (r24->x21, r27->x22, r29->x23, r3->x24, r4->x25),
		 * cross-block XLATE MSR/TLB hoist, and mtlr->bclr/blr forwarding tests + mutants. */
		struct ArenaCallBridge {
			__attribute__((noinline)) static void call_poison_pins(void *fn, void *r) {
				__asm__ volatile(
					"stp x21, x22, [sp, #-16]!\n"
					"stp x23, x24, [sp, #-16]!\n"
					"stp x25, x26, [sp, #-16]!\n"
					"stp %[fn], %[r], [sp, #-16]!\n"
					"ldp x16, x0, [sp], #16\n"
					"mov x21, #0xdead\n mov x22, #0xbeef\n mov x23, #0xcafe\n mov x24, #0xbabe\n"
					"mov x25, #0xfeed\n mov w12, #-2\n"
					"blr x16\n"
					"ldp x25, x26, [sp], #16\n"
					"ldp x23, x24, [sp], #16\n"
					"ldp x21, x22, [sp], #16\n"
					:
					: [fn] "r"(fn), [r] "r"(r)
					: "x0","x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11",
					  "x12","x13","x14","x15","x16","x17",
#if !defined(__APPLE__)
					  "x18",
#endif
					  "x21","x22","x23","x24","x25",
					  "x30","memory","cc");
			}
		};
		/* 1. code_start preload for all 5 pinned GPRs (kills pin_drop_codestart_preload) */
		{
			ppc_jit_aarch64_flush();
			put(T, 0x38b80001u);      /* addi r5, r24, 1 */
			put(T + 4, 0x38db0002u);  /* addi r6, r27, 2 */
			put(T + 8, 0x38fd0003u);  /* addi r7, r29, 3 */
			put(T + 12, 0x39030004u); /* addi r8, r3, 4 */
			put(T + 16, 0x39240005u); /* addi r9, r4, 5 */
			put(T + 20, branch(T + 20, W));
			ppc_jit_block bt = {};
			require(compile(T, bt), "pin-preload-compile");
			raw[PPCR_GPR(24) / 4] = 0x1000u; raw[PPCR_GPR(27) / 4] = 0x2000u;
			raw[PPCR_GPR(29) / 4] = 0x3000u; raw[PPCR_GPR(3) / 4] = 0x4000u;
			raw[PPCR_GPR(4) / 4] = 0x5000u;
			raw[PPCR_GPR(5) / 4] = raw[PPCR_GPR(6) / 4] = raw[PPCR_GPR(7) / 4] = 0;
			raw[PPCR_GPR(8) / 4] = raw[PPCR_GPR(9) / 4] = 0;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ArenaCallBridge::call_poison_pins((void *)bt.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_GPR(5) / 4] == 0x1001u && raw[PPCR_GPR(6) / 4] == 0x2002u &&
			        raw[PPCR_GPR(7) / 4] == 0x3003u && raw[PPCR_GPR(8) / 4] == 0x4004u &&
			        raw[PPCR_GPR(9) / 4] == 0x5005u,
			        "pin-codestart-preload");
		}
		/* 2. dirty Block A (all 5 pinned GPRs) -> direct chain -> clean Block B -> exit (kills pin_drop_post_ldp_store) */
		if (ok) {
			ppc_jit_aarch64_flush();
			const uint32_t SA = AB + 0x00061000u, SB = AB + 0x00062000u;
			put(SA, 0x3b180002u);      /* addi r24, r24, 2 */
			put(SA + 4, 0x3b7b0003u);  /* addi r27, r27, 3 */
			put(SA + 8, 0x3bbd0004u);  /* addi r29, r29, 4 */
			put(SA + 12, 0x38630005u); /* addi r3, r3, 5 */
			put(SA + 16, 0x38840006u); /* addi r4, r4, 6 */
			put(SA + 20, branch(SA + 20, SB));
			put(SB, 0x38a50001u);      /* addi r5, r5, 1 (clean on W21..W25) */
			put(SB + 4, branch(SB + 4, W));
			ppc_jit_block ba = {}, bb = {};
			require(compile(SB, bb) && compile(SA, ba), "pin-post-ldp-compile");
			raw[PPCR_GPR(24) / 4] = 0x1000u; raw[PPCR_GPR(27) / 4] = 0x2000u;
			raw[PPCR_GPR(29) / 4] = 0x3000u; raw[PPCR_GPR(3) / 4] = 0x4000u;
			raw[PPCR_GPR(4) / 4] = 0x5000u; raw[PPCR_GPR(5) / 4] = 0; raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)ba.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_GPR(5) / 4] == 1u && raw[PPCR_PC / 4] == W &&
			        raw[PPCR_GPR(24) / 4] == 0x1002u && raw[PPCR_GPR(27) / 4] == 0x2003u &&
			        raw[PPCR_GPR(29) / 4] == 0x3004u && raw[PPCR_GPR(3) / 4] == 0x4005u &&
			        raw[PPCR_GPR(4) / 4] == 0x5006u,
			        "pin-post-ldp-store");
		}
		/* 3. cross-arena chain isolation (kills pin_allow_cross_arena_chain) */
		if (ok) {
			ppc_jit_aarch64_flush();
			put(T, 0x38840001u); put(T + 4, branch(T + 4, W));
			ppc_jit_block bt = {};
			require(compile(T, bt), "pin-cross-arena-compile");
			const uint64_t patched0 = chain_sites_patched;
			const uint32_t saved_owner_pc = chain_site_compile_owner_pc;
			uint32_t *const saved_owner_code = chain_site_compile_owner_code;
			jit_cache_begin_write();
			jit.emit.code_ptr = jit_cache_wp;
			uint32_t *ep_start = jit.emit.code_ptr;
			chain_site_compile_owner_pc = S_RAM;
			chain_site_compile_owner_code = ep_start;
			s_arena_pin_active = false;
			ra_reset();
			ra_fp_reset(jit);
			emit_epilogue_with_pc(jit, T);
			const size_t ep_bytes = (size_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)ep_start);
			jit_cache_wp = jit.emit.code_ptr;
			jit_cache_flush(ep_start, ep_bytes);
			jit_cache_end_write(ep_start, ep_bytes);
			chain_site_compile_owner_pc = saved_owner_pc;
			chain_site_compile_owner_code = saved_owner_code;
			require(chain_sites_patched == patched0 && jit_chain_arena_mismatch(S_RAM, T),
			        "pin-cross-arena-refused");
			/* Pinned arena <-> phase_auto_site arena direct AND indirect chaining must be refused. */
			{
				const bool old_prof = jit_profile_enabled;
				const uint32_t old_pa_start = jit_phase_auto_start_pc;
				const uint32_t old_pa_stop = jit_phase_auto_stop_pc;
				jit_profile_enabled = true;
				jit_phase_auto_start_pc = T;
				jit_phase_auto_stop_pc = W;
				if (jit_arena_pin_gprs_enabled()) {
					require(jit_chain_arena_mismatch(S, T) &&
					        jit_chain_arena_mismatch(T, S) &&
					        jit_chain_arena_mismatch(S, W) &&
					        !jit_chain_arena_mismatch(S, S + 4u),
					        "pin-phase-auto-mismatch");
					ppc_jit_aarch64_flush();
					ppc_jit_block bt_pa = {};
					require(compile(T, bt_pa), "pin-phase-auto-compile");
					const uint32_t aslot = (T - AB) >> 2;
					require(s_direct_arena_chain_block.chain_table[aslot] == NULL &&
					        g_direct_arena[aslot] != NULL &&
					        g_direct_arena[aslot]->chain_code == NULL,
					        "pin-phase-auto-indirect-target-refused");
					require(!jit_indirect_lookup_arena_site_ok(T, false, false) &&
					        !jit_indirect_lookup_arena_site_ok(T, false, true),
					        "pin-phase-auto-indirect-source-refused");
				} else {
					require(!jit_chain_arena_mismatch(S, T) &&
					        !jit_chain_arena_mismatch(T, S),
					        "pin-off-phase-auto-untouched");
				}
				jit_profile_enabled = old_prof;
				jit_phase_auto_start_pc = old_pa_start;
				jit_phase_auto_stop_pc = old_pa_stop;
			}
			ppc_jit_aarch64_flush();
		}
		/* 4. XLATE slow exit + deferred update-form writeback (kills pin_drop_xlate_slow_store & pin_update_form_slow_clobber) */
		if (ok) {
			const uint32_t old_xl = ns_xlate_armed;
			const int old_fh = s_xl_fast_hit;
			auto *const old_td = ns_xlate_jit_test_data;
			uint32_t *const old_fx_msr = s_xlfh_fx_msr;
			const uint64_t old_emu_t4 = ns_m18_natmem_emu_base;
			const uint32_t XP = base + 0x00280000u, XP2 = XP + 0x1000u;
			uint8_t *const host_of = ram - base;
			/* NsPpcArenaMmu32ModeSnapshot reads emulator_base + 0x0cb2; point at mapped ram. */
			ns_m18_natmem_emu_base = (uint64_t)(uintptr_t)ram;
			host_of[XP + 0xffe] = 0x12; host_of[XP + 0xfff] = 0x34;
			host_of[XP2 + 0x000] = 0x56; host_of[XP2 + 0x001] = 0x78;
			s_xlfh_fx_page[0] = XP; s_xlfh_fx_page[1] = XP2;
			s_xlfh_fx_frame[0] = host_of + XP; s_xlfh_fx_frame[1] = host_of + XP2;
			s_xlfh_fx_readonly = false;
			s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
			ns_xlate_jit_test_data = xlfh_fx_data;
			ns_xlate_armed = 1;
			s_xl_fast_hit = 1;
			memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
			ns_xlate_jit_tlb_clear_meta();
			/* 4a: dirty r24/r27/r29/r3/r4 in SA -> chain -> SB straddling lwz r6,0(r24) -> slow exit */
			const uint32_t SA = AB + 0x00063000u, SB = AB + 0x00064000u;
			ppc_jit_aarch64_flush();
			put(SA, 0x3b180002u);      /* addi r24, r24, 2 -> XP + 0xffe */
			put(SA + 4, 0x3b7b0003u);  /* addi r27, r27, 3 */
			put(SA + 8, 0x3bbd0004u);  /* addi r29, r29, 4 */
			put(SA + 12, 0x38630005u); /* addi r3, r3, 5 */
			put(SA + 16, 0x38840006u); /* addi r4, r4, 6 */
			put(SA + 20, branch(SA + 20, SB));
			put(SB, 0x80d80000u);      /* lwz r6, 0(r24) -- 4-byte straddle at XP+0xffe -> slow exit */
			put(SB + 4, branch(SB + 4, W));
			ppc_jit_block ba = {}, bb = {};
			require(compile(SB, bb) && compile(SA, ba), "pin-xlate-slow-compile");
			raw[PPCR_GPR(24) / 4] = XP + 0xffcu; raw[PPCR_GPR(27) / 4] = 0x2000u;
			raw[PPCR_GPR(29) / 4] = 0x3000u; raw[PPCR_GPR(3) / 4] = 0x4000u;
			raw[PPCR_GPR(4) / 4] = 0x5000u;
			raw[PPCR_GPR(6) / 4] = 0; raw[PPCR_MSR / 4] = 0x30u; raw[PPCR_SPCFLAGS / 4] = 0;
			ArenaCallBridge::call_poison_pins((void *)ba.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_GPR(24) / 4] == XP + 0xffeu && raw[PPCR_GPR(27) / 4] == 0x2003u &&
			        raw[PPCR_GPR(29) / 4] == 0x3004u && raw[PPCR_GPR(3) / 4] == 0x4005u &&
			        raw[PPCR_GPR(4) / 4] == 0x5006u && raw[PPCR_GPR(6) / 4] == 0x12345678u,
			        "pin-xlate-slow-store");
			/* 4b: pinned update-form lhau r27, 2(r24) hitting straddle slow exit -> single increment + mtlr LR preserved */
			if (ok) {
				ppc_jit_aarch64_flush();
				put(SB, 0x7fa803a6u);      /* mtlr r29 */
				put(SB + 4, 0xaf780002u);  /* lhau r27, 2(r24) */
				put(SB + 8, 0x4c880020u);  /* bgelr cr2 */
				bb = {};
				require(compile(SB, bb), "pin-uform-slow-compile");
				raw[PPCR_GPR(24) / 4] = XP + 0xffdu; /* +2 = XP+0xfff -> 2-byte straddle -> slow */
				raw[PPCR_GPR(27) / 4] = 0; raw[PPCR_GPR(29) / 4] = T; raw[PPCR_LR / 4] = 0;
				raw[PPCR_MSR / 4] = 0x30u; raw[PPCR_SPCFLAGS / 4] = 0;
				ArenaCallBridge::call_poison_pins((void *)bb.code, regs);
				raw[PPCR_SPCFLAGS / 4] = saved_flags;
				require(raw[PPCR_GPR(24) / 4] == XP + 0xfffu && raw[PPCR_GPR(27) / 4] == 0x3456u &&
				        raw[PPCR_LR / 4] == T,
				        "pin-update-form-slow-no-clobber");
			}
			/* 4c: cross-block arena XLATE MSR/TLB hoist on 1-load -> chained 1-store blocks (kills pin_drop_xl_preload) */
			if (ok && jit_arena_pin_gprs_enabled() && jit_arena_xl_hoist_enabled()) {
				/* Above 0x6806d740 so #1952 cycle-safe chaining permits SE -> SL directly. */
				const uint32_t SL = AB + 0x0006e000u, SS = AB + 0x0006f000u;
				/* Map virtual XP -> shifted host page XP2 so DR=0 (flat XP) reads 0, DR=1 reads 0xCAFEBABE. */
				memset(host_of + XP, 0, 16);
				host_of[XP2 + 0x000] = 0xca; host_of[XP2 + 0x001] = 0xfe;
				host_of[XP2 + 0x002] = 0xba; host_of[XP2 + 0x003] = 0xbe;
				memset(host_of + XP2 + 4, 0, 4);
				s_xlfh_fx_page[0] = XP; s_xlfh_fx_frame[0] = host_of + XP2;
				memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
				ns_xlate_jit_tlb_clear_meta();
				put(SL, 0x80c40000u);      /* lwz r6, 0(r4) -- single 1-load arena block */
				put(SL + 4, branch(SL + 4, SS));
				put(SS, 0x90c40004u);      /* stw r6, 4(r4) -- single 1-store arena block */
				put(SS + 4, branch(SS + 4, W));
				/* Measure code_size vs NS_JIT_ARENA_XLATE_HOIST=0 rollback (hoisted body is smaller). */
				ppc_jit_aarch64_flush();
				s_arena_xl_hoist_enabled = 0;
				ppc_jit_block bl_off = {}, bs_off = {};
				require(compile(SS, bs_off) && compile(SL, bl_off), "pin-xl-hoist-off-compile");
				ppc_jit_aarch64_flush();
				s_arena_xl_hoist_enabled = 1;
				ppc_jit_block bl = {}, bs = {};
				require(compile(SS, bs) && compile(SL, bl), "pin-xl-hoist-on-compile");
				const size_t body_off_l = bl_off.code_size - (size_t)((uint8_t *)bl_off.chain_code - (uint8_t *)bl_off.code);
				const size_t body_on_l  = bl.code_size - (size_t)((uint8_t *)bl.chain_code - (uint8_t *)bl.code);
				const size_t body_off_s = bs_off.code_size - (size_t)((uint8_t *)bs_off.chain_code - (uint8_t *)bs_off.code);
				const size_t body_on_s  = bs.code_size - (size_t)((uint8_t *)bs.chain_code - (uint8_t *)bs.code);
				require(body_on_l < body_off_l && body_on_s < body_off_s, "pin-xl-hoist-smaller-body");
				/* First run primes load+store TLB entries at PR=1 (MSR=0x4030); second run with
				 * W12 poisoned to PR=0 (0xfffffffe) must reload W12 at code_start and hit both
				 * TLB entries with ZERO slow misses (kills pin_drop_xl_preload). */
				/* volatile: GCC IPA treats ArenaCallBridge::call_poison_pins's inline `blr x16`
				 * as having no C callgraph edge and otherwise folds a non-volatile local static
				 * counter to 0 across the call. */
				static volatile uint32_t s_xl_4c_misses = 0;
				ns_xlate_jit_test_data = [](uint32_t ea, uint32_t width, bool store, uint32_t msr, uint8_t **host) {
					s_xl_4c_misses = s_xl_4c_misses + 1u;
					return xlfh_fx_data(ea, width, store, msr, host);
				};
				s_xl_4c_misses = 0;
				raw[PPCR_GPR(4) / 4] = XP; raw[PPCR_GPR(6) / 4] = 0;
				raw[PPCR_MSR / 4] = 0x4030u; raw[PPCR_SPCFLAGS / 4] = 0;
				ArenaCallBridge::call_poison_pins((void *)bl.code, regs);
				const uint32_t prime_misses = s_xl_4c_misses;
				s_xl_4c_misses = 0;
				raw[PPCR_GPR(6) / 4] = 0;
				memset(host_of + XP2 + 4, 0, 4);
				ArenaCallBridge::call_poison_pins((void *)bl.code, regs);
				const uint32_t hit_misses = s_xl_4c_misses;
				ns_xlate_jit_test_data = xlfh_fx_data;
				raw[PPCR_SPCFLAGS / 4] = saved_flags;
				const uint32_t st_be = ((uint32_t)host_of[XP2 + 4] << 24) | ((uint32_t)host_of[XP2 + 5] << 16) |
				                       ((uint32_t)host_of[XP2 + 6] << 8) | host_of[XP2 + 7];
				const bool hoist_ok = raw[PPCR_GPR(6) / 4] == 0xcafebabeu && st_be == 0xcafebabeu &&
				                      raw[PPCR_PC / 4] == W && prime_misses == 2u && hit_misses == 0u;
				if (!hoist_ok) {
					fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] FAIL diag pin-xlate-1load-1store-hoist: "
					        "r6=%08x st=%08x pc=%08x want_pc=%08x prime=%u hit=%u\n",
					        raw[PPCR_GPR(6) / 4], st_be, raw[PPCR_PC / 4], W, prime_misses, hit_misses);
				}
				require(hoist_ok, "pin-xlate-1load-1store-hoist");
				/* 4d: emit_emulop_fline_bridge handled arm chaining directly to SL after C call
				 * poisons W12/X13/X14 must reload all 3 before cbz_loc (kills pin_drop_emulop_xl_reload). */
				if (ok) {
					static ns_xlate_jit_tlb_tables_t s_dummy_xl_tlb;
					memset(&s_dummy_xl_tlb, 0, sizeof s_dummy_xl_tlb);
					const int old_eb_state = s_emulop_bridge_state;
					const uint32_t old_raise = s_emulop_raise_pc;
					const uint32_t old_ltop = s_emulop_loop_top_pc;
					auto *const old_fn = s_emulop_fline_test_fn;
					const uint32_t SE = AB + 0x0006d740u;
					put(SE, 0x60000000u);      /* nop (unhandled fallthrough unused here) */
					put(SE + 4, branch(SE + 4, W));
					s_emulop_bridge_state = 1;
					s_emulop_raise_pc = SE;
					s_emulop_loop_top_pc = SL;
					s_emulop_fline_test_fn = []() -> int {
						const void *d0 = &s_dummy_xl_tlb.ld[0];
						const void *d1 = &s_dummy_xl_tlb.st[0];
						__asm__ volatile(
							"mov w12, #-2\n"
							"mov x13, %0\n"
							"mov x14, %1\n"
							:: "r"(d0), "r"(d1) : "x12", "x13", "x14");
						return 1;
					};
					ppc_jit_block be = {};
					require(compile(SE, be), "pin-emulop-xl-reload-compile");
					ns_xlate_jit_test_data = [](uint32_t ea, uint32_t width, bool store, uint32_t msr, uint8_t **host) {
						s_xl_4c_misses = s_xl_4c_misses + 1u;
						return xlfh_fx_data(ea, width, store, msr, host);
					};
					s_xl_4c_misses = 0;
					raw[PPCR_GPR(4) / 4] = XP; raw[PPCR_GPR(6) / 4] = 0;
					raw[PPCR_MSR / 4] = 0x4030u; raw[PPCR_SPCFLAGS / 4] = 0;
					memset(host_of + XP2 + 4, 0, 4);
					ArenaCallBridge::call_poison_pins((void *)be.code, regs);
					const uint32_t emulop_misses = s_xl_4c_misses;
					ns_xlate_jit_test_data = xlfh_fx_data;
					raw[PPCR_SPCFLAGS / 4] = saved_flags;
					const uint32_t st_be2 = ((uint32_t)host_of[XP2 + 4] << 24) | ((uint32_t)host_of[XP2 + 5] << 16) |
					                        ((uint32_t)host_of[XP2 + 6] << 8) | host_of[XP2 + 7];
					const bool emulop_ok = raw[PPCR_GPR(6) / 4] == 0xcafebabeu && st_be2 == 0xcafebabeu &&
					                       raw[PPCR_PC / 4] == W && emulop_misses == 0u;
					if (!emulop_ok) {
						fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] FAIL diag pin-emulop-handled-xl-reload: "
						        "r6=%08x st=%08x pc=%08x want_pc=%08x misses=%u\n",
						        raw[PPCR_GPR(6) / 4], st_be2, raw[PPCR_PC / 4], W, emulop_misses);
					}
					require(emulop_ok, "pin-emulop-handled-xl-reload");
					s_emulop_fline_test_fn = old_fn;
					s_emulop_loop_top_pc = old_ltop;
					s_emulop_raise_pc = old_raise;
					s_emulop_bridge_state = old_eb_state;
				}
				s_xlfh_fx_frame[0] = host_of + XP;
			}
			memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
			ns_xlate_jit_tlb_clear_meta();
			ns_m18_natmem_emu_base = old_emu_t4;
			ns_xlate_jit_test_data = old_td;
			s_xlfh_fx_msr = old_fx_msr;
			s_xl_fast_hit = old_fh;
			ns_xlate_armed = old_xl;
		}
		/* 5. gs_r24_spans_valid() on compiled pinned arena blocks (0 bad_spans) */
		if (ok) {
			const bool saved_cap = gs_r24_test_capture;
			gs_r24_test_capture = true;
			seed_bgelr(false);
			ppc_jit_block bs = {}, bt = {};
			require(compile(T, bt) && gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), gs_r24_last_code_bytes),
			        "pin-gs-r24-spans-target");
			require(compile(S, bs) && gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), gs_r24_last_code_bytes),
			        "pin-gs-r24-spans-bgelr");
			seed_bgelr(true);
			require(compile(S, bs) && gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), gs_r24_last_code_bytes),
			        "pin-gs-r24-spans-bgectr");
			gs_r24_test_capture = saved_cap;
		}
		/* 6. mtlr -> bclr/blr register forwarding + stale-reg invalidation (kills lr_fwd_stale) */
		if (ok) {
			auto has_word = [](const ppc_jit_block &b, uint32_t want) -> bool {
				const uint32_t *p = (const uint32_t *)b.chain_code;
				const uint32_t *e = (const uint32_t *)((const uint8_t *)b.code + b.code_size);
				for (; p < e; ++p) if (*p == want) return true;
				return false;
			};
			/* 6a: arena mtlr r29; addi r24,r24,2; bgelr cr2 emits MOV X2,X23 (not LDR W2,[X20,#PPCR_LR]) */
			ppc_jit_aarch64_flush();
			const uint32_t SF = AB + 0x00067000u, SG = AB + 0x00068000u;
			put(T, 0x38a50007u);      /* addi r5, r5, 7 */
			put(T + 4, branch(T + 4, W));
			put(SF, 0x7fa803a6u);     /* mtlr r29 */
			put(SF + 4, 0x3b180002u); /* addi r24, r24, 2 */
			put(SF + 8, 0x4c880020u); /* bgelr cr2 */
			ppc_jit_block bt = {}, bf = {};
			require(compile(T, bt) && compile(SF, bf), "lr-fwd-bclr-compile");
			if (jit_arena_pin_gprs_enabled()) {
				const uint32_t mov_x2_x23 = 0xAA1703E2u;      /* MOV X2, X23 */
				const uint32_t ldr_w2_lr  = 0xB9441682u;      /* LDR W2, [X20, #1044] */
				if (jit_lr_forward_enabled())
					require(has_word(bf, mov_x2_x23) && !has_word(bf, ldr_w2_lr), "lr-fwd-bclr-encoding");
				else
					require(has_word(bf, ldr_w2_lr), "lr-fwd-bclr-off-encoding");
			}
			raw[PPCR_GPR(29) / 4] = T; raw[PPCR_GPR(24) / 4] = 0x100u;
			raw[PPCR_GPR(5) / 4] = 0; raw[PPCR_CR / 4] = 0; raw[PPCR_LR / 4] = 0;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)bf.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_PC / 4] == W && raw[PPCR_GPR(5) / 4] == 7u &&
			        raw[PPCR_GPR(24) / 4] == 0x102u && raw[PPCR_LR / 4] == T,
			        "lr-fwd-bclr-exec");
			/* 6b: mtlr r29; addi r29,r29,4; bgelr cr2 must NOT forward clobbered r29 (kills lr_fwd_stale) */
			if (ok) {
				ppc_jit_aarch64_flush();
				put(T, 0x38a50007u); put(T + 4, branch(T + 4, W));
				put(SF, 0x7fa803a6u);     /* mtlr r29 */
				put(SF + 4, 0x3bbd0004u); /* addi r29, r29, 4 -- clobbers r29! */
				put(SF + 8, 0x4c880020u); /* bgelr cr2 -- must still branch to old r29 == T */
				bt = {}; bf = {};
				require(compile(T, bt) && compile(SF, bf), "lr-fwd-stale-bclr-compile");
				raw[PPCR_GPR(29) / 4] = T; raw[PPCR_GPR(5) / 4] = 0;
				raw[PPCR_CR / 4] = 0; raw[PPCR_LR / 4] = 0; raw[PPCR_SPCFLAGS / 4] = 0;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)bf.code, regs);
				raw[PPCR_SPCFLAGS / 4] = saved_flags;
				require(raw[PPCR_PC / 4] == W && raw[PPCR_GPR(5) / 4] == 7u &&
				        raw[PPCR_GPR(29) / 4] == T + 4u && raw[PPCR_LR / 4] == T,
				        "lr-fwd-stale-bclr");
			}
			/* 6c: exact blr forwarding + stale-reg invalidation */
			if (ok) {
				ppc_jit_aarch64_flush();
				put(T, 0x38a50009u); put(T + 4, branch(T + 4, W));
				put(SG, 0x7fa803a6u);     /* mtlr r29 */
				put(SG + 4, 0x3b180002u); /* addi r24, r24, 2 */
				put(SG + 8, 0x4e800020u); /* blr */
				ppc_jit_block bg = {}; bt = {};
				require(compile(T, bt) && compile(SG, bg), "lr-fwd-blr-compile");
				if (jit_arena_pin_gprs_enabled()) {
					const uint32_t mov_x0_x23 = 0xAA1703E0u;  /* MOV X0, X23 */
					const uint32_t ldr_w0_lr  = 0xB9441680u;  /* LDR W0, [X20, #1044] */
					if (jit_lr_forward_enabled())
						require(has_word(bg, mov_x0_x23) && !has_word(bg, ldr_w0_lr), "lr-fwd-blr-encoding");
					else
						require(has_word(bg, ldr_w0_lr), "lr-fwd-blr-off-encoding");
				}
				raw[PPCR_GPR(29) / 4] = T; raw[PPCR_GPR(24) / 4] = 0x200u;
				raw[PPCR_GPR(5) / 4] = 0; raw[PPCR_LR / 4] = 0; raw[PPCR_SPCFLAGS / 4] = 0;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)bg.code, regs);
				raw[PPCR_SPCFLAGS / 4] = saved_flags;
				require(raw[PPCR_PC / 4] == W && raw[PPCR_GPR(5) / 4] == 9u &&
				        raw[PPCR_GPR(24) / 4] == 0x202u && raw[PPCR_LR / 4] == T,
				        "lr-fwd-blr-exec");
			}
			ppc_jit_aarch64_flush();
		}
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] arena pin gprs PASS\n");
	}

	/* ---- #36 Wave 3 W3-C: dispatch opt (X6/X7/X8) and bcctr fallthrough continuation --- */
	if (ok) {
		auto has_word = [](const ppc_jit_block &b, uint32_t w) {
			const uint32_t *p = (const uint32_t *)b.code;
			for (size_t i = 0; i < b.code_size / 4; ++i)
				if (p[i] == w) return true;
			return false;
		};
		/* W3-1: Multi-hop chained X6 hit accumulation + C-call flush/reload + fused mask|flags priority */
		if (ok && jit_arena_pin_gprs_enabled() && jit_indirect_lookup_arena_flat_enabled()) {
			const uint32_t H1 = AB + 0x00071000u, H2 = AB + 0x00072000u, H3 = AB + 0x00073000u, H4 = AB + 0x00074000u;
			ppc_jit_aarch64_flush();
			put(H1, 0x38840001u); put(H1 + 4, 0x4c880020u);   /* addi r4,r4,1; bgelr cr2 -> H2 */
			put(H2, 0x38840002u); put(H2 + 4, 0x7ec803a6u);   /* addi r4,r4,2; mtlr r22 (H3) */
			put(H2 + 8, 0x4c880020u);                         /* bgelr cr2 -> H3 */
			put(H3, 0x38840004u); put(H3 + 4, 0x7ee803a6u);   /* addi r4,r4,4; mtlr r23 (H4) */
			put(H3 + 8, 0x4c880020u);                         /* bgelr cr2 -> H4 */
			put(H4, 0x38840008u); put(H4 + 4, branch(H4 + 4, W));
			ppc_jit_block b1 = {}, b2 = {}, b3 = {}, b4 = {};
			require(compile(H4, b4) && compile(H3, b3) && compile(H2, b2) && compile(H1, b1), "w3-x6-chain-compile");
			if (jit_arena_dispatch_opt_enabled()) {
				require(has_word(b1, 0x910004C6u) && has_word(b1, 0xF8617903u), "w3-disp-opt-encoding");
			} else {
				require(!has_word(b1, 0x910004C6u), "w3-disp-opt-off-encoding");
			}
			const uint64_t h0 = jit_ilk_arena_hits_total();
			raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_GPR(22) / 4] = H3; raw[PPCR_GPR(23) / 4] = H4;
			raw[PPCR_LR / 4] = H2; raw[PPCR_CR / 4] = 0; raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b1.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_GPR(4) / 4] == 15u && raw[PPCR_PC / 4] == W &&
			        jit_ilk_arena_hits_total() == h0 + 3u, "w3-x6-3hop-exact-hits");
			/* Fused mask|flags priority: mask!=0 AND flags!=0 must attribute to MISS_MASK, and flush earlier X6! */
			const uint64_t hm0 = jit_ilk_arena_hits_total();
			const uint64_t mm0 = s_ilk_arena_miss[JIT_ILK_MISS_MASK];
			const uint64_t mf0 = s_ilk_arena_miss[JIT_ILK_MISS_FLAGS];
			*mask = NS_DOBS_PROBE_PC;
			raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_LR / 4] = H2; raw[PPCR_CR / 4] = 0;
			raw[PPCR_SPCFLAGS / 4] = (1u << 1) | (1u << 11);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b1.code, regs);
			*mask = 0;
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(jit_ilk_arena_hits_total() == hm0 &&
			        s_ilk_arena_miss[JIT_ILK_MISS_MASK] == mm0 + 1u &&
			        s_ilk_arena_miss[JIT_ILK_MISS_FLAGS] == mf0, "w3-fused-mask-priority");
			/* Mid-chain C-call (emulop bridge): H1 (bclr hit, X6=1) -> SE (C-call flushes X6,
			 * callback actively poisons X6/X7/X8, reload restores X6=0/X7/X8, unhandled falls
			 * through to bgelr -> H4, X6=1) -> exit (flushes X6=1): total hits == +2! */
			if (ok) {
				const int old_eb_state = s_emulop_bridge_state;
				const uint32_t old_raise = s_emulop_raise_pc;
				const uint32_t old_ltop = s_emulop_loop_top_pc;
				auto *const old_fn = s_emulop_fline_test_fn;
				const uint32_t SE = AB + 0x0006d740u;
				s_emulop_bridge_state = 1;
				s_emulop_raise_pc = SE;
				s_emulop_loop_top_pc = H4;
				s_emulop_fline_test_fn = []() -> int {
					__asm__ volatile(
						"mov x6, #0x1234\n"
						"mov x7, #0x5678\n"
						"mov x8, #0x9abc\n"
						::: "x6", "x7", "x8");
					return 0; /* unhandled: exercises C-call flush + reload + continuation */
				};
				ppc_jit_aarch64_flush();
				put(H1, 0x38840001u); put(H1 + 4, 0x4c880020u); /* bgelr -> SE */
				put(SE, 0x7ee803a6u);                           /* mtlr r23 (H4) */
				put(SE + 4u, 0x4c880020u);                      /* bgelr -> H4 */
				put(H4, 0x38840010u); put(H4 + 4, branch(H4 + 4, W));
				ppc_jit_block br = {}; b1 = {}; b4 = {};
				require(compile(H4, b4) && compile(SE, br) && compile(H1, b1), "w3-emulop-x6-compile");
				const uint64_t hc0 = jit_ilk_arena_hits_total();
				raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_GPR(23) / 4] = H4; raw[PPCR_LR / 4] = SE;
				raw[PPCR_CR / 4] = 0; raw[PPCR_SPCFLAGS / 4] = 0;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)b1.code, regs);
				raw[PPCR_SPCFLAGS / 4] = saved_flags;
				s_emulop_fline_test_fn = old_fn;
				s_emulop_loop_top_pc = old_ltop;
				s_emulop_raise_pc = old_raise;
				s_emulop_bridge_state = old_eb_state;
				require(raw[PPCR_GPR(4) / 4] == 0x11u && raw[PPCR_PC / 4] == W &&
				        jit_ilk_arena_hits_total() == hc0 + 2u, "w3-emulop-c-call-exact-x6-hits");
			}
		}

		/* W3-2: Arena condition-only bcctr fallthrough continuation (68067f64/68067da0 shape) */
		if (ok && jit_arena_pin_gprs_enabled()) {
			const uint32_t S_BC = AB + 0x00067000u, T_LR = AB + 0x00075000u, T_CTR = AB + 0x00076000u;
			const uint32_t W_LR = AB + 0x00075100u, W_CTR = AB + 0x00076100u;
			s_arena_bcctr_ft_allow_no_xlate = true;
			ppc_jit_aarch64_flush();
			put(T_LR,  0x38a50011u); put(T_LR + 4,  branch(T_LR + 4,  W_LR));
			put(T_CTR, 0x38a50022u); put(T_CTR + 4, branch(T_CTR + 4, W_CTR));
			put(W_LR,  0x00000000u); put(W_CTR, 0x00000000u);
			put(S_BC,      0x7fa803a6u); /* mtlr r29 (T_LR) */
			put(S_BC + 4,  0x38c40003u); /* addi r6, r4, 3 (dirty non-pinned GPR!) */
			put(S_BC + 8,  0x4d850420u); /* bcctr 12, 5 (branch if CR1.SO == 1) */
			put(S_BC + 12, 0x4c880020u); /* bgelr cr2 (branch if CR2.LT == 0) */
			put(S_BC + 16, 0x00000000u);
			const uint64_t ft0 = s_arena_bcctr_ft_sites;
			ppc_jit_block btl = {}, btc = {}, bbc = {}, bft = {};
			require(compile(T_LR, btl) && compile(T_CTR, btc) && compile(S_BC, bbc), "w3-bcctr-ft-compile");
			if (jit_arena_bcctr_ft_enabled()) {
				require(s_arena_bcctr_ft_sites == ft0 + 1u && bbc.n_insns == 4, "w3-bcctr-ft-continued");
			} else {
				require(s_arena_bcctr_ft_sites == ft0 && bbc.n_insns == 3, "w3-bcctr-ft-off");
				require(compile(S_BC + 12, bft), "w3-bcctr-ft-off-tail");
			}
			/* Case A: Not-taken bcctr (CR1.SO=0, CR2.LT=0) -> falls straight into bgelr -> T_LR -> W_LR */
			const uint64_t hb0 = jit_ilk_arena_hits_total(), hc0 = jit_ilk_arena_bcctr_hits_total();
			raw[PPCR_GPR(4) / 4] = 50u; raw[PPCR_GPR(5) / 4] = 0; raw[PPCR_GPR(6) / 4] = 0;
			raw[PPCR_GPR(29) / 4] = T_LR; raw[PPCR_LR / 4] = 0; raw[PPCR_CTR / 4] = T_CTR;
			raw[PPCR_CR / 4] = 0; raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)bbc.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_PC / 4] == W_LR && raw[PPCR_GPR(5) / 4] == 0x11u &&
			        raw[PPCR_GPR(6) / 4] == 53u && raw[PPCR_LR / 4] == T_LR &&
			        jit_ilk_arena_hits_total() == hb0 + 1u &&
			        jit_ilk_arena_bcctr_hits_total() == hc0, "w3-bcctr-ft-nottaken");
			/* Case B: Taken bcctr (CR1.SO=1 = bit 26 = 0x04000000) -> cold tail flushes dirty r6, hits T_CTR -> W_CTR */
			const uint64_t hb1 = jit_ilk_arena_hits_total(), hc1 = jit_ilk_arena_bcctr_hits_total();
			raw[PPCR_GPR(4) / 4] = 70u; raw[PPCR_GPR(5) / 4] = 0; raw[PPCR_GPR(6) / 4] = 0;
			raw[PPCR_GPR(29) / 4] = T_LR; raw[PPCR_LR / 4] = 0; raw[PPCR_CTR / 4] = T_CTR;
			raw[PPCR_CR / 4] = (1u << (31u - 5u)); raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)bbc.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_PC / 4] == W_CTR && raw[PPCR_GPR(5) / 4] == 0x22u &&
			        raw[PPCR_GPR(6) / 4] == 73u &&
			        jit_ilk_arena_hits_total() == hb1 &&
			        jit_ilk_arena_bcctr_hits_total() == hc1 + 1u, "w3-bcctr-ft-taken");
			/* Case C: Taken bcctr to an uncompiled target (miss path from cold tail) -> flushes r6 and exits at CTR & ~3 */
			raw[PPCR_GPR(4) / 4] = 80u; raw[PPCR_GPR(6) / 4] = 0;
			raw[PPCR_CTR / 4] = W_CTR | 3u; raw[PPCR_CR / 4] = (1u << (31u - 5u)); raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)bbc.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			require(raw[PPCR_PC / 4] == W_CTR && raw[PPCR_GPR(6) / 4] == 83u, "w3-bcctr-ft-taken-miss");
			s_arena_bcctr_ft_allow_no_xlate = false;
		}
		ppc_jit_aarch64_flush();
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-ARENA-SELFTEST] arena w3 fast PASS\n");
	}

	}   /* !refused_env */
	s_arena_flat_mutant = saved_mutant;
	s_ilk_arena_flat_enabled = saved_arena_flat;
	s_arena_pin_mutant = saved_pin_mutant;
	s_arena_pin_gprs_enabled = saved_pin;
	s_lr_forward_enabled = saved_lr_fwd;
	s_arena_xl_hoist_enabled = saved_arena_xl;
	s_arena_disp_opt_enabled = saved_disp_opt;
	s_arena_bcctr_ft_enabled = saved_bcctr_ft;
	s_arena_bcctr_ft_allow_no_xlate = saved_bcctr_noxl;
	ppc_jit_aarch64_flush();
	ns_test_guest_ticks_restore(saved_target, saved_unseen, saved_g60, saved_fires);
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	raw[PPCR_GPR(24) / 4] = saved_r24;
	*mask = saved_mask;
	s_ilk_enabled = saved_enabled;
	s_ilk_arena_enabled = saved_arena;
	s_ilk_arena_bcctr_enabled = saved_arena_bcctr;
	ns_m18_vm_shadow_active_flag = saved_shadow;
	ns_m18_natmem_emu_base = saved_emu;
	munmap(map, ASZ);
	return ok;
#endif
}
