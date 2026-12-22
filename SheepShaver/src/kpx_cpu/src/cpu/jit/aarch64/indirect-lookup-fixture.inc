/* #2927 C4 stage 2: taken bclr/bcctr inline lookup of ROM targets, private NS_TEST_JIT fixture
 * (no guest, ROM or media).  It registers a 4 MiB zeroed host buffer as the ROM at 0x50000000
 * for its duration, compiles real blocks and runs the generated code, so it checks WHICH exit
 * the taken arm took, which the semantic vectors cannot.
 *
 * Shape: the source block at S ends in the branch under test (RAM S_RAM or ROM S_ROM); its
 * target T (ROM) is `addi r4,r4,1 ; b W` with W never compiled, so a call ends at W.
 *   HIT     r4 == 1, PC == W   (the probe jumped to T's chain entry)
 *   MISS    r4 == 0, PC == T   (today's exit: the dispatcher would run T next)
 * Forms: bctr, bctrl, beqctr (taken), blr, blrl, beqlr (taken) and bdnzlr from a RAM source;
 * blr and bctr from a ROM source.  Cases per form:
 *   hit           T compiled, nothing pending                          -> HIT (+LR for LK;
 *                 bdnzlr: CTR decremented exactly once, taken or not)
 *   late-target   source compiled first, T later (no back-patch)      -> MISS then HIT
 *   flags         spcflags bits 0..3 (T and the ROM source compiled without the entry poll,
 *                 so only the probe can catch them), 6, 10, 31 (#2975 terminal unwind)
 *                                                                      -> MISS (flags)
 *   flush         the real VM-shadow and S1a requests, and the shared request
 *                 ns_jit_flush_latch_request for every latch id: latch set, wake bit 11
 *                 raised, ns_jit_flush_latch_pending() non-zero (zero once consumed)
 *                                                                      -> MISS (flush)
 *   exec-return   only SPCFLAG_JIT_EXEC_RETURN                         -> HIT
 *   mask          observer mask armed AFTER the source compiled; bit 63 alone -> MISS
 *   range-kill    ppc_jit_aarch64_invalidate_range(T, T+4)             -> MISS; recompiled
 *                 with a new body, the new body runs (r4 == 3)
 *   pc-kill       jit_bc_invalidate_pc(T)                              -> MISS
 *   incomplete    entry chain_code NULL, run in-process                -> MISS (a probe that
 *                 followed it kills the fixture; the runner names the RUNNING case)
 *   meta-flush    jit_bc_flush() (metadata rollover; the source's bytes stay mapped) -> MISS
 *   full-flush    ppc_jit_aarch64_flush() empties g_direct_rom          (white-box)
 *   index         only T+8 compiled                                    -> MISS; with T too,
 *                 T's body runs, not T+8's
 *   range         targets 0x4ffffffc and ROM base + span               -> MISS (range)
 *   odd target    CTR or LR = T|1 (Mixed Mode)                         -> not HIT
 *   disabled      the switch latch off                                 -> MISS, no counter; then
 *                 T run as the dispatcher would: the whole register file equals the hit's
 *   retry-tail    S a retry-tail leader (chains refused): no site, MISS; S not a leader
 *                 with retry-tail on: site, HIT (beqlr, blr, bctr)
 *   refused       run by the runner under an environment that refuses every site (no-chain,
 *                 icount verify, 68k observers, input-edge trace): no site is emitted
 *   xlate         RAM source compiled under armed XLATE with the RAM-to-ROM lift on and the
 *                 probe span inside the registered rom-area aperture: site, HIT (counted in
 *                 ram_src_hits); a pending latch (the real alias request, every latch id),
 *                 the mask, a flag or a RAM target: MISS by reason; lift off, no aperture, a
 *                 short or above-base aperture: no site, refused counted, MISS; a retry-tail
 *                 leader: no site; ROM source armed and RAM source unarmed: site, HIT (7 forms)
 * NewClassic is refused by environment in the runner (NS_MACHINE=newclassic).  NOT covered
 * here: check_spcflags' keep-the-bit rule (private member; its predicate
 * ns_jit_flush_latch_pending is tested, the call is pinned), and the S1a activation's call
 * site (ns_s1_activate_now needs the NanoKernel's verified low map; pinned by the flush-wake
 * lane's placement check).
 * Every miss must also advance exactly its reason's counter, and every hit the hit counter.
 * Says nothing about interrupt delivery or speed in a boot (no dispatcher runs here). */
/* ns_m18_vm_shadow_request_jit_flush is declared by indirect-fallthrough-fixture.inc. */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "../../../../guest_data_mmu_live_platform.h"   /* real-writer case: XLATE TLB geometry */
extern "C" void ns_dispatch_observe_arm(uint64_t bits);   /* ppc-cpu.cpp */
extern "C" void ns_s1_request_jit_flush(void);             /* main_unix.cpp */
extern "C" volatile uint32_t ns_s1_cache_flush_pending;    /* ppc-execute.cpp */
extern "C" volatile uint32_t ns_s1_low_armed;              /* #3218 ir0-low: S1 armed and not */
#endif
bool ppc_jit_aarch64_test_indirect_lookup(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const uint32_t ROMB = 0x50000000u, ROMSZ = 0x00400000u;
	uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
	if (!rom) return false;
	const uint32_t S_RAM = base + 0x00300000u, S_ROM = ROMB + 0x00100000u;
	const uint32_t T = ROMB + 0x00200000u, W = T + 0x100u;
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = (at >= ROMB) ? rom + (at - ROMB) : ram + (at - base);
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	auto require = [](bool ok, const char *why) {
		if (!ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] FAIL reason=%s\n", why);
		return ok;
	};
	/* saved global state, all restored below */
	const uint32_t saved_rom_base = jit_rom_base, saved_rom_size = jit_rom_size;
	const uint8_t *saved_rom_host = jit_rom_host;
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
	const int saved_enabled = s_ilk_enabled;
	/* The mask is written here only because no dispatcher runs in this fixture (nothing
	 * settles it); the production contract (only ppc-cpu.cpp writes it) is untouched. */
	volatile uint64_t *mask = const_cast<volatile uint64_t *>(ns_dispatch_observe_mask_addr());
	const uint64_t saved_mask = *mask;
	*mask = 0;
	s_ilk_enabled = 1;
	ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
	s_test_skip_poll_lo = S_RAM; s_test_skip_poll_hi = W;   /* sources and T: no entry poll */

	enum Outcome { HIT, MISS, NOTTAKEN, OTHER };
	auto compile = [&](uint32_t pc, ppc_jit_block &b) {
		b = {};
		return ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
	};
	/* dnz: bdnzlr -- target from LR, taken while --CTR != 0 (run() seeds CTR 5 taken / 1 not) */
	struct Form { const char *name; uint32_t op; bool ctr; bool lk; bool cond; bool rom_src; bool dnz; };
	const Form forms[] = {
		{ "ram-bctr",   0x4e800420u, true,  false, false, false, false },
		{ "ram-bctrl",  0x4e800421u, true,  true,  false, false, false },
		{ "ram-beqctr", 0x4d820420u, true,  false, true,  false, false },
		{ "ram-blr",    0x4e800020u, false, false, false, false, false },
		{ "ram-blrl",   0x4e800021u, false, true,  false, false, false },
		{ "ram-beqlr",  0x4d820020u, false, false, true,  false, false },
		{ "ram-bdnzlr", 0x4e000020u, false, false, true,  false, true  },
		{ "rom-blr",    0x4e800020u, false, false, false, true,  false },
		{ "rom-bctr",   0x4e800420u, true,  false, false, true,  false },
	};
	const uint32_t CR0_EQ = 0x20000000u;
	bool ok = true;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #2927 C4 stage 4 mutation controls: NS_TEST_JIT_ILK_RAM_MUTANT=<check> lays the RAM stub with
	 * that one check replaced by a NOP and runs only the RAM-target cases, which must then FAIL
	 * (run-indirect-lookup.py names the case expected to catch each). */
	static const char *const ram_chk_name[] = {
		"not_ram", "mask", "flags", "flush_split", "xlate_req", "xlate_armed", "gap1", "gap2", "ir",
		"memo_tag", "memo_epoch", "memo_class", "front_empty", "front_pc", "front_key", "incomplete",
		"code", "chain",
		/* #3218 the IR=0 arm's checks */
		"ir0_low", "ir0_range", "ir0_front_empty", "ir0_front_pc", "ir0_front_key",
		"ir0_incomplete", "ir0_code", "ir0_chain",
		/* not a dropped check: the stub's memo decode disagrees with the writer (see the enum) */
		"memo_decode", "memo_decode_unchecked",
		/* not a stub check: the NS_M18_NK_COPY_ACCESS lay/site refusal removed */
		"nk_copy",
		/* #3218: the IR=0 key one bit off; the lay-time v02.27 refusal removed */
		"ir0_key", "ir0_v0227",
		/* #3187/#3221: RAM jump-cache hit-path #1951 icount charge dropped */
		"icount_hit" };
	static_assert(sizeof ram_chk_name / sizeof ram_chk_name[0] == JIT_ILK_RAM_MUT_COUNT,
	              "every RAM-stub mutant has a name");
	int ram_mutant = -1;
	if (const char *m = getenv("NS_TEST_JIT_ILK_RAM_MUTANT")) {
		for (int i = 0; i < JIT_ILK_RAM_MUT_COUNT; ++i)
			if (strcmp(m, ram_chk_name[i]) == 0) ram_mutant = i;
		if (ram_mutant < 0) {
			fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] FAIL reason=unknown-ram-mutant-%s\n", m);
			return false;
		}
		fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target mutant=%s (expected to FAIL)\n", m);
	}
	const bool ram_only = ram_mutant >= 0;
	/* ---- #2927 C4 stage 4: taken bclr to IR=1 RAM targets (the RAM stub) ----
	 * Armed as Coherent Memory: ns_xlate_requested = ns_xlate_armed = 1, the fetch-class memo entry
	 * for the target page written as ns_xlate_jit_fetch_class would (tag = page | PR | 1, key, 48-bit
	 * epoch, class 2), RAM blocks compiled between xlate_prepare and xlate_done (their xl_key), the
	 * block-front table filled by the real insert.  Target TR = `addi r4,r4,1 ; b TR+0x100`.
	 *   hit             -> r4 == 1, PC == TR+0x100, ram hits +1 only; blrl leaves LR = S+4
	 *   exec-return     only JIT_EXEC_RETURN pending -> HIT
	 *   flag / flush    spcflags bit 0 or 31 -> miss flags; every latch id and the real alias
	 *                   request (bit 11) -> miss flush
	 *   mask            observer armed AFTER compile (bit 31, bit 63 alone) -> miss mask
	 *   unrequested / unarmed-run   XLATE off at run time -> miss xlate
	 *   gap1 / gap2     TR inside either NK fetch gap -> miss gap
	 *   ir0             MSR[IR] = 0 -> miss ir (the memo tag carries no IR bit: only this check)
	 *   pr-flip / other-page        memo answered for the other privilege / another page -> memo_tag
	 *   epoch           g_guest_tlb_fetch_epoch bumped -> memo_epoch; refreshed -> HIT
	 *   class1 / class0 memo class 1 (decode cache only) or 0 -> memo_class
	 *   remap           same EA, memo key now frame B -> front_key; recompiled from frame B
	 *                   (other bytes) -> HIT runs frame B's body (r4 == 5)
	 *   alias           TR2 (other page, same front slot) compiled under the SAME key (two EAs on
	 *                   one frame) -> front_pc; only the PC check refuses it
	 *   icbi            invalidate_range(TR) nulls code, keeps chain_code -> miss code; the
	 *                   recompiled body runs next (r4 == 3)
	 *   pc-kill         jit_bc_invalidate_pc(TR) forgets the front slot -> front_empty
	 *   forged-incomplete / chain-null / front-empty / forged-not-ram  white-box entry states
	 *   late-target     source first, TR later (no back-patch: the stub reads now) -> miss, HIT
	 *   meta-flush      jit_bc_flush() (pool reuse; the source's bytes stay) -> front_empty
	 *   capacity        a forced pool-full reset re-lays the stub at the same address and clears
	 *                   the front table; recompiled -> HIT
	 *   switch-off      s_ilk_ram_enabled 0 -> no stub, no site words, refused_switch, today's exit;
	 *                   then TR run as the dispatcher would leaves the hit's register file
	 *   nk-copy-access  NS_M18_NK_COPY_ACCESS custody requested (latch preset) -> no stub, no site,
	 *                   refused_nk_copy_access, today's exit (the dispatcher's custody force has no mask bit)
	 *   unarmed-compile source compiled with XLATE unarmed -> refused_unarmed, no site
	 *   bcctr           never calls the stub
	 *   memo-layout     the stub is laid and the lay-time layout check (slot formula and packed word,
	 *                   jit_ilk_ram_memo_layout_ok) passes for the shipped decode
	 *   real-writer     the memo entry is written by the REAL ns_xlate_jit_fetch_class (XLATE TLB armed,
	 *                   a fixture aperture over TR's page, so the writer answers class 2, key = page | 2):
	 *                   HIT; again at PR=1: HIT at PR=1 and memo_tag at PR=0.  Every other case writes
	 *                   the entry with ns_xl_fc_record, the writer's own packing helper.
	 * Every miss must move exactly its reason's counter and the stage-2 miss_range (the site then
	 * takes today's exit); every hit only the RAM hit counter.  NOT covered: a real dispatcher loop
	 * (the real writer runs, but only its aperture branch; the mapped-TLB branch needs a guest page
	 * table), Restart in-process, speed. */
	auto ilk_ram_target_cases = [&]() -> bool {
		bool rok = true;
		const uint32_t saved_armed = ns_xlate_armed, saved_req = ns_xlate_requested;
		const uint32_t saved_msr = raw[PPCR_MSR / 4];
		const uint32_t saved_ap_base = ns_xlate_rom_area_base, saved_ap_size = ns_xlate_rom_area_size;
		const int saved_lift = s_ilk_ram_src_enabled, saved_ram = s_ilk_ram_enabled;
		const uint64_t saved_epoch = g_guest_tlb_fetch_epoch;
		const bool saved_front = jit_bc_front_enabled;
		const int saved_ir0 = s_ilk_ram_ir0_enabled, saved_ir0_rom = s_ilk_ram_ir0_rom_preset;
		const bool ram_flat = jit_indirect_lookup_ram_flat_enabled();
		const uint32_t saved_s1_low = ns_s1_low_armed;
		const uint32_t IR = 0x20u, PR = 0x4000u;
		const uint32_t TR = base + 0x00320000u, W2 = TR + 0x100u, PB = base + 0x00340000u;
		const uint32_t TR2 = TR ^ ((1u << JIT_BC_FRONT_SHIFT_LO) | (1u << JIT_BC_FRONT_SHIFT_HI)); /* other page, same front slot */
		const uint32_t NR = ROMB + ROMSZ;                    /* above the ROM span: a stub call */
		const uint32_t KT = (TR & 0xfffff000u) | 1u, KB = (PB & 0xfffff000u) | 1u;
		uint32_t *memo = (uint32_t *)ns_xlate_jit_fetch_memo_entry(TR);
		uint32_t saved_memo[4]; memcpy(saved_memo, memo, sizeof saved_memo);
		uint32_t *memo_nr = (uint32_t *)ns_xlate_jit_fetch_memo_entry(NR);
		uint32_t saved_memo_nr[4]; memcpy(saved_memo_nr, memo_nr, sizeof saved_memo_nr);
		ns_xlate_armed = 1; ns_xlate_requested = 1;
		ns_xlate_rom_area_base = ROMB; ns_xlate_rom_area_size = 0x00500000u;
		s_ilk_ram_src_enabled = 1;
		s_ilk_ram_enabled = 1;
		s_ilk_ram_ir0_enabled = 1;      /* #3218: the IR=0 arm laid (the fixture has no committed ROM; */
		s_ilk_ram_ir0_rom_preset = 0;   /*        say "not v02.27" explicitly) */
		jit_bc_front_enabled = true;
		s_ilk_ram_test_drop = ram_mutant;
		/* Packed by the writer's own helper (ns_xlate_fetch_memo.h), not by hand: counter index 2 =
		 * the mapped-admission counter, as the writer records for a mapped page. */
		auto set_memo = [&](uint32_t *m, uint32_t tag, uint32_t key, uint64_t epoch, uint32_t cls) {
			ns_xl_fc_record(*(ns_xl_fc_entry *)(void *)m, tag, key, epoch, cls, 2u);
		};
		auto memo_ok = [&](uint32_t key) { set_memo(memo, (TR & 0xfffff000u) | 1u, key, g_guest_tlb_fetch_epoch, 2u); };
		auto kcompile = [&](uint32_t pc, uint32_t key, uint32_t frame, ppc_jit_block &b) {
			b = {};
			ppc_jit_aarch64_xlate_prepare(pc, key, ram + ((frame & 0xfffff000u) - base));
			const bool built = ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
			ppc_jit_aarch64_xlate_done(pc, key);
			return built;
		};
		struct RC { uint64_t hits, hits_ir0, miss[JIT_ILK_RAM_MISS_COUNT], rom_hits, rom_miss[5], sites, refused[JIT_ILK_RAM_REFUSE_COUNT]; };
		auto rsnap = [&]() {
			RC c = {};
			c.hits = s_ilk_ram_hits; c.hits_ir0 = s_ilk_ram_hits_ir0; memcpy(c.miss, s_ilk_ram_miss, sizeof c.miss);
			c.rom_hits = jit_ilk_hits_total(); memcpy(c.rom_miss, s_ilk_miss, sizeof c.rom_miss);
			c.sites = s_ilk_ram_sites; memcpy(c.refused, s_ilk_ram_refused, sizeof c.refused);
			return c;
		};
		/* which = -1: one RAM (IR=1 arm) hit and nothing else; -3: one IR=0 arm hit and nothing else;
		 * else one RAM miss of `which` plus the stage-2 range miss the site then counts; -2: no RAM
		 * counter, one stage-2 range miss (no stub call) */
		auto rmoved = [&](const RC &a, int which) {
			const RC b = rsnap();
			uint64_t ram_total = b.hits - a.hits + (b.hits_ir0 - a.hits_ir0), rom_total = b.rom_hits - a.rom_hits;
			for (int i = 0; i < JIT_ILK_RAM_MISS_COUNT; ++i) ram_total += b.miss[i] - a.miss[i];
			for (int i = 0; i < 5; ++i) rom_total += b.rom_miss[i] - a.rom_miss[i];
			const bool range1 = b.rom_miss[JIT_ILK_MISS_RANGE] == a.rom_miss[JIT_ILK_MISS_RANGE] + 1;
			if (which == -1) return ram_total == 1 && b.hits == a.hits + 1 && rom_total == 0;
			if (which == -3) return ram_total == 1 && b.hits_ir0 == a.hits_ir0 + 1 && rom_total == 0;
			if (which == -2) return ram_total == 0 && rom_total == 1 && range1;
			return ram_total == 1 && b.miss[which] == a.miss[which] + 1 && rom_total == 1 && range1;
		};
		struct RF { const char *name; uint32_t op; bool rom_src; bool lk; };
		const RF rforms[] = {
			{ "ram-beqlr", 0x4d820020u, false, false },   /* general case-16 bclr */
			{ "ram-blr",   0x4e800020u, false, false },   /* the exact-blr shortcut */
			{ "ram-blrl",  0x4e800021u, false, true  },
			{ "rom-blr",   0x4e800020u, true,  false },
		};
		const RF *rf = NULL;
		uint32_t S = 0;
		char why[128];
		const char *cur = "setup";
		auto begin = [&](const char *c) {
			cur = c;
			fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] RUNNING case=ram-%s-%s\n", rf ? rf->name : "all", c);
			fflush(stderr);
		};
		auto end = [&]() {
			fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] DONE case=ram-%s-%s\n", rf ? rf->name : "all", cur);
		};
		auto rcheck = [&](bool c, const char *what) {
			if (!c) {
				snprintf(why, sizeof why, "ram-%s-%s-%s", rf ? rf->name : "all", cur, what);
				require(false, why);
			}
			return c;
		};
		/* 1 hit (r4 == inc, PC == target + 0x100), 0 today's exit (r4 == 0, PC == target), -1 other */
		auto rrun = [&](const ppc_jit_block &b, uint32_t target, uint32_t flags, uint32_t msr, uint32_t inc = 1) {
			raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S; raw[PPCR_CR / 4] = CR0_EQ;
			raw[PPCR_MSR / 4] = msr;
			raw[PPCR_LR / 4] = target; raw[PPCR_CTR / 4] = 0x9abcdef0u;
			raw[PPCR_SPCFLAGS / 4] = flags;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			const uint32_t r4 = raw[PPCR_GPR(4) / 4], npc = raw[PPCR_PC / 4];
			return (r4 == inc && npc == target + 0x100u) ? 1 : (r4 == 0 && npc == target) ? 0 : -1;
		};
		auto seed = [&]() {
			put(TR, 0x38840001u); put(TR + 4, branch(TR + 4, TR + 0x100u));
			put(PB, 0x38840005u); put(PB + 4, branch(PB + 4, PB + 0x100u));   /* frame B: r4 += 5 */
			put(TR2, 0x38840007u); put(TR2 + 4, branch(TR2 + 4, TR2 + 0x100u));
		};
		ppc_jit_block src = {}, tgt = {}, tmp = {};
		auto build = [&]() {
			ppc_jit_aarch64_flush();
			put(S, rf->op);
			seed();
			const bool t = kcompile(TR, KT, TR, tgt);
			const bool s = rf->rom_src ? compile(S, src) : kcompile(S, (S & 0xfffff000u) | 1u, S, src);
			memo_ok(KT);
			return t && s;
		};
		auto expect_miss = [&](const char *c, uint32_t flags, uint32_t msr, int reason) {
			begin(c);
			const RC a = rsnap();
			const bool r = rcheck(rrun(src, TR, flags, msr) == 0, "miss") && rcheck(rmoved(a, reason), "counted");
			end();
			return r;
		};
		auto expect_hit = [&](const char *c, uint32_t flags, uint32_t msr, uint32_t inc = 1) {
			begin(c);
			const RC a = rsnap();
			const bool r = rcheck(rrun(src, TR, flags, msr, inc) == 1, "hit") &&
			               rcheck(rmoved(a, (msr & IR) ? -1 : -3), "counted");
			end();
			return r;
		};
		ppc_jit_aarch64_flush();
		uint32_t *const stub_at = s_ilk_ram_stub;
		begin("memo-layout");
		rok = rcheck(stub_at != NULL && s_ilk_ram_stub_words > 0, "stub-laid") &&
		      rcheck(jit_ilk_ram_memo_layout_ok(jit_ilk_ram_memo_decode()), "layout-check");
		end();
		/* The real writer needs the XLATE TLB armed (guest_xlate_arm, which needs the physical
		 * geometry main_unix registers before a boot; the NS_TEST_HEX harness registers none, so
		 * this fixture process registers the fixture RAM and ROM once) and an aperture over TR's
		 * page, so ns_xlate_jit_fetch_class's aperture branch answers class 2 with key page | 2
		 * without a guest page table.  Both are permanent for this throwaway test process; nothing
		 * later in it fetches through guest_xlate (XLATE is unarmed again after these cases).  TR
		 * must lie in RAMBase..RAMSize for that branch. */
		begin("real-writer-setup");
		bool xl_ready = guest_xlate_arm();
		if (!xl_ready) {
			using namespace newsheep::nkdr::internal;
			GuestDataMmuPhysicalGeometry geo;
			geo.ram[geo.ram_count++] = GuestDataMmuPhysicalExtent(base, (uint32_t)size, (uintptr_t)ram);
			geo.rom = GuestDataMmuPhysicalExtent(ROMB, ROMSZ, (uintptr_t)rom);
			xl_ready = guest_data_mmu_live_register_geometry(geo) && guest_xlate_arm();
		}
		const bool writer_ready = rok &&
		    rcheck(TR >= RAMBase && TR - RAMBase < RAMSize, "tr-in-rambase") &&
		    rcheck(xl_ready, "xlate-arm") &&
		    rcheck(guest_xlate_add_aperture("ilk-ram-fixture", TR & 0xfffff000u, 0x1000u) >= 0, "aperture");
		rok = rok && writer_ready;
		end();
		rok = rok && rcheck(jit_bc_front_index(TR2) == jit_bc_front_index(TR) &&
		                    (TR2 & 0xfffff000u) != (TR & 0xfffff000u) && TR2 - base < size, "alias-geometry");
		const size_t n_forms = ram_only ? 1 : sizeof rforms / sizeof rforms[0];
		for (size_t fi = 0; fi < n_forms && rok; ++fi) {
			rf = &rforms[fi];
			S = rf->rom_src ? S_ROM : S_RAM;
			begin("build");
			const RC a0 = rsnap();
			rok = rcheck(build(), "compile") && rcheck(rsnap().sites == a0.sites + 1, "site-emitted");
			end();
			if (!rok) break;
			/* real-writer: the memo entry comes from ns_xlate_jit_fetch_class itself, first in the
			 * loop so a writer/stub disagreement is caught here (memo_decode_unchecked mutant). */
			for (int pr = 0; pr < 2 && rok; ++pr) {
				const uint32_t msr = IR | (pr ? PR : 0u);
				begin(pr ? "real-writer-pr-compile" : "real-writer-compile");
				memset(memo, 0, 16);   /* force the full path: no hand-written answer is reused */
				uint32_t wk = 0;
				const uint8_t *wh = NULL;
				const int wcls = ns_xlate_jit_fetch_class(TR, msr, &wk, &wh);
				const uint32_t want_key = (TR & 0xfffff000u) | 2u;
				rok = rcheck(wcls == 2 && wk == want_key, "writer-class2") &&
				      rcheck(memo[0] == ns_xl_fc_tag(TR, msr), "writer-recorded") &&
				      rcheck(kcompile(TR, wk, TR, tmp), "compile-writer-key");
				end();
				rok = rok && expect_hit(pr ? "real-writer-pr-hit" : "real-writer-hit", 0, msr);
				if (pr)
					rok = rok && expect_miss("real-writer-pr-flip", 0, IR, JIT_ILK_RAM_MISS_MEMO_TAG);
			}
			if (rok) {
				memo_ok(KT);
				begin("real-writer-restore");
				rok = rcheck(kcompile(TR, KT, TR, tgt), "compile-frame-a");
				end();
			}
			/* hit; the register file is kept for the switch-off differential */
			rok = rok && expect_hit("hit", 0, IR);
			if (rok && rf->lk) rok = rcheck(raw[PPCR_LR / 4] == S + 4, "lk-writes-lr");
			uint32_t hit_regs[PPCR_SPCFLAGS / 4];
			memcpy(hit_regs, raw, sizeof hit_regs);
			rok = rok && expect_hit("exec-return", JIT_SPCFLAG_JIT_EXEC_RETURN, IR);
			rok = rok && expect_miss("flag", 1u, IR, JIT_ILK_RAM_MISS_FLAGS) &&
			      expect_miss("flag31", 1u << 31, IR, JIT_ILK_RAM_MISS_FLAGS);
			if (rok) {   /* every latch id through the shared request, then the real alias request */
				static volatile uint32_t ram_dummy_latch = 0;
				for (unsigned id = 0; id < NS_JIT_LATCH_COUNT && rok; ++id) {
					raw[PPCR_SPCFLAGS / 4] = 0;
					ns_jit_flush_latch_request(&ram_dummy_latch, 1u, id);
					const uint32_t raised = raw[PPCR_SPCFLAGS / 4];
					rok = rcheck((raised & (1u << 11)) != 0, "flush-raised") &&
					      expect_miss("flush", raised, IR, JIT_ILK_RAM_MISS_FLUSH);
					ram_dummy_latch = 0;
				}
				raw[PPCR_SPCFLAGS / 4] = 0;
				ns_xlate_request_jit_flush(2u);
				const uint32_t raised = raw[PPCR_SPCFLAGS / 4];
				rok = rok && expect_miss("flush", raised, IR, JIT_ILK_RAM_MISS_FLUSH);
				ns_xlate_request_jit_flush(0u);
			}
			if (rok) {
				ns_dispatch_observe_arm(1ull << 31);
				rok = expect_miss("mask", 0, IR, JIT_ILK_RAM_MISS_MASK);
				*mask = 1ull << 63;
				rok = rok && expect_miss("mask", 0, IR, JIT_ILK_RAM_MISS_MASK);
				*mask = 0;
			}
			if (rok) {
				ns_xlate_requested = 0;
				rok = expect_miss("unrequested", 0, IR, JIT_ILK_RAM_MISS_XLATE);
				ns_xlate_requested = 1;
				ns_xlate_armed = 0;
				rok = rok && expect_miss("unarmed-run", 0, IR, JIT_ILK_RAM_MISS_XLATE);
				ns_xlate_armed = 1;
			}
			/* #3218: an IR=1 block (key page | 1) entered at IR=0: with the IR=0 arm laid the arm
			 * keys page | 0 and refuses on the key (without the arm it would be miss_ir). */
			rok = rok && expect_miss("ir0-ir1-block", 0, 0, JIT_ILK_RAM_MISS_IR0_FRONT_KEY);
			rok = rok && expect_miss("pr-flip", 0, IR | PR, JIT_ILK_RAM_MISS_MEMO_TAG);
			if (rok) {
				set_memo(memo, ((TR & 0xfffff000u) + 0x00800000u) | 1u, KT, g_guest_tlb_fetch_epoch, 2u);
				rok = expect_miss("other-page", 0, IR, JIT_ILK_RAM_MISS_MEMO_TAG);
				memo_ok(KT);
			}
			if (rok) {
				g_guest_tlb_fetch_epoch++;
				rok = expect_miss("epoch", 0, IR, JIT_ILK_RAM_MISS_MEMO_EPOCH);
				g_guest_tlb_fetch_epoch += 0x100000000ull;   /* the high 16 bits are compared too */
				memo_ok(KT);
				rok = rok && expect_hit("epoch-refreshed", 0, IR);
				g_guest_tlb_fetch_epoch -= 0x100000000ull;
				rok = rok && expect_miss("epoch", 0, IR, JIT_ILK_RAM_MISS_MEMO_EPOCH);
				memo_ok(KT);
			}
			if (rok) {
				set_memo(memo, (TR & 0xfffff000u) | 1u, KT, g_guest_tlb_fetch_epoch, 1u);
				rok = expect_miss("class1", 0, IR, JIT_ILK_RAM_MISS_MEMO_CLASS);
				set_memo(memo, (TR & 0xfffff000u) | 1u, KT, g_guest_tlb_fetch_epoch, 0u);
				rok = rok && expect_miss("class0", 0, IR, JIT_ILK_RAM_MISS_MEMO_CLASS);
				memo_ok(KT);
			}
			if (rok) {   /* same EA, different backing */
				memo_ok(KB);
				rok = expect_miss("remap", 0, IR, JIT_ILK_RAM_MISS_FRONT_KEY);
				begin("remap-recompile");
				rok = rok && rcheck(kcompile(TR, KB, PB, tmp), "compile-frame-b");
				end();
				rok = rok && expect_hit("remap-frame-b-runs", 0, IR, 5u);
				memo_ok(KT);
				begin("remap-restore");
				rok = rok && rcheck(kcompile(TR, KT, TR, tgt), "compile-frame-a");
				end();
				rok = rok && expect_hit("remap-restored", 0, IR);
			}
			if (rok) {   /* two EAs on one frame: TR2 compiled under TR's key, in TR's front slot */
				begin("alias-compile");
				rok = rcheck(kcompile(TR2, KT, TR, tmp), "compile-alias") &&
				      rcheck(jit_bc_front[jit_bc_front_index(TR)] != NULL &&
				             jit_bc_front[jit_bc_front_index(TR)]->pc == TR2, "alias-in-slot");
				end();
				rok = rok && expect_miss("alias", 0, IR, JIT_ILK_RAM_MISS_FRONT_PC);
				(void)jit_bc_lookup(TR);   /* the hash walk re-remembers TR in its slot */
				rok = rok && expect_hit("alias-restored", 0, IR);
			}
			if (rok) {   /* icbi: range invalidation nulls code in place (and clears flat slot) */
				ppc_jit_aarch64_invalidate_range(TR, TR + 4u);
				rok = expect_miss("icbi", 0, IR, ram_flat ? JIT_ILK_RAM_MISS_FRONT_EMPTY : JIT_ILK_RAM_MISS_CODE);
				put(TR, 0x38840003u);
				begin("icbi-recompile");
				rok = rok && rcheck(kcompile(TR, KT, TR, tgt), "recompile");
				end();
				rok = rok && expect_hit("icbi-new-body-runs", 0, IR, 3u);
				ppc_jit_aarch64_invalidate_range(TR, TR + 4u);
				put(TR, 0x38840001u);
				begin("icbi-restore");
				rok = rok && rcheck(kcompile(TR, KT, TR, tgt), "restore");
				end();
			}
			if (rok) {   /* single-PC kill forgets the front slot */
				jit_bc_invalidate_pc(TR);
				rok = expect_miss("pc-kill", 0, IR, JIT_ILK_RAM_MISS_FRONT_EMPTY);
				begin("pc-kill-recompile");
				rok = rok && rcheck(kcompile(TR, KT, TR, tgt), "recompile");
				end();
				rok = rok && expect_hit("pc-kill-recompiled", 0, IR);
			}
			jit_bc_entry *e = jit_bc_find_entry(TR);
			rok = rok && rcheck(e != NULL && e->code && e->chain_code && e->complete && e->xl_key == KT, "entry");
			if (rok) {   /* white-box entry states (incomplete with a live chain entry is forged) */
				e->complete = false;
				jit_bc_front_remember(e);
				rok = expect_miss("forged-incomplete", 0, IR, ram_flat ? JIT_ILK_RAM_MISS_FRONT_EMPTY : JIT_ILK_RAM_MISS_INCOMPLETE);
				e->complete = true;
				uint32_t *ch = e->chain_code;
				e->chain_code = NULL;
				jit_bc_front_remember(e);
				rok = rok && expect_miss("chain-null", 0, IR, JIT_ILK_RAM_MISS_CHAIN);
				e->chain_code = ch;
				const uint32_t fidx_tr = jit_bc_front_index(TR);
				jit_bc_entry **slot = &jit_bc_front[fidx_tr];
				*slot = NULL;
				s_jit_bc_front_flat_block.slot[fidx_tr] = { 0u, 0u, NULL };
				rok = rok && expect_miss("front-empty", 0, IR, JIT_ILK_RAM_MISS_FRONT_EMPTY);
				jit_bc_front_remember(e);
				rok = rok && expect_hit("states-restored", 0, IR);
			}
			if (rok) {   /* forged: a class-2 memo answer and a front entry for a non-RAM PC (the real
				         * memo stores class 2 only for ram_pc, so only not_ram refuses this state) */
				jit_bc_entry fake = *e;
				fake.pc = NR;
				const uint32_t fidx_nr = jit_bc_front_index(NR);
				jit_bc_entry **slot = &jit_bc_front[fidx_nr];
				jit_bc_entry *const saved_slot = *slot;
				const jit_bc_front_flat_entry saved_flat = s_jit_bc_front_flat_block.slot[fidx_nr];
				*slot = &fake;
				s_jit_bc_front_flat_block.slot[fidx_nr] = { fake.pc, fake.xl_key, fake.chain_code };
				set_memo(memo_nr, (NR & 0xfffff000u) | 1u, KT, g_guest_tlb_fetch_epoch, 2u);
				begin("forged-not-ram");
				const RC a = rsnap();
				const int out = rrun(src, NR, 0, IR);
				rok = rcheck(out == 0, "miss") && rcheck(rmoved(a, JIT_ILK_RAM_MISS_NOT_RAM), "counted");
				end();
				*slot = saved_slot;
				s_jit_bc_front_flat_block.slot[fidx_nr] = saved_flat;
				memcpy(memo_nr, saved_memo_nr, sizeof saved_memo_nr);
			}
			/* ---- #3218 the IR=0 arm: TR's block recompiled under the IR=0 key and entered at
			 * MSR[IR] = 0 (the fixture RAM is 0x10000000.., above s1::LOW_END, as NanoKernel code
			 * at 0x00fxxxxx is).  No memo entry is involved at IR=0. */
			const uint32_t K0 = ns_xl_ir0_key(TR);
			if (rok) {   /* the real C writer's IR=0 answer is the key the arm hits on */
				begin("ir0-real-writer-compile");
				uint32_t wk = 0;
				const uint8_t *wh = NULL;
				const int wcls = ns_xlate_jit_fetch_class(TR, 0u, &wk, &wh);
				rok = rcheck(wcls == 2 && wk == K0 && K0 == (TR & 0xfffff000u), "writer-class2-key") &&
				      rcheck(wh == ram + ((TR & 0xfffff000u) - base), "writer-frame") &&
				      rcheck(kcompile(TR, wk, TR, tgt), "compile-ir0");
				end();
				rok = rok && expect_hit("ir0-real-writer-hit", 0, 0);
			}
			rok = rok && expect_hit("ir0-hit", 0, 0) && expect_hit("ir0-pr-hit", 0, PR) &&
			      expect_hit("ir0-exec-return", JIT_SPCFLAG_JIT_EXEC_RETURN, 0);
			rok = rok && expect_miss("ir0-flag", 1u, 0, JIT_ILK_RAM_MISS_FLAGS);
			if (rok) {   /* the alias re-check waits for an IR=1 dispatch: every IR=0 call misses on flush */
				raw[PPCR_SPCFLAGS / 4] = 0;
				ns_xlate_request_jit_flush(2u);
				const uint32_t raised = raw[PPCR_SPCFLAGS / 4];
				rok = rcheck((raised & (1u << 11)) != 0, "flush-raised") &&
				      expect_miss("ir0-flush", raised, 0, JIT_ILK_RAM_MISS_FLUSH);
				ns_xlate_request_jit_flush(0u);
			}
			if (rok) {
				ns_dispatch_observe_arm(1ull << 31);
				rok = expect_miss("ir0-mask", 0, 0, JIT_ILK_RAM_MISS_MASK);
				*mask = 0;
			}
			if (rok) {
				ns_xlate_armed = 0;
				rok = expect_miss("ir0-unarmed-run", 0, 0, JIT_ILK_RAM_MISS_XLATE);
				ns_xlate_armed = 1;
			}
			/* an IR=0 block entered at IR=1: the memo answers key page | 1, the block holds page | 0 */
			rok = rok && expect_miss("ir0-block-at-ir1", 0, IR, JIT_ILK_RAM_MISS_FRONT_KEY);
			if (rok) {   /* icbi nulls code in place (and clears flat slot): miss, then recompiled body runs */
				ppc_jit_aarch64_invalidate_range(TR, TR + 4u);
				rok = expect_miss("ir0-icbi", 0, 0, ram_flat ? JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY : JIT_ILK_RAM_MISS_IR0_CODE);
				put(TR, 0x38840003u);
				begin("ir0-icbi-recompile");
				rok = rok && rcheck(kcompile(TR, K0, TR, tgt), "recompile");
				end();
				rok = rok && expect_hit("ir0-icbi-new-body-runs", 0, 0, 3u);
				ppc_jit_aarch64_invalidate_range(TR, TR + 4u);
				put(TR, 0x38840001u);
				begin("ir0-icbi-restore");
				rok = rok && rcheck(kcompile(TR, K0, TR, tgt), "restore");
				end();
			}
			if (rok) {
				jit_bc_invalidate_pc(TR);
				rok = expect_miss("ir0-pc-kill", 0, 0, JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY);
				begin("ir0-pc-kill-recompile");
				rok = rok && rcheck(kcompile(TR, K0, TR, tgt), "recompile");
				end();
				rok = rok && expect_hit("ir0-pc-kill-recompiled", 0, 0);
			}
			if (rok) {   /* slot reuse: TR2 (another page, same front slot) compiled under ITS IR=0 key */
				begin("ir0-alias-compile");
				rok = rcheck(kcompile(TR2, ns_xl_ir0_key(TR2), TR2, tmp), "compile-alias") &&
				      rcheck(jit_bc_front[jit_bc_front_index(TR)] != NULL &&
				             jit_bc_front[jit_bc_front_index(TR)]->pc == TR2, "alias-in-slot");
				end();
				rok = rok && expect_miss("ir0-alias", 0, 0, JIT_ILK_RAM_MISS_IR0_FRONT_PC);
				(void)jit_bc_lookup(TR);
				rok = rok && expect_hit("ir0-alias-restored", 0, 0);
			}
			jit_bc_entry *e0 = jit_bc_find_entry(TR);
			rok = rok && rcheck(e0 != NULL && e0->code && e0->chain_code && e0->complete && e0->xl_key == K0, "ir0-entry");
			if (rok) {   /* white-box entry states */
				e0->complete = false;
				jit_bc_front_remember(e0);
				rok = expect_miss("ir0-forged-incomplete", 0, 0, ram_flat ? JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY : JIT_ILK_RAM_MISS_IR0_INCOMPLETE);
				e0->complete = true;
				uint32_t *ch = e0->chain_code;
				e0->chain_code = NULL;
				jit_bc_front_remember(e0);
				rok = rok && expect_miss("ir0-chain-null", 0, 0, JIT_ILK_RAM_MISS_IR0_CHAIN);
				e0->chain_code = ch;
				const uint32_t fidx_tr0 = jit_bc_front_index(TR);
				jit_bc_entry **slot = &jit_bc_front[fidx_tr0];
				*slot = NULL;
				s_jit_bc_front_flat_block.slot[fidx_tr0] = { 0u, 0u, NULL };
				rok = rok && expect_miss("ir0-front-empty", 0, 0, JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY);
				jit_bc_front_remember(e0);
				rok = rok && expect_hit("ir0-states-restored", 0, 0);
			}
			/* forged front entries (a copy of TR's live IR=0 entry, keyed for the forged PC) where the
			 * arm must refuse before the front checks: below s1::LOW_END with S1 armed and unarmed
			 * (ir0_low), and outside [RAMBase, RAMBase + RAMSize) on both sides (ir0_range).  The
			 * fixture RAM holds no such PC, so these states are forged; a stub that served one would
			 * enter TR's block (r4 == 1 and PC == TR + 0x100: rrun reports "other"). */
			auto forged_ir0 = [&](const char *c, uint32_t at, int reason) {
				jit_bc_entry fake = *e0;
				fake.pc = at;
				fake.xl_key = ns_xl_ir0_key(at);
				const uint32_t fidx_at = jit_bc_front_index(at);
				jit_bc_entry **slot = &jit_bc_front[fidx_at];
				jit_bc_entry *const saved_slot = *slot;
				const jit_bc_front_flat_entry saved_flat = s_jit_bc_front_flat_block.slot[fidx_at];
				*slot = &fake;
				s_jit_bc_front_flat_block.slot[fidx_at] = { fake.pc, fake.xl_key, fake.chain_code };
				begin(c);
				const RC a = rsnap();
				const int out = rrun(src, at, 0, 0);
				const bool r = rcheck(out == 0, "miss") && rcheck(rmoved(a, reason), "counted");
				end();
				*slot = saved_slot;
				s_jit_bc_front_flat_block.slot[fidx_at] = saved_flat;
				return r;
			};
			if (rok) {
				const uint32_t LOWT = 0x00320000u;
				rok = rcheck(LOWT < s1::LOW_END && LOWT < RAMBase, "low-geometry");
				ns_s1_low_armed = 0;
				rok = rok && forged_ir0("ir0-low-s1-off", LOWT, JIT_ILK_RAM_MISS_IR0_LOW);
				ns_s1_low_armed = 1;
				rok = rok && forged_ir0("ir0-low-s1-armed", LOWT, JIT_ILK_RAM_MISS_IR0_LOW);
				ns_s1_low_armed = saved_s1_low;
				const uint32_t ABOVE = RAMBase + RAMSize, BELOW = RAMBase - 0x00100000u;
				rok = rok && rcheck(ABOVE < ROMB && BELOW >= s1::LOW_END, "range-geometry") &&
				      forged_ir0("ir0-range-above", ABOVE, JIT_ILK_RAM_MISS_IR0_RANGE) &&
				      forged_ir0("ir0-range-below", BELOW, JIT_ILK_RAM_MISS_IR0_RANGE);
			}
			if (rok) {   /* metadata flush (pool reuse) forgets the slot */
				jit_bc_flush();
				rok = expect_miss("ir0-meta-flush", 0, 0, JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY);
			}
			/* the lay-time v02.27 refusal, and the switch off: the next layout lays the stage-1 stub
			 * (no arm), an IR=0 target misses on `ir` as in stage 1, and the stub has the stage-1
			 * word count.  v02.27 runs in mutant mode too, so the ir0_v0227 mutant is killed here. */
			auto ir0_unlaid = [&](const char *c, int *ir0_flag, int value, int want_why) {
				const int saved = *ir0_flag;
				const uint64_t on_words = s_ilk_ram_stub_words;
				*ir0_flag = value;
				begin(c);
				bool r = rcheck(build(), "rebuild") && rcheck(s_ilk_ram_stub == stub_at, "stub-laid") &&
				         rcheck(!s_ilk_ram_ir0_laid && s_ilk_ram_ir0_why == want_why, "arm-not-laid") &&
				         rcheck(kcompile(TR, K0, TR, tgt), "compile-ir0");
				const uint64_t off_words = s_ilk_ram_stub_words;
				const RC a = rsnap();
				r = r && rcheck(rrun(src, TR, 0, 0) == 0, "miss") && rcheck(rmoved(a, JIT_ILK_RAM_MISS_IR), "counted");
				end();
				*ir0_flag = saved;
				begin(c);   /* re-lay with the arm for the cases that follow */
				r = r && rcheck(build(), "rebuild-on") && rcheck(s_ilk_ram_ir0_laid, "arm-back");
				end();
				fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target ir0 %s stub_words on=%llu off=%llu "
				        "hit_words ir1=%u ir0=%u\n", c, (unsigned long long)on_words,
				        (unsigned long long)off_words, s_ilk_ram_hit_words[0], s_ilk_ram_hit_words[1]);
				return r;
			};
			rok = rok && ir0_unlaid("ir0-v0227", &s_ilk_ram_ir0_rom_preset, 1, 2);
			if (!ram_only)
				rok = rok && ir0_unlaid("ir0-switch-off", &s_ilk_ram_ir0_enabled, 0, 1);
			/* #3218 review: shadow verify mode (ns_ilk_verify.h).  With an arm in verify mode the stub
			 * takes no hit: it records the block it would have entered and exits as on a miss (no RAM
			 * counter, the stage-2 range miss), and the dispatcher's grader classifies the prediction.
			 * Here the grader is driven directly, as the dispatcher would call it: once with the block
			 * C's own keyed lookup returns (agree), once with another block's code (forged
			 * disagreement: different), once with another PC (unmatched), and once on the S1 divert;
			 * then the IR=1 arm the same way (agree). */
			auto ilkv = [&](int a, int c) { return s_ilkv_cls[a][c]; };
			if (rok) {
				const int saved_v0 = s_ilk_ram_ir0_enabled;
				s_ilk_ram_ir0_enabled = 2;
				begin("ir0-verify-setup");
				rok = rcheck(build(), "rebuild") && rcheck(s_ilk_ram_ir0_laid, "arm-laid") &&
				      rcheck(kcompile(TR, K0, TR, tgt), "compile-ir0");
				end();
				jit_bc_entry *ev = rok ? jit_bc_find_entry(TR) : NULL;
				rok = rok && rcheck(ev && ev->code && ev->xl_key == K0, "entry");
				auto predict = [&](const char *c) {
					begin(c);
					const RC a = rsnap();
					const uint64_t p0 = s_ilkv_pred[1];
					ns_ilk_verify.arm = 0;
					const bool r = rcheck(rrun(src, TR, 0, 0) == 0, "no-jump") && rcheck(rmoved(a, -2), "miss-only") &&
					               rcheck(s_ilkv_pred[1] == p0 + 1, "predicted") &&
					               rcheck(ns_ilk_verify.arm == 2 && ns_ilk_verify.pc == TR && ns_ilk_verify.key == K0 &&
					                      ns_ilk_verify.code == (uint64_t)(uintptr_t)ev->code &&
					                      ns_ilk_verify.chain == (uint64_t)(uintptr_t)ev->chain_code, "slot");
					end();
					return r;
				};
				uint32_t xk = 0;
				const uint8_t *xh = NULL;
				if (rok && predict("ir0-verify-predict")) {
					/* the dispatcher's own answer for this PC at IR=0 */
					const int xc = ns_xlate_jit_fetch_class(TR, 0u, &xk, &xh);
					const void *cfn = (const void *)ppc_jit_aarch64_xlate_lookup(TR, xk, xh);
					const uint64_t g0 = ilkv(1, ILKV_AGREE);
					begin("ir0-verify-agree");
					ppc_jit_aarch64_ilk_verify_note(TR, NS_ILKV_DISPATCH, cfn, xc, xk, 0, 0);
					rok = rcheck(cfn != NULL && ilkv(1, ILKV_AGREE) == g0 + 1 && ns_ilk_verify.arm == 0, "agree");
					end();
				} else
					rok = false;
				if (rok && predict("ir0-verify-predict2")) {   /* forged: C about to run TR2's block */
					jit_bc_entry *e2 = jit_bc_find_entry(TR2);
					ppc_jit_block b2 = {};
					if (!e2)
						rok = rcheck(kcompile(TR2, ns_xl_ir0_key(TR2), TR2, b2), "compile-tr2") &&
						      (e2 = jit_bc_find_entry(TR2)) != NULL;
					const uint64_t d0 = ilkv(1, ILKV_DIFFERENT);
					begin("ir0-verify-forged-different");
					if (rok)
						ppc_jit_aarch64_ilk_verify_note(TR, NS_ILKV_DISPATCH, (const void *)e2->code, 2, K0, 0, 0);
					rok = rok && rcheck(ilkv(1, ILKV_DIFFERENT) == d0 + 1, "caught");
					end();
					(void)jit_bc_lookup(TR);   /* TR2 shares TR's front slot: re-remember TR there */
				} else
					rok = false;
				if (rok && predict("ir0-verify-predict3")) {   /* C's next decision is another PC */
					const uint64_t u0 = ilkv(1, ILKV_UNMATCHED);
					begin("ir0-verify-unmatched");
					ppc_jit_aarch64_ilk_verify_note(TR + 0x100u, NS_ILKV_DISPATCH, (const void *)ev->code, 2, K0, 0, 0);
					rok = rcheck(ilkv(1, ILKV_UNMATCHED) == u0 + 1, "unmatched");
					end();
				} else
					rok = false;
				if (rok && predict("ir0-verify-predict4")) {   /* C diverts the PC (S1) */
					const uint64_t s0 = ilkv(1, ILKV_S1);
					begin("ir0-verify-s1");
					ppc_jit_aarch64_ilk_verify_note(TR, NS_ILKV_S1, NULL, 0, 0, 0, 0);
					rok = rcheck(ilkv(1, ILKV_S1) == s0 + 1, "s1");
					end();
				} else
					rok = false;
				s_ilk_ram_ir0_enabled = saved_v0;
				/* the IR=1 arm in verify mode: predict at IR=1 on TR's IR=1 block, then agree */
				const int saved_v1 = s_ilk_ram_enabled;
				s_ilk_ram_enabled = 2;
				begin("ir1-verify-predict");
				rok = rok && rcheck(build(), "rebuild");   /* TR compiled under KT, memo set */
				jit_bc_entry *e1 = rok ? jit_bc_find_entry(TR) : NULL;
				const RC a1 = rsnap();
				const uint64_t p1 = s_ilkv_pred[0];
				ns_ilk_verify.arm = 0;
				rok = rok && rcheck(e1 && e1->xl_key == KT, "entry") && rcheck(rrun(src, TR, 0, IR) == 0, "no-jump") &&
				      rcheck(rmoved(a1, -2), "miss-only") && rcheck(s_ilkv_pred[0] == p1 + 1, "predicted") &&
				      rcheck(ns_ilk_verify.arm == 1 && ns_ilk_verify.code == (uint64_t)(uintptr_t)e1->code, "slot");
				end();
				if (rok) {
					const int xc = ns_xlate_jit_fetch_class(TR, IR, &xk, &xh);
					const void *cfn = (const void *)ppc_jit_aarch64_xlate_lookup(TR, xk, xh);
					const uint64_t g1 = ilkv(0, ILKV_AGREE);
					begin("ir1-verify-agree");
					ppc_jit_aarch64_ilk_verify_note(TR, NS_ILKV_DISPATCH, cfn, xc, xk, 0, IR);
					rok = rcheck(ilkv(0, ILKV_AGREE) == g1 + 1, "agree");
					end();
				}
				s_ilk_ram_enabled = saved_v1;
				ns_ilk_verify.arm = 0;
				begin("verify-off-again");
				rok = rok && rcheck(build(), "rebuild-on") && rcheck(s_ilk_ram_ir0_laid, "arm-back");
				end();
			}
			if (rok) {   /* back to the IR=1 block at TR for the stage-1 cases that follow */
				begin("ir0-restore-ir1");
				rok = rcheck(kcompile(TR, KT, TR, tgt), "compile-frame-a");
				memo_ok(KT);
				end();
				rok = rok && expect_hit("ir0-restored-ir1-hit", 0, IR);
			}
			if (rok) {   /* late target: the stub reads the tables now, no back-patch */
				ppc_jit_aarch64_flush();
				rok = rcheck(s_ilk_ram_stub == stub_at, "stub-relaid-same-place");
				put(S, rf->op); seed();
				begin("late-compile-source");
				rok = rok && rcheck(rf->rom_src ? compile(S, src) : kcompile(S, (S & 0xfffff000u) | 1u, S, src), "src");
				end();
				memo_ok(KT);
				rok = rok && expect_miss("late-target", 0, IR, JIT_ILK_RAM_MISS_FRONT_EMPTY);
				begin("late-compile-target");
				rok = rok && rcheck(kcompile(TR, KT, TR, tgt), "tgt");
				end();
				rok = rok && expect_hit("late-target-hit", 0, IR);
			}
			if (rok) {   /* metadata flush: pool slots reused, front cleared, the source's bytes stay */
				jit_bc_flush();
				rok = expect_miss("meta-flush", 0, IR, JIT_ILK_RAM_MISS_FRONT_EMPTY);
			}
			if (rok) {   /* forced capacity reset (pool full) */
				begin("capacity");
				rok = rcheck(build(), "rebuild");
				const unsigned long long ff0 = jit_cache_forced_flushes;
				ppc_jit_aarch64_test_set_block_pool_limit(jit_bc_pool_next);
				ppc_jit_block x = {};
				(void)ppc_jit_aarch64_compile(TR2, ram, size, &x);   /* pool full -> full reset first */
				ppc_jit_aarch64_test_set_block_pool_limit(-1);
				rok = rok && rcheck(jit_cache_forced_flushes == ff0 + 1, "forced-reset") &&
				      rcheck(s_ilk_ram_stub == stub_at, "stub-relaid-same-place") &&
				      rcheck(jit_bc_find_entry(TR) == NULL &&
				             (jit_bc_front[jit_bc_front_index(TR)] == NULL ||
				              jit_bc_front[jit_bc_front_index(TR)]->pc != TR), "front-cleared");
				end();
				rok = rok && rcheck(build(), "rebuild-after") && expect_hit("capacity-rebuilt", 0, IR);
			}
			if (rok && !ram_only) {   /* switch off: no stub, no site words, today's exit */
				ppc_jit_block on = src;
				const size_t on_words = on.code_size / 4u;
				s_ilk_ram_enabled = 0;
				begin("switch-off");
				const RC a = rsnap();
				rok = rcheck(build(), "compile") && rcheck(s_ilk_ram_stub == NULL, "no-stub");
				const RC b = rsnap();
				rok = rok && rcheck(b.sites == a.sites && b.refused[JIT_ILK_RAM_REFUSE_SWITCH] ==
				                    a.refused[JIT_ILK_RAM_REFUSE_SWITCH] + 1, "refused-switch");
				const size_t off_words = src.code_size / 4u;
				const RC c = rsnap();
				rok = rok && rcheck(rrun(src, TR, 0, IR) == 0, "miss") && rcheck(rmoved(c, -2), "no-ram-counter");
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)tgt.code, regs);   /* the dispatcher's next block */
				bool same = memcmp(hit_regs, raw, sizeof hit_regs) == 0;
				if (!same)
					for (unsigned w = 0; w < PPCR_SPCFLAGS / 4; ++w)
						if (hit_regs[w] != raw[w]) {
							fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] diff word=%u off=%u hit=%08x old=%08x\n",
							        w, w * 4u, hit_regs[w], raw[w]);
							break;
						}
				rok = rok && rcheck(same, "hit-equals-old-exit-then-dispatch");
				end();
				fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target site-words form=%s on=%zu off=%zu "
				        "delta=%ld stub_words=%llu\n", rf->name, on_words, off_words,
				        (long)on_words - (long)off_words, (unsigned long long)s_ilk_ram_stub_words);
				s_ilk_ram_enabled = 1;
				ppc_jit_aarch64_flush();
				rok = rok && rcheck(s_ilk_ram_stub == stub_at, "stub-back");
			}
			/* NS_M18_NK_COPY_ACCESS custody requested (the latch preset, as the env would resolve it):
			 * the next layout lays no stub, the site is refused nk_copy_access (not no_stub: the reason
			 * names why), no site words, today's exit.  Run in mutant mode too, so the nk_copy mutant
			 * (refusal dropped) is killed here. */
			if (rok) {
				const int saved_nk = s_ilk_ram_nk_copy;
				s_ilk_ram_nk_copy = 1;
				begin("nk-copy-access");
				const RC a = rsnap();
				rok = rcheck(build(), "compile") && rcheck(s_ilk_ram_stub == NULL, "no-stub");
				const RC b = rsnap();
				rok = rok && rcheck(b.sites == a.sites && b.refused[JIT_ILK_RAM_REFUSE_NK_COPY] ==
				                    a.refused[JIT_ILK_RAM_REFUSE_NK_COPY] + 1, "refused-nk-copy");
				const RC c = rsnap();
				rok = rok && rcheck(rrun(src, TR, 0, IR) == 0, "miss") && rcheck(rmoved(c, -2), "no-ram-counter");
				const RC d = rsnap();   /* #3218: the IR=0 arm goes with the stub */
				rok = rok && rcheck(rrun(src, TR, 0, 0) == 0, "miss-ir0") && rcheck(rmoved(d, -2), "no-ram-counter-ir0") &&
				      rcheck(!s_ilk_ram_ir0_laid && s_ilk_ram_ir0_why == 3, "ir0-why-no-stub");
				end();
				s_ilk_ram_nk_copy = saved_nk;
				ppc_jit_aarch64_flush();
				rok = rok && rcheck(s_ilk_ram_stub == stub_at, "stub-back");
			}
			if (rok && !ram_only) {   /* source compiled before XLATE armed: no site */
				ppc_jit_aarch64_flush();
				put(S, rf->op); seed();
				begin("unarmed-compile");
				rok = rcheck(kcompile(TR, KT, TR, tgt), "tgt");
				ns_xlate_armed = 0;
				const RC a = rsnap();
				rok = rok && rcheck(compile(S, src), "src");
				ns_xlate_armed = 1;
				const RC b = rsnap();
				rok = rok && rcheck(b.sites == a.sites && b.refused[JIT_ILK_RAM_REFUSE_UNARMED] ==
				                    a.refused[JIT_ILK_RAM_REFUSE_UNARMED] + 1, "refused-unarmed");
				memo_ok(KT);
				const RC c = rsnap();
				rok = rok && rcheck(rrun(src, TR, 0, IR) == 0, "miss") && rcheck(rmoved(c, -2), "no-ram-counter");
				end();
			}
			/* #3187/#3221: RAM jump-cache hit-path #1951 icount charge (NS_ICOUNT_EXACT=1).
			 * A 3-instruction source block (`nop; nop; bclr`) jumping straight into a
			 * 2-instruction RAM target (`addi; b`) must charge 3 + 2 = 5 on BOTH the IR=1
			 * and IR=0 hit arms (matching miss 3 + direct target 2 = 5), and never drop
			 * or double-charge the source block's 3 instructions.  Runs in mutant mode too
			 * so NS_TEST_JIT_ILK_RAM_MUTANT=icount_hit is killed by icount-hit. */
			if (rok && ns_icount_armed()) {
				ppc_jit_aarch64_flush();
				put(S, 0x60000000u);
				put(S + 4u, 0x60000000u);
				put(S + 8u, rf->op);
				seed();
				begin("icount-compile");
				const RC a0 = rsnap();
				rok = rcheck(kcompile(TR, KT, TR, tgt), "tgt") &&
				      rcheck(rf->rom_src ? compile(S, src) : kcompile(S, (S & 0xfffff000u) | 1u, S, src), "src") &&
				      rcheck(rsnap().sites == a0.sites + 1, "site-emitted");
				memo_ok(KT);
				end();
				uint64_t d_ir1 = 0, d_ir0 = 0, d_miss = 0, d_tgt = 0;
				if (rok) {
					begin("icount-hit");
					const RC a = rsnap();
					const uint64_t t0 = ns_icount_state()->total;
					const uint64_t l0 = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT];
					const int out = rrun(src, TR, 0, IR);
					d_ir1 = ns_icount_state()->total - t0;
					const uint64_t dl = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT] - l0;
					rok = rcheck(out == 1, "hit") && rcheck(rmoved(a, -1), "counted") &&
					      rcheck(!rf->lk || raw[PPCR_LR / 4] == S + 12u, "lk-writes-lr") &&
					      rcheck(d_ir1 == 5u && dl == 5u, "charge");
					end();
				}
				if (rok) {
					begin("icount-ir0-hit");
					rok = rcheck(kcompile(TR, K0, TR, tgt), "compile-ir0");
					const RC a = rsnap();
					const uint64_t t0 = ns_icount_state()->total;
					const uint64_t l0 = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT];
					const int out = rok ? rrun(src, TR, 0, 0) : -1;
					d_ir0 = ns_icount_state()->total - t0;
					const uint64_t dl = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT] - l0;
					rok = rok && rcheck(out == 1, "hit") && rcheck(rmoved(a, -3), "counted") &&
					      rcheck(d_ir0 == 5u && dl == 5u, "charge");
					end();
				}
				if (rok) {
					begin("icount-miss");
					rok = rcheck(kcompile(TR, KT, TR, tgt), "compile-ir1");
					memo_ok(KT);
					const RC a = rsnap();
					const uint64_t t0 = ns_icount_state()->total;
					const uint64_t l0 = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT];
					const int out = rok ? rrun(src, TR, 1u, IR) : -1;
					d_miss = ns_icount_state()->total - t0;
					const uint64_t dl_m = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT] - l0;
					const uint64_t t1 = ns_icount_state()->total;
					const uint64_t l1 = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT];
					if (rok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)tgt.code, regs);
					d_tgt = ns_icount_state()->total - t1;
					const uint64_t dl_t = ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT] - l1;
					rok = rok && rcheck(out == 0, "miss") &&
					      rcheck(rmoved(a, JIT_ILK_RAM_MISS_FLAGS), "counted") &&
					      rcheck(d_miss == 3u && dl_m == 3u, "miss-charge") &&
					      rcheck(d_tgt == 2u && dl_t == 2u && d_miss + d_tgt == d_ir1, "parity");
					end();
				}
				if (rok)
					fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target icount form=%s "
					        "ir1=%llu ir0=%llu miss=%llu tgt=%llu PASS\n",
					        rf->name, (unsigned long long)d_ir1, (unsigned long long)d_ir0,
					        (unsigned long long)d_miss, (unsigned long long)d_tgt);
				put(S, rf->op);
				put(S + 4u, 0u);
				put(S + 8u, 0u);
			}
			if (rok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target form=%s PASS\n", rf->name);
		}
		const int saved_bcctr = s_ilk_ram_bcctr_enabled;
		if (rok && !ram_only) {   /* RAM-target even-CTR bcctr (NS_JIT_JUMP_CACHE_RAM_BCCTR) */
			s_ilk_ram_bcctr_enabled = 1;
			const struct BC { const char *name; uint32_t op; bool rom_src; bool lk; } bcforms[] = {
				{ "ram-bctr",   0x4e800420u, false, false },
				{ "ram-bctrl",  0x4e800421u, false, true  },
				{ "ram-beqctr", 0x4d820420u, false, false },
				{ "rom-bctr",   0x4e800420u, true,  false },
			};
			for (size_t bi = 0; bi < sizeof bcforms / sizeof bcforms[0] && rok; ++bi) {
				const BC *bf = &bcforms[bi];
				S = bf->rom_src ? S_ROM : S_RAM;
				rf = NULL;
				auto bc_begin = [&](const char *c) {
					cur = c;
					fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] RUNNING case=ram-%s-%s\n", bf->name, c);
					fflush(stderr);
				};
				auto bc_end = [&]() {
					fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] DONE case=ram-%s-%s\n", bf->name, cur);
				};
				auto bc_check = [&](bool c, const char *what) {
					if (!c) {
						snprintf(why, sizeof why, "ram-%s-%s-%s", bf->name, cur, what);
						require(false, why);
					}
					return c;
				};
				auto bc_build = [&]() {
					ppc_jit_aarch64_flush();
					put(S, bf->op);
					seed();
					const bool t = kcompile(TR, KT, TR, tgt);
					const bool s = bf->rom_src ? compile(S, src)
					                           : kcompile(S, (S & 0xfffff000u) | 1u, S, src);
					memo_ok(KT);
					return t && s;
				};
				auto bc_run = [&](const ppc_jit_block &b, uint32_t target, uint32_t flags,
				                  uint32_t msr, uint32_t inc = 1) {
					raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S; raw[PPCR_CR / 4] = CR0_EQ;
					raw[PPCR_MSR / 4] = msr;
					raw[PPCR_LR / 4] = 0x12345678u; raw[PPCR_CTR / 4] = target;
					raw[PPCR_SPCFLAGS / 4] = flags;
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
					raw[PPCR_SPCFLAGS / 4] = saved_flags;
					const uint32_t r4 = raw[PPCR_GPR(4) / 4], npc = raw[PPCR_PC / 4];
					return (r4 == inc && npc == (target & ~3u) + 0x100u) ? 1
					     : (r4 == 0 && npc == (target & ~3u)) ? 0 : -1;
				};
				bc_begin("build");
				const uint64_t sb0 = s_ilk_ram_sites_bcctr;
				rok = bc_check(bc_build(), "compile") &&
				      bc_check(s_ilk_ram_sites_bcctr == sb0 + 1, "site-emitted");
				bc_end();
				if (rok) {   /* IR=1 hit + LR check for bctrl */
					bc_begin("hit");
					const RC a = rsnap();
					rok = bc_check(bc_run(src, TR, 0, IR) == 1, "hit") &&
					      bc_check(rmoved(a, -1), "counted") &&
					      bc_check(raw[PPCR_LR / 4] == (bf->lk ? S + 4u : 0x12345678u), "lr-on-hit");
					bc_end();
				}
				uint32_t bc_hit_regs[PPCR_SPCFLAGS / 4];
				memcpy(bc_hit_regs, raw, sizeof bc_hit_regs);
				if (rok) {   /* IR=0 hit */
					bc_begin("ir0-hit");
					rok = bc_check(kcompile(TR, ns_xl_ir0_key(TR), TR, tgt), "compile-ir0");
					const RC a = rsnap();
					rok = rok && bc_check(bc_run(src, TR, 0, 0) == 1, "hit") &&
					      bc_check(rmoved(a, -3), "counted") &&
					      bc_check(raw[PPCR_LR / 4] == (bf->lk ? S + 4u : 0x12345678u), "lr-on-ir0-hit");
					bc_end();
					rok = rok && bc_check(kcompile(TR, KT, TR, tgt), "restore-ir1");
					memo_ok(KT);
				}
				if (rok) {   /* odd CTR bypasses stub and reaches bridge */
					bc_begin("odd-ctr");
					const RC a = rsnap();
					raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S; raw[PPCR_CR / 4] = CR0_EQ;
					raw[PPCR_MSR / 4] = IR; raw[PPCR_LR / 4] = 0x12345678u;
					raw[PPCR_CTR / 4] = TR | 1u; raw[PPCR_SPCFLAGS / 4] = 0;
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)src.code, regs);
					raw[PPCR_SPCFLAGS / 4] = saved_flags;
					const RC b = rsnap();
					uint64_t moved = (b.hits - a.hits) + (b.hits_ir0 - a.hits_ir0) + (b.rom_hits - a.rom_hits);
					for (int i = 0; i < JIT_ILK_RAM_MISS_COUNT; ++i) moved += b.miss[i] - a.miss[i];
					for (int i = 0; i < 5; ++i) moved += b.rom_miss[i] - a.rom_miss[i];
					rok = bc_check(moved == 0 && raw[PPCR_GPR(4) / 4] == 0, "bypassed-stub") &&
					      bc_check(raw[PPCR_LR / 4] == (bf->lk ? S + 4u : 0x12345678u), "lr-by-bridge");
					bc_end();
				}
				if (rok) {   /* negative controls: flags, mask, epoch, icbi */
					bc_begin("neg-controls");
					const RC a1 = rsnap();
					rok = bc_check(bc_run(src, TR, 1u, IR) == 0, "flag-miss") &&
					      bc_check(rmoved(a1, JIT_ILK_RAM_MISS_FLAGS), "flag-counted") &&
					      bc_check(raw[PPCR_LR / 4] == (bf->lk ? S + 4u : 0x12345678u), "lr-by-bridge");
					ns_dispatch_observe_arm(1ull << 31);
					const RC a2 = rsnap();
					rok = rok && bc_check(bc_run(src, TR, 0, IR) == 0, "mask-miss") &&
					      bc_check(rmoved(a2, JIT_ILK_RAM_MISS_MASK), "mask-counted");
					*mask = 0;
					g_guest_tlb_fetch_epoch++;
					const RC a3 = rsnap();
					rok = rok && bc_check(bc_run(src, TR, 0, IR) == 0, "epoch-miss") &&
					      bc_check(rmoved(a3, JIT_ILK_RAM_MISS_MEMO_EPOCH), "epoch-counted");
					memo_ok(KT);
					ppc_jit_aarch64_invalidate_range(TR, TR + 4u);
					const RC a4 = rsnap();
					rok = rok && bc_check(bc_run(src, TR, 0, IR) == 0, "icbi-miss") &&
					      bc_check(rmoved(a4, ram_flat ? JIT_ILK_RAM_MISS_FRONT_EMPTY : JIT_ILK_RAM_MISS_CODE), "icbi-counted");
					rok = rok && bc_check(kcompile(TR, KT, TR, tgt), "recompile-after-icbi");
					bc_end();
				}
				if (rok && bf->lk) {   /* shadow verify on bctrl: no jump, LR written by bridge, agrees */
					bc_begin("verify");
					const int saved_v1 = s_ilk_ram_enabled;
					s_ilk_ram_enabled = 2;
					rok = bc_check(bc_build(), "rebuild-verify");
					jit_bc_entry *ev = rok ? jit_bc_find_entry(TR) : NULL;
					const RC a = rsnap();
					const uint64_t p0 = s_ilkv_pred[0];
					ns_ilk_verify.arm = 0;
					rok = rok && bc_check(ev && ev->xl_key == KT, "entry") &&
					      bc_check(bc_run(src, TR, 0, IR) == 0, "no-jump") &&
					      bc_check(rmoved(a, -2), "miss-only") &&
					      bc_check(raw[PPCR_LR / 4] == S + 4u, "lr-written-by-bridge") &&
					      bc_check(s_ilkv_pred[0] == p0 + 1 && ns_ilk_verify.arm == 1 &&
					               ns_ilk_verify.code == (uint64_t)(uintptr_t)ev->code, "slot");
					s_ilk_ram_enabled = saved_v1;
					ns_ilk_verify.arm = 0;
					rok = rok && bc_check(bc_build(), "restore-after-verify");
					bc_end();
				}
				if (rok) {   /* switch-off rollback: NS_JIT_JUMP_CACHE_RAM_BCCTR=0 disables only bcctr */
					bc_begin("switch-off");
					s_ilk_ram_bcctr_enabled = 0;
					const uint64_t sb1 = s_ilk_ram_sites_bcctr;
					const uint64_t ref0 = s_ilk_ram_bcctr_refused[JIT_ILK_RAM_REFUSE_SWITCH];
					rok = bc_check(bc_build(), "compile-off") &&
					      bc_check(s_ilk_ram_stub != NULL, "stub-still-laid") &&
					      bc_check(s_ilk_ram_sites_bcctr == sb1 &&
					               s_ilk_ram_bcctr_refused[JIT_ILK_RAM_REFUSE_SWITCH] == ref0 + 1, "refused-switch");
					const RC a = rsnap();
					rok = rok && bc_check(bc_run(src, TR, 0, IR) == 0, "miss-off") &&
					      bc_check(rmoved(a, -2), "no-ram-counter");
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)tgt.code, regs);
					rok = rok && bc_check(memcmp(bc_hit_regs, raw, sizeof bc_hit_regs) == 0,
					                      "hit-equals-old-exit-then-dispatch");
					s_ilk_ram_bcctr_enabled = 1;
					bc_end();
				}
				if (rok && ns_icount_armed()) {   /* #1951 icount parity on 3-insn source + 2-insn RAM target */
					bc_begin("icount");
					ppc_jit_aarch64_flush();
					put(S, 0x60000000u); put(S + 4u, 0x60000000u); put(S + 8u, bf->op);
					seed();
					const uint64_t sb0_ic = s_ilk_ram_sites_bcctr;
					rok = bc_check(kcompile(TR, KT, TR, tgt), "tgt") &&
					      bc_check(bf->rom_src ? compile(S, src) : kcompile(S, (S & 0xfffff000u) | 1u, S, src), "src") &&
					      bc_check(s_ilk_ram_sites_bcctr == sb0_ic + 1, "site");
					memo_ok(KT);
					const RC a1 = rsnap();
					const uint64_t t0 = ns_icount_state()->total;
					const int o1 = rok ? bc_run(src, TR, 0, IR) : -1;
					const uint64_t d1 = ns_icount_state()->total - t0;
					rok = rok && bc_check(o1 == 1 && rmoved(a1, -1) && d1 == 5u, "ir1-charge") &&
					      bc_check(raw[PPCR_LR / 4] == (bf->lk ? S + 12u : 0x12345678u), "lr-icount");
					rok = rok && bc_check(kcompile(TR, ns_xl_ir0_key(TR), TR, tgt), "tgt-ir0");
					const RC a0 = rsnap();
					const uint64_t t1 = ns_icount_state()->total;
					const int o0 = rok ? bc_run(src, TR, 0, 0) : -1;
					const uint64_t d0 = ns_icount_state()->total - t1;
					rok = rok && bc_check(o0 == 1 && rmoved(a0, -3) && d0 == 5u, "ir0-charge");
					put(S, bf->op); put(S + 4u, 0u); put(S + 8u, 0u);
					bc_end();
				}
				if (rok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target bcctr form=%s PASS\n", bf->name);
			}
		}
		if (rok && !ram_only) {
			/* #36 Item 10.7: ROM/RAM -> 68k DR Arena ([0x68000000, 0x68100000)) fallback inside
			 * s_ilk_ram_stub.  Verifies entry->code ABI tail-call (pinned r24 preload + RMEMBASE),
			 * negative controls (flags, flush, mask, VM shadow, emu_base==0, invalidation), icount
			 * parity, and NS_JIT_JUMP_CACHE_ARENA_CROSS=0 rollback. */
			const uint32_t AB = 0x68000000u, ASZ = 0x00100000u;
			uint8_t *const want = (uint8_t *)(uintptr_t)((uint64_t)NATMEM_OFFSET + AB);
			void *amap = mmap(want, ASZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
			if (amap != (void *)want) {
				if (amap != MAP_FAILED) munmap(amap, ASZ);
				fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] FAIL reason=arena-cross-mmap\n");
				rok = false;
			} else {
				uint8_t *const abuf = (uint8_t *)amap;
				const uint32_t TA = AB + 0x00060100u, WA = TA + 0x100u;
				auto aput = [&](uint32_t at, uint32_t word) {
					uint8_t *p = abuf + (at - AB);
					p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
				};
				const uint64_t saved_emu = ns_m18_natmem_emu_base;
				const uint32_t saved_shadow = ns_m18_vm_shadow_active_flag;
				const int saved_arena_en = s_ilk_arena_enabled;
				const int saved_arena_cross = s_ilk_arena_cross_enabled;
				const uint32_t saved_r24 = raw[PPCR_GPR(24) / 4];
				ns_m18_natmem_emu_base = (uint64_t)NATMEM_OFFSET;
				ns_m18_vm_shadow_active_flag = 0;
				s_ilk_arena_enabled = 1;
				s_ilk_arena_cross_enabled = 1;
				s_ilk_ram_bcctr_enabled = 1;
				/* Arena target TA: addi r4,r4,1 ; addi r24,r24,2 ; b WA (verifies entry->code
				 * ABI preload of pinned W21=r24 and full frame unwind via tail-call tramp). */
				aput(TA, 0x38840001u); aput(TA + 4u, 0x3b180002u); aput(TA + 8u, branch(TA + 8u, WA));
				struct AForm { const char *name; uint32_t op; bool rom_src; bool ctr; bool lk; };
				const AForm aforms[] = {
					{ "ram-blr",   0x4e800020u, false, false, false },
					{ "rom-blr",   0x4e800020u, true,  false, false },
					{ "rom-bctrl", 0x4e800421u, true,  true,  true  },
				};
				for (const AForm &af : aforms) {
					if (!rok) break;
					const uint32_t S = af.rom_src ? S_ROM : S_RAM;
					ppc_jit_aarch64_flush();
					put(S, af.op);
					ppc_jit_block src = {}, atgt = {};
					rok = rok && require(compile(TA, atgt), "arena-cross-compile-tgt") &&
					      require(af.rom_src ? compile(S, src) : kcompile(S, (S & 0xfffff000u) | 1u, S, src), "arena-cross-compile-src") &&
					      require(s_ilk_ram_arena_cross_laid, "arena-cross-laid");
					auto arun = [&](uint32_t target, uint32_t flags) -> int {
						raw[PPCR_GPR(4) / 4] = 0;
						raw[PPCR_GPR(24) / 4] = 0x50012e72u;
						raw[PPCR_PC / 4] = S;
						raw[PPCR_CR / 4] = CR0_EQ;
						raw[PPCR_MSR / 4] = IR;
						raw[PPCR_LR / 4] = af.ctr ? 0x12345678u : target;
						raw[PPCR_CTR / 4] = af.ctr ? target : 0x87654321u;
						raw[PPCR_SPCFLAGS / 4] = flags;
						ppc_jit_invoke((ppc_jit_entry_fn)(void *)src.code, regs);
						raw[PPCR_SPCFLAGS / 4] = saved_flags;
						if (raw[PPCR_GPR(4) / 4] == 1 && raw[PPCR_GPR(24) / 4] == 0x50012e74u &&
						    raw[PPCR_PC / 4] == WA)
							return 1;
						if (raw[PPCR_GPR(4) / 4] == 0 && raw[PPCR_GPR(24) / 4] == 0x50012e72u &&
						    raw[PPCR_PC / 4] == target)
							return 0;
						return -1;
					};
					/* 1. positive hit */
					const uint64_t ha0 = s_ilk_ram_hits_arena;
					rok = rok && require(arun(TA, 0) == 1, "arena-cross-hit") &&
					      require(s_ilk_ram_hits_arena == ha0 + 1, "arena-cross-hit-counted") &&
					      require(raw[PPCR_LR / 4] == (af.lk ? S + 4u : (af.ctr ? 0x12345678u : TA)), "arena-cross-lr");
					uint32_t hit_regs[PPCR_SPCFLAGS / 4];
					memcpy(hit_regs, raw, sizeof hit_regs);
					/* 2. flags (bit 0 -> miss_flags; bit 11 -> miss_flush) */
					const RC f0 = rsnap();
					rok = rok && require(arun(TA, 1u) == 0 && rmoved(f0, JIT_ILK_RAM_MISS_FLAGS), "arena-cross-flags");
					const RC f1 = rsnap();
					rok = rok && require(arun(TA, 1u << 11) == 0 && rmoved(f1, JIT_ILK_RAM_MISS_FLUSH), "arena-cross-flush");
					/* 3. observer mask */
					ns_dispatch_observe_arm(1ull << 31);
					const RC m0 = rsnap();
					rok = rok && require(arun(TA, 0) == 0 && rmoved(m0, JIT_ILK_RAM_MISS_MASK), "arena-cross-mask");
					*mask = 0;
					/* 4. VM shadow active -> miss_not_ram */
					ns_m18_vm_shadow_active_flag = 1;
					const RC v0 = rsnap();
					rok = rok && require(arun(TA, 0) == 0 && rmoved(v0, JIT_ILK_RAM_MISS_NOT_RAM), "arena-cross-vm-shadow");
					ns_m18_vm_shadow_active_flag = 0;
					/* 5. emu_base == 0 -> miss_not_ram */
					ns_m18_natmem_emu_base = 0;
					const RC e0 = rsnap();
					rok = rok && require(arun(TA, 0) == 0 && rmoved(e0, JIT_ILK_RAM_MISS_NOT_RAM), "arena-cross-no-emu");
					ns_m18_natmem_emu_base = (uint64_t)NATMEM_OFFSET;
					/* 6. invalidated target -> miss_not_ram */
					jit_bc_invalidate_pc(TA);
					const RC i0 = rsnap();
					rok = rok && require(arun(TA, 0) == 0 && rmoved(i0, JIT_ILK_RAM_MISS_NOT_RAM), "arena-cross-inval");
					/* 7. rollback switch off -> miss_not_ram, differential match with ABI dispatch */
					s_ilk_arena_cross_enabled = 0;
					ppc_jit_aarch64_flush();
					rok = rok && require(compile(TA, atgt), "arena-cross-off-tgt") &&
					      require(af.rom_src ? compile(S, src) : kcompile(S, (S & 0xfffff000u) | 1u, S, src), "arena-cross-off-src") &&
					      require(!s_ilk_ram_arena_cross_laid, "arena-cross-off-unlaid");
					const RC o0 = rsnap();
					rok = rok && require(arun(TA, 0) == 0 && rmoved(o0, JIT_ILK_RAM_MISS_NOT_RAM), "arena-cross-off-miss");
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)atgt.code, regs);
					rok = rok && require(memcmp(hit_regs, raw, sizeof hit_regs) == 0, "arena-cross-diff-eq");
					s_ilk_arena_cross_enabled = 1;
					/* 8. icount parity (when NS_ICOUNT_EXACT=1) */
					if (rok && ns_icount_armed()) {
						ppc_jit_aarch64_flush();
						put(S, 0x60000000u); put(S + 4u, 0x60000000u); put(S + 8u, af.op);
						rok = rok && require(compile(TA, atgt), "arena-cross-ic-tgt") &&
						      require(af.rom_src ? compile(S, src) : kcompile(S, (S & 0xfffff000u) | 1u, S, src), "arena-cross-ic-src");
						const uint64_t t0 = ns_icount_state()->total;
						rok = rok && require(arun(TA, 0) == 1, "arena-cross-ic-hit");
						const uint64_t dt = ns_icount_state()->total - t0;
						rok = rok && require(dt == 6u, "arena-cross-ic-charge");
						put(S, af.op); put(S + 4u, 0u); put(S + 8u, 0u);
					}
				}
				raw[PPCR_GPR(24) / 4] = saved_r24;
				s_ilk_arena_cross_enabled = saved_arena_cross;
				s_ilk_arena_enabled = saved_arena_en;
				ns_m18_vm_shadow_active_flag = saved_shadow;
				ns_m18_natmem_emu_base = saved_emu;
				munmap(amap, ASZ);
				if (rok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] arena-cross PASS\n");
			}
		}
		s_ilk_ram_bcctr_enabled = saved_bcctr;
		ppc_jit_aarch64_flush();
		s_ilk_ram_test_drop = -1;
		memcpy(memo, saved_memo, sizeof saved_memo);
		ns_xlate_armed = saved_armed; ns_xlate_requested = saved_req;
		ns_xlate_rom_area_base = saved_ap_base; ns_xlate_rom_area_size = saved_ap_size;
		s_ilk_ram_src_enabled = saved_lift; s_ilk_ram_enabled = saved_ram;
		g_guest_tlb_fetch_epoch = saved_epoch;
		jit_bc_front_enabled = saved_front;
		s_ilk_ram_ir0_enabled = saved_ir0; s_ilk_ram_ir0_rom_preset = saved_ir0_rom;
		ns_s1_low_armed = saved_s1_low;
		raw[PPCR_MSR / 4] = saved_msr;
		*mask = 0;
		ppc_jit_aarch64_flush();   /* re-lay (or drop) the stub under the restored switch */
		if (rok && !ram_only) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target PASS\n");
		return rok;
	};
	if (ram_only) {
		const bool r = ilk_ram_target_cases();
		ppc_jit_aarch64_flush();
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		*mask = saved_mask;
		s_ilk_enabled = saved_enabled;
		s_test_skip_poll_lo = s_test_skip_poll_hi = 0;
		ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
		free(rom);
		fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] ram-target mutant run %s\n", r ? "SURVIVED" : "KILLED");
		return false;   /* a mutant run never reports the lane's PASS */
	}
#endif
	/* An environment that must refuse every probe (NS_JIT_NO_CHAIN, an icount verify run, a
	 * 68k dispatcher observer, the input-edge trace, ...): the runner arms one and expects
	 * no site to be emitted, so the forms below are skipped. */
	const bool refused = !jit_indirect_lookup_site_ok(S_RAM);
	const uint64_t sites_before = s_ilk_sites_bclr + s_ilk_sites_bcctr;
	if (!refused) {
		/* white-box: sources with another memory base are refused at compile time, and the
		 * target span is the 4 MiB table (the DR window, ROM+0x460000, lies above it) */
		ok = ok && require(!jit_indirect_lookup_site_ok(0x68060000u) &&
		                   !jit_indirect_lookup_site_ok(0x680fffecu), "arena-source-refused");
		ok = ok && require(jit_indirect_lookup_span() == ROMSZ, "span-is-table");
		ppc_jit_aarch64_set_rom_range(ROMB, 0x00500000u, rom);   /* DR window registered */
		ok = ok && require(!jit_indirect_lookup_site_ok(ROMB + 0x00460000u) &&
		                   jit_indirect_lookup_span() == ROMSZ, "dr-source-refused");
		ppc_jit_aarch64_set_rom_range(ROMB + 0x1000u, ROMSZ, rom);   /* not at the table base */
		ok = ok && require(jit_indirect_lookup_span() == 0 && !jit_indirect_lookup_site_ok(S_RAM),
		                   "unbased-rom-refused");
		ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] source/span refusals PASS\n");
	}
	if (!refused && ok) {
		/* Retry-tail leaders (NS_JIT_RETRY_TAIL_REUSE) refuse every outgoing chain so a
		 * revived body never carries a chain into code the guest may have rewritten
		 * (jit_retry_tail_chain_forbidden -> jit_compile_chaining_allowed).  A probe hit IS
		 * an outgoing chain, and the real tables end two leaders in beqlr (bridged 00f1593c,
		 * native 00f15928), so the probe must honour that refusal.  The leader table is
		 * swapped for one naming the fixture's RAM source (the real leaders lie outside the
		 * test RAM); the predicate is the production one, keyed on the compile owner PC.
		 *   leader   S is a leader                  -> no site emitted; T compiled -> MISS
		 *   control  retry-tail on, S not a leader  -> site emitted; HIT
		 * Says nothing about capture/revival themselves (run-retry-tail-reuse.py owns those). */
		const bool saved_rt_enabled = jit_retry_tail_enabled;
		const JitRetryTailShape *saved_rt_shape = jit_retry_tail_shape;
		const unsigned saved_rt_count = jit_retry_tail_count;
		const uint64_t saved_rt_captures = jit_retry_tail_captures, saved_rt_misses = jit_retry_tail_shape_misses,
		               saved_rt_dormant = jit_retry_tail_dormant;
		const JitRetryTailLedger saved_rt_total = jit_retry_tail_total;
		const struct { const char *name; uint32_t op; bool ctr; } rt_forms[] = {
			{ "beqlr", 0x4d820020u, false }, { "blr", 0x4e800020u, false }, { "bctr", 0x4e800420u, true },
		};
		for (const auto &rf : rt_forms) {
			if (!ok) break;
			for (int leader = 1; leader >= 0 && ok; --leader) {
				const JitRetryTailShape table[1] = { { leader ? S_RAM : S_RAM + 0x100u, 1, { rf.op } } };
				jit_retry_tail_enabled = true;
				jit_retry_tail_shape = table;
				jit_retry_tail_count = 1;
				ppc_jit_aarch64_flush();
				put(S_RAM, rf.op);
				put(T, 0x38840001u); put(T + 4, branch(T + 4, W));
				ppc_jit_block src = {}, tgt = {};
				const bool forbidden_at_s = [&] {
					jit_chain_owner_compile_scope scope(S_RAM, NULL);
					return !jit_indirect_lookup_site_ok(S_RAM);
				}();
				const uint64_t sites0 = s_ilk_sites_bclr + s_ilk_sites_bcctr, hits0 = s_ilk_hits;
				bool built = compile(T, tgt) && compile(S_RAM, src);
				const bool emitted = s_ilk_sites_bclr + s_ilk_sites_bcctr != sites0;
				bool hit = false;
				if (built) {
					raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S_RAM; raw[PPCR_CR / 4] = CR0_EQ;
					raw[PPCR_LR / 4] = rf.ctr ? 0x12345678u : T;
					raw[PPCR_CTR / 4] = rf.ctr ? T : 0x9abcdef0u;
					raw[PPCR_SPCFLAGS / 4] = 0;
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)src.code, regs);
					raw[PPCR_SPCFLAGS / 4] = saved_flags;
					hit = raw[PPCR_GPR(4) / 4] == 1 && raw[PPCR_PC / 4] == W;
					built = hit || (raw[PPCR_GPR(4) / 4] == 0 && raw[PPCR_PC / 4] == T);
				}
				char why[96];
				snprintf(why, sizeof why, "retry-tail-%s-%s", leader ? "leader" : "control", rf.name);
				ok = ok && require(built && (leader ? (forbidden_at_s && !emitted && !hit && s_ilk_hits == hits0)
				                                   : (!forbidden_at_s && emitted && hit && s_ilk_hits == hits0 + 1)), why);
			}
		}
		ppc_jit_aarch64_flush();
		jit_retry_tail_clear();
		jit_retry_tail_enabled = saved_rt_enabled;
		jit_retry_tail_shape = saved_rt_shape;
		jit_retry_tail_count = saved_rt_count;
		jit_retry_tail_captures = saved_rt_captures; jit_retry_tail_shape_misses = saved_rt_misses;
		jit_retry_tail_dormant = saved_rt_dormant; jit_retry_tail_total = saved_rt_total;
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] retry-tail leader refuses the probe PASS\n");
	}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (!refused && ok) {
		/* XLATE (Coherent Memory) RAM sources: the RAM-to-ROM lift (#2927 C4).  A block compiled
		 * under the armed XLATE emission latch (s_xl_jit_emit, latched per compile from
		 * ns_xlate_armed) with a RAM leader carries a probe only while the probe's ROM span lies
		 * inside the registered "rom-area" aperture (ns_xlate_rom_area_base/size, set here as
		 * ns_xlate_try_arm sets them) and NS_JIT_JUMP_CACHE_RAM_SRC is on.  Armed as the
		 * xl-cross-chain fixture does (ns_xlate_armed = 1; a RAM source compiled between
		 * xlate_prepare and xlate_done with an IR=0 page key, as the dispatcher does).
		 *   xl-ram         RAM source, armed, lift on    -> site, HIT, counted in ram_src_hits only
		 *     -alias       the real XLATE alias re-check request pending  -> MISS (flush)
		 *     -latch-N     the shared request, every latch id             -> MISS (flush)
		 *     -mask        observer mask armed after compile              -> MISS (mask)
		 *     -flags       spcflags bit 0                                 -> MISS (flags)
		 *     -ram-target  target a RAM PC                                -> MISS (range), PC = target
		 *   xl-rom         ROM source, armed             -> site, HIT, counted in hits only
		 *   unarmed-ram    RAM source, not armed         -> site, HIT, counted in hits only
		 *   lift-off       switch latch 0                -> no site, refused counted, MISS; then T run
		 *                  as the dispatcher would leaves the register file of xl-ram's hit
		 *   no-aperture    record size 0                 -> no site, refused counted, MISS
		 *   small-aperture record ends below the span    -> no site, refused counted, MISS
		 *   above-base     record starts above the span  -> no site, refused counted, MISS
		 *   leader         S a retry-tail leader         -> no site, MISS (chaining refused first)
		 * Says nothing about the XLATE overlay's own loads/stores (no memory op here), nor about
		 * the dispatcher's fetch class for a ROM PC (code reading and the boots cover that). */
		const uint32_t saved_armed = ns_xlate_armed, saved_msr = raw[PPCR_MSR / 4];
		const uint32_t saved_ap_base = ns_xlate_rom_area_base, saved_ap_size = ns_xlate_rom_area_size;
		const int saved_lift = s_ilk_ram_src_enabled;
		const bool saved_rt_enabled = jit_retry_tail_enabled;
		const JitRetryTailShape *saved_rt_shape = jit_retry_tail_shape;
		const unsigned saved_rt_count = jit_retry_tail_count;
		const uint64_t saved_rt_captures = jit_retry_tail_captures, saved_rt_misses = jit_retry_tail_shape_misses,
		               saved_rt_dormant = jit_retry_tail_dormant;
		const JitRetryTailLedger saved_rt_total = jit_retry_tail_total;
		struct XF { const char *name; uint32_t op; bool ctr; bool dnz; };
		const XF xf[] = {
			{ "blr", 0x4e800020u, false, false }, { "beqlr", 0x4d820020u, false, false },
			{ "blrl", 0x4e800021u, false, false }, { "bdnzlr", 0x4e000020u, false, true },
			{ "bctr", 0x4e800420u, true, false }, { "beqctr", 0x4d820420u, true, false },
			{ "bctrl", 0x4e800421u, true, false },
		};
		struct XC { uint64_t hits, xl, miss[5], refused, sites; };
		auto xsnap = [&]() {
			XC c = { s_ilk_hits, s_ilk_hits_xl_ram,
			         { s_ilk_miss[0], s_ilk_miss[1], s_ilk_miss[2], s_ilk_miss[3], s_ilk_miss[4] },
			         s_ilk_refused_xl_ram, s_ilk_sites_bclr + s_ilk_sites_bcctr };
			return c;
		};
		/* exactly one dynamic counter moved, by one: -2 = ram_src_hits, -1 = hits, else a miss */
		auto xmoved = [&](const XC &a, int which) {
			const XC b = xsnap();
			uint64_t total = (b.hits - a.hits) + (b.xl - a.xl);
			for (int i = 0; i < 5; ++i) total += b.miss[i] - a.miss[i];
			const bool one = which == -2 ? b.xl == a.xl + 1 : which == -1 ? b.hits == a.hits + 1
			               : b.miss[which] == a.miss[which] + 1;
			return total == 1 && one;
		};
		auto xstill = [&](const XC &a) {   /* no dynamic counter moved */
			const XC b = xsnap();
			bool same = b.hits == a.hits && b.xl == a.xl;
			for (int i = 0; i < 5; ++i) same = same && b.miss[i] == a.miss[i];
			return same;
		};
		auto xcompile = [&](uint32_t S, ppc_jit_block &src) {
			if (S >= 0x50000000u)
				return compile(S, src);
			const uint32_t key = S & 0xfffff000u;   /* IR=0 key: the page itself */
			ppc_jit_aarch64_xlate_prepare(S, key, ram + (key - base));
			src = {};
			const bool built = ppc_jit_aarch64_compile(S, ram, size, &src) && src.code && src.complete;
			ppc_jit_aarch64_xlate_done(S, key);
			return built;
		};
		/* 1 hit (r4 == 1, PC == W), 0 today's exit at `target`, -1 other */
		auto xrun = [&](const ppc_jit_block &b, uint32_t S, const XF &x, uint32_t target, uint32_t flags) {
			raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S; raw[PPCR_CR / 4] = CR0_EQ;
			raw[PPCR_MSR / 4] = 0;   /* IR=0: the key above is the page itself */
			raw[PPCR_LR / 4] = x.ctr ? 0x12345678u : target;
			raw[PPCR_CTR / 4] = x.ctr ? target : x.dnz ? 5u : 0x9abcdef0u;
			raw[PPCR_SPCFLAGS / 4] = flags;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			const uint32_t r4 = raw[PPCR_GPR(4) / 4], npc = raw[PPCR_PC / 4];
			return (r4 == 1 && npc == W) ? 1 : (r4 == 0 && npc == target) ? 0 : -1;
		};
		enum { XL_RAM, XL_ROM, UNARMED_RAM, LIFT_OFF, NO_APERTURE, SMALL_APERTURE, ABOVE_BASE, LEADER, N_ARMS };
		static const char *const arm_name[N_ARMS] = { "xl-ram", "xl-rom", "unarmed-ram", "lift-off",
		    "no-aperture", "small-aperture", "above-base", "leader" };
		const uint32_t RAM_T = S_RAM + 0x2000u;   /* a RAM target, never compiled */
		for (const XF &x : xf) {
			uint32_t hit_regs[PPCR_SPCFLAGS / 4];
			bool have_hit_regs = false;
			for (int arm = XL_RAM; arm < N_ARMS && ok; ++arm) {
				char why[96];
				auto xcheck = [&](bool c, const char *what) {
					snprintf(why, sizeof why, "xlate-%s-%s-%s", arm_name[arm], x.name, what);
					return require(c, why);
				};
				const uint32_t S = arm == XL_ROM ? S_ROM : S_RAM;
				ns_xlate_armed = arm == UNARMED_RAM ? 0u : 1u;
				ns_xlate_rom_area_base = arm == ABOVE_BASE ? ROMB + 0x1000u : ROMB;
				ns_xlate_rom_area_size = arm == NO_APERTURE ? 0u : arm == SMALL_APERTURE ? 0x00100000u : 0x00500000u;
				s_ilk_ram_src_enabled = arm == LIFT_OFF ? 0 : 1;
				const JitRetryTailShape rt_table[1] = { { S_RAM, 1, { x.op } } };
				if (arm == LEADER) {
					jit_retry_tail_enabled = true;
					jit_retry_tail_shape = rt_table;
					jit_retry_tail_count = 1;
				}
				ppc_jit_aarch64_flush();
				put(S, x.op);
				put(T, 0x38840001u); put(T + 4, branch(T + 4, W));
				ppc_jit_block src = {}, tgt = {};
				const XC c0 = xsnap();
				const bool built = compile(T, tgt) && xcompile(S, src);
				const XC c1 = xsnap();
				const bool emitted = c1.sites != c0.sites;
				const bool counted = c1.refused != c0.refused;
				ok = ok && xcheck(built, "compile");
				if (!ok) break;
				const bool want_site = arm == XL_RAM || arm == XL_ROM || arm == UNARMED_RAM;
				const bool want_refused = arm == LIFT_OFF || arm == NO_APERTURE || arm == SMALL_APERTURE ||
				                          arm == ABOVE_BASE;
				ok = ok && xcheck(emitted == want_site, want_site ? "site-emitted" : "no-site") &&
				     xcheck(counted == want_refused, want_refused ? "refused-counted" : "not-refused");
				XC c = xsnap();
				const int out = xrun(src, S, x, T, 0);
				if (want_site) {
					ok = ok && xcheck(out == 1, "hit") &&
					     xcheck(xmoved(c, arm == XL_RAM ? -2 : -1), arm == XL_RAM ? "ram-src-hit-counted"
					                                                            : "hit-counted");
				} else {
					ok = ok && xcheck(out == 0, "miss") && xcheck(xstill(c), "no-probe-counter");
				}
				if (arm == XL_RAM && ok) {
					memcpy(hit_regs, raw, sizeof hit_regs);
					have_hit_regs = true;
					/* the real XLATE alias re-check request (the latch #2967 counted under generated
					 * code), withdrawn afterwards; then the shared request for every latch id */
					const uint32_t base_pending = ns_jit_flush_latch_pending();
					raw[PPCR_SPCFLAGS / 4] = 0;
					ns_xlate_request_jit_flush(2u);
					uint32_t raised = raw[PPCR_SPCFLAGS / 4];
					c = xsnap();
					ok = ok && xcheck((raised & (1u << 11)) != 0 && xrun(src, S, x, T, raised) == 0, "alias") &&
					     xcheck(xmoved(c, JIT_ILK_MISS_FLUSH), "alias-counted");
					ns_xlate_request_jit_flush(0u);
					ok = ok && xcheck(base_pending != 0 || ns_jit_flush_latch_pending() == 0, "alias-withdrawn");
					static volatile uint32_t xl_dummy_latch = 0;
					for (unsigned id = 0; id < NS_JIT_LATCH_COUNT && ok; ++id) {
						char what[32];
						snprintf(what, sizeof what, "latch-%u", id);
						raw[PPCR_SPCFLAGS / 4] = 0;
						ns_jit_flush_latch_request(&xl_dummy_latch, 1u, id);
						raised = raw[PPCR_SPCFLAGS / 4];
						c = xsnap();
						ok = ok && xcheck((raised & (1u << 11)) != 0 && xrun(src, S, x, T, raised) == 0, what) &&
						     xcheck(xmoved(c, JIT_ILK_MISS_FLUSH), what);
						xl_dummy_latch = 0;
					}
					ns_dispatch_observe_arm(1ull << 31);
					c = xsnap();
					ok = ok && xcheck(xrun(src, S, x, T, 0) == 0, "mask") && xcheck(xmoved(c, JIT_ILK_MISS_MASK), "mask-counted");
					*mask = 0;
					c = xsnap();
					ok = ok && xcheck(xrun(src, S, x, T, 1u) == 0, "flags") && xcheck(xmoved(c, JIT_ILK_MISS_FLAGS), "flags-counted");
					c = xsnap();
					ok = ok && xcheck(xrun(src, S, x, RAM_T, 0) == 0, "ram-target") &&
					     xcheck(xmoved(c, JIT_ILK_MISS_RANGE), "ram-target-counted");
					c = xsnap();
					ok = ok && xcheck(xrun(src, S, x, T, 0) == 1, "hit-again") && xcheck(xmoved(c, -2), "hit-again-counted");
				}
				if (arm == LIFT_OFF && ok && have_hit_regs) {
					/* today's exit, then the dispatcher's next block: same register file as the hit */
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)tgt.code, regs);
					bool same = memcmp(hit_regs, raw, sizeof hit_regs) == 0;
					if (!same)
						for (unsigned w = 0; w < PPCR_SPCFLAGS / 4; ++w)
							if (hit_regs[w] != raw[w]) {
								fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] diff word=%u off=%u hit=%08x old=%08x\n",
								        w, w * 4u, hit_regs[w], raw[w]);
								break;
							}
					ok = ok && xcheck(same, "hit-equals-old-exit-then-dispatch");
				}
				if (arm == LEADER) {
					ppc_jit_aarch64_flush();
					jit_retry_tail_clear();
					jit_retry_tail_enabled = saved_rt_enabled;
					jit_retry_tail_shape = saved_rt_shape;
					jit_retry_tail_count = saved_rt_count;
				}
			}
			if (!ok) break;
		}
		ppc_jit_aarch64_flush();
		jit_retry_tail_clear();
		jit_retry_tail_enabled = saved_rt_enabled;
		jit_retry_tail_shape = saved_rt_shape;
		jit_retry_tail_count = saved_rt_count;
		jit_retry_tail_captures = saved_rt_captures; jit_retry_tail_shape_misses = saved_rt_misses;
		jit_retry_tail_dormant = saved_rt_dormant; jit_retry_tail_total = saved_rt_total;
		ns_xlate_armed = saved_armed;
		ns_xlate_rom_area_base = saved_ap_base; ns_xlate_rom_area_size = saved_ap_size;
		s_ilk_ram_src_enabled = saved_lift;
		raw[PPCR_MSR / 4] = saved_msr;
		*mask = 0;
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] xlate RAM-source lift PASS\n");
	}
	if (!refused && ok)
		ok = ilk_ram_target_cases();
#endif
	for (const Form &f : forms) {
		if (!ok) break;   /* a failed case can leave a stale block that must not run */
		if (refused) {
			ppc_jit_block src = {}, tgt = {};
			ppc_jit_aarch64_flush();
			put(f.rom_src ? S_ROM : S_RAM, f.op);
			put(T, 0x38840001u); put(T + 4, branch(T + 4, W));
			ok = ok && require(ppc_jit_aarch64_compile(T, ram, size, &tgt) && tgt.complete &&
			                   ppc_jit_aarch64_compile(f.rom_src ? S_ROM : S_RAM, ram, size, &src) && src.code,
			                   "refused-compile");
			continue;
		}
		const uint32_t S = f.rom_src ? S_ROM : S_RAM;
		char why[96];
		auto check = [&](bool c, const char *what) {
			snprintf(why, sizeof why, "%s-%s", f.name, what);
			return require(c, why);
		};
		/* run the source block once; `target` goes in CTR or LR */
		auto run = [&](const ppc_jit_block &b, uint32_t target, uint32_t flags, bool taken = true) {
			raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S;
			raw[PPCR_CR / 4] = taken ? CR0_EQ : 0;
			raw[PPCR_LR / 4] = f.ctr ? 0x12345678u : target;
			raw[PPCR_CTR / 4] = f.ctr ? target : f.dnz ? (taken ? 5u : 1u) : 0x9abcdef0u;
			raw[PPCR_SPCFLAGS / 4] = flags;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
			raw[PPCR_SPCFLAGS / 4] = saved_flags;
			const uint32_t r4 = raw[PPCR_GPR(4) / 4], pc = raw[PPCR_PC / 4];
			if (r4 == 1 && pc == W) return HIT;
			if (r4 == 0 && pc == (target & ~3u)) return MISS;
			if (r4 == 0 && pc == S + 4) return NOTTAKEN;
			return OTHER;
		};
		struct Counts { uint64_t hits, miss[5]; };
		auto snap = [&]() {
			Counts c = { s_ilk_hits, { s_ilk_miss[0], s_ilk_miss[1], s_ilk_miss[2], s_ilk_miss[3], s_ilk_miss[4] } };
			return c;
		};
		auto unchanged = [&](const Counts &a) {
			const Counts b = snap();
			bool same = b.hits == a.hits;
			for (int i = 0; i < 5; ++i) same = same && b.miss[i] == a.miss[i];
			return same;
		};
		/* exactly one counter moved by one: reason -1 = the hit counter */
		auto moved = [&](const Counts &a, int reason) {
			const Counts b = snap();
			uint64_t total = (b.hits - a.hits);
			for (int i = 0; i < 5; ++i) total += b.miss[i] - a.miss[i];
			const bool which = reason < 0 ? b.hits == a.hits + 1 : b.miss[reason] == a.miss[reason] + 1;
			return total == 1 && which;
		};
		auto seed = [&](uint32_t t_increment) {
			ppc_jit_aarch64_flush();
			put(S, f.op);
			put(T, 0x38840000u | t_increment);          /* addi r4,r4,n */
			put(T + 4, branch(T + 4, W));
			put(T + 8, 0x38840002u);                    /* T+8: addi r4,r4,2 (index case) */
			put(T + 12, branch(T + 12, W));
		};
		ppc_jit_block src = {}, tgt = {};
		Counts c;
		/* NS_TEST_JIT_INDIRECT_LOOKUP_DUMP=<dir>: write each form's source block with and without
		 * the probe, for the static-cost count in the PR (disassembled offline). */
		auto dump = [&](const ppc_jit_block &b, const char *arm) {
			const char *dir = getenv("NS_TEST_JIT_INDIRECT_LOOKUP_DUMP");
			if (!dir || !*dir || !b.code) return;
			char path[512];
			snprintf(path, sizeof path, "%s/%s.%s.bin", dir, f.name, arm);
			if (FILE *fp = fopen(path, "wb")) { fwrite(b.code, 1, b.code_size, fp); fclose(fp); }
		};
		/* hit, and LK */
		seed(1);
		ok = ok && check(compile(T, tgt) && compile(S, src), "compile");
		dump(src, "on");
		c = snap();
		ok = ok && check(run(src, T, 0) == HIT, "hit") && check(moved(c, -1), "hit-counted");
		/* snapshot the whole register file after the hit (everything before spcflags) */
		uint32_t hit_regs[PPCR_SPCFLAGS / 4];
		memcpy(hit_regs, raw, sizeof hit_regs);
		if (f.lk) ok = ok && check(raw[PPCR_LR / 4] == S + 4, "lk-writes-lr");
		if (f.dnz) ok = ok && check(raw[PPCR_CTR / 4] == 4u, "ctr-decremented-once-on-hit");
		if (f.cond) {
			c = snap();
			ok = ok && check(run(src, T, 0, false) == NOTTAKEN, "not-taken") &&
			     check(unchanged(c), "not-taken-no-probe");
			if (f.dnz) ok = ok && check(raw[PPCR_CTR / 4] == 0u, "ctr-decremented-once-not-taken");
		}
		/* flags */
		/* 1u << 31: SPCFLAG_CPU_TERMINAL_UNWIND (#2975), a host quit or Cuda POWERDOWN; the probe
		 * must miss for it like for EXEC_RETURN, or a jump-cache hit could carry a pending stop
		 * past the dispatcher. */
		const uint32_t flag_bits[] = { 1u << 0, 1u << 1, 1u << 2, 1u << 3, 1u << 6, 1u << 10, 1u << 31 };
		for (uint32_t bit : flag_bits) {
			char what[32];
			snprintf(what, sizeof what, "flag-%08x", bit);
			c = snap();
			ok = ok && check(run(src, T, bit) == MISS, what) && check(moved(c, JIT_ILK_MISS_FLAGS), what);
		}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		{   /* the real VM-shadow publish setter must make the probe miss */
			const uint32_t saved_latch = ns_m18_vm_shadow_jit_flush_pending;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ns_m18_vm_shadow_request_jit_flush();
			const uint32_t raised = raw[PPCR_SPCFLAGS / 4];
			c = snap();
			ok = ok && check((raised & (1u << 11)) != 0 && run(src, T, raised) == MISS, "flush-request") &&
			     check(moved(c, JIT_ILK_MISS_FLUSH), "flush-request-counted");
			ns_m18_vm_shadow_jit_flush_pending = saved_latch;
		}
		{   /* the S1a activation's request (setter-specific, as ns_s1_activate_now calls it) */
			const uint32_t saved_latch = ns_s1_cache_flush_pending;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ns_s1_request_jit_flush();
			const uint32_t raised = raw[PPCR_SPCFLAGS / 4];
			c = snap();
			ok = ok && check(ns_s1_cache_flush_pending == 1u && ns_jit_flush_latch_pending() != 0,
			                 "s1a-latch-pending") &&
			     check((raised & (1u << 11)) != 0 && run(src, T, raised) == MISS, "s1a-flush-request") &&
			     check(moved(c, JIT_ILK_MISS_FLUSH), "s1a-flush-request-counted");
			ns_s1_cache_flush_pending = saved_latch;
		}
		{   /* the shared request for every latch id: latch set, wake raised, pending reported,
			 * the probe misses with reason flush; consumed (latch 0) -> pending clears.  The
			 * registry slots then name this static dummy: fixture process only. */
			static volatile uint32_t dummy_latch = 0;
			for (unsigned id = 0; id < NS_JIT_LATCH_COUNT; ++id) {
				char what[40];
				snprintf(what, sizeof what, "latch-%u", id);
				const uint32_t base_pending = ns_jit_flush_latch_pending();
				raw[PPCR_SPCFLAGS / 4] = 0;
				ns_jit_flush_latch_request(&dummy_latch, 1u, id);
				const uint32_t raised = raw[PPCR_SPCFLAGS / 4];
				c = snap();
				ok = ok && check(dummy_latch == 1u && ns_jit_flush_latch_pending() != 0, what) &&
				     check((raised & (1u << 11)) != 0 && run(src, T, raised) == MISS, what) &&
				     check(moved(c, JIT_ILK_MISS_FLUSH), what);
				dummy_latch = 0;
				ok = ok && check(base_pending != 0 || ns_jit_flush_latch_pending() == 0, what);
			}
		}
#endif
		c = snap();
		ok = ok && check(run(src, T, JIT_SPCFLAG_JIT_EXEC_RETURN) == HIT, "exec-return-masked") &&
		     check(moved(c, -1), "exec-return-counted");
		/* observer mask armed after the source was compiled */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		ns_dispatch_observe_arm(1ull << 31);
#else
		*mask = 1ull << 31;
#endif
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "mask-late-armed") && check(moved(c, JIT_ILK_MISS_MASK), "mask-counted");
		*mask = 1ull << 63;   /* a high bit alone (64-bit load, not 32) */
		ok = ok && check(run(src, T, 0) == MISS, "mask-high-bit");
		*mask = 0;
		ok = ok && check(run(src, T, 0) == HIT, "mask-cleared");
		/* incomplete entry: chain_code NULL */
		{
			jit_bc_entry *e = g_direct_rom[(T - ROMB) >> 2];
			ok = ok && check(e != NULL && e->chain_code != NULL, "entry-present");
			if (e) {
				uint32_t *saved_chain = e->chain_code;
				e->chain_code = NULL;
				c = snap();
				/* In-process (test-harness fix, #2966 fixture).  This case used to run in a
				 * fork()ed child so a probe that followed the NULL chain_code would fail by name;
				 * but the child of this multithreaded process intermittently cannot execute the
				 * MAP_JIT page at all (SIGBUS, fault address == PC == src.code, before any probe
				 * instruction: about 1-3% of lane runs, on main too), so the lane flaked.  Now a
				 * probe that followed it branches to address 0 and kills the whole fixture, which
				 * fails the lane (no PASS line); the RUNNING/DONE markers let the runner name the
				 * case that was running when the process died, so the failure stays legible.
				 * Does NOT establish more than the fork did: it checks the same MISS and counter. */
				fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] RUNNING case=%s-incomplete-not-followed\n", f.name);
				fflush(stderr);
				const bool missed = run(src, T, 0) == MISS && moved(c, JIT_ILK_MISS_TAG);
				fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] DONE case=%s-incomplete-not-followed\n", f.name);
				ok = ok && check(missed, "incomplete-not-followed");
				e->chain_code = saved_chain;
				ok = ok && check(run(src, T, 0) == HIT, "incomplete-restored");
			}
		}
		/* range invalidation, then a recompile with a different body */
		ppc_jit_aarch64_invalidate_range(T, T + 4);
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "range-kill") && check(moved(c, JIT_ILK_MISS_TAG), "range-kill-counted");
		put(T, 0x38840003u);                            /* addi r4,r4,3 */
		ok = ok && check(compile(T, tgt), "recompile");
		raw[PPCR_GPR(4) / 4] = 0;
		if (ok) (void)run(src, T, 0);
		ok = ok && check(raw[PPCR_GPR(4) / 4] == 3 && raw[PPCR_PC / 4] == W, "recompiled-body-runs");
		/* single-PC invalidation */
		jit_bc_invalidate_pc(T);
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "pc-kill") && check(moved(c, JIT_ILK_MISS_TAG), "pc-kill-counted");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] form=%s hit/flags/mask/kill PASS\n", f.name);
		/* late target: source first, T later (the probe reads the table at run time) */
		seed(1);
		ok = ok && check(compile(S, src), "late-compile-source");
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "late-target-miss") && check(moved(c, JIT_ILK_MISS_TAG), "late-target-counted");
		ok = ok && check(compile(T, tgt), "late-compile-target");
		ok = ok && check(run(src, T, 0) == HIT, "late-target-hit");
		/* metadata-only flush: the source's code stays mapped, the table is empty */
		jit_bc_flush();
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "meta-flush") && check(moved(c, JIT_ILK_MISS_TAG), "meta-flush-counted");
		/* full flush empties the table (the source itself is gone, so white-box) */
		seed(1);
		ok = ok && check(compile(T, tgt) && g_direct_rom[(T - ROMB) >> 2] != NULL, "full-flush-pre");
		ppc_jit_aarch64_flush();
		ok = ok && check(g_direct_rom[(T - ROMB) >> 2] == NULL, "full-flush-clears");
		/* index: only T+8 compiled -> T misses; with T compiled, T's body runs */
		seed(1);
		ok = ok && check(compile(T + 8, tgt) && compile(S, src), "index-compile");
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "index-neighbour-not-followed") && check(moved(c, JIT_ILK_MISS_TAG), "index-counted");
		ok = ok && check(run(src, T + 4, 0) == MISS, "index-plus4");
		ok = ok && check(compile(T, tgt), "index-compile-t");
		ok = ok && check(run(src, T, 0) == HIT, "index-own-body");
		/* range: below the ROM and at the span end */
		c = snap();
		ok = ok && check(run(src, ROMB - 4u, 0) == MISS, "range-below") && check(moved(c, JIT_ILK_MISS_RANGE), "range-below-counted");
		c = snap();
		ok = ok && check(run(src, ROMB + ROMSZ, 0) == MISS, "range-end") && check(moved(c, JIT_ILK_MISS_RANGE), "range-end-counted");
		{   /* odd CTR/LR (Mixed Mode): bcctr bridge / bclr bail, never the probe's hit */
			c = snap();
			ok = ok && check(run(src, T | 1u, 0) != HIT && snap().hits == c.hits, "odd-target-not-probed");
		}
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] form=%s late/flush/index/range PASS\n", f.name);
		/* disabled latch: no probe is emitted */
		s_ilk_enabled = 0;
		seed(1);
		ok = ok && check(compile(T, tgt) && compile(S, src), "compile-disabled");
		dump(src, "off");
		c = snap();
		ok = ok && check(run(src, T, 0) == MISS, "disabled-returns") && check(unchanged(c), "disabled-no-counter");
		/* Differential: today's path (the source exits, the dispatcher then runs T) must leave
		 * the same register file as the probe's hit.  Covers what the RAM-only ft_* vectors
		 * cannot reach: real ROM-target hits against the old exit, every word (GPRs, CR, XER,
		 * LR, CTR, PC, FPRs). */
		{
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)tgt.code, regs);   /* the dispatcher's next block */
			bool same = memcmp(hit_regs, raw, sizeof hit_regs) == 0;
			if (!same)
				for (unsigned w = 0; w < PPCR_SPCFLAGS / 4; ++w)
					if (hit_regs[w] != raw[w]) {
						fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] diff word=%u off=%u hit=%08x old=%08x\n",
						        w, w * 4u, hit_regs[w], raw[w]);
						break;
					}
			ok = ok && check(same, "hit-equals-old-exit-then-dispatch");
		}
		s_ilk_enabled = 1;
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] form=%s disabled PASS\n", f.name);
	}
	if (refused) {
		ok = ok && require(s_ilk_sites_bclr + s_ilk_sites_bcctr == sites_before, "refused-emitted-a-site");
		if (ok) fprintf(stderr, "[JIT-ILOOKUP-SELFTEST] refused-by-environment PASS\n");
	}
	ppc_jit_aarch64_flush();
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	*mask = saved_mask;
	s_ilk_enabled = saved_enabled;
	s_test_skip_poll_lo = s_test_skip_poll_hi = 0;
	ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
	free(rom);
	return ok;
}
