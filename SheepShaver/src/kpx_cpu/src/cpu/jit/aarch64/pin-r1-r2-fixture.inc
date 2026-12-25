/* Track B2 (NS_JIT_PIN_R1_R2): private NS_TEST_JIT_PIN_R1_R2=1 fixture covering:
 *   1. xlate-slow-exit-dirty-r1-r2: chained Block A mutates r1/r2 in W6/W7 and
 *      branches directly to Block B's stwu r1,-64(r1), which hits XLATE slow-exit
 *      while W6/W7 hold live uncommitted chain state; verifies pre-stwu r1 and r2
 *      flush accurately (neither stale nor double-decremented) and =1 vs =0 parity.
 *   2. arena-nonarena-boundary: non-arena ROM caller mutates r1/r2 in W6/W7 and
 *      jumps via indirect lookup (arena_tramp) to an arena block [0x68000000,0x68100000)
 *      with s_arena_disp_opt_active clobbering x6/x7, which reads/updates r1 and
 *      returns to non-arena code; verifies all operands and =1 vs =0 parity.
 */
#if !defined(PPC_JIT_STANDALONE_HARNESS) && defined(NATMEM_OFFSET)

bool ppc_jit_aarch64_test_pin_r1_r2(uint8_t *ram, size_t size, powerpc_registers *regs)
{
	JitCompilerState jit{};
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00c00000u)
		return false;

	auto require = [](bool cond, const char *name) {
		if (!cond)
			fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] FAIL case=%s\n", name);
		return cond;
	};

	uint32_t *raw = (uint32_t *)(void *)regs;
	const int saved_pin = s_pin_r1_r2_enabled;
	const uint32_t saved_rom_base = jit_rom_base, saved_rom_size = jit_rom_size;
	const uint8_t *saved_rom_host = jit_rom_host;
	const uint64_t saved_emu = ns_m18_natmem_emu_base;
	const uint32_t saved_xl_req = ns_xlate_requested;
	const uint32_t saved_xl_arm = ns_xlate_armed;
	auto saved_data_fn = ns_xlate_jit_test_data;
	const int saved_xl_fast = s_xl_fast_hit;
	const int saved_xl_tight = s_xl_fast_tight;
	const int saved_xl_cold_flush = s_xl_cold_flush;
	const int saved_ilk = s_ilk_enabled;
	const int saved_ilk_ram = s_ilk_ram_enabled;
	const int saved_arena_pin = s_arena_pin_gprs_enabled;
	const int saved_arena_disp = s_arena_disp_opt_enabled;
	const int saved_indirect_ft = s_indirect_ft_enabled;
	const int saved_host_ras = s_host_ras_enabled;
	const int saved_ool_mm = s_ool_poll_mm_enabled;
	const int saved_xl_hot_cold = s_xl_hot_cold;
	const int saved_xl_multi_fast = s_xl_multi_fast;

	bool all_ok = true;

	/* ---- Case 1: XLATE slow-exit fault replay with dirty r1/r2 across direct chain ---- */
	{
		const uint32_t CODE = base + 0x00200000u;
		const uint32_t P = base + 0x00300000u, P2 = P + 0x1000u;
		const uint32_t F = base + 0x00380000u, F2 = base + 0x00390000u;
		uint8_t *const host_of = ram - base;
		auto put = [&](uint32_t at, uint32_t w) {
			uint8_t *p = host_of + at;
			p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w;
		};
		auto D = [](uint32_t op, uint32_t rt, uint32_t ra, int32_t d) {
			return (op << 26) | (rt << 21) | (ra << 16) | ((uint32_t)d & 0xffffu);
		};
		auto run_xl = [&](int pin_mode, uint32_t regs_out[PPCR_MSR / 4 + 1], uint32_t *mem_word_out) -> bool {
			s_pin_r1_r2_enabled = pin_mode;
			s_xl_fast_hit = 1;
			s_xl_fast_tight = 1;
			s_xl_cold_flush = 1;
			memset(host_of + F, 0, 0x1000u);
			memset(host_of + F2, 0, 0x1000u);
			memset(host_of + P2, 0, 0x1000u);
			s_xlfh_fx_page[0] = P;  s_xlfh_fx_frame[0] = host_of + F;
			s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = false;
			s_xlfh_fx_aperture = false;
			s_xlfh_fx_span_aperture_ea = 0;
			s_xlfh_fx_poll_flags = NULL;
			s_xlfh_fx_fault_ea = P2;
			s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
			ns_xlate_jit_test_data = xlfh_fx_data;
			ns_xlate_jit_test_flush("tlbia", 0, 0);

			/* Block A at CODE: addi r1, r1, -16; addi r2, r2, 8; b CODE+0x100 */
			put(CODE + 0x000u, D(14, 1, 1, -16));
			put(CODE + 0x004u, D(14, 2, 2, 8));
			put(CODE + 0x008u, 0x48000000u | (0x100u - 8u));
			/* Block B at CODE+0x100: stwu r1, -64(r1); lwz r3, 0(r1); b CODE+0x200 */
			put(CODE + 0x100u, D(37, 1, 1, -64));
			put(CODE + 0x104u, D(32, 3, 1, 0));
			put(CODE + 0x108u, 0x48000000u | (0x200u - 0x108u));
			put(CODE + 0x200u, 0x00000000u);

			ppc_jit_aarch64_flush();
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(1) / 4] = P2 + 0x50u; /* Block A -> P2+0x40; stwu -64 -> EA=P2 */
			raw[PPCR_GPR(2) / 4] = 0x12340000u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = 0x30u; /* DR|IR */
			ns_xlate_requested = 1;
			ns_xlate_armed = 1;

			/* Pre-compile B then A so A direct-chains straight to B->chain_code. */
			ppc_jit_block blkB = {}, blkA = {};
			const uint32_t xl_key = (CODE & 0xfffff000u) | 1u;
			ppc_jit_aarch64_xlate_prepare(CODE + 0x100u, xl_key, host_of + (CODE & 0xfffff000u));
			bool okB = ppc_jit_aarch64_compile(CODE + 0x100u, ram, size, &blkB) && blkB.code;
			ppc_jit_aarch64_xlate_done(CODE + 0x100u, xl_key);
			ppc_jit_aarch64_xlate_prepare(CODE, xl_key, host_of + (CODE & 0xfffff000u));
			bool okA = ppc_jit_aarch64_compile(CODE, ram, size, &blkA) && blkA.code;
			ppc_jit_aarch64_xlate_done(CODE, xl_key);
			if (!okA || !okB)
				return false;

			ppc_jit_invoke((ppc_jit_entry_fn)(void *)blkA.code, regs);
			memcpy(regs_out, raw, PPCR_MSR + 4);
			uint8_t *m = host_of + P2;
			*mem_word_out = ((uint32_t)m[0] << 24) | ((uint32_t)m[1] << 16) | ((uint32_t)m[2] << 8) | m[3];
			s_xlfh_fx_fault_ea = 0;
			ns_xlate_armed = 0;
			ns_xlate_requested = 0;
			return true;
		};

		uint32_t r_off[PPCR_MSR / 4 + 1] = {}, r_on[PPCR_MSR / 4 + 1] = {};
		uint32_t w_off = 0, w_on = 0;
		bool ran = run_xl(0, r_off, &w_off) && run_xl(1, r_on, &w_on);
		bool ok1 = ran &&
		           memcmp(r_on, r_off, sizeof(r_on)) == 0 &&
		           w_on == w_off &&
		           r_on[PPCR_GPR(1) / 4] == P2 &&
		           r_on[PPCR_GPR(2) / 4] == 0x12340008u &&
		           w_on == P2 + 0x40u &&
		           r_on[PPCR_PC / 4] == CODE + 0x104u;
		all_ok &= require(ok1, "xlate-slow-exit-dirty-r1-r2");
		if (ok1)
			fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] case=xlate-slow-exit-dirty-r1-r2 PASS r1=%08x r2=%08x mem=%08x\n",
			        r_on[PPCR_GPR(1) / 4], r_on[PPCR_GPR(2) / 4], w_on);
	}

	/* ---- Case 2: Arena <-> Non-Arena transition (emit_ilk_ram_stub arena_tramp + boundary) ---- */
	{
		const uint32_t AB = 0x68000000u, ASZ = 0x00100000u;
		const uint32_t ROMB = 0x50000000u, ROMSZ = 0x00100000u;
		uint8_t *const want_arena = (uint8_t *)(uintptr_t)((uint64_t)NATMEM_OFFSET + AB);
		void *map_arena = mmap(want_arena, ASZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
		if (map_arena == MAP_FAILED || map_arena != (void *)want_arena || !rom) {
			if (map_arena != MAP_FAILED) munmap(map_arena, ASZ);
			free(rom);
			all_ok &= require(false, "arena-nonarena-mmap");
		} else {
			uint8_t *const arena = (uint8_t *)map_arena;
			const uint32_t CALLER = ROMB + 0x1000u;
			const uint32_t ARENA_FN = AB + 0x00068000u;
			const uint32_t RET_PC = ROMB + 0x2000u;
			const uint32_t END_PC = ROMB + 0x3000u;
			auto put = [&](uint32_t at, uint32_t w) {
				uint8_t *p = (at >= AB && at < AB + ASZ) ? arena + (at - AB)
				           : (at >= ROMB && at < ROMB + ROMSZ) ? rom + (at - ROMB)
				           : ram + (at - base);
				p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w;
			};
			auto run_cross = [&](int pin_mode, uint32_t regs_out[PPCR_MSR / 4 + 1]) -> bool {
				s_pin_r1_r2_enabled = pin_mode;
				s_ilk_enabled = 1;
				s_ilk_ram_enabled = 1;
				s_arena_pin_gprs_enabled = 1;
				s_arena_disp_opt_enabled = 1;
				ns_m18_natmem_emu_base = (uint64_t)NATMEM_OFFSET;
				jit_rom_base = ROMB;
				jit_rom_size = ROMSZ;
				jit_rom_host = rom;
				ns_xlate_armed = 0;
				ns_xlate_requested = 0;

				/* Non-arena ROM caller: addi r1,r1,-16; addi r2,r2,32; bctr (CTR=ARENA_FN) */
				put(CALLER + 0x00u, (14u << 26) | (1u << 21) | (1u << 16) | ((-16) & 0xffffu));
				put(CALLER + 0x04u, (14u << 26) | (2u << 21) | (2u << 16) | (32u & 0xffffu));
				put(CALLER + 0x08u, 0x4E800420u); /* bctr */
				/* Arena target: mr r10,r1; mr r11,r2; addi r1,r1,-32; addi r24,r24,4; blr */
				put(ARENA_FN + 0x00u, (31u << 26) | (1u << 21) | (10u << 16) | (1u << 11) | (444u << 1)); /* mr r10,r1 */
				put(ARENA_FN + 0x04u, (31u << 26) | (2u << 21) | (11u << 16) | (2u << 11) | (444u << 1)); /* mr r11,r2 */
				put(ARENA_FN + 0x08u, (14u << 26) | (1u << 21) | (1u << 16) | ((-32) & 0xffffu));
				put(ARENA_FN + 0x0Cu, (14u << 26) | (24u << 21) | (24u << 16) | (4u & 0xffffu));
				put(ARENA_FN + 0x10u, 0x4E800020u); /* blr */
				/* Non-arena ROM return: mr r12,r1; mr r13,r2; b END_PC */
				put(RET_PC + 0x00u, (31u << 26) | (1u << 21) | (12u << 16) | (1u << 11) | (444u << 1));
				put(RET_PC + 0x04u, (31u << 26) | (2u << 21) | (13u << 16) | (2u << 11) | (444u << 1));
				put(RET_PC + 0x08u, 0x48000000u | ((END_PC - (RET_PC + 0x08u)) & 0x03fffffcu));

				ppc_jit_aarch64_flush();
				ppc_jit_block b_caller = {}, b_arena = {}, b_ret = {};
				if (!ppc_jit_aarch64_compile(ARENA_FN, ram, size, &b_arena) || !b_arena.code) return false;
				if (!ppc_jit_aarch64_compile(RET_PC, ram, size, &b_ret) || !b_ret.code) return false;
				if (!ppc_jit_aarch64_compile(CALLER, ram, size, &b_caller) || !b_caller.code) return false;

				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(1) / 4] = 0x20001000u;
				raw[PPCR_GPR(2) / 4] = 0x30002000u;
				raw[PPCR_GPR(24) / 4] = 0x40000000u;
				raw[PPCR_CTR / 4] = ARENA_FN;
				raw[PPCR_LR / 4] = RET_PC;
				raw[PPCR_PC / 4] = CALLER;

				for (int step = 0; step < 8; ++step) {
					const uint32_t cur = raw[PPCR_PC / 4];
					if (cur == CALLER)
						ppc_jit_invoke((ppc_jit_entry_fn)(void *)b_caller.code, regs);
					else if (cur == ARENA_FN)
						ppc_jit_invoke((ppc_jit_entry_fn)(void *)b_arena.code, regs);
					else if (cur == RET_PC)
						ppc_jit_invoke((ppc_jit_entry_fn)(void *)b_ret.code, regs);
					else
						break;
				}
				memcpy(regs_out, raw, PPCR_MSR + 4);
				return true;
			};

			uint32_t r_off[PPCR_MSR / 4 + 1] = {}, r_on[PPCR_MSR / 4 + 1] = {};
			bool ran = run_cross(0, r_off) && run_cross(1, r_on);
			bool mismatch_ok = jit_chain_arena_mismatch(ARENA_FN, CALLER) &&
			                   jit_chain_arena_mismatch(CALLER, ARENA_FN);
			bool ok2 = ran && mismatch_ok &&
			           memcmp(r_on, r_off, sizeof(r_on)) == 0 &&
			           r_on[PPCR_GPR(10) / 4] == 0x20000ff0u &&
			           r_on[PPCR_GPR(11) / 4] == 0x30002020u &&
			           r_on[PPCR_GPR(12) / 4] == 0x20000fd0u &&
			           r_on[PPCR_GPR(13) / 4] == 0x30002020u &&
			           r_on[PPCR_GPR(1) / 4] == 0x20000fd0u &&
			           r_on[PPCR_GPR(2) / 4] == 0x30002020u &&
			           r_on[PPCR_GPR(24) / 4] == 0x40000004u &&
			           r_on[PPCR_PC / 4] == END_PC;
			all_ok &= require(ok2, "arena-nonarena-boundary");
			if (ok2)
				fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] case=arena-nonarena-boundary PASS r1=%08x r2=%08x r10=%08x r12=%08x\n",
				        r_on[PPCR_GPR(1) / 4], r_on[PPCR_GPR(2) / 4],
				        r_on[PPCR_GPR(10) / 4], r_on[PPCR_GPR(12) / 4]);
			munmap(map_arena, ASZ);
			free(rom);
		}
	}

	/* ---- Case 3: rev_cancel (rT <= 2) XLATE slow-exit must flush W6/W7 BEFORE rev_fix ---- */
	{
		const uint32_t CODE = base + 0x00210000u;
		const uint32_t P = base + 0x00320000u, P2 = P + 0x1000u;
		const uint32_t F = base + 0x003A0000u, F2 = base + 0x003B0000u;
		uint8_t *const host_of = ram - base;
		auto put = [&](uint32_t at, uint32_t w) {
			uint8_t *p = host_of + at;
			p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w;
		};
		auto D = [](uint32_t op, uint32_t rt, uint32_t ra, int32_t d) {
			return (op << 26) | (rt << 21) | (ra << 16) | ((uint32_t)d & 0xffffu);
		};
		bool ok3 = true;
		for (uint32_t rT = 1u; rT <= 2u; ++rT) {
			auto run_rc = [&](int pin_mode, uint32_t regs_out[PPCR_MSR / 4 + 1], uint32_t *mem_word_out, uint64_t *pairs_delta) -> bool {
				s_pin_r1_r2_enabled = pin_mode;
				s_xl_fast_hit = 1;
				s_xl_fast_tight = 1;
				s_xl_cold_flush = 1;
				s_xl_hot_cold = 1;
				memset(host_of + F, 0, 0x1000u);
				memset(host_of + F2, 0, 0x1000u);
				memset(host_of + P2, 0, 0x1000u);
				put(F, 0xCAFEBABEu); /* host_of + F -> [P] = 0xCAFEBABE */
				s_xlfh_fx_page[0] = P;  s_xlfh_fx_frame[0] = host_of + F;
				s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
				s_xlfh_fx_readonly = false;
				s_xlfh_fx_aperture = false;
				s_xlfh_fx_span_aperture_ea = 0;
				s_xlfh_fx_poll_flags = NULL;
				s_xlfh_fx_fault_ea = P2;
				s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
				ns_xlate_jit_test_data = xlfh_fx_data;
				ns_xlate_jit_test_flush("tlbia", 0, 0);

				/* Block A at CODE: addi r1,r1,-0x10; addi r2,r2,0x20; b CODE+0x100 */
				put(CODE + 0x000u, D(14, 1, 1, -16));
				put(CODE + 0x004u, D(14, 2, 2, 32));
				put(CODE + 0x008u, 0x48000000u | (0x100u - 8u));
				/* Block B at CODE+0x100: lwz rT,0(r4); stw rT,0(r5); li rT,0x7777; b CODE+0x200 */
				put(CODE + 0x100u, D(32, rT, 4, 0));
				put(CODE + 0x104u, D(36, rT, 5, 0));
				put(CODE + 0x108u, D(14, rT, 0, 0x7777));
				put(CODE + 0x10cu, 0x48000000u | (0x200u - 0x10cu));
				put(CODE + 0x200u, 0x00000000u);

				ppc_jit_aarch64_flush();
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(1) / 4] = 0x11111000u;
				raw[PPCR_GPR(2) / 4] = 0x22222000u;
				raw[PPCR_GPR(4) / 4] = P;
				raw[PPCR_GPR(5) / 4] = P2;
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = 0x30u;
				ns_xlate_requested = 1;
				ns_xlate_armed = 1;

				const uint64_t p0 = s_rev_cancel_pairs;
				ppc_jit_block blkB = {}, blkA = {};
				const uint32_t xl_key = (CODE & 0xfffff000u) | 1u;
				ppc_jit_aarch64_xlate_prepare(CODE + 0x100u, xl_key, host_of + (CODE & 0xfffff000u));
				bool okB = ppc_jit_aarch64_compile(CODE + 0x100u, ram, size, &blkB) && blkB.code;
				ppc_jit_aarch64_xlate_done(CODE + 0x100u, xl_key);
				ppc_jit_aarch64_xlate_prepare(CODE, xl_key, host_of + (CODE & 0xfffff000u));
				bool okA = ppc_jit_aarch64_compile(CODE, ram, size, &blkA) && blkA.code;
				ppc_jit_aarch64_xlate_done(CODE, xl_key);
				*pairs_delta = s_rev_cancel_pairs - p0;
				if (!okA || !okB)
					return false;

				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blkA.code, regs);
				memcpy(regs_out, raw, PPCR_MSR + 4);
				uint8_t *m = host_of + P2;
				*mem_word_out = ((uint32_t)m[0] << 24) | ((uint32_t)m[1] << 16) | ((uint32_t)m[2] << 8) | m[3];
				s_xlfh_fx_fault_ea = 0;
				ns_xlate_armed = 0;
				ns_xlate_requested = 0;
				return true;
			};

			uint32_t r_off[PPCR_MSR / 4 + 1] = {}, r_on[PPCR_MSR / 4 + 1] = {};
			uint32_t w_off = 0, w_on = 0;
			uint64_t pd_off = 0, pd_on = 0;
			bool ran = run_rc(0, r_off, &w_off, &pd_off) && run_rc(1, r_on, &w_on, &pd_on);
			const uint32_t want_other = (rT == 1u) ? 0x22222020u : 0x11110ff0u;
			const uint32_t got_other = (rT == 1u) ? r_on[PPCR_GPR(2) / 4] : r_on[PPCR_GPR(1) / 4];
			ok3 &= ran &&
			       pd_on >= 1u &&
			       memcmp(r_on, r_off, sizeof(r_on)) == 0 &&
			       w_on == 0xCAFEBABEu && w_off == 0xCAFEBABEu &&
			       r_on[PPCR_GPR(rT) / 4] == 0xCAFEBABEu &&
			       got_other == want_other &&
			       r_on[PPCR_PC / 4] == CODE + 0x108u;
		}
		all_ok &= require(ok3, "rev-cancel-r1-r2-slow-exit");
		if (ok3)
			fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] case=rev-cancel-r1-r2-slow-exit PASS\n");
	}

	/* ---- Case 4: Shared r1r2 stub exits (entry_poll_cold, blr MM/miss, bclr MM/ilk/ft) ---- */
	{
		const uint32_t CODE = base + 0x00220000u;
		const uint32_t P = base + 0x00330000u;
		const uint32_t F = base + 0x003C0000u;
		uint8_t *const host_of = ram - base;
		auto put = [&](uint32_t at, uint32_t w) {
			uint8_t *p = host_of + at;
			p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w;
		};
		auto D = [](uint32_t op, uint32_t rt, uint32_t ra, int32_t d) {
			return (op << 26) | (rt << 21) | (ra << 16) | ((uint32_t)d & 0xffffu);
		};
		bool ok4 = true;

		/* 4a: Verify contiguous wrapper pre-entries on shared stubs */
		ppc_jit_aarch64_flush();
		ok4 &= (s_xl_slow_exit_r1r2_stub != NULL && s_xl_slow_exit_stub != NULL &&
		        s_xl_slow_exit_r1r2_stub + 2 == s_xl_slow_exit_stub &&
		        s_bare_epilogue_r1r2_stub != NULL && s_bare_epilogue_stub != NULL &&
		        s_bare_epilogue_r1r2_stub + 2 == s_bare_epilogue_stub &&
		        s_epilogue_post2728_r1r2_stub != NULL);

		/* 4b: entry_poll_cold with dirty r1/r2 across chain */
		auto run_poll = [&](int pin_mode, uint32_t regs_out[PPCR_MSR / 4 + 1]) -> bool {
			s_pin_r1_r2_enabled = pin_mode;
			s_ool_poll_mm_enabled = 1;
			s_xl_fast_hit = 1;
			s_xl_fast_tight = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;
			memset(host_of + F, 0, 0x1000u);
			put(F, 0x12345678u);
			s_xlfh_fx_page[0] = P;  s_xlfh_fx_frame[0] = host_of + F;
			s_xlfh_fx_page[1] = 0u; s_xlfh_fx_frame[1] = NULL;
			s_xlfh_fx_readonly = false;
			s_xlfh_fx_aperture = false;
			s_xlfh_fx_span_aperture_ea = 0;
			s_xlfh_fx_fault_ea = 0;
			s_xlfh_fx_poll_ea = P;
			s_xlfh_fx_poll_flags = &raw[PPCR_SPCFLAGS / 4];
			s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
			ns_xlate_jit_test_data = xlfh_fx_data;
			ns_xlate_jit_test_flush("tlbia", 0, 0);

			/* Block A: lwz r3,0(r4) [miss sets SPCFLAGS=1]; addi r1,r1,-0x10; addi r2,r2,0x20; b B */
			put(CODE + 0x000u, D(32, 3, 4, 0));
			put(CODE + 0x004u, D(14, 1, 1, -16));
			put(CODE + 0x008u, D(14, 2, 2, 32));
			put(CODE + 0x00cu, 0x48000000u | (0x100u - 0x0cu));
			/* Block B: addi r3,r3,1; b END (entry_poll fires before body!) */
			put(CODE + 0x100u, D(14, 3, 3, 1));
			put(CODE + 0x104u, 0x48000000u | (0x200u - 0x104u));
			put(CODE + 0x200u, 0x00000000u);

			ppc_jit_aarch64_flush();
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(1) / 4] = 0x33331000u;
			raw[PPCR_GPR(2) / 4] = 0x44442000u;
			raw[PPCR_GPR(4) / 4] = P;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = 0x30u;
			ns_xlate_requested = 1;
			ns_xlate_armed = 1;

			ppc_jit_block blkB = {}, blkA = {};
			const uint32_t xl_key = (CODE & 0xfffff000u) | 1u;
			ppc_jit_aarch64_xlate_prepare(CODE + 0x100u, xl_key, host_of + (CODE & 0xfffff000u));
			bool okB = ppc_jit_aarch64_compile(CODE + 0x100u, ram, size, &blkB) && blkB.code;
			ppc_jit_aarch64_xlate_done(CODE + 0x100u, xl_key);
			ppc_jit_aarch64_xlate_prepare(CODE, xl_key, host_of + (CODE & 0xfffff000u));
			bool okA = ppc_jit_aarch64_compile(CODE, ram, size, &blkA) && blkA.code;
			ppc_jit_aarch64_xlate_done(CODE, xl_key);
			if (!okA || !okB)
				return false;

			ppc_jit_invoke((ppc_jit_entry_fn)(void *)blkA.code, regs);
			memcpy(regs_out, raw, PPCR_MSR + 4);
			s_xlfh_fx_poll_flags = NULL;
			s_xlfh_fx_poll_ea = 0;
			ns_xlate_armed = 0;
			ns_xlate_requested = 0;
			return true;
		};
		{
			uint32_t r_off[PPCR_MSR / 4 + 1] = {}, r_on[PPCR_MSR / 4 + 1] = {};
			bool ran = run_poll(0, r_off) && run_poll(1, r_on);
			ok4 &= ran &&
			       memcmp(r_on, r_off, sizeof(r_on)) == 0 &&
			       r_on[PPCR_GPR(1) / 4] == 0x33330ff0u &&
			       r_on[PPCR_GPR(2) / 4] == 0x44442020u &&
			       r_on[PPCR_GPR(3) / 4] == 0x12345678u &&
			       r_on[PPCR_PC / 4] == CODE + 0x100u;
		}

		/* 4c: blr / bclr exits (blr MM, blr miss, bclr MM, bclr ilk miss, bclr indirect_ft) */
		struct BranchSubcase {
			uint32_t insn;
			uint32_t cr_init;
			uint32_t lr_init;
			int host_ras;
			int ilk_on;
			int ft_on;
			uint32_t want_pc;
		} subcases[] = {
			{ 0x4E800020u, 0x00000000u, CODE + 0x301u, 1, 1, 1, CODE + 0x008u }, /* blr MM */
			{ 0x4E800020u, 0x00000000u, CODE + 0x300u, 1, 1, 1, CODE + 0x300u }, /* blr ilk miss */
			{ 0x4D820020u, 0x20000000u, CODE + 0x301u, 1, 1, 1, CODE + 0x008u }, /* beqlr MM */
			{ 0x4D820020u, 0x20000000u, CODE + 0x300u, 1, 1, 1, CODE + 0x300u }, /* beqlr ilk miss */
			{ 0x4D820020u, 0x20000000u, CODE + 0x300u, 1, 0, 1, CODE + 0x300u }, /* beqlr ft (ras=1) */
			{ 0x4D820020u, 0x20000000u, CODE + 0x300u, 0, 0, 1, CODE + 0x300u }, /* beqlr ft (ras=0) */
		};
		for (size_t si = 0; si < sizeof(subcases) / sizeof(subcases[0]); ++si) {
			const BranchSubcase &sc = subcases[si];
			auto run_br = [&](int pin_mode, uint32_t regs_out[PPCR_MSR / 4 + 1]) -> bool {
				s_pin_r1_r2_enabled = pin_mode;
				s_ool_poll_mm_enabled = 1;
				s_ilk_enabled = sc.ilk_on;
				s_ilk_ram_enabled = sc.ilk_on;
				s_indirect_ft_enabled = sc.ft_on;
				s_host_ras_enabled = sc.host_ras;
				ns_xlate_armed = 0;
				ns_xlate_requested = 0;

				put(CODE + 0x000u, D(14, 1, 1, -0x10));
				put(CODE + 0x004u, D(14, 2, 2, 0x20));
				put(CODE + 0x008u, sc.insn);
				put(CODE + 0x00cu, 0x00000000u);
				put(CODE + 0x300u, 0x00000000u);

				ppc_jit_aarch64_flush();
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(1) / 4] = 0x55551000u;
				raw[PPCR_GPR(2) / 4] = 0x66662000u;
				raw[PPCR_CR / 4] = sc.cr_init;
				raw[PPCR_LR / 4] = sc.lr_init;
				raw[PPCR_PC / 4] = CODE;

				ppc_jit_block blk = {};
				if (!ppc_jit_aarch64_compile(CODE, ram, size, &blk) || !blk.code)
					return false;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				memcpy(regs_out, raw, PPCR_MSR + 4);
				return true;
			};
			uint32_t r_off[PPCR_MSR / 4 + 1] = {}, r_on[PPCR_MSR / 4 + 1] = {};
			bool ran = run_br(0, r_off) && run_br(1, r_on);
			ok4 &= ran &&
			       memcmp(r_on, r_off, sizeof(r_on)) == 0 &&
			       r_on[PPCR_GPR(1) / 4] == 0x55550ff0u &&
			       r_on[PPCR_GPR(2) / 4] == 0x66662020u &&
			       r_on[PPCR_PC / 4] == sc.want_pc;
		}

		all_ok &= require(ok4, "stub-exits-blr-bclr-entry-poll");
		if (ok4)
			fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] case=stub-exits-blr-bclr-entry-poll PASS\n");
	}

	/* ---- Case 5: Split-block emit_flush_rc_pending() with live W6/W7/RA hT ---- */
	{
		const uint32_t CODE_P1 = base + 0x00260000u;
		const uint32_t CODE_P2 = CODE_P1 + 0x1000u;
		const uint32_t SRC_PG = base + 0x00340000u;
		const uint32_t DST_PG = base + 0x00350000u;
		const uint32_t SRC_F = base + 0x003E0000u;
		const uint32_t DST_F = base + 0x003F0000u;
		uint8_t *const host_of = ram - base;
		auto put = [&](uint32_t at, uint32_t w) {
			uint8_t *p = host_of + at;
			p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w;
		};
		auto get = [&](uint32_t at) -> uint32_t {
			const uint8_t *p = host_of + at;
			return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
			       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
		};
		auto D = [](uint32_t op, uint32_t rt, uint32_t ra, int32_t d) {
			return (op << 26) | (rt << 21) | (ra << 16) | ((uint32_t)d & 0xffffu);
		};

		bool ok5 = true;
		for (uint32_t rev_rt : {1u, 2u, 3u}) {
			auto run_split = [&](int pin_mode, uint32_t regs_out[PPCR_MSR / 4 + 1], uint32_t *dst_out) -> bool {
				s_pin_r1_r2_enabled = pin_mode;
				s_xl_fast_hit = 1;
				s_xl_fast_tight = 1;
				s_xl_cold_flush = 1;
				s_xl_hot_cold = 1;
				s_ool_poll_mm_enabled = 1;
				memset(host_of + SRC_F, 0, 0x1000u);
				memset(host_of + DST_F, 0, 0x1000u);
				put(SRC_F, 0xAABBCCDDu);
				s_xlfh_fx_page[0] = SRC_PG; s_xlfh_fx_frame[0] = host_of + SRC_F;
				s_xlfh_fx_page[1] = DST_PG; s_xlfh_fx_frame[1] = host_of + DST_F;
				s_xlfh_fx_readonly = false;
				s_xlfh_fx_aperture = false;
				s_xlfh_fx_span_aperture_ea = 0;
				s_xlfh_fx_fault_ea = 0;
				s_xlfh_fx_poll_ea = 0;
				s_xlfh_fx_poll_flags = NULL;
				s_xlfh_fx_msr = NULL;
				ns_xlate_jit_test_data = xlfh_fx_data;
				ns_xlate_jit_test_flush("tlbia", 0, 0);

				/* Page 1 tail: lwz rT, 0(r4); stw rT, 0(r5) -> Page 2 head: nop; li rT, 0 */
				put(CODE_P1 + 0xff8u, D(32, rev_rt, 4, 0));
				put(CODE_P1 + 0xffcu, D(36, rev_rt, 5, 0));
				put(CODE_P2 + 0x000u, 0x60000000u); /* nop */
				put(CODE_P2 + 0x004u, D(14, rev_rt, 0, 0)); /* li rT, 0 (dead-rT kill across page boundary) */

				ppc_jit_aarch64_flush();
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(1) / 4] = 0x11112222u;
				raw[PPCR_GPR(2) / 4] = 0x33334444u;
				raw[PPCR_GPR(3) / 4] = 0x55556666u;
				raw[PPCR_GPR(4) / 4] = SRC_PG;
				raw[PPCR_GPR(5) / 4] = DST_PG;
				raw[PPCR_PC / 4] = CODE_P1 + 0xff8u;
				raw[PPCR_MSR / 4] = 0x30u;
				ns_xlate_requested = 1;
				ns_xlate_armed = 1;

				ppc_jit_block blk = {};
				const uint32_t xl_key = (CODE_P1 & 0xfffff000u) | 1u;
				ppc_jit_aarch64_xlate_prepare(CODE_P1 + 0xff8u, xl_key, host_of + CODE_P1);
				bool okc = ppc_jit_aarch64_compile(CODE_P1 + 0xff8u, ram, size, &blk) && blk.code;
				ppc_jit_aarch64_xlate_done(CODE_P1 + 0xff8u, xl_key);
				if (!okc)
					return false;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				memcpy(regs_out, raw, PPCR_MSR + 4);
				*dst_out = get(DST_F);
				return true;
			};

			uint32_t r_off[PPCR_MSR / 4 + 1] = {}, r_on[PPCR_MSR / 4 + 1] = {};
			uint32_t d_off = 0, d_on = 0;
			bool ran = run_split(0, r_off, &d_off) && run_split(1, r_on, &d_on);
			ok5 &= ran &&
			       memcmp(r_on, r_off, sizeof(r_on)) == 0 &&
			       d_on == 0xAABBCCDDu && d_off == 0xAABBCCDDu &&
			       r_on[PPCR_GPR(rev_rt) / 4] == 0xAABBCCDDu &&
			       r_on[PPCR_PC / 4] == CODE_P2;
		}
		all_ok &= require(ok5, "rev-cancel-split-r1-r2");
		if (ok5)
			fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] case=rev-cancel-split-r1-r2 PASS\n");
	}

	/* ---- Case 6: Genuine keep: route (GUEST_XLATE_APERTURE -> keep: -> slow_exit at r=9) ---- */
	{
		const uint32_t CODE = base + 0x00280000u;
		const uint32_t P = base + 0x00360000u;
		uint8_t *const host_of = ram - base;
		auto put = [&](uint32_t at, uint32_t w) {
			uint8_t *p = host_of + at;
			p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w;
		};
		static uint32_t s_keep_ea_base = 0;
		static uint32_t *s_keep_msr_ptr = NULL;
		auto keep_fx_data = [](uint32_t ea, uint32_t width, bool /*store*/,
		                       uint32_t /*msr*/, uint8_t ** /*host_out*/) -> guest_xlate_status_t {
			if ((ea & 0xfffff000u) == s_keep_ea_base) {
				if (width > 4u || (ea - s_keep_ea_base) < 0x20u)
					return GUEST_XLATE_APERTURE; /* forces keep: without populating TLB */
			}
			if (s_keep_msr_ptr)
				*s_keep_msr_ptr &= ~0x10u; /* allow ppc_jit_interp_one flat RAM fallback at P */
			return GUEST_XLATE_UNSERVED;
		};

		for (uint32_t rd : {1u, 2u}) {
			auto run_keep = [&](int pin_mode, uint32_t regs_out[PPCR_MSR / 4 + 1],
			                    uint64_t *keep_delta, uint64_t *slow_delta) -> bool {
				s_pin_r1_r2_enabled = pin_mode;
				s_xl_multi_fast = 1;
				s_xl_fast_hit = 1;
				s_xl_fast_tight = 1;
				s_xl_cold_flush = 1;
				s_xl_hot_cold = 1;
				s_ool_poll_mm_enabled = 1;
				s_keep_ea_base = P;
				s_keep_msr_ptr = &raw[PPCR_MSR / 4];
				ns_xlate_jit_test_data = +keep_fx_data;
				ns_xlate_jit_test_flush("tlbia", 0, 0);

				for (uint32_t i = 0; i < 32u; ++i)
					put(P + i * 4u, 0xCAFE0001u + i);
				/* Block A: addi r1,r1,-32; addi r2,r2,-32; b CODE+0x100 */
				put(CODE + 0x000u, (14u << 26) | (1u << 21) | (1u << 16) | ((-32) & 0xffffu));
				put(CODE + 0x004u, (14u << 26) | (2u << 21) | (2u << 16) | ((-32) & 0xffffu));
				put(CODE + 0x008u, 0x48000000u | (0x100u - 0x008u));
				/* Block B: lmw r(rd), 0(r(rd)); b CODE+0x200 */
				put(CODE + 0x100u, (46u << 26) | (rd << 21) | (rd << 16));
				put(CODE + 0x104u, 0x48000000u | (0x200u - 0x104u));
				put(CODE + 0x200u, 0x00000000u);

				ppc_jit_aarch64_flush();
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(1) / 4] = P + 32u;
				raw[PPCR_GPR(2) / 4] = P + 32u;
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = 0x30u;
				ns_xlate_requested = 1;
				ns_xlate_armed = 1;

				ppc_jit_block blkB = {}, blkA = {};
				const uint32_t xl_key = (CODE & 0xfffff000u) | 1u;
				ppc_jit_aarch64_xlate_prepare(CODE + 0x100u, xl_key, host_of + (CODE & 0xfffff000u));
				bool okB = ppc_jit_aarch64_compile(CODE + 0x100u, ram, size, &blkB) && blkB.code;
				ppc_jit_aarch64_xlate_done(CODE + 0x100u, xl_key);
				ppc_jit_aarch64_xlate_prepare(CODE, xl_key, host_of + (CODE & 0xfffff000u));
				bool okA = ppc_jit_aarch64_compile(CODE, ram, size, &blkA) && blkA.code;
				ppc_jit_aarch64_xlate_done(CODE, xl_key);
				if (!okA || !okB)
					return false;

				uint64_t c0[4] = {}, c1[4] = {};
				ns_xlate_jit_test_counts(c0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blkA.code, regs);
				ns_xlate_jit_test_counts(c1);
				*keep_delta = c1[2] - c0[2];
				*slow_delta = c1[3] - c0[3];
				memcpy(regs_out, raw, PPCR_MSR + 4);
				return true;
			};

			uint32_t r_off[PPCR_MSR / 4 + 1] = {}, r_on[PPCR_MSR / 4 + 1] = {};
			uint64_t kd_off = 0, sd_off = 0, kd_on = 0, sd_on = 0;
			bool ran = run_keep(0, r_off, &kd_off, &sd_off) && run_keep(1, r_on, &kd_on, &sd_on);
			const char *cname = (rd == 1u) ? "lmw-r1-ra-keep-dsi" : "lmw-r2-ra-keep-dsi";
			const bool ok6 = ran &&
			                 kd_on > 0 && sd_on > 0 &&
			                 memcmp(r_on, r_off, sizeof(r_on)) == 0 &&
			                 r_on[PPCR_GPR(rd) / 4] == 0xCAFE0001u &&
			                 r_on[PPCR_GPR(31) / 4] == 0xCAFE0001u + (31u - rd) &&
			                 r_on[PPCR_PC / 4] == CODE + 0x104u;
			all_ok &= require(ok6, cname);
			if (ok6)
				fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] case=%s PASS keep=%llu slow=%llu r31=%08x\n",
				        cname, (unsigned long long)kd_on, (unsigned long long)sd_on,
				        r_on[PPCR_GPR(31) / 4]);
			else
				fprintf(stderr, "[JIT-PIN-R1R2-SELFTEST] DETAIL case=%s ran=%d kd=%llu sd=%llu rd=%08x r31=%08x pc=%08x eq=%d\n",
				        cname, ran, (unsigned long long)kd_on, (unsigned long long)sd_on,
				        r_on[PPCR_GPR(rd) / 4], r_on[PPCR_GPR(31) / 4], r_on[PPCR_PC / 4],
				        memcmp(r_on, r_off, sizeof(r_on)) == 0);
		}
	}

	s_pin_r1_r2_enabled = saved_pin;
	jit_rom_base = saved_rom_base;
	jit_rom_size = saved_rom_size;
	jit_rom_host = saved_rom_host;
	ns_m18_natmem_emu_base = saved_emu;
	ns_xlate_requested = saved_xl_req;
	ns_xlate_armed = saved_xl_arm;
	ns_xlate_jit_test_data = saved_data_fn;
	s_xl_fast_hit = saved_xl_fast;
	s_xl_fast_tight = saved_xl_tight;
	s_xl_cold_flush = saved_xl_cold_flush;
	s_ilk_enabled = saved_ilk;
	s_ilk_ram_enabled = saved_ilk_ram;
	s_arena_pin_gprs_enabled = saved_arena_pin;
	s_arena_disp_opt_enabled = saved_arena_disp;
	s_indirect_ft_enabled = saved_indirect_ft;
	s_host_ras_enabled = saved_host_ras;
	s_ool_poll_mm_enabled = saved_ool_mm;
	s_xl_hot_cold = saved_xl_hot_cold;
	s_xl_multi_fast = saved_xl_multi_fast;
	ppc_jit_aarch64_flush();
	return all_ok;
}

/* Real-PTE page-2 DSI regression tests for lmw rd <= 2 (!multi_try forced by
 * NsOpcodeTestV0227DataMmuScope guest_dsi_live_route_enabled) under ns_xlate_armed. */
bool ppc_jit_aarch64_test_pin_r1_r2_mmu(uint8_t *ram, size_t size, powerpc_registers *regs,
                                        const ppc_jit_xlate_stwcx_host *h)
{
	if (!ram || !regs || !h || !h->low_ram || !h->exec || !h->inv_cache ||
	    !h->set_pte_rw || !h->clear_fault_regs || !h->read_fault_regs)
		return false;

	const uint32_t base = jit_ram_guest_base(ram);
	const uint32_t P1_EA = h->ea & 0xfffff000u;
	const uint32_t P2_EA = P1_EA + 0x1000u; /* unmapped in HTAB -> real page-2 DSI */
	const uint32_t P1_PA = h->pa & 0xfffff000u;
	const uint32_t EA_CROSS = P1_EA + 0xfe0u; /* 8 words on P1, r9+ on unmapped P2 */
	const uint32_t EA_HIT = P1_EA + 0x100u;   /* all 31 words inside mapped P1 */
	const uint32_t CODE_A = base + 0x4000u;
	const uint32_t CODE_B = base + 0x4100u;
	const uint32_t CODE_END = base + 0x4800u;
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

	const int saved_pin = s_pin_r1_r2_enabled;
	const int saved_multi = s_xl_multi_fast;
	const int saved_fast_hit = s_xl_fast_hit;
	const int saved_cold_flush = s_xl_cold_flush;
	const int saved_hot_cold = s_xl_hot_cold;
	auto saved_td = ns_xlate_jit_test_data;
	ns_xlate_jit_test_data = NULL;
	h->set_pte_rw(h->ctx, true);

	for (uint32_t i = 0; i < 8u; ++i)
		put_low(P1_PA + 0xfe0u + i * 4u, 0x11110001u + i);
	for (uint32_t i = 0; i < 31u; ++i)
		put_low(P1_PA + 0x100u + i * 4u, 0x22220001u + i);

	bool all_ok = true;
	auto require = [&](bool cond, const char *name) {
		if (!cond)
			fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] FAIL case=%s\n", name);
		all_ok &= cond;
		return cond;
	};

	/* 1. Real-PTE page-2 DSI for lmw rd <= 2 on !multi_try (multi=0 and multi=1 with live_route). */
	for (int multi = 1; multi >= 0; --multi) {
		for (uint32_t rd = 1u; rd <= 2u; ++rd) {
			/* 1a: lmw r(rd), 0(r4) -- exact =1 vs =0 parity at real-PTE page-2 DSI */
			auto run_dsi = [&](int pin_mode, uint32_t ra_reg, uint32_t *out_r1_dsi, uint32_t *out_r2_dsi,
			                   uint32_t *out_dsisr, uint32_t *out_dar, uint32_t *out_srr0) {
				s_pin_r1_r2_enabled = pin_mode;
				s_xl_multi_fast = multi;
				s_xl_fast_hit = 1;
				s_xl_cold_flush = 1;
				s_xl_hot_cold = 1;

				guest_xlate_flush_all("pin-r1r2-mmu");
				memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
				ns_xlate_jit_tlb_clear_meta();
				ppc_jit_aarch64_flush();
				h->inv_cache(h->ctx);

				if (ra_reg == 4u) {
					/* Block A: addi r1,r1,-0x20; addi r2,r2,0x40; b CODE_B */
					put_ram(CODE_A + 0x00u, (14u << 26) | (1u << 21) | (1u << 16) | ((-32) & 0xffffu));
					put_ram(CODE_A + 0x04u, (14u << 26) | (2u << 21) | (2u << 16) | 0x40u);
				} else {
					/* Block A: mutate pinned r1/r2 to EA_CROSS across chain before lmw r(rd), 0(r(rd)) */
					put_ram(CODE_A + 0x00u, (14u << 26) | (1u << 21) | (1u << 16) | ((-32) & 0xffffu));
					put_ram(CODE_A + 0x04u, (14u << 26) | (2u << 21) | (2u << 16) | ((-32) & 0xffffu));
				}
				put_ram(CODE_A + 0x08u, 0x48000000u | ((CODE_B - (CODE_A + 0x08u)) & 0x03fffffcu));
				/* Block B: lmw r(rd), 0(r(ra_reg)); b CODE_END */
				put_ram(CODE_B + 0x00u, (46u << 26) | (rd << 21) | (ra_reg << 16));
				put_ram(CODE_B + 0x04u, 0x48000000u | ((CODE_END - (CODE_B + 0x04u)) & 0x03fffffcu));
				put_ram(CODE_END, 0x00000000u);

				/* Pre-compile B then A so A direct-chains straight to B->chain_code with dirty W6/W7. */
				ppc_jit_block blkB = {}, blkA = {};
				const uint32_t xl_key = (CODE_A & 0xfffff000u) | 1u;
				ppc_jit_aarch64_xlate_prepare(CODE_B, xl_key, ram + (CODE_B & 0xfffff000u) - base);
				bool okB = ppc_jit_aarch64_compile(CODE_B, ram, size, &blkB) && blkB.code;
				ppc_jit_aarch64_xlate_done(CODE_B, xl_key);
				ppc_jit_aarch64_xlate_prepare(CODE_A, xl_key, ram + (CODE_A & 0xfffff000u) - base);
				bool okA = ppc_jit_aarch64_compile(CODE_A, ram, size, &blkA) && blkA.code;
				ppc_jit_aarch64_xlate_done(CODE_A, xl_key);
				(void)okA; (void)okB;

				memset(raw, 0, PPCR_MSR);
				if (ra_reg == 4u) {
					raw[PPCR_GPR(1) / 4] = 0xCAFE1000u;
					raw[PPCR_GPR(2) / 4] = 0xBEEF2000u;
					raw[PPCR_GPR(4) / 4] = EA_CROSS;
				} else {
					raw[PPCR_GPR(1) / 4] = EA_CROSS + 32u;
					raw[PPCR_GPR(2) / 4] = EA_CROSS + 32u;
				}
				raw[PPCR_LR / 4] = CODE_END;
				raw[PPCR_PC / 4] = CODE_A;
				raw[PPCR_MSR / 4] = 0x00000010u; /* DR=1, IR=0 */
				h->clear_fault_regs(h->ctx);
				put_low(h->kdp + 8u, 0xfeedfaceu);

				h->exec(h->ctx, CODE_A);
				uint32_t dsisr = 0, dar = 0, srr0 = 0, srr1 = 0;
				h->read_fault_regs(h->ctx, &dsisr, &dar, &srr0, &srr1);
				*out_r1_dsi = raw[PPCR_GPR(11) / 4]; /* stop_handler: mfspr r11, SPRG1 (faulting r1) */
				*out_r2_dsi = get_low(h->kdp + 8u);   /* stop_handler: stmw r2, 8(KDP) */
				*out_dsisr = dsisr;
				*out_dar = dar;
				*out_srr0 = srr0;
			};

			uint32_t r1_off = 0, r2_off = 0, dsisr_off = 0, dar_off = 0, srr0_off = 0;
			uint32_t r1_on  = 0, r2_on  = 0, dsisr_on  = 0, dar_on  = 0, srr0_on  = 0;
			run_dsi(0, 4u, &r1_off, &r2_off, &dsisr_off, &dar_off, &srr0_off);
			run_dsi(1, 4u, &r1_on,  &r2_on,  &dsisr_on,  &dar_on,  &srr0_on);

			const char *cname = (multi ? (rd == 1u ? "lmw-r1-straddle-dsi" : "lmw-r2-straddle-dsi")
			                           : (rd == 1u ? "lmw-r1-nomulti-dsi" : "lmw-r2-nomulti-dsi"));
			const bool ok = (dsisr_on == 0x40000000u) && (dar_on == P2_EA) && (srr0_on == CODE_B) &&
			                (r1_on == r1_off) && (r2_on == r2_off) &&
			                (dsisr_on == dsisr_off) && (dar_on == dar_off) && (srr0_on == srr0_off);
			if (require(ok, cname))
				fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] case=%s PASS r1=%08x r2=%08x dar=%08x srr0=%08x\n",
				        cname, r1_on, r2_on, dar_on, srr0_on);
			else
				fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] DETAIL case=%s on=(r1=%08x r2=%08x dsisr=%08x dar=%08x srr0=%08x) off=(r1=%08x r2=%08x dsisr=%08x dar=%08x srr0=%08x)\n",
				        cname, r1_on, r2_on, dsisr_on, dar_on, srr0_on, r1_off, r2_off, dsisr_off, dar_off, srr0_off);

			/* 1b: lmw r(rd), 0(r(rd)) -- fails RED without W6/W7 staging because slow-exit
			 * would flush clobbered W6/W7 (0x11110001) before ppc_jit_interp_one reads r(rd). */
			uint32_t r1_ra = 0, r2_ra = 0, dsisr_ra = 0, dar_ra = 0, srr0_ra = 0;
			run_dsi(1, rd, &r1_ra, &r2_ra, &dsisr_ra, &dar_ra, &srr0_ra);
			const char *cname_ra = (multi ? (rd == 1u ? "lmw-r1-ra-straddle-dsi" : "lmw-r2-ra-straddle-dsi")
			                              : (rd == 1u ? "lmw-r1-ra-nomulti-dsi" : "lmw-r2-ra-nomulti-dsi"));
			const bool ok_ra = (dsisr_ra == 0x40000000u) && (dar_ra == P2_EA) && (srr0_ra == CODE_B);
			if (require(ok_ra, cname_ra))
				fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] case=%s PASS dar=%08x srr0=%08x\n",
				        cname_ra, dar_ra, srr0_ra);
			else
				fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] DETAIL case=%s dsisr=%08x dar=%08x srr0=%08x\n",
				        cname_ra, dsisr_ra, dar_ra, srr0_ra);
		}
	}

	/* 1c: !multi_try RA-eviction hazard: touch r3..r14 (saturating 8 RA slots) before lmw r3, 0(r10)
	 * where r10 = P1_EA + 0xfd0 (12 words on P1, r15 faults on P2); loading r3..r14 via ra_store
	 * would overwrite and evict RSTATE.gpr[10] before slow_exit replays lmw. */
	{
		const uint32_t EA_CROSS_12 = P1_EA + 0xfd0u;
		for (uint32_t i = 0; i < 12u; ++i)
			put_low(P1_PA + 0xfd0u + i * 4u, 0x33330001u + i);
		auto run_ra10 = [&](int pin_mode, uint32_t *out_r10, uint32_t *out_dsisr,
		                    uint32_t *out_dar, uint32_t *out_srr0) {
			s_pin_r1_r2_enabled = pin_mode;
			s_xl_multi_fast = 0;
			s_xl_fast_hit = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;
			ns_xlate_jit_test_data = NULL;
			guest_xlate_flush_all("pin-r1r2-mmu-ra10");
			memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
			ns_xlate_jit_tlb_clear_meta();
			ppc_jit_aarch64_flush();
			h->inv_cache(h->ctx);

			uint32_t off = 0;
			for (uint32_t rr = 3u; rr <= 14u; ++rr) {
				put_ram(CODE_B + off, (14u << 26) | (rr << 21) | (rr << 16) | (rr == 10u ? 0u : 1u));
				off += 4u;
			}
			const uint32_t lmw_pc = CODE_B + off;
			put_ram(lmw_pc, (46u << 26) | (3u << 21) | (10u << 16)); /* lmw r3, 0(r10) */
			put_ram(lmw_pc + 4u, 0x48000000u | ((CODE_END - (lmw_pc + 4u)) & 0x03fffffcu));
			put_ram(CODE_END, 0x00000000u);

			ppc_jit_block blkB = {};
			const uint32_t xl_key = (CODE_B & 0xfffff000u) | 1u;
			ppc_jit_aarch64_xlate_prepare(CODE_B, xl_key, ram + (CODE_B & 0xfffff000u) - base);
			bool okB = ppc_jit_aarch64_compile(CODE_B, ram, size, &blkB) && blkB.code;
			ppc_jit_aarch64_xlate_done(CODE_B, xl_key);
			(void)okB;

			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(10) / 4] = EA_CROSS_12;
			raw[PPCR_PC / 4] = CODE_B;
			raw[PPCR_MSR / 4] = 0x00000010u;
			h->clear_fault_regs(h->ctx);
			h->exec(h->ctx, CODE_B);
			uint32_t srr1_unused = 0;
			h->read_fault_regs(h->ctx, out_dsisr, out_dar, out_srr0, &srr1_unused);
			*out_r10 = raw[PPCR_GPR(10) / 4];
		};
		uint32_t r10_off = 0, dsisr_off = 0, dar_off = 0, srr0_off = 0;
		uint32_t r10_on = 0, dsisr_on = 0, dar_on = 0, srr0_on = 0;
		run_ra10(0, &r10_off, &dsisr_off, &dar_off, &srr0_off);
		run_ra10(1, &r10_on,  &dsisr_on,  &dar_on,  &srr0_on);
		const uint32_t want_lmw_pc = CODE_B + 48u;
		const bool ok_ra10 = (dsisr_on == 0x40000000u) && (dar_on == P2_EA) && (srr0_on == want_lmw_pc) &&
		                     (dsisr_on == dsisr_off) && (dar_on == dar_off) && (srr0_on == srr0_off);
		if (require(ok_ra10, "lmw-r3-ra12-nomulti-dsi"))
			fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] case=lmw-r3-ra12-nomulti-dsi PASS r10=%08x dar=%08x srr0=%08x\n",
			        r10_on, dar_on, srr0_on);
		else
			fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] DETAIL case=lmw-r3-ra12-nomulti-dsi on=(r10=%08x dsisr=%08x dar=%08x srr0=%08x) off=(r10=%08x dsisr=%08x dar=%08x srr0=%08x)\n",
			        r10_on, dsisr_on, dar_on, srr0_on, r10_off, dsisr_off, dar_off, srr0_off);
	}

	/* 2. Non-faulting lmw r1 inside mapped Page 1 after mtlr r1: verifies W6/W7 reload & lr_shadow invalidation. */
	for (int multi = 1; multi >= 0; --multi) {
		auto run_hit = [&](int pin_mode, uint32_t *out_r1, uint32_t *out_r2, uint32_t *out_pc) {
			s_pin_r1_r2_enabled = pin_mode;
			s_xl_multi_fast = multi;
			s_xl_fast_hit = 1;
			s_xl_cold_flush = 1;
			s_xl_hot_cold = 1;

			guest_xlate_flush_all("pin-r1r2-mmu-hit");
			memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
			ns_xlate_jit_tlb_clear_meta();
			ppc_jit_aarch64_flush();
			h->inv_cache(h->ctx);

			/* CODE_A: mtlr r1; lmw r1, 0(r4); blr */
			put_ram(CODE_A + 0x00u, 0x7C2803A6u); /* mtlr r1 */
			put_ram(CODE_A + 0x04u, (46u << 26) | (1u << 21) | (4u << 16)); /* lmw r1, 0(r4) */
			put_ram(CODE_A + 0x08u, 0x4E800020u); /* blr */
			put_ram(CODE_END,       0x60000000u); /* nop */
			put_ram(CODE_END + 4u,  0x7C230B78u); /* mr r3, r1 */
			put_ram(CODE_END + 8u,  0x7C441378u); /* mr r4, r2 */
			put_ram(CODE_END + 12u, 0x48000000u | (((base + 0x8000u) - (CODE_END + 12u)) & 0x03fffffcu)); /* b SENTINEL */

			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(1) / 4] = CODE_END;
			raw[PPCR_GPR(2) / 4] = 0x12345678u;
			raw[PPCR_GPR(4) / 4] = EA_HIT;
			raw[PPCR_PC / 4] = CODE_A;
			raw[PPCR_MSR / 4] = 0x00000010u;
			h->clear_fault_regs(h->ctx);

			h->exec(h->ctx, CODE_A);
			*out_r1 = raw[PPCR_GPR(3) / 4];
			*out_r2 = raw[PPCR_GPR(4) / 4];
			*out_pc = raw[PPCR_PC / 4];
		};

		uint32_t r1_off = 0, r2_off = 0, pc_off = 0;
		uint32_t r1_on  = 0, r2_on  = 0, pc_on  = 0;
		run_hit(0, &r1_off, &r2_off, &pc_off);
		run_hit(1, &r1_on,  &r2_on,  &pc_on);
		const char *cname = multi ? "lmw-r1-hit-multi" : "lmw-r1-hit-nomulti";
		const bool ok = (r1_on == 0x22220001u) && (r2_on == 0x22220002u) &&
		                (r1_on == r1_off) && (r2_on == r2_off) && (pc_on == pc_off);
		if (require(ok, cname))
			fprintf(stderr, "[JIT-PIN-R1R2-MMU-SELFTEST] case=%s PASS r1=%08x r2=%08x\n",
			        cname, r1_on, r2_on);
	}

	s_pin_r1_r2_enabled = saved_pin;
	s_xl_multi_fast = saved_multi;
	s_xl_fast_hit = saved_fast_hit;
	s_xl_cold_flush = saved_cold_flush;
	s_xl_hot_cold = saved_hot_cold;
	ns_xlate_jit_test_data = saved_td;
	guest_xlate_flush_all("pin-r1r2-mmu-exit");
	ppc_jit_aarch64_flush();
	return all_ok;
}
#else
bool ppc_jit_aarch64_test_pin_r1_r2(uint8_t *, size_t, powerpc_registers *)
{
	return true;
}
bool ppc_jit_aarch64_test_pin_r1_r2_mmu(uint8_t *, size_t, powerpc_registers *,
                                        const ppc_jit_xlate_stwcx_host *)
{
	return true;
}
#endif
