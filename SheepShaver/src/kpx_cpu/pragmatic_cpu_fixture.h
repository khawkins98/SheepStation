/* Opt-in PPC differential fixture, independent method adaptation of random-program differential
 * testing described by Ptolemy c5e4e005 (tests/epicycle/lab.py). No donor code.
 * This is a legacy compiler fixture, not canonical IJIT/runtime certification. */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
static bool ns_pragmatic_cpu_fixture(sheepshaver_cpu *cpu, uint8 *ram,
                                    size_t size, uint32 entry,
                                    const uint32 *words, size_t count)
{
    if (!getenv("NS_TEST_PRAGMATIC")) return false;
    auto refuse = [](const char *why) {
        fprintf(stderr, "PRAGMATIC-REFUSE: %s\n", why);
        _exit(3);
    };
    // Fail closed: the validator admits only nonprivileged integer operations,
    // forward branches and r1-relative aligned RAM. It is NOT a PPC decoder or
    // semantic reference; actual execution uses the existing compiler/handlers.
    if (strcmp(getenv("NS_TEST_PRAGMATIC"), "1") || count == 0 || count > 63 ||
        !getenv("NS_USE_JIT") || strcmp(getenv("NS_USE_JIT"), "0") ||
        !getenv("NS_JIT_NO_CHAIN") || strcmp(getenv("NS_JIT_NO_CHAIN"), "1") ||
        !getenv("NS_ICOUNT_EXACT") || strcmp(getenv("NS_ICOUNT_EXACT"), "1"))
        refuse("configuration");
    for (size_t i = 0; i < count; ++i) {
        uint32 w = words[i], op = w >> 26, dest = (w >> 21) & 31;
        uint32 a = (w >> 16) & 31, xo = (w >> 1) & 1023;
        bool ok = false, writes_gpr = false;
        if (op == 14 || op == 15 || op == 12 || op == 13) ok = writes_gpr = true;
        if (op == 24 || op == 26 || op == 28 || op == 21) {
            ok = writes_gpr = true; dest = a;
        }
        if (op == 10 || op == 11) ok = !(w & 0x00200000u); // 32-bit compare only
        if (op == 31) {
            uint32 arith = xo & 511;
            if (arith == 266 || arith == 10 || arith == 138 || arith == 40 ||
                arith == 8 || arith == 136 || arith == 104) ok = writes_gpr = true;
            if (xo == 28 || xo == 444 || xo == 316) {
                ok = writes_gpr = true; dest = a;
            }
            if (xo == 0 || xo == 32) ok = !(w & 0x00200001u);
        }
        if (op == 32 || op == 36) {
            ok = a == 1 && (w & 0xffffu) <= 252 && !(w & 3);
            writes_gpr = op == 32;
        }
        if (op == 16 || op == 18) {
            int32 disp = op == 16 ? (int16)(w & 0xfffc) :
                (int32)((w & 0x03fffffc) << 6) >> 6;
            uint32 bo = (w >> 21) & 31;
            ok = !(w & 3) && disp > 0 &&
                i + (unsigned)disp / 4 <= count &&
                (op == 18 || bo == 4 || bo == 12 || bo == 16 || bo == 18);
        }
        if (!ok || (writes_gpr && dest == 1)) refuse("instruction outside bounded subset");
    }
    uint32 state[36]; size_t n = 0;
    if (!getenv("NS_TEST_PRAGMATIC_STATE") ||
        !ns_parse_hex_words(getenv("NS_TEST_PRAGMATIC_STATE"), state, 36, &n) || n != 36)
        refuse("initial state");
    if (state[1] != RAMBase + 0x1000 || state[34] != RAMBase + 0x8000 ||
        (state[33] & ~0xe000007fu)) refuse("initial state bounds");
    const char *mem = getenv("NS_TEST_PRAGMATIC_MEMORY");
    if (!mem || strlen(mem) != 512) refuse("initial memory");
    for (unsigned i = 0; i < 256; ++i) {
        char byte[3] = { mem[2*i], mem[2*i+1], 0 }; char *end;
        unsigned long v = strtoul(byte, &end, 16);
        if (*end) refuse("memory hex");
        ram[0x1000+i] = (uint8)v;
    }
    for (unsigned i = 0; i < 32; ++i)
        cpu->set_register(powerpc_registers::GPR(i), any_register(state[i]));
    const int ids[] = {powerpc_registers::CR, powerpc_registers::XER,
                       powerpc_registers::LR, powerpc_registers::CTR};
    for (unsigned i = 0; i < 4; ++i) cpu->set_register(ids[i], any_register(state[32+i]));
    cpu->set_msr_for_test(0);
    cpu->set_register(powerpc_registers::PC, any_register(entry));
    cpu->jit_set_active();
    bool native = getenv("NS_TEST_JIT") && !strcmp(getenv("NS_TEST_JIT"), "1");
    uint64_t bridges = 0;
    cpu->set_pragmatic_bridge_counter_for_test(&bridges);
    if (native && !ppc_jit_aarch64_init(1024)) refuse("JIT init");
    uint64_t steps = 0, calls = 0, fallback = 0, max_block = 0;
    const uint64_t budget = 256;
    // A block cannot run beyond its static length here: chaining is disabled,
    // all branches are forward and confined to the validated input, and r1 is
    // immutable. Reserve its full length BEFORE entering native code. This is
    // conservative at taken conditional exits and never accepts exhaustion.
    for (;;) {
        uint32 pc = (uint32)cpu->get_register(powerpc_registers::PC).i;
        if (pc == RAMBase + 0x8000) break;
        if (pc < entry || pc > entry + 4*count || (pc & 3) || steps >= budget)
            refuse("PC or instruction budget");
        uint32 opcode = pc == entry + 4*count ? 0x4e800020u : words[(pc-entry)/4];
        ppc_jit_block b = {};
        if (native && ppc_jit_aarch64_compile(pc, ram, size, &b) && b.complete) {
            if (b.n_insns <= 0 || (uint64_t)b.n_insns > budget-steps ||
                b.ppc_end_pc > entry + 4*(count+1)) refuse("block budget or extent");
            const uint64_t before = ns_icount_state()->total, bridge_before = bridges;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, cpu->regs_for_jit());
            uint64_t executed = ns_icount_state()->total-before;
            if (!executed || executed > (uint64_t)b.n_insns) refuse("native count");
            steps += executed; ++calls;
            if (bridges == bridge_before && executed > max_block) max_block = executed;
            fprintf(stderr, "PRAGMATIC-BLOCK: pc=%08x next=%08x ppc=%d bytes=%zu executed=%llu bridges=%llu\n",
                pc,(uint32)cpu->get_register(powerpc_registers::PC).i,b.n_insns,b.code_size,(unsigned long long)executed,
                (unsigned long long)(bridges-bridge_before));
        } else {
            cpu->jit_interp_one(opcode, pc);
            ++steps;
            if (native) ++fallback;
            fprintf(stderr, "PRAGMATIC-STEP: pc=%08x next=%08x\n", pc,
                (uint32)cpu->get_register(powerpc_registers::PC).i);
        }
    }
    cpu->set_pragmatic_bridge_counter_for_test(NULL);
    if (native) ppc_jit_aarch64_exit();
    fprintf(stderr,"PRAGMATIC-STATE: {\"lane\":\"%s\",\"steps\":%llu,\"native_calls\":%llu,\"fallback\":%llu,\"bridges\":%llu,\"max_block\":%llu,\"gpr\":[",
        native?"legacy-native":"interpreter-bridge",(unsigned long long)steps,
        (unsigned long long)calls,(unsigned long long)fallback,
        (unsigned long long)bridges,(unsigned long long)max_block);
    for (unsigned i=0;i<32;++i) fprintf(stderr,"%s%u",i?",":"",(uint32)cpu->get_register(powerpc_registers::GPR(i)).i);
    // Every outer fallback also crosses jit_interp_one. `bridges` is the total,
    // never an additional category to sum with outer fallback a second time.
    fprintf(stderr,"],\"outer_fallback\":%llu,\"inline_bridges\":%llu,\"interpreter_steps\":%llu,\"pc\":%u,\"msr\":%u",
        (unsigned long long)fallback,(unsigned long long)(native ? bridges-fallback : 0),
        (unsigned long long)(native ? 0 : bridges),
        (uint32)cpu->get_register(powerpc_registers::PC).i,cpu->test_msr());
    const char *names[]={"cr","xer","lr","ctr"};
    for(unsigned i=0;i<4;++i)fprintf(stderr,",\"%s\":%u",names[i],(uint32)cpu->get_register(ids[i]).i);
    fprintf(stderr,",\"memory\":\"");
    for(unsigned i=0;i<256;++i)fprintf(stderr,"%02x",ram[0x1000+i]);
    fprintf(stderr,"\"}\n");
    return true;
}
#endif
