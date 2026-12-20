# Optimization status for release review

**1.0 recommendation, reviewed 2026-12-20.** Keep all five tracked switches off.
Three are proposed in [PR #150](https://github.com/khawkins98/SheepStation/pull/150).
Two already exist on main. Of the five, two are candidates, two are experimental and
one is parked. Ordered Metal chaining still has a switch, so it counts once.

This register covers the AArch64 JIT and Rage128Ps Metal experiments reviewed for
Mac OS 9.2.2 on Apple silicon. It excludes diagnostics, compatibility settings and
switches that only turn off existing optimizations. The [diagnostic index](../../SheepShaver/docs/DIAGNOSTIC-INDEX.md)
covers the wider set of controls. [Published benchmarks](../BENCHMARKS.md) have a separate scope.

## Opt-in decisions

All rows below were assessed on **2026-12-20**. The first two are the next default
decisions. Use one switch at a time unless testing an interaction. For each of these
five switches, unset it and restart to restore the current default.

| Optimization and source | State and default | Best evidence | What would change the decision |
|---|---|---|---|
| Segmented integer loops [#150](https://github.com/khawkins98/SheepStation/pull/150) | **Candidate**, off. `NS_JIT_SELF_LOOP_SEGMENTED=1` | 25.25% fewer retired host instructions in a 64 million iteration wide loop. A separate quiet Bubble Sort repeat scored 14.7% higher. | Highest priority. Verify interrupt delivery and recovery inside a known segmented guest loop, then confirm ordinary applications hold their results under normal code reuse. |
| Direct signed update loads [#150](https://github.com/khawkins98/SheepStation/pull/150) | **Candidate**, off. `NS_JIT_SIGNED_UPDATE_DIRECT=1` | One fewer move per completed native load. A fixed pair of loads cut process instructions by 3.80% at 64 million iterations. Photoshop filter counts varied in both directions. | Both signed limits, index aliasing and fault replay passed. Check filter output against an independent pixel reference and repeat with the supported VM-on setup. |
| Combined translated link checks [#150](https://github.com/khawkins98/SheepStation/pull/150) | **Experimental**, off. `NS_XLATE_CROSS_PAGE_CCMP=1` | Earlier fixed-work prototype used about 2.22% fewer instructions. A successful crossing saves one instruction, but an early key mismatch costs about four extra. | Measure mismatch frequency and net work in representative applications with reuse active. Sieve results changed direction. Keep stale translation and relink tests passing. |
| Asynchronous Metal submission [archive PR #894](https://github.com/khawkins98/NewSheep/pull/894) | **Experimental**, off. `NS_M18_RAGE128PS_3D_ASYNC=1` | No qualified gain for async alone. Earlier identical-setting trials failed pacing or load-balance checks. No CPU-work reduction established. | Requires the combined queue on a supported renderer. With chaining off, first establish repeatable pacing, then compare CPU work and viewport updates with every batch retired, no fallback and matching output. |
| Ordered Metal chaining [archive PR #955](https://github.com/khawkins98/NewSheep/pull/955) | **Parked**, off. `NS_M18_RAGE128PS_3D_ASYNC_CHAIN=1` also requires async submission. | Deus Ex median updates per second fell 3.97% in the August 2026 comparison. Pair directions varied. No CPU-work reduction established. | Reopen only if submission stalls are measured again. Hold async on, check ordered replay and complete queue drainage, then require a reproducible net benefit. |

The CPU percentages describe different programs and cannot be added. For the JIT
comparisons, record the effective reuse setting and pool size alongside the fast-path
verdict. `NS_JIT_DUMP_ARM64` disables reuse and changes the default block pool from
524,288 to 131,072 entries. Inspect emitted code in separate runs. For Metal, use the
[async and chain A/A and A/B procedures](../../SheepShaver/e2e/README.md).

## Previous decisions

These examples keep historical experiments out of the opt-in count. Last checked
2026-12-20. A default still requires eligible guest code or hardware.

| Optimization | State and control | Reason to retain or revisit |
|---|---|---|
| High-VA translated decode-cache handoff | **Default**, `NS_JIT_XLATE_HIGH_VA_HANDOFF` | Reviewed 2026-12-20. Hands VM-on CFM code mapped above `RAMSize` (`< 0x50000000`) from `skip_jit` back to `pdi_execute` after `SheepMem` thunk returns with deferred decode-cache gating (zero extra C-TLB walks or duplicate `block_info` allocations). Interleaved `n=2` VM-on checks (`ROM v02.28`) cut `SimpleText` lifecycle `dcache{ir1_hits}` by 53.8% (`63,577` to `29,372.5`) and `ir1_blocks_decoded` by 82.7% (`4,736` to `818.5`); paired with SheepStation Display Hosted OpenGL, `Quake III demo001` (`640x480x32`, VM on) rose from `31.25` to `139.9` FPS while cutting `ir1_hits` by 88.4% (`374.5M` to `43.5M`), `tlb{hits_rw}` by 90.7% (`1.153B` to `106.9M`), and `ir1_blocks_decoded` by 97.7% (`28,076` to `635.5`). Scoped strictly to armed XLATE; keep `=0` rollback and `jit-test/run-xl-high-va-handoff.py` green. |
| Persistent diamond loops [#94](https://github.com/khawkins98/SheepStation/pull/94) | **Default**, `NS_JIT_SELF_LOOP_DIAMOND` | Already retains values for loops that fit. Segmentation above addresses wider loops. |
| Leaf translation fast-fill [#49](https://github.com/khawkins98/SheepStation/pull/49) | **Default**, `NS_JIT_XLATE_LEAF_FASTFILL` | Handles eligible translations without the general slow path. Distinguish device bounds and page crossings from actual capacity misses. |
| Paired time-base reads [#115](https://github.com/khawkins98/SheepStation/pull/115) | **Default**, `NS_JIT_MFTB_PAIR` | Shares work across eligible reads. Preserve clock and interrupt behavior when revisiting. |
| Combined Metal queue [archive PR #894](https://github.com/khawkins98/NewSheep/pull/894) | **Default** on eligible Metal configurations, `NS_M18_RAGE128PS_3D_DEFER` | Median viewport updates rose from 4.25 to 5.84 per second in the original comparison. Async submission was a separate treatment. |

**Parked without a current switch.** The [#150 audit](https://github.com/khawkins98/SheepStation/pull/150)
found more retired instructions with one-register forwarding in all four paired
Sieve comparisons. Reopen with a simpler entry design. The larger translation table
regressed Photoshop CPU time and MacBench graphics. Reopen with evidence of capacity
pressure. Revisit rare floating-point and vector operations only when an application
frequently takes those interpreter exits. See [#36](https://github.com/khawkins98/SheepStation/issues/36)
for the costs of direct 68k compilation, host-page mapping and trace cloning.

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
