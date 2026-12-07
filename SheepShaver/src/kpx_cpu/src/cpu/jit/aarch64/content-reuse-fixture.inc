/* #2601 content-validated reuse: private NS_TEST_JIT fixture. It owns a
 * synthetic low-RAM mapping only; no guest, ROM or media. It runs the real
 * compiler, the real invalidation walk and the generated code, and checks the
 * design's positive case and the four negative/bound cases (§7):
 *   positive   unchanged bytes  -> revive the same native body, chains relinked
 *   bytes      one changed word -> miss=bytes and the NEW instruction executes
 *   generation full reset       -> miss=generation, never the rewound body
 *   mmio       back-patched body-> ineligible
 *   context    keyed input flip -> miss=context
 *   retarget   outgoing target recompiled while dormant -> revived edge goes to
 *              the NEW target
 * Expectations depend on the effective mode, so the same fixture is the OFF
 * control, the ON treatment and the shadow comparator's positive control. */
bool ppc_jit_aarch64_test_content_reuse(uint8_t *ram, size_t size, powerpc_registers *regs)
{
    const uint32_t base = jit_ram_guest_base(ram);
    if (size < 0x00400000u) return false;
    const uint32_t X = base + 0x00300000u, Y = X + 0x100u, Z = X + 0x200u, W = X + 0x300u;
    const JitContentReuseMode mode = jit_content_reuse_mode;
    const bool on = mode == JIT_CR_ON, shadow = mode == JIT_CR_SHADOW, armed = mode != JIT_CR_OFF;
    auto put = [&](uint32_t at, uint32_t word) {
        uint8_t *p = ram + at - base;
        p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
    };
    auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
    auto compile = [&](uint32_t at, ppc_jit_block &b) {
        b = {};
        return ppc_jit_aarch64_compile(at, ram, size, &b) && b.code;
    };
    auto require = [](bool ok, const char *why) {
        if (!ok) fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] FAIL reason=%s\n", why);
        return ok;
    };
    uint32_t *raw = (uint32_t *)(void *)regs;
    auto execute = [&](const ppc_jit_block &b, uint32_t pc) {
        raw[PPCR_GPR(3) / 4] = 0; raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = pc;
        ((ppc_jit_entry_fn)(void *)b.code)(regs);
        return std::make_pair(raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(4) / 4]);
    };
    auto seed = [&]() {
        ppc_jit_aarch64_flush();
        put(X, 0x38630001u); put(X + 4, 0x38630001u); put(X + 8, branch(X + 8, Y));
        put(Y, 0x38840001u); put(Y + 4, branch(Y + 4, Z));
        put(W, branch(W, X));
    };
    auto invalidate_x = [&]() {
        ppc_jit_invalidation_effect effect = {};
        ppc_jit_aarch64_invalidate_range_profiled(X, X + 12u, &effect);
        return effect.blocks_invalidated == 1 && !ppc_jit_aarch64_has_block(X);
    };
    auto owner_sites = [&](const uint32_t *code, bool *patched) {
        int n = 0; *patched = false;
        for (int i = 0; i < chain_site_pool_next; ++i)
            if (chain_site_pool[i].active && chain_site_pool[i].owner_code == code) {
                ++n; *patched |= chain_site_pool[i].patched;
            }
        return n;
    };
    ppc_jit_block x = {}, y = {}, w = {}, b = {};

    /* positive: N invalidate/miss cycles over unchanged bytes. */
    seed();
    if (!require(compile(Y, y) && compile(X, x) && compile(W, w), "compile")) return false;
    auto r = execute(w, W);
    if (!require(r.first == 2 && r.second == 1 && raw[PPCR_PC / 4] == Z, "baseline-execution")) return false;
    const unsigned N = 1000;
    const uint64_t hits0 = jit_cr.hits, match0 = jit_cr.shadow_match;
    const uint64_t gen0 = jit_cache_generation_load();
    for (unsigned cycle = 0; cycle < N; ++cycle) {
        if (!require(invalidate_x(), "invalidate-unreachable")) return false;
        if (armed) {
            const JitContentReuseRecord *rec = jit_cr_slot(X);
            bool patched = false;
            if (!require(rec->pc == X && rec->nsites == 1, "dormant-record")) return false;
            if (!require(x.code[jit_cr_arena[rec->sites_off]] == JIT_EPILOGUE_FIRST_LDP &&
                         owner_sites(x.code, &patched) == 0, "retire-restores-and-releases-outgoing"))
                return false;
            if (!require(rec->state == JIT_CR_DORMANT, "dormant-state")) return false;
        }
        uint32_t *const wp = jit_cache_wp;
        if (!require(compile(X, b), "recompile")) return false;
        if (on) {
            bool patched = false;
            if (!require(b.code == x.code && jit_cache_wp == wp, "revive-same-body-no-cache")) return false;
            if (!require(owner_sites(b.code, &patched) == 1 && patched, "revive-reregisters-one-live-edge"))
                return false;
        } else if (!require(b.code != x.code, "control-fresh-body")) return false;
        r = execute(w, W);
        if (!require(r.first == 2 && r.second == 1 && raw[PPCR_PC / 4] == Z, "incoming-and-outgoing-execution"))
            return false;
        x = b;
    }
    if (!require(jit_cache_generation_load() == gen0, "no-flush-during-cycles")) return false;
    if (!require(jit_cr.hits - hits0 == (on ? N : 0u) &&
                 jit_cr.shadow_match - match0 == (shadow ? N : 0u), "positive-count")) return false;
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=positive cycles=%u hits=%llu shadow_match=%llu PASS\n",
            N, (unsigned long long)(jit_cr.hits - hits0), (unsigned long long)(jit_cr.shadow_match - match0));

    /* bytes: the guest writes a new word, then isync. */
    seed();
    if (!require(compile(Y, y) && compile(X, x), "bytes-compile")) return false;
    uint64_t miss0 = jit_cr.miss[JIT_CR_MISS_BYTES], h0 = jit_cr.hits;
    put(X + 4, 0x38630005u); /* addi r3,r3,5 */
    if (!require(invalidate_x() && compile(X, b), "bytes-recompile")) return false;
    r = execute(b, X);
    if (!require(r.first == 6 && r.second == 1 && b.code != x.code && jit_cr.hits == h0 &&
                 jit_cr.miss[JIT_CR_MISS_BYTES] - miss0 == (armed ? 1u : 0u), "bytes-miss-executes-new-word"))
        return false;
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=bytes PASS\n");

    /* generation: a full reset rewinds the cache and the arena. */
    seed();
    if (!require(compile(Y, y) && compile(X, x) && invalidate_x(), "generation-setup")) return false;
    miss0 = jit_cr.miss[JIT_CR_MISS_GENERATION]; h0 = jit_cr.hits;
    /* #2601 occupancy receipt: the peak must survive the rewind, and an
     * explicit reset must not count as a forced (capacity/pool) flush. */
    size_t occ_before = 0, occ_peak = 0, occ_after = 0, occ_cap = 0;
    unsigned long long forced0 = 0, forced1 = 0;
    ppc_jit_aarch64_code_cache_occupancy(NULL, &occ_before, &occ_cap, &forced0, NULL);
    ppc_jit_aarch64_flush();
    ppc_jit_aarch64_code_cache_occupancy(&occ_peak, &occ_after, NULL, &forced1, NULL);
    if (!require(occ_before > 0 && occ_cap >= occ_before && occ_peak >= occ_before &&
                 occ_after < occ_before && forced1 == forced0, "occupancy-peak-survives-reset"))
        return false;
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=occupancy before=%zu after=%zu peak=%zu cap=%zu PASS\n",
            occ_before, occ_after, occ_peak, occ_cap);
    /* #2601 thrash advisory: synthetic timestamps, so no wall clock is needed.
     * Saves and restores the tracker so the live session's state is untouched. */
    {
        const uint64_t S = UINT64_C(1000000000);
        const uint64_t w0 = jit_thrash_warnings, n0 = jit_thrash_n;
        const bool a0 = jit_thrash_armed;
        uint64_t save[JIT_THRASH_RING]; memcpy(save, jit_thrash_ts, sizeof save);
        auto reset = [&]() { jit_thrash_n = 0; jit_thrash_armed = true; jit_thrash_warnings = 0; };
        reset();
        bool ok = !jit_thrash_note_flush(1000 * S) && !jit_thrash_note_flush(1100 * S);
        ok = ok && jit_thrash_warnings == 0;                         /* 2 in window: quiet */
        ok = ok && jit_thrash_note_flush(1200 * S) && jit_thrash_warnings == 1; /* 3rd warns */
        ok = ok && !jit_thrash_note_flush(1250 * S) && !jit_thrash_note_flush(1300 * S)
                && jit_thrash_warnings == 1;                         /* exactly once */
        reset();                                                     /* spread: 3 flushes, 400 s apart */
        ok = ok && !jit_thrash_note_flush(0) && !jit_thrash_note_flush(400 * S)
                && !jit_thrash_note_flush(800 * S) && !jit_thrash_note_flush(1200 * S)
                && jit_thrash_warnings == 0;
        reset();                                                     /* re-arm after the rate drops */
        ok = ok && !jit_thrash_note_flush(0) && !jit_thrash_note_flush(10 * S)
                && jit_thrash_note_flush(20 * S);
        ok = ok && !jit_thrash_note_flush(5000 * S) && !jit_thrash_note_flush(5010 * S)
                && jit_thrash_note_flush(5020 * S) && jit_thrash_warnings == 2;
        memcpy(jit_thrash_ts, save, sizeof save);
        jit_thrash_n = (unsigned)n0; jit_thrash_armed = a0; jit_thrash_warnings = w0;
        if (!require(ok, "thrash-advisory-window")) return false;
        fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=thrash-advisory PASS\n");
    }
    if (!require(compile(Y, y) && compile(X, b), "generation-recompile")) return false;
    r = execute(b, X);
    if (!require(jit_cr.hits == h0 && jit_cr.miss[JIT_CR_MISS_GENERATION] - miss0 == (armed ? 1u : 0u) &&
                 r.first == 2 && r.second == 1, "generation-miss")) return false;
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=generation PASS\n");

#ifdef NS_MMIO_BACKPATCH
    /* mmio: a body carrying a runtime BL-thunk rewrite is never revived. The
     * fixture registers the site record only; generated bytes are untouched. */
    seed();
    if (!require(compile(Y, y) && compile(X, x), "mmio-compile")) return false;
    if (!require(n_mmio_sites < MMIO_SITE_MAX, "mmio-capacity")) return false;
    mmio_sites[n_mmio_sites] = {x.code + 2, x.code[2]};
    ++n_mmio_sites;
    miss0 = jit_cr.miss[JIT_CR_MISS_INELIGIBLE]; h0 = jit_cr.hits;
    const bool mmio_ok = invalidate_x() && compile(X, b);
    --n_mmio_sites;
    if (!require(mmio_ok && jit_cr.hits == h0 && b.code != x.code &&
                 jit_cr.miss[JIT_CR_MISS_INELIGIBLE] - miss0 == (armed ? 1u : 0u), "mmio-ineligible"))
        return false;
    r = execute(b, X);
    if (!require(r.first == 2 && r.second == 1, "mmio-execution")) return false;
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=mmio PASS\n");
#else
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=mmio UNRUN (no NS_MMIO_BACKPATCH)\n");
#endif

    /* context: a keyed compile-time input changes while the body is dormant. */
    seed();
    if (!require(compile(Y, y) && compile(X, x) && invalidate_x(), "context-setup")) return false;
    miss0 = jit_cr.miss[JIT_CR_MISS_CONTEXT]; h0 = jit_cr.hits;
    ns_m18_vm_shadow_geometry.ea ^= 0x1000u;
    const bool context_ok = compile(X, b);
    ns_m18_vm_shadow_geometry.ea ^= 0x1000u;
    if (!require(context_ok && jit_cr.hits == h0 && b.code != x.code &&
                 jit_cr.miss[JIT_CR_MISS_CONTEXT] - miss0 == (armed ? 1u : 0u), "context-miss"))
        return false;
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=context PASS\n");

    /* retarget: the outgoing target is rewritten and recompiled while X is
     * dormant; the revived edge must reach the new Y, never the old body. */
    seed();
    if (!require(compile(Y, y) && compile(X, x) && invalidate_x(), "retarget-setup")) return false;
    put(Y, 0x38840007u); /* addi r4,r4,7 */
    ppc_jit_aarch64_invalidate_range(Y, Y + 8u);
    ppc_jit_block y2 = {};
    h0 = jit_cr.hits;
    if (!require(compile(Y, y2) && y2.code != y.code && compile(X, b), "retarget-recompile")) return false;
    r = execute(b, X);
    if (!require(r.first == 2 && r.second == 7 && raw[PPCR_PC / 4] == Z &&
                 jit_cr.hits - h0 == (on ? 1u : 0u) && (on ? b.code == x.code : b.code != x.code),
                 "retarget-new-target")) return false;
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=retarget PASS\n");

    if (armed) {
        uint64_t missed = 0;
        for (auto m : jit_cr.miss) missed += m;
        if (!require(jit_cr.lookups == jit_cr.hits + missed + jit_cr.shadow_would_hit, "conservation"))
            return false;
    }
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] PASS mode=%s\n", on ? "on" : shadow ? "shadow" : "off");
    return true;
}
