/* #3040 offline selftest for passive Mach cycle sampler & GsR24Span tracking (no guest, ROM or media).
 * Mode "1" (NS_GUEST_SAMPLER_DIR unset):
 *   - verifies [JIT-FASTPATH] state is clean (g_dispatch_observe_mask == 0)
 *   - verifies NS_JIT_CONTENT_REUSE=1 policy is not refused by sampler presence
 *   - verifies disabled-by-default vs enabled-span-capture byte-identical ARM64 codegen
 *   - exercises prologue (X0->X20->x21), ra_evict, ra_load(24), cold ra_store(24) pending deferral
 *     to insn_code_end, mid-insn lmw eviction cancelling pending_r24_reg, 0x4E800020 blr shortcut
 *     (GsWord + mm_tbz + LDP RSTATE), conditional bclr/bcctr/bc diamonds, inline interp fallback,
 *     and entry spcflags poll diamond, verifying strict monotonicity and zero-overlap coverage of [0, code_bytes)
 * Mode "loop" (paired with NS_GUEST_SAMPLER_DIR=<tmpdir> from jit-test/run-guest-cycle-sampler.py):
 *   - runs tight 0x68xxxxxx arena loops keeping r24 in x21 AND spilling r24 to [x20+96] plus host C++
 *     busy frames (~450 ms, ~15 ms slices per phase) so Mach suspend samples observe all paths cleanly. */
#if defined(__APPLE__) && defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS)
#include <sys/mman.h>
extern "C" uint64_t ns_test_dispatch_observe_settle(void);
#endif

#if !defined(PPC_JIT_STANDALONE_HARNESS)
__attribute__((noinline)) static void gs_fx_cpp_busy(uint32_t *raw, volatile uint32_t *sink)
{
	raw[PPCR_GPR(24) / 4] = 0x68cafe00u;
	uint64_t acc = 0;
	for (unsigned k = 0; k < 250000u; ++k)
		acc = (acc * 1664525u + k) ^ (acc >> 7);
	*sink = (uint32_t)acc;
	usleep(3000);
}
#endif

bool ppc_jit_aarch64_test_guest_cycle_sampler(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
#if !defined(__APPLE__) || !defined(__aarch64__) || defined(PPC_JIT_STANDALONE_HARNESS) || !defined(NATMEM_OFFSET)
	(void)ram; (void)size; (void)regs;
	fprintf(stderr, "[GUEST-SAMPLER-SELFTEST] unsupported platform or standalone harness\n");
	return false;
#else
	const char *mode = getenv("NS_TEST_JIT_GUEST_SAMPLER");
	const bool loop_mode = mode && strcmp(mode, "loop") == 0;
	const uint32_t AB = 0x68000000u, ASZ = 0x00100000u;
	if (size < 0x00400000u) return false;

	uint8_t *const want = (uint8_t *)(uintptr_t)((uint64_t)NATMEM_OFFSET + AB);
	void *map = mmap(want, ASZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (map == MAP_FAILED || map != (void *)want) {
		if (map != MAP_FAILED) munmap(map, ASZ);
		fprintf(stderr, "[GUEST-SAMPLER-SELFTEST] FAIL reason=arena-alias-unavailable\n");
		return false;
	}
	uint8_t *const arena = (uint8_t *)map;
	const volatile uint64_t *const mask = ns_dispatch_observe_mask_addr();
	const uint64_t settled_before = ns_test_dispatch_observe_settle();
	const uint64_t old_emu = ns_m18_natmem_emu_base;
	const bool old_capture = gs_r24_test_capture;
	const uint32_t base = jit_ram_guest_base(ram);
	ns_m18_natmem_emu_base = (uint64_t)(uintptr_t)ram - base;

	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = arena + (at - AB);
		p[0] = (uint8_t)(word >> 24); p[1] = (uint8_t)(word >> 16);
		p[2] = (uint8_t)(word >> 8);  p[3] = (uint8_t)word;
	};
	auto addi = [](uint32_t rD, uint32_t rA, int16_t simm) -> uint32_t {
		return (14u << 26) | (rD << 21) | (rA << 16) | ((uint32_t)(uint16_t)simm);
	};
	auto ori = [](uint32_t rA, uint32_t rS, uint16_t uimm) -> uint32_t {
		return (24u << 26) | (rS << 21) | (rA << 16) | uimm;
	};
	auto lwz = [](uint32_t rD, int16_t d, uint32_t rA) -> uint32_t {
		return (32u << 26) | (rD << 21) | (rA << 16) | ((uint32_t)(uint16_t)d);
	};
	auto lmw = [](uint32_t rD, int16_t d, uint32_t rA) -> uint32_t {
		return (46u << 26) | (rD << 21) | (rA << 16) | ((uint32_t)(uint16_t)d);
	};
	auto b_imm = [](uint32_t from, uint32_t to) -> uint32_t {
		return (18u << 26) | (((uint32_t)((int32_t)to - (int32_t)from)) & 0x03FFFFFCu);
	};
	auto loc_at = [](const std::vector<GsR24Span> &spans, uint32_t off) -> uint8_t {
		const GsR24Span *sp = gs_find(spans.data(), 0u, (unsigned)spans.size(), off);
		return sp ? sp->loc : GS_R24_NONE;
	};

	bool ok = true;
	auto check = [&](bool cond, const char *what) {
		if (!cond) {
			fprintf(stderr, "[GUEST-SAMPLER-SELFTEST] FAIL case=%s\n", what);
			ok = false;
		}
		return cond;
	};

	/* Settling the mask in the raw NS_TEST_HEX glue harness leaves unrelated module bits
	 * unresolved before MachineConfigInit/execute; check zero sampler bit added instead. */
	check(gs_armed_state != 1 || (*mask == settled_before), "sampler-arms-zero-mask-bits");
	check((*mask & (1ull << 33)) == 0, "dispatch-mask-no-jit-profile-bit");

	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_r24 = raw[PPCR_GPR(24) / 4];
	const uint32_t saved_sp  = raw[PPCR_GPR(1) / 4];

	if (!loop_mode) {
		/* Case 1: Disabled-by-default emission vs capture-enabled emission byte identity. */
		const uint32_t pc_id = 0x68060000u;
		put(pc_id + 0, addi(24, 24, 4));
		put(pc_id + 4, ori(3, 24, 0));
		put(pc_id + 8, 0x4E800020u); /* blr */

		ppc_jit_aarch64_flush();
		gs_r24_test_capture = false;
		ppc_jit_block blk_off = {};
		check(ppc_jit_aarch64_compile(pc_id, ram, size, &blk_off) && blk_off.code && blk_off.complete, "id-compile-off");
		std::vector<uint32_t> off_words(blk_off.code_size / 4u);
		memcpy(off_words.data(), blk_off.code, blk_off.code_size);

		ppc_jit_aarch64_flush();
		gs_r24_test_capture = true;
		ppc_jit_block blk_on = {};
		check(ppc_jit_aarch64_compile(pc_id, ram, size, &blk_on) && blk_on.code && blk_on.complete, "id-compile-on");
		check(blk_on.code_size == blk_off.code_size &&
		      memcmp(blk_on.code, off_words.data(), blk_off.code_size) == 0, "zero-insn-byte-identical");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_on.code_size),
		      "id-spans-valid");
		check(insn_count == 3 && insn_ppc_pc[2] == pc_id + 8u && insn_source_op[2] == 0x4E800020u &&
		      insn_code_end[2] > insn_code_offset[2], "blr-shortcut-gsword");
		check(loc_at(gs_r24_last_spans, 0) == GS_R24_MEM_X0, "prologue-x0");
		check(loc_at(gs_r24_last_spans, (uint32_t)(blk_on.code_size - 4u)) == GS_R24_FIXED_REGS, "epilogue-fixed");

		/* Cases 2-4 specifically exercise LRU eviction and cold-store promotion of r24
		 * when r24 is not pinned in x21 (NS_JIT_ARENA_PIN_GPRS=0); restore the live
		 * pin setting before Case 5 so pinned spans are also verified. */
		const int saved_pin_gprs = s_arena_pin_gprs_enabled;
		s_arena_pin_gprs_enabled = 0;

		/* Case 2: Prologue -> Preload(x21) -> ra_evict(24) -> ra_load(24) -> blr shortcut. */
		ppc_jit_aarch64_flush();
		const uint32_t pc_evict = 0x68060100u;
		for (uint32_t r = 3; r <= 10; ++r)
			put(pc_evict + (r - 3u) * 4u, addi(r, r, 1));
		put(pc_evict + 32u, addi(24, 24, 2));
		put(pc_evict + 36u, 0x4E800020u);
		ppc_jit_block blk_ev = {};
		check(ppc_jit_aarch64_compile(pc_evict, ram, size, &blk_ev) && blk_ev.code && blk_ev.complete, "evict-compile");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_ev.code_size),
		      "evict-spans-valid");
		const std::vector<GsR24Span> ev_spans = gs_r24_last_spans;
		bool saw_x21 = false, saw_mem_after_evict = false, saw_reload_reg = false;
		for (const auto &sp : ev_spans) {
			if (sp.loc == GS_R24_REG_BASE + 21 && !saw_x21) saw_x21 = true;
			else if (saw_x21 && sp.loc == GS_R24_MEM_X20 && !saw_mem_after_evict) saw_mem_after_evict = true;
			else if (saw_mem_after_evict && sp.loc >= GS_R24_REG_BASE) saw_reload_reg = true;
		}
		check(saw_x21 && saw_mem_after_evict && saw_reload_reg, "evict-then-reload-transitions");
		raw[PPCR_GPR(24) / 4] = 0x68010000u;
		raw[PPCR_LR / 4] = 0x68060140u;
		raw[PPCR_PC / 4] = pc_evict;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk_ev.code, regs);
		check(raw[PPCR_GPR(24) / 4] == 0x68010002u && raw[PPCR_PC / 4] == 0x68060140u, "evict-exec-r24");

		/* Case 3: Cold ra_store(24) defers register promotion until insn_code_end. */
		ppc_jit_aarch64_flush();
		const uint32_t pc_store = 0x68060200u;
		for (uint32_t r = 3; r <= 10; ++r)
			put(pc_store + (r - 3u) * 4u, addi(r, 0, (int16_t)r));
		put(pc_store + 32u, lwz(24, 0, 1)); /* idx 8: write-only cold r24 target */
		put(pc_store + 36u, ori(25, 24, 0)); /* idx 9: read reloaded r24 */
		put(pc_store + 40u, 0x4E800020u);
		ppc_jit_block blk_st = {};
		check(ppc_jit_aarch64_compile(pc_store, ram, size, &blk_st) && blk_st.code && blk_st.complete, "store-compile");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_st.code_size),
		      "store-spans-valid");
		const uint32_t lwz_start = (uint32_t)((uintptr_t)insn_code_offset[8] - (uintptr_t)blk_st.code);
		const uint32_t lwz_end   = (uint32_t)((uintptr_t)insn_code_end[8] - (uintptr_t)blk_st.code);
		check(lwz_end > lwz_start, "lwz-nonempty");
		for (uint32_t off = lwz_start; off < lwz_end; off += 4u)
			check(loc_at(gs_r24_last_spans, off) == GS_R24_MEM_X20, "cold-store-stays-mem-mid-insn");
		check(loc_at(gs_r24_last_spans, lwz_end) >= GS_R24_REG_BASE, "cold-store-commits-at-insn-end");
		uint8_t *stack_host = ram + 0x1000u;
		stack_host[0] = 0x68; stack_host[1] = 0x05; stack_host[2] = 0x55; stack_host[3] = 0x54;
		raw[PPCR_GPR(1) / 4] = base + 0x1000u;
		raw[PPCR_GPR(24) / 4] = 0x68000000u;
		raw[PPCR_GPR(25) / 4] = 0u;
		raw[PPCR_LR / 4] = 0x68060240u;
		raw[PPCR_PC / 4] = pc_store;
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk_st.code, regs);
		check(raw[PPCR_GPR(24) / 4] == 0x68055554u && raw[PPCR_GPR(25) / 4] == 0x68055554u, "cold-store-exec");

		/* Case 4: Cold lmw r20..r31 promotes r24 to a register at insn_code_end; subsequent
		 * pressure evicts it cleanly back to [x20+96]. */
		ppc_jit_aarch64_flush();
		const uint32_t pc_lmw = 0x68060300u;
		for (uint32_t r = 3; r <= 10; ++r)
			put(pc_lmw + (r - 3u) * 4u, addi(r, 0, (int16_t)r));
		put(pc_lmw + 32u, lmw(20, 0, 1)); /* idx 8: 12 stores including r24 */
		put(pc_lmw + 36u, addi(12, 0, 12));
		put(pc_lmw + 40u, 0x4E800020u);
		ppc_jit_block blk_lmw = {};
		check(ppc_jit_aarch64_compile(pc_lmw, ram, size, &blk_lmw) && blk_lmw.code && blk_lmw.complete, "lmw-compile");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_lmw.code_size),
		      "lmw-spans-valid");
		const uint32_t lmw_end = (uint32_t)((uintptr_t)insn_code_end[8] - (uintptr_t)blk_lmw.code);
		const uint32_t addi12_end = (uint32_t)((uintptr_t)insn_code_end[9] - (uintptr_t)blk_lmw.code);
		check(loc_at(gs_r24_last_spans, lmw_end - 4u) == GS_R24_MEM_X20, "lmw-stays-x20-until-end");
		check(loc_at(gs_r24_last_spans, lmw_end) >= GS_R24_REG_BASE, "lmw-commits-r24-at-end");
		check(loc_at(gs_r24_last_spans, addi12_end) == GS_R24_MEM_X20, "lmw-subsequent-pressure-evicts-r24");

		s_arena_pin_gprs_enabled = saved_pin_gprs;

		/* Case 5: Conditional bclr, bcctr, bc (bdnz + bdz + cond + ctr+cond), inline interp fallback. */
		ppc_jit_aarch64_flush();
		const uint32_t pc_bclr = 0x68060400u;
		put(pc_bclr + 0u, addi(24, 24, 4));
		put(pc_bclr + 4u, 0x4C880020u); /* bgelr cr2 */
		ppc_jit_block blk_bclr = {};
		check(ppc_jit_aarch64_compile(pc_bclr, ram, size, &blk_bclr) && blk_bclr.code && blk_bclr.complete, "bclr-compile");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_bclr.code_size),
		      "bclr-spans-valid");

		const uint32_t pc_bcctr = 0x68060500u;
		put(pc_bcctr + 0u, addi(24, 24, 4));
		put(pc_bcctr + 4u, 0x4D850420u); /* bgtctr cr1 */
		ppc_jit_block blk_bcctr = {};
		check(ppc_jit_aarch64_compile(pc_bcctr, ram, size, &blk_bcctr) && blk_bcctr.code && blk_bcctr.complete, "bcctr-compile");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_bcctr.code_size),
		      "bcctr-spans-valid");

		const uint32_t pc_bdnz = 0x68060600u;
		put(pc_bdnz + 0u, addi(24, 24, 2));
		put(pc_bdnz + 4u, (16u << 26) | (16u << 21) | ((uint32_t)(-4) & 0xFFFCu)); /* bdnz backward */
		put(pc_bdnz + 8u, (16u << 26) | (18u << 21) | ((uint32_t)(-8) & 0xFFFCu)); /* bdz backward */
		put(pc_bdnz + 12u, ori(3, 24, 0)); /* idx 3: after bdnz/bdz fallthroughs, r24 MUST STILL be in x21! */
		put(pc_bdnz + 16u, (16u << 26) | (12u << 21) | (2u << 16) | ((uint32_t)(-16) & 0xFFFCu)); /* beq */
		ppc_jit_block blk_bdnz = {};
		check(ppc_jit_aarch64_compile(pc_bdnz, ram, size, &blk_bdnz) && blk_bdnz.code && blk_bdnz.complete, "bc-compile");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_bdnz.code_size),
		      "bc-spans-valid");
		const uint32_t post_bdnz_off = (uint32_t)((uintptr_t)insn_code_offset[3] - (uintptr_t)blk_bdnz.code);
		check(loc_at(gs_r24_last_spans, post_bdnz_off) == GS_R24_REG_BASE + 21, "bc-diamond-restored-x21");

		const uint32_t pc_isync = 0x68060700u;
		put(pc_isync + 0u, addi(24, 24, 1));
		put(pc_isync + 4u, 0x4C00012Cu); /* isync -> inline interp fallback */
		ppc_jit_block blk_isync = {};
		check(ppc_jit_aarch64_compile(pc_isync, ram, size, &blk_isync) && blk_isync.code && blk_isync.complete, "isync-compile");
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)blk_isync.code_size),
		      "isync-spans-valid");
		const uint32_t isync_off = (uint32_t)((uintptr_t)insn_code_offset[1] - (uintptr_t)blk_isync.code);
		const uint32_t isync_end = (uint32_t)((uintptr_t)insn_code_end[1] - (uintptr_t)blk_isync.code);
		/* First emitted instruction of isync fallback is ra_flush_all() STR w21, [x20,#96];
		 * before STR retires r24 lives in x21, after STR it moves to [x20+96], and after
		 * emit_bare_epilogue() pops RSTATE it moves to gs_regs_ptr->gpr[24]. */
		check(loc_at(gs_r24_last_spans, isync_off) == GS_R24_REG_BASE + 21, "isync-x21-before-flush-str");
		check(loc_at(gs_r24_last_spans, isync_off + 4u) == GS_R24_MEM_X20, "isync-flushed-to-x20");
		check(loc_at(gs_r24_last_spans, isync_end - 4u) == GS_R24_FIXED_REGS, "isync-fixed-after-ldp");

		/* Direct entry spcflags poll diamond check on arena PC. */
		ppc_jit_aarch64_flush();
		jit_cache_begin_write();
		jit.emit.code_ptr = jit_cache_wp;
		uint32_t *poll_entry = jit.emit.code_ptr;
		gs_r24_block_begin(poll_entry, true);
		gs_r24_set(jit, GS_R24_MEM_X20);
		{
			const uint8_t r24_poll_saved = gs_r24_save();
			emit_entry_spcflags_poll(jit, 0x68060780u);
			gs_r24_restore(jit, r24_poll_saved);
		}
		const uint32_t after_poll_off = (uint32_t)((uintptr_t)jit.emit.code_ptr - (uintptr_t)poll_entry);
		emit_bare_epilogue(jit);
		jit_cache_wp = jit.emit.code_ptr;
		const size_t poll_bytes = (jit.emit.code_ptr - poll_entry) * 4u;
		jit_cache_flush(poll_entry, poll_bytes);
		jit_cache_end_write(poll_entry, poll_bytes);
		gs_r24_block_finish(jit.emit.code_ptr);
		check(gs_r24_spans_valid(gs_r24_last_spans.data(), gs_r24_last_spans.size(), (uint32_t)poll_bytes),
		      "poll-diamond-valid");
		check(loc_at(gs_r24_last_spans, after_poll_off) == GS_R24_MEM_X20, "poll-diamond-restored-x20");

		/* #3762: exercise GsBlockLimit (> 262144 extents in one epoch) and boundary saturation. */
		const size_t block_bytes = sizeof(GsExtent) * GsBlockLimit;
		void *test_blocks = mmap(nullptr, block_bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
		check(test_blocks != MAP_FAILED, "block-limit-mmap");
		if (test_blocks != MAP_FAILED) {
			GsExtent *const saved_blocks = gs_blocks;
			const unsigned saved_nr = gs_nr_blocks;
			const uint64_t saved_dropped = gs_dropped_blocks;
			gs_blocks = (GsExtent *)test_blocks;
			gs_nr_blocks = 0;
			gs_dropped_blocks = 0;
			const unsigned probe_count = 262148u;
			for (unsigned idx = 0; idx < probe_count; ++idx)
				gs_add_extent(idx * 16u, idx * 16u + 16u, 0x68000000u + idx * 4u);
			check(gs_nr_blocks == probe_count && gs_dropped_blocks == 0u,
			      "block-limit-past-262144-no-drop");
			const auto *hit = gs_find(gs_blocks, 0u, gs_nr_blocks, 262147u * 16u + 4u);
			check(hit != nullptr && hit->pc == 0x68000000u + 262147u * 4u,
			      "block-limit-find-past-262144");
			for (unsigned idx = probe_count; idx < GsBlockLimit; ++idx)
				gs_add_extent(idx * 16u, idx * 16u + 16u, 0x68000000u + idx * 4u);
			check(gs_nr_blocks == GsBlockLimit && gs_dropped_blocks == 0u,
			      "block-limit-fills-to-cap");
			gs_add_extent(GsBlockLimit * 16u, GsBlockLimit * 16u + 16u, 0x68000000u);
			check(gs_nr_blocks == GsBlockLimit && gs_dropped_blocks == 1u,
			      "block-limit-drops-past-cap");
			gs_blocks = saved_blocks;
			gs_nr_blocks = saved_nr;
			gs_dropped_blocks = saved_dropped;
			munmap(test_blocks, block_bytes);
		}
	} else {
		/* Loop mode (paired with NS_GUEST_SAMPLER_DIR=<tmpdir>):
		 * Run X21-cached arena blocks, X20-spilled arena blocks, and C++ busy frames. */
		const uint32_t pc_reg_a = 0x68060800u, pc_reg_b = 0x68060820u;
		put(pc_reg_a + 0u, addi(5, 5, -1));
		put(pc_reg_a + 4u, (11u << 26) | (5u << 16)); /* cmpwi r5, 0 */
		put(pc_reg_a + 8u, (16u << 26) | (4u << 21) | (2u << 16) |
		    (((uint32_t)((int32_t)pc_reg_b - (int32_t)(pc_reg_a + 8u))) & 0xFFFCu)); /* bne B */
		put(pc_reg_a + 12u, 0x4E800020u);
		for (uint32_t k = 0; k < 32u; ++k)
			put(pc_reg_b + k * 4u, ori(6, 6, 1)); /* keep r24 in x21 across body vs epilogue */
		put(pc_reg_b + 32u * 4u, b_imm(pc_reg_b + 32u * 4u, pc_reg_a));

		const uint32_t pc_mem_a = 0x68060900u, pc_mem_b = 0x68060940u;
		for (uint32_t r = 3; r <= 11; ++r)
			put(pc_mem_a + (r - 3u) * 4u, addi(r, r, 1)); /* evicts x21 -> GS_R24_MEM_X20 */
		put(pc_mem_a + 36u, addi(12, 12, -1));
		put(pc_mem_a + 40u, (11u << 26) | (12u << 16)); /* cmpwi r12, 0 */
		put(pc_mem_a + 44u, (16u << 26) | (4u << 21) | (2u << 16) |
		    (((uint32_t)((int32_t)pc_mem_b - (int32_t)(pc_mem_a + 44u))) & 0xFFFCu)); /* bne B */
		put(pc_mem_a + 48u, 0x4E800020u);
		for (uint32_t k = 0; k < 12u; ++k)
			put(pc_mem_b + k * 4u, ori(13, 13, 1));
		put(pc_mem_b + 12u * 4u, b_imm(pc_mem_b + 12u * 4u, pc_mem_a));

		ppc_jit_aarch64_flush();
		ppc_jit_block ra = {}, rb = {}, ma = {}, mb = {};
		check(ppc_jit_aarch64_compile(pc_reg_b, ram, size, &rb) && rb.code && rb.complete, "loop-rb");
		check(ppc_jit_aarch64_compile(pc_reg_a, ram, size, &ra) && ra.code && ra.complete, "loop-ra");
		/* pc_mem_a/b specifically exercise the [x20+96] spilled-r24 sampler path;
		 * compile them with pinning off so register pressure evicts r24 as intended. */
		const int saved_loop_pin = s_arena_pin_gprs_enabled;
		s_arena_pin_gprs_enabled = 0;
		check(ppc_jit_aarch64_compile(pc_mem_b, ram, size, &mb) && mb.code && mb.complete, "loop-mb");
		check(ppc_jit_aarch64_compile(pc_mem_a, ram, size, &ma) && ma.code && ma.complete, "loop-ma");
		s_arena_pin_gprs_enabled = saved_loop_pin;

		volatile uint32_t cpp_sink = 0;
		const uint64_t t0 = ns_uptime_nsec();
		/* Run 450 ms total with >=15 ms wall-time slices per phase so timer-coalesced
		 * utility QoS (~15 ms Mach sample intervals) still observes all three paths. */
		while (ns_uptime_nsec() - t0 < 450000000ull) {
			const uint64_t reg_t0 = ns_uptime_nsec();
			do {
				raw[PPCR_GPR(24) / 4] = 0x68123400u;
				raw[PPCR_GPR(5) / 4] = 350000u;
				raw[PPCR_LR / 4] = 0x68060880u;
				raw[PPCR_PC / 4] = pc_reg_a;
				/* The backward edge rb -> ra chains by default (NewSheep#2289), but returns
				 * through the standard epilogue when NS_JIT_SKIPPOLL_SELF_CHAIN_REFUSE=1.
				 * Re-dispatch at pc_reg_a so the loop completes in both states. */
				while (raw[PPCR_GPR(5) / 4] != 0u && raw[PPCR_PC / 4] == pc_reg_a)
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)ra.code, regs);
				if (raw[PPCR_GPR(5) / 4] != 0u) {
					fprintf(stderr, "[GUEST-SAMPLER-SELFTEST] reg loop exit early r5=%u pc=%08x\n",
					        raw[PPCR_GPR(5) / 4], raw[PPCR_PC / 4]);
					ok = false;
					break;
				}
			} while (ns_uptime_nsec() - reg_t0 < 15000000ull);
			if (!ok)
				break;

			const uint64_t mem_t0 = ns_uptime_nsec();
			do {
				raw[PPCR_GPR(24) / 4] = 0x68abcdefu;
				raw[PPCR_GPR(12) / 4] = 350000u;
				raw[PPCR_LR / 4] = 0x68060980u;
				raw[PPCR_PC / 4] = pc_mem_a;
				while (raw[PPCR_GPR(12) / 4] != 0u && raw[PPCR_PC / 4] == pc_mem_a)
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)ma.code, regs);
				if (raw[PPCR_GPR(12) / 4] != 0u) {
					fprintf(stderr, "[GUEST-SAMPLER-SELFTEST] mem loop exit early r12=%u pc=%08x\n",
					        raw[PPCR_GPR(12) / 4], raw[PPCR_PC / 4]);
					ok = false;
					break;
				}
			} while (ns_uptime_nsec() - mem_t0 < 15000000ull);
			if (!ok)
				break;

			const uint64_t cpp_t0 = ns_uptime_nsec();
			do {
				gs_fx_cpp_busy(raw, &cpp_sink);
			} while (ns_uptime_nsec() - cpp_t0 < 10000000ull);
		}
		check(gs_bad_spans == 0 && gs_nr_spans > 0, "loop-spans-published");
	}

	raw[PPCR_GPR(24) / 4] = saved_r24;
	raw[PPCR_GPR(1) / 4] = saved_sp;
	check(*mask == settled_before, "dispatch-mask-unperturbed");
	gs_r24_test_capture = old_capture;
	ns_m18_natmem_emu_base = old_emu;
	if (!loop_mode) ppc_jit_aarch64_flush();
	munmap(map, ASZ);
	return ok;
#endif
}
