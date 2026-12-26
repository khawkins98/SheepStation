# CPU and compatibility test proposals

[Review summary and scope](EMULATOR-RESEARCH-2026-12-26.md)

## CPU and emulator fork update, 26 December

Compared public source and branch metadata with [SheepStation 92fb5a154](https://github.com/khawkins98/SheepStation/tree/92fb5a154023420e8803dd52b80b179435b0bbbd) and the December 25–26 assessment. Two tests merit investigation. The Korkman merge landed December 26. The RustyPPC test is an older lead. No guest or third-party code ran.

### 1. Test the PowerPC timebase across a forced rollover

Rickgcn's [RustyPPC differential test](https://github.com/rickgcn/rustyppc/commit/bc03fd2e84d5500f07537e626b0a262f1c781faf) (BSD-3-Clause repository, December 12) drives a delay loop through a low-word carry using a controlled board clock. [SheepStation's existing test](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/jit-test/run-mftb-isync-jit.py#L344-L391) counts native calls and checks equal upper words, even with coalescing disabled. It does not force rollover. Separate reads can legitimately straddle that boundary.

Inject a test-only sequence around low-word wrap. A coalesced upper/lower/upper triple should agree on one sample. Separate reads must detect a changed upper word and retry in guest code. Check that the bounded loop finishes after reaching the target, preserving unrelated state. A deliberately stale high word must fail. Avoid requiring equal iteration counts across clock policies. RustyPPC's [segment-scoped invalidation](https://github.com/rickgcn/rustyppc/commit/9c1e29e6df0a5647da5aab24170810db7a88df69) overlaps [existing SheepStation behavior](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp#L14833-L14867).

### 2. Verify host registers survive a compiled guest call

Korkman's [r15 fix](https://github.com/Korkman/macemu/commit/58ec3ce67d8575ed9f608cd2830a3fabbc5bbc3e) [merged into kanjitalk755/macemu](https://github.com/kanjitalk755/macemu/commit/1087827042c35d83b0098dd44c6bb04d92791519) on December 26. Generated x86-64 vector operations could overwrite a register the host compiler expected to survive. No explicit grant was visible in the affected generated header. SheepStation retired this backend.

At the next AArch64 trampoline change, add a host-side caller that seeds x19–x28 and the low halves of v8–v15, enters a compiled block, then checks the sentinels after ordinary return, a chained exit and a helper fallback. Keep the test caller's own saved state intact. This complements [guest state checks](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp#L11940) by checking the host caller. This is a proposed regression test. The review did not establish a local clobber.

### Other reviewed branches

- Korkman's [low-memory redirect](https://github.com/Korkman/macemu/commit/86d7d47c9cc94977cf017b6b023602abdb1f219f) handles Linux x86-64 mappings below 0x3000. SheepStation already uses offset addresses. The [phantom-key branch tip](https://github.com/Korkman/macemu/commit/92b02bf9d166efb86f4977f7c3bfcddfe4c6b664) extends the previous X11 workaround to SDL2. Keep the existing SDL3 focus test proposal. Inspected sigsegv and video headers are GPL-2.0-or-later.
- [Rui Carmo's unchanged September head](https://github.com/rcarmo/macemu-jit/commit/ba4a541f7afb554069e7401841a48bbbf71004b2), [khawkins98's open carry PR](https://github.com/rcarmo/macemu-jit/pull/1) and [andyvand's open Unicorn work](https://github.com/rcarmo/macemu-jit/pull/2) add no separate carry project. [cebix's December 4 tip](https://github.com/cebix/macemu/commit/0fc600a0ea8424130dbde627f6f3f752a229e978) concerns RobotRoom's Windows serial change. Check grants per file. [DingusPPC 1.05 preparation](https://github.com/dingusdev/dingusppc/commit/82aa59be4a51fd1c891925433d8afe2f6477fb49) (dingusdev, GPL-3.0 repository) remains the December 6 default tip. The previous PCI and serial proposals cover the reviewed work.
- [thraeg's Dolphin debugger polling change](https://github.com/dolphin-emu/dolphin/commit/70826b907e4d7f32fa221c42192a669badd46899) (GPL-2.0-or-later file) eliminates CPU-thread waits while running and sleeps when paused. Retain as a diagnostic design reference. [Ryan Houdek's FEX change](https://github.com/FEX-Emu/FEX/commit/430bc73b5242b10ec63b6460ec5dee3627ff4f46) (MIT repository) concerns a custom nonlocal jump ABI. No comparable helper was identified in SheepStation's JIT. Neither justifies a direct port.

## Pending floating-point exceptions on MSR changes

**Test the transition separately. Keep product policy unchanged.** pappadf's [Granny Smith change](https://github.com/pappadf/granny-smith/commit/6d48322899ba9ac6ab0db467a45e8f1212827376) and [Sail fixture](https://github.com/pappadf/powerpc-sail/blob/4c1778b0f3dc2e54e709b938090ca9ba38965641/test/feenable.S) model an immediate program exception when either MSR floating-point exception enable bit rises from both clear while FPSCR[FEX] is set. The [powerpc-test smoke set](https://github.com/pappadf/powerpc-test/tree/2b771c5b4821c7ae0178614a2bc004a79c90c9cd/vectors/smoke) uses the same Sail revision. Reading the compressed p601 JSON found four of six mtmsr cases read FEX with zeroed causes and enables. The sole rfi restores zero. None of the seven expects a trap. The earlier stale-vector warning in Granny Smith predates this regeneration. All three projects list MIT at root. This is one related body of evidence.

SheepStation [defaults to exceptions off](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-config.hpp#L41-L57). Existing [exception-enabled vectors](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/jit-test/run.sh#L1825-L1843) cover deriving FEX and [exception entry](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/machine/tests/test_exc_core.cpp#L60-L63) covers clearing FE bits. Keep [mtmsr interpreter fallback](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-alu.cpp#L745-L758) intact.

In an isolated supervisor fixture, set ZX and ZE explicitly and verify derived FEX before executing mtmsr or rfi. Cross each instruction with FE remaining clear, FE0 only or FE1 only, with and without ZE (12 cases). Record the next-instruction marker, program-vector entries, SRR0 and SRR1. Sail predicts four traps, saving PC+4 or the restored return address respectively. Its SRR1 bit 15 differs between 601 and 750. Require independent target-model evidence before treating a difference as a defect. No guest or external code ran.

## Six independent leads for compatibility diagnostics

Source review on 26 December 2026 against [SheepStation 92fb5a154](https://github.com/khawkins98/SheepStation/tree/92fb5a154023420e8803dd52b80b179435b0bbbd). No external code, games or guest sessions ran. License labels below describe repository notices. Check individual files and bundled dependencies before reuse.

**The strongest additions are tests for incorrect JIT assumptions and a guest capability inventory.** Existing QuickDraw probes and input automation can absorb the smaller ideas.

### 1. dcompile. perturb supposedly unused CPU inputs

Rithul Kamesh's [dcompile differential checker](https://github.com/rithulkamesh/dcompile/blob/baea95565ccfd7d18c5999dbbb29d5e0eab1257f/src/jit/difftest.h#L23-L142) ([MIT](https://github.com/rithulkamesh/dcompile/blob/baea95565ccfd7d18c5999dbbb29d5e0eab1257f/LICENSE)) flips flags the JIT considers dead on entry, runs the interpreter from the original state, then compares live flags and the final bytes at addresses written by either path. This can expose an incorrect claim that a flag will be overwritten before use. The project targets one Intel game.

Extend SheepStation's [existing PPC differential fuzzer](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/jit-test/run-multi-family-fuzz.py) with paired fixtures for one CR field at a time. Start with [dead CR0 coalescing](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/jit-test/jit-codegen.json#L1586-L1591). Include an intentionally live branch that must change outcome and an omitted-store mutation that must fail. Use isolated RAM with separate initial copies. Exclude devices, interrupts and page-table side effects. Final bytes alone cannot identify a redundant store or establish write order.

### 2. clang-retro/mac-sdk. record the interface a guest actually exposes

The clang-retro project's [Trap Probe](https://github.com/clang-retro/mac-sdk/blob/6e75d822a98b8a79c635b71a946d223e7592856e/tools/probe/trapprobe.c#L1-L13) distinguishes missing entries, unimplemented calls and implemented calls across 256 OS and 1,024 Toolbox slots. It records package availability and Gestalt errors and responses. Its [25 record-size assertions](https://github.com/clang-retro/mac-sdk/blob/6e75d822a98b8a79c635b71a946d223e7592856e/tests/sizes.c) offer an independent checklist for guest layouts. [Apache 2.0 with LLVM exceptions and separately licensed components](https://github.com/clang-retro/mac-sdk/blob/6e75d822a98b8a79c635b71a946d223e7592856e/LICENSE).

Use existing Retro68 tooling to record a small set of graphics-related features for matched Mac OS 9.2.2 display profiles. Compare classifications and stable Gestalt values, leaving raw addresses local. Pair each reported capability with a real call and a deliberately absent control. A reported trap or a matching structure size cannot establish correct rendering.

### 3. vakesz/mac32. compare accelerated operations with identical inputs

This is a downstream line of Boris Khesin's Shagulka/mac32. GitHub [compares the two pinned revisions](https://github.com/vakesz/mac32/compare/dcfed5b9ad1ca1356bddd39ac6a26e564d536c28...1c8b4fef085f881b86ded92a75860fda442bf766) as 264 commits ahead and zero behind, despite the separate repository. Gabor Pinkova's Valve-focused line includes a [seeded before-and-after test](https://github.com/vakesz/mac32/blob/1c8b4fef085f881b86ded92a75860fda442bf766/tools/test-goldsrc-exact.c#L46-L218) with many cases near clipping boundaries. [GPL-3.0-or-later](https://github.com/vakesz/mac32/blob/1c8b4fef085f881b86ded92a75860fda442bf766/NOTICE).

Apply that input strategy to [QdAccelProbe](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/tools/qd-accel-probe/qd_accel_probe.c#L692-L760), which already includes non-solid fallback. For eligible 32-bit solid fills and simple srcCopy, test 63, 64 and 65 pixels. Require size fallback at 63 and measured acceleration at 64 and 65. Compare against forced guest output including padding. For pattern phases, XOR and 16-bit surfaces, require fallback and check clipped edges.

### 4. macrecomp. check the caller after a QuickDraw trap

[sp00nz's Toolbox self-test](https://github.com/sp00nznet/macrecomp/blob/710db49129886516e966807a1fb9026cda6fb894/examples/hal_selftest.c#L1-L57) ([MIT](https://github.com/sp00nznet/macrecomp/blob/710db49129886516e966807a1fb9026cda6fb894/LICENSE)) reserves Pascal result space, invokes the trap and verifies the returned stack pointer before consuming the result. Add a tiny 68k region test with stack guard words and expected inside/outside values to complement [our PPC dispatch and pixel checks](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/tools/guest-testbench/nqd_dispatch_probe.c#L1-L23). Its monochrome renderer is a poor reference for color QuickDraw.

### 5. MacPortKit. preserve intermediate input results

[KurdtNervanna's script runner](https://github.com/KurdtNervanna/MacPortKit/blob/bf521d68657141b67038d605adfca36b64499e60/hle/src/main.c#L47-L72) ([MIT](https://github.com/KurdtNervanna/MacPortKit/blob/bf521d68657141b67038d605adfca36b64499e60/LICENSE), bundled components separate) distinguishes immediate clicks from separately timed press, move and release actions. Reuse SheepStation's existing inputs to run both sequences. Record the target control's state after each transition and at completion. Wait on observed UI readiness because full guest boot time varies. This belongs in the existing click investigation.

### 6. PEFPEF. keep on the watchlist

Michal Zukowski's [MorphOS PEFBridge description](https://github.com/rzookol/pefpef/blob/dedccd6a95655e69726fa146d7c0e0bf02078b0e/README.md) claims native PPC, MorphOS-managed 68k execution, CFM loading, QuickDraw, AGL, RAVE and DrawSprocket. The [December 25 release](https://github.com/rzookol/pefpef/releases/tag/pefpef_rc1) lists one archive. The pinned Git tree contains only README.md and .gitignore. No source license was found there. Keep the existing backlog entry until implementation details or reproducible behavioral results appear.
