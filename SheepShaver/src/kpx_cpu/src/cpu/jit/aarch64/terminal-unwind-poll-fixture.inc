/* #2975: the block-entry spcflags poll returns to the dispatcher for SPCFLAG_CPU_TERMINAL_UNWIND
 * (bit 31).  Private NS_TEST_HOST_QUIT_DEPTH fixture: real compiler, real generated code, the
 * live spcflags word.  Block A = `addi r4,r4,1 ; b W` (W never compiled), compiled WITH its
 * entry poll (a RAM block outside every skip-poll range).
 *   BODY      r4 == 1, PC == W    the poll fell through into the body
 *   RETURNED  r4 == 0, PC == A    the poll returned at the block start
 * For each `flag`, returns 1 for RETURNED, 0 for BODY, -1 otherwise.  The caller pins: bit 31
 * returns (the new bit is inside the poll mask), bit 0 returns (control: EXEC_RETURN), bit 11
 * runs the body (control: a bit outside the mask), and no flag runs the body.  Also reports the
 * emitted poll's AND word so a runner can pin the encoding.  Not covered: arena/DR blocks,
 * which have no entry poll (they reach check_spcflags through the dispatcher, like before). */
int ppc_jit_aarch64_test_entry_poll_flag(uint8_t *ram, size_t size, powerpc_registers *regs,
                                         uint32_t flag)
{ JitCompilerState jit{};
#if defined(PPC_JIT_STANDALONE_HARNESS)
	(void)ram; (void)size; (void)regs; (void)flag;
	return -1;
#else
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return -1;
	const uint32_t A = base + 0x00380000u, W = A + 0x100u;
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
	ppc_jit_aarch64_flush();
	put(A, 0x38840001u);                                       /* addi r4,r4,1 */
	put(A + 4, 0x48000000u | ((W - (A + 4)) & 0x03fffffcu));  /* b W */
	ppc_jit_block b = {};
	int outcome = -1;
	if (ppc_jit_aarch64_compile(A, ram, size, &b) && b.code) {
		/* the poll's AND word, for the runner (first one in the block's code) */
		static bool reported = false;
		for (size_t i = 0; !reported && i + 4 <= b.code_size; i += 4) {
			const uint32_t w = *(const uint32_t *)((const uint8_t *)b.code + i);
			if ((w & 0xffc00000u) == 0x12000000u && (w & 0x3ffu) == ((RTMP0 << 5) | RTMP0)) {
				fprintf(stderr, "[HOST-QUIT-DEPTH-SELFTEST] entry-poll and=%08x code_size=%zu\n",
				        w, (size_t)b.code_size);
				reported = true;
			}
		}
		raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = A;
		raw[PPCR_SPCFLAGS / 4] = flag;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
		const uint32_t r4 = raw[PPCR_GPR(4) / 4], npc = raw[PPCR_PC / 4];
		if (r4 == 0 && npc == A) outcome = 1;
		else if (r4 == 1 && npc == W) outcome = 0;
	}
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	ppc_jit_aarch64_flush();
	return outcome;
#endif
}
