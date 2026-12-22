/* #2927 C4 step 3a: the guest Ticks producer latch must not depend on how often the C dispatcher
 * runs.  Private NS_TEST_JIT_GUEST_CLOCK_LATCH fixture (no guest, ROM or media).
 *
 * The latch (ppc-cpu.cpp ns_guest_ticks_record, reached through ns_progress_hwm_record on both
 * dispatch paths) hands Ticks to the guest once a C-dispatched block entry sees r24 == the
 * published producer PC.  Generated code that skips the dispatcher hides entries from it.  The
 * route bit NS_DOBS_GUEST_TICKS, held while the latch is unseen and a producer is published,
 * makes every mask-reading probe fall back to C until the latch fires.
 *
 * Stand-ins (stage 3's arena probe does not exist yet): the stage-2 probe (taken blr/bctr into
 * a ROM target T) is the "inline hit" route; it reads the same mask word with the same full-word
 * test that the stage-3 design requires of the arena probe.  T and the sources sit in the
 * fixture's skip-poll range, so they run with no entry poll, as arena blocks do.  Nothing runs
 * the C dispatcher here: after a probe miss the fixture calls ns_test_guest_ticks_dispatch, the
 * dispatcher's own ns_progress_hwm_record call, with the register file the block left.
 * Cases:
 *   stream     r24 walks P-4, P-2, P, P+2, P+4 through hit-route entries from RAM and ROM
 *              sources (blr and bctr): every entry before P misses (reason mask) and reaches
 *              the latch without firing; at P it fires once, the bit clears through the real
 *              settle, and every later entry is a HIT (fast path, mask zero, no cold dispatch)
 *   settle     the dispatcher's settle before the latch keeps the bit (clear-before-latch)
 *   once       the latch reached again at P does not fire again
 *   no-producer producer 0: settle drops the bit, entries HIT, the latch never fires
 *   chain      a direct chain and a stage-1 not-taken fall-through (RAM blocks; both must really
 *              chain) read no mask (as on main): with r24 == P they neither fire the latch nor
 *              clear the bit; the next hit-route entry still falls back and fires
 *   release    the latch releases the bit through settle: a stale unwanted bit armed beside it
 *              is dropped too (a single-bit or plain write would leave it)
 *   bound      an unseen latch past NS_GUEST_TICKS_ROUTE_BOUND C dispatches abandons the bit
 *              (WARN receipt), probes hit again, and a later C dispatch at P still fires
 *   predicate  the dispatcher's cold-path predicate: ticks bit alone stays hot while wanted,
 *              goes cold when stale (restart republish) so settle clears it; any other bit cold
 *   control    with the bit forced clear while unseen, the hit hides P from the latch (the
 *              failure this change prevents)
 * The BTB fast path (arena bclr 68067f80 to two hardcoded handlers), a third route that chained
 * past the mask, was deleted by stage 3b.  The real arena probe repeats these cases on arena
 * targets in arena-lookup-fixture.inc.  Says nothing about the tick thread's two-interval OWNER
 * claim, or about boot timing. */
#include "ns_dispatch_observe.h"   /* NS_DOBS_* bit values (the word itself is read via its address) */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" void ns_test_guest_ticks_publish(uint32_t target, int reset);          /* ppc-cpu.cpp */
extern "C" void ns_test_guest_ticks_dispatch(uint32_t r24, uint32_t bpc);
extern "C" uint64_t ns_test_dispatch_observe_settle(void);
extern "C" int ns_test_dispatch_observe_cold(uint64_t dobs);
extern "C" void ns_test_guest_ticks_state(uint32_t *fires, uint32_t *guest60, int *unseen);
extern "C" void ns_test_guest_ticks_restore(uint32_t target, int unseen, uint32_t guest60, uint32_t fires);
extern "C" uint32_t ns_test_guest_ticks_target(void);
extern "C" uint64_t ns_test_guest_ticks_route_check(unsigned long long c);
extern "C" unsigned long long ns_test_guest_ticks_route_bound(void);
extern "C" int ns_test_guest_ticks_route_abandoned(int set);
extern "C" int ns_test_guest_ticks_exit_report(void);
#endif
bool ppc_jit_aarch64_test_guest_clock_latch(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
#if defined(PPC_JIT_STANDALONE_HARNESS)
	(void)ram; (void)size; (void)regs;
	fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] needs the full binary (ppc-cpu.cpp latch)\n");
	return false;
#else
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const uint32_t ROMB = 0x50000000u, ROMSZ = 0x00400000u;
	uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
	if (!rom) return false;
	const uint32_t S_RAM = base + 0x00300000u, S_ROM = ROMB + 0x00100000u;
	const uint32_t T = ROMB + 0x00200000u, W = T + 0x100u;
	/* chain-route blocks stay in RAM: a `b` reaches only +/-32 MiB, so RAM cannot branch to ROM */
	const uint32_t S_CHAIN = S_RAM + 0x40u, S_FT = S_RAM + 0x80u, T2 = S_RAM + 0x200u, W2 = S_RAM + 0x300u;
	const uint32_t P = ROMB + 0x00012e72u;   /* shaped like the real v02.28 producer r24 */
	const uint32_t CR0_EQ = 0x20000000u;
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = (at >= ROMB) ? rom + (at - ROMB) : ram + (at - base);
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	bool ok = true;
	auto require = [&](bool c, const char *why) {
		if (!c) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] FAIL reason=%s\n", why);
		ok = ok && c;
		return c;
	};
	/* saved global state, all restored below */
	const uint32_t saved_rom_base = jit_rom_base, saved_rom_size = jit_rom_size;
	const uint8_t *saved_rom_host = jit_rom_host;
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4], saved_r24 = raw[PPCR_GPR(24) / 4];
	const int saved_enabled = s_ilk_enabled;
	uint32_t saved_fires = 0, saved_g60 = 0;
	int saved_unseen = 0;
	ns_test_guest_ticks_state(&saved_fires, &saved_g60, &saved_unseen);
	const uint32_t saved_target = ns_test_guest_ticks_target();
	/* No dispatcher runs here, so the other observers' lazy latches never resolve and settle
	 * would keep their bits (an unresolved latch counts as "could act").  The fixture clears
	 * the word once, as the stage-2 fixture does; from then on only the real arm (publish) and
	 * the real settle (latch, settle hook) write it. */
	volatile uint64_t *mask = const_cast<volatile uint64_t *>(ns_dispatch_observe_mask_addr());
	const uint64_t saved_mask = *mask;
	*mask = 0;
	s_ilk_enabled = 1;
	ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
	s_test_skip_poll_lo = S_RAM; s_test_skip_poll_hi = W;   /* sources and T: no entry poll */
	const bool sites_ok = jit_indirect_lookup_site_ok(S_RAM) && jit_indirect_lookup_site_ok(S_ROM);
	require(sites_ok, "probe-refused-by-environment");

	struct Src { const char *name; uint32_t S; uint32_t op; bool ctr; };
	const Src srcs[] = {
		{ "ram-blr",  S_RAM, 0x4e800020u, false }, { "ram-bctr", S_RAM, 0x4e800420u, true },
		{ "rom-blr",  S_ROM, 0x4e800020u, false }, { "rom-bctr", S_ROM, 0x4e800420u, true },
	};
	enum Out { HIT, MISS, OTHER };
	ppc_jit_block src = {}, tgt = {};
	auto compile = [&](uint32_t pc, ppc_jit_block &b) {
		b = {};
		return ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
	};
	auto seed = [&](const Src &s) {
		ppc_jit_aarch64_flush();
		put(s.S, s.op);
		put(T, 0x38840001u); put(T + 4, branch(T + 4, W));   /* addi r4,r4,1 ; b W (never compiled) */
		return compile(T, tgt) && compile(s.S, src);
	};
	/* one hit-route entry with r24 = 68k PC `r24`; on a miss, the dispatcher's latch call */
	auto entry = [&](const Src &s, uint32_t r24) {
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = s.S; raw[PPCR_CR / 4] = CR0_EQ;
		raw[PPCR_GPR(24) / 4] = r24;
		raw[PPCR_LR / 4] = s.ctr ? 0x12345678u : T;
		raw[PPCR_CTR / 4] = s.ctr ? T : 0x9abcdef0u;
		raw[PPCR_SPCFLAGS / 4] = 0;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)src.code, regs);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		const uint32_t r4 = raw[PPCR_GPR(4) / 4], npc = raw[PPCR_PC / 4];
		if (r4 == 1 && npc == W) return HIT;
		if (r4 == 0 && npc == T) {
			ns_test_guest_ticks_dispatch(raw[PPCR_GPR(24) / 4], npc);   /* C dispatch of T */
			return MISS;
		}
		return OTHER;
	};
	auto fires = [&]() { uint32_t f, g; int u; ns_test_guest_ticks_state(&f, &g, &u); return f; };
	auto guest60 = [&]() { uint32_t f, g; int u; ns_test_guest_ticks_state(&f, &g, &u); return g; };
	auto bit = [&]() { return (*mask & NS_DOBS_GUEST_TICKS) != 0; };
	char why[128];
	auto tag = [&](const char *a, const char *b) { snprintf(why, sizeof why, "%s-%s", a, b); return why; };

	/* stream: every entry is a hit-route entry; the latch must still fire exactly at P */
	for (const Src &s : srcs) {
		if (!ok || !sites_ok) break;
		require(seed(s), tag(s.name, "compile"));
		ns_test_guest_ticks_publish(P, 1);
		require(bit(), tag(s.name, "published-bit-set"));
		/* the dispatcher settles on cold dispatches before the latch: the bit must survive */
		(void)ns_test_dispatch_observe_settle();
		require(bit(), tag(s.name, "settle-before-latch-keeps-bit"));
		const uint32_t walk[] = { P - 4u, P - 2u, P, P + 2u, P + 4u };
		for (uint32_t r24 : walk) {
			const uint64_t m0 = s_ilk_miss[JIT_ILK_MISS_MASK], h0 = s_ilk_hits;
			const Out o = entry(s, r24);
			char at[64];
			snprintf(at, sizeof at, "%s-r24-%+d", s.name, (int)(r24 - P));
			if (r24 < P) {
				require(o == MISS && s_ilk_miss[JIT_ILK_MISS_MASK] == m0 + 1 && s_ilk_hits == h0,
				        tag(at, "falls-back-before-latch"));
				require(fires() == 0 && guest60() == 0 && bit(), tag(at, "no-fire-before-P"));
			} else if (r24 == P) {
				require(o == MISS && s_ilk_miss[JIT_ILK_MISS_MASK] == m0 + 1, tag(at, "falls-back-at-P"));
				require(fires() == 1 && guest60() == 1, tag(at, "fires-at-P"));
				require(!bit() && *mask == 0, tag(at, "bit-released"));
				require(!ns_test_dispatch_observe_cold(*mask), tag(at, "dispatcher-hot-after"));
			} else {
				require(o == HIT && s_ilk_hits == h0 + 1 && s_ilk_miss[JIT_ILK_MISS_MASK] == m0,
				        tag(at, "fast-path-after-latch"));
				require(fires() == 1, tag(at, "still-once"));
			}
		}
		/* once: the latch reached again (a C dispatch at P) does not fire again */
		ns_test_guest_ticks_dispatch(P, T);
		require(fires() == 1 && *mask == 0, tag(s.name, "fires-exactly-once"));
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] src=%s stream PASS\n", s.name);
	}

	/* wrong PC: neighbours never fire and never release the bit */
	if (ok && sites_ok) {
		require(seed(srcs[0]), "wrongpc-compile");
		ns_test_guest_ticks_publish(P, 1);
		const uint32_t near[] = { P - 1u, P + 1u, P - 10u, P + 8u, P ^ 0x00100000u, 0u };
		for (uint32_t r24 : near) {
			require(entry(srcs[0], r24) == MISS && fires() == 0 && bit(), "wrong-pc-no-fire");
			ns_test_guest_ticks_dispatch(r24, ROMB + 0x1000u);   /* any region */
			require(fires() == 0 && bit(), "wrong-pc-no-fire-any-region");
		}
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] wrong-pc PASS\n");
	}

	/* no producer published: the bit is not wanted, entries hit, the latch never fires */
	if (ok && sites_ok) {
		require(seed(srcs[0]), "noprod-compile");
		ns_test_guest_ticks_publish(0u, 1);
		(void)ns_test_dispatch_observe_settle();
		require(!bit() && *mask == 0, "no-producer-bit-dropped");
		require(entry(srcs[0], P) == HIT && fires() == 0 && guest60() == 0, "no-producer-hit-no-fire");
		ns_test_guest_ticks_dispatch(P, T);
		require(fires() == 0 && guest60() == 0, "no-producer-latch-idle");
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] no-producer PASS\n");
	}

	/* routes that read no mask (pre-existing, unchanged): a direct chain and a stage-1
	 * not-taken fall-through run T's body with r24 == P without any C dispatch.  They must not
	 * fire the latch or release the bit; the next hit-route entry still falls back and fires. */
	if (ok && sites_ok) {
		ns_test_guest_ticks_publish(P, 1);
		ppc_jit_aarch64_flush();
		put(T2, 0x38840001u); put(T2 + 4, branch(T2 + 4, W2));   /* addi r4,r4,1 ; b W2 */
		put(S_CHAIN, branch(S_CHAIN, T2));                   /* b T2 */
		put(S_FT, 0x4d820020u);                              /* beqlr (not taken below) */
		put(S_FT + 4, 0x38840001u); put(S_FT + 8, branch(S_FT + 8, W2));
		ppc_jit_block chain = {}, ft = {}, ft_next = {}, t2 = {};
		require(compile(T2, t2) && compile(S_CHAIN, chain) && compile(S_FT + 4, ft_next) &&
		        compile(S_FT, ft), "routes-compile");
		/* direct chain */
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S_CHAIN; raw[PPCR_GPR(24) / 4] = P;
		raw[PPCR_SPCFLAGS / 4] = 0;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)chain.code, regs);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		const bool chained = raw[PPCR_GPR(4) / 4] == 1 && raw[PPCR_PC / 4] == W2;
		require(chained, "direct-chain-ran-target");
		require(fires() == 0 && bit(), "direct-chain-no-fire-bit-kept");
		/* stage-1 not-taken fall-through */
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = S_FT; raw[PPCR_CR / 4] = 0;
		raw[PPCR_LR / 4] = T; raw[PPCR_GPR(24) / 4] = P; raw[PPCR_SPCFLAGS / 4] = 0;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)ft.code, regs);
		raw[PPCR_SPCFLAGS / 4] = saved_flags;
		const bool fell = raw[PPCR_GPR(4) / 4] == 1 && raw[PPCR_PC / 4] == W2;
		require(fell, "fallthrough-ran-successor");
		require(fires() == 0 && bit(), "fallthrough-no-fire-bit-kept");
		/* the next entry by a mask-reading route still reaches the latch */
		require(seed(srcs[0]) && entry(srcs[0], P) == MISS && fires() == 1 && !bit(),
		        "next-probe-entry-fires");
		fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] routes direct_chain=%s stage1_fallthrough=%s\n",
		        chained ? "chained" : "exited", fell ? "chained" : "exited");
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] chain/fall-through PASS\n");
	}

	/* release: the latch must clear its bit through the real settle, which re-reads every
	 * observer's state; a stale bit whose observer reads off goes with it.  A single-bit or
	 * plain write would leave NS_DOBS_PROBE_PC set (s_probe_count is 0 in this process). */
	if (ok) {
		ns_test_guest_ticks_publish(P, 1);
		ns_dispatch_observe_arm(NS_DOBS_PROBE_PC);
		require(bit() && (*mask & NS_DOBS_PROBE_PC), "release-armed");
		ns_test_guest_ticks_dispatch(P, T);
		require(fires() == 1 && *mask == 0, "release-through-settle");
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] release PASS\n");
	}

	/* bound: an arm whose producer is never reached must not keep the jump cache off for the
	 * whole run.  Below the bound the bit holds; at the bound it is abandoned with a WARN
	 * receipt, hits resume (hiding P, as on main before step 3a), and the latch stays armed
	 * for a C-dispatched entry at P. */
	if (ok && sites_ok) {
		const unsigned long long B = ns_test_guest_ticks_route_bound();
		require(B >= 50000000ull && B <= 250000000ull, "bound-sane");
		require(seed(srcs[0]), "bound-compile");
		ns_test_guest_ticks_publish(P, 1);
		(void)ns_test_guest_ticks_route_check(B - 4096u);
		require(bit() && !ns_test_guest_ticks_route_abandoned(-1), "bound-held-below");
		require(entry(srcs[0], P - 2u) == MISS && fires() == 0, "bound-probe-misses-while-held");
		(void)ns_test_guest_ticks_route_check(B);
		require(!bit() && *mask == 0 && ns_test_guest_ticks_route_abandoned(-1), "bound-abandoned");
		(void)ns_test_dispatch_observe_settle();
		require(!bit(), "bound-settle-keeps-it-clear");
		require(ns_test_dispatch_observe_cold(NS_DOBS_GUEST_TICKS), "bound-stale-bit-goes-cold");
		require(entry(srcs[0], P) == HIT && fires() == 0, "bound-hits-resume");
		/* still unfired: the exit report prints its WARN (when=exit; the runner counts it) and
		 * the first bound check registered it with atexit */
		require(ns_test_guest_ticks_exit_report() == 1, "bound-exit-report-registered");
		/* this fire prints route_bit=abandoned-earlier (the runner pins it) */
		ns_test_guest_ticks_dispatch(P, T);
		require(fires() == 1 && guest60() == 1, "bound-latch-still-armed");
		(void)ns_test_guest_ticks_route_abandoned(0);
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] bound PASS\n");
	}

	/* the dispatcher's cold-path predicate */
	if (ok) {
		ns_test_guest_ticks_publish(P, 1);
		require(!ns_test_dispatch_observe_cold(0) &&
		        !ns_test_dispatch_observe_cold(NS_DOBS_GUEST_TICKS), "predicate-ticks-alone-hot");
		require(ns_test_dispatch_observe_cold(NS_DOBS_GUEST_TICKS | NS_DOBS_PROBE_PC) &&
		        ns_test_dispatch_observe_cold(NS_DOBS_PROBE_PC) &&
		        ns_test_dispatch_observe_cold(NS_DOBS_FORCED), "predicate-other-bits-cold");
		ns_test_guest_ticks_dispatch(P, T);                  /* latch fires, bit released */
		require(fires() == 1 && !bit(), "predicate-fire");
		/* The same dobs value now reads cold: re-evaluating the predicate after the block of
		 * the dispatch where the latch fired would run dobs_verify_post for a dispatch whose
		 * cold path never ran.  execute() therefore keeps the entry decision in dobs_cold
		 * (pinned by run-guest-clock-latch.py). */
		require(ns_test_dispatch_observe_cold(NS_DOBS_GUEST_TICKS), "predicate-flips-at-fire");
		ns_test_guest_ticks_publish(P, 0);                   /* republish after the latch (restart) */
		require(bit() && ns_test_dispatch_observe_cold(*mask), "predicate-stale-bit-goes-cold");
		(void)ns_test_dispatch_observe_settle();
		require(!bit() && *mask == 0, "predicate-stale-bit-settled");
		ns_test_guest_ticks_publish(0u, 1);                  /* unseen but nothing published */
		require(ns_test_dispatch_observe_cold(*mask), "predicate-unwanted-bit-goes-cold");
		(void)ns_test_dispatch_observe_settle();
		require(*mask == 0, "predicate-unwanted-bit-settled");
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] predicate PASS\n");
	}

	/* control: without the bit a hit hides P from the latch (why the bit exists) */
	if (ok && sites_ok) {
		require(seed(srcs[0]), "control-compile");
		ns_test_guest_ticks_publish(P, 1);
		*mask = 0;   /* simulate a missing bit, for this case only */
		require(entry(srcs[0], P) == HIT && fires() == 0 && guest60() == 0, "control-hit-hides-producer");
		if (ok) fprintf(stderr, "[GUEST-CLOCK-LATCH-SELFTEST] control (no bit: hit hides the producer) PASS\n");
	}

	ppc_jit_aarch64_flush();
	ns_test_guest_ticks_restore(saved_target, saved_unseen, saved_g60, saved_fires);
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	raw[PPCR_GPR(24) / 4] = saved_r24;
	*mask = saved_mask;
	s_ilk_enabled = saved_enabled;
	s_test_skip_poll_lo = s_test_skip_poll_hi = 0;
	ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
	free(rom);
	return ok;
#endif
}
