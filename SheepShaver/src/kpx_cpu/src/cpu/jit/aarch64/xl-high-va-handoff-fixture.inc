/* High-VA XLATE decode-cache -> JIT handoff fixture (no guest ROM or disk media).
 * Exercises ppc_jit_aarch64_is_compilable_at(), ppc_jit_aarch64_is_xlate_mapped_compilable(),
 * ppc_jit_aarch64_xlate_handoff_reload(), and the in-band counters across positive and
 * mutant-killing refusal cases:
 *   memo-positive       warm s_xl_fc entry at high VA >= RAMBase+RAMSize -> admitted + memo_hits++
 *   stale-epoch-lo      epoch + 1 -> refused
 *   stale-epoch-hi48    48-bit memo epoch mask boundary (flipping bit 47 refuses; bit 48 matches)
 *   pr-flip             MSR[PR] differs from memo tag -> refused; matching PR=1 -> admitted
 *   ir-off              MSR[IR]=0 at high VA -> refused
 *   le-on               MSR[LE]=1 -> refused (both low VA and high VA)
 *   misaligned          pc & 3 != 0 (Mixed Mode bit 0 or unaligned) -> refused
 *   other-page          memo slot holds tag for another VA page -> refused
 *   refused-class       memo entry holds class 0 or class 1 (not NS_XL_FC_CLS_JIT_KEY) -> refused
 *   pa-out-of-ram       translated frame below RAMBase, at RAMBase+RAMSize, or 0xfffff000 -> refused
 *   upper-bound         VA >= 0x50000000 (SheepMem 0x50500000) -> refused even with RAM frame PA
 *   boot-owned          boot-owned range covering high VA -> refused
 *   incomplete-cached   cached incomplete block under matching xl_key -> refused; remapped xl_key -> admitted
 *   xlate-unarmed       ns_xlate_armed == 0 -> refused
 *   gate-positive       cold-memo companion admits valid (NS_XL_IR1_MAPPED, xl_pa) + gate_hits++
 *   rollback-off        NS_JIT_XLATE_HIGH_VA_HANDOFF=0 refuses high VA while keeping low RAM compilable
 * Paired with sheepshaver_glue.cpp's live cpu->execute() trials (including NS_JIT_INTERP_RANGE). */
bool ppc_jit_aarch64_test_xl_high_va_handoff(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
	(void)regs;
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u)
		return false;

	auto require = [](bool cond, const char *why) {
		if (!cond)
			fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] FAIL reason=%s\n", why);
		return cond;
	};
	auto put_be32 = [&](uint32_t at, uint32_t word) {
		uint8_t *p = ram + (at - base);
		p[0] = (uint8_t)(word >> 24);
		p[1] = (uint8_t)(word >> 16);
		p[2] = (uint8_t)(word >> 8);
		p[3] = (uint8_t)word;
	};

	/* Save process globals so the caller's live cpu->execute() stage runs cleanly next. */
	const uint32_t saved_armed = ns_xlate_armed;
	const uint64_t saved_epoch = g_guest_tlb_fetch_epoch;
	const int saved_switch = s_xl_high_va_handoff;
	const uint64_t saved_memo_hits = s_xl_high_va_memo_hits;
	const uint64_t saved_gate_hits = s_xl_high_va_gate_hits;
	const uint64_t saved_reused = s_xl_dcache_handoff_reused;
	const char *orig_env_ptr = getenv("NS_JIT_XLATE_HIGH_VA_HANDOFF");
	char orig_env_buf[64] = {};
	const bool had_orig_env = (orig_env_ptr != NULL);
	if (had_orig_env)
		snprintf(orig_env_buf, sizeof orig_env_buf, "%s", orig_env_ptr);

	/* Ensure jit_ram_base_cached / jit_ram_size_cached are populated via one real compile. */
	ppc_jit_aarch64_flush();
	const uint32_t low_pc = base + 0x00100000u;
	put_be32(low_pc + 0u, 0x38630001u); /* addi r3, r3, 1 */
	put_be32(low_pc + 4u, 0x4e800020u); /* blr */
	ppc_jit_block low_blk = {};
	bool ok = require(ppc_jit_aarch64_compile(low_pc, ram, size, &low_blk) &&
	                  low_blk.code != NULL && low_blk.complete,
	                  "seed-low-compile");

	const uint32_t hi_pc = 0x3e500000u; /* >= base + size, < 0x50000000 */
	const uint32_t frame_pa = base + 0x00200000u;
	const uint32_t xl_key = frame_pa | 1u;
	const uint32_t xl_key2 = (base + 0x00201000u) | 1u;
	const uint32_t IR = 0x20u, PR = 0x4000u, LE = 0x1u;

	ns_xl_fc_entry *memo = (ns_xl_fc_entry *)ns_xlate_jit_fetch_memo_entry(hi_pc);
	ok = ok && require(memo != NULL, "memo-entry-nonnull") &&
	     require(!ppc_jit_aarch64_is_compilable(hi_pc), "hi-pc-not-statically-compilable");

	ns_xlate_armed = 1u;
	g_guest_tlb_fetch_epoch = 0x12345u;
	setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "1", 1);
	ppc_jit_aarch64_xlate_handoff_reload();
	s_xl_high_va_memo_hits = 0;
	s_xl_high_va_gate_hits = 0;
	s_xl_dcache_handoff_reused = 0;

	/* 1. memo-positive */
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "memo-positive") &&
	     require(s_xl_high_va_memo_hits == 1u, "memo-positive-counter");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=memo-positive PASS\n");

	/* 2. stale-epoch-lo */
	g_guest_tlb_fetch_epoch++;
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "stale-epoch-lo") &&
	     require(s_xl_high_va_memo_hits == 1u, "stale-epoch-lo-no-hit");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=stale-epoch-lo PASS\n");

	/* 3. stale-epoch-hi48: flipping bit 47 must miss; upper bits >= 48 are masked by ns_xl_fc_epoch_held. */
	g_guest_tlb_fetch_epoch = UINT64_C(0x0000fedcba987654);
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "hi48-baseline");
	g_guest_tlb_fetch_epoch ^= (UINT64_C(1) << 47);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "stale-epoch-bit47");
	g_guest_tlb_fetch_epoch ^= (UINT64_C(1) << 47) ^ (UINT64_C(5) << 48);
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "held-epoch-bit48");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=stale-epoch-hi48 PASS\n");

	/* 4. pr-flip */
	g_guest_tlb_fetch_epoch = 0x2222u;
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR | PR), "pr0-memo-refuses-pr1");
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR | PR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "pr1-memo-refuses-pr0") &&
	     require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR | PR), "pr1-memo-admits-pr1");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=pr-flip PASS\n");

	/* 5. ir-off */
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, 0u), "ir-off-memo") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, 0u, frame_pa), "ir-off-gate");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=ir-off PASS\n");

	/* 6. le-on */
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR | LE), "le-on-hi-memo") &&
	     require(!ppc_jit_aarch64_is_compilable_at(low_pc, IR | LE), "le-on-low") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR | LE, frame_pa), "le-on-gate");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=le-on PASS\n");

	/* 7. misaligned */
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc | 1u, IR), "misaligned-bit0") &&
	     require(!ppc_jit_aarch64_is_compilable_at(hi_pc | 2u, IR), "misaligned-bit1") &&
	     require(!ppc_jit_aarch64_is_compilable_at(low_pc | 1u, IR), "misaligned-low-bit0") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc | 1u, IR, frame_pa), "misaligned-gate-bit0") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc | 2u, IR, frame_pa), "misaligned-gate-bit1");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=misaligned PASS\n");

	/* 8. other-page */
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc + 0x00800000u, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "other-page");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=other-page PASS\n");

	/* 9. refused-class */
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, 1u, 3u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "refused-class-1");
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, 0u, 0u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "refused-class-0");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=refused-class PASS\n");

	/* 10. pa-out-of-ram (inclusive first/last valid RAM frames, plus below base, base+size, and 0xfffff000 wrap) */
	const uint32_t first_ram_pa = base;
	const uint32_t last_ram_pa = base + (uint32_t)size - 0x1000u;
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), first_ram_pa | 1u,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "pa-at-ram-base-memo") &&
	     require(ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, first_ram_pa), "pa-at-ram-base-gate");
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), last_ram_pa | 1u,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "pa-at-last-ram-page-memo") &&
	     require(ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, last_ram_pa + 0xffcu),
	             "pa-at-last-ram-page-gate");
	const uint32_t bad_hi_pa = base + (uint32_t)size;
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), bad_hi_pa | 1u,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "pa-at-ram-end-memo") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, bad_hi_pa), "pa-at-ram-end-gate");
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), 0xfffff001u,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "pa-wrap-memo") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, 0xfffff120u), "pa-wrap-gate");
	if (base >= 0x1000u) {
		ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), (base - 0x1000u) | 1u,
		                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
		ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "pa-below-ram-memo") &&
		     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, base - 0x1000u), "pa-below-ram-gate");
	}
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=pa-out-of-ram PASS\n");

	/* 11. upper-bound: NS_XL_RAM_PC_LIMIT - 0x1000 is the highest valid RAM-PC page;
	 * >= NS_XL_RAM_PC_LIMIT (incl. SheepMem) is refused. */
	const uint32_t max_hi_pc = NS_XL_RAM_PC_LIMIT - 0x1000u;
	ns_xl_fc_entry *max_memo = (ns_xl_fc_entry *)ns_xlate_jit_fetch_memo_entry(max_hi_pc);
	ns_xl_fc_record(*max_memo, ns_xl_fc_tag(max_hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(max_hi_pc, IR), "0x4ffff000-memo-admitted") &&
	     require(ppc_jit_aarch64_is_xlate_mapped_compilable(max_hi_pc + 0xffcu, IR, frame_pa + 0xffcu),
	             "0x4ffffffc-gate-admitted");
	memset(max_memo, 0, sizeof(*max_memo));
	const uint32_t sheepmem_pc = 0x50500000u;
	ns_xl_fc_entry *sm_memo = (ns_xl_fc_entry *)ns_xlate_jit_fetch_memo_entry(sheepmem_pc);
	ns_xl_fc_record(*sm_memo, ns_xl_fc_tag(sheepmem_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(sheepmem_pc, IR), "sheepmem-memo-refused") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(sheepmem_pc, IR, frame_pa), "sheepmem-gate-refused") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(NS_XL_RAM_PC_LIMIT, IR, frame_pa),
	             "ram-pc-limit-gate-refused");
	memset(sm_memo, 0, sizeof(*sm_memo));
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=upper-bound PASS\n");

	/* 12. boot-owned */
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ppc_jit_aarch64_register_boot_owned_range(hi_pc, 0x1000u);
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "boot-owned-memo") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, frame_pa), "boot-owned-gate");
	ppc_jit_aarch64_clear_boot_owned_ranges();
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "boot-owned-cleared");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=boot-owned PASS\n");

	/* 13. incomplete-cached: an incomplete entry under matching xl_key is refused so skip_jit
	 * does not bounce to pdi_execute on every visit; a remap to xl_key2 is admitted. */
	uint32_t dummy_word = 0xD65F03C0u; /* RET */
	ok = ok && require(jit_bc_insert(hi_pc, &dummy_word, &dummy_word + 1, NULL, false, 1),
	                   "insert-incomplete");
	struct jit_bc_entry *inc_e = const_cast<struct jit_bc_entry *>(jit_bc_lookup(hi_pc));
	ok = ok && require(inc_e != NULL && !inc_e->complete, "lookup-incomplete");
	if (inc_e)
		inc_e->xl_key = xl_key;
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "incomplete-same-key-memo") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, frame_pa), "incomplete-same-key-gate");
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key2,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ok = ok && require(ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "incomplete-remapped-key-memo") &&
	     require(ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, base + 0x00201000u),
	             "incomplete-remapped-key-gate");
	ppc_jit_aarch64_flush();
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=incomplete-cached PASS\n");

	/* 14. xlate-unarmed */
	ns_xl_fc_record(*memo, ns_xl_fc_tag(hi_pc, IR), xl_key,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	ns_xlate_armed = 0u;
	ok = ok && require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "unarmed-memo") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, frame_pa), "unarmed-gate");
	ns_xlate_armed = 1u;
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=xlate-unarmed PASS\n");

	/* 15. gate-positive */
	const uint64_t gate_before = s_xl_high_va_gate_hits;
	ok = ok && require(ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc + 0x24u, IR, frame_pa + 0x24u),
	                   "gate-positive") &&
	     require(s_xl_high_va_gate_hits == gate_before + 1u, "gate-positive-counter");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=gate-positive PASS\n");

	/* 16. rollback-off */
	setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", "0", 1);
	ppc_jit_aarch64_xlate_handoff_reload();
	ok = ok && require(!ppc_jit_aarch64_xlate_handoff_enabled(), "rollback-latch-off") &&
	     require(!ppc_jit_aarch64_is_compilable_at(hi_pc, IR), "rollback-refuses-hi-memo") &&
	     require(!ppc_jit_aarch64_is_xlate_mapped_compilable(hi_pc, IR, frame_pa), "rollback-refuses-hi-gate") &&
	     require(ppc_jit_aarch64_is_compilable_at(low_pc, IR), "rollback-keeps-low-ram");
	if (ok) fprintf(stderr, "[JIT-XL-HIGH-VA-SELFTEST] case=rollback-off PASS\n");

	/* Restore caller state cleanly. */
	memset(memo, 0, sizeof(*memo));
	if (had_orig_env)
		setenv("NS_JIT_XLATE_HIGH_VA_HANDOFF", orig_env_buf, 1);
	else
		unsetenv("NS_JIT_XLATE_HIGH_VA_HANDOFF");
	s_xl_high_va_handoff = saved_switch;
	s_xl_high_va_memo_hits = saved_memo_hits;
	s_xl_high_va_gate_hits = saved_gate_hits;
	s_xl_dcache_handoff_reused = saved_reused;
	g_guest_tlb_fetch_epoch = saved_epoch;
	ns_xlate_armed = saved_armed;
	ppc_jit_aarch64_flush();
	return ok;
}

bool ppc_jit_aarch64_test_seed_xl_deferred_decline(uint32_t pc,
                                                   uint32_t real_frame_pa,
                                                   uint32_t fake_frame_pa)
{
	const char *env = getenv("NS_TEST_JIT_XL_HIGH_VA_HANDOFF");
	if (!env || strcmp(env, "1") != 0)
		return false;
	static uint32_t s_dummy_ret = 0xD65F03C0u;
	if (!jit_bc_insert(pc, &s_dummy_ret, &s_dummy_ret + 1, NULL, false, 1))
		return false;
	struct jit_bc_entry *inc_e = const_cast<struct jit_bc_entry *>(jit_bc_lookup(pc));
	if (!inc_e || inc_e->complete)
		return false;
	inc_e->xl_key = (real_frame_pa & 0xfffff000u) | 1u;
	ns_xl_fc_entry *fe = (ns_xl_fc_entry *)ns_xlate_jit_fetch_memo_entry(pc);
	if (!fe)
		return false;
	ns_xl_fc_record(*fe, ns_xl_fc_tag(pc, 0x20u),
	                (fake_frame_pa & 0xfffff000u) | 1u,
	                g_guest_tlb_fetch_epoch, NS_XL_FC_CLS_JIT_KEY, 2u);
	return true;
}
