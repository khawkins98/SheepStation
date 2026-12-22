/* #2967: deferred JIT flush requests wake the dispatcher.  Private NS_TEST_JIT fixture (no
 * guest, ROM or media): real compiler, real generated code, the real request functions, the
 * dispatcher's real latch consumer and the real check_spcflags (through the glue's
 * `check_at_depth` hook).
 *
 * Shape (stage 1, #2952): A = `bgtctr cr1` with CR1.GT clear (not taken) and its compiled
 * successor S = A+4 = `addi r4,r4,1 ; b W` (W never compiled).  Both are compiled without the
 * entry poll (the stage-1 test-only range, like arena blocks), so the only test that can stop
 * the chain is the not-taken exit's own flags test.
 *   CHAINED   r4 == 1, PC == W    the exit branched into S
 *   RETURNED  r4 == 0, PC == S    the exit returned to the dispatcher (PC = S)
 * For each request (setter-specific function where one exists, else the shared request):
 *   1. before: CHAINED
 *   2. request: latch set, wake bit 11 raised in the live spcflags word
 *   3. the exit returns: RETURNED (S was translated before the request)
 *   4. a nested boundary (check_spcflags at depth 2) keeps the bit while the latch is pending
 *      (a wake is never lost before its flush)
 *   5. consume with the PRODUCTION consumer: the dispatcher's latch consumer (VM-shadow,
 *      NK-split, vec-gate, census lane) or the XLATE fetch class run as if armed (arm at IR=0,
 *      alias at IR=1, MMIO).  Where it flushes, S must no longer be in the cache: the flush
 *      happened before any block ran again.  S1a only: its consumer is execute()'s top at
 *      depth 1, which this harness cannot run, so its own reset is applied
 *   6. a boundary (depth 1) then clears the bit; with S recompiled the exit chains again
 * Direct chain (D = `b S`): pinned as the documented residual.  It still chains with the wake
 * pending, because direct chains test no flag (#2967 "not covered"); a change there would
 * show up here.
 * Also: the JIT-off rule (no JIT lane: the bit is never kept), the physical-vector rejoin
 * predicate (ignores only bit 11), and a two-thread stress case (another thread requests while
 * this one runs check_spcflags; no pending latch may be left without its bit; best effort).
 * Not covered offline: whether production calls each request from the right place (the
 * runner pins those call sites by source text, and the boots count requests); the S1a
 * consumer; ordering bugs the stress case happens not to hit.
 */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" void ns_m18_vm_shadow_request_jit_flush(void);   /* main_unix.cpp */
extern "C" void ns_s1_request_jit_flush(void);              /* main_unix.cpp */
extern "C" void ns_xlate_request_jit_flush(uint32_t level); /* ppc-execute.cpp */
extern "C" void ns_xlate_test_mmio_hook(void);             /* ppc-execute.cpp */
extern "C" void ns_xlate_test_consume(uint32_t msr);        /* ppc-execute.cpp: real consumer */
extern "C" void ns_jit_flush_test_force_jit_lane(int on);   /* ppc-cpu.cpp */
extern "C" int ns_spcflags_quiet_for_rejoin_test(uint32_t word); /* ppc-cpu.cpp */
extern "C" void ns_fl_request_jit_flush(void);              /* ppc-execute.cpp */
extern "C" void ns_vec_gate_request_jit_flush(void);        /* ppc-cpu.cpp */
extern "C" void ns_jit_flush_consume_dispatcher_latches(void); /* ppc-cpu.cpp */
extern "C" volatile uint32_t ns_s1_cache_flush_pending;     /* ppc-execute.cpp */
extern volatile uint32_t ns_vec_gate_jit_flush_pending;     /* ppc-cpu.cpp */
extern "C" volatile uint32_t ns_fl_jit_flush_pending;       /* ppc-execute.cpp */
extern "C" volatile uint32_t ns_fl_tick_on;                 /* ppc-execute.cpp */
#include "ns_jit_flush_latch.h"
#include <atomic>
#include <thread>
#endif
bool ppc_jit_aarch64_test_flush_wake(uint8_t *ram, size_t size, powerpc_registers *regs,
                                     bool (*check_at_depth)(int depth))
{ JitCompilerState jit{};
#if defined(PPC_JIT_STANDALONE_HARNESS)
	(void)ram; (void)size; (void)regs; (void)check_at_depth;
	return true;
#else
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u || !check_at_depth) return false;
	const uint32_t A = base + 0x00300000u, S = A + 4u, W = A + 0x100u, D = A + 0x200u;
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
	const int saved_ft = s_indirect_ft_enabled;
	s_indirect_ft_enabled = 1;
	s_test_skip_poll_lo = A; s_test_skip_poll_hi = S + 8u;
	const uint32_t WAKE = 1u << 11;   /* SPCFLAG_JIT_FLUSH_REQUEST */
	bool ok = true;
	auto require = [&](bool c, const char *setter, const char *step) {
		if (!c) fprintf(stderr, "[JIT-FLUSH-WAKE-SELFTEST] FAIL setter=%s step=%s\n", setter, step);
		ok = ok && c;
		return c;
	};
	enum Outcome { CHAINED, RETURNED, OTHER };
	auto run = [&](uint32_t pc) {
		ppc_jit_block b = {};
		if (!ppc_jit_aarch64_compile(pc, ram, size, &b) || !b.code) return OTHER;
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = pc; raw[PPCR_CR / 4] = 0;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);   /* live spcflags word, untouched */
		const uint32_t r4 = raw[PPCR_GPR(4) / 4], npc = raw[PPCR_PC / 4];
		if (r4 == 1 && npc == W) return CHAINED;
		if (r4 == 0 && npc == S) return RETURNED;
		return OTHER;
	};
	auto seed = [&]() {
		ppc_jit_aarch64_flush();
		put(A, 0x4d850420u);                                  /* bgtctr cr1 */
		put(S, 0x38840001u); put(S + 4, branch(S + 4, W));    /* addi r4,r4,1 ; b W */
		put(D, branch(D, S));                                 /* b S (direct chain) */
		ppc_jit_block b = {};
		return ppc_jit_aarch64_compile(S, ram, size, &b) && b.complete;   /* successor first */
	};
	struct Setter {
		const char *name;
		void (*request)(void);
		volatile uint32_t *latch;        /* NULL: not visible here; pending() is used instead */
		void (*consume)(void);           /* the production consumer, or (S1a only) its reset */
		bool flushes;                    /* the consumer flushes the JIT (S must be gone after) */
		bool real;                       /* production consumer code (false: S1a reset) */
	};
	ns_jit_flush_test_force_jit_lane(1);   /* the harness runs with NS_USE_JIT=0 */
	static volatile uint32_t census_tick_saved;
	auto dispatcher_consume = [] {
		const uint32_t tick = ns_fl_tick_on;
		ns_fl_tick_on = 1;   /* the census consumer runs only with its lane on */
		ns_jit_flush_consume_dispatcher_latches();
		ns_fl_tick_on = tick;
	};
	(void)dispatcher_consume;
	const Setter setters[] = {
		{ "vm_shadow", ns_m18_vm_shadow_request_jit_flush, &ns_m18_vm_shadow_jit_flush_pending,
		  [] { const uint32_t t = ns_fl_tick_on; ns_fl_tick_on = 1; ns_jit_flush_consume_dispatcher_latches(); ns_fl_tick_on = t; }, true, true },
		{ "vec_gate",  ns_vec_gate_request_jit_flush,      &ns_vec_gate_jit_flush_pending,
		  [] { const uint32_t t = ns_fl_tick_on; ns_fl_tick_on = 1; ns_jit_flush_consume_dispatcher_latches(); ns_fl_tick_on = t; }, true, true },
		{ "fl",        ns_fl_request_jit_flush,            &ns_fl_jit_flush_pending,
		  [] { const uint32_t t = ns_fl_tick_on; ns_fl_tick_on = 1; ns_jit_flush_consume_dispatcher_latches(); ns_fl_tick_on = t; }, true, true },
		/* S1a's consumer is execute()'s top at depth 1, which this harness cannot run. */
		{ "s1a",       ns_s1_request_jit_flush,            &ns_s1_cache_flush_pending,
		  [] { ns_s1_cache_flush_pending = 0; }, false, false },
		/* XLATE: the real fetch-class consumer.  Arming flushes at any MSR; the alias re-check
		 * runs only at IR=1 (and flushes here: the harness has no guest map, so the alias
		 * cannot be confirmed); the MMIO latch only clears the data-TLB mirror. */
		{ "xl_arm",    [] { ns_xlate_request_jit_flush(1u); }, NULL,
		  [] { ns_xlate_test_consume(0u); }, true, true },
		{ "xl_alias",  [] { ns_xlate_request_jit_flush(2u); }, NULL,
		  [] { ns_xlate_test_consume(0x20u); }, true, true },
		{ "xl_mmio",   ns_xlate_test_mmio_hook,             NULL,
		  [] { ns_xlate_test_consume(0u); }, false, true },
	};
	(void)census_tick_saved;
	for (const Setter &st : setters) {
		const char *n = st.name;
		raw[PPCR_SPCFLAGS / 4] = 0;
		require(seed(), n, "compile-successor");
		require(ns_jit_flush_latch_pending() == 0, n, "nothing-pending-before");
		require(run(A) == CHAINED, n, "chains-before-request");
		/* 2. the request */
		st.request();
		require((raw[PPCR_SPCFLAGS / 4] & WAKE) != 0, n, "wake-raised");
		require(ns_jit_flush_latch_pending() != 0 && (!st.latch || *st.latch != 0), n, "latch-set");
		{   /* the receipt names exactly this latch (the runner checks pending_mask per setter) */
			char phase[48];
			snprintf(phase, sizeof phase, "selftest-%s", n);
			ns_jit_flush_latch_report(phase);
		}
		/* 3. a chained exit to the pre-request block S must return to the dispatcher */
		require(run(A) == RETURNED, n, "stage1-exit-returns");
		/* residual (documented): a direct chain tests no flag */
		require(run(D) == CHAINED, n, "direct-chain-residual-unchanged");
		/* 4. a nested boundary must not lose the wake while the latch is pending */
		check_at_depth(2);
		require((raw[PPCR_SPCFLAGS / 4] & WAKE) != 0, n, "nested-keeps-wake");
		check_at_depth(1);
		require((raw[PPCR_SPCFLAGS / 4] & WAKE) != 0, n, "depth1-keeps-wake-until-consumed");
		/* 5. consume (production consumer, except S1a) */
		st.consume();
		require(!st.latch || *st.latch == 0, n, "consumer-cleared-latch");
		if (st.flushes)
			require(!ppc_jit_aarch64_has_block(S), n, "flushed-before-next-block");
		/* 6. the next boundary clears the wake; a fresh successor chains again */
		require(ns_jit_flush_latch_pending() == 0, n, "nothing-pending-after");
		check_at_depth(2);
		require((raw[PPCR_SPCFLAGS / 4] & WAKE) == 0, n, "boundary-clears-wake");
		require(seed() && run(A) == CHAINED, n, "chains-after-flush");
		if (ok) fprintf(stderr, "[JIT-FLUSH-WAKE-SELFTEST] setter=%s PASS\n", n);
	}
	/* JIT-off lane (NS_USE_JIT=0): nothing consumes the XLATE latches there, so the bit must
	 * not be kept even while a latch is pending. */
	{
		static volatile uint32_t off_latch = 0;
		raw[PPCR_SPCFLAGS / 4] = 0;
		ns_jit_flush_test_force_jit_lane(0);
		ns_jit_flush_latch_request(&off_latch, 1u, NS_JIT_LATCH_XL_ARM);
		require((raw[PPCR_SPCFLAGS / 4] & WAKE) != 0, "jit-off", "wake-raised");
		check_at_depth(1);
		require((raw[PPCR_SPCFLAGS / 4] & WAKE) == 0, "jit-off", "not-kept-without-jit-lane");
		off_latch = 0;
		ns_jit_flush_test_force_jit_lane(1);
		if (ok) fprintf(stderr, "[JIT-FLUSH-WAKE-SELFTEST] jit-off lane PASS\n");
	}
	/* The physical-vector rejoin ignores the wake bit (nothing else). */
	require(ns_spcflags_quiet_for_rejoin_test(0) == 1 && ns_spcflags_quiet_for_rejoin_test(WAKE) == 1 &&
	        ns_spcflags_quiet_for_rejoin_test(1u) == 0 && ns_spcflags_quiet_for_rejoin_test(WAKE | 4u) == 0,
	        "rejoin", "masks-only-the-wake-bit");
	/* Two-thread stress (best effort; an ordering bug may need many tries to show): another
	 * thread requests while this one runs check_spcflags.  After the requester finishes, a
	 * pending latch must always have its wake bit standing. */
	{
		static volatile uint32_t mt_latch = 0;
		std::atomic<int> phase(0);
		unsigned lost = 0;
		const unsigned ROUNDS = 20000;
		raw[PPCR_SPCFLAGS / 4] = 0;
		std::thread requester([&] {
			for (unsigned r = 0; r < ROUNDS; ++r) {
				while (phase.load(std::memory_order_acquire) != 1) { }
				ns_jit_flush_latch_request(&mt_latch, 1u, NS_JIT_LATCH_XL_MMIO);
				phase.store(2, std::memory_order_release);
			}
		});
		for (unsigned r = 0; r < ROUNDS; ++r) {
			phase.store(1, std::memory_order_release);
			while (phase.load(std::memory_order_acquire) != 2)
				check_at_depth(1);   /* races the request */
			check_at_depth(1);
			if (mt_latch != 0 && (raw[PPCR_SPCFLAGS / 4] & WAKE) == 0)
				++lost;
			mt_latch = 0;
			check_at_depth(1);       /* nothing pending: the bit clears */
			phase.store(0, std::memory_order_release);
		}
		requester.join();
		require(lost == 0, "two-thread", "no-lost-wake");
		if (ok) fprintf(stderr, "[JIT-FLUSH-WAKE-SELFTEST] two-thread stress (%u rounds) PASS\n", ROUNDS);
	}
	ns_jit_flush_test_force_jit_lane(-1);
	ppc_jit_aarch64_flush();
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	s_indirect_ft_enabled = saved_ft;
	s_test_skip_poll_lo = s_test_skip_poll_hi = 0;
	return ok;
#endif
}
