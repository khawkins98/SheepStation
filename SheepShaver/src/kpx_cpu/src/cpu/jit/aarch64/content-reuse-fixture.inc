#include "inval-alias-abi-fixture.inc"
#include "irq-loop-exit-fixture.inc"
#include "tb-rollover-fixture.inc"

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
#if defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS)
    const char *irq_only = getenv("JIT_SELFTEST_IRQ_LOOP_ONLY");
    if (irq_only && strcmp(irq_only, "1") == 0)
        return jit_test_irq_loop_exits(ram, size, regs);
#if defined(SHEEPSHAVER)
    const char *tb_only = getenv("JIT_SELFTEST_TB_ROLLOVER_ONLY");
    if (tb_only && strcmp(tb_only, "1") == 0)
        return jit_test_tb_rollover(ram, size, regs);
#endif
#endif
    JitCompilerState jit{};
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
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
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

#if !defined(PPC_JIT_STANDALONE_HARNESS)
    /* xlate-s1: relocated high virtual EA (> ramsize) with ns_s1_jit_mode=1,
     * ns_xlate_armed=1, cross-page xl_guard=1 literal retarget, and key switch. */
    {
        const uint32_t old_xl = ns_xlate_armed, old_s1 = ns_s1_jit_mode;
        const int old_cross = s_xl_cross_enabled;
        ns_xlate_armed = 1; ns_s1_jit_mode = 1; s_xl_cross_enabled = 1;
        ppc_jit_aarch64_flush();
        const uint32_t PA_X1 = base + 0x00310000u, PA_X2 = base + 0x00311000u;
        const uint32_t PA_Y1 = base + 0x00312000u, PA_Y2 = base + 0x00313000u;
        const uint32_t EA_PX = 0x3f000000u, EA_PY = 0x3f001000u;
        const uint32_t EA_X = EA_PX + 0xff8u, EA_Y = EA_PY, EA_W = EA_PY + 0x800u;
        const uint32_t KX1 = PA_X1 | 1u, KX2 = PA_X2 | 1u, KY1 = PA_Y1 | 1u, KY2 = PA_Y2 | 1u;
        const uint32_t IR = 0x20u;
        uint32_t *memo = (uint32_t *)ns_xlate_jit_fetch_memo_entry(EA_Y);
        auto set_memo = [&](uint32_t tag, uint32_t key) {
            ns_xl_fc_record(*(ns_xl_fc_entry *)(void *)memo, tag, key, g_guest_tlb_fetch_epoch, 2u, 2u);
        };
        auto compile_xl = [&](uint32_t ea, uint32_t pa_page, uint32_t key, ppc_jit_block &blk) {
            blk = {};
            ppc_jit_aarch64_xlate_prepare(ea, key, ram + (pa_page - base));
            const bool ok = ppc_jit_aarch64_compile(ea, ram, size, &blk) && blk.code && blk.complete;
            ppc_jit_aarch64_xlate_done(ea, key);
            return ok;
        };
        auto run_xl = [&](const ppc_jit_block &blk) {
            raw[PPCR_GPR(3) / 4] = 0; raw[PPCR_GPR(4) / 4] = 0;
            raw[PPCR_PC / 4] = EA_X; raw[PPCR_MSR / 4] = IR;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
            return std::make_pair(raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(4) / 4]);
        };
        put(PA_X1 + 0xff8u, 0x38630003u); /* addi r3,r3,3 */
        put(PA_X1 + 0xffcu, branch(EA_X + 4u, EA_Y));
        put(PA_X2 + 0xff8u, 0x38630009u); /* addi r3,r3,9 (alternate frame at same EA) */
        put(PA_X2 + 0xffcu, branch(EA_X + 4u, EA_Y));
        put(PA_Y1, 0x38840004u);          /* addi r4,r4,4 */
        put(PA_Y1 + 4u, branch(EA_Y + 4u, EA_W));
        put(PA_Y2, 0x38840008u);          /* addi r4,r4,8 (remapped target frame) */
        put(PA_Y2 + 4u, branch(EA_Y + 4u, EA_W));

        auto restore_xl = [&]() {
            ns_xlate_armed = old_xl; ns_s1_jit_mode = old_s1; s_xl_cross_enabled = old_cross;
            ppc_jit_aarch64_flush();
        };
        ppc_jit_block y1 = {}, x1 = {}, x1b = {}, y2 = {}, x1c = {}, x2 = {}, x1d = {};
        if (!require(compile_xl(EA_Y, PA_Y1, KY1, y1) && compile_xl(EA_X, PA_X1, KX1, x1), "xlate-compile")) {
            restore_xl(); return false;
        }
        set_memo(EA_PY | 1u, KY1);
        auto xr = run_xl(x1);
        if (!require(xr.first == 3 && xr.second == 4 && raw[PPCR_PC / 4] == EA_W, "xlate-baseline")) {
            restore_xl(); return false;
        }
        /* Invalidate & revive under same key (unchanged bytes). */
        const uint64_t xh0 = jit_cr.hits, xm0 = jit_cr.shadow_match;
        ppc_jit_aarch64_invalidate_range(EA_X, EA_X + 8u);
        uint32_t *const xwp = jit_cache_wp;
        if (!require(compile_xl(EA_X, PA_X1, KX1, x1b) &&
                     (on ? (x1b.code == x1.code && jit_cache_wp == xwp && jit_cr.hits == xh0 + 1)
                         : (x1b.code != x1.code)), "xlate-revive")) {
            restore_xl(); return false;
        }
        if (shadow && !require(jit_cr.shadow_match == xm0 + 1 &&
                               (jit_cr.shadow_mismatch_shape + jit_cr.shadow_mismatch_word +
                                jit_cr.shadow_mismatch_sites) == 0, "xlate-shadow")) {
            restore_xl(); return false;
        }
        xr = run_xl(x1b);
        if (!require(xr.first == 3 && xr.second == 4 && raw[PPCR_PC / 4] == EA_W, "xlate-revive-run")) {
            restore_xl(); return false;
        }
        /* Remap cross-page target Y to KY2 while X is dormant: revive must update literal. */
        ppc_jit_aarch64_invalidate_range(EA_X, EA_X + 8u);
        ppc_jit_aarch64_invalidate_range(EA_Y, EA_Y + 8u);
        if (!require(compile_xl(EA_Y, PA_Y2, KY2, y2) && compile_xl(EA_X, PA_X1, KX1, x1c) &&
                     (!on || x1c.code == x1.code), "xlate-cross-retarget-compile")) {
            restore_xl(); return false;
        }
        set_memo(EA_PY | 1u, KY1); /* stale key in memo must NOT chain */
        xr = run_xl(x1c);
        const bool stale_refused = xr.first == 3 && xr.second == 0 && raw[PPCR_PC / 4] == EA_Y;
        set_memo(EA_PY | 1u, KY2); /* new key in memo MUST chain to y2 */
        xr = run_xl(x1c);
        const bool new_chained = xr.first == 3 && xr.second == 8 && raw[PPCR_PC / 4] == EA_W;
        if (!require(stale_refused && new_chained, "xlate-cross-lit-retarget")) {
            restore_xl(); return false;
        }
        /* Key switch at EA_X: KX1 -> KX2 compiles fresh, then KX2 -> KX1 revives x1. */
        const uint64_t xh1 = jit_cr.hits;
        if (!require(compile_xl(EA_X, PA_X2, KX2, x2) && x2.code != x1.code, "xlate-key-switch")) {
            restore_xl(); return false;
        }
        xr = run_xl(x2);
        if (!require(xr.first == 9 && xr.second == 8 && raw[PPCR_PC / 4] == EA_W, "xlate-key-switch-run")) {
            restore_xl(); return false;
        }
        if (!require(compile_xl(EA_X, PA_X1, KX1, x1d) &&
                     (!on || (x1d.code == x1.code && jit_cr.hits == xh1 + 1)), "xlate-key-switch-back")) {
            restore_xl(); return false;
        }
        xr = run_xl(x1d);
        if (!require(xr.first == 3 && xr.second == 8 && raw[PPCR_PC / 4] == EA_W, "xlate-key-switch-back-run")) {
            restore_xl(); return false;
        }
        /* Intra-page cross-key refusal on revive: EA_A (KX1) branches to same-page EA_B.
         * While EA_A is dormant, EA_B is compiled under another key (KX2). Reviving EA_A
         * under KX1 must NOT chain directly into EA_B's KX2 body. */
        const uint32_t EA_A = EA_PX + 0x100u, EA_B = EA_PX + 0x200u, EA_C = EA_PX + 0x300u;
        put(PA_X1 + 0x100u, 0x38630002u); /* addi r3,r3,2 */
        put(PA_X1 + 0x104u, branch(EA_A + 4u, EA_B));
        put(PA_X1 + 0x200u, 0x38840005u); /* addi r4,r4,5 (KX1 frame) */
        put(PA_X1 + 0x204u, branch(EA_B + 4u, EA_C));
        put(PA_X2 + 0x200u, 0x3884000bu); /* addi r4,r4,11 (KX2 frame - wrong key!) */
        put(PA_X2 + 0x204u, branch(EA_B + 4u, EA_C));
        ppc_jit_block b1 = {}, a1 = {}, b2 = {}, a1b = {};
        if (!require(compile_xl(EA_B, PA_X1, KX1, b1) && compile_xl(EA_A, PA_X1, KX1, a1), "xlate-intra-setup")) {
            restore_xl(); return false;
        }
        ppc_jit_aarch64_invalidate_range(EA_A, EA_A + 8u);
        ppc_jit_aarch64_invalidate_range(EA_B, EA_B + 8u);
        if (!require(compile_xl(EA_B, PA_X2, KX2, b2) && compile_xl(EA_A, PA_X1, KX1, a1b) &&
                     (!on || a1b.code == a1.code), "xlate-intra-revive")) {
            restore_xl(); return false;
        }
        raw[PPCR_GPR(3) / 4] = 0; raw[PPCR_GPR(4) / 4] = 0;
        raw[PPCR_PC / 4] = EA_A; raw[PPCR_MSR / 4] = IR;
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)a1b.code, regs);
        if (!require(raw[PPCR_GPR(3) / 4] == 2 && raw[PPCR_GPR(4) / 4] == 0 && raw[PPCR_PC / 4] == EA_B,
                     "xlate-intrapage-cross-key-refused")) {
            restore_xl(); return false;
        }

        restore_xl();
        fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] case=xlate-s1 PASS\n");
    }
    if (!jit_test_dma_write_invalidation(ram, size, regs))
        return false;
    if (!jit_test_exec_page_refill_remap_alias(ram, size, regs))
        return false;
#if defined(NS_MMIO_BACKPATCH) && defined(_STRUCT_ARM_THREAD_STATE64)
    if (!jit_test_mmio_guest_page_boundary())
        return false;
#endif
    if (!jit_test_host_reg_preservation(ram, size, regs))
        return false;
#endif

    if (armed) {
        uint64_t missed = 0;
        for (auto m : jit_cr.miss) missed += m;
        if (!require(jit_cr.lookups == jit_cr.hits + missed + jit_cr.shadow_would_hit, "conservation"))
            return false;
    }
    fprintf(stderr, "[JIT-CONTENT-REUSE-SELFTEST] PASS mode=%s\n", on ? "on" : shadow ? "shadow" : "off");
    return true;
}
