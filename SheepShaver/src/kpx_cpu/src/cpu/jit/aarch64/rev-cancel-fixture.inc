/* Track B3: Scalar lwz/lwzu + stw/stwu REV cancellation (NS_JIT_REV_CANCEL)
 * asset-free selftest and ri_instructions microbenchmark fixture.
 *
 * Modes:
 *   NS_TEST_JIT_REV_CANCEL=1          Run functional, codegen, MMIO decode,
 *                                     XLATE slow-exit parity, and mutant checks.
 *   NS_TEST_JIT_REV_CANCEL=bench:<N>  Run N iterations of scalar lwzu+stwu copy
 *                                     loop and report elapsed_us & ri_instructions.
 */
#include <sys/time.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/resource.h>
#endif
#include <unistd.h>

static uint32_t s_rev_cancel_fx_src_page = 0;
static uint32_t s_rev_cancel_fx_dst_page = 0;
static uint8_t *s_rev_cancel_fx_src_ptr = nullptr;
static uint32_t *s_rev_cancel_fx_msr = nullptr;
static bool s_rev_cancel_fx_dst_unserved = true;
static uint64_t s_rev_cancel_fx_dst_misses = 0;

static guest_xlate_status_t rev_cancel_fx_data(uint32_t ea, uint32_t width, bool store,
                                               uint32_t /*msr*/, uint8_t **host)
{
	(void)width;
	const uint32_t pg = ea & 0xfffff000u;
	if (!store && pg == s_rev_cancel_fx_src_page) {
		if (host) *host = s_rev_cancel_fx_src_ptr + (ea & 0xfffu);
		return GUEST_XLATE_OK;
	}
	if (store && pg == s_rev_cancel_fx_dst_page) {
		++s_rev_cancel_fx_dst_misses;
		if (s_rev_cancel_fx_dst_unserved) {
			if (s_rev_cancel_fx_msr)
				*s_rev_cancel_fx_msr &= ~0x10u;
			return GUEST_XLATE_UNSERVED;
		}
	}
	if (s_rev_cancel_fx_msr)
		*s_rev_cancel_fx_msr &= ~0x10u;
	return GUEST_XLATE_UNSERVED;
}

bool ppc_jit_aarch64_test_rev_cancel(uint8_t *ram, size_t size, powerpc_registers *regs,
                                     void (*interp_one)(void *ctx, uint32_t op, uint32_t pc),
                                     void *interp_ctx)
{
	(void)interp_one;
	(void)interp_ctx;
	const char *env = getenv("NS_TEST_JIT_REV_CANCEL");
	if (!env || !*env)
		return false;
	if (size < 0x00800000u) {
		fprintf(stderr, "[JIT-REV-CANCEL] FAIL reason=ram_too_small size=%zu\n", size);
		return false;
	}

	const uint32_t base = jit_ram_guest_base(ram);
	uint32_t *const raw = (uint32_t *)(void *)regs;

	auto put_w = [&](uint32_t ea, uint32_t w) {
		uint8_t *p = ram + (ea - base);
		p[0] = (uint8_t)(w >> 24);
		p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);
		p[3] = (uint8_t)w;
	};
	auto get_w = [&](uint32_t ea) -> uint32_t {
		const uint8_t *p = ram + (ea - base);
		return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		       ((uint32_t)p[2] << 8) | p[3];
	};

	auto D = [](uint32_t opc, uint32_t rt, uint32_t ra, int32_t simm) -> uint32_t {
		return (opc << 26) | ((rt & 31u) << 21) | ((ra & 31u) << 16) | ((uint32_t)simm & 0xffffu);
	};
	auto BC = [](uint32_t bo, uint32_t bi, int32_t bd_bytes) -> uint32_t {
		return (16u << 26) | ((bo & 31u) << 21) | ((bi & 31u) << 16) | ((uint32_t)bd_bytes & 0xfffcu);
	};
	auto B = [](int32_t rel_bytes) -> uint32_t {
		return (18u << 26) | ((uint32_t)rel_bytes & 0x03fffffcu);
	};

	auto count_rev32 = [](const uint32_t *code, size_t n_bytes) -> uint32_t {
		uint32_t n = 0;
		const size_t nw = n_bytes / 4u;
		for (size_t i = 0; i < nw; ++i) {
			if ((code[i] & 0xfffffc00u) == 0x5ac00800u)
				++n;
		}
		return n;
	};

	auto clear_tlb = [&]() {
		ns_xlate_jit_tlb_clear_meta();
		ns_xlate_jit_tlb_clear_page(base + 0x00300000u);
		ns_xlate_jit_tlb_clear_page(base + 0x00310000u);
	};

	auto seed_regs = [&]() {
		memset(raw, 0, PPCR_SPCFLAGS);
		for (uint32_t i = 0; i < 32; ++i)
			raw[PPCR_GPR(i) / 4] = 0x50000000u + i;
		raw[PPCR_MSR / 4] = 0x00000030u; /* DR=1, IR=1 */
		raw[PPCR_LR / 4] = 0xdeadbeefu;
	};

	const uint32_t old_armed = ns_xlate_armed;
	const int old_fast_hit = s_xl_fast_hit;
	const int old_cold_flush = s_xl_cold_flush;
	const int old_hot_cold = s_xl_hot_cold;
	const int old_seq_coal = s_xl_seq_coalesce;
	const bool old_mutant = s_rev_cancel_mutant_drop_slow_rev;
	auto *const old_td = ns_xlate_jit_test_data;
	/* Ensure static env latches are initialized before runtime toggles. */
	(void)ns_xl_fast_hit_enabled();
	(void)ns_xl_cold_flush_enabled();
	(void)ns_xl_hot_cold_enabled();
	(void)jit_seq_span_coalesce_enabled();
	(void)jit_rev_cancel_enabled();

	auto restore_env = [&]() {
		ns_xlate_armed = old_armed;
		s_xl_fast_hit = old_fast_hit;
		s_xl_cold_flush = old_cold_flush;
		s_xl_hot_cold = old_hot_cold;
		s_xl_seq_coalesce = old_seq_coal;
		s_rev_cancel_mutant_drop_slow_rev = old_mutant;
		ns_xlate_jit_test_data = old_td;
		clear_tlb();
	};

	/* Benchmark mode: NS_TEST_JIT_REV_CANCEL=bench:<iters> */
	if (strncmp(env, "bench:", 6) == 0) {
		const uint64_t iters = strtoull(env + 6, nullptr, 10);
		if (iters == 0) {
			fprintf(stderr, "[JIT-REV-CANCEL-BENCH] FAIL bad iters\n");
			return false;
		}
		const uint32_t CODE = base + 0x00200000u;
		const uint32_t SRC  = base + 0x00300000u;
		const uint32_t DST  = base + 0x00310000u;
		const uint32_t DONE = CODE + 0x200u;

		/* 16 scalar lwzu+stwu pairs per loop iteration (64 bytes copied/iter)
		 * over two 64-byte buffers, resetting r3/r4 at loop tail. */
		uint32_t pc_w = CODE;
		for (int k = 0; k < 16; ++k) {
			put_w(pc_w, D(33, 0, 3, 4)); pc_w += 4u; /* lwzu r0, 4(r3) */
			put_w(pc_w, D(37, 0, 4, 4)); pc_w += 4u; /* stwu r0, 4(r4) */
		}
		put_w(pc_w, D(14, 0, 0, 0)); pc_w += 4u;       /* li r0, 0 (kills r0) */
		put_w(pc_w, D(14, 3, 3, -64)); pc_w += 4u;     /* addi r3, r3, -64 */
		put_w(pc_w, D(14, 4, 4, -64)); pc_w += 4u;     /* addi r4, r4, -64 */
		const int32_t back_off = (int32_t)CODE - (int32_t)pc_w;
		put_w(pc_w, BC(16, 0, back_off)); pc_w += 4u;  /* bdnz CODE */
		put_w(pc_w, B((int32_t)(DONE - pc_w))); pc_w += 4u;

		for (uint32_t k = 0; k < 16; ++k) {
			put_w(SRC + 4u + k * 4u, 0x11220000u + k);
			put_w(DST + 4u + k * 4u, 0u);
		}
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC;
		raw[PPCR_GPR(4) / 4] = DST;
		raw[PPCR_CTR / 4] = (uint32_t)iters;
		raw[PPCR_PC / 4] = CODE;

		ns_xlate_armed = 0u;
		ppc_jit_aarch64_flush();
		const uint64_t pairs0 = s_rev_cancel_pairs;
		ppc_jit_block blk = {};
		if (!ppc_jit_aarch64_compile(CODE, ram, size, &blk) || !blk.code) {
			fprintf(stderr, "[JIT-REV-CANCEL-BENCH] FAIL compile\n");
			restore_env();
			return false;
		}
		const uint64_t pairs_compiled = s_rev_cancel_pairs - pairs0;
		const uint32_t revs = count_rev32(blk.code, blk.code_size);

		/* Warm cache with 1 iteration, then measure N iterations. */
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
		for (uint32_t k = 0; k < 16; ++k) {
			if (get_w(DST + 4u + k * 4u) != 0x11220000u + k) {
				fprintf(stderr, "[JIT-REV-CANCEL-BENCH] FAIL verify k=%u got=%08x\n",
				        k, get_w(DST + 4u + k * 4u));
				restore_env();
				return false;
			}
		}

		uint64_t ri0 = 0, ri1 = 0;
		int ri_valid = 0;
		struct timeval tv0 {}, tv1 {};
		gettimeofday(&tv0, nullptr);
#ifdef __APPLE__
		struct rusage_info_v4 ru0 {}, ru1 {};
		if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ru0) == 0) {
			ri0 = ru0.ri_instructions;
			ri_valid = 1;
		}
#endif
		raw[PPCR_GPR(3) / 4] = SRC;
		raw[PPCR_GPR(4) / 4] = DST;
		raw[PPCR_CTR / 4] = (uint32_t)iters;
		raw[PPCR_PC / 4] = CODE;
		uint32_t bpc = CODE;
		while (bpc != DONE) {
			ppc_jit_block nb = {};
			if (!ppc_jit_aarch64_compile(bpc, ram, size, &nb) || !nb.code) {
				restore_env();
				return false;
			}
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)nb.code, regs);
			bpc = raw[PPCR_PC / 4];
		}
#ifdef __APPLE__
		if (ri_valid && proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ru1) == 0) {
			ri1 = ru1.ri_instructions;
		} else {
			ri_valid = 0;
		}
#endif
		gettimeofday(&tv1, nullptr);
		const uint64_t us = (uint64_t)(tv1.tv_sec - tv0.tv_sec) * 1000000ULL +
		                    (uint64_t)(tv1.tv_usec - tv0.tv_usec);
		const uint64_t ri_delta = ri_valid ? (ri1 - ri0) : 0ULL;
		fprintf(stderr,
		        "[JIT-REV-CANCEL-BENCH] rev_cancel=%d iters=%llu pairs=%llu elapsed_us=%llu "
		        "retired_insns=%llu ri_valid=%d code_bytes=%zu revs=%u\n",
		        jit_rev_cancel_enabled() ? 1 : 0,
		        (unsigned long long)iters,
		        (unsigned long long)pairs_compiled,
		        (unsigned long long)us,
		        (unsigned long long)ri_delta,
		        ri_valid, blk.code_size, revs);
		restore_env();
		return true;
	}

	const char *mut_env = getenv("NS_TEST_JIT_REV_CANCEL_MUTANT");
	if (mut_env && strcmp(mut_env, "drop_slow_rev") == 0)
		s_rev_cancel_mutant_drop_slow_rev = true;

	const bool rev_cancel_on = jit_rev_cancel_enabled();
	const uint32_t CODE = base + 0x00200000u;
	const uint32_t SRC_PG = base + 0x00300000u;
	const uint32_t DST_PG = base + 0x00310000u;
	const uint32_t DONE = CODE + 0x200u;

	int n_pass = 0, n_fail = 0;
	auto record = [&](const char *name, bool ok, const char *detail) {
		if (ok) {
			++n_pass;
			fprintf(stderr, "[JIT-REV-CANCEL] case=%s PASS (%s)\n", name, detail);
		} else {
			++n_fail;
			fprintf(stderr, "[JIT-REV-CANCEL] case=%s FAIL (%s)\n", name, detail);
		}
	};

	auto run_block_chain = [&](uint32_t start_pc, bool xlate, int max_blocks) -> bool {
		uint32_t cur = start_pc;
		for (int s = 0; s < max_blocks && cur != DONE; ++s) {
			ppc_jit_block blk = {};
			if (xlate)
				ppc_jit_aarch64_xlate_prepare(cur, (cur & 0xfffff000u) | 1u,
				                              ram + ((cur & 0xfffff000u) - base));
			const bool ok = ppc_jit_aarch64_compile(cur, ram, size, &blk) && blk.code;
			if (xlate)
				ppc_jit_aarch64_xlate_done(cur, (cur & 0xfffff000u) | 1u);
			if (!ok) return false;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
			cur = raw[PPCR_PC / 4];
		}
		return cur == DONE;
	};

	/* Case 1: two-base lwz+stw dead-rT chain + rollback toggle check */
	{
		uint32_t p = CODE;
		put_w(p, D(32, 0, 3, 0)); p += 4u;  /* lwz r0, 0(r3) */
		put_w(p, D(36, 0, 4, 0)); p += 4u;  /* stw r0, 0(r4) */
		put_w(p, D(32, 0, 3, 4)); p += 4u;  /* lwz r0, 4(r3) */
		put_w(p, D(36, 0, 4, 4)); p += 4u;  /* stw r0, 4(r4) */
		put_w(p, D(14, 0, 0, 0x1234)); p += 4u; /* li r0, 0x1234 */
		put_w(p, B((int32_t)(DONE - p)));

		put_w(SRC_PG + 0u, 0xdeadbeefu);
		put_w(SRC_PG + 4u, 0xcafebabeu);
		put_w(DST_PG + 0u, 0u);
		put_w(DST_PG + 4u, 0u);
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_PC / 4] = CODE;

		ns_xlate_armed = 0u;
		ppc_jit_aarch64_flush();
		const uint64_t p0 = s_rev_cancel_pairs;
		ppc_jit_block blk = {};
		const bool comp = ppc_jit_aarch64_compile(CODE, ram, size, &blk) && blk.code;
		const uint64_t dp = s_rev_cancel_pairs - p0;
		const uint32_t revs = comp ? count_rev32(blk.code, blk.code_size) : 99u;
		if (comp) ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
		const bool mem_ok = get_w(DST_PG + 0u) == 0xdeadbeefu &&
		                    get_w(DST_PG + 4u) == 0xcafebabeu &&
		                    raw[PPCR_GPR(0) / 4] == 0x1234u &&
		                    raw[PPCR_PC / 4] == DONE;
		const bool opt_ok = rev_cancel_on ? (dp == 2 && revs == 0) : (dp == 0 && revs >= 4);
		char msg[128];
		snprintf(msg, sizeof(msg), "pairs=%llu revs=%u mem=%d", (unsigned long long)dp, revs, (int)mem_ok);
		record("two_base_lwz_stw_dead", comp && mem_ok && opt_ok, msg);
	}

	/* Shrink the next admission budget only after a real optimized pair.
	 * Ordinary lookahead reserves headroom, so padding alone cannot reliably
	 * place the complete split before the planned overwrite. */
	if (rev_cancel_on && s_jit_complete_split_blocks == 1) {
		put_w(CODE, D(32, 5, 3, 0));
		put_w(CODE + 4, D(36, 5, 4, 0));
		put_w(CODE + 8, D(14, 5, 0, 0));
		put_w(CODE + 12, B((int32_t)(DONE - CODE - 12)));
		put_w(SRC_PG, 0x12345678u);
		put_w(DST_PG, 0u);
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_PC / 4] = CODE;
		ppc_jit_aarch64_flush();
		const uint64_t before = s_rev_cancel_pairs;
		ppc_jit_block blk = {};
		s_rev_cancel_test_split = true;
		const bool ok = ppc_jit_aarch64_compile(CODE, ram, size, &blk) && blk.code && blk.complete;
		s_rev_cancel_test_split = false;
		if (ok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
		char msg[96];
		snprintf(msg, sizeof(msg), "r5=%08x pc=%08x", raw[PPCR_GPR(5) / 4], raw[PPCR_PC / 4]);
		record("complete_byte_split", ok && s_rev_cancel_pairs == before + 1 &&
		       raw[PPCR_PC / 4] == CODE + 8 && raw[PPCR_GPR(5) / 4] == 0x12345678u &&
		       get_w(DST_PG) == 0x12345678u, msg);
	}

	/* Case 2: two-base lwzu+stwu with intervening nop & addi before next lwzu kill */
	{
		uint32_t p = CODE;
		put_w(p, D(33, 5, 3, 4)); p += 4u;      /* lwzu r5, 4(r3) */
		put_w(p, D(37, 5, 4, 4)); p += 4u;      /* stwu r5, 4(r4) */
		put_w(p, 0x60000000u); p += 4u;         /* nop */
		put_w(p, D(14, 6, 6, 1)); p += 4u;      /* addi r6, r6, 1 */
		put_w(p, D(33, 5, 3, 4)); p += 4u;      /* lwzu r5, 4(r3) */
		put_w(p, D(37, 5, 4, 4)); p += 4u;      /* stwu r5, 4(r4) */
		put_w(p, D(14, 5, 7, 9)); p += 4u;      /* addi r5, r7, 9 */
		put_w(p, B((int32_t)(DONE - p)));

		put_w(SRC_PG + 4u, 0x12345678u);
		put_w(SRC_PG + 8u, 0x9abcdef0u);
		put_w(DST_PG + 4u, 0u);
		put_w(DST_PG + 8u, 0u);
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_GPR(6) / 4] = 41u;
		raw[PPCR_GPR(7) / 4] = 100u;
		raw[PPCR_PC / 4] = CODE;

		ns_xlate_armed = 0u;
		ppc_jit_aarch64_flush();
		const uint64_t p0 = s_rev_cancel_pairs;
		ppc_jit_block blk = {};
		const bool comp = ppc_jit_aarch64_compile(CODE, ram, size, &blk) && blk.code;
		const uint64_t dp = s_rev_cancel_pairs - p0;
		const uint32_t revs = comp ? count_rev32(blk.code, blk.code_size) : 99u;
		if (comp) ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
		const bool ok = comp && get_w(DST_PG + 4u) == 0x12345678u &&
		                get_w(DST_PG + 8u) == 0x9abcdef0u &&
		                raw[PPCR_GPR(3) / 4] == SRC_PG + 8u &&
		                raw[PPCR_GPR(4) / 4] == DST_PG + 8u &&
		                raw[PPCR_GPR(6) / 4] == 42u &&
		                raw[PPCR_GPR(5) / 4] == 109u &&
		                raw[PPCR_PC / 4] == DONE &&
		                (rev_cancel_on ? (dp == 2 && revs == 0) : (dp == 0 && revs >= 4));
		char msg[128];
		snprintf(msg, sizeof(msg), "pairs=%llu revs=%u r3=%08x r4=%08x r5=%u",
		         (unsigned long long)dp, revs, raw[PPCR_GPR(3)/4], raw[PPCR_GPR(4)/4], raw[PPCR_GPR(5)/4]);
		record("two_base_lwzu_stwu_alu_gap", ok, msg);
	}

	/* Case 3: same base (rSrc == rDst) both under seq_coalesce XLATE=1 and XLATE=0 */
	for (int xl = 0; xl <= 1; ++xl) {
		uint32_t p = CODE;
		put_w(p, D(32, 0, 3, 0)); p += 4u;  /* lwz r0, 0(r3) */
		put_w(p, D(36, 0, 3, 16)); p += 4u; /* stw r0, 16(r3) */
		put_w(p, D(32, 0, 3, 4)); p += 4u;  /* lwz r0, 4(r3) */
		put_w(p, D(36, 0, 3, 20)); p += 4u; /* stw r0, 20(r3) */
		put_w(p, D(14, 0, 0, 0)); p += 4u;  /* li r0, 0 */
		put_w(p, B((int32_t)(DONE - p)));

		put_w(SRC_PG + 0u, 0xfeedfaceu);
		put_w(SRC_PG + 4u, 0x89abcdefu);
		put_w(SRC_PG + 16u, 0u);
		put_w(SRC_PG + 20u, 0u);
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_PC / 4] = CODE;

		clear_tlb();
		ns_xlate_armed = xl ? 1u : 0u;
		s_xl_fast_hit = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		s_xl_seq_coalesce = 1;
		s_rev_cancel_fx_src_page = SRC_PG;
		s_rev_cancel_fx_src_ptr = ram + (SRC_PG - base);
		ns_xlate_jit_test_data = xl ? rev_cancel_fx_data : nullptr;
		if (xl) {
			ns_xlate_jit_tlb_put(0u, SRC_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
			ns_xlate_jit_tlb_put(1u, SRC_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
		}

		ppc_jit_aarch64_flush();
		const uint64_t sp0 = s_rev_cancel_seq_pairs;
		const uint64_t p0 = s_rev_cancel_pairs;
		ppc_jit_block blk = {};
		if (xl)
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, ram + (CODE - base));
		const bool comp = ppc_jit_aarch64_compile(CODE, ram, size, &blk) && blk.code;
		if (xl)
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
		const uint64_t dsp = s_rev_cancel_seq_pairs - sp0;
		const uint64_t dp = s_rev_cancel_pairs - p0;
		if (comp) ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
		const bool ok = comp && get_w(SRC_PG + 16u) == 0xfeedfaceu &&
		                get_w(SRC_PG + 20u) == 0x89abcdefu &&
		                raw[PPCR_GPR(0) / 4] == 0u &&
		                raw[PPCR_PC / 4] == DONE &&
		                (rev_cancel_on ? (xl ? (dsp >= 1) : (dp == 2)) : (dsp == 0 && dp == 0));
		char msg[128];
		snprintf(msg, sizeof(msg), "xl=%d pairs=%llu seq_pairs=%llu",
		         xl, (unsigned long long)dp, (unsigned long long)dsp);
		record(xl ? "same_base_xl_seq_coalesce" : "same_base_flat", ok, msg);
	}

	/* Case 4: live-rT refusals (read after stw, self-read addi rT,rT,1, exit live,
	 * rDst==rT, cross-page k_def, SelfLoopPlan forward branch/merge) */
	{
		ns_xlate_armed = 0u;
		ns_xlate_jit_test_data = nullptr;

		/* 4a: read after stw */
		uint32_t p = CODE;
		put_w(p, D(32, 0, 3, 0)); p += 4u;  /* lwz r0, 0(r3) */
		put_w(p, D(36, 0, 4, 0)); p += 4u;  /* stw r0, 0(r4) */
		put_w(p, D(14, 5, 0, 1)); p += 4u;  /* addi r5, r0, 1 -> reads r0 (r0 != 0? wait: addi reads rA!=0! use r8!) */
		/* Use r8 so addi reads r8! */
		p = CODE;
		put_w(p, D(32, 8, 3, 0)); p += 4u;  /* lwz r8, 0(r3) */
		put_w(p, D(36, 8, 4, 0)); p += 4u;  /* stw r8, 0(r4) */
		put_w(p, D(14, 5, 8, 1)); p += 4u;  /* addi r5, r8, 1 */
		put_w(p, D(14, 8, 0, 0)); p += 4u;  /* li r8, 0 */
		put_w(p, B((int32_t)(DONE - p)));

		put_w(SRC_PG, 0x01020304u);
		put_w(DST_PG, 0u);
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_PC / 4] = CODE;
		ppc_jit_aarch64_flush();
		const uint64_t p0 = s_rev_cancel_pairs;
		const bool ok4a = run_block_chain(CODE, false, 4) &&
		                  (s_rev_cancel_pairs == p0) &&
		                  get_w(DST_PG) == 0x01020304u &&
		                  raw[PPCR_GPR(5) / 4] == 0x01020305u &&
		                  raw[PPCR_GPR(8) / 4] == 0u;
		record("refuse_live_read_after_stw", ok4a, "pairs unchanged and r5=mem+1");

		/* 4b: self-reading def (addi r8, r8, 1) must NOT count as kill */
		p = CODE;
		put_w(p, D(32, 8, 3, 0)); p += 4u;  /* lwz r8, 0(r3) */
		put_w(p, D(36, 8, 4, 0)); p += 4u;  /* stw r8, 0(r4) */
		put_w(p, D(14, 8, 8, 2)); p += 4u;  /* addi r8, r8, 2 */
		put_w(p, B((int32_t)(DONE - p)));
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_PC / 4] = CODE;
		ppc_jit_aarch64_flush();
		const uint64_t p4b = s_rev_cancel_pairs;
		const bool ok4b = run_block_chain(CODE, false, 4) &&
		                  (s_rev_cancel_pairs == p4b) &&
		                  raw[PPCR_GPR(8) / 4] == 0x01020306u;
		record("refuse_self_reading_def", ok4b, "addi r8,r8,2 refused");

		/* 4c: live at block exit */
		p = CODE;
		put_w(p, D(32, 8, 3, 0)); p += 4u;  /* lwz r8, 0(r3) */
		put_w(p, D(36, 8, 4, 0)); p += 4u;  /* stw r8, 0(r4) */
		put_w(p, B((int32_t)(DONE - p)));
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_PC / 4] = CODE;
		ppc_jit_aarch64_flush();
		const uint64_t p4c = s_rev_cancel_pairs;
		const bool ok4c = run_block_chain(CODE, false, 4) &&
		                  (s_rev_cancel_pairs == p4c) &&
		                  raw[PPCR_GPR(8) / 4] == 0x01020304u;
		record("refuse_live_at_exit", ok4c, "branch boundary stops scan");

		/* 4d: rT == rDst (stw r8, 0(r8)) must refuse */
		p = CODE;
		put_w(p, D(32, 8, 3, 0)); p += 4u;  /* lwz r8, 0(r3) -> loads DST_PG */
		put_w(p, D(36, 8, 8, 0)); p += 4u;  /* stw r8, 0(r8) */
		put_w(p, D(14, 8, 0, 0)); p += 4u;  /* li r8, 0 */
		put_w(p, B((int32_t)(DONE - p)));
		put_w(SRC_PG, DST_PG);
		put_w(DST_PG, 0u);
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_PC / 4] = CODE;
		ppc_jit_aarch64_flush();
		const uint64_t p4d = s_rev_cancel_pairs;
		const bool ok4d = run_block_chain(CODE, false, 4) &&
		                  (s_rev_cancel_pairs == p4d) &&
		                  get_w(DST_PG) == DST_PG &&
		                  raw[PPCR_GPR(8) / 4] == 0u;
		record("refuse_rt_eq_rdst", ok4d, "rDst==rT uses architectural address");

		/* 4e: XLATE page-straddle k_def (lwz at 0xff8, stw at 0xffc, li on next page 0x1000) */
		const uint32_t PG_END = CODE + 0x0ff8u;
		put_w(PG_END + 0u, D(32, 8, 3, 0));
		put_w(PG_END + 4u, D(36, 8, 4, 0));
		put_w(PG_END + 8u, D(14, 8, 0, 0));
		put_w(PG_END + 12u, B((int32_t)(DONE - (PG_END + 12u))));
		put_w(SRC_PG, 0x55667788u);
		put_w(DST_PG, 0u);
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_PC / 4] = PG_END;
		clear_tlb();
		ns_xlate_armed = 1u;
		s_xl_fast_hit = 1;
		s_rev_cancel_fx_src_page = SRC_PG;
		s_rev_cancel_fx_src_ptr = ram + (SRC_PG - base);
		ns_xlate_jit_test_data = rev_cancel_fx_data;
		ns_xlate_jit_tlb_put(0u, SRC_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
		ns_xlate_jit_tlb_put(1u, DST_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
		ppc_jit_aarch64_flush();
		const uint64_t p4e = s_rev_cancel_pairs;
		ppc_jit_block blk4e = {};
		ppc_jit_aarch64_xlate_prepare(PG_END, (PG_END & 0xfffff000u) | 1u,
		                              ram + ((PG_END & 0xfffff000u) - base));
		const bool c4e = ppc_jit_aarch64_compile(PG_END, ram, size, &blk4e) && blk4e.code;
		ppc_jit_aarch64_xlate_done(PG_END, (PG_END & 0xfffff000u) | 1u);
		if (c4e) ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk4e.code, regs);
		const bool ok4e = c4e && (s_rev_cancel_pairs == p4e) &&
		                  get_w(DST_PG) == 0x55667788u &&
		                  raw[PPCR_GPR(8) / 4] == 0x55667788u &&
		                  raw[PPCR_PC / 4] == PG_END + 8u;
		record("refuse_xlate_page_split_kdef", ok4e, "next-page kill refused cleanly");

		/* 4f: SelfLoopPlan forward branch/merge refusal */
		const uint32_t SL_PC = CODE + 0x100u;
		put_w(SL_PC + 0x00u, D(11, 0, 9, 0));      /* cmpwi r9, 0 */
		put_w(SL_PC + 0x04u, BC(12, 2, 16));       /* beq +16 -> SL_PC+0x14 (fwd merge) */
		put_w(SL_PC + 0x08u, D(32, 8, 3, 0));      /* lwz r8, 0(r3) */
		put_w(SL_PC + 0x0cu, D(36, 8, 4, 0));      /* stw r8, 0(r4) */
		put_w(SL_PC + 0x10u, D(14, 9, 9, 0));      /* nop/addi before merge */
		/* Merge point at SL_PC+0x14 overwrites r8, but fwd branch at +0x04 skips lwz+stw! */
		put_w(SL_PC + 0x14u, D(14, 8, 0, 0x77));   /* li r8, 0x77 (at fwd merge target) */
		put_w(SL_PC + 0x18u, D(14, 9, 9, -1));     /* addi r9, r9, -1 */
		put_w(SL_PC + 0x1cu, BC(16, 0, -0x1cu));   /* bdnz SL_PC */
		put_w(SL_PC + 0x20u, B((int32_t)(DONE - (SL_PC + 0x20u))));
		SelfLoopPlan sl = {};
		const bool sl_prescanned = jit_self_loop_prescan(SL_PC, 64, ram, size, false, false, 0, sl);
		ns_xlate_armed = 0u;
		ns_xlate_jit_test_data = nullptr;
		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_GPR(9) / 4] = 1u;
		raw[PPCR_CTR / 4] = 2u;
		raw[PPCR_PC / 4] = SL_PC;
		ppc_jit_aarch64_flush();
		const uint64_t p4f = s_rev_cancel_pairs;
		const bool ok4f = run_block_chain(SL_PC, false, 4) &&
		                  (!sl_prescanned || s_rev_cancel_pairs == p4f) &&
		                  raw[PPCR_GPR(8) / 4] == 0x77u;
		char msg4f[96];
		snprintf(msg4f, sizeof(msg4f), "sl_active=%d sl_fwd=%d pairs=%llu",
		         (int)sl.active, sl.n_fwd, (unsigned long long)(s_rev_cancel_pairs - p4f));
		record("refuse_self_loop_fwd_merge", ok4f, msg4f);
	}

	/* Case 5: a64_mmio_decode verification on raw LDR and raw STR emitted by rev_cancel */
	{
		uint32_t p = CODE;
		put_w(p, D(32, 5, 3, 0)); p += 4u;  /* lwz r5, 0(r3) */
		put_w(p, D(36, 5, 4, 0)); p += 4u;  /* stw r5, 0(r4) */
		put_w(p, D(14, 5, 0, 0)); p += 4u;  /* li r5, 0 */
		put_w(p, B((int32_t)(DONE - p)));

		clear_tlb();
		ns_xlate_armed = 1u;
		s_xl_fast_hit = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		s_xl_seq_coalesce = 1;
		seed_regs();
		ppc_jit_aarch64_flush();
		ppc_jit_block blk = {};
		ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, ram + (CODE - base));
		const bool comp = ppc_jit_aarch64_compile(CODE, ram, size, &blk) && blk.code;
		ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);

		int ldr_idx = -1, str_idx = -1;
		if (comp) {
			const size_t nw = blk.code_size / 4u;
			for (size_t wi = 0; wi < nw; ++wi) {
				const uint32_t ins = blk.code[wi];
				/* LDR Wd, [X10, W0, UXTW] = 0xb8604940..0xb860495f */
				if (ldr_idx < 0 && (ins & 0xffffffe0u) == 0xb8604940u)
					ldr_idx = (int)wi;
				/* STR Ws, [X10, W0, UXTW] = 0xb8204940..0xb820495f */
				if (ldr_idx >= 0 && str_idx < 0 && (ins & 0xffffffe0u) == 0xb8204940u)
					str_idx = (int)wi;
			}
		}
		A64MemAccess acc_ld = {}, acc_st = {};
		int ref_ld = MMIO_PATCH_REFUSED_NONE, ref_st = MMIO_PATCH_REFUSED_NONE;
		int mode_ld = MMIO_PATCH_MODE_NONE, mode_st = MMIO_PATCH_MODE_NONE;
		const bool dec_ld = (ldr_idx >= 0 && (size_t)ldr_idx + 1u < blk.code_size / 4u) &&
		                    A64DecodeMMIOAccess(blk.code[ldr_idx], &acc_ld);
		const bool dec_st = (str_idx >= 0 && (size_t)str_idx + 1u < blk.code_size / 4u) &&
		                    A64DecodeMMIOAccess(blk.code[str_idx], &acc_st);
		if (dec_ld)
			mode_ld = A64MMIOPatchModeFor(&acc_ld, blk.code[ldr_idx + 1], true, &ref_ld);
		if (dec_st)
			mode_st = A64MMIOPatchModeFor(&acc_st, blk.code[str_idx + 1], true, &ref_st);
		const bool ok = comp && dec_ld && dec_st &&
		                acc_ld.is_load && acc_ld.size_log2 == 2 &&
		                !acc_st.is_load && acc_st.size_log2 == 2 &&
		                mode_st == MMIO_PATCH_MODE_SINGLE && ref_st == MMIO_PATCH_REFUSED_NONE &&
		                ref_ld == MMIO_PATCH_REFUSED_NONE &&
		                (rev_cancel_on ? (mode_ld == MMIO_PATCH_MODE_RAW_LOAD)
		                               : (mode_ld == MMIO_PATCH_MODE_NOP_SWAP));
		char msg[128];
		snprintf(msg, sizeof(msg), "ldr_mode=%d str_mode=%d", mode_ld, mode_st);
		record("a64_mmio_decode_compat", ok, msg);
	}

	/* Case 6 (CRITICAL): XLATE slow-exit parity for lwz+stw & lwzu+stwu across
	 * (fast_hit, cold_flush, hot_cold) modes — MUST FAIL when drop_slow_rev mutant is armed! */
	for (int is_upd = 0; is_upd <= 1; ++is_upd) {
		const int cfgs[4][3] = {
			{1, 1, 1}, /* fast_hit=1, cold_flush=1, hot_cold=1 (default) */
			{1, 0, 1}, /* fast_hit=1, cold_flush=0, hot_cold=1 (hot flush before stw) */
			{1, 1, 0}, /* fast_hit=1, cold_flush=1, hot_cold=0 (inline cold stub) */
			{0, 1, 1}, /* fast_hit=0, cold_flush=1, hot_cold=1 (emit_xlate_overlay) */
		};
		for (int ci = 0; ci < 4; ++ci) {
			const int fh = cfgs[ci][0];
			const int cf = cfgs[ci][1];
			const int hc = cfgs[ci][2];

			uint32_t p = CODE;
			put_w(p, D(is_upd ? 33u : 32u, 5, 3, is_upd ? 4 : 0)); p += 4u; /* lwz/lwzu r5, d(r3) */
			put_w(p, D(is_upd ? 37u : 36u, 5, 4, is_upd ? 4 : 0)); p += 4u; /* stw/stwu r5, d(r4) */
			put_w(p, D(14, 5, 0, 0x0bad)); p += 4u;                         /* li r5, 0x0bad (kills r5) */
			put_w(p, B((int32_t)(DONE - p)));

			const uint32_t magic = is_upd ? 0x13579bdfu : 0x2468ace1u;
			const uint32_t src_off = is_upd ? 4u : 0u;
			const uint32_t dst_off = is_upd ? 4u : 0u;
			put_w(SRC_PG + src_off, magic);
			put_w(DST_PG + dst_off, 0u);
			seed_regs();
			raw[PPCR_GPR(3) / 4] = SRC_PG;
			raw[PPCR_GPR(4) / 4] = DST_PG;
			raw[PPCR_PC / 4] = CODE;

			clear_tlb();
			ns_xlate_armed = 1u;
			s_xl_fast_hit = fh;
			s_xl_cold_flush = cf;
			s_xl_hot_cold = hc;
			s_xl_seq_coalesce = 1;
			s_rev_cancel_fx_src_page = SRC_PG;
			s_rev_cancel_fx_dst_page = DST_PG;
			s_rev_cancel_fx_src_ptr = ram + (SRC_PG - base);
			s_rev_cancel_fx_msr = &raw[PPCR_MSR / 4];
			s_rev_cancel_fx_dst_unserved = true;
			s_rev_cancel_fx_dst_misses = 0;
			ns_xlate_jit_test_data = rev_cancel_fx_data;
			/* Warm ONLY SRC_PG so lwz/lwzu takes fast path (raw load) and
			 * stw/stwu misses to slow exit! */
			ns_xlate_jit_tlb_put(0u, SRC_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));

			ppc_jit_aarch64_flush();
			const uint64_t p0 = s_rev_cancel_pairs;
			ppc_jit_block blk = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, ram + (CODE - base));
			const bool comp = ppc_jit_aarch64_compile(CODE, ram, size, &blk) && blk.code;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			if (comp)
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);

			/* On stw/stwu XLATE slow exit, execution stopped at CODE+8 (before li r5, 0x0bad),
			 * having executed stw/stwu in ppc_jit_interp_one. Verify architectural r5, dst,
			 * updated r3/r4, and PC == CODE+8! */
			const bool slow_hit = (s_rev_cancel_fx_dst_misses == 1);
			const bool pc_ok = (raw[PPCR_PC / 4] == CODE + 8u);
			const bool gpr5_ok = (raw[PPCR_GPR(5) / 4] == magic);
			const bool dst_ok = (get_w(DST_PG + dst_off) == magic);
			const bool upd_ok = is_upd
				? (raw[PPCR_GPR(3) / 4] == SRC_PG + 4u && raw[PPCR_GPR(4) / 4] == DST_PG + 4u)
				: (raw[PPCR_GPR(3) / 4] == SRC_PG && raw[PPCR_GPR(4) / 4] == DST_PG);
			const bool pair_ok = !rev_cancel_on
				? (s_rev_cancel_pairs - p0 == 0)
				: (cf == 0 ? (s_rev_cancel_pairs - p0 == 0) : (s_rev_cancel_pairs - p0 == 1));
			const bool ok = comp && slow_hit && pc_ok && gpr5_ok && dst_ok && upd_ok && pair_ok;

			char cname[64], msg[160];
			snprintf(cname, sizeof(cname), "xl_slow_exit_%s_fh%d_cf%d_hc%d",
			         is_upd ? "stwu" : "stw", fh, cf, hc);
			snprintf(msg, sizeof(msg),
			         "misses=%llu pc=%08x r5=%08x(exp=%08x) mem=%08x upd=%d pairs=%llu",
			         (unsigned long long)s_rev_cancel_fx_dst_misses,
			         raw[PPCR_PC / 4], raw[PPCR_GPR(5) / 4], magic,
			         get_w(DST_PG + dst_off), (int)upd_ok,
			         (unsigned long long)(s_rev_cancel_pairs - p0));
			record(cname, ok, msg);
		}
	}

	/* Case 7 (Red-Team Defect #1): Terminal k_def load DSI regression tests.
	 * Scenario: lwz r5, 0(r3) (mapped RAM) + stw r5, 0(r4) (mapped RAM, fast hit)
	 * -> optional PASS ops -> lwz r5, 0(r6) (unserved page -> XLATE slow exit).
	 * Because the standalone fixture's interpreter clears MSR[DR] and succeeds on
	 * ordinary RAM loads (overwriting r5 with FAULT_PG), we verify BOTH:
	 *   (a) runtime execution reaches k_def via XLATE miss with dst==magic, and
	 *   (b) k_def's compiled cold slow-exit emits the exact reload+REV+store
	 *       fixup (LDR W2,[X20,#PPCR_GPR(5)]; REV W2,W2; STR W2,[X20,#PPCR_GPR(5)])
	 *       immediately before MSR NZCV,X9 (0xd51b4209), ensuring a real DSI
	 *       (0x300) observes architectural BE 0x11223344 rather than LE 0x44332211.
	 * For variant 0 (resident dirty r5), also verify a prior STR W(h5),[X20,#20]
	 * flushes r5 before the LDR/REV/STR fixup. */
	{
		const uint32_t FAULT_PG = base + 0x00320000u;
		const uint32_t magic = 0x11223344u;
		const uint32_t ldr_w2_r5 = 0xb9400282u | (((uint32_t)PPCR_GPR(5) / 4u) << 10);
		const uint32_t rev_w2_w2 = 0x5ac00842u;
		const uint32_t str_w2_r5 = 0xb9000282u | (((uint32_t)PPCR_GPR(5) / 4u) << 10);
		const uint32_t msr_nzcv_x9 = 0xd51b4209u;
		for (int variant = 0; variant < 3; ++variant) {
			uint32_t p = CODE;
			put_w(p, D(32, 5, 3, 0)); p += 4u; /* lwz r5, 0(r3) (Pair 1 load) */
			put_w(p, D(36, 5, 4, 0)); p += 4u; /* stw r5, 0(r4) (Pair 1 store, fast hit!) */
			if (variant == 1) {
				/* Evict r5 from 8-slot RA using 4 PASS ops touching r14..r21. */
				put_w(p, D(14, 14, 15, 1)); p += 4u; /* addi r14, r15, 1 */
				put_w(p, D(14, 16, 17, 2)); p += 4u; /* addi r16, r17, 2 */
				put_w(p, D(14, 18, 19, 3)); p += 4u; /* addi r18, r19, 3 */
				put_w(p, D(14, 20, 21, 4)); p += 4u; /* addi r20, r21, 4 */
			}
			const uint32_t kdef_pc = p;
			put_w(p, D(32, 5, 6, 0)); p += 4u; /* lwz r5, 0(r6) (k_def -> XLATE miss!) */
			if (variant == 2) {
				/* Variant 2: k_def is itself the start of Pair 2! */
				put_w(p, D(36, 5, 4, 4)); p += 4u; /* stw r5, 4(r4) */
			}
			put_w(p, D(14, 5, 0, 0x0bad)); p += 4u; /* li r5, 0x0bad (kills Pair 2) */
			put_w(p, B((int32_t)(DONE - p)));

			put_w(SRC_PG + 0u, magic);
			put_w(DST_PG + 0u, 0u);
			put_w(DST_PG + 4u, 0u);
			put_w(FAULT_PG + 0u, 0xdead0001u);
			seed_regs();
			raw[PPCR_GPR(3) / 4] = SRC_PG;
			raw[PPCR_GPR(4) / 4] = DST_PG;
			raw[PPCR_GPR(6) / 4] = FAULT_PG;
			raw[PPCR_PC / 4] = CODE;

			clear_tlb();
			ns_xlate_jit_tlb_clear_page(FAULT_PG);
			ns_xlate_armed = 1u;
			s_xl_fast_hit = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;
			s_xl_seq_coalesce = 1;
			s_rev_cancel_fx_src_page = SRC_PG;
			s_rev_cancel_fx_dst_page = DST_PG;
			s_rev_cancel_fx_src_ptr = ram + (SRC_PG - base);
			s_rev_cancel_fx_msr = &raw[PPCR_MSR / 4];
			s_rev_cancel_fx_dst_unserved = true;
			s_rev_cancel_fx_dst_misses = 0;
			ns_xlate_jit_test_data = rev_cancel_fx_data;
			/* Warm BOTH SRC_PG and DST_PG so Pair 1 hits fast-path on both ops,
			 * leaving FAULT_PG unmapped so k_def takes the XLATE slow exit! */
			ns_xlate_jit_tlb_put(0u, SRC_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
			ns_xlate_jit_tlb_put(1u, DST_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));

			ppc_jit_aarch64_flush();
			const uint64_t p0 = s_rev_cancel_pairs;
			ppc_jit_block blk = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, ram + (CODE - base));
			const bool comp = ppc_jit_aarch64_compile(CODE, ram, size, &blk) && blk.code;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);

			bool has_rev_fix = false;
			bool has_prior_r5_flush = false;
			if (comp) {
				const size_t nw = blk.code_size / 4u;
				for (size_t wi = 0; wi + 3u < nw; ++wi) {
					if (blk.code[wi] == ldr_w2_r5 &&
					    blk.code[wi + 1u] == rev_w2_w2 &&
					    blk.code[wi + 2u] == str_w2_r5 &&
					    blk.code[wi + 3u] == msr_nzcv_x9) {
						has_rev_fix = true;
						/* Scan a few preceding instructions for STR Wd, [X20, #PPCR_GPR(5)] (dirty flush). */
						for (size_t bj = 1u; bj <= 10u && bj <= wi; ++bj) {
							const uint32_t ins = blk.code[wi - bj];
							if ((ins & 0xffffffe0u) == (0xb9000280u | (((uint32_t)PPCR_GPR(5) / 4u) << 10))) {
								has_prior_r5_flush = true;
								break;
							}
						}
						break;
					}
				}
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
			}

			const bool pc_ok = (raw[PPCR_PC / 4] == kdef_pc + 4u);
			const bool dst_ok = (get_w(DST_PG + 0u) == magic);
			const bool dr_cleared = ((raw[PPCR_MSR / 4] & 0x10u) == 0u);
			const bool gpr5_loaded = (raw[PPCR_GPR(5) / 4] == 0xdead0001u);
			const bool fix_ok = rev_cancel_on ? has_rev_fix : !has_rev_fix;
			const bool flush_ok = (!rev_cancel_on || variant == 1) ? true : has_prior_r5_flush;
			const bool pair_ok = !rev_cancel_on
				? (s_rev_cancel_pairs - p0 == 0u)
				: (s_rev_cancel_pairs - p0 == (variant == 2 ? 2u : 1u));
			const bool ok = comp && pc_ok && dst_ok && dr_cleared && gpr5_loaded &&
			                fix_ok && flush_ok && pair_ok;

			const char *vname = (variant == 0) ? "xl_slow_exit_kdef_load_dsi"
			                  : (variant == 1) ? "xl_slow_exit_kdef_load_evicted_dsi"
			                                   : "xl_slow_exit_kdef_pair2_load_dsi";
			char msg[160];
			snprintf(msg, sizeof(msg),
			         "pc=%08x(exp=%08x) dst=%08x fix=%d flush=%d dr0=%d pairs=%llu",
			         raw[PPCR_PC / 4], kdef_pc + 4u, get_w(DST_PG + 0u),
			         (int)has_rev_fix, (int)has_prior_r5_flush, (int)dr_cleared,
			         (unsigned long long)(s_rev_cancel_pairs - p0));
			record(vname, ok, msg);
		}
	}

	/* Case 8: #3730 / Round-3 boundary regression — actual wrap absorption must agree
	 * with emit_shadow_base() across the exact 12-byte window below 28672 B when
	 * s_xl_cur_rev_gpr_plus1 > 0 (rev_cancel store or k_def load). Pre-fix, missing
	 * rev_fix in xl_can_absorb_ea_wrap() caused it to return true while emit_shadow_base()
	 * set defer_cold=false, leaving wi.cold_entry == NULL -> host SIGSEGV. */
	{
		/* Ensure XLATE stubs (s_xl_legacy_stub, trampolines) are emitted in the cache. */
		clear_tlb();
		ns_xlate_armed = 1u;
		s_xl_fast_hit = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		put_w(CODE, D(32, 5, 3, 0));
		put_w(CODE + 4u, B((int32_t)(DONE - (CODE + 4u))));
		ppc_jit_aarch64_flush();
		ppc_jit_block init_blk = {};
		ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, ram + (CODE - base));
		const bool init_ok = ppc_jit_aarch64_compile(CODE, ram, size, &init_blk) && init_blk.code;
		ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);

		(void)ns_xl_fast_tight_enabled();
		(void)ns_xl_ool_legacy_enabled();
		(void)ns_shadow_access_census_enabled();
		(void)ns_shadow_jit_probe_enabled();

		const bool saved_jit_emit = s_xl_jit_emit;
		const bool saved_cold_active = s_xl_cold_active;
		const int saved_cold_count = s_xl_cold_count;
		const size_t saved_cold_est = s_xl_cold_est_bytes;
		const int saved_ws_count = s_xl_wrap_slow_cold_count;
		const size_t saved_ws_est = s_xl_wrap_slow_cold_est_bytes;
		const bool saved_cur_flushed = s_xl_cur_flushed;
		const bool saved_cur_cold_flush = s_xl_cur_cold_flush;
		const uint32_t saved_cur_op = s_xl_cur_op;
		const uint32_t saved_cur_pc = s_xl_cur_pc;
		const uint8_t saved_rev_gpr = s_xl_cur_rev_gpr_plus1;
		const uint8_t saved_rev_host = s_xl_cur_rev_host;
		const int saved_fast_tight = s_xl_fast_tight;
		const int saved_ool_legacy = s_xl_ool_legacy;
		const uint64_t saved_refused = s_xl_hot_cold_refused;
		const uint64_t saved_absorbed = s_xl_fast_tight_wrap_absorbed;
		const XlColdEntry saved_ce0 = s_xl_cold[0];

		s_xl_jit_emit = true;
		s_xl_cold_active = true;
		s_xl_cur_flushed = true;
		s_xl_cur_cold_flush = true;
		s_xl_fast_hit = 1;
		s_xl_fast_tight = 1;
		s_xl_hot_cold = 1;
		s_xl_ool_legacy = 1;
		s_xl_cur_rev_gpr_plus1 = 6u;
		s_xl_cur_rev_host = 0xffu;

		bool boundary_ok = init_ok && s_xl_legacy_stub != NULL && jit_cache_wp != NULL &&
		                   ((uint8_t *)jit_cache_end - (uint8_t *)jit_cache_wp) >= 65536;
		size_t deltas_checked = 0;
		if (boundary_ok) {
			JitCompilerState bjit = {};
			uint32_t *const hot0 = jit_cache_wp;
			bjit.emit.code_ptr = hot0 + (24576u / 4u);
			const uint32_t dirty_n = xl_count_dirty_nonpinned_regs(s_arena_pin_active);
			const size_t base_est = xl_cold_entry_max_bytes(
				bjit, s_arena_pin_active, true, false, dirty_n, s_sl_cur_ctr_host >= 0, false);
			const size_t rev_est = xl_cold_entry_max_bytes(
				bjit, s_arena_pin_active, true, false, dirty_n, s_sl_cur_ctr_host >= 0, true);
			if (rev_est != base_est + 12u)
				boundary_ok = false;

			const size_t deltas[] = { 16u, 12u, 8u, 4u, 0u, 16u };
			const size_t saved_seq_est = s_seq_cold_est_bytes;
			jit_cache_begin_write();
			for (size_t di = 0; di < 6 && boundary_ok; ++di) {
				const size_t delta = deltas[di];
				const size_t hot_words = (28672u - 4096u - 2u * base_est - delta) / 4u;
				/* Last case fills exactly the remaining slack with a pending sequence. */
				s_seq_cold_est_bytes = di == 5 ? 4u : 0u;
				const bool expect_defer = (delta > 12u + s_seq_cold_est_bytes);

				/* 8a: k_def / load path (emit_guest_ldr_w_rev) */
				s_xl_cold[0] = {};
				s_xl_cold[0].hot_start = hot0;
				s_xl_cold_count = 1;
				s_xl_cold_est_bytes = base_est;
				s_xl_wrap_slow_cold_count = 0;
				s_xl_wrap_slow_cold_est_bytes = 0;
				s_xl_cur_op = D(32, 5, 6, 0);
				s_xl_cur_pc = CODE;
				bjit.emit.code_ptr = hot0 + hot_words;
				const uint64_t before_ld = s_xl_fast_tight_wrap_absorbed;
				emit_guest_ldr_w_rev(bjit, RTMP1, RTMP0);
				const bool absorb_ld = s_xl_fast_tight_wrap_absorbed != before_ld;
				const bool ld_deferred = (s_xl_cold_count == 2);
				if (absorb_ld != expect_defer || ld_deferred != expect_defer)
					boundary_ok = false;

				/* 8b: rev_cancel store path (emit_guest_str_w) */
				s_xl_cold[0] = {};
				s_xl_cold[0].hot_start = hot0;
				s_xl_cold_count = 1;
				s_xl_cold_est_bytes = base_est;
				s_xl_wrap_slow_cold_count = 0;
				s_xl_wrap_slow_cold_est_bytes = 0;
				s_xl_cur_op = D(36, 5, 4, 0);
				s_xl_cur_pc = CODE + 4u;
				bjit.emit.code_ptr = hot0 + hot_words;
				const uint64_t before_st = s_xl_fast_tight_wrap_absorbed;
				emit_guest_str_w(bjit, RTMP1, RTMP0);
				const bool absorb_st = s_xl_fast_tight_wrap_absorbed != before_st;
				const bool st_deferred = (s_xl_cold_count == 2);
				if (absorb_st != expect_defer || st_deferred != expect_defer)
					boundary_ok = false;

				++deltas_checked;
			}
			s_seq_cold_est_bytes = saved_seq_est;
			jit_cache_end_write_only();
		}

		s_xl_cold[0] = saved_ce0;
		s_xl_jit_emit = saved_jit_emit;
		s_xl_cold_active = saved_cold_active;
		s_xl_cold_count = saved_cold_count;
		s_xl_cold_est_bytes = saved_cold_est;
		s_xl_wrap_slow_cold_count = saved_ws_count;
		s_xl_wrap_slow_cold_est_bytes = saved_ws_est;
		s_xl_cur_flushed = saved_cur_flushed;
		s_xl_cur_cold_flush = saved_cur_cold_flush;
		s_xl_cur_op = saved_cur_op;
		s_xl_cur_pc = saved_cur_pc;
		s_xl_cur_rev_gpr_plus1 = saved_rev_gpr;
		s_xl_cur_rev_host = saved_rev_host;
		s_xl_fast_tight = saved_fast_tight;
		s_xl_ool_legacy = saved_ool_legacy;
		s_xl_hot_cold_refused = saved_refused;
		s_xl_fast_tight_wrap_absorbed = saved_absorbed;
		ppc_jit_aarch64_flush();

		char bmsg[96];
		snprintf(bmsg, sizeof(bmsg), "deltas=%zu", deltas_checked);
		record("ea_wrap_rev_est_12b_boundary", boundary_ok && deltas_checked == 6u, bmsg);

		/* 8c: End-to-end 60-pair chained k_def lwz+stw block under XLATE=1 + hot_cold=1 */
		const uint32_t N_PAIRS = 60u;
		uint32_t p = CODE;
		for (uint32_t k = 0; k < N_PAIRS; ++k) {
			put_w(p, D(32, 5, 3, (int32_t)(k * 4u))); p += 4u;
			put_w(p, D(36, 5, 4, (int32_t)(k * 4u))); p += 4u;
			put_w(SRC_PG + k * 4u, 0xa5000000u + k);
			put_w(DST_PG + k * 4u, 0u);
		}
		put_w(p, D(14, 5, 0, 0)); p += 4u; /* kill final pair's r5 */
		put_w(p, B((int32_t)(DONE - p)));

		seed_regs();
		raw[PPCR_GPR(3) / 4] = SRC_PG;
		raw[PPCR_GPR(4) / 4] = DST_PG;
		raw[PPCR_PC / 4] = CODE;
		clear_tlb();
		ns_xlate_armed = 1u;
		s_xl_fast_hit = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		s_xl_seq_coalesce = 1;
		s_rev_cancel_fx_src_page = SRC_PG;
		s_rev_cancel_fx_dst_page = DST_PG;
		s_rev_cancel_fx_src_ptr = ram + (SRC_PG - base);
		ns_xlate_jit_test_data = rev_cancel_fx_data;
		ns_xlate_jit_tlb_put(0u, SRC_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
		ns_xlate_jit_tlb_put(1u, DST_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
		ppc_jit_aarch64_flush();

		const bool chain_ok = run_block_chain(CODE, true, 16);
		bool mem_ok = chain_ok && raw[PPCR_GPR(5) / 4] == 0u;
		for (uint32_t k = 0; k < N_PAIRS && mem_ok; ++k) {
			if (get_w(DST_PG + k * 4u) != 0xa5000000u + k)
				mem_ok = false;
		}
		record("kdef_long_xlate_chain", mem_ok, "60 pairs copied cleanly");

		/* Case 9: rev-cancel-split — pending REV cancelled by dead-rT kill beyond block split boundary.
		 * Ensures emit_flush_rc_pending() runs at page-boundary and byte-limit splits, reversing
		 * dirty host RA regs (REV WhT, WhT; STR WhT) and uncached RSTATE words cleanly. */
		bool split_ok = true;
		const uint32_t CODE_P1 = base + 0x00240000u;
		const uint32_t CODE_P2 = CODE_P1 + 0x1000u;
		for (uint32_t rev_rt : {0u, 1u, 2u, 3u, 6u}) {
			memset(ram + (SRC_PG - base), 0, 0x1000u);
			memset(ram + (DST_PG - base), 0, 0x1000u);
			put_w(SRC_PG, 0xAABBCCDDu);
			/* Page 1 tail: lwz rT, 0(r4); stw rT, 0(r5) -> Page 2 head: nop; li rT, 0 */
			put_w(CODE_P1 + 0xff8u, D(32, rev_rt, 4, 0));
			put_w(CODE_P1 + 0xffcu, D(36, rev_rt, 5, 0));
			put_w(CODE_P2 + 0x000u, 0x60000000u); /* nop */
			put_w(CODE_P2 + 0x004u, D(14, rev_rt, 0, 0)); /* li rT, 0 */

			seed_regs();
			raw[PPCR_GPR(4) / 4] = SRC_PG;
			raw[PPCR_GPR(5) / 4] = DST_PG;
			raw[PPCR_PC / 4] = CODE_P1 + 0xff8u;
			clear_tlb();
			ns_xlate_armed = 1u;
			s_xl_fast_hit = 1;
			s_xl_fast_tight = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;
			s_xl_seq_coalesce = 1;
			s_rev_cancel_fx_src_page = SRC_PG;
			s_rev_cancel_fx_dst_page = DST_PG;
			s_rev_cancel_fx_src_ptr = ram + (SRC_PG - base);
			ns_xlate_jit_test_data = rev_cancel_fx_data;
			ns_xlate_jit_tlb_put(0u, SRC_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
			ns_xlate_jit_tlb_put(1u, DST_PG, raw[PPCR_MSR / 4], (uint64_t)(uintptr_t)(ram - base));
			ppc_jit_aarch64_flush();

			ppc_jit_block blk = {};
			const uint32_t xl_key = (CODE_P1 & 0xfffff000u) | 1u;
			ppc_jit_aarch64_xlate_prepare(CODE_P1 + 0xff8u, xl_key, ram + (CODE_P1 - base));
			const bool comp = ppc_jit_aarch64_compile(CODE_P1 + 0xff8u, ram, size, &blk) && blk.code;
			ppc_jit_aarch64_xlate_done(CODE_P1 + 0xff8u, xl_key);
			if (!comp) {
				split_ok = false;
				break;
			}
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
			if (get_w(DST_PG) != 0xAABBCCDDu ||
			    raw[PPCR_GPR(rev_rt) / 4] != 0xAABBCCDDu ||
			    raw[PPCR_PC / 4] != CODE_P2) {
				split_ok = false;
				break;
			}
		}
		/* Also verify jit_compile_byte_limit split flushes pending REV cleanly (no Xlate page break). */
		{
			const uint32_t CODE_BL = base + 0x00260000u;
			uint32_t wp = CODE_BL;
			for (int k = 0; k < 200; ++k) {
				put_w(wp, D(14, 6 + (k % 20), 6 + (k % 20), 1)); /* addi filler to fill block bytes */
				wp += 4u;
			}
			/* Right around the compile-byte limit / mid-block, emit lwz+stw pair followed by kill. */
			for (int k = 0; k < 30; ++k) {
				const uint32_t pair_pc = wp;
				put_w(wp, D(32, 3, 4, 0)); wp += 4u;      /* lwz r3, 0(r4) */
				put_w(wp, D(36, 3, 5, (int32_t)(k * 4u))); wp += 4u; /* stw r3, k*4(r5) */
				put_w(wp, D(14, 3, 0, 0)); wp += 4u;      /* li r3, 0 */
				(void)pair_pc;
			}
			put_w(wp, B((int32_t)(DONE - wp)));
			memset(ram + (SRC_PG - base), 0, 0x1000u);
			memset(ram + (DST_PG - base), 0, 0x1000u);
			put_w(SRC_PG, 0x13579BDFu);
			seed_regs();
			raw[PPCR_GPR(4) / 4] = SRC_PG;
			raw[PPCR_GPR(5) / 4] = DST_PG;
			raw[PPCR_PC / 4] = CODE_BL;
			ns_xlate_armed = 0u;
			ppc_jit_aarch64_flush();
			const bool chain_ok = run_block_chain(CODE_BL, false, 16);
			for (int k = 0; k < 30 && split_ok; ++k) {
				if (get_w(DST_PG + (uint32_t)k * 4u) != 0x13579BDFu)
					split_ok = false;
			}
			split_ok &= chain_ok && raw[PPCR_GPR(3) / 4] == 0u;
		}
		record("rev-cancel-split", split_ok, "page & byte-limit splits");
	}

	fprintf(stderr, "[JIT-REV-CANCEL] summary rev_cancel=%d pass=%d fail=%d\n",
	        rev_cancel_on ? 1 : 0, n_pass, n_fail);
	restore_env();
	return n_fail == 0 && n_pass > 0;
}
