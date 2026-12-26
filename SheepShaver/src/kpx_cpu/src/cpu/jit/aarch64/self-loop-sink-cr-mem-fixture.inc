/* Round 3 Track 3.2: real-PTE XLATE regression & Required-RED mutant suite
 * for mem_before_cr self-loop CR sinking (`NS_JIT_SELF_LOOP_SINK_CR_MEM`,
 * asset-free, no boot; NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM=1). */

#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" {
extern guest_xlate_status_t (*ns_xlate_jit_test_data)(uint32_t ea, uint32_t width, bool store,
                                                      uint32_t msr, uint8_t **host);
void ns_xlate_jit_test_counts(uint64_t out[4]);
}

struct SlSinkCrMemSpcThreadArgs {
	volatile uint64_t *exec_cnt;
	uint64_t exec_before;
	volatile uint32_t *spcflags_ptr;
	volatile uint32_t *stop_flag;
};

static void *sl_sink_cr_mem_spc_raiser(void *arg)
{
	SlSinkCrMemSpcThreadArgs *a = static_cast<SlSinkCrMemSpcThreadArgs *>(arg);
	while (__atomic_load_n(a->stop_flag, __ATOMIC_ACQUIRE) == 0u) {
		if (__atomic_load_n(a->exec_cnt, __ATOMIC_RELAXED) > a->exec_before) {
			usleep(500);
			__atomic_fetch_or(a->spcflags_ptr, 1u, __ATOMIC_RELEASE);
			break;
		}
		usleep(50);
	}
	return NULL;
}

bool ppc_jit_aarch64_test_self_loop_sink_cr_mem(uint8_t *ram, size_t size, powerpc_registers *regs,
                                                const ppc_jit_xlate_stwcx_host *h)
{
	if (!ram || !regs || !h || !h->low_ram || !h->exec || !h->inv_cache ||
	    !h->set_pte_rw || !h->clear_fault_regs || !h->read_fault_regs ||
	    h->low_size < 0x00300000u)
		return false;

	const char *mut_env = getenv("NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM_MUTANT");
	enum {
		MUT_NONE = 0,
		MUT_DROP_PREHEADER_SENTINEL = 1,
		MUT_DROP_SLOW_EXIT_MAT = 2,
		MUT_XLFH_FLAGS = 3,
	};
	int mut_mode = MUT_NONE;
	if (mut_env && *mut_env && strcmp(mut_env, "NONE") != 0) {
		if (strcmp(mut_env, "DROP_PREHEADER_SENTINEL") == 0)
			mut_mode = MUT_DROP_PREHEADER_SENTINEL;
		else if (strcmp(mut_env, "DROP_SLOW_EXIT_MAT") == 0)
			mut_mode = MUT_DROP_SLOW_EXIT_MAT;
		else if (strcmp(mut_env, "XLFH_MUT_FLAGS") == 0)
			mut_mode = MUT_XLFH_FLAGS;
		else {
			fprintf(stderr, "[JIT-SL-SINK-CR-MEM] FAIL unknown mutant=%s\n", mut_env);
			return false;
		}
	}

	const uint32_t base = jit_ram_guest_base(ram);
	const uint32_t P1_EA = 0x10012000u;
	const uint32_t P2_EA = 0x10013000u;
	const uint32_t P1_PA = 0x00200000u;
	const uint32_t P2_PA = 0x00250000u;
	const uint32_t SDR1 = 0x00f00000u;
	const uint32_t VSID_BASE = 0x00123456u;
	const uint32_t CODE_A = base + 0x5000u; /* avoid 0x1000400c loader observer site */
	const uint32_t SENTINEL = base + 0x8000u;
	uint32_t *const raw = (uint32_t *)(void *)regs;

	auto put_ram = [&](uint32_t addr, uint32_t w) {
		uint8_t *p = ram + (addr - base);
		p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);  p[3] = (uint8_t)w;
	};
	auto put_low = [&](uint32_t pa, uint32_t w) {
		uint8_t *p = h->low_ram + pa;
		p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);  p[3] = (uint8_t)w;
	};
	auto get_low = [&](uint32_t pa) -> uint32_t {
		const uint8_t *p = h->low_ram + pa;
		return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
	};
	auto clear_htab = [&]() {
		memset(h->low_ram + SDR1, 0, 0x10000u);
	};
	auto install_pte = [&](uint32_t ea, uint32_t rpn, uint32_t attrs) -> uint32_t {
		const uint32_t seg = ea >> 28;
		const uint32_t vsid = (seg == 1u) ? VSID_BASE : (VSID_BASE + seg);
		const uint32_t page_index = (ea >> 12) & 0xffffu;
		const uint32_t hash = (vsid ^ page_index) & 0x3ffu;
		uint32_t slot_pa = SDR1 | (hash << 6);
		const uint32_t pte0 = 0x80000000u | (vsid << 7) | ((page_index >> 10) & 0x3fu);
		for (int s = 0; s < 8; ++s, slot_pa += 8u) {
			const uint32_t cur = get_low(slot_pa);
			if ((cur & 0x80000000u) == 0 || cur == pte0) {
				put_low(slot_pa, pte0);
				put_low(slot_pa + 4u, (rpn << 12) | (attrs & 0x3ffu));
				return slot_pa + 4u;
			}
		}
		abort();
	};
	auto flush_caches = [&]() {
		guest_xlate_flush_all("sl-sink-cr-mem");
		memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
		ns_xlate_jit_tlb_clear_meta();
		ppc_jit_aarch64_flush();
		h->inv_cache(h->ctx);
	};

	auto D = [](uint32_t opc, uint32_t rt, uint32_t ra, int32_t d) -> uint32_t {
		return (opc << 26) | ((rt & 31u) << 21) | ((ra & 31u) << 16) | ((uint32_t)d & 0xffffu);
	};
	auto CMPI = [](uint32_t opc, uint32_t crd, uint32_t ra, uint32_t imm16) -> uint32_t {
		return (opc << 26) | ((crd & 7u) << 23) | ((ra & 31u) << 16) | (imm16 & 0xffffu);
	};
	auto ADD_DOT = [](uint32_t rd, uint32_t ra, uint32_t rb, bool rc) -> uint32_t {
		return (31u << 26) | ((rd & 31u) << 21) | ((ra & 31u) << 16) | ((rb & 31u) << 11) |
		       (266u << 1) | (rc ? 1u : 0u);
	};
	auto BC = [](uint32_t bo, uint32_t bi, int32_t bd_bytes) -> uint32_t {
		return (16u << 26) | ((bo & 31u) << 21) | ((bi & 31u) << 16) | ((uint32_t)bd_bytes & 0xfffcu);
	};

	/* Save and initialize JIT switches. */
	const int saved_sl = s_jit_self_loop_persist;
	const int saved_sink_cr_mem = s_jit_self_loop_sink_cr_mem;
	const bool saved_trace_exec = s_sl_sink_cr_mem_trace_exec;
	const bool saved_drop_sentinel = s_sl_sink_cr_mem_mutant_drop_sentinel;
	const bool saved_drop_mat = s_sl_sink_cr_mem_mutant_drop_mat;
	const bool saved_allow_mut_flags = s_sl_sink_cr_mem_test_allow_mut_flags;
	const int saved_xlfh = s_xlfh_test_drop;
	const int saved_fast_hit = s_xl_fast_hit;
	const int saved_fast_tight = s_xl_fast_tight;
	const int saved_cold_flush = s_xl_cold_flush;
	const int saved_hot_cold = s_xl_hot_cold;
	const int saved_ool_legacy = s_xl_ool_legacy;
	auto saved_td = ns_xlate_jit_test_data;
	ns_xlate_jit_test_data = NULL;
	(void)jit_self_loop_persist_enabled();
	(void)jit_rev_cancel_enabled();
	s_jit_self_loop_persist = 1;
	s_sl_sink_cr_mem_trace_exec = true;
	s_xl_fast_hit = 1;
	s_xl_fast_tight = 1;
	s_xl_cold_flush = 1;
	s_xl_hot_cold = 1;
	s_xl_ool_legacy = 1;

	bool all_ok = true;
	auto require = [&](bool cond, const char *name) {
		if (!cond)
			fprintf(stderr, "[JIT-SL-SINK-CR-MEM] FAIL case=%s\n", name);
		else
			fprintf(stderr, "[JIT-SL-SINK-CR-MEM] PASS case=%s\n", name);
		all_ok &= cond;
		return cond;
	};

	struct ExecSnap {
		uint32_t gpr[32];
		uint32_t cr, xer, ctr, lr, pc;
		uint32_t dsisr, dar, srr0, srr1;
		uint64_t sl_blocks, sl_exec, xl_miss, xl_fill, xl_slow, rev_pairs;
		uint8_t p1[0x1000];
		uint8_t p2[0x1000];
	};

	auto run_parity_prog = [&](const char *cname,
	                           const uint32_t *insns, int n_insns,
	                           bool map_p1, uint32_t p1_attrs,
	                           bool map_p2, uint32_t p2_attrs,
	                           uint32_t cr_init, uint32_t xer_so,
	                           uint32_t r3_init, uint32_t r4_init, uint32_t r5_init,
	                           uint32_t r6_init, uint32_t r7_init,
	                           bool check_blocks_exec, bool expect_zero_slow,
	                           bool expect_rev_cancel, bool expect_miss) {
		ExecSnap ref = {}, dut = {};
		for (int mode = 0; mode <= 1; ++mode) {
			s_jit_self_loop_sink_cr_mem = mode;
			if (mode == 1) {
				s_sl_sink_cr_mem_mutant_drop_sentinel = (mut_mode == MUT_DROP_PREHEADER_SENTINEL);
				s_sl_sink_cr_mem_mutant_drop_mat = (mut_mode == MUT_DROP_SLOW_EXIT_MAT);
				s_sl_sink_cr_mem_test_allow_mut_flags = (mut_mode == MUT_XLFH_FLAGS);
				s_xlfh_test_drop = (mut_mode == MUT_XLFH_FLAGS) ? XLFH_MUT_FLAGS : -1;
			} else {
				s_sl_sink_cr_mem_mutant_drop_sentinel = false;
				s_sl_sink_cr_mem_mutant_drop_mat = false;
				s_sl_sink_cr_mem_test_allow_mut_flags = false;
				s_xlfh_test_drop = -1;
			}

			clear_htab();
			if (map_p1) install_pte(P1_EA, P1_PA >> 12, p1_attrs);
			if (map_p2) install_pte(P2_EA, P2_PA >> 12, p2_attrs);
			for (uint32_t off = 0; off < 0x1000u; off += 4u) {
				put_low(P1_PA + off, 0x11000000u | (off >> 2));
				put_low(P2_PA + off, 0x22000000u | (off >> 2));
			}
			for (int k = 0; k < n_insns; ++k)
				put_ram(CODE_A + (uint32_t)k * 4u, insns[k]);
			put_ram(SENTINEL, 0x00000000u);
			flush_caches();

			memset(raw, 0, PPCR_MSR);
			for (uint32_t r = 0; r < 32u; ++r)
				raw[PPCR_GPR(r) / 4] = 0x55000000u + r * 0x0101u;
			raw[PPCR_GPR(1) / 4] = base + (uint32_t)size - 0x4000u;
			raw[PPCR_GPR(3) / 4] = r3_init;
			raw[PPCR_GPR(4) / 4] = r4_init;
			raw[PPCR_GPR(5) / 4] = r5_init;
			raw[PPCR_GPR(6) / 4] = r6_init;
			raw[PPCR_GPR(7) / 4] = r7_init;
			raw[PPCR_CR / 4] = cr_init;
			((uint8_t *)raw)[PPCR_XER_SO] = (uint8_t)(xer_so ? 1u : 0u);
			raw[PPCR_LR / 4] = SENTINEL;
			raw[PPCR_PC / 4] = CODE_A;
			raw[PPCR_MSR / 4] = 0x00000010u;
			h->clear_fault_regs(h->ctx);

			uint64_t c0[4] = {}, c1[4] = {};
			ns_xlate_jit_test_counts(c0);
			const uint64_t b0 = s_sl_sink_cr_mem_blocks;
			const uint64_t e0 = s_sl_sink_cr_mem_exec;
			const uint64_t rv0 = s_rev_cancel_pairs;

			h->exec(h->ctx, CODE_A);

			ns_xlate_jit_test_counts(c1);
			ExecSnap &s = (mode == 0) ? ref : dut;
			for (uint32_t r = 0; r < 32u; ++r)
				s.gpr[r] = raw[PPCR_GPR(r) / 4];
			s.cr = raw[PPCR_CR / 4];
			s.xer = raw[PPCR_XER / 4];
			s.ctr = raw[PPCR_CTR / 4];
			s.lr = raw[PPCR_LR / 4];
			s.pc = raw[PPCR_PC / 4];
			h->read_fault_regs(h->ctx, &s.dsisr, &s.dar, &s.srr0, &s.srr1);
			s.sl_blocks = s_sl_sink_cr_mem_blocks - b0;
			s.sl_exec = s_sl_sink_cr_mem_exec - e0;
			s.xl_miss = c1[0] - c0[0];
			s.xl_fill = c1[1] - c0[1];
			s.xl_slow = c1[3] - c0[3];
			s.rev_pairs = s_rev_cancel_pairs - rv0;
			memcpy(s.p1, h->low_ram + P1_PA, 0x1000u);
			memcpy(s.p2, h->low_ram + P2_PA, 0x1000u);
		}

		const bool reg_eq =
			memcmp(ref.gpr, dut.gpr, sizeof(ref.gpr)) == 0 &&
			ref.cr == dut.cr && ref.xer == dut.xer && ref.ctr == dut.ctr &&
			ref.lr == dut.lr && ref.pc == dut.pc &&
			ref.dsisr == dut.dsisr && ref.dar == dut.dar &&
			ref.srr0 == dut.srr0 && ref.srr1 == dut.srr1 &&
			memcmp(ref.p1, dut.p1, 0x1000u) == 0 &&
			memcmp(ref.p2, dut.p2, 0x1000u) == 0;
		const bool witness_ok =
			(!check_blocks_exec || (dut.sl_blocks >= 1u && dut.sl_exec >= 1u)) &&
			(!expect_zero_slow || dut.xl_slow == 0u) &&
			(!expect_rev_cancel || dut.rev_pairs >= 1u) &&
			(!expect_miss || (dut.xl_miss >= 1u && dut.xl_fill >= 1u));
		if (!reg_eq || !witness_ok) {
			fprintf(stderr,
			        "[JIT-SL-SINK-CR-MEM] DETAIL case=%s reg_eq=%d witness_ok=%d "
			        "cr(ref=%08x dut=%08x) xer(ref=%08x dut=%08x) srr0(ref=%08x dut=%08x) "
			        "dsisr(ref=%08x dut=%08x) dar(ref=%08x dut=%08x) "
			        "sl(b=%llu e=%llu) xl(m=%llu f=%llu s=%llu) rev=%llu\n",
			        cname, reg_eq ? 1 : 0, witness_ok ? 1 : 0,
			        ref.cr, dut.cr, ref.xer, dut.xer, ref.srr0, dut.srr0,
			        ref.dsisr, dut.dsisr, ref.dar, dut.dar,
			        (unsigned long long)dut.sl_blocks, (unsigned long long)dut.sl_exec,
			        (unsigned long long)dut.xl_miss, (unsigned long long)dut.xl_fill,
			        (unsigned long long)dut.xl_slow, (unsigned long long)dut.rev_pairs);
		}
		return require(reg_eq && witness_ok, cname);
	};

	const uint32_t BLR = 0x4e800020u;

	if (mut_mode == MUT_DROP_PREHEADER_SENTINEL) {
		/* Must fail iter-0 lwz DSI with CR[0] = 0x0 RED! */
		const uint32_t prog[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 0, 3, 5),         /* cmpwi cr0, r3, 5 */
			BC(12, 0, -16),            /* blt cr0, loop_top */
			BLR,
		};
		run_parity_prog("mut-drop-sentinel-iter0-lwz-cr0x0",
		                prog, 6, true, 0x2u, false, 0u,
		                0x00000000u, 0u, 0u, P2_EA, 0u, 0u, 0u,
		                true, false, false, false);
	} else if (mut_mode == MUT_DROP_SLOW_EXIT_MAT) {
		/* Must fail iter >= 1 lwz DSI (k=3) RED! */
		const uint32_t prog[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 0, 3, 5),         /* cmpwi cr0, r3, 5 */
			BC(12, 0, -16),            /* blt cr0, loop_top */
			BLR,
		};
		run_parity_prog("mut-drop-mat-iter3-lwz-dsi",
		                prog, 6, true, 0x2u, false, 0u,
		                0x00000000u, 1u, 0u, P1_EA + 0xff4u, 0u, 0u, 0u,
		                true, false, false, false);
	} else if (mut_mode == MUT_XLFH_FLAGS) {
		/* Must fail sink_cr_mem loop parity RED under XLFH_MUT_FLAGS! */
		const uint32_t prog[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 0, 3, 5),         /* cmpwi cr0, r3, 5 */
			BC(12, 0, -16),            /* blt cr0, loop_top */
			BLR,
		};
		run_parity_prog("mut-xlfh-flags-iter3-lwz-dsi",
		                prog, 6, true, 0x2u, false, 0u,
		                0x00000000u, 0u, 0u, P1_EA + 0xff4u, 0u, 0u, 0u,
		                true, false, false, false);
	} else {
		/* 1. Iter-0 DSI at lwz (CR[0] = 0x0, 0xC, 0x5; XER.SO = 0, 1) */
		const uint32_t lwz_cr0[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 0, 3, 5),         /* cmpwi cr0, r3, 5 */
			BC(12, 0, -16),            /* blt cr0, loop_top */
			BLR,
		};
		run_parity_prog("iter0-dsi-lwz-cr0x0-so0", lwz_cr0, 6, true, 0x2u, false, 0u,
		                0x00000000u, 0u, 0u, P2_EA, 0u, 0u, 0u, true, false, false, false);
		run_parity_prog("iter0-dsi-lwz-cr0xC-so1", lwz_cr0, 6, true, 0x2u, false, 0u,
		                0xC1234567u, 1u, 0u, P2_EA, 0u, 0u, 0u, true, false, false, false);
		run_parity_prog("iter0-dsi-lwz-cr0x5-so1", lwz_cr0, 6, true, 0x2u, false, 0u,
		                0x58765432u, 1u, 0u, P2_EA, 0u, 0u, 0u, true, false, false, false);

		/* 2. Iter-0 DSI at stw (RO PTE; CR2 = 0x0, 0xC; XER.SO = 1) */
		const uint32_t stw_cr2[] = {
			D(36, 6, 4, 0),            /* stw r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 2, 3, 5),         /* cmpwi cr2, r3, 5 */
			BC(12, 2u * 4u + 0u, -16), /* blt cr2, loop_top */
			BLR,
		};
		run_parity_prog("iter0-dsi-stw-cr2x0-so1", stw_cr2, 6, true, 0x3u, false, 0u,
		                0x00000000u, 1u, 0u, P1_EA, 0u, 0xCAFEBABEu, 0u, true, false, false, false);
		run_parity_prog("iter0-dsi-stw-cr2xC-so1", stw_cr2, 6, true, 0x3u, false, 0u,
		                0x00C00000u, 1u, 0u, P1_EA, 0u, 0xCAFEBABEu, 0u, true, false, false, false);

		/* 3. Iter >= 1 (k=3) DSI at lwz across CR0/CR7 signed, CR1 unsigned, add. Rc=1, SO=0/1 */
		run_parity_prog("iter3-dsi-lwz-cmpwi-cr0-so0", lwz_cr0, 6, true, 0x2u, false, 0u,
		                0x00000000u, 0u, 0u, P1_EA + 0xff4u, 0u, 0u, 0u, true, false, false, false);
		run_parity_prog("iter3-dsi-lwz-cmpwi-cr0-so1", lwz_cr0, 6, true, 0x2u, false, 0u,
		                0x40000000u, 1u, 0u, P1_EA + 0xff4u, 0u, 0u, 0u, true, false, false, false);

		const uint32_t lwz_cr7[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 7, 3, 6),         /* cmpwi cr7, r3, 6 */
			BC(4, 7u * 4u + 2u, -16),  /* bne cr7, loop_top */
			BLR,
		};
		run_parity_prog("iter3-dsi-lwz-cmpwi-cr7-so1", lwz_cr7, 6, true, 0x2u, false, 0u,
		                0x00000000u, 1u, 0u, P1_EA + 0xff4u, 0u, 0u, 0u, true, false, false, false);

		/* Unsigned cmplwi cr1 across 0x8000 value (signed cmpwi would fail LT vs >) */
		const uint32_t lwz_cmplwi_cr1[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(10, 1, 3, 0x8006u),   /* cmplwi cr1, r3, 0x8006 */
			BC(12, 1u * 4u + 0u, -16), /* blt cr1, loop_top */
			BLR,
		};
		run_parity_prog("iter3-dsi-lwz-cmplwi-cr1-so1", lwz_cmplwi_cr1, 6, true, 0x2u, false, 0u,
		                0x00000000u, 1u, 0x8000u, P1_EA + 0xff4u, 0u, 0u, 0u, true, false, false, false);

		/* add. (Rc=1) cr0 + bne cr0 */
		const uint32_t lwz_add_dot[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			ADD_DOT(3, 3, 5, true),    /* add. r3, r3, r5 */
			BC(4, 2, -12),             /* bne cr0, loop_top */
			BLR,
		};
		run_parity_prog("iter3-dsi-lwz-add_dot-so1", lwz_add_dot, 5, true, 0x2u, false, 0u,
		                0x00000000u, 1u, (uint32_t)-6, P1_EA + 0xff4u, 1u, 0u, 0u,
		                true, false, false, false);

		/* 4. Iter >= 1 (k=3) DSI at stw (P1_EA=RW, P2_EA=RO) */
		run_parity_prog("iter3-dsi-stw-cmpwi-cr2-so1", stw_cr2, 6, true, 0x2u, true, 0x3u,
		                0x00000000u, 1u, 0u, P1_EA + 0xff4u, 0u, 0xA5A55A5Au, 0u,
		                true, false, false, false);

		/* 5. Directive 4.1: lwz+stw rev_cancel iter >= 1 DSI parity */
		const uint32_t rev_cancel_loop[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			D(36, 6, 5, 0),            /* stw r6, 0(r5) */
			D(14, 6, 0, 0),            /* li r6, 0 (kills r6 for rev_cancel) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 5, 5, 4),            /* addi r5, r5, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 0, 3, 6),         /* cmpwi cr0, r3, 6 */
			BC(12, 0, -28),            /* blt cr0, loop_top */
			BLR,
		};
		/* 5a: lwz crosses into unmapped P2_EA at k=3 */
		run_parity_prog("iter3-rev-cancel-lwz-dsi", rev_cancel_loop, 9,
		                true, 0x2u, false, 0u,
		                0x00000000u, 1u, 0u, P1_EA + 0xff4u, P1_EA + 0x100u, 0u, 0u,
		                true, false, true, false);
		/* 5b: stw crosses into RO P2_EA at k=3 (exercises slow rev_fix + CR mat) */
		run_parity_prog("iter3-rev-cancel-stw-dsi", rev_cancel_loop, 9,
		                true, 0x2u, true, 0x3u,
		                0x00000000u, 1u, 0u, P1_EA + 0x100u, P1_EA + 0xff4u, 0u, 0u,
		                true, false, true, false);

		/* 6. Iter >= 1 TLB-miss -> fast-fill served -> continues loop without clobbering NZCV */
		const uint32_t sum_loop[] = {
			D(32, 6, 4, 0),            /* lwz r6, 0(r4) */
			ADD_DOT(7, 7, 6, false),   /* add r7, r7, r6 (Rc=0 preserves NZCV) */
			D(14, 4, 4, 4),            /* addi r4, r4, 4 */
			D(14, 3, 3, 1),            /* addi r3, r3, 1 */
			CMPI(11, 0, 3, 8),         /* cmpwi cr0, r3, 8 */
			BC(12, 0, -20),            /* blt cr0, loop_top */
			BLR,
		};
		run_parity_prog("iter3-tlb-fastfill-served-loop", sum_loop, 7,
		                true, 0x2u, true, 0x2u,
		                0xC0000000u, 1u, 0u, P1_EA + 0xff4u, 0u, 0u, 0u,
		                true, true, false, true);

		/* 7. Loop-exit parity (add. + rev_cancel normal exit) */
		run_parity_prog("normal-exit-add-dot-so1", lwz_add_dot, 5,
		                true, 0x2u, true, 0x2u,
		                0xC0000000u, 1u, (uint32_t)-6, P1_EA + 0xff4u, 1u, 0u, 0u,
		                true, true, false, true);
		run_parity_prog("normal-exit-rev-cancel", rev_cancel_loop, 9,
		                true, 0x2u, true, 0x2u,
		                0x00000000u, 1u, 0u, P1_EA + 0xff4u, P1_EA + 0x100u, 0u, 0u,
		                true, true, true, true);

		/* 8. spcflags bailout parity (cross-thread spcflags during sink_cr_mem loop) */
		for (uint32_t so = 0u; so <= 1u; ++so) {
			s_jit_self_loop_sink_cr_mem = 1;
			s_sl_sink_cr_mem_mutant_drop_sentinel = false;
			s_sl_sink_cr_mem_mutant_drop_mat = false;
			s_sl_sink_cr_mem_test_allow_mut_flags = false;
			s_xlfh_test_drop = -1;

			clear_htab();
			install_pte(P1_EA, P1_PA >> 12, 0x2u);
			put_low(P1_PA, 0x12345678u);
			const uint32_t cmpw_cr0 = (31u << 26) | (0u << 23) | (3u << 16) | (5u << 11) | (0u << 1);
			const uint32_t spc_loop[] = {
				D(32, 6, 4, 0),    /* lwz r6, 0(r4) */
				D(14, 3, 3, 1),    /* addi r3, r3, 1 */
				cmpw_cr0,          /* cmpw cr0, r3, r5 */
				BC(12, 0, -12),    /* blt cr0, loop_top */
				BLR,
			};
			for (int k = 0; k < 5; ++k)
				put_ram(CODE_A + (uint32_t)k * 4u, spc_loop[k]);
			put_ram(SENTINEL, 0x00000000u);
			flush_caches();

			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(1) / 4] = base + (uint32_t)size - 0x4000u;
			raw[PPCR_GPR(3) / 4] = 0u;
			raw[PPCR_GPR(4) / 4] = P1_EA;
			raw[PPCR_GPR(5) / 4] = 0x20000000u;
			raw[PPCR_GPR(6) / 4] = 0u;
			raw[PPCR_CR / 4] = 0x00000000u;
			((uint8_t *)raw)[PPCR_XER_SO] = (uint8_t)so;
			raw[PPCR_LR / 4] = SENTINEL;
			raw[PPCR_PC / 4] = CODE_A;
			raw[PPCR_SPCFLAGS / 4] = 0u;
			raw[PPCR_MSR / 4] = 0x00000010u;
			h->clear_fault_regs(h->ctx);

			bool bail_ok = true;
			{
				volatile uint32_t stop_flag = 0u;
				const uint64_t exec_before = s_sl_sink_cr_mem_exec;
				SlSinkCrMemSpcThreadArgs args = {
					&s_sl_sink_cr_mem_exec, exec_before,
					(volatile uint32_t *)&raw[PPCR_SPCFLAGS / 4],
					&stop_flag
				};
				pthread_t tid;
				if (pthread_create(&tid, NULL, sl_sink_cr_mem_spc_raiser, &args) == 0) {
					h->exec(h->ctx, CODE_A);
					__atomic_store_n(&stop_flag, 1u, __ATOMIC_RELEASE);
					pthread_join(tid, NULL);
					const uint32_t cr0 = raw[PPCR_CR / 4] >> 28;
					const uint32_t r3v = raw[PPCR_GPR(3) / 4];
					const uint32_t r6v = raw[PPCR_GPR(6) / 4];
					const uint32_t pcv = raw[PPCR_PC / 4];
					bail_ok = (pcv == CODE_A) && (r3v >= 1u && r3v < 0x20000000u) &&
					          (r6v == 0x12345678u) && (cr0 == (0x8u | so));
					if (!bail_ok) {
						fprintf(stderr,
						        "[JIT-SL-SINK-CR-MEM] DETAIL case=spcflags-bail-so%u "
						        "pc=%08x r3=%u r6=%08x cr0=%x\n",
						        so, pcv, r3v, r6v, cr0);
					}
				} else {
					bail_ok = false;
				}
			}
			require(bail_ok, so ? "spcflags-bail-so1" : "spcflags-bail-so0");
		}

		/* 9. Verify default mode (trace_exec=false) emits 0 exec-counter insns (-28 B)
		 *    and leaves s_sl_sink_cr_mem_exec untouched while keeping exact parity. */
		{
			const uint32_t cmpw_cr0 = (31u << 26) | (0u << 23) | (3u << 16) | (5u << 11) | (0u << 1);
			const uint32_t prog[] = {
				D(32, 6, 4, 0),    /* lwz r6, 0(r4) */
				D(14, 4, 4, 4),    /* addi r4, r4, 4 */
				D(14, 3, 3, 1),    /* addi r3, r3, 1 */
				cmpw_cr0,          /* cmpw cr0, r3, r5 */
				BC(12, 0, -16),    /* blt cr0, loop_top */
				BLR,
			};
			size_t sz_off = 0, sz_on = 0;
			uint64_t exec_delta_off = 0, exec_delta_on = 0;
			uint32_t r6_off = 0, r6_on = 0;
			uint32_t cr_off = 0, cr_on = 0;
			bool comp_ok = true;
			for (int te = 0; te <= 1; ++te) {
				s_jit_self_loop_sink_cr_mem = 1;
				s_sl_sink_cr_mem_trace_exec = (te != 0);
				s_sl_sink_cr_mem_mutant_drop_sentinel = false;
				s_sl_sink_cr_mem_mutant_drop_mat = false;
				s_sl_sink_cr_mem_test_allow_mut_flags = false;
				s_xlfh_test_drop = -1;
				clear_htab();
				install_pte(P1_EA, P1_PA >> 12, 0x2u);
				for (uint32_t off = 0; off < 32u; off += 4u)
					put_low(P1_PA + off, 0x33000000u | (off >> 2));
				for (int k = 0; k < 6; ++k)
					put_ram(CODE_A + (uint32_t)k * 4u, prog[k]);
				put_ram(SENTINEL, 0x00000000u);
				flush_caches();
				memset(raw, 0, PPCR_MSR);
				raw[PPCR_GPR(1) / 4] = base + (uint32_t)size - 0x4000u;
				raw[PPCR_GPR(3) / 4] = 0u;
				raw[PPCR_GPR(4) / 4] = P1_EA;
				raw[PPCR_GPR(5) / 4] = 5u;
				raw[PPCR_GPR(6) / 4] = 0u;
				raw[PPCR_CR / 4] = 0x00000000u;
				raw[PPCR_LR / 4] = SENTINEL;
				raw[PPCR_PC / 4] = CODE_A;
				raw[PPCR_MSR / 4] = 0x00000010u;
				h->clear_fault_regs(h->ctx);
				ppc_jit_block blk = {};
				ppc_jit_aarch64_xlate_prepare(CODE_A, (CODE_A & 0xfffff000u) | 1u, ram + (CODE_A - base));
				const bool c = ppc_jit_aarch64_compile(CODE_A, ram, size, &blk) && blk.code;
				ppc_jit_aarch64_xlate_done(CODE_A, (CODE_A & 0xfffff000u) | 1u);
				comp_ok &= c;
				const uint64_t e0 = s_sl_sink_cr_mem_exec;
				if (c)
					h->exec(h->ctx, CODE_A);
				const uint64_t ed = s_sl_sink_cr_mem_exec - e0;
				if (te == 0) {
					sz_off = blk.code_size;
					exec_delta_off = ed;
					r6_off = raw[PPCR_GPR(6) / 4];
					cr_off = raw[PPCR_CR / 4];
				} else {
					sz_on = blk.code_size;
					exec_delta_on = ed;
					r6_on = raw[PPCR_GPR(6) / 4];
					cr_on = raw[PPCR_CR / 4];
				}
			}
			const bool no_counter_ok = comp_ok && exec_delta_off == 0u && exec_delta_on >= 1u &&
			                           sz_on > sz_off && (sz_on - sz_off) <= 28u &&
			                           (sz_on - sz_off) >= 16u &&
			                           r6_off == r6_on && cr_off == cr_on;
			if (!no_counter_ok) {
				fprintf(stderr,
				        "[JIT-SL-SINK-CR-MEM] DETAIL case=default-no-exec-counter "
				        "comp=%d sz_off=%zu sz_on=%zu exec_off=%llu exec_on=%llu "
				        "r6=%08x/%08x cr=%08x/%08x\n",
				        (int)comp_ok, sz_off, sz_on,
				        (unsigned long long)exec_delta_off, (unsigned long long)exec_delta_on,
				        r6_off, r6_on, cr_off, cr_on);
			}
			require(no_counter_ok, "default-no-exec-counter");
		}
	}

	/* Restore switches. */
	s_jit_self_loop_persist = saved_sl;
	s_jit_self_loop_sink_cr_mem = saved_sink_cr_mem;
	s_sl_sink_cr_mem_trace_exec = saved_trace_exec;
	s_sl_sink_cr_mem_mutant_drop_sentinel = saved_drop_sentinel;
	s_sl_sink_cr_mem_mutant_drop_mat = saved_drop_mat;
	s_sl_sink_cr_mem_test_allow_mut_flags = saved_allow_mut_flags;
	s_xlfh_test_drop = saved_xlfh;
	s_xl_fast_hit = saved_fast_hit;
	s_xl_fast_tight = saved_fast_tight;
	s_xl_cold_flush = saved_cold_flush;
	s_xl_hot_cold = saved_hot_cold;
	s_xl_ool_legacy = saved_ool_legacy;
	ns_xlate_jit_test_data = saved_td;
	flush_caches();
	return all_ok;
}
#endif
