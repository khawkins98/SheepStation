/* #2967 NS_JIT_FLUSH_GAP_CENSUS fixture (private NS_TEST_JIT_FLUSH_GAP=1; no guest, ROM or
 * media).  Real compiler and generated code with the census codegen forced on, the real request
 * path (a compiled `mtspr sdr1` whose inline interpreter bridge reaches execute_mtspr, the census
 * trigger note and ns_xlate_flush), the real XLATE consumer (ns_xlate_jit_fetch_class through
 * ns_xlate_test_consume) and the real census core.  Every count is asserted exactly.
 *
 * Shape: B1 -> B2 -> B3 -> W are direct chains (`addi r4,r4,1 ; b next`, W never compiled), so
 * one ABI call of B1 runs 3 block bodies and 2 chain traversals.  P sits in the fixture's
 * no-poll range (like DR/arena blocks) and chains into B1: 4 bodies, 3 chains.  X is the single
 * instruction `mtspr sdr1,r5`, compiled as an inline interpreter bridge: generated code calls C,
 * which makes the alias request.
 *   0. inert: a block compiled with the census off contains no census word, the same block
 *      compiled on contains exactly 3 counter sequences (ABI, body, poll return), and compiled
 *      off again its words equal the first off compile; with the C switch clear a request
 *      leaves the census state untouched.
 *   1. real flush, request from generated code (jit_direct): X changes SDR1, B1 runs twice,
 *      the alias re-check (forced "moved") flushes.  window 6 entries / 4 chains, exposed and
 *      exact (no compile inside), SDR1 trigger old/new, net changed, B1 gone after the flush.
 *   2. no-op, request under a nested execute() (synthetic frame), same-value SDR1 rewrite:
 *      B1 once and P once (7 entries / 5 chains incl. the poll-less block), an IR=0 dispatch
 *      does not consume, the IR=1 re-check finds the alias (forced "ok"): noop, not exposed,
 *      net same.
 *   3. request from C, an entry-poll return (arrival with no body, not a chain), a coalesced
 *      re-request, and a flush with an empty window (flush but not exposed); a mapping write
 *      is the trigger of the alias request only.
 *   4. a flush whose window holds a compile: exposed, but counted as a bound, not exact.
 *   5. a flush whose window holds exactly one block entry: exposed and exact.
 *   The off-path words of one block are pinned to a capture from origin/main (case 0).
 *   Plus the histogram bucket edges.
 * Not covered offline: production request sites other than mtsdr1 (BAT, host BAT, arming,
 * MMIO), the S1a and dispatcher-latch consumers' census calls (one line each), cross-thread
 * classification, and whether any boot ever exposes a block (that is the boots' job).
 */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "ns_jit_flush_gap.h"
extern "C" void ns_jit_flush_gap_test_reset(int on);                  /* ppc-jit-flush-gap.inc */
extern "C" void ns_jit_flush_gap_test_set_exec(int depth, const void *frame);
extern "C" void ns_jit_flush_gap_test_set_regs(void *regs);
extern "C" const void *ns_jit_flush_gap_test_state(void);
extern "C" void ns_xlate_test_force_alias(int ok);                    /* ppc-execute.cpp */
extern "C" void ns_xlate_request_jit_flush(uint32_t level);           /* ppc-execute.cpp */
extern "C" void ns_xlate_test_consume(uint32_t msr);                  /* ppc-execute.cpp */
extern "C" void ns_vec_gate_request_jit_flush(void);                  /* ppc-cpu.cpp */
extern "C" void ns_jit_flush_consume_dispatcher_latches(void);        /* ppc-cpu.cpp */
#endif
bool ppc_jit_aarch64_test_flush_gap(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
#if defined(PPC_JIT_STANDALONE_HARNESS)
	(void)ram; (void)size; (void)regs;
	return true;
#else
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const uint32_t B1 = base + 0x00310000u, B2 = B1 + 0x40u, B3 = B1 + 0x80u, W = B1 + 0x400u;
	const uint32_t X = base + 0x00311000u, P = base + 0x00312000u;
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	uint32_t *raw = (uint32_t *)(void *)regs;
	/* sdr1 follows sprg[4] in powerpc_registers (ppc-registers.hpp; SRR0 = SPRG0 + 16 + 4 + 64
	 * is pinned by ppc-cpu.cpp's static_asserts), and this file sees no complete type. */
	uint32_t &sdr1 = raw[(PPCR_SPRG0 + 16) / 4];
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
	const uint32_t saved_sdr1 = sdr1;
	const uint32_t saved_armed = ns_xlate_armed;
	const uint32_t saved_msr = raw[PPCR_MSR / 4];
	bool ok = true;
	auto require = [&](bool c, const char *cs, const char *step) {
		if (!c) fprintf(stderr, "[JIT-FLUSH-GAP-SELFTEST] FAIL case=%s step=%s\n", cs, step);
		ok = ok && c;
		return c;
	};
	const ns_fgap::State &st = *(const ns_fgap::State *)ns_jit_flush_gap_test_state();
	const unsigned AL = NS_JIT_LATCH_XL_ALIAS, VG = NS_JIT_LATCH_VEC_GATE;
	put(B1, 0x38840001u); put(B1 + 4, branch(B1 + 4, B2));   /* addi r4,r4,1 ; b B2 */
	put(B2, 0x38840001u); put(B2 + 4, branch(B2 + 4, B3));
	put(B3, 0x38840001u); put(B3 + 4, branch(B3 + 4, W));
	put(X, 0x7cb903a6u);                                      /* mtspr sdr1,r5 */
	put(P, 0x38840001u); put(P + 4, branch(P + 4, B1));
	s_test_skip_poll_lo = P; s_test_skip_poll_hi = P + 8u;
	auto compile = [&](uint32_t pc, ppc_jit_block *out) {
		ppc_jit_block b = {};
		const bool c = ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
		if (out) *out = b;
		return c;
	};
	auto seed = [&]() {   /* successors first, so every edge chains at compile time */
		ppc_jit_aarch64_flush();
		return compile(B3, NULL) && compile(B2, NULL) && compile(B1, NULL) && compile(X, NULL) &&
		       compile(P, NULL);
	};
	/* Run the block at `pc` through its ABI entry; returns r4 (bodies of the B chain run). */
	auto run = [&](uint32_t pc) {
		ppc_jit_block b = {};
		if (!compile(pc, &b)) return 0xffffffffu;
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = pc;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
		return raw[PPCR_GPR(4) / 4];
	};
	auto count_seq = [](const uint32_t *w, size_t n) {
		unsigned c = 0;
		for (size_t i = 0; i + 2 < n; ++i)
			if (w[i] == 0xF9400211u && w[i + 1] == 0x91000631u && w[i + 2] == 0xF9000211u) ++c;
		return c;
	};
	ns_jit_flush_gap_test_set_regs(regs);
	ns_xlate_test_force_alias(-1);
	ns_xlate_request_jit_flush(0);   /* nothing pending from an earlier fixture */

	/* Histogram bucket edges (0, 1, 2-10, 11-100, >100). */
	require(ns_fgap::bucket(0) == 0 && ns_fgap::bucket(1) == 1 && ns_fgap::bucket(2) == 2 &&
	        ns_fgap::bucket(10) == 2 && ns_fgap::bucket(11) == 3 && ns_fgap::bucket(100) == 3 &&
	        ns_fgap::bucket(101) == 4, "buckets", "edges");

	/* 0. inert when off */
	{
		const char *cs = "inert";
		ppc_jit_block b = {};
		ppc_jit_aarch64_fgap_test_codegen(0);
		ppc_jit_aarch64_flush();
		require(compile(B3, &b), cs, "compile-off");
		std::vector<uint32_t> off1(b.code, b.code + b.code_size / 4);
		const uint32_t *at1 = b.code;
		ppc_jit_aarch64_fgap_test_codegen(1);
		ppc_jit_aarch64_flush();
		require(compile(B3, &b), cs, "compile-on");
		std::vector<uint32_t> on(b.code, b.code + b.code_size / 4);
		ppc_jit_aarch64_fgap_test_codegen(0);
		ppc_jit_aarch64_flush();
		require(compile(B3, &b), cs, "compile-off-again");
		std::vector<uint32_t> off2(b.code, b.code + b.code_size / 4);
		require(count_seq(off1.data(), off1.size()) == 0, cs, "off-has-no-census-word");
		/* PINNED, not self-referential: B3's words on origin/main 2be9b0ead (before the
		 * census existed), updated deliberately for #36 Item 10.4 (NS_JIT_OOL_POLL_MM=1
		 * moves the entry-poll cold return out of line to a 4-word tail branching to
		 * s_bare_epilogue_stub, shrinking B3 from 35 to 30 words and eliminating the
		 * inline taken CBZ) and Track B2 / Round 3.1 (NS_JIT_PIN_R1_R2=1 adds 2-word
		 * W6/W7 preload in the prologue, while the chained epilogue branches straight to
		 * s_epilogue_post2728_r1r2_stub and emit_entry_poll_cold_tail branches straight
		 * to s_bare_epilogue_r1r2_stub: 27 OOL / 34 inline).  When NS_JIT_PIN_R1_R2=0, B3
		 * still matches the 30-word kOolB3Head / 35-word kMainB3 tables word for word. */
		static const uint32_t kMainB3[35] = {
			0xa9bf7bfdu, 0xa9bf53f3u, 0xa9bf5bf5u, 0xa9bf63f7u, 0xa9bf6bf9u, 0xa9bf73fbu, 0xaa0003f4u,
			0xd2c80013u, 0xb9442280u, 0x37400060u, 0x12011000u, 0x34000160u, 0xd2801000u, 0xf2a20620u,
			0xb9041e80u, 0xa8c173fbu, 0xa8c16bf9u, 0xa8c163f7u, 0xa8c15bf5u, 0xa8c153f3u, 0xa8c17bfdu,
			0xd65f03c0u, 0xb9401295u, 0x110006b5u, 0xb9001295u, 0xd2808000u, 0xf2a20620u, 0xb9041e80u,
			0xa8c173fbu, 0xa8c16bf9u, 0xa8c163f7u, 0xa8c15bf5u, 0xa8c153f3u, 0xa8c17bfdu, 0xd65f03c0u };
		static const uint32_t kMainR1R2B3Head[33] = {
			0xa9bf7bfdu, 0xa9bf53f3u, 0xa9bf5bf5u, 0xa9bf63f7u, 0xa9bf6bf9u, 0xa9bf73fbu, 0xaa0003f4u,
			0xd2c80013u, 0xb9400686u, 0xb9400a87u, 0xb9442280u, 0x37400060u, 0x12011000u, 0x340001a0u,
			0xb9000686u, 0xb9000a87u, 0xd2801000u, 0xf2a20620u, 0xb9041e80u, 0xa8c173fbu, 0xa8c16bf9u,
			0xa8c163f7u, 0xa8c15bf5u, 0xa8c153f3u, 0xa8c17bfdu, 0xd65f03c0u, 0xb9401295u, 0x110006b5u,
			0xb9001295u, 0xd2808000u, 0xf2a20620u, 0xb9041e80u, 0xa8c173fbu };
		static const uint32_t kOolB3Head[29] = {
			0xa9bf7bfdu, 0xa9bf53f3u, 0xa9bf5bf5u, 0xa9bf63f7u, 0xa9bf6bf9u, 0xa9bf73fbu, 0xaa0003f4u,
			0xd2c80013u, 0xb9442280u, 0x12180001u, 0x35000201u, 0x12011000u, 0x350001c0u, 0xb9401295u,
			0x110006b5u, 0xb9001295u, 0xd2808000u, 0xf2a20620u, 0xb9041e80u, 0xa8c173fbu, 0xa8c16bf9u,
			0xa8c163f7u, 0xa8c15bf5u, 0xa8c153f3u, 0xa8c17bfdu, 0xd65f03c0u, 0xd2801000u, 0xf2a20620u,
			0xb9041e80u };
		static const uint32_t kOolR1R2B3Head[22] = {
			0xa9bf7bfdu, 0xa9bf53f3u, 0xa9bf5bf5u, 0xa9bf63f7u, 0xa9bf6bf9u, 0xa9bf73fbu, 0xaa0003f4u,
			0xd2c80013u, 0xb9400686u, 0xb9400a87u, 0xb9442280u, 0x12180001u, 0x35000161u, 0x12011000u,
			0x35000120u, 0xb9401295u, 0x110006b5u, 0xb9001295u, 0xd2808000u, 0xf2a20620u, 0xb9041e80u,
			0xa8c173fbu };
		static const uint32_t kOolR1R2B3Tail[3] = {
			0xd2801000u, 0xf2a20620u, 0xb9041e80u };
		if (jit_ool_poll_mm_enabled()) {
			if (jit_pin_r1_r2_enabled()) {
				const int64_t post_off = s_epilogue_post2728_r1r2_stub
					? (int64_t)((uint8_t *)s_epilogue_post2728_r1r2_stub - (uint8_t *)(at1 + 22)) : 0;
				const uint32_t want_post_b = 0x14000000u | (((uint32_t)(post_off >> 2)) & 0x03ffffffu);
				const int64_t stub_off = s_bare_epilogue_r1r2_stub
					? (int64_t)((uint8_t *)s_bare_epilogue_r1r2_stub - (uint8_t *)(at1 + 26)) : 0;
				const uint32_t want_tail_b = 0x14000000u | (((uint32_t)(stub_off >> 2)) & 0x03ffffffu);
				require(off1.size() == 27, cs, "off-size-pinned-27-ool-r1r2");
				require(off1.size() == 27 && memcmp(off1.data(), kOolR1R2B3Head, sizeof kOolR1R2B3Head) == 0 &&
				        off1[22] == want_post_b &&
				        memcmp(off1.data() + 23, kOolR1R2B3Tail, sizeof kOolR1R2B3Tail) == 0 &&
				        off1[26] == want_tail_b, cs, "off-words-equal-pinned-ool-r1r2");
			} else {
				const int64_t stub_off = s_bare_epilogue_stub
					? (int64_t)((uint8_t *)s_bare_epilogue_stub - (uint8_t *)(at1 + 29)) : 0;
				const uint32_t want_tail_b = 0x14000000u | (((uint32_t)(stub_off >> 2)) & 0x03ffffffu);
				require(off1.size() == 30, cs, "off-size-pinned-30-ool");
				require(off1.size() == 30 && memcmp(off1.data(), kOolB3Head, sizeof kOolB3Head) == 0 &&
				        off1[29] == want_tail_b, cs, "off-words-equal-pinned-ool");
			}
		} else if (jit_pin_r1_r2_enabled()) {
			const int64_t post_off = s_epilogue_post2728_r1r2_stub
				? (int64_t)((uint8_t *)s_epilogue_post2728_r1r2_stub - (uint8_t *)(at1 + 33)) : 0;
			const uint32_t want_post_b = 0x14000000u | (((uint32_t)(post_off >> 2)) & 0x03ffffffu);
			require(off1.size() == 34, cs, "off-size-pinned-34-r1r2");
			require(off1.size() == 34 && memcmp(off1.data(), kMainR1R2B3Head, sizeof kMainR1R2B3Head) == 0 &&
			        off1[33] == want_post_b, cs, "off-words-equal-pinned-r1r2");
		} else {
			require(off1.size() == 35, cs, "off-size-pinned-35");
			require(off1.size() == 35 && memcmp(off1.data(), kMainB3, sizeof kMainB3) == 0, cs,
			        "off-words-equal-origin-main");
		}
		require(count_seq(on.data(), on.size()) == 3, cs, "on-has-abi-body-and-poll-return-counters");
		require(on.size() > off1.size(), cs, "on-is-longer");
		(void)at1;   /* words are compared, not addresses: the block holds no PC-relative exit */
		require(off1 == off2, cs, "off-words-identical-across-an-on-compile");
		ns_jit_flush_gap_test_reset(0);
		ns_xlate_request_jit_flush(2u);
		ns_xlate_request_jit_flush(0);
		bool zero = true;
		for (const uint8_t *p = (const uint8_t *)&st, *e = p + sizeof st; p < e; ++p) zero = zero && !*p;
		require(zero, cs, "c-switch-off-leaves-state-untouched");
		fprintf(stderr, "[JIT-FLUSH-GAP-SELFTEST] case=inert words_off=%zu words_on=%zu %s\n",
		        off1.size(), on.size(), ok ? "PASS" : "FAIL");
	}

	/* 1. real flush, request from generated code of the innermost execute() */
	{
		const char *cs = "flush-direct";
		ns_jit_flush_gap_test_reset(1);
		ppc_jit_aarch64_fgap_test_codegen(1);
		raw[PPCR_SPCFLAGS / 4] = 0;
		require(seed(), cs, "compile");
		ns_jit_flush_gap_test_set_exec(1, __builtin_frame_address(0));   /* older than the bridge */
		sdr1 = 0x00100000u; raw[PPCR_GPR(5) / 4] = 0x00abc000u;
		raw[PPCR_MSR / 4] = 0;   /* request at IR=0, like the NK's BAT writes */
		ns_xlate_armed = 1;
		run(X);
		ns_xlate_armed = saved_armed;
		require(sdr1 == 0x00abc000u, cs, "bridge-ran-mtsdr1");
		require(st.id[AL].requests == 1 && st.id[AL].inner[ns_fgap::IN_JIT_DIRECT] == 1, cs,
		        "request-classified-jit-direct");
		require(st.w[AL].open && st.w[AL].trig.kind == NS_FGAP_TRIG_SDR1 &&
		        st.w[AL].trig.old_v == 0x00100000u && st.w[AL].trig.new_v == 0x00abc000u, cs, "trigger-old-new");
		require(run(B1) == 3 && raw[PPCR_PC / 4] == W, cs, "chain-ran-3-bodies");
		require(run(B1) == 3, cs, "chain-ran-again");
		ns_xlate_test_force_alias(0);
		raw[PPCR_MSR / 4] = 0x20u;   /* consumed at an IR=1 dispatch */
		ns_xlate_test_consume(0x20u);
		ns_xlate_test_force_alias(-1);
		const ns_fgap::PerId &p = st.id[AL];
		require(p.ir_pair[1] == 1 && st.top[0].req_ir == 0 && st.top[0].cons_ir == 1, cs,
		        "ir-at-request-0-at-consume-1");
		require(!st.w[AL].open && p.consumed == 1 && p.change[NS_FGAP_CH_FLUSH] == 1, cs, "consumed-as-flush");
		require(!ppc_jit_aarch64_has_block(B1), cs, "flush-dropped-the-chain");
		require(p.hist_e[2] == 1 && p.max_e == 6, cs, "window-6-entries");
		require(p.hist_c[2] == 1 && p.max_c == 4, cs, "window-4-chains");
		require(p.exposed == 1 && p.exposed_exact == 1 && p.exposed_entries == 6 &&
		        p.by_inner_exposed[ns_fgap::IN_JIT_DIRECT] == 1, cs, "exposed-exact");
		require(st.top[0].entries == 6 && st.top[0].chains == 4 && st.top[0].req_pc == X &&
		        st.top[0].cons_pc == 0x50000000u && st.top[0].exact == 1, cs, "top-window-pcs");
		require(st.writes[NS_FGAP_TRIG_SDR1] == 1 && st.sdr1_same == 0 && st.net_changed == 1 &&
		        st.alias_moved == 1, cs, "trigger-tallies");
		fprintf(stderr, "[JIT-FLUSH-GAP-SELFTEST] case=%s %s\n", cs, ok ? "PASS" : "FAIL");
	}

	/* 2. no-op re-check, request under a nested execute(), same-value SDR1 rewrite */
	{
		const char *cs = "noop-nested";
		ns_jit_flush_gap_test_reset(1);
		raw[PPCR_SPCFLAGS / 4] = 0;
		require(seed(), cs, "compile");
		/* Synthetic: an execute() frame NEWER than the C frame generated code called, i.e. a
		 * nested execute() between the request and generated code. */
		ns_jit_flush_gap_test_set_exec(2, (const void *)16);
		sdr1 = 0x00abc000u; raw[PPCR_GPR(5) / 4] = 0x00abc000u;
		ns_xlate_armed = 1;
		run(X);
		ns_xlate_armed = saved_armed;
		require(st.id[AL].requests == 1 && st.id[AL].inner[ns_fgap::IN_JIT_NESTED] == 1, cs,
		        "request-classified-nested");
		require(run(B1) == 3, cs, "chain");
		require(run(P) == 4 && raw[PPCR_PC / 4] == W, cs, "poll-less-block-chain");
		ns_xlate_test_consume(0u);   /* IR=0: the alias re-check waits for IR=1 */
		require(st.w[AL].open && st.id[AL].consumed == 0, cs, "ir0-does-not-consume");
		ns_xlate_test_force_alias(1);
		ns_xlate_test_consume(0x20u);
		ns_xlate_test_force_alias(-1);
		const ns_fgap::PerId &p = st.id[AL];
		require(p.consumed == 1 && p.change[NS_FGAP_CH_NOOP] == 1 && p.change[NS_FGAP_CH_FLUSH] == 0, cs,
		        "consumed-as-noop");
		require(ppc_jit_aarch64_has_block(B1), cs, "noop-kept-the-blocks");
		require(p.hist_e[2] == 1 && p.max_e == 7 && p.hist_c[2] == 1 && p.max_c == 5, cs,
		        "window-7-entries-5-chains");
		require(p.exposed == 0 && p.exposed_exact == 0, cs, "noop-not-exposed");
		require(st.sdr1_same == 1 && st.net_same == 1 && st.net_changed == 0 && st.alias_ok == 1, cs,
		        "same-value-rewrite-net-same");
		fprintf(stderr, "[JIT-FLUSH-GAP-SELFTEST] case=%s %s\n", cs, ok ? "PASS" : "FAIL");
	}

	/* 3. request from C; a poll return; a coalesced re-request; a flush with an empty window */
	{
		const char *cs = "c-bounce-coalesce";
		ns_jit_flush_gap_test_reset(1);
		ns_jit_flush_gap_test_set_exec(-1, NULL);
		raw[PPCR_SPCFLAGS / 4] = 0;
		require(seed(), cs, "compile");
		ns_xlate_request_jit_flush(2u);
		require(st.id[AL].inner[ns_fgap::IN_C] == 1, cs, "request-classified-c");
		raw[PPCR_SPCFLAGS / 4] = 1u;   /* an actionable flag: B1's entry poll returns */
		require(run(B1) == 0 && raw[PPCR_PC / 4] == B1, cs, "poll-returned");
		raw[PPCR_SPCFLAGS / 4] = 0;
		/* A mapping write is the trigger of the next ALIAS request only: the vec-gate request
		 * that follows it must not inherit it. */
		ns_jit_flush_gap_note_mapping_write(NS_FGAP_TRIG_BAT, 3, 0x11u, 0x22u);
		ns_vec_gate_request_jit_flush();
		require(st.w[VG].trig.kind == NS_FGAP_TRIG_NONE && !st.w[VG].have_pre && st.last_fresh, cs,
		        "trigger-only-for-alias");
		ns_vec_gate_request_jit_flush();
		{
			const uint32_t tick = ns_fl_tick_on;
			ns_jit_flush_consume_dispatcher_latches();
			ns_fl_tick_on = tick;
		}
		const ns_fgap::PerId &v = st.id[VG];
		require(v.requests == 2 && v.rerequests == 1 && v.consumed == 1 && v.change[NS_FGAP_CH_FLUSH] == 1,
		        cs, "coalesced-rerequest");
		require(v.hist_e[0] == 1 && v.exposed == 0, cs, "empty-window-flush-not-exposed");
		ns_xlate_test_force_alias(1);
		ns_xlate_test_consume(0x20u);
		ns_xlate_test_force_alias(-1);
		const ns_fgap::PerId &p = st.id[AL];
		require(p.consumed == 1 && p.hist_e[0] == 1 && p.hist_c[0] == 1, cs, "poll-return-is-no-entry-no-chain");
		require(st.net_same == 0 && st.net_changed == 0 && st.net_unknown == 0, cs, "no-trigger-no-net-tally");
		fprintf(stderr, "[JIT-FLUSH-GAP-SELFTEST] case=%s %s\n", cs, ok ? "PASS" : "FAIL");
	}

	/* 4. a flush whose window holds a compile: exposed, but only as a bound (not exact) */
	{
		const char *cs = "flush-bound";
		ns_vec_gate_request_jit_flush();
		const uint32_t Q = base + 0x00313000u;
		put(Q, 0x38840001u); put(Q + 4, branch(Q + 4, W));
		/* case 3's consumption flushed the cache: recompile the chain inside this window */
		require(seed() && compile(Q, NULL), cs, "compile-inside-window");
		require(run(B1) == 3, cs, "chain");
		{
			const uint32_t tick = ns_fl_tick_on;
			ns_jit_flush_consume_dispatcher_latches();
			ns_fl_tick_on = tick;
		}
		const ns_fgap::PerId &v = st.id[VG];
		require(v.consumed == 2 && v.change[NS_FGAP_CH_FLUSH] == 2 && v.max_e == 3 && v.max_c == 2, cs,
		        "window-3-entries-2-chains");
		require(v.exposed == 1 && v.exposed_exact == 0 && v.exposed_entries == 3 &&
		        v.by_inner_exposed[ns_fgap::IN_C] == 1, cs, "exposed-bound-not-exact");
		fprintf(stderr, "[JIT-FLUSH-GAP-SELFTEST] case=%s %s\n", cs, ok ? "PASS" : "FAIL");
	}

	/* 5. a flush whose window holds exactly ONE block entry is exposed (and exact) */
	{
		const char *cs = "flush-one-entry";
		const uint32_t Q = base + 0x00313000u;
		require(compile(Q, NULL), cs, "compile-before-request");
		ns_vec_gate_request_jit_flush();
		require(run(Q) == 1 && raw[PPCR_PC / 4] == W, cs, "one-body");
		{
			const uint32_t tick = ns_fl_tick_on;
			ns_jit_flush_consume_dispatcher_latches();
			ns_fl_tick_on = tick;
		}
		const ns_fgap::PerId &v = st.id[VG];
		require(v.consumed == 3 && v.hist_e[1] == 1, cs, "window-1-entry");
		require(v.exposed == 2 && v.exposed_exact == 1 && v.exposed_entries == 4, cs, "one-entry-exposed-exact");
		fprintf(stderr, "[JIT-FLUSH-GAP-SELFTEST] case=%s %s\n", cs, ok ? "PASS" : "FAIL");
	}
	ns_jit_flush_latch_report("selftest-gap");
	ns_jit_flush_gap_test_reset(0);
	ns_jit_flush_gap_test_set_exec(-1, NULL);
	ns_jit_flush_gap_test_set_regs(NULL);
	ppc_jit_aarch64_fgap_test_codegen(-1);
	ppc_jit_aarch64_flush();
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	raw[PPCR_MSR / 4] = saved_msr;
	sdr1 = saved_sdr1;
	ns_xlate_armed = saved_armed;
	s_test_skip_poll_lo = s_test_skip_poll_hi = 0;
	return ok;
#endif
}
