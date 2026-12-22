/* #2927 C4 stage 1: not-taken conditional bclr/bcctr fall-through, private NS_TEST_JIT fixture
 * (no guest, ROM or media).  It compiles real blocks and runs the generated code, so it checks
 * what the semantic vectors in jit-test/run.sh cannot: WHICH exit the not-taken arm took.
 *
 * Shape: the branch at A is not taken; its successor block at A+4 is `addi r4,r4,1 ; b A+0x100`
 * (A+0x100 is never compiled, so the successor always returns there).  After one call:
 *   chained   r4 == 1, PC == A+0x100   (the not-taken arm branched into the successor)
 *   returned  r4 == 0, PC == A+4       (today's exit: the dispatcher would run A+4 next)
 * Cases, for bcctr (bgtctr cr1) and bclr (beqlr), plus LK and a CTR-decrementing bclr form:
 *   chain          successor compiled first, no flag pending           -> chained
 *   pending-quiet  spcflags bit 6 (not in the entry-poll mask) pending -> returned
 *                  (the successor's own entry poll would let this through, so only the
 *                  not-taken arm's flag test can produce "returned": removing it turns red)
 *   pending-snap   spcflags bit 10 (likewise unpolled at block entry)  -> returned
 *   flush-request  the VM-shadow publish's JIT flush request (real setter) -> returned
 *   irq-bit-K      each of spcflags bits 0..3 alone (EXEC_RETURN, TRIGGER_INTERRUPT,
 *                  HANDLE_INTERRUPT, ENTER_MON)                        -> returned
 * The fixture's A and A+4 blocks are compiled WITHOUT the entry spcflags poll (the
 * test-only s_test_skip_poll range), exactly like arena blocks; otherwise a RAM block's own
 * entry poll would catch bits 0..3 first and hide a mask that drops them, which is the
 * arena starvation case this test exists for.
 *   exec-return    only SPCFLAG_JIT_EXEC_RETURN set                    -> chained (masked out)
 *   deferred       branch compiled first, successor later              -> returned, then chained
 *   taken          condition true                                      -> today's taken exit
 *   disabled       NS_JIT_INDIRECT_FALLTHROUGH=0 latch                 -> returned
 * This does not certify interrupt delivery itself (no dispatcher runs here); it pins the
 * emitted exit choice that the delivery argument in emit_indirect_not_taken_exit rests on. */
#if defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" __attribute__((weak)) void ns_m18_vm_shadow_request_jit_flush(void) {}
#else
extern "C" void ns_m18_vm_shadow_request_jit_flush(void);   /* main_unix.cpp */
#endif
bool ppc_jit_aarch64_test_indirect_fallthrough(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
    const uint32_t base = jit_ram_guest_base(ram);
    if (size < 0x00400000u) return false;
    const uint32_t A = base + 0x00300000u, S = A + 4u, W = A + 0x100u, T = A + 0x200u;
    auto put = [&](uint32_t at, uint32_t word) {
        uint8_t *p = ram + at - base;
        p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
    };
    auto branch = [](uint32_t from, uint32_t to) { return 0x48000000u | ((to - from) & 0x03fffffcu); };
    auto require = [](bool ok, const char *why) {
        if (!ok) fprintf(stderr, "[JIT-NOTTAKEN-FT-SELFTEST] FAIL reason=%s\n", why);
        return ok;
    };
    uint32_t *raw = (uint32_t *)(void *)regs;
    const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
    const int saved_enabled = s_indirect_ft_enabled;
    s_indirect_ft_enabled = 1;
    s_test_skip_poll_lo = A; s_test_skip_poll_hi = S + 8u;   /* arena-like: no entry poll */
    auto compile = [&](uint32_t pc, ppc_jit_block &b) {
        b = {};
        return ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
    };
    enum Outcome { CHAINED, RETURNED, TAKEN, OTHER };
    /* cr: CR value to run with; flags: spcflags word during the call. */
    auto run = [&](const ppc_jit_block &b, uint32_t cr, uint32_t flags, uint32_t ctr) {
        raw[PPCR_GPR(4) / 4] = 0; raw[PPCR_PC / 4] = A;
        raw[PPCR_CR / 4] = cr; raw[PPCR_LR / 4] = T; raw[PPCR_CTR / 4] = ctr;
        if (flags != ~0u) raw[PPCR_SPCFLAGS / 4] = flags;   /* ~0u: keep the live word */
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
        raw[PPCR_SPCFLAGS / 4] = saved_flags;
        const uint32_t r4 = raw[PPCR_GPR(4) / 4], pc = raw[PPCR_PC / 4];
        if (r4 == 1 && pc == W) return CHAINED;
        if (r4 == 0 && pc == S) return RETURNED;
        if (r4 == 0 && pc == T) return TAKEN;
        return OTHER;
    };
    auto seed = [&](uint32_t op) {
        ppc_jit_aarch64_flush();
        put(A, op);
        put(S, 0x38840001u); put(S + 4, branch(S + 4, W));   /* addi r4,r4,1 ; b W */
    };
    struct Form { const char *name; uint32_t op; uint32_t cr_not_taken, cr_taken, ctr; bool lk; };
    const uint32_t CR1_GT = 0x04000000u, CR0_EQ = 0x20000000u;
    const Form forms[] = {
        { "bcctr",  0x4d850420u, 0,      CR1_GT, T,  false },   /* bgtctr cr1 (arena fetch) */
        { "bcctrl", 0x4d850421u, 0,      CR1_GT, T,  true  },   /* bgtctrl cr1 */
        { "bclr",   0x4d820020u, 0,      CR0_EQ, 0,  false },   /* beqlr */
        { "bclrl",  0x4d820021u, 0,      CR0_EQ, 0,  true  },   /* beqlrl */
        { "bdnzlr", 0x4e000020u, 0,      0,      7,  false },   /* bdnzlr: ctr 1 -> 0 not taken */
    };
    bool ok = true;
    ppc_jit_block a = {}, s = {};
    for (const Form &f : forms) {
        const uint32_t ctr_nt = (f.op == 0x4e000020u) ? 1u : f.ctr;
        char why[96];
        auto check = [&](bool c, const char *what) {
            snprintf(why, sizeof why, "%s-%s", f.name, what);
            return require(c, why);
        };
        seed(f.op);
        ok = ok && check(compile(S, s) && compile(A, a), "compile-successor-first");
        ok = ok && check(run(a, f.cr_not_taken, 0, ctr_nt) == CHAINED, "chain");
        if (f.lk) ok = ok && check(raw[PPCR_LR / 4] == S, "lk-writes-lr-not-taken");
        if (f.op == 0x4e000020u) ok = ok && check(raw[PPCR_CTR / 4] == 0, "ctr-decremented-once");
        ok = ok && check(run(a, f.cr_not_taken, 1u << 6, ctr_nt) == RETURNED, "pending-quiet");
        ok = ok && check(run(a, f.cr_not_taken, 1u << 10, ctr_nt) == RETURNED, "pending-snap");
#if !defined(PPC_JIT_STANDALONE_HARNESS)
        {   /* the real publish-time setter must make the not-taken exit return */
            const uint32_t saved_latch = ns_m18_vm_shadow_jit_flush_pending;
            raw[PPCR_SPCFLAGS / 4] = 0;
            ns_m18_vm_shadow_request_jit_flush();
            ok = ok && check(run(a, f.cr_not_taken, ~0u, ctr_nt) == RETURNED, "flush-request");
            ns_m18_vm_shadow_jit_flush_pending = saved_latch;
        }
#endif
        for (unsigned bit = 0; bit < 4; ++bit) {
            char what[24];
            snprintf(what, sizeof what, "irq-bit-%u", bit);
            ok = ok && check(run(a, f.cr_not_taken, 1u << bit, ctr_nt) == RETURNED, what);
        }
        if (f.lk) ok = ok && check(raw[PPCR_LR / 4] == S, "lk-writes-lr-pending");
        ok = ok && check(run(a, f.cr_not_taken, JIT_SPCFLAG_JIT_EXEC_RETURN, ctr_nt) == CHAINED,
                         "exec-return-masked");
        ok = ok && check(run(a, f.cr_taken, 0, f.op == 0x4e000020u ? 7u : f.ctr) == TAKEN, "taken");
        if (f.lk) ok = ok && check(raw[PPCR_LR / 4] == S, "lk-writes-lr-taken");
        if (ok) fprintf(stderr, "[JIT-NOTTAKEN-FT-SELFTEST] form=%s chain/pending/irq-bits/taken PASS\n", f.name);
        /* deferred: the branch block first, then its successor through patch_chain_sites. */
        seed(f.op);
        ok = ok && check(compile(A, a), "compile-branch-first");
        ok = ok && check(run(a, f.cr_not_taken, 0, ctr_nt) == RETURNED, "deferred-unlinked");
        ok = ok && check(compile(S, s), "compile-successor-later");
        ok = ok && check(run(a, f.cr_not_taken, 0, ctr_nt) == CHAINED, "deferred-linked");
        if (ok) fprintf(stderr, "[JIT-NOTTAKEN-FT-SELFTEST] form=%s deferred PASS\n", f.name);
        /* disabled: the latch restores today's exit even with the successor compiled. */
        s_indirect_ft_enabled = 0;
        seed(f.op);
        ok = ok && check(compile(S, s) && compile(A, a), "compile-disabled");
        ok = ok && check(run(a, f.cr_not_taken, 0, ctr_nt) == RETURNED, "disabled-returns");
        s_indirect_ft_enabled = 1;
        if (ok) fprintf(stderr, "[JIT-NOTTAKEN-FT-SELFTEST] form=%s disabled PASS\n", f.name);
    }
    ppc_jit_aarch64_flush();
    raw[PPCR_SPCFLAGS / 4] = saved_flags;
    s_indirect_ft_enabled = saved_enabled;
    s_test_skip_poll_lo = s_test_skip_poll_hi = 0;
    return ok;
}
