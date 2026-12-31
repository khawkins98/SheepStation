# Optimization status for release review

**1.0 recommendation, reviewed 2026-12-30 (`449576187`).** For `v1.0.0-rc.5` (in preparation, zero benchmark sweeps), all three remaining opt-in switches stay off and zero JIT or Metal opt-in defaults changed since `45fe11a0f`. Keep the three remaining opt-in switches off
(`NS_XLATE_CROSS_PAGE_CCMP`, `NS_M18_RAGE128PS_3D_ASYNC`, and
`NS_M18_RAGE128PS_3D_ASYNC_CHAIN`). After 2026-12-26, `NS_JIT_CHAIN_VENEER` (`#300`),
`NS_SHEEPSTATION_DISPLAY_ACCEL_16BIT` (`#313`), and (within opt-in Hosted OpenGL Preview)
`NS_OPENGL_SPIKE_CVA` (`#248`) shipped as **Default** with rollback switches; the opt-in count remains 3.
In Round 3B (`perf/jit-round3b`, `fbfd4f2c8` / binary
`7b542322`), `NS_JIT_SAME_PAGE_EBB` (Track 3.3, `K=4`) moved to **Default** (with `=0` rollback).
Earlier in Round 3A (`perf/jit-round3a`, `3b1f73b6` / binary `3164f19a`, landed at `0e624980b`),
`NS_JIT_XLATE_STRADDLE` (Track 3.4) and `NS_JIT_SELF_LOOP_SINK_CR_MEM` (Track 3.2) moved to
**Default** (with `=0` rollback), while `NS_JIT_PIN_R1_R2` (Track 3.1) was removed after
regressing `ri_instructions` in `18/18` A/B runs even with zero `jcc` bloat (retaining the 2
non-pinning soundness fixes). Earlier in Round 2 (`perf/jit-round2`, `b1daca9ec` / binary
`7b03bd5e`; quiet-host A/B measured on prior `bb2fae126a` / `86fae0c5`),
`NS_JIT_SELF_LOOP_SEGMENTED`, `NS_JIT_SIGNED_UPDATE_DIRECT`, and `NS_JIT_REV_CANCEL` moved to
**Default** (with `=0` rollback). Of the three tracked off-by-default switches, two are
experimental and one is parked. Ordered Metal chaining still has a switch, so it counts once.

This register covers the AArch64 JIT and Rage128Ps Metal experiments reviewed for
Mac OS 9.2.2 on Apple silicon. It excludes diagnostics, compatibility settings and
switches that only turn off existing optimizations. The [diagnostic index](../../SheepShaver/docs/DIAGNOSTIC-INDEX.md)
covers the wider set of controls. [Published benchmarks](../BENCHMARKS.md) have a separate scope.

## Opt-in decisions

All rows below were assessed on **2026-12-25** (Metal rows unchanged since 2026-12-20) and confirmed still off on **2026-12-30** (`449576187`; unchanged since `45fe11a0f`).
Use one switch at a time unless testing an interaction. For each of these three switches,
unset it and restart to restore the current default.

| Optimization and source | State and default | Best evidence | What would change the decision |
|---|---|---|---|
| Combined translated link checks [#150](https://github.com/khawkins98/SheepStation/pull/150) | **Experimental**, off. `NS_XLATE_CROSS_PAGE_CCMP=1` | `VERIFIED` (2026-12-25, `9.2.2 x v02.28 x Coherent Memory x VM-on`): Phase 1 scout measured **0.286%** (Photoshop 7.0.1, `99.232%` pass) and **0.392%** (Cold Boot, `99.552%` pass) early key-mismatch rates vs `20.0%` break-even. Uninstrumented `n=2` Photoshop lifecycle A/B gave `-0.74%` mean `ri_instructions` (`-1.28%`, `-0.20%`), but exact counter conservation puts net savings at `+63.9M` insns (`0.0086%` of `740B` total), inside the noise floor. Stale `instruments.yaml` anchor fixed (`ppc-jit-mem.cpp:ns_xl_cross_ccmp_enabled`). | Reopen only if an active VM workload demonstrates material (>0.5% repeatable) host work reduction beyond `~458 KB` static code shrink; keep stale-translation and relink tests passing (`run-xl-cross-chain.py` 80/80 PASS). |
| Asynchronous Metal submission [archive PR #894](https://github.com/khawkins98/NewSheep/pull/894) | **Experimental**, off. `NS_M18_RAGE128PS_3D_ASYNC=1` | No qualified gain for async alone. Earlier identical-setting trials failed pacing or load-balance checks. No CPU-work reduction established. | Requires the combined queue on a supported renderer. With chaining off, first establish repeatable pacing, then compare CPU work and viewport updates with every batch retired, no fallback and matching output. |
| Ordered Metal chaining [archive PR #955](https://github.com/khawkins98/NewSheep/pull/955) | **Parked**, off. `NS_M18_RAGE128PS_3D_ASYNC_CHAIN=1` also requires async submission. | Deus Ex median updates per second fell 3.97% in the August 2026 comparison. Pair directions varied. No CPU-work reduction established. | Reopen only if submission stalls are measured again. Hold async on, check ordered replay and complete queue drainage, then require a reproducible net benefit. |

The CPU percentages describe different programs and cannot be added. For the JIT
comparisons, record the effective reuse setting and pool size alongside the fast-path
verdict. `NS_JIT_DUMP_ARM64` disables reuse and changes the default block pool from
524,288 to 131,072 entries. Inspect emitted code in separate runs. For Metal, use the
[async and chain A/A and A/B procedures](../../SheepShaver/e2e/README.md).

## Previous decisions

These examples keep historical experiments out of the opt-in count. Last checked
2026-12-30 (`449576187`; unchanged since `45fe11a0f`, zero new benchmark sweeps for RC5). A default still requires eligible guest code or hardware.

| Optimization | State and control | Reason to retain or revisit |
|---|---|---|
| SheepStation Display 16-bit QuickDraw acceleration ([#313](https://github.com/khawkins98/SheepStation/pull/313), `31fbfb1c1`) | **Default**, `NS_SHEEPSTATION_DISPLAY_ACCEL_16BIT` (`0`/`off`/`false`/`no` rolls back) | `VERIFIED` correctness 2026-12-29 (`9.2.2 x v02.28 x SheepStation Display`, `QdAccelProbe` 16-bit and 32-bit pixel digests match unaccelerated display at `640x480` and `1024x768`, VM on/off, live resize, Restart; `tools/gates.sh task` `8/8 PASS` at `10c1ec02e`, `test-jit` `1520/1520`). Accelerates opaque solid `FillRect` and same-depth `srcCopy` `BitBlt` in Thousands (`16-bit`). Unqualified alternating runs lifted Speedometer 16-bit QD `+47%..+65%`; quiet-host timing rerun remains `UNMEASURED`. |
| Midpoint far-link JIT veneers ([#300](https://github.com/khawkins98/SheepStation/pull/300), `73e0f00cc`) | **Default**, `NS_JIT_CHAIN_VENEER` (`=0` rolls back) | Links compiled PowerPC blocks more than 128 MiB apart through an immutable midpoint `B` slot pool instead of returning to the C dispatcher. Raised Speedometer ATI 16-bit `+12.7%` (`213.2 -> 240.4`) and 8-bit `+14.6%` (`93.0 -> 106.5`); covered by `run-chain-veneer.py` and `test_jit_chain_site_safety.py`. |
| Hosted OpenGL Preview compiled vertex arrays ([#248](https://github.com/khawkins98/SheepStation/pull/248), `612abaca7`) | **Default** inside opt-in preview, `NS_OPENGL_SPIKE_CVA` (`=0` rolls back) | Default on only when the user opts into Hosted OpenGL Preview (Hosted OpenGL Preview itself stays off by default). Batches compiled vertex array geometry and caches page translations per draw for titles such as Quake III Arena. |
| Round 3B AArch64 JIT optimization (`perf/jit-round3b`, `fbfd4f2c8` / `7b542322`) | **Default**, `NS_JIT_SAME_PAGE_EBB` (`K=4`, `=0` rolls back) | `VERIFIED` 2026-12-26 (`tools/gates.sh task-observer` `15/15 PASS` via `/tmp/gates.yY69C0/invocation.json`, standalone plain `make test-jit` `1512/1512` `score=100`, `74/74` codegen goldens, `13/13` `run-r1-r2-switches.py`, `run-same-page-ebb.py` `selftest-ebb-default/on/off/icount-verify` + `13/13` batch `ICOUNT=1`, `run-installer-psn-fix.py` 4 modes, `run-scalar-fp-native.py` `failures=0`, `1037/1037` `run-xlate-fast-hit.py`, `107/107` `run-ea-wrap.py`, `test_jit_blr_fp_cache.py` `9/9`, `check_claim_references.py`, `env_inventory.py`, `check_doc_links.py`). `NS_JIT_SAME_PAGE_EBB` extends non-self-loop blocks across up to `K=4` condition-only non-linking `bc` ops within one 4 KiB page via one stateless pre-scan helper `jit_collect_same_page_ebb_trace()`, fusing 3-way compares (`s_live_nzcv_code_ptr`), stopping before compiled blocks, self-loop heads, and active compile-entry signature anchors (`installer_psn_fix`, `fastappletalk`, `jit_target_words`, `jit_pointer_chase`), and emitting deferred cold `EbbColdExit` tails after `TBZ imm14`-bounded tails. In a `16/16` PASS `C,T,C,T` sweep (`9.2.2 x v02.28 x Coherent Memory x VM-on`, `--native-nvram on`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, bit-exact Photoshop `dst_sha` and CINEBENCH `castle_crop_sha256`, `load5=3.86..5.01` `ACCEPTED-HIGH/INVADED` except MacBench 5 Run 1 pre `3.98 PASS`), Cold Boot `ready_ri_instructions` fell `-2.94%` (`ready_wall_s -7.93%`), CINEBENCH `render_ri_instructions` fell `-4.12%` (`CB-CPU +1.53%`, `326.0 -> 331.0`), MacBench 5 scored `+2.26%` Processor / `+1.77%` Graphics / `+2.00%` CD-ROM / `-0.51%` Disk (`suite_ri_instructions -2.14%`), and Photoshop `pre_shutdown_ri_instructions` changed `-0.02%` (`filter_s +1.82%`, zero extra flushes); `jcc_peak` stayed `144.67-177.03 MB` (`+8.09%..+9.26%`) on non-flushing runs and `255.50 MB` (`1 forced / 0 full`) on Photoshop (keep `EBB_SIDE_EXIT_MAX <= 4` until Photoshop code-cache footprint is trimmed). See [DOOM-CPU-JIT-OPTIMIZATIONS.md](DOOM-CPU-JIT-OPTIMIZATIONS.md#round-3b-follow-up-2026-12-26-fbfd4f2c8--7b542322). |
| Round 3A AArch64 JIT optimizations (`perf/jit-round3a`, `3b1f73b6` / `3164f19a`) | **Default**, `NS_JIT_XLATE_STRADDLE`, `NS_JIT_SELF_LOOP_SINK_CR_MEM` (`=0` rolls each back) | `VERIFIED` 2026-12-25 (`tools/gates.sh task-observer` `15/15 PASS` via `/tmp/gates.iYhA11/invocation.json`, plain `make test-jit` `1512/1512` `score=100`, `74/74` codegen goldens, `12/12` `run-r1-r2-switches.py`, `run-xlate-stwcx.py` 4 arms x 11 cases + 13 straddle cases, `run-self-loop-persist.py` 102/102 + 3 RED mutants, `run-rev-cancel.py` incl. `rev-cancel-split`, `test_xlate_multi_straddle`, `test_jit_blr_fp_cache.py` `9/9`, `check_claim_references.py`, `env_inventory.py`, `check_doc_links.py`). `NS_JIT_XLATE_STRADDLE` routes 2-page-straddling `lmw`/`stmw` through `ns_xlate_multi_straddle_stub`/`_c`, eliminating `straddle_ram_wide` `189,608 -> 0 (-100.00%)` on CINEBENCH 2003 (`NS_JIT_EXIT_CENSUS=1`). `NS_JIT_SELF_LOOP_SINK_CR_MEM` unlocks CR sinking on XLATE `mem_before_cr` self-loops via `0x50000000` `NZCV` sentinel + cold slow-exit CR materialization (`40.05M` CB / `11.63M` PS / `215k` Cold Boot / `15.7M-50.8M` MB5 hits; the pre-header `s_sl_sink_cr_mem_exec` counter is now opt-in via `=trace` / `=2` for zero default hot-path overhead). In an `18/18` PASS `C,T,C,T` sweep (`9.2.2 x v02.28 x Coherent Memory x VM-on`, `--native-nvram on`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, bit-exact Photoshop `dst_sha` and CINEBENCH `castle_crop_sha256`), Cold Boot `ready_ri_instructions` fell `-1.76%` (`-4.19B`) and CINEBENCH `render_ri_instructions` fell `-7.07%` (`-159.94B`). **Host-load caveat:** all 18 runs ran under external host load (`load5` `9.66-80.40`, `LOADGATE=ACCEPTED-HIGH/INVADED`), so quiet-host wall times, `CB-CPU`, and MacBench 5 scores are `UNMEASURED`. Also kept 2 non-pinning Wave 2A soundness fixes (`emit_flush_rc_pending` in-place `REV` + 2 split sites; `lmw` `!multi_try` RA-eviction fix); see [DOOM-CPU-JIT-OPTIMIZATIONS.md](DOOM-CPU-JIT-OPTIMIZATIONS.md#round-3a-follow-up-2026-12-25-3b1f73b6--3164f19a). |
| Round 2 AArch64 JIT optimizations & promotions (`perf/jit-round2`, `b1daca9ec` / `7b03bd5e`) | **Default**, `NS_JIT_SELF_LOOP_SEGMENTED`, `NS_JIT_SIGNED_UPDATE_DIRECT`, `NS_JIT_REV_CANCEL` (`=0` rolls each back) | `VERIFIED` 2026-12-25 (`tools/gates.sh task-observer` 15/15 PASS via `/tmp/gates.t9qvST/invocation.json`, plain `make test-jit` `1512/1512`, `run-r1-r2-switches.py` 11/11 switch toggles, `check_claim_references.py`, `env_inventory.py`). Promoted `NS_JIT_SELF_LOOP_SEGMENTED` (`-40.70%` `seg-pure-14gpr`, `-35.76%` `seg-mem-12gpr` `ri_instructions`, `segmented-poll iter=5/6` interrupt recovery PASS, Photoshop Unsharp Mask VM-on bit-exact `dst_sha`), promoted `NS_JIT_SIGNED_UPDATE_DIRECT` (`-2.53%` `ri_instructions` on 8M `lhau`+`lhaux`, `107/107` `run-ea-wrap.py`, Photoshop VM-on bit-exact `dst_sha`), and added `NS_JIT_REV_CANCEL` (scalar dead-`rT` `lwz/lwzu + stw/stwu` `REV` cancellation + `XlColdEntry` slow-exit swap + `k_def` load DSI `0xffu` reload/`REV`/`STR` fixup + live-route/`cold_flush=0`/fail-closed `compile_one` guards; `-6.14%` to `-6.18%` / `31.96-32.15 insns/iter` on 2M copy loop, `drop_slow_rev` mutant RED 9/9, `run-xlate-stwcx.py` 4 arms x 11 cases + `rev_cancel_dsi_*` PASS). Also fixed `NS_JIT_EXIT_CENSUS=1` `TBZ imm14` overflow (`!jit_exit_census_armed()` in `xl_cold_entry_max_bytes()`) and closed Track C (`#179`, all 9 `mulli` shapes + `divwo`/`addmeo`/`subfzeo`). Quiet-host `9.2.2 x v02.28 x Coherent Memory x VM-on` `n=2` `C,T,C,T` A/B on prior binary `86fae0c5` (`bb2fae126a`, before the zero-hot-path cold-exit/live-route safety fix in `b1daca9ec`; `12/12` `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE`, `load5=1.94..2.90`): Cold Boot `-0.76%` (`-2.20B`), Photoshop 7.0.1 Unsharp Mask `-0.43%` (`-5.40B`, `-2.80%` launch, bit-exact `dst_sha`), CINEBENCH 2003 `-0.49%` render (`-10.25B`) / `-0.50%` total (`-12.62B`, bit-exact `castle_crop_sha256`). MacBench 5 (`MacBench5.toast` staged at `/Users/Shared/macemu/MacBench5.toast`, `sha256=b1bcb5f0...`) and Speedometer `v02.28` VM-on remain `UNMEASURED`; see [DOOM-CPU-JIT-OPTIMIZATIONS.md](DOOM-CPU-JIT-OPTIMIZATIONS.md). |
| High-VA translated decode-cache handoff [#153](https://github.com/khawkins98/SheepStation/pull/153) | **Default**, `NS_JIT_XLATE_HIGH_VA_HANDOFF` | Reviewed 2026-12-20. Hands VM-on CFM code mapped above `RAMSize` (`< NS_XL_RAM_PC_LIMIT`, `0x50000000`) from `skip_jit` back to `pdi_execute` after `SheepMem` thunk returns with deferred decode-cache gating (zero extra C-TLB walks or duplicate `block_info` allocations). Interleaved `n=2` VM-on checks (`ROM v02.28`) cut `SimpleText` lifecycle `dcache{ir1_hits}` by 53.8% (`63,577` to `29,372.5`) and `ir1_blocks_decoded` by 82.7% (`4,736` to `818.5`); paired with SheepStation Display Hosted OpenGL, `Quake III demo001` (`640x480x32`, VM on) rose from `31.25` to `139.9` FPS while cutting `ir1_hits` by 88.4% (`374.5M` to `43.5M`), `tlb{hits_rw}` by 90.7% (`1.153B` to `106.9M`), and `ir1_blocks_decoded` by 97.7% (`28,076` to `635.5`). Scoped strictly to armed XLATE; keep `=0` rollback and `jit-test/run-xl-high-va-handoff.py` green. |
| Round 1 Doom-inspired JIT instruction-count opts [#167](https://github.com/khawkins98/SheepStation/pull/167) | **Default**, `NS_JIT_SEQ_SPAN_EXT`, `NS_JIT_SELF_LOOP_SINK_CR`, `NS_JIT_FUSE_IMM32`, `NS_JIT_IMM32_LO0_OPT`, `NS_JIT_ARENA_LIVE_NZCV`, `NS_JIT_LOAD_DIRECT_DEST`, `NS_JIT_MULLI_STRENGTH` (`=0` rolls each back) | Reviewed 2026-12-22. Extended XLATE coalescing (`-49.3%` to `-67.2%` DR=1 RMW/update loops; `+19.5%` probes saved in 9.2.2 VM-on Photoshop lifecycle), self-loop CR write sinking (`-9` insns/iter; `sink_cr=77`), `lis+ori`/`lis+addi` fusion (`-32.5%`), 1-insn `imm32` `lo16==0`, arena live-NZCV `bclr`/`bcctr`, direct-dest integer loads (`lhau`/`lhaux` stays owned by `NS_JIT_SIGNED_UPDATE_DIRECT`), and `mulli` strength reduction. Speedometer 4.02 Benchmark Mix rose `+3.1%` to `+12.9%` conservative floor (`+7.4%` Benchmark Average); see [DOOM-CPU-JIT-OPTIMIZATIONS.md](DOOM-CPU-JIT-OPTIMIZATIONS.md). |
| Persistent diamond loops [#94](https://github.com/khawkins98/SheepStation/pull/94) | **Default**, `NS_JIT_SELF_LOOP_DIAMOND` | Already retains values for loops that fit. Segmentation above addresses wider loops. |
| Leaf translation fast-fill [#49](https://github.com/khawkins98/SheepStation/pull/49) | **Default**, `NS_JIT_XLATE_LEAF_FASTFILL` | Handles eligible translations without the general slow path. Distinguish device bounds and page crossings from actual capacity misses. |
| Paired time-base reads [#115](https://github.com/khawkins98/SheepStation/pull/115) | **Default**, `NS_JIT_MFTB_PAIR` | Shares work across eligible reads. Preserve clock and interrupt behavior when revisiting. |
| Combined Metal queue [archive PR #894](https://github.com/khawkins98/NewSheep/pull/894) | **Default** on eligible Metal configurations, `NS_M18_RAGE128PS_3D_DEFER` | Median viewport updates rose from 4.25 to 5.84 per second in the original comparison. Async submission was a separate treatment. |

**Parked or dropped without a current switch.**
- **Round 3A dropped (`VERIFIED`, 2026-12-25):**
  - *Non-arena `r1`/`r2` register pinning (`NS_JIT_PIN_R1_R2`, Track 3.1):* Removed in `9f4e5dce` after an `18/18` PASS interleaved `C,T,C,T` sweep on `8adf98e50` (`7d21983d`) proved that even with `0 B` `jcc` bloat (`e618a0927` 2-word stub pre-entries: `jcc_peak` `-1.18%..-1.28%`, `cold_bps` `-0.28%..-0.39%`, `jRAM=24M` flushes `32 -> 31`), `NS_JIT_PIN_R1_R2=1` regressed `ri_instructions` on Cold Boot (`+5.01%` median, `+0.68%` C1 vs T2), Photoshop (`+3.68%` median, `+1.66%..+1.98%` vs C3), and CINEBENCH `24M` (`+1.09%` render / `+1.57%` total) with no compute-score win on CINEBENCH `256M` or MacBench 5. The 2 non-pinning Wave 2A soundness fixes discovered during the investigation (`emit_flush_rc_pending` in-place `REV` + 2 split sites; `lmw` `!multi_try` RA-eviction fix) were retained. See [DOOM-CPU-JIT-OPTIMIZATIONS.md](DOOM-CPU-JIT-OPTIMIZATIONS.md#track-31-ns_jit_pin_r1_r2-negative-evidence--removal-verified).
- **Round 2 parked (`VERIFIED`, 2026-12-25):**
  - *Unlock `NS_JIT_SELF_LOOP_SINK_CR` on XLATE memory loops (Track B1):* `147.0M` CINEBENCH iters (`21.6%` SL) and `18.4M` Photoshop iters (`45.1%` SL) were refused solely by `mem_side_exit`, `98.0%` (CB) / `87.1%` (PS) in `mem_before_cr` with an iter-0 `NZCV` hazard. **Solved and shipped in Round 3A** via `NS_JIT_SELF_LOOP_SINK_CR_MEM` (`0x50000000` `NZCV` sentinel + cold slow-exit CR materialization).
  - *Superblock / Trace compilation (Track B4b):* `23.54B` non-loop conditional `bc` sites in CINEBENCH 2003; parked for Round 3+ due to `icbi` partial invalidation, `TBZ` reach, and multi-PC snapshot complexity. **Solved and shipped in Round 3B** for same-page non-loop EBBs (`K=4`) via `NS_JIT_SAME_PAGE_EBB`.
- **Round 2 dropped (`VERIFIED`, 2026-12-25):**
  - *16.16 `FixMul` quad fusion (Track B4a):* `0` matched `mulhw+mullw+srwi+rlwimi` quads across Cold Boot, Photoshop 7.0.1, and CINEBENCH 2003.
  - *64-bit `LDR X`/`STR X` copy pairing (Track B3 subset):* only `2.08M` contiguous pairs in CINEBENCH 2003, `1.43M` in Photoshop 7.0.1, and `526k` in Cold Boot (scalar dead-`rT` `NS_JIT_REV_CANCEL` shipped instead).
- **Earlier #150 parked notes:** The [#150 audit](https://github.com/khawkins98/SheepStation/pull/150)
found more retired instructions with one-register forwarding in all four paired
Sieve comparisons. Reopen with a simpler entry design. The larger translation table
regressed Photoshop CPU time and MacBench graphics. Reopen with evidence of capacity
pressure. Revisit rare floating-point and vector operations only when an application
frequently takes those interpreter exits. See [#36](https://github.com/khawkins98/SheepStation/issues/36)
for the costs of direct 68k compilation, host-page mapping and trace cloning.

## Repeated JIT exits

[PR #152](https://github.com/khawkins98/SheepStation/pull/152) reviewed the AArch64 interpreter
exits on 2026-12-20. The question was whether a cached block keeps testing an assumption
that the guest repeatedly violates. A high count alone cannot identify such a block.
Check what happens on the next visit to the same instruction.

| Path | Decision and evidence |
|---|---|
| Scalar floating point, FPSCR NI | **Adapt.** When the guest requests non-IEEE arithmetic, compile the general native path. For a block first compiled in IEEE mode, keep the runtime guard. A second miss at the same address retires the block and prevents immediate reuse of the failed specialization. The next compile can use the general path even if the mode has switched back. |
| AltiVec arithmetic, VSCR NJ and FPSCR rounding | **Keep.** Already checks both settings before specializing. A runtime mismatch retires the specialization on the first miss. The AltiVec parity fixture exercises the mode change and checks for one retirement. |
| FP and vector availability | **Keep.** The guest can turn a unit off between calls. It must still get its unavailable exception. The cached-block fixture exercises both units, including handler return and retry. A loop entry may also exit before reaching a gated instruction. Separate that case before attributing costs to exceptions. |
| Address translation and device access | **Measure by reason.** A leaf lookup can fall back to the full translator and still execute natively. Count interpreter exits separately. The [#150 review](https://github.com/khawkins98/SheepStation/pull/150) found graphics address bounds and second-page checks dominating different workloads. Neither justifies removing the check. |
| Indirect branches, returns and chained blocks | **Keep.** A missed return prediction can try an indirect lookup. A rejected chain can return to dispatch. Neither necessarily runs the interpreter. Preserve target, mapping and interrupt checks. Treat an odd count-register target in the 68k arena separately from a cache miss. |
| VM, canonical compiler and unsupported instructions | **Keep separate.** A forced memory exit, an intentional block terminator and a missing native implementation require different fixes. Break down the broad unhandled category by instruction and site before choosing a new lowering. |
| Code reuse after invalidation | **Retain normal reuse.** The scalar change forgets the retired translation's matching reuse record. Other code remains eligible under the usual checks. The reuse fixture covers disabled, shadow and enabled modes. |

The scalar history uses 1,024 tagged slots (4 KiB). Collisions and code cache resets
can lose history. A reused address can inherit a preference for general code. Neither
case permits skipping a correctness check. Use `NS_JIT_SCALAR_FP_NAN_ONLY=0` for a
general-path comparison. This is an existing rollback switch, so the opt-in count is unchanged.

### What the counters showed

**VERIFIED, v02.28, VM on, Mac OS 9.2.2, private installed benchmark disk clones.**
Each row is one diagnostic run. The two suite windows include launch and shutdown,
so compare causes within a row. These are counts of calls into the single-instruction
interpreter, not scores or total guest instructions.

| Window | All calls | Scalar NI | Vector mode | Translation | Unit unavailable |
|---|---:|---:|---:|---:|---:|
| iMovie export, compile hint alone | 7,164,432 | 1,137,961 | 0 | 19,672 | 429,406 |
| iMovie export, adaptive | 6,030,259 | 39 | 0 | 18,369 | 439,569 |
| iTunes encode, adaptive | 466,387 | 0 | 0 | 2,169 | 4,674 |
| Speedometer, ready to exit | 9,675,974 | 0 | 0 | 47,382 | 53,128 |
| MacBench, ready to exit | 31,831,810 | 0 | 0 | 2,259,052 | 470,270 |

The selected columns omit unhandled instructions and odd branch targets. Forced VM,
canonical and unknown causes each counted zero in these windows. A second iMovie
comparison recorded 1,137,326 versus 39 scalar misses. A synthetic alternating loop
recorded 16,384 versus two, and both steady modes recorded zero. The test in
[`run-scalar-fp-native.py`](../../SheepShaver/jit-test/run-scalar-fp-native.py)
also checks that a second address retains the shortcut.

For attribution, local diagnostic builds sampled the existing `NS_JIT_EXIT_CENSUS`
totals at the window boundaries and skipped the per-opcode bucket scan. All cause
counts summed to the corresponding total. The census changes translation exit code.
The iMovie and iTunes phase ledger also disables content reuse. Separate uninstrumented
iMovie exports verified reuse hits and the same reference audio and video. See
[PR #152](https://github.com/khawkins98/SheepStation/pull/152) for controls and limits.

**Next investigation.** Split MacBench translation exits by test and address class.
The direct MMIO sites in its final cache generation reported 5,912,870 hits and zero
misses. That does not cover unpatched accesses. Check device boundaries and page
crossings before considering a larger cache. For iMovie, separate actual unavailable
exceptions from loop-entry retries before changing the unit checks.

## Release review

When a PR adds, promotes or removes a performance switch, update its row and the
count above. Keep the source PR, last assessment date, effective default, CPU work,
application outcome and unresolved correctness question together. Mark missing
measurements explicitly. If a row changes independently, give it its own review date.

Before tagging a release, the release owner should:

- [ ] Check defaults against the candidate source and launcher. Count only switches present in that revision.
- [ ] Review each **candidate** for default use. Require correct guest output, recovery checks and repeatable [work measurements](HOW-WE-WORK.md#accepting-performance-work). Small timing changes can still justify simpler generated code.
- [ ] Keep an **experimental** row only with a specific next test. For a **parked** row, record what would reopen it and decide whether the switch still needs to exist.
- [ ] Move promoted rows to **default**, record rollback settings and update the diagnostic catalogue. Preserve the evidence link if a switch is removed.
- [ ] Record the reviewed revision and decisions in the release PR. Run the [clean Mac check](RELEASE-CLEAN-MAC-TEST.md) with stock defaults.
