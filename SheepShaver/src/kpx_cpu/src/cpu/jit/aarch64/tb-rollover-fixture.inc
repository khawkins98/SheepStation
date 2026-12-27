/* Issue #205 Section 1: Generated PPC code timebase rollover (upper/lower/upper
 * retry loop) through the real AArch64 JIT and VirtClock (asset-free; no boot).
 *
 * Included by content-reuse-fixture.inc under defined(SHEEPSHAVER) &&
 * defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS) and invoked via:
 *   NS_MACHINE=newworld NS_TEST_JIT_CONTENT_REUSE=1 JIT_SELFTEST_TB_ROLLOVER_ONLY=1
 *
 * Covers:
 *   1. separate-wrap-ffffffff: generated PPC `mftbu/mftb/mftbu + cmpw/bne-`
 *      retry loop across 0x12345678_FFFFFFFF -> 0x12345679_00000000; verifies
 *      retry loop executes (attempts==2), torn (0x12345678, 0x00000000) is
 *      rejected, and the returned 64-bit TB matches the exact sampled tick.
 *   2. separate-wrap-fffffffe: carry between mftb and second mftbu
 *      (0x12345678_FFFFFFFE -> 0x12345679_00000000); verifies retry fires and
 *      returns exact consistent post-wrap TB.
 *   3. contiguous-triple-rollover: UpTime()-style contiguous `mftbu; mftb; mftbu`
 *      loop across rollover under both NS_JIT_MFTB_PAIR=1 (coalesced single
 *      sample, 0 retries, s_mftb_pair_hits > 0) and NS_JIT_MFTB_PAIR=0 /
 *      NS_JIT_MFTB=0 (separate reads, retry fires on disagreement).
 *   4. monotonic-sequence-across-wrap: 4 consecutive generated PPC 64-bit TB
 *      reads spanning 0xFFFFFFFF -> 0x00000000, verifying strict monotonicity,
 *      retry execution, and exact tick agreement.
 *
 * Explicit negative controls (unset in normal runs):
 *   JIT_SELFTEST_TB_ROLLOVER_MUTANT=
 *     broken-retry     (replaces bne- with nop -> accepts torn pair)
 *     stale-high-word  (returns stale TBU on second mftbu -> accepts torn pair)
 *     non-monotonic-tb (clock jumps backward on retry -> violates monotonicity)
 */

#if defined(SHEEPSHAVER) && defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS)

#include "virt_clock.h"

struct TbRolloverSynthClock {
	bool armed;
	unsigned samples;
	bool mut_stale_high_word;
	bool mut_non_monotonic;
	unsigned mut_trigger_sample;
};

static uint64_t tb_rollover_fake_now_ns(void *opaque)
{
	TbRolloverSynthClock *c = static_cast<TbRolloverSynthClock *>(opaque);
	if (!c || !c->armed)
		return 0ull;
	const unsigned idx = c->samples++;
	if (c->mut_stale_high_word && idx == c->mut_trigger_sample) {
		/* Return tick 0 (pre-wrap TBU) on the second mftbu while mftb already
		 * saw post-wrap TBL=0x00000000 -> r4 == r6 hides a torn value. */
		return 0ull;
	}
	if (c->mut_non_monotonic && idx >= c->mut_trigger_sample) {
		/* Jump backward to tick 0 so the accepted 64-bit value is < prior read. */
		return 0ull;
	}
	return 40ull * (uint64_t)idx; /* 25 MHz TB: 40 ns == 1 TB tick */
}

static uint32_t tb_rollover_ppc_mftb(unsigned rd, unsigned tbr)
{
	const uint32_t tbr_enc = ((tbr & 0x1fu) << 5) | ((tbr >> 5) & 0x1fu);
	return (31u << 26) | (rd << 21) | (tbr_enc << 11) | (371u << 1);
}

static bool jit_test_tb_rollover(uint8_t *ram, size_t size, powerpc_registers *regs)
{
	const uint32_t base = jit_ram_guest_base(ram);
	if (!ram || !regs || size < 0x00400000u)
		return false;

	const char *mutant = getenv("JIT_SELFTEST_TB_ROLLOVER_MUTANT");
	const bool mut_broken_retry   = mutant && strcmp(mutant, "broken-retry") == 0;
	const bool mut_stale_high     = mutant && strcmp(mutant, "stale-high-word") == 0;
	const bool mut_non_monotonic  = mutant && strcmp(mutant, "non-monotonic-tb") == 0;

	auto require = [](bool ok, const char *why) -> bool {
		if (!ok)
			fprintf(stderr, "[JIT-TB-ROLLOVER-SELFTEST] FAIL reason=%s\n", why);
		return ok;
	};
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + (at - base);
		p[0] = (uint8_t)(word >> 24);
		p[1] = (uint8_t)(word >> 16);
		p[2] = (uint8_t)(word >> 8);
		p[3] = (uint8_t)word;
	};
	auto get = [&](uint32_t at) -> uint32_t {
		const uint8_t *p = ram + (at - base);
		return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
	};

	/* Save/restore global virtual clock so no other harness lane is affected. */
	const VirtClock saved_clock = g_virt_clock;
	TbRolloverSynthClock clk = {};

	auto init_synth_tb = [&](uint32_t hi, uint32_t lo,
	                         bool stale_hi, bool non_mono, unsigned trig) {
		clk = {};
		clk.armed = false;
		clk.mut_stale_high_word = stale_hi;
		clk.mut_non_monotonic = non_mono;
		clk.mut_trigger_sample = trig;
		VirtClockInit(&g_virt_clock, 25000000u, tb_rollover_fake_now_ns, &clk);
		VirtClockWriteTBU(&g_virt_clock, hi);
		VirtClockWriteTBL(&g_virt_clock, lo);
		clk.samples = 0;
		clk.armed = true;
	};

	uint32_t *raw = reinterpret_cast<uint32_t *>(static_cast<void *>(regs));
	const uint32_t SENTINEL = base + 0x00310000u;
	const uint32_t CODE1    = base + 0x00311000u;
	const uint32_t CODE2    = base + 0x00311100u;
	const uint32_t CODE3    = base + 0x00311200u;
	const uint32_t CODE4    = base + 0x00311300u;
	const uint32_t OUT_BUF  = base + 0x00312000u;

	const uint32_t NOP       = 0x60000000u;
	const uint32_t BLR       = 0x4e800020u;
	const uint32_t ADDI_R7_1 = (14u << 26) | (7u << 21) | (7u << 16) | 1u;
	/* Non-NOP separator so jit.emit.code_ptr advances and NS_JIT_MFTB_PAIR=1
	 * does not coalesce the three reads into one pk_guest_tb() call. */
	const uint32_t SEP_OP    = (14u << 26) | (10u << 21) | (10u << 16) | 1u;
	const uint32_t MFTBU_R4  = tb_rollover_ppc_mftb(4u, 269u);
	const uint32_t MFTB_R5   = tb_rollover_ppc_mftb(5u, 268u);
	const uint32_t MFTBU_R6  = tb_rollover_ppc_mftb(6u, 269u);
	const uint32_t CMPW_4_6  = (31u << 26) | (4u << 16) | (6u << 11);

	/* Run generated PPC code from entry_pc until LR sentinel using real AArch64
	 * JIT compilation + ppc_jit_invoke (falling back to ppc_jit_interp_one only
	 * when an opcode such as NS_JIT_MFTB=0 intentionally refuses native lowering). */
	auto run_to_sentinel = [&](uint32_t entry_pc) -> bool {
		raw[PPCR_LR / 4] = SENTINEL;
		raw[PPCR_PC / 4] = entry_pc;
		unsigned steps = 0;
		while (raw[PPCR_PC / 4] != SENTINEL && steps < 128u) {
			const uint32_t cur_pc = raw[PPCR_PC / 4];
			if (cur_pc < base || cur_pc + 4u > base + size)
				return false;
			ppc_jit_block blk = {};
			if (ppc_jit_aarch64_compile(cur_pc, ram, size, &blk) && blk.code) {
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
			} else {
				ppc_jit_interp_one(get(cur_pc), cur_pc);
			}
			++steps;
		}
		return raw[PPCR_PC / 4] == SENTINEL;
	};

	auto reset_regs = [&]() {
		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(1) / 4] = base + (uint32_t)size - 0x4000u;
	};

	auto restore = [&]() {
		g_virt_clock = saved_clock;
		ppc_jit_aarch64_flush();
	};

	/* Verify NS_MACHINE=newworld armed VirtClock through pk_guest_tb(). */
	init_synth_tb(0x12345678u, 0xFFFFFFF0u, false, false, 0u);
	const uint64_t probe0 = pk_guest_tb();
	const uint64_t probe1 = pk_guest_tb();
	if (!require(probe0 == 0x12345678FFFFFFF0ull && probe1 == 0x12345678FFFFFFF1ull,
	             "tb-rollover:virt-clock-wired-to-pk-guest-tb")) {
		restore();
		return false;
	}

	const bool mftb_native = jit_mftb_enabled() && s_mftb_tramp != NULL;
	const bool mftb_pair = mftb_native && jit_mftb_pair_enabled();

	/* 1. Separate upper/lower/upper retry across 0x12345678_FFFFFFFF -> 0x12345679_00000000. */
	{
		ppc_jit_aarch64_flush();
		const uint32_t bne_loop = (16u << 26) | (4u << 21) | (2u << 16) | ((uint32_t)(-28) & 0xfffcu);
		put(CODE1 + 0u,  ADDI_R7_1);
		put(CODE1 + 4u,  MFTBU_R4);
		put(CODE1 + 8u,  SEP_OP);
		put(CODE1 + 12u, MFTB_R5);
		put(CODE1 + 16u, SEP_OP);
		put(CODE1 + 20u, MFTBU_R6);
		put(CODE1 + 24u, CMPW_4_6);
		put(CODE1 + 28u, mut_broken_retry ? NOP : bne_loop);
		put(CODE1 + 32u, BLR);

		const uint64_t start = 0x12345678FFFFFFFFull;
		const uint64_t sites0 = s_mftb_sites;
		init_synth_tb(0x12345678u, 0xFFFFFFFFu, mut_stale_high, false, 2u);
		reset_regs();
		const bool finished = run_to_sentinel(CODE1);
		const uint32_t hi1 = raw[PPCR_GPR(4) / 4];
		const uint32_t lo  = raw[PPCR_GPR(5) / 4];
		const uint32_t hi2 = raw[PPCR_GPR(6) / 4];
		const uint32_t attempts = raw[PPCR_GPR(7) / 4];
		const uint64_t tb64 = ((uint64_t)hi1 << 32) | (uint64_t)lo;
		const uint64_t sites_delta = s_mftb_sites - sites0;
		const bool ok = finished &&
		                hi1 == hi2 &&
		                attempts == 2u &&
		                clk.samples == 6u &&
		                tb64 == 0x1234567900000003ull &&
		                tb64 > start &&
		                (!mftb_native || sites_delta >= 3u);
		fprintf(stderr,
		        "[JIT-TB-ROLLOVER-SELFTEST] case=separate-wrap-ffffffff %s "
		        "(attempts=%u hi1=%08x lo=%08x hi2=%08x tb=%016llx samples=%u sites=%llu)\n",
		        ok ? "PASS" : "FAIL", attempts, hi1, lo, hi2,
		        (unsigned long long)tb64, clk.samples, (unsigned long long)sites_delta);
		if (!require(ok, "tb-rollover:separate-wrap-ffffffff")) {
			restore();
			return false;
		}
	}

	/* 2. Separate upper/lower/upper retry when carry happens between mftb and second mftbu. */
	{
		ppc_jit_aarch64_flush();
		const uint32_t bne_loop = (16u << 26) | (4u << 21) | (2u << 16) | ((uint32_t)(-28) & 0xfffcu);
		put(CODE2 + 0u,  ADDI_R7_1);
		put(CODE2 + 4u,  MFTBU_R4);
		put(CODE2 + 8u,  SEP_OP);
		put(CODE2 + 12u, MFTB_R5);
		put(CODE2 + 16u, SEP_OP);
		put(CODE2 + 20u, MFTBU_R6);
		put(CODE2 + 24u, CMPW_4_6);
		put(CODE2 + 28u, bne_loop);
		put(CODE2 + 32u, BLR);

		const uint64_t start = 0x12345678FFFFFFFEull;
		init_synth_tb(0x12345678u, 0xFFFFFFFEu, false, false, 0u);
		reset_regs();
		const bool finished = run_to_sentinel(CODE2);
		const uint32_t hi1 = raw[PPCR_GPR(4) / 4];
		const uint32_t lo  = raw[PPCR_GPR(5) / 4];
		const uint32_t hi2 = raw[PPCR_GPR(6) / 4];
		const uint32_t attempts = raw[PPCR_GPR(7) / 4];
		const uint64_t tb64 = ((uint64_t)hi1 << 32) | (uint64_t)lo;
		const bool ok = finished &&
		                hi1 == hi2 &&
		                attempts == 2u &&
		                clk.samples == 6u &&
		                tb64 == 0x1234567900000002ull &&
		                tb64 > start;
		fprintf(stderr,
		        "[JIT-TB-ROLLOVER-SELFTEST] case=separate-wrap-fffffffe %s "
		        "(attempts=%u hi1=%08x lo=%08x hi2=%08x tb=%016llx samples=%u)\n",
		        ok ? "PASS" : "FAIL", attempts, hi1, lo, hi2,
		        (unsigned long long)tb64, clk.samples);
		if (!require(ok, "tb-rollover:separate-wrap-fffffffe")) {
			restore();
			return false;
		}
	}

	/* 3. Contiguous UpTime()-style triple `mftbu; mftb; mftbu; cmpw; bne-` across rollover:
	 *    coalesced mode (NS_JIT_MFTB_PAIR=1) shares one 64-bit sample per call (0 retries);
	 *    uncoalesced mode (NS_JIT_MFTB_PAIR=0 or NS_JIT_MFTB=0) retries on disagreement. */
	{
		ppc_jit_aarch64_flush();
		const uint32_t bne_loop = (16u << 26) | (4u << 21) | (2u << 16) | ((uint32_t)(-20) & 0xfffcu);
		put(CODE3 + 0u,  ADDI_R7_1);
		put(CODE3 + 4u,  MFTBU_R4);
		put(CODE3 + 8u,  MFTB_R5);
		put(CODE3 + 12u, MFTBU_R6);
		put(CODE3 + 16u, CMPW_4_6);
		put(CODE3 + 20u, bne_loop);
		put(CODE3 + 24u, BLR);

		const uint64_t pair0 = s_mftb_pair_hits;
		init_synth_tb(0x12345678u, 0xFFFFFFFEu, false, false, 0u);
		uint64_t vals[3] = {};
		uint32_t atts[3] = {};
		bool all_done = true;
		for (int i = 0; i < 3; ++i) {
			reset_regs();
			if (!run_to_sentinel(CODE3)) {
				all_done = false;
				break;
			}
			const uint32_t hi1 = raw[PPCR_GPR(4) / 4];
			const uint32_t lo  = raw[PPCR_GPR(5) / 4];
			const uint32_t hi2 = raw[PPCR_GPR(6) / 4];
			if (hi1 != hi2) {
				all_done = false;
				break;
			}
			vals[i] = ((uint64_t)hi1 << 32) | (uint64_t)lo;
			atts[i] = raw[PPCR_GPR(7) / 4];
		}
		const uint64_t pair_delta = s_mftb_pair_hits - pair0;
		bool ok = all_done && vals[0] < vals[1] && vals[1] < vals[2];
		if (mftb_pair) {
			ok = ok &&
			     pair_delta >= 2u &&
			     clk.samples == 3u &&
			     atts[0] == 1u && atts[1] == 1u && atts[2] == 1u &&
			     vals[0] == 0x12345678FFFFFFFEull &&
			     vals[1] == 0x12345678FFFFFFFFull &&
			     vals[2] == 0x1234567900000000ull;
		} else {
			ok = ok &&
			     pair_delta == 0u &&
			     clk.samples == 12u &&
			     atts[0] == 2u && atts[1] == 1u && atts[2] == 1u &&
			     vals[0] == 0x1234567900000002ull &&
			     vals[1] == 0x1234567900000005ull &&
			     vals[2] == 0x1234567900000008ull;
		}
		fprintf(stderr,
		        "[JIT-TB-ROLLOVER-SELFTEST] case=contiguous-triple-rollover %s "
		        "(pair_mode=%d pair_hits=%llu samples=%u atts=%u,%u,%u vals=%016llx,%016llx,%016llx)\n",
		        ok ? "PASS" : "FAIL", mftb_pair ? 1 : 0, (unsigned long long)pair_delta,
		        clk.samples, atts[0], atts[1], atts[2],
		        (unsigned long long)vals[0], (unsigned long long)vals[1], (unsigned long long)vals[2]);
		if (!require(ok, "tb-rollover:contiguous-triple-rollover")) {
			restore();
			return false;
		}
	}

	/* 4. Multi-read monotonic sequence in generated PPC code crossing 0xFFFFFFFF -> 0x00000000. */
	{
		ppc_jit_aarch64_flush();
		const uint32_t bne_retry = (16u << 26) | (4u << 21) | (2u << 16) | ((uint32_t)(-28) & 0xfffcu);
		const uint32_t STW_R4_0_R8  = (36u << 26) | (4u << 21) | (8u << 16) | 0u;
		const uint32_t STW_R5_4_R8  = (36u << 26) | (5u << 21) | (8u << 16) | 4u;
		const uint32_t ADDI_R8_8    = (14u << 26) | (8u << 21) | (8u << 16) | 8u;
		const uint32_t ADDI_R9_M1   = (14u << 26) | (9u << 21) | (9u << 16) | 0xffffu;
		const uint32_t CMPWI_R9_0   = (11u << 26) | (9u << 16) | 0u;
		const uint32_t bne_outer    = (16u << 26) | (4u << 21) | (2u << 16) | ((uint32_t)(-52) & 0xfffcu);

		put(CODE4 + 0u,  ADDI_R7_1);
		put(CODE4 + 4u,  MFTBU_R4);
		put(CODE4 + 8u,  SEP_OP);
		put(CODE4 + 12u, MFTB_R5);
		put(CODE4 + 16u, SEP_OP);
		put(CODE4 + 20u, MFTBU_R6);
		put(CODE4 + 24u, CMPW_4_6);
		put(CODE4 + 28u, bne_retry);
		put(CODE4 + 32u, STW_R4_0_R8);
		put(CODE4 + 36u, STW_R5_4_R8);
		put(CODE4 + 40u, ADDI_R8_8);
		put(CODE4 + 44u, ADDI_R9_M1);
		put(CODE4 + 48u, CMPWI_R9_0);
		put(CODE4 + 52u, bne_outer);
		put(CODE4 + 56u, BLR);

		init_synth_tb(0x12345678u, 0xFFFFFFFCu, false, mut_non_monotonic, 6u);
		reset_regs();
		raw[PPCR_GPR(8) / 4] = OUT_BUF;
		raw[PPCR_GPR(9) / 4] = 4u;
		for (uint32_t i = 0; i < 8u; ++i)
			put(OUT_BUF + i * 4u, 0u);

		const bool finished = run_to_sentinel(CODE4);
		uint64_t seq[4] = {};
		for (uint32_t i = 0; i < 4u; ++i) {
			const uint32_t hi = get(OUT_BUF + i * 8u);
			const uint32_t lo = get(OUT_BUF + i * 8u + 4u);
			seq[i] = ((uint64_t)hi << 32) | (uint64_t)lo;
		}
		const uint32_t total_attempts = raw[PPCR_GPR(7) / 4];
		const bool mono = seq[0] < seq[1] && seq[1] < seq[2] && seq[2] < seq[3];
		const bool crossed = (seq[0] >> 32) == 0x12345678u && (seq[1] >> 32) == 0x12345679u;
		const bool exact = seq[0] == 0x12345678FFFFFFFDull &&
		                   seq[1] == 0x1234567900000003ull &&
		                   seq[2] == 0x1234567900000006ull &&
		                   seq[3] == 0x1234567900000009ull;
		const bool ok = finished && mono && crossed && exact &&
		                total_attempts == 5u && clk.samples == 15u;
		fprintf(stderr,
		        "[JIT-TB-ROLLOVER-SELFTEST] case=monotonic-sequence-across-wrap %s "
		        "(attempts=%u samples=%u seq=%016llx,%016llx,%016llx,%016llx)\n",
		        ok ? "PASS" : "FAIL", total_attempts, clk.samples,
		        (unsigned long long)seq[0], (unsigned long long)seq[1],
		        (unsigned long long)seq[2], (unsigned long long)seq[3]);
		if (!require(ok, "tb-rollover:monotonic-sequence-across-wrap")) {
			restore();
			return false;
		}
	}

	restore();
	fprintf(stderr, "[JIT-TB-ROLLOVER-SELFTEST] PASS (mftb_native=%d mftb_pair=%d)\n",
	        mftb_native ? 1 : 0, mftb_pair ? 1 : 0);
	return true;
}

#endif /* defined(SHEEPSHAVER) && defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS) */
