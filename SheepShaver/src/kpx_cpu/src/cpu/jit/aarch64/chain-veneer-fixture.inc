/* #275 far-link veneers (NS_JIT_CHAIN_VENEER), private NS_TEST_JIT fixture: no guest, ROM or
 * media. It swaps in real 256 MiB and 512 MiB MAP_JIT caches, places blocks more than 128 MiB
 * apart, and runs the real compiler, chain registry, invalidation and generated code.
 *   direct      source compiled after its target             -> linked through one B slot
 *   backpatch   target compiled after its source             -> linked by patch_chain_sites
 *   mixed-batch one back-patch batch, near site then far site -> write window handed back
 *   share       a second source for the same target          -> same slot
 *   invalidate  target rewritten                             -> both sites restored, new code runs
 *   reuse-slot  a slot already executed gets a new target     -> new target runs (icache)
 *   reset       full cache reset                             -> no slot is shared across it
 *   call        Host RAS bl and its return site              -> BL/B through slots, RAS hit
 *   revive      content-reuse revival of a far source        -> relinked
 *   revive-two  revived source with two far exits, two new slots -> write window handed back
 *   xl-guard    guarded cross-page edge                      -> chained; stale epoch refused
 *   exhausted   no slot left                                 -> dispatcher exit, counted
 *   large       512 MiB cache                                -> only midpoint-reachable pairs link
 *   small       128 MiB cache                                -> no pool
 * With the switch off, `off` requires the old dispatcher exits and no pool.
 * `reuse-slot` detects a missing icache step only on a host whose icache is not coherent with
 * stores; it cannot prove the step on a coherent one. */
bool ppc_jit_aarch64_test_chain_veneer(uint8_t *ram, size_t size, powerpc_registers *regs)
{
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;
	const uint32_t P = base + 0x00300000u;
	/* One block per page, so the same-page EBB cannot fold an edge away. */
	const uint32_t SRC = P, SRC2 = P + 0x1000u, TGT = P + 0x2000u, OUT = P + 0x3000u;
	const uint32_t CALLER = P + 0x4000u, CALLEE = P + 0x5000u, OTHER = P + 0x6000u;
	uint32_t *raw = (uint32_t *)(void *)regs;
	bool ok = true;
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + at - base;
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
	auto addi = [](unsigned r, uint32_t imm) { return 0x38000000u | (r << 21) | (r << 16) | imm; };
	auto require = [&](bool cond, const char *why) {
		if (!cond && ok)
			fprintf(stderr, "[JIT-CHAIN-VENEER-SELFTEST] FAIL reason=%s r3=%u r4=%u pc=%08x\n", why,
			        raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(4) / 4], raw[PPCR_PC / 4]);
		ok = ok && cond;
	};
	auto passed = [&](const char *name) {
		if (ok) fprintf(stderr, "[JIT-CHAIN-VENEER-SELFTEST] case=%s PASS\n", name);
	};

	uint8_t *const sv_base = jit_cache_base;
	const size_t sv_size = jit_cache_size;
	uint32_t *const sv_end = jit_cache_end;
	const uint32_t sv_armed = ns_xlate_armed;
	const int sv_cross = s_xl_cross_enabled;
	uint8_t *cache = NULL;
	size_t cache_bytes = 0;
	uint32_t *lo_wp = NULL, *hi_wp = NULL;
	auto reset = [&]() {
		jit_cache_full_reset(JIT_CACHE_EXPLICIT);
		lo_wp = jit_cache_wp;
		hi_wp = (uint32_t *)(cache + ((size_t)240 << 20));
	};
	auto use_cache = [&](size_t bytes) {
		cache = (uint8_t *)jit_cache_alloc(bytes);
		cache_bytes = bytes;
		require(cache != NULL, "cache-alloc");
		if (!cache) return false;
		jit_cache_base = cache; jit_cache_size = bytes; jit_cache_end = (uint32_t *)(cache + bytes);
		reset();
		return true;
	};
	auto drop_cache = [&]() {
		if (!cache) return;
		jit_cache_base = sv_base; jit_cache_size = sv_size; jit_cache_end = sv_end;
		jit_cache_full_reset(JIT_CACHE_EXPLICIT);
		jit_cache_free(cache, cache_bytes);
		cache = NULL;
	};
	auto compile = [&](uint32_t pc, bool high, ppc_jit_block &b) {
		uint32_t *&wp = high ? hi_wp : lo_wp;
		b = {};
		jit_cache_wp = wp;
		const bool done = ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
		wp = jit_cache_wp;
		require(done, "compile");
	};
	/* The registered site of `owner` for `target`; NULL if absent. */
	auto site_of = [&](const ppc_jit_block &owner, uint32_t target) -> jit_chain_site * {
		for (int i = 0; i < chain_site_pool_next; ++i) {
			jit_chain_site *s = &chain_site_pool[i];
			if (s->active && s->owner_code == owner.code && s->target_pc == target) return s;
		}
		return NULL;
	};
	auto follow = [](uint32_t *at) { return at + ((int32_t)(*at << 6) >> 6); };
	/* The site branches to a pool slot, and that slot is one B to the target's chain entry. */
	auto linked = [&](const ppc_jit_block &owner, uint32_t target, const ppc_jit_block &t) -> uint32_t * {
		jit_chain_site *s = site_of(owner, target);
		if (!s || !s->patched || !chain_veneer_pool) return NULL;
		if ((*s->patch_loc >> 26) != (s->is_call ? 0x25u : 0x05u)) return NULL;
		uint32_t *slot = follow(s->patch_loc);
		if (slot < chain_veneer_pool || slot >= chain_veneer_pool + JIT_CHAIN_VENEER_SLOTS) return NULL;
		return ((*slot >> 26) == 0x05u && follow(slot) == t.chain_code) ? slot : NULL;
	};
	auto run = [&](const ppc_jit_block &b, uint32_t pc) {
		raw[PPCR_GPR(3) / 4] = raw[PPCR_GPR(4) / 4] = raw[PPCR_GPR(5) / 4] = 0;
		raw[PPCR_SPCFLAGS / 4] = 0; raw[PPCR_LR / 4] = OUT; raw[PPCR_PC / 4] = pc;
		if (ok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
	};
	auto state = [&](uint32_t r3, uint32_t r4, uint32_t pc) {
		return raw[PPCR_GPR(3) / 4] == r3 && raw[PPCR_GPR(4) / 4] == r4 && raw[PPCR_PC / 4] == pc;
	};
	auto seed = [&]() {
		put(SRC, addi(3, 1));    put(SRC + 4, branch(SRC + 4, TGT));
		put(SRC2, addi(3, 2));   put(SRC2 + 4, branch(SRC2 + 4, TGT));
		put(TGT, addi(4, 7));    put(TGT + 4, branch(TGT + 4, OUT));
		put(OTHER, addi(4, 9));  put(OTHER + 4, branch(OTHER + 4, OUT));
		put(CALLER, branch(CALLER, CALLEE) | 1u);
		put(CALLER + 4, addi(3, 1)); put(CALLER + 8, branch(CALLER + 8, OUT));
		put(CALLEE, addi(4, 7)); put(CALLEE + 4, 0x4e800020u);
	};
	ppc_jit_block src = {}, src2 = {}, tgt = {}, other = {};
	ns_xlate_armed = 0;
	seed();
	if (!use_cache((size_t)256 << 20)) return false;

	if (!s_jit_chain_veneer) {
		const uint64_t miss = jit_b_imm26_reach_misses;
		require(!chain_veneer_pool && s_stub_island_end == (uint32_t *)(cache + JIT_STUB_ISLAND_OFFSET +
		        JIT_STUB_ISLAND_SIZE), "off-layout");
		compile(TGT, false, tgt); compile(SRC, true, src);
		run(src, SRC);
		require(state(1, 0, TGT) && jit_b_imm26_reach_misses == miss + 1, "off-direct");
		compile(SRC2, false, src2);
		require(site_of(src2, TGT) && site_of(src2, TGT)->patched, "off-near-link");
		require(chain_veneers_made == 0 && chain_veneers_exhausted == 0, "off-counters");
		passed("off");
		drop_cache();
		ns_xlate_armed = sv_armed;
		return ok;
	}

	const uint64_t miss0 = jit_b_imm26_reach_misses;
	compile(TGT, false, tgt); compile(SRC, true, src);
	uint32_t *slot = linked(src, TGT, tgt);
	run(src, SRC);
	require(slot && state(1, 7, OUT), "direct");
	passed("direct");

	const uint64_t shared0 = chain_veneers_shared, made0 = chain_veneers_made;
	compile(SRC2, true, src2);
	run(src2, SRC2);
	require(linked(src2, TGT, tgt) == slot && chain_veneers_shared == shared0 + 1 &&
	        chain_veneers_made == made0 && state(2, 7, OUT), "share");
	passed("share");

	/* Invalidate one interior word of the target: every site leaves the slot at once. */
	put(TGT, addi(4, 8));
	ppc_jit_aarch64_invalidate_range(TGT + 4u, TGT + 8u);
	require(site_of(src, TGT) && !site_of(src, TGT)->patched &&
	        *site_of(src, TGT)->patch_loc == JIT_EPILOGUE_FIRST_LDP &&
	        *site_of(src2, TGT)->patch_loc == JIT_EPILOGUE_FIRST_LDP, "invalidate-sites");
	run(src, SRC);
	require(state(1, 0, TGT), "invalidate-exit");
	run(src2, SRC2);
	require(state(2, 0, TGT), "invalidate-exit-shared");
	compile(TGT, false, tgt);   /* now the back-patch path, two waiting sites */
	run(src, SRC);
	require(linked(src, TGT, tgt) && linked(src, TGT, tgt) != slot && state(1, 8, OUT), "invalidate-fresh");
	run(src2, SRC2);
	require(linked(src2, TGT, tgt) == linked(src, TGT, tgt) && state(2, 8, OUT), "invalidate-fresh-shared");
	passed("invalidate");

	reset(); seed();
	compile(SRC, true, src);
	run(src, SRC);
	require(state(1, 0, TGT), "backpatch-before");
	compile(TGT, false, tgt);
	run(src, SRC);
	require(linked(src, TGT, tgt) && state(1, 7, OUT), "backpatch");
	/* and low -> high, so the slot's own branch is exercised in both directions */
	compile(OTHER, true, other);
	put(SRC2 + 4, branch(SRC2 + 4, OTHER));
	compile(SRC2, false, src2);
	run(src2, SRC2);
	require(linked(src2, OTHER, other) && state(2, 9, OUT), "low-to-high");
	passed("backpatch");

	/* One batch, near site first (the list is last-in first-out). The far site then needs a new
	 * slot while patch_chain_sites holds the write window, so the window must be handed back. */
	seed(); reset();
	compile(SRC, true, src); compile(SRC2, false, src2);
	const uint64_t made1 = chain_veneers_made;
	compile(TGT, false, tgt);
	run(src, SRC);
	require(linked(src, TGT, tgt) && chain_veneers_made == made1 + 1 && state(1, 7, OUT), "mixed-batch-far");
	run(src2, SRC2);
	require(site_of(src2, TGT) && site_of(src2, TGT)->patched && !linked(src2, TGT, tgt) &&
	        state(2, 7, OUT), "mixed-batch-near");
	passed("mixed-batch");

	/* Rewind the cursor to a slot this CPU has just executed, as a wrapped pool would. */
	for (int i = 0; ok && i < 64; ++i) {
		const uint32_t want = (i & 1) ? 9 : 7, to = (i & 1) ? OTHER : TGT;
		reset();
		chain_veneer_cursor = 5;
		put(SRC, addi(3, 1)); put(SRC + 4, branch(SRC + 4, to));
		/* Keep both bodies valid at different addresses: a stale slot runs the wrong one. */
		compile(OTHER, false, other); compile(TGT, false, tgt); compile(SRC, true, src);
		require(linked(src, to, (i & 1) ? other : tgt) == chain_veneer_pool + 5, "reuse-slot-link");
		run(src, SRC); run(src, SRC);
		require(state(1, want, OUT), "reuse-slot-stale");
	}
	passed("reuse-slot");

	/* A reset forgets every slot, and the next one does not overwrite the last generation's. */
	seed(); reset();
	compile(TGT, false, tgt); compile(SRC, true, src);
	slot = linked(src, TGT, tgt);
	const uint32_t slot_word = slot ? *slot : 0;
	reset();
	require(chain_veneer_used == 0, "reset-used");
	compile(TGT, false, tgt); compile(SRC, true, src);
	require(slot && linked(src, TGT, tgt) == slot + 1 && *slot == slot_word, "reset-new-slot");
	run(src, SRC);
	require(state(1, 7, OUT), "reset-run");
	reset();
	compile(TGT, false, tgt); compile(SRC, false, src);
	run(src, SRC);
	require(chain_veneer_used == 0 && site_of(src, TGT)->patched && state(1, 7, OUT), "reset-near-direct");
	passed("reset");

	if (jit_host_ras_enabled()) {
		ppc_jit_block caller = {}, callee = {}, cont = {};
		volatile uint64_t *const observe = const_cast<volatile uint64_t *>(ns_dispatch_observe_mask_addr());
		const uint64_t sv_observe = *observe;
		*observe = 0;   /* an armed observer would send the blr to the dispatcher */
		reset();
		compile(CALLEE, false, callee); compile(CALLER + 4u, false, cont); compile(CALLER, true, caller);
		const uint64_t hits = s_host_ras.hits;
		run(caller, CALLER);
		require(linked(caller, CALLEE, callee) && site_of(caller, CALLEE)->is_call &&
		        linked(caller, CALLER + 4u, cont), "call-linked");
		require(state(1, 7, OUT) && s_host_ras.hits == hits + 1, "call-run");
		ppc_jit_aarch64_invalidate_range(CALLEE, CALLEE + 4u);
		require(*site_of(caller, CALLEE)->patch_loc == JIT_RAS_CALL_UNPATCHED_B, "call-reverted");
		run(caller, CALLER);
		require(state(0, 0, CALLEE), "call-exit");
		put(CALLEE, addi(4, 8));
		compile(CALLEE, false, callee);   /* BL site through the back-patch path */
		ppc_jit_aarch64_invalidate_range(CALLER + 4u, CALLER + 8u);
		run(caller, CALLER);
		require(linked(caller, CALLEE, callee) && state(0, 8, CALLER + 4u), "call-return-exit");
		compile(CALLER + 4u, false, cont);
		run(caller, CALLER);
		require(state(1, 8, OUT), "call-relinked");
		*observe = sv_observe;
		passed("call");
	}

	if (jit_content_reuse_mode == JIT_CR_ON) {
		seed(); reset();
		compile(TGT, false, tgt); compile(SRC, true, src);
		const uint32_t *const body = src.code;
		const uint64_t cr_hits = jit_cr.hits;
		ppc_jit_aarch64_invalidate_range(SRC, SRC + 4u);
		compile(SRC, true, src);
		run(src, SRC);
		require(src.code == body && jit_cr.hits == cr_hits + 1 && linked(src, TGT, tgt) &&
		        state(1, 7, OUT), "revive");
		passed("revive");

		/* Two far exits, both targets rebuilt at new addresses while the source was dormant: the
		 * second exit makes a slot after the first exit opened the write window. */
		seed(); reset();
		put(SRC + 4, 0x42000000u | ((TGT - SRC - 4u) & 0xfffcu));   /* bdnz TGT */
		put(SRC + 8, branch(SRC + 8, OTHER));
		compile(TGT, false, tgt); compile(OTHER, false, other); compile(SRC, true, src);
		const uint32_t *const body2 = src.code;
		ppc_jit_aarch64_invalidate_range(SRC, SRC + 12u);
		put(TGT, addi(4, 8)); put(OTHER, addi(4, 10));
		ppc_jit_aarch64_invalidate_range(TGT, TGT + 8u);
		ppc_jit_aarch64_invalidate_range(OTHER, OTHER + 8u);
		compile(TGT, false, tgt); compile(OTHER, false, other);
		const uint64_t made2 = chain_veneers_made;
		compile(SRC, true, src);
		require(src.code == body2 && chain_veneers_made == made2 + 2 && linked(src, TGT, tgt) &&
		        linked(src, OTHER, other), "revive-two");
		raw[PPCR_CTR / 4] = 2; run(src, SRC);
		require(state(1, 8, OUT), "revive-two-first");
		raw[PPCR_CTR / 4] = 1; run(src, SRC);
		require(state(1, 10, OUT), "revive-two-second");
		passed("revive-two");
	}

	{
		const uint32_t IR = 0x20u, KS = SRC | 1u, KT = TGT | 1u;
		ns_xl_fc_entry *memo = (ns_xl_fc_entry *)ns_xlate_jit_fetch_memo_entry(TGT);
		auto keyed = [&](uint32_t pc, uint32_t key, bool high, ppc_jit_block &b) {
			ppc_jit_aarch64_xlate_prepare(pc, key, ram + ((pc & 0xfffff000u) - base));
			compile(pc, high, b);
			ppc_jit_aarch64_xlate_done(pc, key);
		};
		ns_xlate_armed = 1; s_xl_cross_enabled = 1;
		for (int target_first = 0; target_first < 2; ++target_first) {
			seed(); reset();
			if (target_first) keyed(TGT, KT, false, tgt);
			keyed(SRC, KS, true, src);
			if (!target_first) keyed(TGT, KT, false, tgt);
			ns_xl_fc_record(*memo, TGT | 1u, KT, g_guest_tlb_fetch_epoch, 2u, 2u);
			raw[PPCR_MSR / 4] = IR;
			run(src, SRC);
			require(linked(src, TGT, tgt) && site_of(src, TGT)->xl_guard == 1 && state(1, 7, OUT), "xl-guard");
			g_guest_tlb_fetch_epoch++;
			run(src, SRC);
			require(state(1, 0, TGT), "xl-guard-stale-epoch");
		}
		raw[PPCR_MSR / 4] = 0;
		memset(memo, 0, sizeof(*memo));
		ns_xlate_armed = 0; s_xl_cross_enabled = sv_cross;
		passed("xl-guard");
	}

	/* Fill the pool with distinct targets, then ask for one more through the compiler. */
	seed(); reset();
	compile(OTHER, false, other); compile(SRC2, true, src2);   /* unlinked: TGT is absent */
	uint32_t *const fake = (uint32_t *)(cache + ((size_t)16 << 20));
	const uint32_t *const far_site = (uint32_t *)(cache + ((size_t)200 << 20));
	ptrdiff_t off = 0;
	bool filled = true;
	for (uint32_t i = 0; i < JIT_CHAIN_VENEER_SLOTS; ++i)
		filled = filled && jit_chain_link_offset(far_site, fake + i, false, &off);
	require(filled && chain_veneer_used == JIT_CHAIN_VENEER_SLOTS, "fill");
	bool slots_ok = true;
	for (uint32_t i = 0; i < JIT_CHAIN_VENEER_SLOTS; ++i)
		slots_ok = slots_ok && jit_chain_link_offset(far_site, fake + i, false, &off) &&
		           follow((uint32_t *)((uint8_t *)far_site + off)) == fake + i;
	require(slots_ok, "fill-lookup");
	const uint64_t ex0 = chain_veneers_exhausted, miss1 = jit_b_imm26_reach_misses;
	compile(TGT, false, tgt);            /* back-patch path */
	compile(SRC, true, src);             /* compile-time path */
	require(chain_veneers_exhausted == ex0 + 2 && jit_b_imm26_reach_misses == miss1 + 2, "exhausted-count");
	run(src, SRC);
	require(state(1, 0, TGT), "exhausted-direct-exit");
	run(src2, SRC2);
	require(state(2, 0, TGT), "exhausted-backpatch-exit");
	reset();
	compile(TGT, false, tgt); compile(SRC, true, src);
	run(src, SRC);
	require(state(1, 7, OUT), "exhausted-recovers");
	passed("exhausted");
	require(miss1 == miss0, "no-miss-before-exhaustion");
	drop_cache();

	/* 512 MiB: a pair links only if both ends reach the midpoint pool. The offsets are checked
	 * against the encoded range because a wrong reach test would still return true. */
	if (ok && use_cache((size_t)512 << 20)) {
		const size_t MB = (size_t)1 << 20;
		struct { size_t site, target; bool want; } pairs[] = {
			{ 255 * MB, 1 * MB, true }, { 1 * MB, 255 * MB, true }, { 200 * MB, 2 * MB, true },
			{ 0x0ffe0000u, 3 * MB, true }, { 400 * MB, 4 * MB, false }, { 5 * MB, 400 * MB, false },
			{ 300 * MB, 100 * MB, false }, { 400 * MB, 2 * MB, false }, { 500 * MB, 450 * MB, true },
		};
		for (const auto &p : pairs) {
			const uint64_t before = jit_b_imm26_reach_misses;
			uint32_t *const at = (uint32_t *)(cache + p.site), *const to = (uint32_t *)(cache + p.target);
			off = 0;
			const bool got = jit_chain_link_offset(at, to, false, &off);
			uint32_t *const hop = (uint32_t *)((uint8_t *)at + off);
			require(got == p.want && jit_b_imm26_reach_misses == before + (p.want ? 0 : 1), "large-reach");
			if (got) require(off >= -(ptrdiff_t)(128 * MB) && off < (ptrdiff_t)(128 * MB) &&
			                 (hop == to || follow(hop) == to), "large-encoding");
		}
		passed("large");
		drop_cache();
	}
	if (ok && use_cache((size_t)128 << 20)) {
		require(!chain_veneer_pool && !s_stub_island_end, "small-pool");
		passed("small");
		drop_cache();
	}
	drop_cache();
	ns_xlate_armed = sv_armed;
	s_xl_cross_enabled = sv_cross;
	return ok;
}
