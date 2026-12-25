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
	ppc_jit_aarch64_flush();
	return all_ok;
}
#else
bool ppc_jit_aarch64_test_pin_r1_r2(uint8_t *, size_t, powerpc_registers *)
{
	return true;
}
#endif
