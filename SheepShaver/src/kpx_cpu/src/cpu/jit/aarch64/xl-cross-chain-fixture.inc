/* #2871 perf3: cross-page RAM chain guard, private NS_TEST_JIT fixture (no guest, ROM or media).
 * It runs the real compiler under an armed XLATE emission latch, the real chain-site link path
 * (patch_chain_sites -> ns_xl_repatch_refused) and the generated guard, and checks that a chain
 * across a page boundary is taken ONLY when the dispatcher would choose the same block:
 *   positive     memo hit, same epoch, same key, IR=1          -> chained (target ran)
 *   stale-epoch  any translation change since (epoch bumped)   -> refused (dispatcher)
 *   other-key    the page now maps to another frame            -> refused
 *   pr-flip      memo answer was for the other privilege level -> refused
 *   ir-off       MSR[IR]=0 at the edge                         -> refused
 *   other-page   memo slot holds another page                  -> refused
 *   deferred     target compiled after the owner, then linked  -> refused before, chained after
 *   relink       target recompiled under another key           -> literal follows the new key
 *   ir0          IR=0 owner/target (key = own page)            -> chained at IR=0, refused at IR=1
 *   disabled     NS_XLATE_CROSS_PAGE_CHAIN=0 latch             -> never chained
 * Every refused case would CHAIN if the guard were absent (the block is live and the site is
 * linked), so removing or weakening the key check turns this fixture red. */
bool ppc_jit_aarch64_test_xl_cross_chain(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
    const uint32_t base = jit_ram_guest_base(ram);
    if (size < 0x00400000u) return false;
    const uint32_t PX = base + 0x00300000u, PY = PX + 0x1000u;
    const uint32_t X = PX + 0xff8u, Y = PY, W = PY + 0x800u;   /* X: last two words of page PX */
    auto put = [&](uint32_t at, uint32_t word) {
        uint8_t *p = ram + at - base;
        p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
    };
    auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
    auto require = [](bool ok, const char *why) {
        if (!ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] FAIL reason=%s\n", why);
        return ok;
    };
    uint32_t *raw = (uint32_t *)(void *)regs;
    uint32_t *memo = (uint32_t *)ns_xlate_jit_fetch_memo_entry(Y);
    const uint32_t old_armed = ns_xlate_armed;
    const int old_enabled = s_xl_cross_enabled;
    ns_xlate_armed = 1;
    s_xl_cross_enabled = 1;
    /* Compile as the dispatcher does: prepare (key + fetch frame), compile, done. */
    auto compile_keyed = [&](uint32_t pc, uint32_t key, ppc_jit_block &b) {
        b = {};
        ppc_jit_aarch64_xlate_prepare(pc, key, ram + ((pc & 0xfffff000u) - base));
        const bool ok = ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
        ppc_jit_aarch64_xlate_done(pc, key);
        return ok;
    };
    auto set_memo = [&](uint32_t page_tag, uint32_t key, uint64_t epoch) {
        ns_xl_fc_record(*(ns_xl_fc_entry *)(void *)memo, page_tag, key, epoch, 2u, 2u);
    };
    /* Returns true when the edge chained (Y's addi ran and the exit PC is W). */
    auto run_x = [&](const ppc_jit_block &x, uint32_t msr, bool *exited_at_y) {
        raw[PPCR_GPR(3) / 4] = 0; raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = X;
        raw[PPCR_MSR / 4] = msr;
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)x.code, regs);
        const bool chained = raw[PPCR_GPR(4) / 4] == 1 && raw[PPCR_PC / 4] == W;
        *exited_at_y = raw[PPCR_GPR(4) / 4] == 0 && raw[PPCR_PC / 4] == Y &&
                       raw[PPCR_GPR(3) / 4] == 1;
        return chained;
    };
    auto seed = [&]() {
        ppc_jit_aarch64_flush();
        put(X, 0x38630001u); put(X + 4, branch(X + 4, Y));      /* addi r3,r3,1 ; b Y (next page) */
        put(Y, 0x38840001u); put(Y + 4, branch(Y + 4, W));      /* addi r4,r4,1 ; b W */
    };
    const uint32_t KX = PX | 1u, KY = PY | 1u, KY2 = (PY + 0x00100000u) | 1u;
    const uint32_t IR = 0x20u, PR = 0x4000u;
    bool ok = true, at_y = false;
    ppc_jit_block x = {}, y = {};
    // Check the emitted pair as well as behavior. A silently ignored switch
    // would otherwise pass every translation and invalidation test.
    auto combined = [](const ppc_jit_block &block) {
        const auto *words = (const uint32_t *)(const void *)block.code;
        for (size_t i = 1; i < block.code_size / 4; ++i)
            if (words[i-1] == 0xEB00003Fu && words[i] == 0xFA420060u) return true;
        return false;
    };
    /* positive + refusals, target compiled first (compile-time direct chain). */
    seed();
    ok = ok && require(compile_keyed(Y, KY, y) && compile_keyed(X, KX, x), "compile-direct");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] emitted-ccmp=%d\n", int(combined(x)));
    const uint64_t direct_before = s_xl_cross_direct;
    (void)direct_before;
    set_memo(PY | 1u, KY, g_guest_tlb_fetch_epoch);
    ok = ok && require(run_x(x, IR, &at_y), "positive-chained");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=positive PASS\n");
    g_guest_tlb_fetch_epoch++;
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "stale-epoch-refused");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=stale-epoch PASS\n");
    set_memo(PY | 1u, KY2, g_guest_tlb_fetch_epoch);
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "other-key-refused");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=other-key PASS\n");
    set_memo(PY | 1u, KY, g_guest_tlb_fetch_epoch);
    ok = ok && require(!run_x(x, IR | PR, &at_y) && at_y, "pr-flip-refused");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=pr-flip PASS\n");
    ok = ok && require(!run_x(x, 0, &at_y) && at_y, "ir-off-refused");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=ir-off PASS\n");
    set_memo((PY + 0x00800000u) | 1u, KY, g_guest_tlb_fetch_epoch);
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "other-page-refused");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=other-page PASS\n");
    set_memo(PY | 1u, KY, g_guest_tlb_fetch_epoch);
    ok = ok && require(run_x(x, IR, &at_y), "positive-again-after-refresh");
    /* deferred: owner first, target published later through patch_chain_sites. */
    seed();
    ok = ok && require(compile_keyed(X, KX, x), "compile-owner-first");
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "deferred-unlinked-refused");
    const uint64_t linked_before = s_xl_cross_linked;
    ok = ok && require(compile_keyed(Y, KY, y), "compile-target-later");
    ok = ok && require(s_xl_cross_linked == linked_before + 1, "deferred-linked-once");
    ok = ok && require(run_x(x, IR, &at_y), "deferred-chained-after-link");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=deferred PASS\n");
    /* relink: the target is invalidated and recompiled under another frame key. */
    ppc_jit_aarch64_invalidate_range(Y, Y + 8u);
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "invalidated-target-reverted");
    ok = ok && require(compile_keyed(Y, KY2, y), "compile-target-other-key");
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "relink-old-key-refused");
    set_memo(PY | 1u, KY2, g_guest_tlb_fetch_epoch);
    ok = ok && require(run_x(x, IR, &at_y), "relink-new-key-chained");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=relink PASS\n");
    /* ir0: key = own page at IR=0; no memo involved. */
    seed();
    memo[0] = 0;
    ok = ok && require(compile_keyed(Y, PY, y) && compile_keyed(X, PX, x), "compile-ir0");
    ok = ok && require(!combined(x), "ir0-no-ccmp");
    ok = ok && require(run_x(x, 0, &at_y), "ir0-chained");
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "ir0-at-ir1-refused");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=ir0 PASS\n");
    /* disabled: the rollback latch emits the old refusal (no guard, no site). */
    s_xl_cross_enabled = 0;
    seed();
    ok = ok && require(compile_keyed(Y, KY, y) && compile_keyed(X, KX, x), "compile-disabled");
    set_memo(PY | 1u, KY, g_guest_tlb_fetch_epoch);
    ok = ok && require(!run_x(x, IR, &at_y) && at_y, "disabled-never-chains");
    if (ok) fprintf(stderr, "[JIT-XL-CROSS-SELFTEST] case=disabled PASS\n");
    ppc_jit_aarch64_flush();
    memo[0] = 0;
    s_xl_cross_enabled = old_enabled;
    ns_xlate_armed = old_armed;
    return ok;
}
