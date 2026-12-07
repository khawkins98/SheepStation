# CPU dispatch thinning (WP5 of [#2927](https://github.com/khawkins98/NewSheep/issues/2927)): design

**Status:** design for work package WP5 of [#2927](https://github.com/khawkins98/NewSheep/issues/2927),
written 2026-11-12 from the WP0 sample; nothing below has been built or measured beyond that
sample. At the time of writing, C2 was in progress on `khawkins98/jit-native-sprg` and C1 was held
until WP1/WP2 leave the dispatch loop ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) body). **Retire** when WP5 closes: move this file to
`docs/archive/` with a pointer to the result, or delete it if the result comment carries
everything. **Purpose:** the ordered change list, savings estimates, falsifiers and stop rules
that WP5 PRs are judged against. Background: [Epicycle history and decision](EPICYCLE-DECISION.md).
**Changed 2026-11-12, after it was written:** acceptance and stop rules are now stated in work
counts, not CPU-seconds ([measurement policy](../dev/HOW-WE-WORK.md#accepting-performance-work)); the
original timing figures are kept below, marked superseded. C2's scope narrowed after its first
measured pair (see C2).

**WP6 (load/store hit path), 2026-11-20:** not part of this design; it is built separately as
`NS_JIT_XLATE_FAST_HIT`, design and evidence in [`2026-11-20-XLATE-FAST-HIT.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-20-XLATE-FAST-HIT.md).

**Status, 2026-11-14 (main `d76faf221`; the [#2927](https://github.com/khawkins98/NewSheep/issues/2927)
checklist is the live source).** The sections below were written as a design on 2026-11-12 and are
kept as the record of what each change was predicted to do.
- **Merged, default on:** C2a native SRR0/SRR1, mfmsr, mfsr, mfsrin ([#2942](https://github.com/khawkins98/NewSheep/pull/2942),
  `192560787`); C1 observer mask ([#2951](https://github.com/khawkins98/NewSheep/pull/2951), `0adac8c59`);
  C4 stage 1, not-taken `bclr`/`bcctr` chains ([#2952](https://github.com/khawkins98/NewSheep/pull/2952),
  `037c35e7c`); C2b native SPRG0-3 moves ([#2950](https://github.com/khawkins98/NewSheep/pull/2950),
  `9b9dd3099`; 12 of 12 boots clean, about 28M fewer blocks than main at the time, n=5 per arm in the
  low boot mode); **C4 stage 2, the jump cache for ROM `bclr`/`bcctr` targets
  ([#2966](https://github.com/khawkins98/NewSheep/pull/2966), `4ac205961`, merged 2026-11-14)**.
  Rollbacks: `NS_JIT_NATIVE_SYSREG=0` (C2a and C2b together), `NS_JIT_INDIRECT_FALLTHROUGH=0`
  (C4 stage 1), `NS_JIT_JUMP_CACHE=0` (C4 stage 2); C1 has no switch.
- **C4 stage 2, measured.** In the PR's comparison (n=3 per arm, one boot mode): about 22.6M fewer C
  dispatches to READY (7%) and 2.7% fewer host instructions. On main `4ac205961`, one installed-target
  boot each (n=1): 307.5M C dispatches plus 22,462,905 lookup hits with the cache on, against 330.8M
  dispatches with it off (357.7G against 367.5G host instructions); both PASS with a clean Shut Down.
  Dispatches plus hits (about 330.0M) match the cache-off count (330.8M). `blocks=` in `[READY-WORK]`,
  `[HB]` and `[RATE-HEALTH]` now counts C dispatches only; add `[JIT-ILOOKUP] hits=` to compare with
  older runs. Not covered: guest VM on (that lane fails on this host independently of the cache, [#2982](https://github.com/khawkins98/NewSheep/issues/2982)), interrupt-delivery
  PCs, and the probe's branch-misprediction cost.
- **Merged, correctness:** the pending-flush wake ([#2970](https://github.com/khawkins98/NewSheep/pull/2970),
  `5659e95c7`, part of [#2967](https://github.com/khawkins98/NewSheep/issues/2967)). It makes every
  deferred JIT flush request raise the wake bit that the stage 1 exits and the stage 2 probe test, and
  it keeps the bit until the flush runs. It does **not** bound ordinary direct block chains, whose only
  flag test is the chain-entry poll. [#2967](https://github.com/khawkins98/NewSheep/issues/2967) stays open; maintainer decision: measure first. First
  measurement: 829-1,605 alias requests per boot are made with generated code on the stack (n=47);
  harm not shown; next is a default-off instrument.
- **In review, C4 stage 2b ([#2986](https://github.com/khawkins98/NewSheep/pull/2986)):** probe ROM
  targets from RAM sources under Coherent Memory (the earlier RAM-to-ROM refusal was found
  unnecessary for ROM targets), proposed default on with its own rollback
  `NS_JIT_JUMP_CACHE_RAM_SRC=0`. The PR's own numbers, not independently re-measured: hits 24.7M to
  53.6M, C dispatches 311.5M to 282.7M, host instructions down 5.4% (n=3 per arm). One failure in 39
  runs of the lane was diagnosed as a test-harness fault already on main ([#2966](https://github.com/khawkins98/NewSheep/issues/2966)'s forked-child
  case cannot always execute the JIT page) and is fixed in the same PR.
- **Not started:** C4 stages 3 (arena targets, decided 2026-11-13 to come before WP3) and 4; C3 is
  to be re-sized.
- **Update 2026-11-15:** C4 stages 3b ([#3014](https://github.com/khawkins98/NewSheep/pull/3014)) and
  3c ([#3019](https://github.com/khawkins98/NewSheep/pull/3019), arena `bcctr`) are built; see
  "Stage 3c as built" for what the dispatcher still serves. With them the PC-keyed jump cache is
  done; its single largest remaining row is the guest Ticks route-bit window (about 9.1M C
  dispatches to READY: arena bclr `miss_mask` 8.8-9.0M plus bcctr 0.3M). RAM targets (about 44M)
  need a keyed probe, a separate design.

Evidence: one 35 s `sample` window of boot B1 in
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-exit-cost/`
([WP0 report](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-wp0-exit-cost-report.md)). Line numbers are
`origin/main` `fe9c2e584` unless a `<workspaces>/epicycle-measure` path is named. Labels:
MEASURED (counted from the sample or census), ESTIMATED (arithmetic on them), UNKNOWN.

Method: the main-thread tree in `B1-census-sample/sample.txt` was parsed with read-only
`python3 -I` scripts. Self and inclusive counts come from the indentation tree. JIT addresses were
mapped through `jitmap.txt`, recording the offset of each sample within its block. N = 15,063
samples, 2,683 of them idle (nanosleep under `execute_mtmsr`), leaving 12,365 busy. Other threads
had fewer than 1,000 busy samples. Samples convert at about 0.002 CPU-s per busy sample at B2
scale, which makes 100 samples ≈ 0.75% of 26.71 CPU-s (ESTIMATED).

## Conclusion

The data clears the 15% gate for WP5 by a wide margin. About 49% of the busy main-thread time goes to the C round trip between JIT blocks (ESTIMATED). That is roughly 29 ns per dispatch, paid 415M times. About 40% of that round trip (2,435 of about 6,050 samples, section 1) is default-off observer tests, not lookup work.

Order the work so the safest changes come first:
1. Move the observer tests off the hot path (C1).
2. Emit the plain SPRG/SRR moves natively (C2; narrowed to SRR/MSR/SR, see C2).
3. Trim the remaining fixed per-dispatch costs (C3).
4. Only if a one-boot histogram justifies it, add an inline jump cache for ROM and arena targets (C4).

Changes 1–3 were expected to reach the original ≥8% target without any new mechanism (a
CPU-seconds target, superseded 2026-11-12; see [package acceptance](#4-ordered-changes)). Before
coding, run the two [cheap measurements](#cheap-measurements-before-coding); the exit-kind
histogram decides C4.

## 1. Dispatcher bucket by function (MEASURED, self samples)

| Group | Samples | % all |
|---|---|---|
| Inline observer tests in `execute()` before `fn()` (worktree ppc-cpu.cpp:40774–41013) | 846 | 5.6 |
| Out-of-line "armed?" checks: `ns_m18_vm_shadow_consume_jit_flush` 332 (called twice per dispatch), `ns_post_mr_enabled` 272, `guest_instruction_jit_live_route_enabled` 173, `ns_m18_ijit_owner_armed` 161, `ns_post_mr_boundary` 126, `xcur_first_68k_join` 105, `v0213_ata_request_armed` 92, `rage128ps_producer_armed` 48 | 1,309 | 8.7 |
| Inline guards (iwin/rage/ata/post-MR) 152; trace ring/trace file/GATE3 128 | 280 | 1.9 |
| Block counter, region counters, READY and heartbeat mask (40404–40450) | 218 | 1.4 |
| Route/S1/XLATE/lookup glue lines (40690–40749) | 386 | 2.6 |
| Block lookup and hash: `jit_bc_lookup` 252, `lookup_fast` 157 | 409 | 2.7 |
| XLATE work per dispatch: `ns_xlate_jit_fetch_class` (441 incl.), `xlate_lookup` (162 incl.) | ~600 | 4.0 |
| spcflags: `check_spcflags` self 236, flag test 49 (its children are `HandleInterrupt` 277, which is device work, and DEC/EXT delivery 55) | 285 | 1.9 |
| `execute` line 0 plus `.cold` | 334 | 2.2 |
| JIT-side C entry/exit: register-save prologue (first 0x18 bytes) 1,029, epilogue 210 | 1,239 | 8.2 |
| Bridge glue: `jit_interp_one` self 141, `ppc_jit_interp_one` 25 | 166 | 1.1 |
| Clock reads | ~20 | 0.1 |
| Compile | 72 | 0.5 |

- **Totals:** these round-trip costs sum to about 6,050 samples: 40% of all samples, 49% of busy. That is about 12 CPU-s, or 29 ns per dispatch (ESTIMATED).
- **Where samples sit:** 5,527 samples are in the loop with no JIT frame on the stack. 4,692 have a JIT frame as the immediate caller, of which 2,683 are idle. The non-idle 2,009 are `jit_interp_one` 1,304, the MMIO thunk 589 and others about 116. JIT leaf code is 4,844.

**Where `attrib.py` mislabels things:**
- The prologue/epilogue glue (8.2%) is counted as JIT code.
- `ns_xlate_jit_fetch_class` (a per-dispatch cost) is counted as XLATE.
- The "other" 452 are observer checks whose `execute` frame the stack walk lost.
- `ns_ui_auth_observe` plus the selector-census wrapper (about 551 samples, 3.7%) run only because the harness sets `NS_UI_AUTH=1`; the product does not.
- `ns_ec_spr_class` (33) is the census's own overhead.
- Idle is classified correctly.

## 2. Which exits dominate

- **Exits to C from generated code** (MEASURED): `jit_interp_one` inline-bridge calls, B1 census `bridge_total` = 140.0M of 404M dispatches (34.7%).
- **System-class bridges:** at most 58.5M (the census classes plus isync, icbi, mfmsr, mfsr).
- **Remaining bridges:** at least 81.5M, which leaves bcctr, lswi/stswi and XLATE slow exits (0.11M). The split between them is ESTIMATED.
- **Non-bridge dispatches:** 264M: bclr (only ROM-predicted returns chain), unchained or forbidden edges, cross-page guard failures, poll bail-outs (rare: EXT 0.22M, DEC 5K). The split is UNKNOWN.
- **By region** (B2): arena 248.3M (60%), RAM including the NanoKernel 105.8M (25%), ROM 61.2M (15%).
- **NanoKernel share** (ESTIMATED): the SPRG/SRR/rfi/sc traffic is NanoKernel code, so roughly half of RAM dispatches end at a delegated instruction.

**Why the two native-bctr trials measured nothing.** They removed only the bridge call, and every exit still went to the C dispatcher. The handler ceiling is small: `execute_branch` is 134 samples (0.9%), and bridge glue is about 1.1%. That is about 2% at most, below the trials' noise. The round trip itself, about 29 ns, was untouched.

**Would an inline jump cache differ?** Yes, because a hit skips the round trip itself. The difference from PR [#470](https://github.com/khawkins98/NewSheep/issues/470) is that it is a global table keyed by guest PC, filled by the dispatcher on a miss. There is no learning call per site, so megamorphic sites do not pay a miss tax.

## 3. The 54.4M delegated instructions

| Class | Count | Verdict |
|---|---|---|
| SPRG read/write | 25.51M / 3.26M | *Stays bridged after measurement (C2 correction).* Design verdict: **Native, no loss.** The interpreter does a plain `regs().sprg[n]` access with no privilege check (census A10/A22). Fall back to the bridge at compile time if the `ns_vec_trace` observer is armed. |
| SRR0/1 read/write | 6.22M / 6.22M | **Native.** The handler's extra work is the vec_trace, 2337-history and closing-rfi observers, all off. Check all three at compile time; flush the JIT if any can arm late. |
| mfmsr, mfsr | 0.30M / 0.24M | **Native** (A23, plain moves). |
| DEC read | 2.97M | **Stays in C.** It reads VirtClock and may latch an expiry (A8). |
| mftb | 0.94M | **Stays in C.** VirtClock (A13). |
| rfi | 4.24M | **Stays in C.** IPL mirror, SWI mailbox, EE re-raise (A17). |
| tw/twi | 2.82M | **Stays in C.** Heavy-resume redirect and program exception (A2). |
| sc | 1.15M | **Stays in C** (A1). |
| mtmsr | 0.54M | **Stays in C.** Nap and EE edge (A5). |
| mtsr, BAT writes, tlbie | 0.48M / 0.03M / ~0 | **Stays in C.** XLATE flush and host remap (A6/A11). |

- **Effect of the native set:** at most 41.75M fewer bridges and dispatches (MEASURED upper bound), which is 10.3% of all dispatches. Each removed bridge currently ends its block.
- **Guarded fast path (DEC, mftb):** about 3.9M, worth about 0.3%. Not worth doing.

## 4. Ordered changes

Line numbers below are origin/main.

**C1. Hoist the observer tests** (ppc-cpu.cpp fast edge ~40687–41010 and its mirror site ~39870–40142; ~150 lines moved, net deletion).
- **What changes:**
  - All the latching `*_armed`/`*_enabled` checks go behind one `g_dispatch_observe_mask` word.
  - Every arming site sets a bit in it.
  - The five `*_jit_flush_pending` flags merge into one word, checked once per dispatch.
  - The 30+ observer calls move to a cold, out-of-line function.
- **Saving:** 50–80% of about 2,400 samples, so 6–14% (central about 10%) (ESTIMATED; skid is the main uncertainty).
- **Risk:** an armed observer silently goes blind. Guard it with a source test that ties each observer to a mask bit, plus each observer's existing ARMED receipt. Update the dispatch source-order pin tests.
- **Falsified if** (counts, since 2026-11-12):
  - host instructions retired per dispatch, or the static hot-path instruction count, do not fall;
  - `[READY-WORK]` blocks move by more than 2% (guest counters should be unchanged);
  - the re-sampled observer lines don't drop below 300 samples.
  - *Superseded 2026-11-12:* "CPU-s to READY improves by less than 3%".

**C2. Native SPRG/SRR/MSR/SR moves** (ppc-jit.cpp case 339 at 8922 and case 467 at 8960; ~40 lines, plus a `PPCR_SPRG0` offset with a static_assert).
- **Saving:** at most 41.75M round trips × 22–35 ns = 3.5–5.5%. That is the figure after C1; done before C1 it would be about 6%.
- **Not the same as the bctr trials:** those removed only the bridge call and still exited to C. Here the block continues, so the whole round trip goes.
- **Guards:**
  - test-jit cases for SPR 272–275 and 26/27, including the case where the register being moved is held in the JIT's register cache;
  - `NS_JIT_VERIFY` with `NS_JIT_NO_CHAIN=1` and `NS_JIT_VERIFY_PC=00f00000:00f40000`;
  - a differential census: SPRG/SRR counts go to about 0 while rfi/sc/tw stay within 1%.
- **Falsified if** blocks don't fall by 35–42M, or CPU-s falls by less than 2%. *Both superseded
  2026-11-12 by the measured correction below; the CPU-s test also by the measurement policy.*
- **Measured correction (2026-11-12, n=1 pair).** SPRG0-3 cannot go native as designed: the
  default-on retry-tail reuse certificate keys NanoKernel blocks by exact length, on blocks ending
  at `mfsprg0` `00f15930` and `mtsprg3` `00f15938`, so SPRG moves stay bridged. The native set
  became SRR read and write, `mfmsr` and `mfsr`: 12.98M at most (B1 census). The pre-registered
  falsifier for that set was a block fall of 9.0M to 14.0M, carried by the ROM and RAM regions with
  the arena within ±1%. Measured on one ON/OFF pair of the same binary: blocks -12.36M (395.85M
  against 408.21M), jRAM -13.05M, jNK +1.02M (opposite sign), jARN -0.34M (-0.14%); both
  INSTALLED-TARGET-CHECK PASS, coherent, DSErr clean. So C2's measured saving is about 12.4M
  dispatches, not 35-42M. CPU-s (34.93 against 50.18) was load-confounded (load5 about 8.3-9.4
  against 9.5-15.7) and is not usable. Evidence:
  `/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-wp5-c2/runs.log`.

**C3. Trim the fixed residue** (~80 lines).
- **What changes:**
  - inline the fetch-class memo hit from ppc-execute.cpp ~8081 into a header;
  - fold the region counter, READY test and heartbeat mask into one test;
  - emit `emit_dispatch_trace` (ppc-jit.cpp:16617) only when its own diagnostic or the VM-payload observers are armed. Today it does a register flush and a C call at three arena 68k-dispatch PCs on the product path.
- **Saving:** 2–3.5% (ESTIMATED). Risk is low.

**C4 (conditional). Inline jump cache** for bclr and even-CTR bcctr, limited to ROM and arena targets with the same memory base (~400 lines).
- **Where it applies:** those regions have fixed translations and already chain, so the cache needs no XLATE key.
- **Safety rules:**
  - Before jumping, test the full spcflags word and the merged pending word, exactly as the dispatcher does. This keeps the rule that no interrupt is delivered inside the arena (D8).
  - Odd CTR/LR (Mixed Mode) goes to C.
  - Clear entries on revert or flush.
  - Disable it under `NS_ICOUNT=verify`, at chain-break targets, and when per-dispatch observers are armed.
- **Saving:** (N indirect exits) × about 20 ns. Start only if the histogram below shows at least 100M ROM/arena indirect exits.

**Package acceptance** (restated in counts 2026-11-12, per the
[#2927 measurement policy](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6825722870)):
- each change meets its pre-registered count prediction: C2, fewer dispatches in the RAM/NanoKernel
  region; C1 and C3, fewer host instructions retired per dispatch and a lower static hot-path
  instruction count, with guest counters unchanged;
- a package-level target in host instructions retired to READY, set from the first measured
  baseline;
- interrupt counts reported beside block counts; CPU-s and wall time recorded with load5 as
  indicative only;
- all boots INSTALLED-TARGET-CHECK PASS;
- golden, test-jit and `NS_JIT_VERIFY` clean;
- block counts move only as each mechanism predicts.

*Superseded 2026-11-12 (the original pre-registration):* median CPU-s to READY at least 8% lower,
n=5 per arm, alternating ABBA on the same medium clone, load5 below 3.

**Stop rule:**
- If C1 plus C2 together save less than 5% of host instructions retired to READY, stop WP5 and do
  not start C4. (*Originally* 5% *of CPU-s to READY; restated 2026-11-12.*)
- If any change shifts the jNK/jRAM/jARN mix or the rfi/sc/tw counts beyond noise, revert it.
  (*Narrowed 2026-11-13:* compare rfi/sc/tw within one boot mode after the speed adjustment in the
  [#2927 analysis](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6845492433); a
  residual beyond sibling spread still trips this rule. For [#2950](https://github.com/khawkins98/NewSheep/issues/2950) the SPRG term is UNDETERMINED
  until the pre-registered discriminator runs.)

### C4 design: inline jump cache, in four stages

Design of 2026-11-12. Every number here is DESIGNED or ESTIMATED unless marked MEASURED, and
stages 3 and 4 have not been built. **Status (2026-11-13):** stage 1 is merged
([#2952](https://github.com/khawkins98/NewSheep/pull/2952), `037c35e7c`) and so is C1
([#2951](https://github.com/khawkins98/NewSheep/pull/2951), `0adac8c59`). Stage 2 is open as
[#2966](https://github.com/khawkins98/NewSheep/pull/2966) (see the status block at the top of this
file). Stages 3 and 4 are designed, not implemented. Check the
[#2927](https://github.com/khawkins98/NewSheep/issues/2927) checklist for the live state.
The tracker supersedes this section where they differ (see "Observer word" below).

**No new table.** `g_direct_rom[]` and `g_direct_arena[]` in `ppc-jit.cpp` already map each ROM
and arena PC to its block-cache entry with no collisions. `jit_bc_insert` fills them,
`jit_bc_flush` clears them, and the dispatcher's `lookup_fast` reads them. The inline probe is
that same lookup done in generated code, so it needs no new key, fill call or invalidation hook.

**Why it differs from the failed attempts.** The two native-`bctr` trials removed only the bridge
call; every exit still went to the C dispatcher. A probe hit skips the whole round trip. PR [#470](https://github.com/khawkins98/NewSheep/issues/470)
learned two targets per site and missed 98.2% of the time at sites with many targets. The probe
has no per-site state and indexes by PC directly, so it has no conflict misses.

**Eligible exits** (MEASURED, H1 exit matrix): `bclr` arena to arena 198.17M, ROM to ROM 9.90M;
`bcctr` arena to arena 42.26M, ROM to ROM 9.61M, RAM to ROM 28.76M. Total 288.7M of about
398M dispatches. The design expects about a 98% hit rate (ESTIMATED), which would remove about
265-285M dispatches.

| Stage | What it removes from the hot path | Size (ESTIMATED) |
|---|---|---|
| 1. Not-taken conditional fall-through | A conditional `bcctr`/`bclr` that is not taken currently returns to C. It falls through to a chained successor instead, copying the existing `bc` pattern. The taken arm keeps the bridge, so Mixed Mode is unchanged. Covers the six `bgtctr cr1` + `bgelr cr2` arena sites, two more arena sites, and 2.95M `bclr_nottaken` exits. | ~60 lines |
| 2. Probe plus ROM targets | The C round trip for `bclr` ROM to ROM and for native even-CTR `bcctr` from ROM and RAM sources into ROM. | ~200 lines |
| 3. Arena targets | The round trip for arena `bclr` (the 68k handler dispatch) and taken `bcctr`. | ~40 lines |
| 4. Delete predictors | Removes the link-stack ROM-return predictor and the hardcoded branch-target fastpath for v02.27 PCs, which the cache subsumes. | about -150 lines |

**Pre-registered count predictions** (designed; no run has tested stages 2-4):

| Stage | Predicted change in `[READY-WORK]` blocks | Revert or stop if |
|---|---|---|
| 1 | -26M to -45M, with the arena region carrying at least 24.8M; rfi/sc/tw within 1% | arena blocks fall by less than 20M, any `_SysError` or DSErr, or arena EXT delivery counts change |
| 2 | ROM region -36M to -48M | the RAM-source exit is rejected in review: ship ROM to ROM only (about 19M) |
| 3 | Arena region -190M to -215M | guest counters move beyond what the mechanism predicts |
| 4 | Blocks and host instructions within +-0.5% | outside +-0.5%: keep the predictors |

Dispatches fall, not guest work: report "C dispatches" for what `[READY-WORK]` counts once the
cache is on, and keep guest work exact through the instruction counter (icount). Stage 1's own
count evidence is on [#2927](https://github.com/khawkins98/NewSheep/issues/2927) and in [#2952](https://github.com/khawkins98/NewSheep/issues/2952), not here.

**Probe shape** (designed). The target PC is in a register after the existing odd-bit test and
mask. The probe range-checks it, loads the table entry, requires a non-null `code` (null after a
range kill) and a non-null `chain_code` (null unless the block is complete), tests the pending
word, stores the PC and branches. A hit is about 16 instructions with 6 loads (ESTIMATED). A miss
takes a partial probe and then the usual epilogue. `emit_icount_exit` is charged once, before the
probe, so a miss is not charged twice.

**Invariants every stage must keep.**
- **Interrupt-poll bound (D8).** Before jumping, test the full spcflags word, as the dispatcher
  does. Any pending flag sends execution to C with PC set to the target, so interrupts are
  delivered at the same PCs as today and none is delivered inside the arena. ROM targets also get
  their own entry poll. Stage 1 removes the dispatcher boundary between `bgtctr cr1` and
  `bgelr cr2`, so delivery moves to the handler entry; that is already a delivery point, but the
  mix changes. It is the top risk (below).
- **Deferred-flush bound.** MSR, BAT, SR and SDR1 changes happen only through bridged
  instructions, which end the block in C, so a probe never runs between a translation change and
  the dispatcher's flush. Full flushes (`FlushCodeCache`, pool reset, XLATE arm, arena alias
  move) clear the tables, so every probe misses. A page or `icbi` range kill nulls `code`, so
  that target misses. Same-base only: arena to arena, ROM to ROM, RAM to ROM. RAM targets are
  keyed by frame and mode through `xlate_prepare`, so a PC-only probe would run another frame's
  code after a remap. ROM to arena is excluded because the memory-base load sits before
  `chain_code`.
- **Observer mask.** While any observer is armed, every probe misses and behaviour is today's.
  No probe is emitted under `NS_ICOUNT=verify`, `NS_JIT_NO_CHAIN`, `NS_JIT_VERIFY`, at a
  chain-break target, or when the `jip`, gap, passive or input-edge observers are armed. Probes
  are emitted only when `jit_compile_chaining_allowed()` holds, so the canonical lane, which
  never publishes, is unaffected. Odd CTR/LR (Mixed Mode) goes to C.
- **Kill switch.** `NS_JIT_JUMP_CACHE=0`, latched at init and decided at compile time. Catalogue
  it in the graduated-selector list, `machine_profile.cpp` and the env index when it is added.
  Stage 1 gets no switch.

**Observer word (a change from the design note).** The design asked C1 to place its mask word
right after spcflags so one 64-bit load covers both. The tracker records that the mask cannot sit
beside the spcflags word, so the probe needs two loads. Re-derive the probe cost with that.

**Cost of the round trip is still unmeasured.** The "about 1,270 instructions per dispatch"
figure is whole-process instructions divided by dispatches, not the cost of one round trip. Only
the observer part is measured (about 310 per dispatch, the C1 delta). The rest, R, is the largest
uncertainty. The design estimated R after C1 at 200-460 instructions, giving 12-30% against main
after C1 (ESTIMATED), and would be falsified by a measured R under about 90. The tracker reports a
first hint from stage 1's pairs of roughly 770-970 host instructions per eliminated dispatch
(ESTIMATED), above that range. The planned counted boot: after C1 lands, boot the C1 binary once
with `NS_JIT_NO_CHAIN=1` and the READY-INSN receipt, and compute R as the change in instructions
over the change in `[READY-WORK]` blocks against C1's acceptance boots.

**Risks, ranked.**
1. Interrupt timing in the arena (D8): measure arena delivery PCs, and pass or fail on
   DSErr and `_SysError`.
2. Skipped per-dispatch work: anything the dispatcher's fast edge does outside the attention word
   is skipped on a hit. Add a source test that lists the fast-edge statements.
3. RAM-source exits in stage 2 go against the existing comment that no edge into or out of such a
   block chains; the target-side argument needs explicit review.
4. Record-number shifts: arming an observer changes how a run splits into dispatches, so
   `NS_M18_INTERP_WINDOW` recipes keyed on record number will not line up between cache-on and
   cache-off boots.
5. Indirect-branch mispredicts do not show in instruction counts.

Do not add a hashed or 2-way tagged table, admit RAM targets or probe across bases, add per-site
target caches, lower `bctr` natively without the probe, keep both the predictor and the cache,
poll at arena block entries, or count the drop in dispatches as reduced guest work.
*Annotated 2026-11-19:* the "admit RAM targets" item is reopened as a separate, keyed design
under review: [RAM-target jump cache](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-19-RAM-TARGET-JUMP-CACHE.md). The text above is kept
as written.

### Stage 3b as built ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4, 2026-11-14)

The arena probe (`NS_JIT_JUMP_CACHE_ARENA`, default on) covers taken `bclr` from arena sources to
arena targets, the exact-`blr` shortcut included, and the BTB fast path is deleted. Measured on Mac
OS 9.2.2 / v02.28 / guest VM off / installed target, one binary, n=3 per arm, one `j2i` group
(8795-8800): C dispatches to READY 87.1-92.5M on against 279.6-283.0M with the arena probe off
(about 191M fewer); `jARN` 24.8-25.3M against 216-219M; arena hits 190.1-195.0M; host
instructions to READY 238.6-246.8G against 336.4-338.4G (about 28% fewer). The Ticks latch fires
at main's point (9.6-9.8M C dispatches), Ticks/s stays 60.15, and every boot passes with a clean
Shut Down. How each requirement of the section below was met, and the limits, are in the stage
3b PR. Two departures from the section below: UI-AUTH's exit snapshot and samples are served from
`check_spcflags` on the interrupt trigger (a host-raised request bit was built first and broke
early boot), and the arena probe is not emitted at the DR dispatch `bctr` (arena `bcctr` is stage
3c, below, which adds it).

### Stage 3c as built ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4, 2026-11-15)

The taken arm of an arena-source `bcctr` (branch always or condition only, CTR even) now runs the
3b arena probe (`emit_indirect_lookup_arena(..., bcctr = true)`, its own hit and miss words); odd
CTR and every miss run the existing interpreter bridge. Own switch `NS_JIT_JUMP_CACHE_ARENA_BCCTR`
(default on; `NS_JIT_JUMP_CACHE_ARENA=0` turns both arena probes off); receipt fields `bcctr_*` on
`[JIT-ILOOKUP-ARENA]`. The sites are the 68k emulator's opcode-table and handler `bctr` /
`bgectr cr2` (the "DR dispatch `bctr`" named in 3b's notes); they get the same mask and flags test.

Measured first on main `5dcc5a76a` (throwaway exit-kind census, one boot,
`lead-20261115-arena-bcctr/s0-census`): 11.69M of 89.9M C dispatches to READY were arena-to-arena
taken `bcctr`, all with even CTR, 75 sites, 863 targets. Then on one binary, installed target,
n=3 per arm, `j2i` 8794-8804, 3c on against `NS_JIT_JUMP_CACHE_ARENA_BCCTR=0` (the 3b probe on in
both): C dispatches to READY 75.96-77.08M against 87.22-87.93M (11.1M fewer); `jARN` 13.3-13.5M
against 24.8-25.2M; `bcctr_hits` 11.5-11.8M; host instructions to READY 231.2-232.4G against
237.8-243.3G (about 3.8% fewer). Latch point, Ticks/s, `sc` and the verdicts are unchanged.

**What is left after 3c (MEASURED, census on `5dcc5a76a` minus the 3c rows; millions of C
dispatches to READY, about 78M in all):**

| exit kind, source > destination | M | catchable by |
|---|---|---|
| taken `bclr` ROM > RAM (returns to RAM callers) | 29.8 | refused by this PC-keyed design: RAM targets are frame-keyed under XLATE; needs a keyed probe |
| taken `bclr` NK > NK (NanoKernel window, target not ROM) | 10.3 | refused by this design, same reason (the window is RAM); needs a keyed probe |
| taken `bclr` arena > arena, probe miss reason `mask` | 8.8 | the Ticks route-bit window before the latch fires; the probe works, the bit holds it off |
| `rfi` bridge (NK > ROM 2.6, NK > arena 1.7) | 4.5 | stays in C (exception return) |
| taken `bclr` RAM > RAM | 3.8 | refused by this design (RAM target); needs a keyed probe |
| `tw` trap bridge arena > NK | 2.9 | stays in C |
| unchained `bl` / `b` / other epilogues (mostly NK) | 6.6 | not indirect |
| `isync`, `sc`, `icbi`, `lsw/stsw`, `mtmsr`, `mtsr`, `mftb` and other bridges | 7.5 | stays in C |
| taken `bcctr` ROM/RAM > RAM | 1.4 | refused by this design (RAM target); needs a keyed probe |
| taken `bclr` ROM > arena | 1.3 | cross-base (ROM blocks load another memory base) |
| everything else (bc, poll bail, splits, XLATE slow exits) | 1.3 | not indirect |

Two thirds of what remains is taken `bclr` into RAM or the NK window. A PC-only probe cannot serve
those targets (the dispatcher picks a RAM block by frame and mode, not by PC), so this design
refuses them; they are not out of reach. The inline translation-key guard perf3 already emits
(`ppc-jit.cpp`, [#2871](https://github.com/khawkins98/NewSheep/issues/2871) perf3 "cross-page RAM chains with an inline translation-key guard") asks the dispatcher's frame/mode question
inline, so a keyed probe could serve them: that is a separate design. The single largest row the
PC-keyed jump cache could still remove is the route-bit window (about 9.1M with both arena probes):
the cost of the guest Ticks latch holding every arena probe off for the first ~9.6M C dispatches.

### Retired pre-latch Ticks guard ([#3024](https://github.com/khawkins98/NewSheep/issues/3024))

The [pre-latch draft](https://github.com/khawkins98/NewSheep/pull/3024) is retired
without merging. While the Ticks route bit was the sole observer bit, its guard
let ordinary ROM and arena jump-cache probes hit and sent the Ticks producer
entry to C. The normal clock handoff clears the route bit, after which both arms
use the same probe path. Processing more documents within one guest session
adds no savings from this guard.

The 2026-11-25 same-binary comparison used main `93cdbf25a` plus the diagnostic
guard, Mac OS 9.2.2 / v02.28 / Coherent Memory / guest VM off, and private
installed media. Two interleaved pairs on the journey-g1 disk saved about
9.59M C dispatches before the latch per boot. With exact guest counting
enabled, host instructions to Finder fell 3.27% and 3.09%, and elapsed time to
Finder was 18.1 s in both controls and 18.1 s and 17.9 s with the guard.
All four installed-target verdicts passed with authentic shutdown and clean
DSErr transitions `0000 → ffff → 0000`. Both treatment boots executed more
guest instructions and took more syscalls and program exceptions before the
same latch event. This hit the registered stop rule before the planned
uninstrumented performance comparison. Its cause remains open.

One ordinary Photoshop 7.0.1 pair on private copies of
`photoshop701-clean-benchmark-v2.dsk` saved about 9.37M C dispatches before the
latch. Both boots handed off the clock and completed TIFF open, Unsharp Mask,
discard, UI quit and authentic shutdown (guest exit 0, no timeout). The
captured document region matched between arms before and after the filter.
Both runner verdicts were INCONCLUSIVE because independent pixel fidelity
remains unmeasured under [#3081](https://github.com/khawkins98/NewSheep/issues/3081).
This pair was a functional check.

The bounded boot saving does not justify carrying another special case in
probe generation and clock ownership. Do not repeat this guard experiment.
A future dispatch proposal should identify a recurring post-handoff cost in
a representative guest workload, preserve observer and interrupt behavior,
and show a repeatable reduction in host work through the same guest milestone.
Raw boot and Photoshop records are retained on the measurement host under
`/Users/Shared/macemu/dumps/i3024-admission.OtdNuN1E/`, including
`RESULT.md` and `photoshop.fdQkFZIR/verified.json`.

### What stage 3b inherits from step 3a (the guest Ticks latch)

Step 3a ([#2995](https://github.com/khawkins98/NewSheep/pull/2995) and its follow-up) holds the
dispatch observe mask bit `NS_DOBS_GUEST_TICKS` until the guest Ticks producer latch fires, so a
probe hit cannot hide the producer from it. Measured on 9.2.2/v02.28 installed target: the latch
fires after about 9.6-9.8M C dispatches (4-5 s) at `bpc=680a95c0`. Its cost, by probe: 75,480
misses with reason `mask` in the ROM probe (`[JIT-ILOOKUP] miss_mask`, measured before 3b, when
that was the only probe). Since stages 3b and 3c the arena probes miss on the same bit too, and that
is the larger cost: about 9.1M C dispatches to READY, arena bclr `miss_mask` 8.8-9.0M plus arena
bcctr `bcctr_miss_mask` 0.3M (each a probe that found its target and went to C only because the
bit was held; n=3+3 per arm in the 3b and 3c PRs, the same figure in both). It is not a
regression: before 3b those entries were ordinary C dispatches anyway. Stage 3b must keep that
true:

- The arena probe loads the full 64-bit mask word at run time (through
  `ns_dispatch_observe_mask_addr()`, never a compile-time copy) and falls back to C on any
  non-zero value, before its `BR`, at EVERY arena site, including the DR dispatch `bctr`.
- The C fallback reaches `ns_progress_hwm_record` with `r24` as it was at the probe (the latch keys
  on `r24 == producer`); a fallback that reloads or advances `r24` first breaks the handoff.
- Delete the BTB fast path (`ppc-jit.cpp`, arena `bclr` 68067f80 to two hardcoded handlers) in the
  same PR: it chains past the mask and would pre-empt the probe at that site with no flags test.
  (On v02.28 today it emits 3 sites and 0 target arms and never hits, per the 3a review.)
  Done in 3b: counted before deletion, 3 sites, 0 target arms, 0 hits on v02.28 and on the 9.2.1
  `heavy-finder` lane; OldWorld never compiles an arena block (`jARN=0`).
- Repeat `guest-clock-latch-fixture.inc`'s stream, control and chain cases with arena targets
  (`s_test_skip_poll_lo/hi` arena-like range), and keep its bound case.
- The route bound changes meaning under 3b. While the bit is held, masked probes miss, arena
  entries return to C and the C-dispatch count runs at today's rate, so the bound is reached at
  about today's point. Once the bit is given up at the bound (100M C dispatches), arena entries
  become hits and the latch is effectively DEAD: Ticks stay host-owned for the rest of the run
  and `[GUEST-CLOCK] WARN latch-unfired` is the only sign. Before 3b, giving the bit up matches
  main before step 3a; under 3b it does not. 3b must re-measure the latch point (`c_dispatches`
  at `producer-reached`) on every arm it boots and re-justify the 100M bound.
- Boot receipt: `[GUEST-CLOCK] producer-reached ... route_bit=released` printed, `[JIT-ILOOKUP]
  miss_mask` greater than 0, no `[GUEST-CLOCK] WARN latch-unfired`, and `OWNER=guest` at the same
  TRACE sample as main.
- UI-AUTH (from the arena-dispatch audit, `lead-20261114-arena-dispatch-audit/AUDIT.md`): the
  installed-target gate arms `NS_UI_AUTH=1` and its exit snapshot is taken only inside
  `ns_ui_auth_observe`, which runs per arena C dispatch. 3b must make that exit snapshot
  independent of arena C dispatches, and must NOT put UI-AUTH behind the mask: that would turn
  the probe off in the very gate that certifies the product.

## 5. Do not do

- Native bctr/bclr without linking. Two trials already failed, and the data puts the ceiling at about 2%.
- First-N target caches per site (PR [#470](https://github.com/khawkins98/NewSheep/issues/470)).
- Global register pinning.
- A jump cache for RAM targets keyed by XLATE.
  *Annotated 2026-11-19:* reopened as a design for review, keyed by the dispatcher's own
  fetch-class memo and block key, not by PC alone; see
  [RAM-target jump cache](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-19-RAM-TARGET-JUMP-CACHE.md), section 3, for which parts of this
  concern it answers and which remain.
- Native rfi/sc/tw/mtmsr/mtsr/DEC/mftb.
- Removing the no-delivery-in-arena rule for performance; that belongs to WP4.
- Compile-speed work (0.5%).
- Counting a cheaper `NS_UI_AUTH` as a product win; it only runs under the harness.

## Reporting rule for every boot quoted in a PR

Owned by [Accepting performance work](../dev/HOW-WE-WORK.md#accepting-performance-work): two verdicts
and the DSErr line, and count comparisons within one `j2i` mode. It applies to every WP5 PR.

## Cheap measurements before coding

1. **Exit-kind histogram, the decisive one.** A default-off counter of about 40 lines in the dispatcher.
   - It classifies each dispatch by the previous block's last opcode (start + 4·(n−1)), by whether pc equals the start (poll bail-out), and by region.
   - Kinds: bclr, bcctr, the bridged system classes, unchained direct branches, cap or fall-through, XLATE slow exit, Mixed Mode.
   - One boot. It decides C4 and checks C2's count.
2. **A throwaway build** with the observer block compiled out, run as 2 ABBA pairs. This falsifies or confirms C1's roughly 10% before it is polished.

Side findings outside WP5:
- `vclk_dec_arm` costs about 17 µs per DEC write: 123 samples for 15K writes, about 0.8% of CPU.
- NanoKernel block `00f26068` has 544 samples at host offset +0x1d4.
- `ns_progress_hwm_record` does a hash probe on every dispatch with the default build.

## What comes next

First, review and land the RAM-to-ROM lift (open PR above). Then
C4 stage 3. After them come stages 1-3 of WP3, the interrupt, exception
and kernel-page unification: [CPU contract unification](2026-11-13-CPU-CONTRACT-UNIFICATION.md).
No WP3 implementation has started.

## Critical files for implementation
- <workspaces>/epicycle-measure/SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp
- <workspaces>/epicycle-measure/SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp
- <workspaces>/epicycle-measure/SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp
- /Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-exit-cost/B1-census-sample/sample.txt
- /Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-exit-cost/B1-census-sample/boot.log
