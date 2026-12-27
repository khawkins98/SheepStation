/* Round 3 Track 3.4: real-PTE XLATE regression & Required-RED mutant suite
 * for 2-page mapped-RAM lmw/stmw straddles (`NS_JIT_XLATE_STRADDLE`, asset-free,
 * no boot; NS_TEST_JIT_XLATE_STRADDLE=1). */

#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" {
extern guest_xlate_status_t (*ns_xlate_jit_test_data)(uint32_t ea, uint32_t width, bool store,
                                                      uint32_t msr, uint8_t **host);
void ns_xlate_jit_test_counts(uint64_t out[4]);
uint64_t ns_xlate_multi_straddle_c(uint32_t ea, uint32_t desc, powerpc_registers *rstate);
}

bool ppc_jit_aarch64_test_xlate_straddle(uint8_t *ram, size_t size, powerpc_registers *regs,
                                         const ppc_jit_xlate_stwcx_host *h)
{
	if (!ram || !regs || !h || !h->low_ram || !h->exec || !h->inv_cache ||
	    !h->set_pte_rw || !h->clear_fault_regs || !h->read_fault_regs ||
	    h->low_size < 0x00300000u)
		return false;

	const uint32_t base = jit_ram_guest_base(ram);
	const uint32_t P1_EA = 0x10012000u;
	const uint32_t P2_EA = 0x10013000u;
	const uint32_t P1_PA = 0x00200000u;
	const uint32_t P2_PA = 0x00250000u; /* deliberately non-contiguous from P1_PA */
	const uint32_t POISON_PA = P1_PA + 0x1000u;
	const uint32_t SDR1 = 0x00f00000u;
	const uint32_t VSID_BASE = 0x00123456u;
	const uint32_t CODE_A = base + 0x4000u;
	const uint32_t CODE_B = base + 0x4200u;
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
		guest_xlate_flush_all("xlate-straddle");
		memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
		ns_xlate_jit_tlb_clear_meta();
		ppc_jit_aarch64_flush();
		h->inv_cache(h->ctx);
	};
	auto seed_poison = [&]() {
		for (uint32_t off = 0; off < 0x1000u; off += 4u)
			put_low(POISON_PA + off, 0xDEAD0000u | (off >> 2));
	};
	auto check_poison = [&]() -> bool {
		for (uint32_t off = 0; off < 0x1000u; off += 4u)
			if (get_low(POISON_PA + off) != (0xDEAD0000u | (off >> 2)))
				return false;
		return true;
	};

	(void)jit_xlate_straddle_enabled();
	(void)ns_jit_multi_xlate_fast_enabled();
	(void)ns_xl_fast_hit_enabled();
	(void)ns_xl_fast_tight_enabled();
	(void)ns_xl_cold_flush_enabled();
	(void)ns_xl_hot_cold_enabled();
	const int saved_straddle = s_xl_straddle;
	const int saved_multi = s_xl_multi_fast;
	const int saved_fast_hit = s_xl_fast_hit;
	const int saved_fast_tight = s_xl_fast_tight;
	const int saved_cold_flush = s_xl_cold_flush;
	const int saved_hot_cold = s_xl_hot_cold;
	const int saved_mut = s_xl_straddle_mutant;
	const bool saved_allow_dsi = s_xl_multi_test_allow_dsi_route;
	auto saved_td = ns_xlate_jit_test_data;
	ns_xlate_jit_test_data = NULL;
	s_xl_multi_test_allow_dsi_route = true;

	bool all_ok = true;
	auto require = [&](bool cond, const char *name) {
		if (!cond)
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] FAIL case=%s\n", name);
		all_ok &= cond;
		return cond;
	};

	auto D = [](uint32_t opc, uint32_t rt, uint32_t ra, int32_t d) -> uint32_t {
		return (opc << 26) | ((rt & 31u) << 21) | ((ra & 31u) << 16) | ((uint32_t)d & 0xffffu);
	};
	auto B_rel = [](uint32_t from, uint32_t to) -> uint32_t {
		return 0x48000000u | ((to - from) & 0x03fffffcu);
	};

	/* 1. Aligned non-contiguous 2-page stmw + lmw across STRADDLE={0,1} */
	{
		uint32_t regs_ref[2][PPCR_MSR / 4 + 1] = {};
		uint8_t p1_ref[0x1000] = {}, p2_ref[0x1000] = {};
		for (int mode = 0; mode <= 1; ++mode) {
			s_xl_straddle = mode;
			s_xl_multi_fast = 1;
			s_xl_fast_hit = 1;
			s_xl_fast_tight = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;
			s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;

			clear_htab();
			install_pte(P1_EA, P1_PA >> 12, 0x2u);
			install_pte(P2_EA, P2_PA >> 12, 0x2u);
			memset(h->low_ram + P1_PA, 0x11, 0x1000u);
			memset(h->low_ram + P2_PA, 0x22, 0x1000u);
			seed_poison();
			flush_caches();

			/* Block A: mutate r1, r2, compare r3 < -1 (LT=1), stmw r1, 0(r4),
			 * blt +8 (checks NZCV across stmw), addi r11,r11,1, addi r11,r11,10, b SENTINEL */
			put_ram(CODE_A + 0x00u, D(14, 1, 1, -16));
			put_ram(CODE_A + 0x04u, D(14, 2, 2, 32));
			put_ram(CODE_A + 0x08u, D(11, 0, 3, -1));     /* cmpwi cr0, r3, -1 */
			put_ram(CODE_A + 0x0cu, D(47, 1, 4, 0));      /* stmw r1, 0(r4) */
			put_ram(CODE_A + 0x10u, 0x41800008u);         /* blt cr0, +8 */
			put_ram(CODE_A + 0x14u, D(14, 11, 11, 1));    /* skipped */
			put_ram(CODE_A + 0x18u, D(14, 11, 11, 10));   /* executed in same block */
			put_ram(CODE_A + 0x1cu, B_rel(CODE_A + 0x1cu, SENTINEL));

			/* Block B: clear r1,r2,r5..r31, then lmw r1, 0(r4), branch EQ +8, addi r12,r12,20 */
			uint32_t off = 0;
			for (uint32_t r = 1; r < 32; ++r) {
				if (r == 4u) continue;
				put_ram(CODE_B + off, D(14, r, 0, 0));
				off += 4u;
			}
			put_ram(CODE_B + off, D(11, 0, 4, 0)); /* cmpwi cr0, r4, 0 (EQ=0) */
			off += 4u;
			put_ram(CODE_B + off, D(46, 1, 4, 0)); /* lmw r1, 0(r4) */
			off += 4u;
			put_ram(CODE_B + off, 0x40820008u);    /* bne cr0, +8 */
			off += 4u;
			put_ram(CODE_B + off, D(14, 12, 12, 1)); /* skipped */
			off += 4u;
			put_ram(CODE_B + off, D(14, 12, 12, 20)); /* executed in same block */
			off += 4u;
			put_ram(CODE_B + off, B_rel(CODE_B + off, SENTINEL));
			put_ram(SENTINEL, 0x00000000u);

			memset(raw, 0, PPCR_MSR);
			for (uint32_t r = 0; r < 32u; ++r)
				raw[PPCR_GPR(r) / 4] = 0xAA000000u + r * 0x0101u;
			raw[PPCR_GPR(3) / 4] = (uint32_t)-5;
			raw[PPCR_GPR(4) / 4] = P1_EA + 0xfe0u; /* 8 words on P1, 23 words on P2 */
			raw[PPCR_GPR(11) / 4] = 100u;
			raw[PPCR_GPR(12) / 4] = 200u;
			raw[PPCR_LR / 4] = SENTINEL;
			raw[PPCR_PC / 4] = CODE_A;
			raw[PPCR_MSR / 4] = 0x00000010u;
			h->clear_fault_regs(h->ctx);

			uint64_t c0[4] = {}, c1[4] = {};
			const uint64_t hits0 = s_xl_straddle_hits;
			ns_xlate_jit_test_counts(c0);
			h->exec(h->ctx, CODE_A);
			uint32_t stmw_regs[PPCR_MSR / 4 + 1] = {};
			memcpy(stmw_regs, raw, PPCR_MSR + 4);
			raw[PPCR_PC / 4] = CODE_B;
			h->exec(h->ctx, CODE_B);
			ns_xlate_jit_test_counts(c1);
			const uint64_t hits_delta = s_xl_straddle_hits - hits0;
			const uint64_t miss_delta = c1[0] - c0[0];
			const uint64_t slow_delta = c1[3] - c0[3];

			if (mode == 0) {
				memcpy(regs_ref[0], stmw_regs, sizeof(stmw_regs));
				memcpy(regs_ref[1], raw, PPCR_MSR + 4);
				memcpy(p1_ref, h->low_ram + P1_PA, 0x1000u);
				memcpy(p2_ref, h->low_ram + P2_PA, 0x1000u);
				require(slow_delta >= 2u, "aligned-off-slow");
			} else {
				const bool ok_a =
					memcmp(stmw_regs, regs_ref[0], sizeof(stmw_regs)) == 0 &&
					memcmp(raw, regs_ref[1], PPCR_MSR + 4) == 0 &&
					memcmp(h->low_ram + P1_PA, p1_ref, 0x1000u) == 0 &&
					memcmp(h->low_ram + P2_PA, p2_ref, 0x1000u) == 0 &&
					check_poison() &&
					stmw_regs[PPCR_GPR(11) / 4] == 110u &&
					raw[PPCR_GPR(12) / 4] == 220u &&
					hits_delta == 2u && miss_delta == 0u && slow_delta == 0u;
				const char *cname = "straddle-aligned";
				if (require(ok_a, cname))
					fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=%s PASS hits=%llu miss=%llu slow=%llu\n",
					        cname, (unsigned long long)hits_delta,
					        (unsigned long long)miss_delta, (unsigned long long)slow_delta);
				else
					fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] DETAIL case=%s stmw_eq=%d raw_eq=%d p1_eq=%d p2_eq=%d poison=%d r11=%u r12=%u hits=%llu miss=%llu slow=%llu\n",
					        cname,
					        memcmp(stmw_regs, regs_ref[0], sizeof(stmw_regs)) == 0,
					        memcmp(raw, regs_ref[1], PPCR_MSR + 4) == 0,
					        memcmp(h->low_ram + P1_PA, p1_ref, 0x1000u) == 0,
					        memcmp(h->low_ram + P2_PA, p2_ref, 0x1000u) == 0,
					        check_poison(),
					        raw[PPCR_GPR(11) / 4], raw[PPCR_GPR(12) / 4],
					        (unsigned long long)hits_delta, (unsigned long long)miss_delta, (unsigned long long)slow_delta);
			}
		}
	}

	/* 2. Unaligned (ea & 3 != 0) 2-page non-contiguous stmw + lmw */
	{
		const uint32_t offs[] = { 0xff9u, 0xffdu, 0xfffu };
		for (size_t oi = 0; oi < sizeof(offs) / sizeof(offs[0]); ++oi) {
			uint32_t regs_off[PPCR_MSR / 4 + 1] = {};
			uint8_t p1_off[0x1000] = {}, p2_off[0x1000] = {};
			for (int mode = 0; mode <= 1; ++mode) {
				s_xl_straddle = mode;
				s_xl_multi_fast = 1;
				s_xl_fast_hit = 1;
				s_xl_fast_tight = 1;
				s_xl_cold_flush = 1;
				s_xl_hot_cold = 1;
				s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;

				clear_htab();
				install_pte(P1_EA, P1_PA >> 12, 0x2u);
				install_pte(P2_EA, P2_PA >> 12, 0x2u);
				memset(h->low_ram + P1_PA, 0x55, 0x1000u);
				memset(h->low_ram + P2_PA, 0x66, 0x1000u);
				seed_poison();
				flush_caches();

				put_ram(CODE_A + 0x00u, D(47, 28, 4, 0)); /* stmw r28, 0(r4) */
				put_ram(CODE_A + 0x04u, D(14, 28, 0, 0));
				put_ram(CODE_A + 0x08u, D(14, 29, 0, 0));
				put_ram(CODE_A + 0x0cu, D(14, 30, 0, 0));
				put_ram(CODE_A + 0x10u, D(14, 31, 0, 0));
				put_ram(CODE_A + 0x14u, D(46, 28, 4, 0)); /* lmw r28, 0(r4) */
				put_ram(CODE_A + 0x18u, B_rel(CODE_A + 0x18u, SENTINEL));
				put_ram(SENTINEL, 0x00000000u);

				memset(raw, 0, PPCR_MSR);
				raw[PPCR_GPR(4) / 4] = P1_EA + offs[oi];
				raw[PPCR_GPR(28) / 4] = 0x12345678u + (uint32_t)oi;
				raw[PPCR_GPR(29) / 4] = 0x9abcdef0u;
				raw[PPCR_GPR(30) / 4] = 0x0fedcba9u;
				raw[PPCR_GPR(31) / 4] = 0xdeadbeefu;
				raw[PPCR_PC / 4] = CODE_A;
				raw[PPCR_MSR / 4] = 0x00000010u;
				h->clear_fault_regs(h->ctx);

				uint64_t c0[4] = {}, c1[4] = {};
				const uint64_t hits0 = s_xl_straddle_hits;
				ns_xlate_jit_test_counts(c0);
				h->exec(h->ctx, CODE_A);
				ns_xlate_jit_test_counts(c1);
				if (mode == 0) {
					memcpy(regs_off, raw, PPCR_MSR + 4);
					memcpy(p1_off, h->low_ram + P1_PA, 0x1000u);
					memcpy(p2_off, h->low_ram + P2_PA, 0x1000u);
				} else {
					const bool ok_u =
						memcmp(raw, regs_off, PPCR_MSR + 4) == 0 &&
						memcmp(h->low_ram + P1_PA, p1_off, 0x1000u) == 0 &&
						memcmp(h->low_ram + P2_PA, p2_off, 0x1000u) == 0 &&
						check_poison() &&
						raw[PPCR_GPR(28) / 4] == 0x12345678u + (uint32_t)oi &&
						raw[PPCR_GPR(31) / 4] == 0xdeadbeefu &&
						(s_xl_straddle_hits - hits0) == 2u &&
						(c1[0] - c0[0]) == 0u && (c1[3] - c0[3]) == 0u;
					char cname[48];
					snprintf(cname, sizeof(cname), "straddle-unaligned-%03x", offs[oi]);
					if (require(ok_u, cname))
						fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=%s PASS hits=2 slow=0\n", cname);
				}
			}
		}
	}

	/* 3. Live RA registers (X21..X28), live FPR, and NZCV across straddle hit */
	{
		uint32_t regs_off[PPCR_MSR / 4 + 1] = {};
		uint64_t f1_off = 0;
		for (int mode = 0; mode <= 1; ++mode) {
			s_xl_straddle = mode;
			s_xl_multi_fast = 1;
			s_xl_fast_hit = 1;
			s_xl_fast_tight = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;
			s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;

			clear_htab();
			install_pte(P1_EA, P1_PA >> 12, 0x2u);
			install_pte(P2_EA, P2_PA >> 12, 0x2u);
			for (uint32_t i = 0; i < 12u; ++i) {
				const uint32_t pa = (i < 4u) ? (P1_PA + 0xff0u + i * 4u) : (P2_PA + (i - 4u) * 4u);
				put_low(pa, 0x77000001u + i);
			}
			/* Store an IEEE double at P1_PA + 0x100 for lfd f1 */
			put_low(P1_PA + 0x100u, 0x400921fbu);
			put_low(P1_PA + 0x104u, 0x54442d18u);
			flush_caches();

			/* Touch r5..r8 (live RA before & after), lfd f1 (live Q reg), touch r20..r23
			 * (will be overwritten in RA by lmw r20!), cmpwi cr0, r5, 0 (GT=1),
			 * lmw r20, 0(r4), ble +8, addi r9, r20, 1, add r9, r9, r21, add r9, r9, r5 */
			put_ram(CODE_A + 0x00u, D(14, 5, 5, 1));
			put_ram(CODE_A + 0x04u, D(14, 6, 6, 2));
			put_ram(CODE_A + 0x08u, D(50, 1, 10, 0));     /* lfd f1, 0(r10) */
			put_ram(CODE_A + 0x0cu, D(14, 20, 0, 0x1111));
			put_ram(CODE_A + 0x10u, D(14, 21, 0, 0x2222));
			put_ram(CODE_A + 0x14u, D(11, 0, 5, 0));      /* cmpwi cr0, r5, 0 (GT=1) */
			put_ram(CODE_A + 0x18u, D(46, 20, 4, 0));     /* lmw r20, 0(r4) */
			put_ram(CODE_A + 0x1cu, 0x40810008u);         /* ble cr0, +8 (not taken) */
			put_ram(CODE_A + 0x20u, D(14, 9, 20, 1));     /* r9 = r20 + 1 */
			put_ram(CODE_A + 0x24u, (31u << 26) | (9u << 21) | (9u << 16) | (21u << 11) | (266u << 1)); /* add r9,r9,r21 */
			put_ram(CODE_A + 0x28u, (31u << 26) | (9u << 21) | (9u << 16) | (5u << 11) | (266u << 1));  /* add r9,r9,r5 */
			put_ram(CODE_A + 0x2cu, B_rel(CODE_A + 0x2cu, SENTINEL));
			put_ram(SENTINEL, 0x00000000u);

			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(4) / 4] = P1_EA + 0xff0u;
			raw[PPCR_GPR(5) / 4] = 10u;
			raw[PPCR_GPR(6) / 4] = 20u;
			raw[PPCR_GPR(10) / 4] = P1_EA + 0x100u;
			raw[PPCR_PC / 4] = CODE_A;
			raw[PPCR_MSR / 4] = 0x00002010u; /* FP=1, DR=1 */
			h->clear_fault_regs(h->ctx);

			uint64_t c0[4] = {}, c1[4] = {};
			const uint64_t hits0 = s_xl_straddle_hits;
			ns_xlate_jit_test_counts(c0);
			h->exec(h->ctx, CODE_A);
			ns_xlate_jit_test_counts(c1);
			uint64_t f1_bits = 0;
			memcpy(&f1_bits, (const uint8_t *)regs + PPCR_FPR(1), sizeof(f1_bits));
			if (mode == 0) {
				memcpy(regs_off, raw, PPCR_MSR + 4);
				f1_off = f1_bits;
			} else {
				const bool ok_ra =
					memcmp(raw, regs_off, PPCR_MSR + 4) == 0 &&
					f1_bits == f1_off && f1_bits == 0x400921fb54442d18ULL &&
					raw[PPCR_GPR(9) / 4] == (0x77000001u + 1u + 0x77000002u + 11u) &&
					(s_xl_straddle_hits - hits0) == 1u && (c1[3] - c0[3]) == 0u;
				if (require(ok_ra, "straddle-live-ra-nzcv-fpr"))
					fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=straddle-live-ra-nzcv-fpr PASS r9=%08x\n",
					        raw[PPCR_GPR(9) / 4]);
			}
		}
	}

	/* 4. Page-1 RW / Page-2 RO stmw DSI fault: zero Page-1 PTE C/R & RAM mutation in
	 *    ns_xlate_multi_straddle_c + exact JIT DAR/DSISR/SRR0 parity (=1 vs =0). */
	{
		clear_htab();
		const uint32_t pte0_pa = install_pte(P1_EA, P1_PA >> 12, 0x2u); /* RW, R=0, C=0 */
		const uint32_t pte1_pa = install_pte(P2_EA, P2_PA >> 12, 0x3u); /* RO, R=0, C=0 */
		const uint32_t pte0_init = get_low(pte0_pa);
		const uint32_t pte1_init = get_low(pte1_pa);
		memset(h->low_ram + P1_PA, 0x3a, 0x1000u);
		memset(h->low_ram + P2_PA, 0x4b, 0x1000u);
		uint8_t p1_snap[0x1000];
		memcpy(p1_snap, h->low_ram + P1_PA, 0x1000u);
		flush_caches();

		/* Direct C helper atomicity check on real HTAB */
		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(28) / 4] = 0x11112222u;
		raw[PPCR_GPR(29) / 4] = 0x33334444u;
		raw[PPCR_GPR(30) / 4] = 0x55556666u;
		raw[PPCR_GPR(31) / 4] = 0x77778888u;
		raw[PPCR_MSR / 4] = 0x00000010u;
		const uint64_t rc_direct = ns_xlate_multi_straddle_c(P1_EA + 0xff8u, 28u | 0x20u, regs);
		const bool ok_atom = (rc_direct == 1u) &&
		                     (get_low(pte0_pa) == pte0_init) &&
		                     (get_low(pte1_pa) == pte1_init) &&
		                     (memcmp(h->low_ram + P1_PA, p1_snap, 0x1000u) == 0);
		if (require(ok_atom, "stmw-p2-ro-nopte-mutate"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=stmw-p2-ro-nopte-mutate PASS\n");

		uint32_t dsisr_m[2] = {}, dar_m[2] = {}, srr0_m[2] = {};
		uint8_t p1_end[2][0x1000] = {};
		for (int mode = 0; mode <= 1; ++mode) {
			s_xl_straddle = mode;
			s_xl_multi_fast = 1;
			s_xl_fast_hit = 1;
			s_xl_fast_tight = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;
			s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;

			clear_htab();
			install_pte(P1_EA, P1_PA >> 12, 0x2u);
			install_pte(P2_EA, P2_PA >> 12, 0x3u); /* RO */
			memset(h->low_ram + P1_PA, 0x3a, 0x1000u);
			memset(h->low_ram + P2_PA, 0x4b, 0x1000u);
			flush_caches();

			put_ram(CODE_A + 0x00u, D(47, 28, 4, 0)); /* stmw r28, 0(r4) */
			put_ram(CODE_A + 0x04u, B_rel(CODE_A + 0x04u, SENTINEL));
			put_ram(SENTINEL, 0x00000000u);

			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(4) / 4] = P1_EA + 0xff8u;
			raw[PPCR_GPR(28) / 4] = 0x11112222u;
			raw[PPCR_GPR(29) / 4] = 0x33334444u;
			raw[PPCR_GPR(30) / 4] = 0x55556666u;
			raw[PPCR_GPR(31) / 4] = 0x77778888u;
			raw[PPCR_PC / 4] = CODE_A;
			raw[PPCR_MSR / 4] = 0x00000010u;
			h->clear_fault_regs(h->ctx);
			h->exec(h->ctx, CODE_A);
			uint32_t srr1_unused = 0;
			h->read_fault_regs(h->ctx, &dsisr_m[mode], &dar_m[mode], &srr0_m[mode], &srr1_unused);
			memcpy(p1_end[mode], h->low_ram + P1_PA, 0x1000u);
		}
		const bool ok_ro =
			(dsisr_m[1] == 0x0a000000u) && (dar_m[1] == P2_EA) && (srr0_m[1] == CODE_A) &&
			(dsisr_m[1] == dsisr_m[0]) && (dar_m[1] == dar_m[0]) && (srr0_m[1] == srr0_m[0]) &&
			(memcmp(p1_end[1], p1_end[0], 0x1000u) == 0);
		if (require(ok_ro, "stmw-p2-ro-dsi"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=stmw-p2-ro-dsi PASS dsisr=%08x dar=%08x srr0=%08x\n",
			        dsisr_m[1], dar_m[1], srr0_m[1]);
	}

	/* 5. Page-1 RW / Page-2 unmapped lmw rd<=2 DSI: pre-fault r1/r2 exact across straddle */
	{
		for (uint32_t ra_reg : {4u, 1u}) {
			uint32_t r1_m[2] = {}, r2_m[2] = {}, dsisr_m[2] = {}, dar_m[2] = {}, srr0_m[2] = {};
			for (int mode = 0; mode <= 1; ++mode) {
				s_xl_straddle = mode;
				s_xl_multi_fast = 1;
				s_xl_fast_hit = 1;
				s_xl_fast_tight = 1;
				s_xl_cold_flush = 1;
				s_xl_hot_cold = 1;
				s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;

				clear_htab();
				install_pte(P1_EA, P1_PA >> 12, 0x2u);
				/* P2_EA intentionally unmapped */
				for (uint32_t i = 0; i < 8u; ++i)
					put_low(P1_PA + 0xfe0u + i * 4u, 0x99000001u + i);
				flush_caches();

				/* Pre-compile B then A so A direct-chains to B with dirty W6/W7. */
				put_ram(CODE_A + 0x00u, D(14, 1, 1, -32));
				put_ram(CODE_A + 0x04u, D(14, 2, 2, (ra_reg == 1u) ? -32 : 64));
				put_ram(CODE_A + 0x08u, B_rel(CODE_A + 0x08u, CODE_B));
				put_ram(CODE_B + 0x00u, D(46, 1, ra_reg, 0)); /* lmw r1, 0(r4/r1) */
				put_ram(CODE_B + 0x04u, B_rel(CODE_B + 0x04u, SENTINEL));
				put_ram(SENTINEL, 0x00000000u);

				ppc_jit_block blkB = {}, blkA = {};
				const uint32_t xl_key = (CODE_A & 0xfffff000u) | 1u;
				ppc_jit_aarch64_xlate_prepare(CODE_B, xl_key, ram + (CODE_B & 0xfffff000u) - base);
				bool okB = ppc_jit_aarch64_compile(CODE_B, ram, size, &blkB) && blkB.code;
				ppc_jit_aarch64_xlate_done(CODE_B, xl_key);
				ppc_jit_aarch64_xlate_prepare(CODE_A, xl_key, ram + (CODE_A & 0xfffff000u) - base);
				bool okA = ppc_jit_aarch64_compile(CODE_A, ram, size, &blkA) && blkA.code;
				ppc_jit_aarch64_xlate_done(CODE_A, xl_key);
				if (!okA || !okB) return false;

				memset(raw, 0, PPCR_MSR);
				if (ra_reg == 4u) {
					raw[PPCR_GPR(1) / 4] = 0xCAFE1000u;
					raw[PPCR_GPR(2) / 4] = 0xBEEF2000u;
					raw[PPCR_GPR(4) / 4] = P1_EA + 0xfe0u;
				} else {
					raw[PPCR_GPR(1) / 4] = P1_EA + 0xfe0u + 32u;
					raw[PPCR_GPR(2) / 4] = 0xBEEF2000u;
				}
				raw[PPCR_PC / 4] = CODE_A;
				raw[PPCR_MSR / 4] = 0x00000010u;
				h->clear_fault_regs(h->ctx);
				put_low(h->kdp + 8u, 0xfeedfaceu);

				h->exec(h->ctx, CODE_A);
				uint32_t srr1_unused = 0;
				h->read_fault_regs(h->ctx, &dsisr_m[mode], &dar_m[mode], &srr0_m[mode], &srr1_unused);
				r1_m[mode] = raw[PPCR_GPR(11) / 4];
				r2_m[mode] = get_low(h->kdp + 8u);
			}
			const char *cname = (ra_reg == 4u) ? "lmw-r1-unmapped-p2-dsi" : "lmw-r1-ra-unmapped-p2-dsi";
			const bool ok_u =
				(dsisr_m[1] == 0x40000000u) && (dar_m[1] == P2_EA) && (srr0_m[1] == CODE_B) &&
				(r1_m[1] == 0x99000001u) && (r2_m[1] == 0x99000002u) &&
				(r1_m[1] == r1_m[0]) && (r2_m[1] == r2_m[0]) &&
				(dsisr_m[1] == dsisr_m[0]) && (dar_m[1] == dar_m[0]) && (srr0_m[1] == srr0_m[0]);
			if (require(ok_u, cname))
				fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=%s PASS r1=%08x r2=%08x dar=%08x\n",
				        cname, r1_m[1], r2_m[1], dar_m[1]);
			else
				fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] DETAIL case=%s m0=(r1=%08x r2=%08x dsisr=%08x dar=%08x srr0=%08x) m1=(r1=%08x r2=%08x dsisr=%08x dar=%08x srr0=%08x)\n",
				        cname, r1_m[0], r2_m[0], dsisr_m[0], dar_m[0], srr0_m[0],
				        r1_m[1], r2_m[1], dsisr_m[1], dar_m[1], srr0_m[1]);
		}
	}

	/* 6. 32-bit EA wrap (0xfffffff8 + 16) rejected by ns_xlate_multi_straddle_c with zero mutation */
	{
		clear_htab();
		install_pte(0x00000000u, P2_PA >> 12, 0x2u);
		memset(h->low_ram + P2_PA, 0xbb, 0x1000u);
		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(28) / 4] = 0x01020304u;
		raw[PPCR_GPR(29) / 4] = 0x05060708u;
		raw[PPCR_GPR(30) / 4] = 0x090a0b0cu;
		raw[PPCR_GPR(31) / 4] = 0x0d0e0f10u;
		raw[PPCR_MSR / 4] = 0x00000010u;
		const uint64_t slow0 = s_xl_straddle_slow;
		const uint64_t rc_st = ns_xlate_multi_straddle_c(0xfffffff8u, 28u | 0x20u, regs);
		const uint64_t rc_ld = ns_xlate_multi_straddle_c(0xfffffff8u, 28u, regs);
		const bool ok_w = (rc_st == 1u) && (rc_ld == 1u) &&
		                  (s_xl_straddle_slow - slow0) == 2u &&
		                  (raw[PPCR_GPR(28) / 4] == 0x01020304u);
		if (require(ok_w, "straddle-wrap-2gb-reject"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=straddle-wrap-2gb-reject PASS slow=%llu\n",
			        (unsigned long long)(s_xl_straddle_slow - slow0));
	}

	/* 7. Required-RED mutant: drop RA reload on lmw straddle -> reads stale RA regs */
	{
		s_xl_straddle = 1;
		s_xl_multi_fast = 1;
		s_xl_fast_hit = 1;
		s_xl_fast_tight = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		s_xl_straddle_mutant = XL_STRADDLE_MUT_DROP_RA_SYNC;

		clear_htab();
		install_pte(P1_EA, P1_PA >> 12, 0x2u);
		install_pte(P2_EA, P2_PA >> 12, 0x2u);
		flush_caches();
		put_low(P1_PA + 0xfe0u, 0xCAFEBABEu);
		put_low(P1_PA + 0xfe4u, 0xDEADBEEFu);
		put_ram(CODE_B + 0x00u, D(14, 1, 1, 0));  /* addi r1, r1, 0 (caches r1 in RA) */
		put_ram(CODE_B + 0x04u, D(14, 2, 2, 0));  /* addi r2, r2, 0 (caches r2 in RA) */
		put_ram(CODE_B + 0x08u, D(46, 1, 4, 0));  /* lmw r1, 0(r4) */
		put_ram(CODE_B + 0x0cu, D(14, 11, 1, 0)); /* addi r11, r1, 0 */
		put_ram(CODE_B + 0x10u, D(14, 12, 2, 0)); /* addi r12, r2, 0 */
		put_ram(CODE_B + 0x14u, B_rel(CODE_B + 0x14u, SENTINEL));
		put_ram(SENTINEL, 0x00000000u);

		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(1) / 4] = 0x11111111u;
		raw[PPCR_GPR(2) / 4] = 0x22222222u;
		raw[PPCR_GPR(4) / 4] = P1_EA + 0xfe0u;
		raw[PPCR_PC / 4] = CODE_B;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		h->exec(h->ctx, CODE_B);
		const bool lmw_mut_caught = (raw[PPCR_GPR(11) / 4] != 0xCAFEBABEu) &&
		                            (raw[PPCR_GPR(12) / 4] != 0xDEADBEEFu);

		s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;
		if (require(lmw_mut_caught, "mutant-drop-ra-sync-red"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=mutant-drop-ra-sync-red PASS (caught RED)\n");
		else
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] DETAIL case=mutant-drop-ra-sync-red lmw=%d(%08x,%08x)\n",
			        (int)lmw_mut_caught, raw[PPCR_GPR(11) / 4], raw[PPCR_GPR(12) / 4]);
	}

	/* 8. !multi_try RA-eviction hazard: touch r3..r14 (saturating 8 RA slots) before lmw r3, 0(r10)
	 * where r10 = P1_EA + 0xfd0 (12 words on P1, r15 faults on P2); calling ra_store mid-loop would
	 * evict and clobber RSTATE.gpr[10] before slow_exit replays lmw. */
	{
		const uint32_t EA_CROSS_12 = P1_EA + 0xfd0u;
		clear_htab();
		install_pte(P1_EA, P1_PA >> 12, 0x2u);
		for (uint32_t i = 0; i < 12u; ++i)
			put_low(P1_PA + 0xfd0u + i * 4u, 0x33330001u + i);

		s_xl_straddle = 0;
		s_xl_multi_fast = 0;
		s_xl_fast_hit = 1;
		s_xl_fast_tight = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;
		flush_caches();

		uint32_t off = 0;
		for (uint32_t rr = 3u; rr <= 14u; ++rr) {
			put_ram(CODE_B + off, D(14, rr, rr, (rr == 10u) ? 0 : 1));
			off += 4u;
		}
		const uint32_t lmw_pc = CODE_B + off;
		put_ram(lmw_pc, D(46, 3, 10, 0)); /* lmw r3, 0(r10) */
		put_ram(lmw_pc + 4u, B_rel(lmw_pc + 4u, SENTINEL));
		put_ram(SENTINEL, 0x00000000u);

		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(10) / 4] = EA_CROSS_12;
		raw[PPCR_PC / 4] = CODE_B;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		h->exec(h->ctx, CODE_B);
		uint32_t dsisr_nomulti = 0, dar_nomulti = 0, srr0_nomulti = 0, srr1_unused = 0;
		h->read_fault_regs(h->ctx, &dsisr_nomulti, &dar_nomulti, &srr0_nomulti, &srr1_unused);
		const bool ok_nomulti = (dsisr_nomulti == 0x40000000u) && (dar_nomulti == P2_EA) &&
		                        (srr0_nomulti == lmw_pc) && (raw[PPCR_GPR(10) / 4] == 0x33330008u);
		if (require(ok_nomulti, "lmw-r3-ra12-nomulti-dsi"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=lmw-r3-ra12-nomulti-dsi PASS r10=%08x dar=%08x srr0=%08x\n",
			        raw[PPCR_GPR(10) / 4], dar_nomulti, srr0_nomulti);
		else
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] DETAIL case=lmw-r3-ra12-nomulti-dsi r10=%08x dsisr=%08x dar=%08x srr0=%08x want_pc=%08x\n",
			        raw[PPCR_GPR(10) / 4], dsisr_nomulti, dar_nomulti, srr0_nomulti, lmw_pc);
	}

	/* 9. Genuine keep: route via GUEST_XLATE_APERTURE -> Page-2 DSI with live r10 base in RA */
	{
		static uint8_t *s_keep_p1_ptr = NULL;
		static uint32_t s_keep_p1_ea = 0;
		s_keep_p1_ptr = h->low_ram + P1_PA;
		s_keep_p1_ea = P1_EA;
		auto keep_ap_data = [](uint32_t ea, uint32_t width, bool /*store*/,
		                       uint32_t /*msr*/, uint8_t **host_out) -> guest_xlate_status_t {
			if ((ea & 0xfffff000u) == s_keep_p1_ea) {
				if (width > 4u)
					return GUEST_XLATE_APERTURE; /* routes straddle helper -> keep: */
				if (host_out)
					*host_out = s_keep_p1_ptr + (ea & 0xfffu);
				return GUEST_XLATE_OK;
			}
			return GUEST_XLATE_UNSERVED; /* P2_EA unmapped -> HTAB DSI */
		};

		const uint32_t EA_CROSS_12 = P1_EA + 0xfd0u;
		clear_htab();
		install_pte(P1_EA, P1_PA >> 12, 0x2u);
		for (uint32_t i = 0; i < 12u; ++i)
			put_low(P1_PA + 0xfd0u + i * 4u, 0x44440001u + i);

		s_xl_straddle = 1;
		s_xl_multi_fast = 1;
		s_xl_fast_hit = 1;
		s_xl_fast_tight = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		s_xl_straddle_mutant = XL_STRADDLE_MUT_NONE;
		ns_xlate_jit_test_data = +keep_ap_data;
		flush_caches();

		uint32_t off = 0;
		for (uint32_t rr = 3u; rr <= 14u; ++rr) {
			put_ram(CODE_B + off, D(14, rr, rr, (rr == 10u) ? 0 : 1));
			off += 4u;
		}
		const uint32_t lmw_pc = CODE_B + off;
		put_ram(lmw_pc, D(46, 3, 10, 0)); /* lmw r3, 0(r10) -> keep: -> P2 DSI */
		put_ram(lmw_pc + 4u, B_rel(lmw_pc + 4u, SENTINEL));
		put_ram(SENTINEL, 0x00000000u);

		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(10) / 4] = EA_CROSS_12;
		raw[PPCR_PC / 4] = CODE_B;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		h->exec(h->ctx, CODE_B);
		ns_xlate_jit_test_data = NULL;
		uint32_t dsisr_keep = 0, dar_keep = 0, srr0_keep = 0, srr1_unused = 0;
		h->read_fault_regs(h->ctx, &dsisr_keep, &dar_keep, &srr0_keep, &srr1_unused);
		const bool ok_keep = (dsisr_keep == 0x40000000u) && (dar_keep == P2_EA) &&
		                     (srr0_keep == lmw_pc) && (raw[PPCR_GPR(10) / 4] == 0x44440008u);
		if (require(ok_keep, "lmw-r3-keep-p2-dsi"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=lmw-r3-keep-p2-dsi PASS r10=%08x dar=%08x srr0=%08x\n",
			        raw[PPCR_GPR(10) / 4], dar_keep, srr0_keep);
		else
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] DETAIL case=lmw-r3-keep-p2-dsi r10=%08x dsisr=%08x dar=%08x srr0=%08x want_pc=%08x\n",
			        raw[PPCR_GPR(10) / 4], dsisr_keep, dar_keep, srr0_keep, lmw_pc);
	}

	/* 10. Real-PTE 2-page lswi/stswi straddle completion (upfront DR=1 slow-exit
	 *     to execute_load_string / execute_store_string across discontiguous frames). */
	{
		auto X31 = [](uint32_t rt, uint32_t ra, uint32_t nb, uint32_t xo) -> uint32_t {
			return (31u << 26) | ((rt & 31u) << 21) | ((ra & 31u) << 16) |
			       ((nb & 31u) << 11) | ((xo & 0x3ffu) << 1);
		};
		clear_htab();
		install_pte(P1_EA, P1_PA >> 12, 0x2u);
		install_pte(P2_EA, P2_PA >> 12, 0x2u);
		memset(h->low_ram + P1_PA, 0x11, 0x1000u);
		memset(h->low_ram + P2_PA, 0x22, 0x1000u);
		seed_poison();
		s_xl_straddle = 1;
		s_xl_multi_fast = 1;
		s_xl_fast_hit = 1;
		s_xl_fast_tight = 1;
		s_xl_cold_flush = 1;
		s_xl_hot_cold = 1;
		flush_caches();

		/* stswi r28, r4, 16 at P1_EA+0xff9 (7 bytes on P1, 9 bytes on P2), then lswi r24, r4, 16 */
		put_ram(CODE_A + 0x00u, X31(28, 4, 16, 725)); /* stswi r28, r4, 16 */
		put_ram(CODE_A + 0x04u, X31(24, 4, 16, 597)); /* lswi  r24, r4, 16 */
		put_ram(CODE_A + 0x08u, B_rel(CODE_A + 0x08u, SENTINEL));
		put_ram(SENTINEL, 0x00000000u);

		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(4) / 4] = P1_EA + 0xff9u;
		raw[PPCR_GPR(28) / 4] = 0x11223344u;
		raw[PPCR_GPR(29) / 4] = 0x55667788u;
		raw[PPCR_GPR(30) / 4] = 0x99aabbcdu;
		raw[PPCR_GPR(31) / 4] = 0xddeeff01u;
		raw[PPCR_PC / 4] = CODE_A;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		h->exec(h->ctx, CODE_A);
		const bool ok_swi =
			check_poison() &&
			raw[PPCR_GPR(24) / 4] == 0x11223344u &&
			raw[PPCR_GPR(25) / 4] == 0x55667788u &&
			raw[PPCR_GPR(26) / 4] == 0x99aabbcdu &&
			raw[PPCR_GPR(27) / 4] == 0xddeeff01u &&
			h->low_ram[P1_PA + 0xff9u] == 0x11 && h->low_ram[P1_PA + 0xfffu] == 0x77 &&
			h->low_ram[P2_PA + 0x000u] == 0x88 && h->low_ram[P2_PA + 0x008u] == 0x01;
		if (require(ok_swi, "swi-straddle-ok"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=swi-straddle-ok PASS\n");
	}

	/* 11. Real-PTE 2-page lswi (unmapped P2) & stswi (RO P2) DSI parity */
	{
		auto X31 = [](uint32_t rt, uint32_t ra, uint32_t nb, uint32_t xo) -> uint32_t {
			return (31u << 26) | ((rt & 31u) << 21) | ((ra & 31u) << 16) |
			       ((nb & 31u) << 11) | ((xo & 0x3ffu) << 1);
		};
		/* lswi r3, r10, 32 at P1_EA+0xff0 (P2 unmapped; r10 in load range!) */
		clear_htab();
		install_pte(P1_EA, P1_PA >> 12, 0x2u);
		for (uint32_t i = 0; i < 4u; ++i)
			put_low(P1_PA + 0xff0u + i * 4u, 0x66660001u + i);
		flush_caches();

		put_ram(CODE_A + 0x00u, X31(3, 10, 0, 597)); /* lswi r3, r10, 32 (nb=0 -> 32) */
		put_ram(CODE_A + 0x04u, B_rel(CODE_A + 0x04u, SENTINEL));
		put_ram(SENTINEL, 0x00000000u);

		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(10) / 4] = P1_EA + 0xff0u;
		raw[PPCR_PC / 4] = CODE_A;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		h->exec(h->ctx, CODE_A);
		uint32_t dsisr_l = 0, dar_l = 0, srr0_l = 0, srr1_l = 0;
		h->read_fault_regs(h->ctx, &dsisr_l, &dar_l, &srr0_l, &srr1_l);
		const bool ok_ldsi = (dsisr_l == 0x40000000u) && (dar_l == P2_EA) && (srr0_l == CODE_A);
		if (require(ok_ldsi, "lswi-straddle-p2-dsi"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=lswi-straddle-p2-dsi PASS dar=%08x srr0=%08x\n",
			        dar_l, srr0_l);

		/* stswi r28, r4, 16 at P1_EA+0xff8 (P1 RW, P2 RO) */
		clear_htab();
		install_pte(P1_EA, P1_PA >> 12, 0x2u);
		install_pte(P2_EA, P2_PA >> 12, 0x3u); /* RO */
		memset(h->low_ram + P1_PA, 0x3a, 0x1000u);
		memset(h->low_ram + P2_PA, 0x4b, 0x1000u);
		flush_caches();

		put_ram(CODE_A + 0x00u, X31(28, 4, 16, 725)); /* stswi r28, r4, 16 */
		put_ram(CODE_A + 0x04u, B_rel(CODE_A + 0x04u, SENTINEL));
		put_ram(SENTINEL, 0x00000000u);

		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(4) / 4] = P1_EA + 0xff8u;
		raw[PPCR_GPR(28) / 4] = 0xaabbccddu;
		raw[PPCR_GPR(29) / 4] = 0x11223344u;
		raw[PPCR_GPR(30) / 4] = 0x55667788u;
		raw[PPCR_GPR(31) / 4] = 0x9900aau;
		raw[PPCR_PC / 4] = CODE_A;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		h->exec(h->ctx, CODE_A);
		uint32_t dsisr_s = 0, dar_s = 0, srr0_s = 0, srr1_s = 0;
		h->read_fault_regs(h->ctx, &dsisr_s, &dar_s, &srr0_s, &srr1_s);
		const bool ok_sdsi = (dsisr_s == 0x0a000000u) && (dar_s == P2_EA) && (srr0_s == CODE_A);
		if (require(ok_sdsi, "stswi-straddle-p2-ro-dsi"))
			fprintf(stderr, "[JIT-XL-STRADDLE-SELFTEST] case=stswi-straddle-p2-ro-dsi PASS dar=%08x srr0=%08x\n",
			        dar_s, srr0_s);
	}

	s_xl_straddle = saved_straddle;
	s_xl_multi_fast = saved_multi;
	s_xl_fast_hit = saved_fast_hit;
	s_xl_fast_tight = saved_fast_tight;
	s_xl_cold_flush = saved_cold_flush;
	s_xl_hot_cold = saved_hot_cold;
	s_xl_straddle_mutant = saved_mut;
	s_xl_multi_test_allow_dsi_route = saved_allow_dsi;
	ns_xlate_jit_test_data = saved_td;
	guest_xlate_flush_all("xlate-straddle-exit");
	ppc_jit_aarch64_flush();
	return all_ok;
}
#else
bool ppc_jit_aarch64_test_xlate_straddle(uint8_t *, size_t, powerpc_registers *,
                                         const ppc_jit_xlate_stwcx_host *)
{
	return true;
}
#endif
