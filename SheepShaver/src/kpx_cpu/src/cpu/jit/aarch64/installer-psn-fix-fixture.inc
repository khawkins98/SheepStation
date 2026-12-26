/* #3245: NS_TEST_JIT_INSTALLER_PSN_FIX native fixture. Real compiler, real compile hook, real
 * generated code, private NS_TEST_HEX RAM (no ISO, ROM or guest image).
 *
 * Layout (page P, anchor A = P + 0x3c4, the stock page offset seen in 13 of 14 retained images):
 *   A-0x1c .. A-0x04  the loop tail after `bl TickCount` (7 ISO words: lwz r2; subf r0,r27,r3;
 *                     cmplwi r0,600; bge A; clrlwi r0,r30,24; cmplwi r0,0; beq LOOP)
 *   A      .. A+0x40  the 17 pinned words (copy guarded by bne +0x08 / beq +0x14)
 *   A+0x44            b W (W = P+0x800, never compiled: the "returned to caller" PC)
 * Stack r1 = S: activeTime at S+0x308, launch PSN at S+0x35c/0x360. r24 = O, the caller's slot,
 * seeded with the previous helper's PSN (the stall's 0:01db0001).
 *
 * Cases (each re-seeds Apple's bytes and flushes the JIT first):
 *   timeout   anchor entry, r31=-600 (procNotFound after 600 ticks), active=0: stock keeps the
 *             old PSN (the #3245 stall), fixed publishes; both end with r31=0.
 *   inactive  anchor entry, r31=0, active=0, cancel flag set: stock keeps, fixed publishes.
 *   control   anchor entry, r31=0, active=5: both publish (Apple's own success path).
 *   tail-timeout  the stall path itself, entered at the loop tail (A-0x1c) from Apple's
 *             bytes: 700 ticks of procNotFound; also pins the block lengths the reach argument
 *             rests on (tail block 4 words; anchor block 3 stock, 13 patched).
 *   tail-cancel   the cancel-flag fall-through from the loop tail: still enters at the anchor.
 *   stale     a block at anchor+0x0c compiled from Apple's bytes BEFORE the hook, then the
 *             anchor compiles: fixed drops it (invalidation) and its recompile publishes.
 * Returns true when every case matches the switch state the hook resolved. Prints one
 * [INSTALL-PSN-FIX-SELFTEST] line per case. Not covered: XLATE frames (the tool unit test
 * covers the translated write and the page cut), the interpreter. */
bool ppc_jit_aarch64_test_installer_psn_fix(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
#if defined(PPC_JIT_STANDALONE_HARNESS)
	(void)ram; (void)size; (void)regs;
	return false;
#else
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const uint32_t P = base + 0x00380000u, A = P + 0x3c4u, T = A - 0x1cu, W = P + 0x800u;
	const uint32_t LOOP = A - 4u - 0xd8u;   /* beq -0xd8 at A-4: back to the WaitNextEvent call */
	const uint32_t S = base + 0x00390000u, O = base + 0x003a0000u;
	static const uint32_t tail[7] = {0x80410014u, 0x7c1b1850u, 0x28000258u, 0x40800010u,
	                                 0x57c0063eu, 0x28000000u, 0x4182ff28u};
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto get = [&](uint32_t at) { return ns_installer_psn_fix::word(ram + at - base); };
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
	auto seed = [&]() {
		ppc_jit_aarch64_flush();
		for (unsigned i = 0; i < 7; ++i) put(T + i * 4u, tail[i]);
		for (unsigned i = 0; i < ns_installer_psn_fix::kCount; ++i)
			put(A + i * 4u, ns_installer_psn_fix::kWords[i]);
		put(A + 0x44u, 0x48000000u | ((W - (A + 0x44u)) & 0x03fffffcu));   /* b W */
		put(S + 0x14u, 0); put(S + 0x308u, 0);
		put(S + 0x35cu, 0x00000000u); put(S + 0x360u, 0x01de0002u);   /* Drive Setup */
		put(O, 0x00000000u); put(O + 4u, 0x01db0001u);                  /* DFA Server */
	};
	/* Minimal dispatcher: compile at PC, run, repeat until the block leaves for W or LOOP. */
	auto run_from = [&](uint32_t pc) -> uint32_t {
		raw[PPCR_PC / 4] = pc;
		for (int step = 0; step < 8; ++step) {
			const uint32_t at = raw[PPCR_PC / 4];
			if (at == W || at == LOOP) return at;
			ppc_jit_block b = {};
			if (!ppc_jit_aarch64_compile(at, ram, size, &b) || !b.code || !b.complete) return 0;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
		}
		return 0;
	};
	auto regs_for = [&](uint32_t r31, uint32_t r30, uint32_t r27, uint32_t r3) {
		raw[PPCR_GPR(1) / 4] = S; raw[PPCR_GPR(24) / 4] = O;
		raw[PPCR_GPR(31) / 4] = r31; raw[PPCR_GPR(30) / 4] = r30;
		raw[PPCR_GPR(27) / 4] = r27; raw[PPCR_GPR(3) / 4] = r3;
	};
	auto published = [&]() { return get(O) == 0 && get(O + 4u) == 0x01de0002u; };
	auto kept = [&]() { return get(O) == 0 && get(O + 4u) == 0x01db0001u; };
	bool ok = true;
	int enabled = -1;
	auto report = [&](const char *name, bool want_publish, bool exit_ok, bool extra_ok) {
		if (enabled < 0) enabled = installer_psn_fix;
		const bool pub = published(), keep = kept();
		const bool pass = exit_ok && extra_ok && (want_publish ? pub : keep);
		fprintf(stderr, "[INSTALL-PSN-FIX-SELFTEST] case=%s enabled=%d published=%d kept=%d "
		        "r31=%08x slot=%08x:%08x targets=%08x/%08x %s\n", name, enabled, pub ? 1 : 0,
		        keep ? 1 : 0, raw[PPCR_GPR(31) / 4], get(O), get(O + 4u), get(A + 8u),
		        get(A + 0x14u), pass ? "PASS" : "FAIL");
		ok = ok && pass;
	};
	/* Resolve the switch the hook uses before computing expectations. */
	/* A zero word never compiles, but the hook resolves its switch before that refusal. */
	seed(); { ppc_jit_block b = {}; (void)ppc_jit_aarch64_compile(W + 0x100u, ram, size, &b); }
	const bool fixed = installer_psn_fix == 1;

	seed(); regs_for(0xfffffda8u, 0, 0, 0);
	{ const uint32_t end = run_from(A);
	  report("timeout", fixed, end == W, raw[PPCR_GPR(31) / 4] == 0); }

	seed(); regs_for(0, 1, 0, 0);
	{ const uint32_t end = run_from(A);
	  report("inactive", fixed, end == W, raw[PPCR_GPR(31) / 4] == 0); }

	seed(); put(S + 0x308u, 5); regs_for(0, 0, 0, 0);
	{ const uint32_t end = run_from(A);
	  report("control", true, end == W, raw[PPCR_GPR(31) / 4] == 0); }

	/* The real stall path, entered from the loop tail (A-0x1c, after `bl TickCount`) with
	 * Apple's bytes: 700 ticks of procNotFound take the bge to the anchor. Block lengths are
	 * printed because they ARE the reach argument: every conditional branch ends a block. */
	seed(); regs_for(0xfffffda8u, 0, 100, 800);
	{ const uint32_t end = run_from(T);
	  const struct jit_bc_entry *te = jit_bc_lookup(T), *ae = jit_bc_lookup(A);
	  const bool ebb_on = jit_same_page_ebb_enabled();
	  const int want_tail = ebb_on ? (fixed ? 7 : 20) : 4;
	  const int want_anchor = ebb_on ? 18 : (fixed ? 13 : 3);
	  fprintf(stderr, "[INSTALL-PSN-FIX-SELFTEST] blocks tail_insns=%d anchor_insns=%d ebb=%d "
	          "(stock anchor block ends at its bne: 3; patched runs to +0x30: 13; ebb: tail=%d anchor=18)\n",
	          te ? te->n_insns : -1, ae ? ae->n_insns : -1, ebb_on ? 1 : 0, want_tail);
	  report("tail-timeout", fixed, end == W && te && te->n_insns == want_tail &&
	         ae && ae->n_insns == want_anchor, raw[PPCR_GPR(31) / 4] == 0); }

	/* Cancel-flag exit from the loop tail (<600 ticks, r30=1): still enters at the anchor. */
	seed(); regs_for(0xfffffda8u, 1, 100, 110);
	{ const uint32_t end = run_from(T);
	  report("tail-cancel", fixed, end == W, raw[PPCR_GPR(31) / 4] == 0xfffffda8u); }

	/* Defence for an entry the reach argument does not expect: a block at anchor+0x0c (the
	 * beq's own block in Apple's code) translated BEFORE the hook ran must not survive it. */
	seed();
	{   put(S + 0x308u, 5); regs_for(0, 0, 0, 0);
		const uint32_t first = run_from(A + 0x0cu);     /* compiles A+0x0c from Apple's bytes */
		const bool stale_compiled = jit_bc_lookup(A + 0x0cu) != NULL;
		put(S + 0x308u, 0); put(O, 0); put(O + 4u, 0x01db0001u);
		regs_for(0xfffffda8u, 0, 0, 0);
		const uint32_t second = run_from(A);            /* hook: apply + invalidate */
		const bool stale_dropped = jit_bc_lookup(A + 0x0cu) == NULL;
		put(O, 0); put(O + 4u, 0x01db0001u);
		regs_for(0, 0, 0, 0);
		const uint32_t third = run_from(A + 0x0cu);     /* active time 0 at the beq */
		fprintf(stderr, "[INSTALL-PSN-FIX-SELFTEST] stale-detail first=%08x second=%08x "
		        "third=%08x compiled_before=%d dropped_by_hook=%d\n", first, second, third,
		        stale_compiled ? 1 : 0, stale_dropped ? 1 : 0);
		report("stale", fixed, first == W && second == W && third == W,
		       stale_compiled && stale_dropped == fixed && raw[PPCR_GPR(31) / 4] == 0);
	}
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	ppc_jit_aarch64_flush();
	return ok;
#endif
}
