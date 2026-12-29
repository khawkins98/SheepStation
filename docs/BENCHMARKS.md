# SheepStation ARM64 JIT benchmarks

For Mac OS 9.2.2, start with the [December 29 sweep on SheepStation Display](#december-29-sheepstation-display-sweep).
Earlier studies are the [December 28 RC4 sweep](#december-28-rc4-sweep) on older adapters,
the [December 26 Round 3 polish and cumulative quiet-host A/B](#december-26-round-3-polish-and-cumulative-quiet-host-ab),
the [December 26 Round 3B JIT optimization](#december-26-round-3b-jit-optimization),
the [December 25 Round 3A JIT optimizations](#december-25-round-3a-jit-optimizations),
the [December 25 Round 2 JIT optimizations](#december-25-round-2-jit-optimizations),
the [December 22 Round 1 JIT optimizations](#december-22-round-1-jit-optimizations),
the [Quake III JIT comparison](#quake-iii-with-virtual-memory-on),
the [December 21 iMovie retest](#december-21-imovie-retest) and the [December 20 RC3 source build](#december-20-rc3-source-build).

Performance data for the macOS ARM64 JIT. Unless a section says otherwise, the figures come from
the 2026 Mac OS 8.6 Internal Edition / OldWorld ROM / 256 MB setup, which is now
[softly deprecated](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy). They show
relative JIT gains, not the speed of the supported Mac OS 9.2.2 path, and should not be quoted as
9.2.2 numbers.

> This file covers **performance** (speed). For **correctness/functional**
> testing — the `NS_JIT_VERIFY` differential oracle, FP/AltiVec conformance
> (Paranoia), and broad-coverage workloads — see [TESTING.md](TESTING.md).

> **NewWorld VM-on boot time** (Mac OS 9.2 with virtual memory, not the 8.6 setup below) roughly halved on
> 2026-09-29/30: median time to Finder about 242 s vs about 448 s. Numbers, method and evidence strength:
> [`planning/PERF-EVIDENCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md#vm-on-time-to-finder-campaign-2026-09-2930-1164).

## December 26 Round 3 polish and cumulative quiet-host A/B

Round 3 polish (`perf/jit-round3-polish`, gated code tip `10e67208c0b727e8ed815082789148e7f191f24b`,
single gated binary `sha256=f653dcf26ea0c8e403e3def1e352366574f7b1bf8b80857432077d7910cbc6b4`,
`binary_build_id=macho-loaded-v1:49b7c5209e6630b161a760d1f34e7fe7bfe924354e5d0970840aac2f1c3bb9a4`,
`LC_UUID=D673ABFD-5406-3330-91D8-DC425FEA2064`) fixed PR #204's AltiVec VFP/VSCR pre-scan bug
across all non-terminating `opc == 16` ops (EBB `bc`, self-loop diamond forward skips, and
non-self-loop `bdnz`/`bdz` fall-throughs) plus non-branch `opc == 19` (`cror`, etc.), gated the
7-instruction `s_sl_sink_cr_mem_exec` pre-header counter behind opt-in
`NS_JIT_SELF_LOOP_SINK_CR_MEM=trace`/`2` (0 default hot-path instructions; `REPORT` omits
`sink_cr_mem_exec=` by default), passed `tools/gates.sh task-observer` (`14/14 PASS`, receipt
`/tmp/gates.9DKliy/invocation.json`, authoritative plain `test-jit` `1512/1512` `score=100`,
`R1-R2-SWITCHES 13/13`, `run-same-page-ebb.py` `18/18` Phase 2 `ICOUNT=1` + `18/18` Phase 3
`diamond=2`, `run-self-loop-persist.py` `104/104` + 3 RED mutants), and cleared independent Carbon
red-team review (`MERGE READY`, 0 defects). Full details live in
[DOOM-CPU-JIT-OPTIMIZATIONS.md](dev/DOOM-CPU-JIT-OPTIMIZATIONS.md#round-3-polish--cumulative-quiet-host-ab-2026-12-26-10e67208c--f653dcf2).

- **Cumulative Round 2 + 3A + 3B quiet-host A/B on gated binary `f653dcf2` (`VERIFIED`):**
  - **Arm & schedule:** `9.2.2` (`osVersion=0x0922`) x `v02.28` x Coherent Memory (`NS_M18_XLATE=1`)
    x Guest VM-on (`NS_M18_GUEST_VM_OFF=0`) x `--native-nvram on`, `ns-host-lease exclusive`,
    `ns-loadgate.sh wait` (`NS_LOADGATE_MAX=4.0`), interleaved `C, T, C, T` (`n=2` pairs). Arm C
    sets all 6 Round 2+3A+3B switches to `=0` (`NS_JIT_SELF_LOOP_SEGMENTED=0`,
    `NS_JIT_SIGNED_UPDATE_DIRECT=0`, `NS_JIT_REV_CANCEL=0`, `NS_JIT_XLATE_STRADDLE=0`,
    `NS_JIT_SELF_LOOP_SINK_CR_MEM=0`, `NS_JIT_SAME_PAGE_EBB=0`); Arm T leaves all 6 unset (defaults
    ON; `sink_cr_mem_exec=` verified absent). Every run (`8/8`) verified `verdict=PASS`,
    `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, `nvram_ok=true`, and `osVersion=0x0922`.
  - **Cold Boot to Finder (`4/4 PASS`, `LOADGATE=PASS`, during `load5` `2.45..2.82`):**
    `ready_wall_s` `20.00s -> 18.90s` (**-5.50%**; C `21.0, 19.0`, T `18.9, 18.9`), `ready_ticks`
    `1,221.5 -> 1,150.0` (**-5.85%**; C `1278, 1165`, T `1148, 1152`), `ready_ri_instructions`
    `272.98B -> 273.56B` (`+0.21%`), `pre_shutdown_ri_instructions` `354.70B -> 350.88B`
    (`-1.08%`), `jcc_peak_mb` `132.95 -> 144.49` (`+8.68%`, `forced_flushes=0`).
  - **CINEBENCH 2003 1-CPU `256M` (`4/4 PASS`, scores visually verified from `score-crop.png`,
    bit-exact `castle_crop_sha256=971cb0539557f803049ddd82c43518a001149f353bfccb29567dbcf7dd022dfd`
    `4/4`, `LOADGATE=PASS` pre `2.92..3.71`, Pair 1 during `2.87..3.18` quiet / Pair 2 during
    `3.65..4.65`):**
    - All 4 runs (`n=2` medians): **`CB-CPU` `348.0 -> 368.0` (+5.75%)**, **`render_wall_s`
      `83.720s -> 77.546s` (-7.37%)**, **`render_cpu_s` `80.506s -> 75.183s` (-6.61%)**,
      **`render_ri_instructions` `2,048.64B -> 1,927.68B` (-5.90%, `-120.96B`)**,
      **`render_ri_cycles` `329.56B -> 310.09B` (-5.91%)**, `pre_shutdown_ri_instructions`
      `2,514.04B -> 2,387.57B` (**-5.03%**), `jcc_peak_mb` `134.14 -> 144.68` (`+7.86%`,
      `forced_flushes=0`), `ebb_blocks=88,477.5`, `ebb_side_exits=140,464.0`, `sink_cr_mem=456.5`.
    - Pair 1 strictly quiet (`load5` `2.87..3.18`): `350 -> 373 CB-CPU` (**+6.57%**),
      `81.228s -> 75.954s` (**-6.49%**), `2,059.92B -> 1,925.31B` (**-6.53%**).
    - Pair 2 (`load5` pre `3.70..3.71`, tail during `4.35..4.65`): `346 -> 363 CB-CPU`
      (**+4.91%**), `86.212s -> 79.138s` (**-8.21%**), `2,037.37B -> 1,930.05B` (**-5.27%**).
  - **What did not happen (`UNMEASURED`):** Cumulative quiet-host MacBench 5.0 and Photoshop 7.0.1
    sweeps on `f653dcf2` are `UNMEASURED` because an external host load spike (`load1=36.31`,
    `load5=17.02`) began during MacBench 5 Run 1 (`macbench-r1-C` also timed out on toolbar click);
    Round 3B's `4/4` MacBench 5 and `4/4` bit-exact Photoshop 7.0.1 receipts remain on `7b542322`
    (PR `#204`), and `10e67208c`'s sole hot-path codegen delta is removing the unconditional
    7-instruction `s_sl_sink_cr_mem_exec` increment.

## December 26 Round 3B JIT optimization

Round 3B (`perf/jit-round3b`, code tip `fbfd4f2c8f304741fa83d1e22094999311727b6f` merged onto
`0e624980b`, single gated binary
`sha256=7b542322928a4c5c6df16ea9dfe39499d2533203e2af4f4fa9fac7f2c6c5dbbe`,
`binary_build_id=macho-loaded-v1:4e901c665a68e25ec73f882f4dcdf683cd38eadf162c3cfda3e8a952e60b7bd7`,
`LC_UUID=0AAFA61C-85F9-3519-AB9A-A786D138FE77`) promoted `NS_JIT_SAME_PAGE_EBB` (Track 3.3,
`K = EBB_SIDE_EXIT_MAX = 4`) to default ON (with `=0` rollback) and passed Gate 1
(`tools/gates.sh task-observer` `15/15 PASS`, standalone plain `make -C SheepShaver test-jit`
`1512/1512` `score=100` and `13/13` `R1-R2-SWITCHES`). Full design details and per-run tables live
in [DOOM-CPU-JIT-OPTIMIZATIONS.md](dev/DOOM-CPU-JIT-OPTIMIZATIONS.md#round-3b-follow-up-2026-12-26-fbfd4f2c8--7b542322).

- **Default-ON Round 3B switch (`VERIFIED`):**
  - `NS_JIT_SAME_PAGE_EBB` (Track 3.3, default ON `JIT_SAME_PAGE_EBB_DEFAULT=1`, `=0` rollback):
    extends non-self-loop blocks across up to `K=4` eligible condition-only non-linking `bc` ops
    strictly within the same 4 KiB page via one stateless trace helper
    `jit_collect_same_page_ebb_trace()`, fusing 3-way compares (`s_live_nzcv_code_ptr`), stopping
    before compiled blocks, self-loop heads, and active compile-entry signature anchors
    (`installer_psn_fix`, `fastappletalk`, `jit_target_words`, `jit_pointer_chase`), and emitting
    deferred cold `EbbColdExit` tails via `emit_ebb_cold_tails(jit)` after `TBZ imm14`-bounded
    tails.
- **Interleaved `16/16` `C,T,C,T` A/B sweep on gated binary `7b542322` (`VERIFIED`):**
  - **Arm & schedule:** `9.2.2` (`osVersion=0x0922`) x `v02.28` x Coherent Memory (`NS_M18_XLATE=1`)
    x Guest VM-on (`NS_M18_GUEST_VM_OFF=0`) x `--native-nvram on`, `ns-host-lease exclusive`. Arm C
    (`NS_JIT_SAME_PAGE_EBB=0`, PR #1 defaults active) vs Arm T (`NS_JIT_SAME_PAGE_EBB` unset, PR #1
    defaults active). Every run (`16/16`: `4` Cold Boot, `4` Photoshop 7.0.1 Unsharp Mask, `4`
    CINEBENCH 2003 `256M`, `4` MacBench 5.0 `800x600x32`) verified `verdict=PASS`, `shutdown=clean`,
    `dserr=clean`, `fastpath=LIVE`, bit-exact Photoshop
    `dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e`
    (`pixel_rms=0.394821`, `4/4`), and bit-exact CINEBENCH `castle_crop_sha256` (`max_abs_diff=0`,
    `4/4`).
  - **Host-load disclosure:** Tour-start `load5` settled near threshold at `3.86..5.01`
    (`LOADGATE=ACCEPTED-HIGH / INVADED` via `NS_LOADGATE_ACCEPT_HIGH=1`, except MacBench 5 Run 1
    pre `3.98`, `PASS`).
  - **Cold Boot to Finder (`n=2` medians):** `ready_ri_instructions` `277.33B -> 269.19B`
    (**-2.94%**, `-8.14B`), `pre_shutdown_ri_instructions` `359.81B -> 346.06B` (**-3.82%**),
    `ready_ri_cycles` `-3.20%`, `ready_wall_s` `21.45s -> 19.75s` (**-7.93%**, `ready_ticks`
    `-4.71%`), `jcc_peak_mb` `133.64 -> 144.67` (`+8.25%`, `forced_flushes=0`).
  - **CINEBENCH 2003 1-CPU `256M` (`n=2` medians, scores visually verified):**
    `render_ri_instructions` `2,032.00B -> 1,948.32B` (**-4.12%**, `-83.67B`),
    `pre_shutdown_ri_instructions` `2,493.65B -> 2,414.45B` (**-3.18%**), `render_ri_cycles`
    `-4.52%`, `CB-CPU` `326.0 -> 331.0` (**+1.53%**), `render_wall_s` `84.443s -> 82.883s`
    (**-1.85%**), `jcc_peak_mb` `135.20 -> 146.14` (`+8.09%`, `forced_flushes=0`).
  - **MacBench 5.0 Main Suite (`800x600x32`, `n=2` medians, scores visually verified):** `Processor`
    `9,218.5 -> 9,426.5` (**+2.26%**), `Graphics` `26,836.0 -> 27,312.0` (**+1.77%**), `CD-ROM`
    `18,898.0 -> 19,275.5` (**+2.00%**), `Disk` `7,215.0 -> 7,178.5` (**-0.51%**),
    `suite_ri_instructions` `1,780.63B -> 1,742.45B` (**-2.14%**), `jcc_peak_mb`
    `162.03 -> 177.03` (`+9.26%`, `forced_flushes=0`).
  - **Photoshop 7.0.1 Unsharp Mask (`n=2` medians):** `pre_shutdown_ri_instructions`
    `1,237.20B -> 1,237.02B` (**-0.02%**, `-0.19B`), `filter_s` `3.218s -> 3.276s` (`+1.82%`, within
    noise), `jcc_peak_mb=255.50` / `forced_flushes=1` / `pool_full_flushes=0` in both arms (no extra
    flushes).

## December 25 Round 3A JIT optimizations

Round 3A (`perf/jit-round3a`, code tip `3b1f73b6`, single gated binary
`sha256=3164f19a228402550fa002370de762ef7aff6f81c23fdde10c42e4f48d8a4f00`,
`binary_build_id=macho-loaded-v1:5eb62a03224dc9588b32f42e87ea200ce71b4553f0e1fc820eb22deca2eaed54`)
shipped two default-ON AArch64 JIT optimizations (each with a `=0` rollback switch), removed
`NS_JIT_PIN_R1_R2` after negative A/B evidence while retaining two non-pinning soundness fixes, and
passed Gate 1 (`tools/gates.sh task-observer` `15/15 PASS`, plain `make test-jit` `1512/1512`
`score=100`). Full details and raw tables live in
[DOOM-CPU-JIT-OPTIMIZATIONS.md](dev/DOOM-CPU-JIT-OPTIMIZATIONS.md#round-3a-follow-up-2026-12-25-3b1f73b6--3164f19a).

- **Default-ON Round 3A switches (`VERIFIED`):**
  - `NS_JIT_XLATE_STRADDLE` (Track 3.4, default ON, `=0` rollback): routes 2-page-straddling
    `lmw`/`stmw` XLATE sites through cold `ns_xlate_multi_straddle_stub` / `_c`, eliminating
    `straddle_ram_wide` slow exits on CINEBENCH 2003 (`189,608 -> 0`, **-100.00%** in
    `NS_JIT_EXIT_CENSUS=1` Runs 5-6) and handling `~38.7k` fast straddle hits in Cold Boot,
    `~147.4k` in Photoshop, `~96.1k` in CINEBENCH `256M`, and `~882.4k` in MacBench 5 (`2-5` slow
    fallbacks/run).
  - `NS_JIT_SELF_LOOP_SINK_CR_MEM` (Track 3.2, default ON, `=0` rollback): unlocks
    `NS_JIT_SELF_LOOP_SINK_CR` on XLATE `mem_before_cr` self-loops via a `0x50000000` `NZCV`
    sentinel and cold slow-exit CR materialization (`102/102` `run-self-loop-persist.py` + 3 RED
    mutants), executing `214k-215k` hits in Cold Boot, `11.63M` in Photoshop, `40.05M` in
    CINEBENCH, and `15.72M-50.79M` in MacBench 5.
- **Removed (`VERIFIED`):** `NS_JIT_PIN_R1_R2` (Track 3.1) eliminated Round 2 `jcc` bloat with
  2-word stub pre-entries (`jcc_peak` `-1.18%..-1.28%`, `jRAM=24M` flushes `32 -> 31`), but
  regressed `ri_instructions` across Cold Boot (`+0.68%..+5.01%`), Photoshop (`+1.66%..+3.68%`),
  and CINEBENCH `24M` (`+1.09%..+1.57%`) with no compute-score win on CINEBENCH `256M` or MacBench
  5 (`18/18` PASS on `8adf98e50` / `7d21983d`). Stripped in `9f4e5dce`, retaining the
  `emit_flush_rc_pending` in-place `REV` + 2 split-site fix and the `lmw` `!multi_try` RA-eviction
  fix.
- **Interleaved `18/18` `C,T,C,T` A/B sweep on gated binary `3164f19a` (`VERIFIED` on correctness
  and load-invariant metrics; host-load caveat on wall/score deltas):**
  - **Arm & schedule:** `9.2.2` (`osVersion=0x0922`) x `v02.28` x Coherent Memory (`NS_M18_XLATE=1`)
    x Guest VM-on (`NS_M18_GUEST_VM_OFF=0`) x `--native-nvram on`, `ns-host-lease exclusive`. Arm C
    (`NS_JIT_XLATE_STRADDLE=0`, `NS_JIT_SELF_LOOP_SINK_CR_MEM=0`) vs Arm T (PR #1 defaults, unset).
    Every run (`18/18`: `4` Cold Boot, `4` Photoshop, `4` CINEBENCH `256M`, `2` CINEBENCH census,
    `4` MacBench 5) verified `verdict=PASS`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`,
    bit-exact Photoshop `dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e`
    (`pixel_rms=0.394821`, `4/4`), and bit-exact CINEBENCH `castle_crop_sha256` (`max_abs_diff=0`,
    `6/6`).
  - **Load-invariant `ri_instructions` (`proc_pid_rusage`):** Cold Boot `ready_ri_instructions`
    `238.54B -> 234.35B` (**-1.76%**, `-4.19B`); CINEBENCH `256M` `render_ri_instructions`
    `2,263.20B -> 2,103.26B` (**-7.07%**, `-159.94B`) and `pre_shutdown_ri_instructions`
    `2,719.01B -> 2,536.57B` (**-6.71%**); Photoshop `pre_shutdown_ri_instructions`
    `1,102.52B -> 1,111.86B` (`+0.85%`, `ri_cycles` `-3.71%`).
  - **Host-load caveat (`UNMEASURED` quiet-host wall/score deltas):** All 18 final A/B runs ran
    under external host load (`load5` `9.66-80.40`, `LOADGATE=ACCEPTED-HIGH/INVADED`), so quiet-host
    wall times, CINEBENCH `CB-CPU`, and time-bounded MacBench 5 scores / `suite_ri_instructions` are
    `UNMEASURED` (confounded by host load). No quiet-host wall-time speedup is claimed for PR #1.

## December 25 Round 2 JIT optimizations

Round 2 (`perf/jit-round2`, PR `#192` merged at `78e8229b4`; final gated code tip `b1daca9ec` /
`sha256=7b03bd5e7bffe693a14cb7db1e71f83ceabb0d73c977755348797c3b66260aee`; quiet-host A/B ran on
prior `bb2fae126a` / `sha256=86fae0c5e1b07011eb5613d378ee053f6c0687f3fc554d92e4af14d54c3ebb8b`,
`binary_build_id=macho-loaded-v1:721578649eaf64fe3bdce0ee9463d9eff9811728bff8e32769d2e57b23acf6d7`,
before the zero-hot-path cold-exit/live-route fix in `b1daca9ec`)
shipped three default-ON AArch64 JIT optimizations (each with a `=0` rollback switch), fixed the
`NS_JIT_EXIT_CENSUS=1` `TBZ imm14` overflow under `9.2.2 x v02.28 x VM-on`, and closed Track C
(`#179`) JIT test hardening (`1512/1512` `run.sh` vectors, `11/11` switch toggles). Full design
details and per-run tables live in
[DOOM-CPU-JIT-OPTIMIZATIONS.md](dev/DOOM-CPU-JIT-OPTIMIZATIONS.md#round-2-follow-up-2026-12-25-b1daca9ec--7b03bd5e).

- **Default-ON Round 2 switches and offline `ri_instructions` (`VERIFIED`, `proc_pid_rusage` with
  100% interpreter parity):**
  - `NS_JIT_SELF_LOOP_SEGMENTED` (promoted default ON, `=0` rollback): **-40.70%** (`seg-pure-14gpr`)
    and **-35.76%** (`seg-mem-12gpr`) retired host instructions; `segmented-poll iter=5/6` interrupt
    recovery PASS; Photoshop 7.0.1 Unsharp Mask VM-on pixel-reference bit-exact.
  - `NS_JIT_SIGNED_UPDATE_DIRECT` (promoted default ON, `=0` rollback): **-2.53%** (`18.22 -> 18.00
    a64/op`) on an 8M `lhau`+`lhaux` loop; Photoshop 7.0.1 Unsharp Mask VM-on pixel-reference bit-exact.
  - `NS_JIT_REV_CANCEL` (new default ON, `=0` rollback): scalar dead-`rT` `(lwz|lwzu) + (stw|stwu)`
    `REV` cancellation (`XlColdEntry` slow-exit byte-swap replay, `drop_slow_rev` mutant RED 9/9);
    **-6.15%** (`32.01 insns/iter`) on a 2M 16-pair copy loop (`run-rev-cancel.py`). 64-bit
    `LDR X`/`STR X` pairing was dropped (`2.08M` CINEBENCH / `1.43M` Photoshop pairs).
- **Kept default OFF (`VERIFIED`):**
  - `NS_JIT_PIN_R1_R2` (`r1`->`W6`, `r2`->`W7` non-arena pin, experimental `=1` opt-in): passed
    `12/12` offline cases and cut a 4M x 3-block chain microbenchmark by **-6.69%**, but quiet-host
    CINEBENCH 2003 ablation showed `+5.5 MB` `jcc` code-cache bloat (`83.7 -> 89.2 MB`, `cold_bps`
    `126.3 -> 133.7 B`) and a `360 -> 357` (`336` on `jRAM=24M` spill) score regression.
  - `NS_XLATE_CROSS_PAGE_CCMP` (experimental default OFF): early key-mismatch rate measured `0.286%`
    (Photoshop) to `0.392%` (Cold Boot) vs `20.0%` break-even, `n=2` Photoshop lifecycle `-0.74%`,
    but exact net savings (`+63.9M` insns, `0.0086%` of `740B`) are inside the noise floor.
  - Parked: `NS_JIT_SELF_LOOP_SINK_CR` on XLATE memory loops (`98.0%` CB / `87.1%` PS
    `mem_side_exit` loops are `mem_before_cr` with iter-0 `NZCV` hazard) and Superblock/Trace
    compilation (Round 3+). Dropped: 16.16 `FixMul` quad fusion (`0` matched quads across Cold Boot,
    Photoshop 7.0.1, and CINEBENCH 2003).
- **Quiet-host interleaved A/B on gated binary `86fae0c5` (`VERIFIED`):**
  - **Arm & schedule:** `9.2.2` (`osVersion=0x0922`) x `v02.28` x Coherent Memory (`NS_M18_XLATE=1`)
    x Guest VM-on (`newworld-native-product-v0228`, `[VM-STATE] policy=guest-controlled
    state=guest-controlled`, `photoshop701-clean-benchmark-v2.dsk` private APFS clone),
    `ns-host-lease exclusive` + `ns-loadgate.sh wait` (`load5` `1.94` to `2.90`). Interleaved `n=2`
    `C,T,C,T` per workload comparing Arm C (`NS_JIT_SELF_LOOP_SEGMENTED=0`,
    `NS_JIT_SIGNED_UPDATE_DIRECT=0`, `NS_JIT_REV_CANCEL=0`; `NS_JIT_PIN_R1_R2` unset) vs Arm T
    (Round 2 shipped defaults, all unset). Every boot (`12/12`) verified `verdict=PASS`,
    `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, and `[JIT-PIN-R1R2] armed=0`.
  - **Cold Boot to Finder (`n=2` medians):** `[READY-INSN]` `ri_instructions` `287.47B -> 285.28B`
    (**-0.76%**, `-2.20B`), `ready_ticks` `1104.5 -> 1093.5` (`-1.00%`), `ready_wall_s`
    `17.400 s -> 17.600 s` (`+1.15%`); `load5` `2.90->2.73` (Run 1 C), `2.73->2.86` (Run 2 T),
    `2.86->2.77` (Run 3 C), `2.77->2.66` (Run 4 T).
  - **Photoshop 7.0.1 Unsharp Mask (`n=2` medians, `--native-nvram on`):** pre-shutdown
    `ri_instructions` `1,256.36B -> 1,250.96B` (**-0.43%**, `-5.40B`), `launch_s` `13.745 s ->
    13.360 s` (**-2.80%**), `filter_s` `3.108 s -> 3.165 s` (`+1.84%`), bit-exact
    `dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e` across 4/4 runs;
    `load5` `2.86->2.33` (Run 1 C), `2.30->2.17` (Run 2 T), `2.17->2.25` (Run 3 C), `2.25->2.26`
    (Run 4 T).
  - **CINEBENCH 2003 1-CPU (`n=2` medians):** Render `ri_instructions` `2,077.11B -> 2,066.86B`
    (**-0.49%**, `-10.25B`), total pre-shutdown `ri_instructions` `2,534.07B -> 2,521.46B`
    (**-0.50%**, `-12.62B`), `CB-CPU` `356.5 -> 353.0` (`-0.98%`), render `wall_s` `77.723 s ->
    78.397 s` (`+0.87%`), bit-exact `castle_crop_sha256` (`max_abs_diff=0`) across 4/4 runs, `jcc`
    `83.7-83.9 MB` (`cold_bps=126.2-126.3 B`); `load5` `2.28->2.21` (Run 1 C), `2.21->2.05`
    (Run 2 T), `2.05->2.14` (Run 3 C), `2.13->1.94` (Run 4 T).
- **What did not happen (`UNMEASURED`):** MacBench 5 (`UNMEASURED`: absent as a standalone 9.2.2
  disk/runner on host; only embedded inside legacy Mac OS 8.6 `e2e_master.dsk`); Speedometer 4.02 on
  `9.2.2 x v02.28 x Coherent Memory x VM-on` (`UNMEASURED`: `macos922-bench-ata-drv526.dsk` stalls
  with VM off at Finder `modal=1` on `v02.28`, `macos922-speedometer.dsk` is bare HFS without APM,
  and `run_newworld_benchmark.py` targets `v02.27` VM-off); and `xctrace` Instruments profiling
  (`UNMEASURED`: `xctrace` absent on CommandLineTools host, so CPU profiling used `/usr/bin/sample`
  and `proc_pid_rusage`).

## December 22 Round 1 JIT optimizations

[PR #167](https://github.com/khawkins98/SheepStation/pull/167) enabled seven Round 1 AArch64 JIT
instruction-count optimizations by default (each with an explicit `=0` rollback switch), inspired
by Tony Samaritano's ["I Let DOOM Design Its Own CPU (from scratch)"](https://youtu.be/YTV8YVuc9YU):
extended sequential-base XLATE coalescing (`NS_JIT_SEQ_SPAN_EXT`), self-loop CR write sinking
(`NS_JIT_SELF_LOOP_SINK_CR`), `lis+ori`/`lis+addi` 32-bit immediate fusion (`NS_JIT_FUSE_IMM32`),
1-instruction `emit_load_imm32` when `lo16 == 0` (`NS_JIT_IMM32_LO0_OPT`), 68k DR Arena live-NZCV
`bclr`/`bcctr` (`NS_JIT_ARENA_LIVE_NZCV`), direct-destination integer loads
(`NS_JIT_LOAD_DIRECT_DEST`), and `mulli` strength reduction (`NS_JIT_MULLI_STRENGTH`).

- **Load-invariant retired host instructions (`proc_pid_rusage` `ri_instructions`, 100% interpreter
  `REGDUMP` parity):** `-49.3%` to `-67.2%` on DR=1 XLATE RMW/update loops, `-9` host instructions
  per iteration (`-56%` to `-60%` hot loop body) on `SL_BC`/`SL_BDNZ_COND` self-loops, `-32.5%` on
  `lis+ori`/`lis+addi` loops, `-15.3%` on `lo16 == 0` constant loops, `-3.92%` (`-4.67%` cycles) on
  8-load loops, `-9.65%` on `mulli` scaling loops, and `-3.1%` to `-4.6%` on conditional arena
  dispatches.
- **Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) Photoshop 7.0.1 full lifecycle** (single binary
  `a890d9d11041` at `cd881585`, `2/2 PASS`, `flushes=0`, `load5=3.47`): load-invariant in-band
  compiler counters recorded `+18.6%` (`+22,705`) extra XLATE probes eliminated (`122,160` to
  `144,865`), `+54.3%` `alu_bridged`, `-7.2%` fewer `[XL-HOT-COLD]` refusals (`1,123` to `1,042`),
  `sink_cr=74` self-loops, and `-7.6%` faster JIT compile time (`773 ms` to `714 ms`); total
  lifecycle wall time dropped from `86.0 s` to `84.2 s` (`quit 3.5 s -> 2.8 s`).
- **NewWorld Speedometer 4.02 (`v02.27` / 9.2.1 `newworld-e2e`, VM-off, `NS_M18_GUEST_VM_OFF=1`):**
  Moving `NS_JIT_SEQ_SPAN_EXT`'s `keep:` fallback out-of-line via `emit_seq_span_cold_tails()`
  (`cd881585`, `-14.4%` to `-21.3%` hot-path insns on seq-span golden blocks, `[XL-HOT-COLD] refused`
  `44 -> 0`) eliminated the earlier inline-fallback `FPU`/`Sieve` trade-off. In a quiet-host `n=3`
  interleaved A/B (`ON_1, OFF_1, ON_2, OFF_2, ON_3, OFF_3`, `ns-host-lease exclusive`, `6/6 PASS`,
  single binary `a890d9d11041`, `load1` 2.44 to 3.42):
  - `n=3` medians (ON vs OFF): **`Benchmark Average` `838.31` vs `759.85` (+10.3%)**, **`Integer Matrix Multiply` `614.28` vs `547.29` (+12.2%)**, **`Dhrystones` `295.16` vs `242.94` (+21.5%)**, **`KWhetstones` `4,857.66` vs `4,187.64` (+16.0%)**, **`FPU F.P. Matrix Mult.` `371.09` vs `342.94` (+8.2%)**, **`FPU Test Average` `416.95` vs `407.38` (+2.4%)**, **`Bubble Sort` `325.96` vs `320.01` (+1.9%)**, **`Math` `22,870.10` vs `22,631.78` (+1.1%)**, and **`Towers` `323.75` vs `321.31` (+0.8%)**.
  - Quiet-load `ON_3` vs `OFF_3` (`load1=2.44`, excluding a one-off `ON_2` Graphics scheduler blip): **`CPU` `236.56` vs `234.81` (+0.8%)**, **`Graphics` `118.65` vs `118.62` (+0.0%)**, **`Math` `23,492.25` vs `20,856.36` (+12.6%)**, **`Benchmark Average` `885.55` vs `710.6` (+24.6%)**, **`QuickSort` `613.45` vs `595.9` (+3.0%)**, **`FPU Test Average` `428.23` vs `421.7` (+1.5%)**, and **`Sieve` `400.18` vs `403.2` (-0.8%, flat)**.
- **Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) Quake III Arena v1.11 `demo001`** (`640×480×32`,
  SheepStation Display + Hosted OpenGL Preview, single binary `a890d9d11041`, interleaved `n=2`
  pairs / 8 timedemo samples, `4/4 PASS`, `ns-host-lease exclusive`): **`125.75` vs `124.05` median
  FPS (+1.4%)** (`126.65` vs `125.90` mean, `+0.6%`), with `+77.4%` (`+80,424`) more XLATE probes
  eliminated (`103,856 -> 184,280`) and `-84.6%` fewer `[XL-HOT-COLD]` refusals (`579 -> 89`); frame
  rate at 125+ FPS is primarily bounded by Hosted OpenGL swap/readback and HLE calls rather than
  pure PPC compute.
- **Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) Cold Boot to Finder** (single binary
  `a890d9d11041`, `photoshop701-clean-benchmark-v2.dsk`, interleaved `n=3`, `6/6 PASS`,
  `ns-host-lease exclusive`): **`15.645 s` vs `15.652 s` median (-0.04%, flat)** (`15.645, 15.778,
  15.535 s` vs `15.652, 15.655, 15.651 s`), confirming cold boot wall time is paced by guest 60 Hz
  timers and driver init waits rather than compute loops.
- **Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) CINEBENCH 2003 1-CPU Render** (single binary
  `a890d9d11041`, clean RC3 9.2.2 system disk, `2/2 PASS`, `fastpath=LIVE`, `af0_cnt=0`,
  `ns-host-lease exclusive` under `load5=7.8-8.8`): host CPU time dropped **`124.66 s` to `122.39 s`
  (-1.82%)**, `[XL-SEQ-COALESCE] ops_saved` rose **`+18.8%`** (`108,993 -> 129,537`), `alu_bridged`
  rose **`+66.6%`**, `sink_cr=67` (of `1,796` `mem_loops`), and JIT `compile_ms` dropped **`-16.1%`**
  (`858 -> 720 ms`); wall time was host-load limited (`126.06 s` / `216 CB-CPU` vs `126.04 s` / `217
  CB-CPU`).
  Because Speedometer ran on the 9.2.1 `v02.27` VM-off profile and CINEBENCH 2003 wall time ran
  under `load5=7.8-8.8`, the Mac OS 9.2.2 `v02.28` VM-on December 20 tables below and on
  `website/compare.html` were kept until the [December 28 RC4 sweep](#december-28-rc4-sweep) replaced
  them.
  Full details live in [DOOM-CPU-JIT-OPTIMIZATIONS.md](dev/DOOM-CPU-JIT-OPTIMIZATIONS.md).

## Repeating the suite

[`run_bench_suite.py`](../SheepShaver/e2e/run_bench_suite.py) drives the Mac OS 9.2.2 rows. It clones
its disk for every run, waits for a quiet host and records the load, the JIT fast path, system errors
and shutdown. A copy, export, encode, render or filtered image that does not match its reference fails.

```sh
cd SheepShaver
tools/ns-host-lease exclusive --measurement --purpose bench -- \
  e2e/.venv/bin/python e2e/run_bench_suite.py startup --runs 3 --measure --out /tmp/bench
```

| Workload | Disk and disc ([`assets.toml`](../SheepShaver/tools/assets.toml)) | Timed interval or score |
|---|---|---|
| `startup` | `disk-bench-clean` | Emulator process start to Finder, then Control Strip |
| `finder-copy` | `disk-bench-clean` | Command-D until the copy dialog closes |
| `speedometer` | `disk-ref-922` (or `--disc`) | Scores in `05-all-done.png` and `06-results.png` |
| `macbench` | `disk-ref-922`, `disc-macbench5` | Scores in `04-scores.png` |
| `cinebench` | `disk-ref-922` (or `--disc`) | Click to first printed score, and the score |
| `itunes` | `disk-ref-922`, `disc-bench-itunes` | Click to encode until the progress panel shows the finished song |
| `imovie` | `disk-ref-922` | Save to the first visible return of the main window |
| `photoshop` | `disk-ref-922`, `disc-bench-photoshop` | Unsharp Mask 150%, 5 px, 0: Return until the canvas holds its final paint |
| `fractal` | `disk-ref-922` (CarbonLib 1.6 and app preinstalled) | MFlops from the window title, vector counter on |

Without `--measure` a run only checks that the workload completes. Its result says
`timing: UNQUALIFIED`, and its times must not be published. Read scores from the screenshots: the
runner does not OCR them.

### Which display a run uses

Every workload boots **SheepStation Display** with 2D acceleration, the default for new Macs. The
December 28 figures from this suite predate that default and used older, deprecated adapters. The
adapter of each recent set of figures:

| Published figures | Adapter |
|---|---|
| December 29: every row of the main table | SheepStation Display |
| December 29: rows marked ATI | ATI Rage 128 Pro |
| December 28: startup, Finder duplicate, Speedometer, MacBench, CINEBENCH, iTunes, Photoshop | ATI Rage 128 Pro |
| December 28: iMovie, Fractal Carbon | Standard Display |
| December 22 to 26 JIT comparisons, except Quake III | Not recorded with the figures |
| December 22 [Quake III comparison](#december-22-round-1-jit-optimizations), [Quake III with Virtual Memory on](#quake-iii-with-virtual-memory-on) and the [December 20 OpenGL tests](#sheepstation-display--hosted-opengl-preview-benchmarks-2026-12-20-8f9e43e1) (not part of this suite) | SheepStation Display |
| December 20 RC3 source build and December 21 iMovie retest | Not recorded with the figures |

To repeat a run both ways:

```sh
# Current default: SheepStation Display
e2e/.venv/bin/python e2e/run_bench_suite.py macbench --runs 2 --measure --out /tmp/bench
# The profile and adapter of that workload's December 28 figures
e2e/.venv/bin/python e2e/run_bench_suite.py macbench --display published --runs 2 --measure --out /tmp/bench
```

Run each under the exclusive lease, as above. `--display published` restores the adapter, not the
engine. The December 28 figures came from `c084464cc`: build that commit in its own checkout with
`CPPFLAGS="-I/opt/homebrew/include -DNS_ENABLE_DIAGNOSTICS=0"` and set `NS_SLOT_BINARY` to its
`SheepShaver` to repeat them. `--display rage128` and `--display standard` select one adapter for any
workload.

Do not put scores from different adapters in one average or trend. Each result records the adapter
that was asked for (`display_wanted`), the one that booted (`display`) and the `profile`. A run on the
wrong adapter fails and cannot be labelled `MEASURED`. The adapter is also in the directory name, such
as `macbench-sheepstation-01` or `macbench-published-rage128-01`. The suite never writes over an earlier
result: it stops before booting and asks for another `--out`.

With `--measure`, a result also stays `UNQUALIFIED`, with the reasons under `unqualified`, if:

- the host was busy after the run;
- a setting that affects the display came from `--env` or your shell instead of the suite;
- a screen capture had to be repeated (`capture_retries`), which can lengthen the timed interval.

Engine settings such as `--env NS_JIT_SAME_PAGE_EBB=0` stay measurable, so A/B runs work. The result
lists the suite's display settings and every `--env` value (`env`), and every `NS_*` variable from
your shell (`env_inherited`).

A result without `display_wanted` was made before the default changed;
its `boot.log` still shows which adapter booted.

`speedometer` watches the screen while the tests run. The December 28 sweep polled the guest about four
times a second instead. In four side-by-side pairs, 16-bit QuickDraw was 2 to 7% lower with polling
every time, but 8-bit QuickDraw was higher with polling in three. The host was too busy to size the
effect. On SheepStation Display the suite also runs three color tests that the ATI adapter skips, so
compare full suite times only on the same display.

`imovie` needs an engine with the fixes in [PR #273](https://github.com/khawkins98/SheepStation/pull/273)
and [PR #297](https://github.com/khawkins98/SheepStation/pull/297) to run with `--display rage128`.
Without them iMovie 2.0.1 stops or leaves its preview pane black, and the runner watches that pane to
see the export finish.
`run_photoshop_smoke.py` and `run_fractal_carbon_workload.py` remain the correctness runners for those
two applications.

`disk-ref-922` (`macos922-ref-20261229.dsk`) holds the prepared state for all app and benchmark rows
(while `disk-bench-clean` stays for `startup` and `finder-copy`, whose 1,855 System Folder items
match the published duplicate count). On `disk-ref-922`, CarbonLib 1.6 is installed; Speedometer
4.02, CINEBENCH 2003, AltiVec Fractal Carbon and Audion 3 live in `/Benchmarks` (alongside
`MacBench® 5.0` and `iTunes` aliases); GLTron and 3D Pinball Demo live in `/Games`; iTunes is set
to 160 kbps MP3 with `Fixture` in its library and "Play songs while importing" off; and the iMovie
project `Synthetic DV` has `Fixture.dv` on its timeline. The desktop uses the blueprint diagnostic
wallpaper (`SheepStation Reference`) with 6 left-column shortcuts (`Benchmarks`, `Games`,
`Quake 3 Demo`, `Adobe Photoshop 7.0`, `AppleWorks 6`, `iMovie`). `speedometer`, `cinebench`, and
`fractal` launch directly from `disk-ref-922` with no separate optical disc required (`--disc`
overrides remain supported). Run `SheepShaver/tools/sheep doctor` to verify local staging. The
older per-suite disks (`disk-bench-macbench5`, `disk-bench-apps`, `disk-ata-921-photoshop`) remain
declared for reproducing historical sweeps.
Shut the guest down cleanly after any change to a reference disk, then update its hash in `assets.toml`.

The iMovie clip is synthetic. FFmpeg 8.1.2 rebuilds it byte for byte (`Fixture.dv` sha256
`a4e23e9b9d536d9b1a67f47067843a207a31c997598ec64d91a39ab1f4b64026`):

```sh
ffmpeg -f lavfi -i 'testsrc2=size=720x480:rate=30000/1001' \
  -f lavfi -i 'sine=frequency=440:sample_rate=48000' -t 5 -map_metadata -1 -vf 'setsar=8/9' \
  -pix_fmt yuv411p -c:v dvvideo -threads:v 1 -c:a pcm_s16le -ac 2 -fflags +bitexact 'Clip A.mov'
ffmpeg -i 'Clip A.mov' -map 0:v:0 -map 0:a:0 -c:v copy -c:a pcm_s16le -f dv Fixture.dv
```

## December 29 SheepStation Display sweep

This is the first timed run of the whole suite on **SheepStation Display**, the default for new Macs.
Mac OS 9.2.2 reached Finder in **12.45 s** and duplicated the System Folder in **4.96 s**. 16-bit
QuickDraw is much slower on this display than on the ATI adapter used for the December 28 figures
([comparison](#the-two-display-adapters)).

We measured [73e0f00cc](https://github.com/khawkins98/SheepStation/commit/73e0f00cc), `main` after
[PR #300](https://github.com/khawkins98/SheepStation/pull/300), built with `NS_ENABLE_DIAGNOSTICS=0`
like the shipping engine. These are not measurements of the packaged app. Hosted OpenGL Preview was
off. The arm is Mac OS 9.2.2, ROM `v02.28`, G4, 256 MiB and guest VM on, on an Apple M5 with AC power.
Every run used a private disk copy and the exclusive measurement lease, passed the suite's load check
before and after, shut down cleanly and reported no system error.

Startup rows and Finder duplicate are medians. The rest are means. Lower times and higher scores are
better.

| Workload | Individual results | Summary |
|---|---:|---:|
| Finder startup | 12.841, 12.311, 12.454 | 12.45 s |
| Control Strip | 14.824, 14.285, 14.509 | 14.51 s |
| Host CPU to Control Strip | 9.53, 9.33, 9.61 | 9.53 s |
| Finder duplicate | 6.702, 6.855, 4.715, 4.963, 4.972, 4.729, 4.740 | 4.96 s |
| Fractal Carbon | 13,964.4, 13,727.7, 13,727.7 | 13,806.6 MFlops |
| iTunes MP3 encode | 2.943, 2.979 | 2.96 s |
| iMovie H.263 export | 2.477, 2.516 | 2.50 s |
| CINEBENCH 2003 | 385, 375 | 380.0 CB-CPU |
| CINEBENCH render | 71.079, 73.311 | 72.20 s |
| Photoshop Unsharp Mask | 2.037, 2.025, 1.789 | 1.95 s |
| Speedometer CPU | 254.950, 255.064, 255.893, 255.796 | 255.4 |
| Speedometer Disk | 4.932, 4.969, 4.916, 4.897 | 4.929 |
| Speedometer Math | 23,601.610, 23,586.332, 23,619.728, 23,565.691 | 23,593.3 |
| Speedometer Mix, first pass | 594.834, 633.004, 934.253, 644.124 | [not a reliable comparison](#timing-and-output-checks) |
| Speedometer FPU, first pass | 425.560, 429.939, 425.626, 425.937 | 426.8 |
| Speedometer 8-bit QuickDraw | 108.916, 109.442, 108.635, 110.068 | 109.3 |
| Speedometer 16-bit QuickDraw | 152.803, 153.318, 152.282, 153.237 | 152.9 |
| MacBench Processor | 10,939, 10,973 | 10,956.0 |
| MacBench Disk | 25,847, 26,336 | 26,091.5 |
| MacBench Graphics | 32,433, 32,576 | 32,504.5 |
| MacBench CD-ROM | 70,829, 75,951 | 73,390.0 |

- **The first two Finder copies are slow because the host was busy.** They passed the load check, but
  the host CPU was only 49% to 75% idle around them, against 91% or more for the other five. After
  the first three qualified copies (median 6.70 s) we added the last four to check this, and the median
  keeps all seven. One more copy (7.524 s) failed the load check and is not in the table.
- **Startup also ran on a partly busy host** (CPU 64% to 84% idle), so 12.45 s may be slightly slow.
- The Speedometer rows use the four planned runs. The three switch-on runs in the [A/B
  below](#december-29-far-link-ab) had the same settings. With all seven, Math averages 23,423 and
  16-bit QuickDraw 152.8.
- **Do not compare the full-suite Speedometer time (42.3 to 43.0 s) with December 28 (34.7 s).** On
  this display Speedometer also runs its 1, 2 and 4-bit color tests, which the ATI adapter does not
  offer.
- Every copy held 1,855 of 1,855 items. The MP3s, H.263 streams, CINEBENCH render crops, Photoshop
  canvases and Fractal Carbon canvases matched their references.
- QEMU and Ptolemy were not rerun.

### The two display adapters

The same build and disks, on the same night. ATI is the deprecated Rage 128 Pro
(`--display published`).

| Test | SheepStation Display | ATI | SheepStation Display vs. ATI |
|---|---:|---:|---:|
| Speedometer 16-bit QuickDraw | 152.9 (4 runs) | 240.9, 239.2, 240.9 | -36% |
| Speedometer 8-bit QuickDraw | 109.3 (4 runs) | 106.7, 105.9, 107.0 | +3% |
| MacBench Graphics (32-bit) | 32,433, 32,576 | 35,142, 35,103 | -7% |
| MacBench Processor | 10,939, 10,973 | 10,888, 10,877 | +1% |
| MacBench Disk | 25,847, 26,336 | 25,819, 26,656 | -1% |
| MacBench CD-ROM | 70,829, 75,951 | 67,185, 75,530 | runs vary by 7% to 12% |
| Finder duplicate, 4 alternating runs each | 4.96, 4.97, 4.73, 4.74 s | 4.72, 4.94, 4.68, 4.70 s | overlapping |

**The reason for the 16-bit gap:** the measured build accelerated only 32-bit drawing. In one
Speedometer run it handed 101,368 of 104,391 drawing requests back to Mac OS because of their color
depth. Later builds also accelerate 16-bit fills and copies. In four alternating pairs of one such
build on a computer in use, the 16-bit score was 137.6 to 150.1 with that off and 212.7 to 238.1 with
it on; ATI scored 182.1 to 234.0. Those runs are not timing-qualified, so the tables keep the
December 29 figures until a quiet rerun. 8-bit drawing is still handed back. Color depth does not explain the MacBench Graphics
gap: that test had only 29 such requests. The other workloads were not repeated on ATI with this
build: UNMEASURED.

### December 29 far-link A/B

[PR #300](https://github.com/khawkins98/SheepStation/pull/300) lets the JIT link two compiled blocks
that are more than 128 MiB apart. Before it, each pass between them went through the dispatcher. We ran
the same binary with `NS_JIT_CHAIN_VENEER=0` and `=1`, in three pairs per display, alternating which
went first.

| Speedometer test | Off | On | Change |
|---|---:|---:|---:|
| ATI, 16-bit | 212.4, 213.7, 213.5 | 240.9, 239.2, 240.9 | **+12.7%** |
| ATI, 8-bit | 92.8, 93.1, 93.0 | 106.7, 105.9, 107.0 | **+14.6%** |
| SheepStation Display, 16-bit | 152.0, 151.8, 153.9 | 152.9, 152.5, 152.3 | none |
| SheepStation Display, 8-bit | 108.2, 110.5, 110.5 | 108.6, 108.3, 108.0 | -1.3%, overlapping |

On ATI, dispatches on that path fell from about 22 million to 3.5 million per run. On SheepStation
Display they fell only from 7.3 million to 6.5 million.

**Whether this recovers the whole 7% drop since RC3 is UNMEASURED.** With the fix on, ATI scores are
above the December 28 RC3 scores (223.3 to 230.0). But that session polled the guest during the test,
which can lower this score by [2% to 7%](#which-display-a-run-uses), and we did not rerun RC3.

## December 28 RC4 sweep

On December 28, 2026, the RC4 engine reached Finder in **13.30 s** and duplicated the System Folder
in **4.90 s**. We measured
[c084464cc](https://github.com/khawkins98/SheepStation/commit/c084464cc), the engine fix in
[PR #273](https://github.com/khawkins98/SheepStation/pull/273). The merged engine
also has that PR's later ATI adapter fix and cheaper device register access, the USB mouse change
in [#272](https://github.com/khawkins98/SheepStation/pull/272), and the zero-registered-service
host-service substrate in [#280](https://github.com/khawkins98/SheepStation/pull/280)
(`3742c3ba0`). Their effect on these scores is UNMEASURED. These are not measurements of the
packaged app.

We ran Mac OS 9.2.2 with ROM `v02.28`, a G4, 256 MiB and guest VM on, on an Apple M5 with AC power.
Every run used a private disk copy and the exclusive measurement lease. Five-minute host load was
below 4 before and after each one. All listed runs shut down cleanly with no system error. No run used
SheepStation Display, which the suite now [boots by default](#which-display-a-run-uses). RC4 and RC3
were built with `NS_ENABLE_DIAGNOSTICS=0`, like the shipping engine. [Repeating the
suite](#repeating-the-suite) describes the runner.

Startup rows are medians and the rest are means. Lower times and higher scores are better.

| Workload | Individual results | Summary |
|---|---:|---:|
| Finder startup | 13.486, 13.301, 13.259 | 13.30 s |
| Control Strip | 15.197, 15.028, 15.205 | 15.20 s |
| Host CPU to Control Strip | 9.35, 9.19, 9.21 | 9.21 s |
| Finder duplicate | 4.883, 4.941, 4.870 | 4.90 s |
| Fractal Carbon | 13,964.4, 13,727.7, 13,727.7 | 13,806.6 MFlops |
| iTunes MP3 encode | 2.926, 2.607 | 2.77 s |
| iMovie H.263 export | 2.533, 2.569 | 2.55 s |
| CINEBENCH 2003 | 385, 381 | 383.0 CB-CPU |
| CINEBENCH render | 72.133, 71.770 | 71.95 s |
| Photoshop Unsharp Mask | 1.812, 1.808, 2.078 | 1.90 s |
| Speedometer CPU | 256.227, 252.322, 253.198, 252.843 | 253.6 |
| Speedometer Disk | 4.883, 4.885, 4.867, 4.924 | 4.890 |
| Speedometer Math | 23,212.364, 23,325.792, 23,099.235, 23,339.994 | 23,244.3 |
| Speedometer Mix, first pass | 591.645, 605.508, 628.100, 623.318 | 612.1 |
| Speedometer FPU, first pass | 406.131, 418.451, 421.549, 413.310 | 414.9 |
| Speedometer 8-bit QuickDraw | 92.519, 92.858, 92.235, 92.070 | 92.4 |
| Speedometer 16-bit QuickDraw | 210.714, 211.274, 212.259, 212.326 | 211.6 |
| Speedometer full suite | 34.755, 34.725, 34.612, 34.691 | 34.70 s |
| MacBench Processor | 10,717, 10,779 | 10,748.0 |
| MacBench Disk | 25,286, 25,711 | 25,498.5 |
| MacBench Graphics | 34,293, 34,217 | 34,255.0 |
| MacBench CD-ROM | 67,703, 68,682 | 68,192.5 |

### Same-session comparison

These runs used the same script, disks and host on the same night. They are a better guide to what
changed in the engine than the December 20 figures. `main` is
[28a743057](https://github.com/khawkins98/SheepStation/commit/28a743057), an ordinary diagnostics
build made before the fix.

| Workload | RC3 (`v1.0.0-rc.3`) | RC4 (`c084464cc`) | `main` before the fix |
|---|---:|---:|---:|
| Finder startup, median of 3 | 13.43 s | 13.30 s | 18.31 s |
| Finder duplicate | 5.21, 5.17 s | 4.88, 4.94, 4.87 s | 28.54, 29.75 s |
| Fractal Carbon | 13,727.7, 13,498.9 | 13,964.4, 13,727.7, 13,727.7 | UNMEASURED |
| CINEBENCH 2003 | 337 (one run) | 385, 381 | UNMEASURED |
| Speedometer Mix, first pass | 594.5 (one run) | 591.6 to 628.1 | 618.4 (one run) |
| Speedometer 16-bit QuickDraw | 229.8 (one run) | 210.7 to 212.3 | 203.5 (one run) |

- **The copy slowdown was new after RC3.** [PR #168](https://github.com/khawkins98/SheepStation/pull/168)
  stopped the JIT from chaining a block that polls in a loop back to itself. One boot-and-copy session
  went from about 44 million to 1.74 billion dispatched blocks. Startup slowed as well. Turning that one refusal
  off in the `main` source restored the copy time. The December 26 startup times below come from
  builds that had the problem.
- **16-bit QuickDraw is about 7% slower.** The table has one RC3 run, so we repeated it in three
  alternating pairs on a quiet host with the same script: RC3 scored 223.3, 230.0 and 228.5, and RC4
  scored 209.7, 213.4 and 211.4. A debug check on every graphics register access is one likely cause.
  PR #273 removes it from release builds. A later
  [JIT fix](#december-29-far-link-ab) raised the ATI score by about 13%. How much the debug check cost,
  and a like-for-like RC3 comparison, are UNMEASURED.
- **RC3 and RC4 are level on startup and copy.** RC3 returns each screenshot one capture late. Those
  rows end on a screenshot, so RC3 reads high by roughly one sample (an estimated 0.1 to 0.25 s). The
  gaps here are 0.13 s and 0.29 s. The gap to `main` is far larger than this error.
- RC3 runs of Photoshop, iTunes and iMovie are UNMEASURED, because the script failed on that build
  before timing began. The late screenshots are the likely cause. The RC3 Fractal Carbon scores come
  from the window title, and its image was not verified. CINEBENCH and Speedometer print their own
  scores, so the delay does not affect them.
- **The size of the CINEBENCH gain is uncertain.** RC3 scored 337 in its one run here, but the
  December 20 RC3 source build scored 359 twice.

### Timing and output checks

- **The Speedometer Mix is not a reliable comparison, so the website no longer lists it.** It is the
  plain average of ten processor tests that each run once, and most finish in 1 to 3 ms. Whetstones
  dominates it: 2,213.8 and 37% of the total in the first RC4 run, 5,431.9 and 62% in a December 20 run.
- **The fall from the December 20 Mix of 870.6 comes from Whetstones, and its cause is unknown.** The
  other nine tests averaged 411 in that RC4 run and 376 in that December 20 run. RC3 scores 594.5 in the
  new setup, so the fall is not new in RC4. Whetstones also varies within one session. In an extra RC4
  run, a second pass raised it from 2,478 to 4,293 and the Mix from 623.7 to 802.0, while the other nine
  stayed about level. That run used a modified script that waited 28 s before it polled the guest.
- The Speedometer application is byte-identical to the December 20 copy. Trying the old disc image, and
  watching the screen instead of polling the guest, did not restore the old score. The host was busy, so
  neither check is conclusive. The old system disk no longer exists and is untested.
- Startup runs from process launch to the first captured frame with the menu bar and Trash.
- Every copy held 1,855 of 1,855 items. Both MP3s, both H.263 streams and both CINEBENCH render crops
  matched their references. All three Photoshop canvases were identical.
- iTunes, iMovie and Photoshop use the same start and end events as before. The new script samples
  Photoshop about every 0.26 s and iTunes more often than the old 0.6 s, so part of those two
  improvements may be measurement. iMovie was still sampled about every 0.55 s. Its exports finished
  between 1.98 and 2.53 s, and between 2.02 and 2.57 s. That is a real drop from 3.67 s, but we have not
  isolated the cause.
- MacBench ran at 800×600×32 and iMovie at 1024×768×32. The rest ran at 640×480×32.
- iMovie and Fractal Carbon used Standard Display. The other rows used the deprecated ATI Rage 128 Pro
  adapter, in both tables above. None used SheepStation Display, the default for new Macs and now for
  the suite; see the [December 29 sweep](#december-29-sheepstation-display-sweep) for that display.
- QEMU and Ptolemy were not rerun. Their figures come from the earlier sessions described below.

## December 21 iMovie retest

On [9e12cfb6](https://github.com/khawkins98/SheepStation/commit/9e12cfb6c10e9529d6d2072496572bc1252b3cad),
iMovie 2.0.1 exported the five-second NTSC DV project in **3.67 s** on average
(3.680 and 3.663 s). We timed Save to the first visible return of the main window,
sampling about every 0.6 s at 1024×768 with the CD-ROM Movie preset. Both 396,520-byte
exports matched the QEMU H.263 stream and decoded video and audio. QEMU 11.0.2 took
6.20–6.64 s in an earlier session.

We used the same M5, G4 guest, 256 MiB, Mac OS 9.2.2, ROM `v02.28` and guest VM on
as in the December 20 sweep. Both quiet runs used private disk copies, normal JIT
code reuse, default disk DMA and no profiler.

**Why the time changed.** The old JIT kept handing work back to the interpreter
when iMovie changed floating-point modes. [PR #152](https://github.com/khawkins98/SheepStation/pull/152)
lets it adapt the affected code blocks. In a separate controlled test, exports took
3.604 and 3.677 s with the fix versus 9.673 and 9.722 s without it. DMA was active
in both builds. The December 20 results below preserve the pre-fix measurements.

## December 20 RC3 source build

On December 20, 2026, SheepStation reached Finder in **12.91 s** and duplicated the
System Folder in **5.30 s**. iMovie was slower than the earlier QEMU runs. Both exports
matched the reference video and audio. The figures below are from the
[RC3 source candidate](https://github.com/khawkins98/SheepStation/commit/cad959d06361f107ec63345acbc089cfb4138c68).
RC3 is the first packaged release with these changes; RC2 predates them.

We ran Mac OS 9.2.2 with ROM `v02.28`, a G4, 256 MiB and guest VM on an Apple M5
on AC power. Each launch had a private disk copy and exclusive measurement access.
We kept normal code reuse and left all [three JIT experiments](dev/OPTIMIZATION-STATUS.md#opt-in-decisions)
off. The runner sampled compiler activity and five-minute host load. Each included
run passed the quiet-load check. The [Ptolemy 1.0 results](#ptolemy-10-benchmarks)
and QEMU figures come from separate sessions.

Finder startup, Control Strip and host CPU to Control Strip use medians of three boots. Other rows use arithmetic means.
Lower times and higher scores are better. Speedometer 4.02 uses a Quadra 605
as 1.0. MacBench 5.0 uses a Power Macintosh G3/300 as 1,000.

| Workload | Individual results | Summary |
|---|---:|---:|
| Finder startup | 12.91, 12.899, 13.187 | 12.91 s |
| Control Strip | 14.746, 14.836, 14.904 | 14.84 s |
| Host CPU to Control Strip | 9.42, 9.4, 9.53 | 9.42 s |
| Finder duplicate | 5.179, 5.412 | 5.30 s |
| Fractal Carbon | 13,727.7, 13,727.7 | 13,727.7 MFlops |
| iTunes MP3 encode | 3.785, 3.641 | 3.71 s |
| iMovie H.263 export | 9.462, 10.019 | 9.74 s |
| CINEBENCH 2003 | 359.0, 359.0 | 359.0 CB-CPU |
| CINEBENCH render | 76.596, 76.54 | 76.57 s |
| Photoshop Unsharp Mask | 2.047, 2.191 | 2.12 s |
| Speedometer CPU | 230.932, 234.511 | 232.7 |
| Speedometer Disk | 4.955, 4.899, 4.934, 4.876 | 4.916 |
| Speedometer Math | 23,233.591, 23,319.746, 23,171.595, 23,063.421 | 23,197.1 |
| Speedometer Mix | 881.149, 869.722, 877.941, 853.486 | 870.6 |
| Speedometer FPU | 418.216, 418.867, 418.036, 424.403 | 419.9 |
| Speedometer 8-bit QuickDraw | 94.947, 95.442, 94.978, 93.425 | 94.7 |
| Speedometer 16-bit QuickDraw | 227.782, 226.862, 229.574, 225.648 | 227.5 |
| Speedometer full suite | 34.193, 34.191, 34.192, 34.39 | 34.24 s |
| Standalone 8-bit QuickDraw | 93.769, 90.045 | 91.9 |
| MacBench Processor | 9,562, 9,520 | 9,541.0 |
| MacBench Disk | 24,347, 24,428 | 24,387.5 |
| MacBench Graphics | 31,863, 31,864 | 31,863.5 |
| MacBench CD-ROM | 63,840, 69,727 | 66,783.5 |

**Timing and output checks**

- Startup runs from process launch until Finder draws the menu bar and Trash.
  We recorded Control Strip readiness separately. Finder duplicated the 1,855-item
  System Folder on Macintosh HD. Timing ends when the copy dialog closes.
- Speedometer ran at 640×480×32. Its 232.7 CPU mean supersedes the earlier 234.5 for this build. Overlapping windows hid the CPU score in the
  first two of four full runs. We brought the panel forward after the next two
  tests and used both visible scores. The standalone 8-bit test uses Command-G.
  MacBench ran at 800×600×32. Its CD-ROM scores varied by 5,887 points.
- The CINEBENCH 2003 single-CPU render crop, Fractal Carbon 1.3 canvas and
  Photoshop 7.0.1 preview crop matched their references. Fractal reports guest
  throughput with the vector counter enabled. Photoshop applied Unsharp Mask
  (150%, 5 px, threshold 0) to a 4096×4096 TIFF. We timed Return to repaint.
- iTunes 2.0.4 encoded 30 seconds of AIFF at 160 kbps. Both 603,433-byte MP3s
  and their decoded audio matched. Timing ends at the first visible completion
  after Choose. Samples around completion were about 0.6 s apart.
- iMovie 2.0.1 exported five seconds of NTSC DV at 1024×768 using the CD-ROM Movie
  preset. We timed Save to the first visible return of the main window. The final
  samples bracketed completion at 8.87–9.46 s and 9.42–10.02 s. Both 396,520-byte
  movies matched the reference H.263 stream and decoded audio and video. The earlier
  3.09–3.72 s result was a disk DMA prototype. The December 20 runs also used DMA.
  The [December 21 retest](#december-21-imovie-retest) covers the subsequent JIT fix.

**Installer check.** One separate run from the universal installer on a fresh
2 GiB target took 55.05 s for the copy phase (22.03 s emulator CPU). The guest
restarted from Macintosh HD in the same process and shut down cleanly. The installer
used guest-controlled memory settings. The earlier paired DMA and PIO study below
remains the comparison for those two modes.

The dated studies below retain their original binaries, test conditions and scores.
The [PR verification notes](https://github.com/khawkins98/SheepStation/pull/140)
record host load, shutdown and exclusions for this sweep.

### MacBench Disk and DMA

The December 20 SheepStation mean of 24,387.5 is 2.87× QEMU’s earlier 8,493.
MacBench scores the whole disk workload. It does not measure DMA bandwidth in isolation.
In Speedometer’s disk test the same emulators scored much closer together (4.916 and 4.81).

Direct memory access (DMA) lets the guest describe a transfer and let the controller
move the bytes. A single write can draw on several separate regions of guest memory.
[SheepStation’s ATA controller](../SheepShaver/src/machine/dev_ata.cpp) collects those
regions in a buffer and passes the entire command to the disk image writer at once.
In **each** December 20 MacBench session, the ATA log recorded 226,026 sectors written
by DMA across 3,194 write commands (70.8 sectors per command), with zero DMA aborts.
These counts cover startup through shutdown, including the other subtests.

The QEMU 11.0.2 runs used `-M mac99` with a raw disk image on the
[default MacIO IDE controller](https://github.com/qemu/qemu/blob/v11.0.2/hw/ppc/mac_newworld.c#L372-L378).
Its [DMA path](https://github.com/qemu/qemu/blob/v11.0.2/hw/ide/macio.c#L146-L197)
submits a separate block request for each DMA buffer. Combining buffers can save
request setup and completion work, at the cost of copying data into a staging buffer.

**December 21 DMA check.** We repeated the QEMU runs with the same machine settings
and traced `ide_bus_exec_cmd` and `ide_atapi_cmd_read`. After startup reads using
programmed I/O, Mac OS 9 issued DMA reads and writes. No extra DMA switch was needed.

| QEMU MacBench session | Disk DMA reads (`0xc8`) | Disk DMA writes (`0xca`) | ATAPI DMA reads |
|---|---:|---:|---:|
| 1 | 18,066 | 3,230 | 32,215 |
| 2 | 18,063 | 3,230 | 32,215 |

These counts cover whole sessions. A guest command can span several DMA buffers,
so the traces cannot tell us how many storage requests batching saved or how much
of the score gap it explains. We kept the original scores because tracing adds work
and host load varied between runs.

The separate installer comparison below measures the
effect of switching SheepStation from programmed I/O to DMA.

## Work, reuse and capacity

The acceptance method is owned by
[HOW-WE-WORK](dev/HOW-WE-WORK.md#accepting-performance-work). Lead a report with the
repeated work removed or capacity recovered, then show added maintenance and measured net
cost. Do not headline a small single-run seconds difference as the whole value of a change.

| Claim | Primary evidence | What it does not establish |
|---|---|---|
| Fewer helper or dispatcher calls | Dynamic entries in the actual execution lane, for matched completed work | A static call-site count or stack-sample count is not calls saved |
| Cheaper code generation | Decoded emitted host instructions for equivalent guest state, with actual execution witnessed separately | Fewer emitted instructions alone is not workload CPU saved |
| Compilation avoided | Live reused-body executions and constructor/compile counts over the same closed window | Recycled metadata or a cache hit alone need not avoid compilation |
| Capacity recovered | Reuse, occupancy, registration refusal/drop and patch/unlink counts at unchanged capacity | Lower occupancy does not shrink an allocated pool; reuse does not count dispatch savings |
| Fewer scans or stalls | Actual visits or flush events with workload/phase boundaries and negative controls | Total events do not give cost per event or CPU share |
| Faster workload | Matched completed endpoints, emulator CPU and wall time, repeats and admitted host context | Functional/shared-host durations do not establish a universal speed factor |

Retain the raw counts and denominator, observation boundaries, binary and arm identity,
counter conservation, functional outcomes and opposing costs. Give CPU/wall observations their
actual qualification. A substantial repeated capacity benefit can support promotion while its
precise time benefit remains unknown; the correctness and rollback requirements still apply.
Current campaign results belong in their owning issue or PR, rather than being converted into
standing benchmark promises.

## Design precedents

Three public techniques inform this evaluation method. SheepStation does not claim their
implementation, costs or correctness guarantees. [`CREDITS.md`](../CREDITS.md#other-emulators)
names the people behind them.

- **[Code space reuse in Dolphin](https://dolphin-emu.org/blog/2020/10/05/dolphin-progress-report-july-and-august-2020/) (5.0-12575):**
  reclaiming invalidated native code reduced full-cache flushes and stalls. A larger cache delayed
  exhaustion but could lengthen pauses. SheepStation's bounded chain-metadata recycling does not
  reclaim native code.
- **[Block-link hash tables in Dolphin](https://dolphin-emu.org/blog/2021/06/06/dolphin-progress-report-april-and-may-2021/) (5.0-14068):**
  profiling exposed repeated tree traversal during bulk invalidation. This supports measuring
  actual visits and invalidation bursts alongside application behavior and net cost.
- **[Direct block chaining in QEMU](https://www.qemu.org/docs/master/devel/tcg.html):** translated
  blocks can bypass the main dispatch loop. Weigh the avoided dispatcher work against the cost of
  keeping links safe.

## Test Configuration

- **Host**: M5 MacBook Air, 32 GB RAM (macOS arm64) — guest-MIPS and ns/insn are host-specific; `a64/op` is host-independent
- **ROM**: 1998-07-21 Mac OS ROM 1.1 (OldWorld)
- **Boot media**: Mac OS 8.6 Internal Edition ISO or `macos86_fresh.dsk` (4GB HD)
- **Guest RAM**: 256 MB
- **Display**: 800x600 windowed
- **JIT config**: ROM=0x500000 (full DR emulator), chaining=1

## Tracked series — how we measure progress over time

Track codegen density (`a64/op`), guest throughput, and Speedometer. The interpreter
(`NS_USE_JIT=0`) is the floor; JIT shows the trend.

### 1. Codegen density (deterministic, boot-free) — `a64/op` via `make bench`

Start here: **ARM64 instructions per guest op** (`a64/op`). This deterministic,
host-independent measure isolates codegen quality. Lower is better; record it after
each codegen change. (There is no interpreter column.)

| date | carry-chain | rc1 (`add.`) | alu | fp-add | fp-fma | compute | shift | av-add | av-fma | av-perm | notes |
|------|---|---|---|---|---|---|---|---|---|---|---|
| 2026-06-06 | 5.00 | 12.00 | 1.00 | 4.00 | 5.00 | 2.81 | 1.00 | — | — | — | post P3a + 0f-sweep + 0h. `shift` 2.00→1.00 (slwi/srwi 0h); `compute` 2.98→2.81 (divw 0f). |
| 2026-06-07 | 5.00 | 12.00 | 1.00 | 4.00 | 5.00 | 2.81 | 1.00 | **4.00** | **5.00** | **5.00** | + AltiVec kernels (`vadduwm`/`vmaddfp`/`vperm` → NEON `ADD.4S`/`FMLA.4S`/`TBL`). ns/insn on the M5: 2.89 / 3.12 / 2.85 (~30× the integer `alu`, like the pre-RA FP kernels). |
| 2026-06-11 | 5.00 | 12.00 | 1.00 | **1.00** | **1.00** | 2.81 | 1.00 | 4.00 | 5.00 | 5.00 | perf-sentinel check after the Machine Layer M1 wave (see dated entry below). fp-add/fp-fma 4/5→1.00 is the **P5b FP RA** landing (2026-06-07, documented in §3 text but never recorded as a table row). All other kernels byte-identical to 2026-06-07 — zero codegen drift. |
| 2026-12-09 | 5.00 | **1.00** | 1.00 | 1.00 | 1.00 | **2.64** | 1.00 | 4.00 | 5.00 | 5.00 | `acdbe238`: flag-setting ARM64 ALU (`ADDS`/`SUBS`/`NEGS`/`ADCS`/`ANDS`/`BICS`), bounded intra-block dead-CR elision, adjacent `cmp`/`rc=1` + `bc` fusion, direct `TBZ`/`TBNZ` for `bc`/`bclr`, and `dcbt`/`dcbtst` no-ops. `rc1` dropped `12.00 → 1.00 a64/op` (`-91.7%`; `0.512 → 0.104 ns/insn`, `4.92×` faster); `compute` dropped `2.81 → 2.64 a64/op`. |
| 2026-12-10 | **1.00** | 1.00 | 1.00 | 1.00 | 1.00 | **2.31** | 1.00 | 1.00* | 1.00* | 5.00 | `0a5ac363` (PR #40 / #36): live host carry + dead-`XER[CA]` lookahead (`carry-chain` `5.00 → 1.00 a64/op`, `-80%`), int ALU/divw/sraw/CR/XER sweep (`compute` `2.64 → 2.31 a64/op`, `1.50` hot), unified 24-reg `V8..V31` FP/VR RA, AltiVec FP fast path + `FPSR.QC` saturation, scalar FP dead-`FPRF` + OOL stubs, self-loop persistence, midpoint stub island + 512K/1M pools. (*Standalone `rom-harness` `av-add`/`av-fma` are marked unsupported/unscored when bridged.) |
| 2026-12-11 | **1.00** | 1.00 | 1.00 | 1.00 | 1.00 | **2.31** | 1.00 | 1.00* | 1.00* | 5.00 | `be08f383` (PR #49 / #36 Wave 2): zero-SP-drift Host RAS (`bl`/`blr`), `FPSCR[NI]==0` dead-`FPRF` NaN-only scalar FP, asymmetric `2048/512` JIT TLB + O(populated) bitmaps + `-mgeneral-regs-only` leaf fast-fill, AltiVec `VSCR[NJ]==0` spec + sink-only NaN + 1-shot `NJ==1` deopt, native `mffs`/`mtfs*`, native 128-bit NEON `vsl`/`vsr`/`vslo`/`vsro`, and `check_jit_codegen.py` golden gate (`74/74`). `rom-harness` 11/11 native (`av-fma=0.360`, `fp-add=0.731`, `fp-fma=0.837 ns/insn`). |
| 2026-12-11 | **1.00** | 1.00 | 1.00 | 1.00 | 1.00 | **2.31** | 1.00 | 1.00* | 1.00* | 5.00 | `a8a2f4ea` (PR #57 / #36 Wave 3): idle-power cleanup (`NS_GCLK_IDLE_RELAX`, `NS_USB_OHCI_QUIET`), leaf contiguous-PA page-straddle fast path (`NS_JIT_XLATE_LEAF_STRADDLE`), 4-way set-associative C-TLB (`NS_GUEST_TLB_4WAY`), and 68k arena dispatch hoisting + `bcctr` fall-through (`NS_JIT_ARENA_DISPATCH_OPT`, `NS_JIT_ARENA_BCCTR_FT`). Codegen golden gate `74/74` unchanged (`a64/op` parity). |

**`carry-chain`, `rc1`, `alu`, `fp-add`, `fp-fma`, and `shift` are now optimal at `1.00 a64/op`.**
Live Mac OS 9.2.2 G4 results for the PR #40 (`0a5ac363`), PR #49 Wave 2 (`be08f383`), PR #57 Wave 3 (`a8a2f4ea`), PR #94 Wave 5 (`aebcc451`), and the #15 Phase 4 follow-up (`phase4-issue15-ab-20261215`) campaigns are recorded below.

#### 2026-06-11 perf sentinel — post-Machine-Layer-M1 drift check

**Verdict: CLEAN — no codegen or timing drift detected.** Context: ~199 commits landed
2026-06-10/11 (machine-layer exception surfaces, MMIO bus/devices, MixedMode/syscall/FE1F
seams, JIT MMIO backpatch `ab1d008c`/`0ae3affa`). Standalone `make bench` (no emulator
boot), binary verified fresh against HEAD (`c9af7089`), 3 runs:

| kernel | ns/insn (3-run median) | spread (min–max) | a64/op | vs last recorded |
|---|---|---|---|---|
| carry-chain | 0.983 | 0.868–1.020 (run 3 cv 7.5%, NOISY-flagged) | 5.000 | a64/op identical |
| rc1 (`add.`) | 0.520 | 0.514–0.530 | 12.000 | identical |
| alu | 0.097 | 0.096–0.099 | 1.000 | identical |
| fp-add | 0.206 | 0.206–0.217 | 1.000 | identical (post-P5b FP RA) |
| fp-fma | 0.340 | 0.334–0.351 | 1.000 | identical (post-P5b FP RA) |
| compute | 0.299 | 0.292–0.304 | 2.812 | identical |
| shift | 0.096 | 0.094–0.097 | 1.000 | identical |
| av-add | 2.822 | 2.821–2.824 | 4.000 | identical; ns 2.89→2.82 (within noise) |
| av-fma | 3.096 | 3.095–3.098 | 5.000 | identical; ns 3.12→3.10 (within noise) |
| av-perm | 2.815 | 2.813–2.817 | 5.000 | identical; ns 2.85→2.82 (within noise) |

- **a64/op (deterministic, zero-noise): all 10 kernels exactly match the last recorded
  values** — no emitted-code change from the M1 wave reached these codegen paths.
- **ns/insn: at or slightly below the 2026-06-07 M5 figures** — no timing regression.
  Per-round cv% was ≤2.5% except one noisy carry-chain round (7.5%, host jitter).
- **Coverage note (what this sentinel can and cannot see):** the bench links ONLY
  `ppc-jit.cpp` + the harness (`rom-harness/Makefile` SRCS). So it covers the JIT
  codegen side of the M1 wave (the MMIO-backpatch emitters live in `ppc-jit.cpp` and
  are linked in, but only engage on faulting loads/stores — these register-only kernels
  never fault, and unchanged a64/op proves the non-MMIO emit paths are untouched). It
  CANNOT see the interp-side changes (`ppc-cpu.cpp`/`ppc-execute.cpp` newworld arms in
  `execute_syscall`/`execute_illegal`, machine layer, heartbeat `exc=` fields) — those
  are profile-gated/boot-only and not linked into this binary; any interp icache/branch
  effects need a paravirtual `make e2e` A/B, out of this sentinel's scope.
- **Baseline disposition:** no prior machine-readable baseline existed (`/tmp/bb*`
  empty; baselines are per-machine and never committed, per `docs/TESTING.md` and the
  rom-harness README). Today's run is saved as the dated baseline at
  **`/tmp/bench-baseline-2026-06-11.txt`** (`make bench BARGS=--save-baseline=…` format:
  `kernel ns a64op` per line; compare with `make bench BARGS=--compare=/tmp/bench-baseline-2026-06-11.txt`).
  /tmp is ephemeral — the durable record is this table (a64/op exact, ns medians for the M5).

### 2. Run-profile throughput (`guest-MIPS`, empirical) — `NS_JIT_PROFILE`

Wall-clock **guest-instructions/sec over a whole real run** (the "operations per second").
Representative (real chaining/everything) but wall-clock throughput is indicative only: record
load5 with it and do not wait for a quiet host or accept a change on it alone (see
[Measure work, not host time](dev/HOW-WE-WORK.md#accepting-performance-work)). The
`[JIT-RUN-PROFILE]` line also reports `a64/guest-op` (deterministic). Capture per profile
(boot / app-launch / Speedometer / Fractal-Carbon-AltiVec) at milestones.

| date | profile | guest-MIPS | block-rate | a64/guest-op | mode |
|------|---|---|---|---|---|
| 2026-06-06 | boot→Finder (ISO) | 1037 | 148M/s | 14.6 | JIT (pre-0h) |
| 2026-06-07 | boot→Finder (ISO) | 1040 | 148M/s | 14.6 | JIT (post-0h) — flat, as expected: boot is I/O/timer-bound, not compute, so 0h shift/clrlwi wins don't move it |
| 2026-06-07 | **Speedometer (compute)** | **2413** | 141M/s | **9.79** | JIT — **2.3× the boot guest-MIPS** (compute isn't I/O-bound); a64/guest-op 9.79 ≪ boot's 14.6 because Speedometer's hot blocks are large (20–163 insns) so per-block prologue/epilogue amortizes far better |
| 2026-06-07 | **Fractal Carbon** (pre-single-prec FP RA) | 1046 | 111M/s | 12.88 | JIT — ⚠️ runs its **scalar-FP path, NOT AltiVec** (#19); hot loop is **single-precision** FP (`fmuls`/`fmadds`/`fsubs`/`fnmsubs` + `fmr`, opcode 59). Unchanged by the double-only P5b MVP. |
| 2026-06-07 | **Fractal Carbon** (+ single-prec FP RA) | **1132** | 122M/s | 12.75 | JIT — single-precision FP RA conversion: **guest-MIPS +8%** (1046→1132), render 18.3→15.3s (−16.6%, but render is poll-quantized/visual-convergence → coarse; MIPS is the finer signal). The store→load-serialization win doesn't show in whole-block-weighted a64/op (12.88→12.75). Confirms the FP RA helps FC's FP-bound loop. |
| 2026-06-07 | **Fractal Carbon — AltiVec path** (`altivec true`) | 654* | 91M/s | 13.81 | JIT — ⭐ **MILESTONE: FC now runs its AltiVec kernel** (#21/#26 SOLVED). `[JIT-COMPILED-MIX] AltiVec=160`, multiple AltiVec hot blocks ~74M exec each (vs `AltiVec=0` with the pref off). This is the *structural* proof the JIT compiles+runs real-app AltiVec→NEON. **\*The MIPS figure is NOT a clean perf A/B** — the AltiVec vs FP runs weren't identically driven (FC was launched, not driven to a fixed workload), so MIPS/render aren't comparable across paths here. A controlled AltiVec-on-vs-off perf delta needs the Carbon-menu driver described below. |
| _TODO_ | boot→Finder (ISO) | — | — | — | interpreter (`NS_USE_JIT=0`) — produces no JIT profile (interpreter compiles no blocks); use Speedometer score ratio instead for the headline |

The JIT/interpreter guest-MIPS ratio is the key signal; the interpreter boot run is
pending. `a64/guest-op` includes prologue/epilogue overhead, so use it only for A/B comparison.

### 3. Speedometer 4.02 (system-level, interpreter vs JIT) — see section below

The long-running dated progression (pre-RA → post-RA → post-B1/B2/A3 → current M5) with the
interpreter floor. **Headline JIT-vs-interpreter (documented): ~1.88× overall, up to ~2.2–2.4×
on integer compute** (Dhrystones/Puzzle/Bubble) — **but only 1.29× on Math.**

**The data-driven lever — DONE (2026-06-07, P5b FP RA MVP).** Math's weak 1.29× (vs 2.2× integer) was
because the JIT had **no FP register allocator** — every FP op round-tripped the FPRs through the regs
struct. The FP RA (V16–V23, block-local, zero-copy FP arithmetic) **lifted Math to +16% (13,000 →
15,075), ≈1.89× the interpreter** — in line with integer. Microbench: `fp-add`/`fp-fma` a64/op 4/5 → 1.0
(ns/insn ~14×/~9×). Remaining FP follow-ups (still coherent via the RA-aware bridge meanwhile): convert
FP **moves** (fmr/fneg/fabs/fsel/frsp) and **memory** (lfd/lfs/stfd/stfs) to zero-copy for more; full
cross-block FP pinning later.

---

## S1 paged-MMU fast-path microbenchmark (memory-translation strategy)

> A distinct series from codegen/throughput above: this measures the **per-guest-access
> translation cost** of the candidate S1 live-MMU strategies, to decide window-arena vs
> software-MMU vs hybrid **before** wiring either into the boot. Standalone, boot-free:
> `SheepShaver/src/machine/bench_s1_fastpath.cpp` (`clang++ -O2 -std=gnu++17 …; ./bench_s1_fastpath [--csv]`).
> The fastpath-spike findings doc this pointed to was later deleted from the archive (commit
> `8dfeda43f`); remap-rate provenance survives at
> [`docs/archive/2026-06/newsheep/FINDINGS-s1-remap-rate.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep/FINDINGS-s1-remap-rate.md).
> Recorded 2026-06-15.

**Per-access (ns/access, identical pseudo-random EA stream across all three regimes per row;
M-series host, 16 KB host page, 64 Mi accesses/run, representative of 3 runs):**

| footprint (working set) | V=P baseline (NATMEM) | window arena | software-MMU | softmmu tax | window tax |
|---|---|---|---|---|---|
| 256 KB (L1/L2) | ~0.55 | ~0.49 | ~0.70 | ~+0.1 | ~0 |
| 4 MB (L2) | ~1.01 | ~1.01 | ~1.04 | ~+0.05 | ~0 |
| 64 MB (DRAM) | ~2.55 | ~2.58 | ~7.24 | ~+4.6 | ~0 |
| 256 MB (DRAM, realistic guest RAM) | ~2.78 | ~3.05–3.40 | ~7.6–9.4 | ~+4.8–6.5 | ~+0.3–0.6 |

**Remap (ns):** window re-alias `mach_vm_map(FIXED\|OVERWRITE)` ~700 ns/region (~5400–6000 ns
per 8-region txn; corroborates `test_shm_arena_multientry` M-S4); softmmu TLB full-flush ~650–715 ns.

**Reading:** window per-access ≈ V=P (a real but small ~+0.5 ns named-entry host-DTLB tax only
at large random footprints). Softmmu tax is footprint-dependent — **~+0.05 ns when the working
set fits the guest-TLB**, up to **+4.8–6.5 ns at DRAM-random (near-worst-case, 93.8% TLB miss;
real locality lands between).** The DRAM rows use a random stream = softmmu's worst case.

**Decision (HYBRID):** the [ORACLE] finding that DBAT/IBAT are **init-only (~0 re-alias/sec)**
means the window's remap cost is essentially never paid → **window for the static DBAT-covered
RAM/ROM apertures (JIT fast path), software-MMU for the SR/page-table EAs** (low rate, narrow/
local → cheap tax). The "16 remaps per context switch" worry was a misread — those are segment
reloads (SDR1 page-walk), not BAT re-aliases. **#1 open number (H1):** does the static DBAT
cover every hot JIT-touched EA? — settle via QEMU TCG-plugin differential or `NS_USE_JIT=0`
softmmu harvest before trusting the window's coverage.

---

## Boot Benchmark (ISO cold boot to Finder desktop)

| Metric | JIT (full native) | Interpreter | Ratio |
|--------|-------------------|-------------|-------|
| Boot to desktop | ~10s | ~10s | ~1.0x |
| Blocks at t=5s | 622M | 525M | 1.18x |
| Blocks at t=90s (idle) | 641M | 607M | 1.06x |
| CPU at idle desktop | 4-5% | ~5% | similar |
| Blocks compiled (unique) | 83K-85K | n/a | — |
| j2i transitions (total) | 6,136 | n/a | negligible |

### Block rate progression (blocks/5s at idle desktop)

| Time | JIT | Interpreter |
|------|-----|-------------|
| t=5 | 622M (boot burst) | 525M (boot burst) |
| t=10 | 1.2M | 55M |
| t=15 | 1.2M | 1.7M |
| t=20 | 1.2M | 1.7M |
| t=30 | 1.2M | 1.7M |

JIT boots faster (622M blocks in first 5s vs 525M) then settles to a lower idle
rate. Both reach ~4-5% CPU at idle.

### Region breakdown at desktop (t=90s)

| Region | JIT | Interpreter |
|--------|-----|-------------|
| NK (nanokernel/toolbox) | 9.7M | 10.7M |
| DR (68k emulator) | 117M (JIT-compiled) | 224M (interpreted) |
| RAM (Mac OS code) | 514M | 372M |

The JIT compiles the DR emulator natively (117M jDR blocks, 0 iDR), eliminating
the 2.4M/s JIT↔interpreter transitions that dominated the old ROM=0x460000 config.

## Comparison: ROM=0x460000 (DR interpreted) vs ROM=0x500000 (DR JIT-compiled)

| Metric | ROM=0x460000 | ROM=0x500000 | Improvement |
|--------|-------------|--------------|-------------|
| j2i transitions/s | ~2,400,000 | ~70 | 34,000x fewer |
| DR blocks JIT-compiled | 0 | 117M | — |
| Boot to desktop (HD) | ~18s | ~10s | 1.8x faster |

## Idle Desktop Characteristics

Both JIT and interpreter settle to similar CPU usage at the Finder desktop.
The JIT's advantage is primarily during boot (loading extensions) and during
active use (launching apps, scrolling, disk access) — not at idle.

## JIT Compilation Statistics

| Metric | Pre-RA (session 8) | Post-RA (session 9) |
|--------|-------------------|---------------------|
| Unique blocks compiled | ~83,000 | ~124,000 |
| Code cache size | 64 MB | 256 MB (configurable) |
| Cache flushes during boot | 1-2 | 0 |
| Opcode coverage (compile) | 100.0% | 98.4% (bcctr/isync fall to interp) |
| Fallback opcodes | icbi, isync, lwarx, stwcx., mftb, bcctr | same |
| Harness vectors | 235/235 | 257+ (`make harness-count`) |
| spcflags sync | spinlock | std::atomic |

> This table is a **historical snapshot** (session 8 = pre-2026-06-03, session 9 = 2026-06-03)
> frozen at those two points — it is not current state. Both are stale: `lwarx`/`stwcx.` gained
> native codegen in P3a (`ebba13ba0`, 2026-06-06) and are no longer fallback opcodes; the harness
> now carries 420 default vectors (`make harness-count`, current). For the current harness gate
> see [TESTING.md](TESTING.md#automated-tests-fast-run-these-on-every-change).

## NewWorld post-VM-shadow lane — the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) four-gate chain (2026-09-03)

> **Historical / retired regime (`#3510`, 2026-11-29):** This section records the
> **2026-09-03** `#1151` campaign on the now-retired **Routed Memory** post-VM-shadow lane
> (`ns_m18_vm_shadow_publish()`). Routed Memory and VM-shadow publication were retired in
> `#3509`/`#3510` (`[NW-VM-SHADOW] RETIRED`; `ns_m18_vm_shadow_active_flag` stays `0`); live
> NewWorld VM-on runs under **Coherent Memory** via `NS_M18_XLATE=1`. The four `NS_*` gates
> below and `NS_IJIT_STATS` / `NS_MMIO_SPAN_CENSUS` remain in source (`ijit` and span
> classification still execute under `XLATE`), while the VM-shadow-publish numbers here are
> historical.

This was a different regime from the OldWorld series above, and its numbers are not comparable
with them. Once the Routed NewWorld guest published its VM shadow mapping, PC-keyed JIT lookup
stopped being authoritative and the canonical lane took over; that lane was **recompiling every
guest instruction and discarding it**. Four gates — `NS_IJIT_CACHE`, `NS_MMIO_SPAN_FAST`,
`NS_MMIO_SPAN_HULL`, `NS_GDM_SPAN_ONCE` — graduated together to NewWorld-default-ON and bought
**3.03–3.25x guest instructions retired** in a fixed window, at **−87.9%** span classifications per
dispatch and **6.62–6.95x** on lane cost, with `insns_per_disp` block shape unchanged at 1.41 as
the control.

⚠ **CPU, not progress.** No boot landmark moved; the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park is byte-identical across the
change. ⚠ **It breaks comparison with every historical [#1151](https://github.com/khawkins98/NewSheep/issues/1151) measurement**, all of which were taken
with the four gates off.

⛔ **`make bench` cannot measure this path.** `rom-harness` stubs the entire MMIO bus
(`mmio_bus_active = false`, no-op read/write) and never links `mmio_bus.cpp`, so a "no change"
result from it is a non-measurement, not a negative. The instruments that *can* are `NS_IJIT_STATS`
(per-dispatch cost on `CLOCK_THREAD_CPUTIME_ID`, the metric that does not absorb a neighbour's host
load) and `NS_MMIO_SPAN_CENSUS`, put on **both** arms of an A/B so their cost cancels.

Full table, per-gate figures, controls and the two prohibitions the campaign earned:
[`planning/PERF-EVIDENCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md) §"NewWorld post-VM-shadow lane". Method:
[`planning/OPTIMIZATION-PLAN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/OPTIMIZATION-PLAN.md) §P0. Knobs:
[`../SheepShaver/docs/DIAGNOSTICS.md`](../SheepShaver/docs/DIAGNOSTICS.md).

## Methodology

Performance acceptance and boot discipline live in
[`HOW-WE-WORK.md`](dev/HOW-WE-WORK.md#accepting-performance-work) and
[`SheepShaver/tools/README-slots.md`](../SheepShaver/tools/README-slots.md):

1. **Acceptance & admission:** Measure guest work (`[READY-WORK]`, jump-cache hits,
   `SheepShaver/tools/diagnostics/ss-fastpath.py`, host instructions retired) alongside `load5` and
   `CONFIG-FP` / arm identity. Use `SheepShaver/tools/ns-boot-lock.sh shared` for count-based
   comparisons and `ns-boot-lock.sh exclusive` only for wall-clock/CPU-second timing claims
   ([HOW-WE-WORK §Boots](dev/HOW-WE-WORK.md#boots)).
2. **Automated benchmarks:** Use `make -C SheepShaver/rom-harness bench` for boot-free `a64/op`
   codegen density; `make -C SheepShaver e2e-newworld-bench` / `e2e-newworld-bench-ab` /
   `e2e-newworld-bench-profile` for NewWorld 9.2.1 (`v02.27`) Speedometer benchmarks;
   `make -C SheepShaver e2e-newworld-workload` / `e2e-newworld-workload-ab` for NewWorld 9.2.2
   (`v02.28`) app workloads (both NewWorld runners pass `measured=True` so `SlotRunner` auto-pins
   `NS_M18_GUEST_VM_OFF=1`; pin `NS_M18_GUEST_VM_OFF=1` explicitly on unpinned/manual `v02.28`
   runs comparing against pre-[#3451](https://github.com/khawkins98/NewSheep/issues/3451) VM-off baselines — see
   [TESTING.md](TESTING.md#virtual-memory-arms-in-live-newworld-tests)); and
   `make -C SheepShaver e2e-bench` / `e2e-workload` for OldWorld (ROM 1.1) Mac OS 9 Speedometer
   and app workloads ([e2e/README.md](../SheepShaver/e2e/README.md)).
3. **Slot-isolated manual runs:** Launch via `SheepShaver/tools/sheep boot --profile <name>` or
   `SheepShaver/tools/ss-slot-boot.sh --timeout <sec>` so each run owns a slot lease, private
   writable disk copy, VNC port, `<rundir>/boot.log`, and per-slot
   `NS_JIT_DIAG_LOG=<rundir>/jit_diag.log` (never a shared `/tmp` log). Never kill by process
   name (`pkill`/`killall`), and never share writable disks; let `--timeout` stop the run, or
   send `SIGTERM` only to the exact `emu_pid` in that run's slot lease so exit telemetry flushes
   cleanly. Confirm desktop/error state with `SheepShaver/tools/core/ss-visual-capture.py` /
   `ss-screen-verdict.py` (reading `DSErrCode [$AF0]` alongside pixels).

### Testing a CPU bottleneck without a full MacBench run

Start with a fixed amount of work. Use the full suite only when the question spans
multiple subsystems. For a memory access hypothesis, try this sequence.

1. **Locate the work.** Sample only while the Processor test is visible. Compare the
   sample share for each instruction family with its execution frequency. A common
   instruction can attract many samples even when each execution is cheap.
2. **Test sensitivity.** Reserve equal space at both sites in a diagnostic build.
   In the control, fill both with no-ops. At one site at a time, replace two or four
   no-ops with dependent pairs of XORs that restore the input and preserve flags.
   For example, delay the translation tag comparison result before the miss branch,
   then try the event flags at block entry. Verify the selected code actually ran.
   This measures sensitivity to *added latency at that point*. A small slowdown
   cannot bound the benefit of removing the entire lookup.
3. **Isolate the cost.** In a standalone loop over owned RAM, compare the normal
   translation hit sequence with a direct load and byte swap. Feed both the same
   shuffled addresses and verify the final values against a reference. Deliberately
   corrupt a test tag to confirm that the checked version takes the miss path.
   Try one dependent chain and several independent chains. Keep the data footprint
   fixed between arms and vary whether each chain stays on one guest page or visits
   several. Keep the direct version confined to the fixture. A live guest also needs
   permissions, invalidation, page boundaries, fault handling and device access.
4. **Compare the standalone loops.** Alternate the two versions, repeat the control
   and report retired host instructions and cycles per completed access. If the
   controls drift more than the effect, report the timing as inconclusive.
5. **Confirm in the guest.** Only test a JIT change that preserves all guest memory
   checks and fault handling. Run the affected guest subtest under the admission
   rules above. Record guest RAM, VM state, medium, display settings and host load.

The [S1 microbenchmark](#s1-paged-mmu-fast-path-microbenchmark-memory-translation-strategy)
is an earlier example of varying the working set. Its historical numbers apply only
to that fixture. Measure the current JIT separately.

### Quick commands

- **Quick A/B (no boot):**
  ```bash
  cd SheepShaver/rom-harness
  make bench BARGS=--save-baseline=/tmp/before.txt   # before a change
  # ... make your codegen change, rebuild ...
  make bench BARGS=--compare=/tmp/before.txt          # after — shows % deltas
  ```
- **In-guest Speedometer 4.02:** tracks Benchmark Mix (integer ALU), Dhrystones, and CPU score.
  Baseline (2026-06-03, Mac OS 8.6 on Apple Silicon): Benchmark Mix `634`, Dhrystones/sec `1,475K`,
  CPU score `64.2`.
- **E2E:** `make e2e` is the supported 9.2.2 boot-to-shutdown smoke (`make e2e-oldworld` runs
  softly deprecated 8.6); `make e2e-bench` / `make e2e-newworld-bench` drive Speedometer over VNC
  (see [`SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md)). `make e2e-bench` extracts
  Speedometer's report via `hfsutils` (`brew install hfsutils`) into gitignored
  `SheepShaver/e2e/artifacts/benchmark-history/` (`report.txt`/`scores.csv` + `history.csv`) and
  prints deltas (collect-and-report only; never fails the run).

## History

| Date | Config | Boot (HD) | Boot (ISO) | Notes |
|------|--------|-----------|------------|-------|
| Pre-session 7 | ROM=0x460000, chaining=0 | ~18s | ~5min | DR emulator interpreted |
| Session 7a | ROM=0x500000, chaining=1 | ~10s* | n/a | *Disk First Aid, not true desktop |
| Session 7 final | ROM=0x500000, chaining=1 | ~10s | ~10s | Full native JIT, 12 bugs fixed, both ISO and HD boot work |

## Next Steps

- [x] Boot-free codegen-density series (`a64/op`) — established 2026-06-06 (§"Tracked series" #1)
- [x] Run-profile guest-MIPS (JIT boot = 1037 MIPS) — established 2026-06-06 (#2)
- [ ] **Interpreter boot guest-MIPS** (`NS_USE_JIT=0`) — the JIT-vs-interpreter headline ratio; emulator-gated
- [x] Fresh Speedometer (JIT) — 2026-06-07, `make e2e-bench` (see below); the completion-detection
  fix this was originally blocked on has since landed
- [ ] **Fresh Speedometer (interpreter)** — blocked on a *different*, still-open bug: the harness's
  `clean_signatures` heuristic is JIT-biased and skips score extraction on a clean interpreter
  shutdown (see "Interpreter floor" note below)
- [x] **Fractal Carbon (AltiVec) run-profile** — ✅ 2026-06-07: with `altivec true`, FC runs its AltiVec
  kernel through the JIT (`[JIT-COMPILED-MIX] AltiVec=160`; see the table row above). **Remaining: a
  CONTROLLED AltiVec-on-vs-off perf A/B** (identical workload via the Carbon-menu driver) —
  the current MIPS figures aren't comparable across paths.
- [ ] **Power Fractal 1.4.1 (Carbon CFM) — absolute-GFLOPS reference** (Dauger Research). Self-reports GigaFlops, so it yields a citable number against real PowerPC hardware: **G4/450 ≈ 1.5 GFLOPS, DPG5/2GHz ≈ 13.5 GFLOPS** (single-machine). AltiVec when present but computes on single-CPU too → runs on our guest. Carbon CFM build needs OS 8.5+/CarbonLib 1.2+ (we have 1.6). Install host-side onto the apps disk like Fractal Carbon. See `docs/dev/MACOS9-STRESS-WORKLOADS.md` (AltiVec pick 1b). The "our JIT vs a real G4" headline.
- [ ] MacBench 5.0 benchmark (requires HD install)
- [ ] Application launch timing (SimpleText, TeachText)
- [ ] Compare with upstream Linux ARM64 (rcarmo/macemu-jit)
- [x] HD boot timing — ~10s, works reliably (macos86_fresh.dsk, 4GB, Mac OS 8.6)

## Speedometer 4.02 Results

### Current (2026-06-07, M5 MacBook Air, commit 0cce0942 — post P3a/0f/0h)

Fresh JIT run via `make e2e-bench` (Mac OS 9 + Speedometer disk, profiler OFF):

| Category | JIT (post-0h) | JIT + **P5b FP RA** | Δ |
|----------|-----------|-----------|---|
| CPU | 65.5 | 66.8 | +2% (noise) |
| Graphics | 43.4 | 42.9 | −1% (noise) |
| Disk | 8.9 | 8.9 | flat |
| **Math** | **13,000** | **15,075** | **+16%** |

CPU/Graphics/Disk are flat (0f/0h/P3a target boot/atomic paths, not Speedometer's
large-block compute — consistent with the a64/op analysis). **Math +16%** is the **FP
register allocator (P5b)** landing: it lifts JIT Math from ~1.29× the interpreter
(7,974) to **~1.89×** — bringing the JIT's weakest area in line with integer (2.2×),
exactly as the FP-microbench + Fractal-Carbon evidence predicted. (Boot-free corroboration:
the `fp-add`/`fp-fma` microbench dropped 4/5 → 1.0 a64/op, ns/insn ~14×/~9×.) Sane,
*improved* Math scores also confirm FP correctness on real FP code. The e2e-bench
completion-detection (merged from parent) now works — Speedometer reaches "All Done!".

**Interpreter floor (fresh M5) — BLOCKED on a harness false-negative.** `NS_USE_JIT=0`
runs the full Speedometer suite (reaches Color Benchmarks) and shuts down cleanly
("Shutdown complete", exit 0), but the harness's `clean_signatures` heuristic is
**JIT-biased** and reports the shutdown unclean, so `run_benchmark.py` takes the FAIL path
and **skips score extraction** (`if not res.ok: return`). The benchmark itself is fine —
only the verdict + extraction gating is wrong for interpreter mode. **Fix (harness/other
agent):** either make the clean-shutdown signature mode-agnostic, or move the best-effort
score extraction *before* the `res.ok` check (the code already labels it "nothing here can
flip a PASS to FAIL"). Until then the interpreter Speedometer floor is the prior-session figure
below (PR 21.485); the original measurement narrative is in the archived
[`2026-06-07 journal`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/LEARNINGS-2026-06.md#2026-06-07--interpreter-speedometer-harness-clean_signatures-is-jit-biased-→-skips-score-extraction).

### Configuration
- **Host**: macOS arm64 (Apple Silicon)
- **ROM**: OldWorld 1998-07-21 Mac OS ROM 1.1 (ROM Version $077D, 3072K)
- **Guest OS**: Mac OS 8.6 (fresh HD install, 4GB disk)
- **RAM**: 256MB
- **JIT**: Full native (ROM=0x500000, chaining=1, no skip list)
- **Reported CPU**: Power Macintosh, MC68020 (native/nominal), PowerPC Math FPU

### Pre-RA Results (session 8, PR: 40.424)

| Category | Score | Rating |
|----------|-------|--------|
| **CPU** | 62.732 | 1 |
| **Graphics** | 42.120 | 1 |
| **Disk** | 17.811 | 1 |
| **Math** | 10310.327 | 1 |
| **PR (overall)** | **40.424** | |

### Post-RA Results (session 9, 2026-06-03)

Optimizations applied: register allocator (P1), TBZ bclr (P0a), 256MB cache
(P4), trailing MOV elimination (P0f), atomic spcflags (P0d), ADCS adde/subfe
(P0b).

| Category | Best Score | Delta vs Pre-RA |
|----------|-----------|-----------------|
| **CPU** | 65.212 | +4.0% |
| **Benchmark Mix** | 638.522 | +14.3% |
| **Dhrystones/sec** | 1,478,546 | +9.6% |
| **KWhetstones/sec** | 1,557,632 | +16.2% |
| **Math** | 12,567 | +21.9% |

### Post-B1/B2/A3 Results (2026-06-04)

Additional optimizations: emit_update_cr0 cleanup (B1, 19→11 insns),
LogicalImm encoder (B2, bitmask-immediate ANDs), mullwo overflow fix (A3).

| Category | Score | Delta vs Pre-RA |
|----------|-------|-----------------|
| **CPU** | 64.776 | +3.3% |
| **Benchmark Mix** | 630.252 | +12.9% |
| **Dhrystones/sec** | 1,470,156 | +12.1% |
| **KWhetstones/sec** | 1,503,759 | +12.2% |
| **Math** | 12,261.8 | +18.9% |
| **Graphics** | 43.816 | +4.0% |
| **FP KWhetstones** | 1,564,945 | +21.3% |
| **Fast Fourier** | 403.695 | **+61.5%** |
| **Color Average** | 52.054 | +9.3% |
| **FP Average** | 293.519 | +30.5% |

FP benchmarks improved significantly — likely from reduced code cache pressure
(B2's bitmask-immediate encoding shrinks compiled blocks, keeping more FP
blocks resident).

Note: PR composite is volatile (driven by Disk/Graphics variance).  Mix and
Dhrystones are the stable integer metrics.

### Benchmark Mix (vs Quadra 605 = 1.0)

| Test | Absolute | Rating |
|------|----------|--------|
| KWhetstones/sec | 1,340,482.573 | 4558.131 |
| Dhrystones/sec | 1,310,650.344 | 75.884 |
| Towers | 0.006s | 107.187 |
| Quick Sort | 0.007s | 106.627 |
| Bubble Sort | 0.007s | 101.390 |
| Queens | 0.006s | 65.613 |
| Puzzle | 0.008s | 139.761 |
| Permutations | 0.007s | 123.411 |
| Int. Matrix | 0.003s | 240.032 |
| Sieve | 0.020s | 66.974 |
| **Mix Average** | | **558.501** |

### Color Benchmarks (vs Quadra 605 = 1.0)

| Test | Time | Rating |
|------|------|--------|
| Monochrome | 0.181s | 38.095 |
| Two Bit | 0.203s | 37.622 |
| Four Bit | 0.215s | 40.529 |
| Eight Bit | 0.221s | 48.026 |
| Sixteen Bit | 0.184s | 73.852 |
| **Average** | | **47.625** |

### FP Benchmarks (vs Quadra 650 = 1.0)

| Test | Absolute | Rating |
|------|----------|--------|
| KWhetstones/sec | 1,290,322.580 | 247.807 |
| Matrix Mult. | 0.004s | 177.216 |
| Fast Fourier | 0.001s | 249.974 |
| **Average** | | **224.999** |

### Interpreter Results (PR: 21.485)

| Category | JIT | Interpreter | JIT/Interp Ratio |
|----------|-----|-------------|------------------|
| **CPU** | 62.732 | 35.651 | **1.76x** |
| **Graphics** | 42.120 | 21.441 | **1.96x** |
| **Disk** | 17.811 | 9.380 | **1.90x** |
| **Math** | 10310.327 | 7974.433 | **1.29x** |
| **PR (overall)** | **40.424** | **21.485** | **1.88x** |

### Benchmark Mix Comparison (vs Quadra 605 = 1.0)

| Test | JIT | Interpreter | Speedup |
|------|-----|-------------|---------|
| KWhetstones/sec | 4558.131 | 2009.672 | 2.27x |
| Dhrystones/sec | 75.884 | 33.423 | 2.27x |
| Towers | 107.187 | 57.658 | 1.86x |
| Quick Sort | 106.627 | 69.467 | 1.53x |
| Bubble Sort | 101.390 | 44.822 | 2.26x |
| Queens | 65.613 | 36.445 | 1.80x |
| Puzzle | 139.761 | 59.336 | 2.36x |
| Permutations | 123.411 | 57.327 | 2.15x |
| Int. Matrix | 240.032 | 114.296 | 2.10x |
| Sieve | 66.974 | 40.414 | 1.66x |
| **Mix Average** | **558.501** | **252.286** | **2.21x** |

### Color Benchmarks Comparison

| Test | JIT Rating | Interp Rating | Speedup |
|------|-----------|---------------|---------|
| Monochrome | 38.095 | 21.333 | 1.79x |
| Two Bit | 37.622 | 21.209 | 1.77x |
| Four Bit | 40.529 | 22.753 | 1.78x |
| Eight Bit | 48.026 | 28.911 | 1.66x |
| Sixteen Bit | 73.852 | 47.867 | 1.54x |
| **Average** | **47.625** | **28.415** | **1.68x** |

### FP Benchmarks Comparison (vs Quadra 650 = 1.0)

| Test | JIT Rating | Interp Rating | Speedup |
|------|-----------|---------------|---------|
| KWhetstones/sec | 247.807 | 114.588 | 2.16x |
| Matrix Mult. | 177.216 | 105.436 | 1.68x |
| Fast Fourier | 249.974 | 83.721 | 2.99x |
| **Average** | **224.999** | **101.248** | **2.22x** |

### Summary

The PPC→ARM64 JIT delivers a **1.88x overall speedup** (PR score) over the interpreter.

| Category | Speedup | Notes |
|----------|---------|-------|
| Integer (Whetstone/Dhrystone) | 2.27x | Pure compute, biggest JIT win |
| Sorting/algorithms | 1.5-2.4x | Varies by memory access pattern |
| Graphics | 1.7-2.0x | Limited by SDL rendering overhead |
| Disk | 1.90x | Surprising — File Manager PPC overhead |
| FP | 2.2x avg, up to 3.0x | Fast Fourier shows best FP speedup |
| **Overall PR** | **1.88x** | |

Screenshots: [JIT](assets/speedometer-jit.jpg) | [Interpreter](assets/speedometer-interpreter.jpg)


## Real Hardware Comparison

### Where our JIT sits in the PowerPC lineup

| Machine | CPU | Speedometer CPU Score |
|---------|-----|-----------------------|
| Quadra 605 | 25 MHz 68LC040 | 0.88 (baseline) |
| Power Mac 6100/60 | 60 MHz 601 | 3.11 |
| iMac Rev B | 233 MHz G3 | 15.22 |
| Power Mac G3/266 | 266 MHz G3 | 21.05 |
| PowerBook G4/400 | 400 MHz G4 | 30.61 |
| Power Mac G4/450 | 450 MHz G4 | 32.80 |
| **Our JIT (Apple Silicon)** | **PPC→ARM64 JIT** | **65.21** |
| Power Mac G5/2.3 (Classic) | 2.3 GHz G5 | 81.02 |

**By CPU integer performance, our JIT performs like a real Power Mac G4 in the
700 MHz – 1 GHz range.** It sits between the G4/450 (32.8) and the G5/2.3
running Classic Mode (81.0).

### Emulator comparison

| Configuration | Overall PR | Notes |
|---------------|-----------|-------|
| SheepShaver x86 interpreter | ~7x | Baseline emulator |
| SheepShaver x86 JIT (~2010) | ~14-15x | Classic dyngen JIT |
| **Our ARM64 JIT** | **40.4x** | **2.7x faster than x86 JIT** |

### Category analysis

| Category | Our Score | Closest Real Mac | Why |
|----------|-----------|-----------------|-----|
| CPU (65.2) | G4 800MHz-1GHz class | Native ARM64 integer ops + RA |
| Disk (17.8) | Exceeds ALL real Macs (best: G5 at 5.0) | NVMe SSD vs spinning disk |
| Math (10310) | Between G4/1.8GHz and G5/2.3GHz | ARM64 FPU executes natively |
| Graphics (42.1) | No real Mac comparison | Real Macs lack 1/2/4-bit modes |

Sources: [Low End Mac Speedometer benchmarks](https://lowendmac.com/benchmarks/speedo4.shtml),
[E-Maculation emulator benchmarks](https://www.emaculation.com/doku.php/benchmarks)

---

## NewWorld Mac OS 9.2.2 Workloads & QEMU 11.0.2 Comparison

For the December 20 results, see the [RC3 source build](#december-20-rc3-source-build).
The earlier comparisons below used an Apple M5 running macOS with **Mac OS 9.2.2 (`v02.28`, G4 900 MHz default / 25 MHz
timebase, 256 MiB Coherent Memory, guest VM started)** versus **QEMU 11.0.2 (`-M mac99 -m 256 -cpu G4`)**
under `ns-boot-lock.sh exclusive --measurement`. Full arm-by-arm tables, host load, and SHA-256
parity receipts live in [`dev/MACOS9-STRESS-WORKLOADS.md`](dev/MACOS9-STRESS-WORKLOADS.md).

### iMovie 2.0.1 H.263 Export (5 s NTSC DV → CD-ROM Movie, 1024×768)

| Configuration | Bridges (AltiVec) | Host insns retired | Black-screen encode | Export wall bracket | Output vs. QEMU 11.0.2 |
|---|---:|---:|---:|---:|---|
| Pre-optimization control (`control-all`) | 89.92M | 159.23B | `4.71 s` | `7.41–8.06 s` | Byte-identical (`396,520 B`) |
| Native JIT + 900 MHz + MMIO trims (default PIO) | 6.87–7.88M (`35–36k`) | 105.82–108.32B | `2.46–2.63 s` | `4.30–4.92 s` | Byte-identical |
| Disk-DMA prototype (`abe2871f`, `NS_M18_ATA_DISK_DMA=1`, quiet host load `1.72`) | 11.08M (`5.57M`) | 91.27B | **`1.25 s`** | **`3.09–3.72 s`** | Byte-identical |
| Stage 4 combined (`39e798bd`, `NS_M18_ATA_DISK_DMA=1`, loaded host) | **5.23–5.26M (`36k`)** | **89.62–90.06B** | `2.31–2.39 s` | `4.62–5.39 s` | **Byte-identical (HFS+ verified)** |
| QEMU 11.0.2 (`-M mac99 -cpu G4`) | n/a | unmeasured | `4.48 s` | `6.20–6.64 s` | Reference (`d1c755a6...`) |

Fixed-disk MWDMA cut ATA MMIO reads by **-99.98%** (`9.99M` → `1,918–1,966`) and eliminated ~39.3k
per-sector OpenPIC IRQs, removing **400k–575k NanoKernel KCalls (-27% to -35%)** and ~16–21B host
retired instructions.

### Mac OS 9.2.2 Clean Install + Same-PID Restart (2 GiB Drive Setup Disk, `7a52c22a`)

Full end-to-end Mac OS 9.2.2 Universal clean install (`macos-922-uni.iso` → fresh 2 GiB
`Apple_Driver_ATA` disk) + Startup Disk + same-PID Restart + Setup Assistant + authentic CUDA
Powerdown, comparing PIO (`NS_M18_ATA_DISK_DMA=0`) vs. Multiword DMA (`NS_M18_ATA_DISK_DMA=1`, now
default ON):

| Metric | PIO (`=0`) | MWDMA (`=1`, default ON) | Delta |
|---|---:|---:|---:|
| Bytes written to host disk | `337,948,160 B` | **`337,948,160 B`** | Exact byte match |
| Offline HFS+ counters (`fileCount`, `folderCount`, `freeBlocks`, `VM Storage`) | baseline | **all delta `0`** (`99.93%` of 657k written sectors identical) | Clean HFS+ |
| Installer copy phase (wall / emulator CPU) | `81.97 s` / `46.62 s` | **`69.65 s` / `32.76 s`** | **`-15.0%` wall / `-29.7%` CPU** |
| Gen 1 boot from fresh disk (wall / guest ticks) | `16.28 s` / `17.7 s` | **`14.52 s` / `15.1 s`** | **`-10.8%` wall** |
| Total host insns retired (install + restart) | `1,289.66 B` | **`954.51 B`** | **`-26.0%`** (`-335.15 B`) |
| Interpreter bridges / NanoKernel `sc` / `delivered_ext` | `110.10 M` / `1.45 M` / `1.90 M` | **`62.83 M` / `609.9 k` / `244.7 k`** | **`-42.9%` / `-58.0%` / `-87.1%`** |
| ATA MMIO ops (Gen 0 install / Gen 1 boot) | `199.89 M` / `31.74 M` | **`959.6 k` / `215.7 k`** | **`-99.52%` / `-99.32%`** |

### iTunes 2.0.4 MP3 Encode (30 s AIFF → 160 kbps MP3) & AltiVec Fractal Carbon 1.3

| Workload & configuration | Bridges | Host insns retired (CPU) | Wall / guest metric | Output parity |
|---|---:|---:|---|---|
| **iTunes 2.0.4** — AltiVec off / `control-all` | 117.29M | 181.5B / 130.32B (`5.42 s`) | `8.89–9.15 s` / `6.75–7.32 s` | Byte-identical (`d8d3cbd0...`) |
| **iTunes 2.0.4** — Native JIT (default PIO disk + ATAPI DMA) | 1.94–1.98M | 59.65–60.19B (**`2.51–2.56 s`**) | **`3.73–4.31 s`** | Byte-identical |
| **iTunes 2.0.4**: Shared-bus `NS_M18_ATA_DISK_DMA=1` + `NS_M18_ATAPI_DMA=1` | 1.81M | 58.85B (`2.58 s`) | `3.79–4.37 s` (`63.9 MB` DBDMA, `0` errors) | Byte-identical |
| **iTunes 2.0.4**: PR #40 G5-class JIT (`0a5ac363`, AC power, n=2) | `12.4k` av_fb (`-98.0%`) | **34.31B** (**`2.13 s` CPU**, `-31.3%`) | `4.13–4.29 s` UI latency (`-18.0%` vs `07c6343a`) | Byte-identical MP3 (`d8d3cbd0...`) & WAV (`0fca44df...`) |
| **iTunes 2.0.4** — QEMU 11.0.2 (`-M mac99 -cpu G4`) | n/a | unmeasured | `11.34–11.66 s` (`~2.7×` slower) | `603,433 B`, PCM `SNR=55.27 dB` vs. SS |
| **Fractal Carbon 1.3** — AltiVec off → Stage 2 JIT (`4f479902`) | `2.49M` | `94.63B` | `10.9–11.0 s` → `2.3 s` (`5,744.2 MegaFlops`) | Exact canvas (`bcbc5cad...`) |
| **Fractal Carbon 1.3**: Stage 3 JIT (`0c4425c0`) / `07c6343a` base | `381.0k` av_fb | `86.31B` (`3.01 s` CPU) | `2.1–2.2 s` (`6,090–6,328 MegaFlops`, mean `6,209`) | Exact canvas (`bcbc5cad...`) |
| **Fractal Carbon 1.3**: PR #40 G5-class JIT (`0a5ac363`, AC power, n=2) | **`40.5k` av_fb (`-89.4%`)** | **`46.20B` (`1.92 s` CPU, `-46.5%` insns)** | **`1.0 s` (`13,063.5 MegaFlops`, `~33.7×` QEMU, `2.10×` `07c6343a`)** | Exact canvas (`bcbc5cad...`) |
| **Fractal Carbon 1.3** — QEMU 11.0.2 (`-M mac99 -cpu G4`) | n/a | unmeasured | `34.8 s` (`387.7 MegaFlops`) | 100% pixel-identical (all 251,441 non-cursor pixels) |

### Mac OS 9.2.2 Cold Startup (3 Interleaved Pairs, Same 2 GiB Clean-Installed Disk)

Booting fresh APFS clones of the exact same clean-installed 2 GiB Mac OS 9.2.2 disk (`Macintosh HD`,
256 MiB RAM, G4, 640×480×32, Virtual Memory on, `newworld-native-product-v0228` with Multiword DMA
default ON vs. QEMU 11.0.2 `-M mac99 -m 256 -cpu G4 -g 640x480x32`):

| Milestone (from process launch) | SheepStation (min / median / max) | QEMU 11.0.2 (min / median / max) | Relative speed |
|---|---:|---:|---:|
| Finder desktop + icons drawn | `14.53 s` / **`14.94 s`** / `15.13 s` | `30.20 s` / `30.80 s` / `31.04 s` | **`~2.1× faster`** |
| Full desktop settled (Control Strip drawn) | `16.46 s` / **`17.06 s`** / `17.06 s` | `32.92 s` / `33.81 s` / `33.88 s` | **`~2.0× faster`** |
| Host CPU time to settled desktop | **`11.69 s`** (median) | `27.12 s` (median) | **`~2.3× less CPU`** |

### Speedometer 4.02 on Mac OS 9.2.2 (Quadra 605 = 1.0, Higher Is Faster)

Exact same 2 GiB Mac OS 9.2.2 system disk (`Macintosh HD`, 256 MiB RAM, G4, 640×480×32, Virtual
Memory on), targeting writable `Macintosh HD` for the Disk subtest. Subtests reflect counterbalanced
AC-power A/B runs on Apple M5 under `ns-boot-lock.sh exclusive --measurement`: FPU/Math/Mix/Disk/16-bit
QuickDraw on `be08f383` (PR #49 / #36 Wave 2), CPU + 8-bit QuickDraw updated on **Wave 5
(`aebcc451` / `c7047ad5`, PR #94 / #15)**, and the full matched suite refreshed on **#15 Phase 4
(`phase4-issue15-ab-20261215`, `OPT` vs `origin/main` `0c9ed411` and QEMU 11.0.2)**:

| Speedometer 4.02 metric | SheepStation (`#15 Phase 4` / `aebcc451`) | QEMU 11.0.2 (`mac99`, G4) | Relative speed |
|---|---:|---:|---:|
| **FPU Benchmarks Average** | **`424.0–426.4`** (mean `425.2`) | `66.2` (`62.5–69.9`) | **`6.42× faster`** |
| **Math (main panel)** | **`22,939–23,062`** (mean `23,001`) | `5,958` (`5,403–6,512`) | **`3.86× faster`** |
| **Benchmark Mix Average** | **`904.7–917.1`** (mean `910.9`) | `309.5` (`285.4–333.7`) | **`2.94× faster`** |
| **CPU (main panel)** | **`234.5`** (`01-opt`, `Cmd+A` `n=1`; matches Wave 5 `aebcc451` `234.0`) | `195.5` (`194.6–196.4`) | **`1.20× faster`** (`+20.0%`) |
| **Disk (main panel, Macintosh HD)** | **`4.87–4.90`** (MWDMA, mean `4.89`) | `4.81` (`4.67–4.95`) | **Parity (`1.02×`)** |
| **Color 16-bit / 8-bit QuickDraw** | **`227.0–229.1`** (mean `228.05`) / **`97.9–103.3`** (mean **`100.58`**, `Cmd+G`; `93.5–93.8` in `Cmd+A`) | `180.0` (`177.7–182.4`) / `86.1` (`Cmd+G`; `94.5` in `Cmd+A`) | **`1.27× faster`** / **`1.17× faster`** (`Cmd+G`, `+8.50%` vs `0c9ed411` `92.7`) |
| Full suite wall time / host CPU | **`34.37 s`** / **`30.90 s`** | `35.99 s` / `32.50 s` | **`~1.05× faster`** |
| Cold boot to Finder (`640×480×32`) | **`13.93–14.16 s`** (mean `14.04 s`, `0a5ac363`) | `30.20–31.04 s` | **`~2.19× faster`** |

The earlier Speedometer CPU score of **234.5** comes from one full-suite run before
[#150](https://github.com/khawkins98/SheepStation/pull/150). The three new
[JIT experiments](dev/OPTIMIZATION-STATUS.md#opt-in-decisions) are off by default.
Running Bubble Sort or Sieve alone measures one part of Benchmark Mix and cannot
update the full-suite CPU score.

Note on Benchmark Mix: Whetstones dominates this average, so it is
[not a reliable comparison](#timing-and-output-checks). `KWhetstones/sec` jumped **`+47.5%`** (`3,303 → 4,872`) and FPU Whetstones
jumped **`+59.2%`** (`230.0 → 366.2`) from `27e047f8` to `be08f383`; Host RAS logged `1.07B` native
hits (`97.5%` hit rate), cutting `ilookup_ram_hits` `-91.9%` and JIT TLB fills `-43.4%`.

### Adobe Photoshop 7.0.1, Finder File Copy, CINEBENCH 2003, and MacBench 5.0 (Mac OS 9.2.2)

All measured on the same Apple M5 host under `ns-boot-lock.sh exclusive --measurement` (AC Power,
256 MiB RAM, G4, Virtual Memory on; 640×480×32 for Photoshop/Finder/CINEBENCH and **800×600×32** for
MacBench 5.0 so all four main tests including Graphics run), comparing SheepStation
(`newworld-native-product-v0228`, KeyLargo Multiword DMA default ON; CINEBENCH 2003, Photoshop 7.0.1,
and MacBench 5.0 Disk/Graphics/CD-ROM updated on Wave 3 `a8a2f4ea`, MacBench Processor quiet-host
headline retained from `be08f383`, Finder duplicate retained from prior matched runs)
against QEMU 11.0.2 (`-M mac99 -m 256 -cpu G4`):

| Workload | SheepStation | QEMU 11.0.2 (`mac99`, G4) | Relative speed | Output parity |
|---|---:|---:|---:|---|
| **CINEBENCH 2003 1-CPU render** (CINEMA 4D R8, `a8a2f4ea`) | **`350.0 CB-CPU`** (`347, 353`; `78.83 s` wall / `78.97 s` CPU, **`+6.71%`** vs. `b01f7f4c` `328.0`; zero straddle cliff) | `56 CB-CPU` (`478.8 s` wall / `474.4 s` CPU) | **`6.25×` score (`6.07×` faster)** | 100.0000% identical (all 91,500 castle pixels, `043e89839456d000`) |
| **Finder `System Folder` duplicate** (`Cmd-D`, 1,855 items, ~180 MB) | **`8.60 s`** (`7.87 s` CPU) | `18.69 s` (`18.70 s` CPU) | **`~2.17× faster`** (`2.38×` less CPU) | Identical `1,855` items on `Macintosh HD` |
| **Photoshop 7.0.1 Unsharp Mask** (`4096×4096` TIFF, `150%`, `r=5.0`, `a8a2f4ea`) | **`2.12 s`** (`2.022–2.210 s`, mean `2.116 s`, **`-4.64%`** vs. `b01f7f4c`; `1.69–1.75 s` CPU, mean `1.720 s`) | `5.03 s` (`5.05 s` CPU) | **`2.38× faster`** (`2.94×` less CPU) | 100% pixel-identical (`sha=934187b2bd2b`, `diff=6.672`) |
| **Photoshop 7.0.1 35.3 MB LZW TIFF open** (`4096×4096`, `a8a2f4ea`) | **`1.78–1.86 s`** (mean `1.82 s`, **`-10.94%`** vs. `b01f7f4c` `2.04 s`) | `4.73 s` (range `3.34–4.73 s`) | **`2.60× faster`** (vs. `4.73 s`) | Identical `6.25%` canvas |
| **Photoshop 7.0.1 cold app launch** (`a8a2f4ea`) | **`10.86–10.92 s`** (mean `10.89 s`, **`-11.59%`** vs. `b01f7f4c` `12.32 s`; boot `12.22–12.26 s`, mean `12.24 s`) | `15.28–21.69 s` (boot `30.38 s`) | **`~1.4–2.0× faster`** (`2.48×` boot) | Same Color Settings modal |
| **MacBench 5.0 CD-ROM** (`800×600×32`, `G3/300 = 1000`, `#15 Phase 4`) | **`63,882`** (`61,902–65,862`; Wave 3 `a8a2f4ea`: `68,753`) | `19,717` (`19,261–20,172`) | **`3.24× faster`** | ATAPI DMA vs. QEMU IDE CD-ROM |
| **MacBench 5.0 Disk** (`800×600×32`, `G3/300 = 1000`, `#15 Phase 4`) | **`24,378`** (`24,339–24,417`) | `8,493` (`8,155–8,830`) | **`2.87× the score`** | [KeyLargo MWDMA vs. QEMU MacIO IDE](#macbench-disk-and-dma) |
| **MacBench 5.0 Graphics** (`800×600×32`, `G3/300 = 1000`, `#15 Phase 4`) | **`32,015`** (`31,902–32,127`, **`+12.3%`** vs. Wave 3 `28,499`) | `15,529` (`15,312–15,746`) | **`2.06× faster`** | Same 800×600×32 QuickDraw suite |
| **MacBench 5.0 Processor** (`800×600×32`, integer/memory mix, `#15 Phase 4`) | **`9,494`** (`9,480–9,508`, **`+3.6%`** vs. Wave 2 `9,162`) | `5,153` (`5,133–5,172`) | **`1.84× faster`** | Same `MacBench5.toast` main suite |
| **MacBench 5.0 full 4-test suite** (wall / host CPU, `#15 Phase 4`) | **`96.74 s`** / **`58.63 s`** (`58.20–59.05 s`) | `205.26 s` / `179.31 s` | **`2.12× faster` (`3.06×` less CPU)** | All 4 main tests completed (`DSErrCode [$AF0]=0000`) |

### Campaign Work-Removed Summary (`01f07502` → `8117b98b`, PRs #16, #17, #18, #19, #20, #21, #22, #25)

All 12 live counterbalanced verification boots on `8117b98b` (`SheepShaver-final-8117b98b`, ROM
`v02.28`, 256 MiB RAM, G4, VM on, Apple M5) exited cleanly with `DSErrCode [$AF0]=0000` and
bit-identical Photoshop canvas parity (`934187b2bd2b`):

| Work-removed counter (`boot.log` mean) | MacBench 5.0 (`800×600×32`) | Speedometer 4.02 (`640×480×32`) | Photoshop 7.0.1 (`640×480×32`) |
|---|---|---|---|
| `bytes_per_site` (hot inline B/site) | `467.4 → 127.7 B` (`-72.7%`; hot `44.2 B`) | `464.3 → 116.9 B` (`-74.8%`; hot `44.3 B`) | `472.7 → 123.4 B` (`-73.9%`; hot `44.1 B`) |
| `legacy_bytes_per_site` (`refused=0`) | `298.7 → 19.5 B` (`-93.5%`) | `297.4 → 17.2 B` (`-94.2%`) | `298.0 → 19.3 B` (`-93.5%`) |
| `keyed_bytes` (compiled code volume) | `990.3 → 508.6 MB` (`-48.6%`) | `356.5 → 151.7 MB` (`-57.5%`) | `1,273.6 → 767.0 MB` (`-39.8%`) |
| `forced_flushes` (256 MB code cache) | `3 → 1` (`-66.7%`) | `1 → 0` (`-100%`, peak `61.2%`) | `4 → 3` (`-25.0%`) |
| `mirror_clears` (TLB/SR/BAT narrowing) | `837,049 → 2` (`-99.9998%`) | `320,911 → 2` (`-99.9994%`) | `577,129 → 2` (`-99.9997%`) |
| `stale_epoch` / `data_misses` | `-97.8%` / `-35.7%` | `-91.2%` / `-28.1%` | `-89.4%` / `+1.2%` |
| `fetch_admit_aperture` / `mapped` / `total` | `-94.6%` / `-59.2%` / `-73.8%` | `+21.7%` / `-43.1%` / `-5.9%` | `-3.5%` / `+91.5%` / `+76.9%` |
| `ilookup_ram.miss_front_pc` (64K front) | `8.51M → 1.57M` (`-81.5%`) | `268.9K → 116.9K` (`-56.5%`) | `1.65M → 247.6K` (`-85.0%`) |
| `[MMIO-SITE-DIRECT]` hits (`misses=0`) | `224.5K → 5.92M` (`+2,537%`) | `60.7K → 9.67M` (`+15,824%`) | `32.3K → 153.6K` (`+375%`) |
| `[XL-SEQ-COALESCE]` `ops_saved` (`refused=0`) | `297.7K` (`72.8K` upd, `24.7K` alu) | `79.9K` (`15.4K` upd, `9.7K` alu) | `552.5K` (`150.7K` upd, `37.4K` alu) |

### PR #28 Work-Removed Summary (`8117b98b` → `af988414`, XLATE Fast-Hit Tightening, Content Reuse, and 512K Chain Pool)

Measured on Apple M5 under `ns-boot-lock.sh exclusive --measurement` (Mac OS 9.2.2 Universal, ROM
`v02.28`, 256 MiB RAM, G4, guest-controlled VM on, counterbalanced `base, opt, opt, base`),
comparing PR #28 (`af988414`, `LC_UUID=CA639C9A-13BB-366E-BA78-11B6B535420F`) against merged PR #8
baseline (`8117b98b`, `LC_UUID=962AAE01-FEFB-354C-9320-F25570B02C26`, zero C++ diff vs. `main`
`fecf2bcb`). All 14 live boots (2 Step A shadow + 12 Step B A/B) exited cleanly
(`DSErrCode [$AF0]=0000`, `12/12` `JIT-FASTPATH LIVE`, `4/4` Photoshop bit-identical canvas parity
`934187b2bd2b`). Live `NS_JIT_CONTENT_REUSE=shadow` validated **`645,248 / 645,248`** reused blocks
with **`shadow_mismatch=0`** (`290,120` MacBench + `355,128` Photoshop; `would_hit` `99.83%` /
`99.90%`):

| Work-removed counter (`boot.log` 2-rep mean) | MacBench 5.0 (`800×600×32`) | Speedometer 4.02 (`640×480×32`) | Photoshop 7.0.1 (`640×480×32`) |
|---|---|---|---|
| `hot_bytes_per_site` | `44.2 → 30.2 B` (`-31.7%`) | `44.3 → 30.3 B` (`-31.6%`) | `44.2 → 30.1 B` (`-31.8%`) |
| `bytes_per_site` (total) | `127.6 → 127.6 B` (`0.0%`) | `116.8 → 124.5 B` (`+6.6%`) | `123.0 → 138.7 B` (`+12.8%`) |
| `keyed_bytes` (compiled code volume) | `507.5 → 128.5 MB` (`-74.7%`) | `150.9 → 114.5 MB` (`-24.1%`) | `779.0 → 294.1 MB` (`-62.3%`) |
| `keyed_compile_ms` | `694 → 289 ms` (`-58.4%`) | `283 → 240 ms` (`-15.2%`) | `1,073 → 554 ms` (`-48.4%`) |
| `forced_flushes` (peak 256 MB cache %) | `1 (99.8%) → 0 (52.5%)` (`-100%`) | `0 (60.9%) → 0 (47.2%)` | `3 (99.8%) → 1 (78.4%)` (`-66.7%`, thrash `1 → 0`) |
| `chain_sites_dropped` (high-water / pool) | `0 (223.0K/262K) → 0 (215.1K/524K)` | `0 (213.1K/262K) → 0 (196.5K/524K)` | `75,308 (BOUND) → 0 (315.0K/524K, -100%)` |
| `reuse_hit` / `miss_bytes` (hit rate) | `0 → 297,898 / 561` (`99.81%`) | `0 → 30,949 / 380` (`98.78%`) | `0 → 390,879 / 305` (`99.90%`) |
| `fetch_admit_mapped` | `36.43M → 36.53M` (`+0.3%`) | `6.29M → 6.50M` (`+3.4%`) | `306.95M → 5.76M` (`-98.1%`) |
| `fetch_admit_total` | `113.70M → 109.90M` (`-3.3%`) | `50.43M → 50.99M` (`+1.1%`) | `410.74M → 102.59M` (`-75.0%`) |

### PR #40 Work-Removed & Capacity Summary (`07c6343a` → `0a5ac363`, G5-Class AltiVec, Scalar FP & JIT Bloat Campaign, #36)

Measured on Apple M5 under `ns-boot-lock.sh exclusive --measurement` on verified AC power (Mac OS
9.2.2 Universal, ROM `v02.28`, 256 MiB RAM, G4, guest-controlled VM on, counterbalanced
`base, final, final, base`), comparing PR #40 tip `0a5ac363` (`LC_UUID=4D3700B8-51A5-3308-8EBF-9FC92B52A4EA`)
against `origin/main` `07c6343a` (`LC_UUID=C0C08E97-F25C-35EC-B2FA-6B5C676D7C3C`). All runs exited
cleanly with `DSErrCode [$AF0]=0000`, `JIT-FASTPATH LIVE`, visually verified score screenshots, and
100% bit-exact output parity across Fractal Carbon (`bcbc5cad...`), CINEBENCH (`043e89839456d000`),
Photoshop (`934187b2bd2b`), and iTunes MP3/WAV (`d8d3cbd0...` / `0fca44df...`):

| Benchmark (`07c6343a` → `0a5ac363`) | Primary work / capacity delta | Measured speedup |
|---|---|---|
| **AltiVec Fractal Carbon 1.3** | Retired ARM64 insns `86.31B → 46.20B` (`-46.5%`), AltiVec fallbacks `381,048 → 40,543` (`-89.4%`), `1,312` self-loop blocks | `6,208.7 → 13,063.5 MFlops` (**`+110.4%`**, `2.10×`, `1.0 s`), host CPU `-36.2%` (`3.01 → 1.92 s`) |
| **CINEBENCH 2003 (1 CPU)** | Dead-`FPRF` elision, OOL FP stubs, FP seq-coalesce, 24-reg `V8..V31` RA | `270.5 → 315.5 CB-CPU` (**`+16.6%`**, peak `319`), wall `-13.2%` (`101.5 → 88.1 s`), CPU `-13.7%` |
| **Photoshop 7.0.1 Unsharp Mask** | `pool_full_flushes 1 → 0`, `forced_flushes 1 → 0` (`328.4K/524K`), `[XL-OOL-LEGACY] blr → 0` via midpoint stubs, cold XLATE flush | Wall `2.659 → 2.146 s` (**`-19.3%`**), host CPU `2.34 → 1.72 s` (**`-26.5%`**) |
| **iTunes 2.0.4 MP3 160k** | Retired ARM64 insns `49.64B → 34.31B` (`-30.9%`), AltiVec fallbacks `623,157 → 12,418` (`-98.01%`) | Host CPU `-31.3%` (`3.11 → 2.13 s` vs. quiet `01-base`), UI latency `-18.0%` (`5.14 → 4.21 s`) |
| **MacBench 5.0 (`800×600×32`, quiet AC pair)** | `hits_arena=6.04M` (`miss_not_ram -99.6%`), `miss_code 156K → 0`, code cache `141.1 → 136.0 MB` (`-3.6%`), `1,362` self-loop blocks | Processor `8,089 → 9,294` (**`+14.9%`**), Disk `21,234 → 22,797` (**`+7.4%`**), Graphics `23,935 → 24,479` (`+2.3%`) |
| **Speedometer 4.02 (`640×480×32`)** | Code cache `126.9 → 123.0 MB` (`-3.1%`), `KWhetstones +20.6%`, `Dhrystones +23.2%` | Color 16-bit `165.9 → 185.2` (**`+11.7%`**), 8-bit `80.1 → 88.8` (**`+10.8%`**), FPU `340.2 → 363.5` (**`+6.9%`**), CPU `169.6 → 174.3` (`+2.8%`) |

### PR #49 Wave 2 Work-Removed & Performance Summary (`27e047f8` → `be08f383`, Host RAS, Scalar FP, Leaf TLB, AltiVec Spec & Shifts, #36)

Measured on Apple M5 under `ns-boot-lock.sh exclusive --measurement` on verified AC power (quiet
host load `1.32-2.95`, Mac OS 9.2.2 Universal, ROM `v02.28`, 256 MiB RAM, G4, guest-controlled VM
on, counterbalanced `base, final, final, base`), comparing PR #49 tip `be08f383`
(`LC_UUID=06CAF598-F256-36C7-A413-185EE3822A40`) against `origin/main` `27e047f8`
(`LC_UUID=E1334CBA-F89A-39AA-9F1C-A9407D21E514`). All 24 main sweep arms exited cleanly with
`DSErrCode [$AF0]=0000`, `[JIT-FASTPATH] when=exit state=LIVE`, `ras_misses_epoch=0`, visually
verified score PNGs, and 16/16 cryptographic bit-exact output parity across Fractal Carbon
(`bcbc5cad...`), CINEBENCH (`043e89839456d000`), Photoshop (`934187b2bd2b`), and iTunes MP3/WAV
(`d8d3cbd0...` / `0fca44df...`):

| Benchmark (`27e047f8` → `be08f383`) | Primary work / capacity delta | Measured speedup |
|---|---|---|
| **Speedometer 4.02 (`640×480×32`)** | Host RAS `1.07B` hits (`97.5%`), `ilookup_ram_hits -91.9%`, JIT TLB `fills -43.4%` (`1.62M` leaf fast-fills) | Mix Avg `653.7 → 814.4` (**`+24.6%`**), KWhetstones **`+47.5%`** (`3,303 → 4,872`), FPU Avg `337.7 → 392.0` (**`+16.1%`**, FPU Whet **`+59.2%`**), Color 8b/16b `+1.7%`/`+2.7%` |
| **MacBench 5.0 (`800×600×32`)** | `fetch_admit_mapped -80.8%` (`36.6M → 7.0M`, `27.7M` CopyBits shifts natively lowered), `fills -21.7%` (`3.93M` leaf), Host RAS `1.92B` hits (`97.4%`), `ram_hits -87.1%` | Graphics `24,128 → 28,130` (**`+16.6%`**), CD-ROM `56,995 → 62,969` (**`+10.5%`**), Processor `8,740 → 9,162` (`+4.8%`), Disk `22,257 → 22,972` (`+3.2%`), suite CPU `61.5 → 58.5 s` |
| **CINEBENCH 2003 (1 CPU)** | `fetch_admit_mapped -99.57%` (`313.3M → 1.36M`), `fills -60.3%` (`135.7M → 53.8M`, `20.0M` leaf), Host RAS `1.74B` hits (`98.25%`), `ram_hits -93.3%`, `cc=44.5%` | Non-straddle `03-opt`: `302.0 → 340 CB-CPU` (**`+12.6%`**), CPU `92.2 → 81.7 s` (**`-11.4%`**) (raw 2-arm mean `307.5` w/ `02-opt` `275` on `53.8M` Mac OS 9 heap-straddle lottery) |
| **Photoshop 7.0.1 Unsharp Mask** | `fills -50.2%` (`24.6M → 12.2M`, `4.97M` leaf), Host RAS `1.08B` hits (`95.1%`), `ram_hits -87.7%`, `cc=92.7%` (`0` flushes) | Unsharp CPU `1.810 → 1.725 s` (**`-4.7%`**), wall `2.20 → 2.14 s` (`-2.8%`), cold app launch `12.32 → 11.59 s` (**`-5.9%`**) |
| **AltiVec Fractal Carbon 1.3** | Retired ARM64 insns `46.58B → 42.44B` (**`-8.9%`**), AltiVec fallbacks `39.7k → 12.2k` (`-69.3%`), `fills -15.5%`, Host RAS `225M` hits (`95.6%`) | `13,063.5 → 13,498.9 MFlops` (**`+3.3%`**, `1.0 s`), host CPU `1.662 → 1.602 s` (**`-3.6%`**) |
| **iTunes 2.0.4 MP3 160k** | Zero regression on `VSCR[NJ]==1` encoder via compile-time gate + 1-shot deopt; `fills -29.3%`, AltiVec fallbacks `-22.5%`, Host RAS `257M` hits (`93.1%`) | Retired ARM64 insns `33.53B → 33.30B` (`-0.7%`), host CPU `1.338 → 1.331 s` (`-0.6%`) |

The upstream projects behind this work are credited in [`CREDITS.md`](../CREDITS.md#ideas-tests-and-research).
Review references: `dolphin-emu/dolphin#13768`, `dolphin-emu/dolphin#14278` and `dolphin-emu/dolphin#14388`.

### PR #57 Wave 3 Work-Removed, Idle-Power & Performance Summary (`b01f7f4c` → `a8a2f4ea`, Idle Power, Leaf Straddle, 4-Way C-TLB & 68k Arena Dispatch, #36)

Measured on Apple M5 under `ns-boot-lock.sh exclusive --measurement` on verified AC power (Mac OS
9.2.2 Universal, ROM `v02.28`, 256 MiB RAM, G4, guest-controlled VM on, counterbalanced
`base, final, final, base`), comparing PR #57 tip `a8a2f4ea`
(`LC_UUID=690658D9-385C-3904-BF81-187265027839`) against `origin/main` `b01f7f4c`
(`LC_UUID=C5F1BDE8-15B6-3E52-BC07-739DFB119EDD`). Every run exited with `DSErrCode [$AF0]=0000`,
visually verified score PNGs, and 100% bit-exact parity across all four cryptographic oracles
(`bcbc5cad5ee391e0...`, `043e89839456d000`, `934187b2bd2b`, `d8d3cbd0...` / `0fca44df...`):

| Benchmark (`b01f7f4c` → `a8a2f4ea`) | Primary work / capacity delta | Measured delta |
|---|---|---|
| **Finder Idle Power (120 s, `installed.dsk`, quiet `load=1.19–1.82`)** | `NS_GCLK_IDLE_RELAX=1` + `NS_USB_OHCI_QUIET=1` (`hcca-frame` writes `-74.8%`, `schedule eds -74.9%`, `naks -88.3%`, `hid-retired=1`) | `intr_wkups/s` `6,700.4 → 1,587.8/s` (**`-76.3%`**, `4.22×` fewer); `pkg_idle_wkups/s` `3,450.1 → 579.1/s` (**`-83.2%`**, `5.96×` fewer; quiescent Finder `64.9–98.5/s`, **`-97.1%` to `-98.1%`**); `Sys%` `4.54% → 2.56%` (**`-43.6%`**); quiescent Finder total CPU `10.89% → 4.03–5.08%` (**`-63.0%`** in 4-arm W3-A isolation) |
| **CINEBENCH 2003 (1 CPU, quiet `load=1.80`)** | Leaf contiguous-PA straddle fast path (`NS_JIT_XLATE_LEAF_STRADDLE`) + 4-way C-TLB (`NS_GUEST_TLB_4WAY`) + 68k arena dispatch hoisting | `328.0 → 350.0 CB-CPU` (`347, 353`, peak `353`, **`+6.71%`**, `6.25×` QEMU); wall `84.04 → 78.83 s` (**`-6.21%`**); zero straddle cliff |
| **Photoshop 7.0.1 Unsharp Mask (quiet `load=1.86`)** | `tlb misses_r` `8.05M → 1.62M` (**`-79.9%`**), `leaf_fastfill fallbacks` `9.38M → 2.96M` (**`-68.4%`**), `straddle_hits=57.9k`, `bcctr_ft_sites=123`, `sites_bclr=865` | Filter `2.219 → 2.116 s` (**`-4.64%`**, `1.72 s` CPU); cold launch `12.32 → 10.89 s` (**`-11.59%`**); TIFF open `2.04 → 1.82 s` (**`-10.94%`**) |
| **MacBench 5.0 (`800×600×32`, quiet `load=1.67`)** | 4-way C-TLB + leaf straddle + 68k arena `bcctr` fall-through + quiet OHCI | CD-ROM `63,100 → 68,753` (**`+8.96%`**, `3.44×` QEMU), Disk `23,073 → 24,756` (**`+7.29%`**, `2.78×` QEMU), Graphics `28,209 → 28,499` (`+1.03%`, `1.83×` QEMU), suite CPU `57.77 → 56.91 s`; Processor bimodal parity (`5,717` vs. `5,636`, quiet headline `9,162` retained) |
| **iTunes 2.0.4 MP3 160k (`load=1.32–3.91`)** | Retired ARM64 insns `33.24B → 32.91B` (**`-1.00%`**) | UI latency `3.219 → 3.136 s` (**`-2.58%`**, `1.33–1.41 s` CPU) |
| **AltiVec Fractal Carbon 1.3 (`load=4.2–8.8`, paired A/B)** | Retired ARM64 insns `40.37B → 40.36B` (`-4.9%` vs. Wave 2 `42.44B`) | Paired under host load: `6,302.8 → 7,535.4 MFlops` (`+19.56%`), wall `9.063 → 8.526 s` (`-5.92%`); quiet-host `13,499 MFlops` (`1.0 s`) headline retained |
| **Speedometer 4.02 (`640×480×32`, quiet `load=1.25–1.62`)** | 4-way C-TLB + 68k arena dispatch | Parity: CPU `170.85 → 171.38` (`+0.31%`), Math `22,312 → 22,386` (`+0.33%`), suite wall `34.22 → 33.81 s` (`-1.2%`), host CPU `30.56 s` |

Upstream design credits for PR #57 Wave 3: Ptolemy (`dadanobel/ptolemy`, `pt_ohci_quiet` / dadanobel,
GPL-2.0 reimplemented to spec for USB OHCI quiet batching), Dolphin Emulator Project (fastmem /
contiguous-PA straddle and 4-way TLB design study, GPL-2.0-or-later), QEMU (TCG TLB and block-chain
dispatch design study, GPL-2.0-or-later), and Box64 (`ptitSeb` and contributors, compact indirect
dispatch and hot/cold trampoline discipline, MIT). Phase 1 falsifications recorded on `#36`: 16 KiB
host page-table fastmem (`4 KiB` guest vs. `16 KiB` Apple silicon granule alias hazard + `mach_vm_map`
remap floor), direct 68k-to-ARM64 JIT (68k DR interpreter already native-compiled via PPC JIT; low
residual share vs. complexity), and arena superblock cloning (eliminated in W3-C due to L1I/BTB
pressure; replaced by zero-bloat hoisted arena dispatch + `bcctr` fall-through).

### PR #94 Wave 5 Work-Removed & Performance Summary (`8b56e11b` → `aebcc451`, Diamond Self-Loops, `mftb`/`isync` & PM4 Cache, #15)

Counterbalanced AC-power A/B packets on Apple M5 (`ns-host-lease exclusive --measurement`, 256 MiB
RAM, G4, guest VM ON, `640×480×32`, zero profiler flags) against `origin/main` (`8b56e11b`) and
QEMU 11.0.2 (`mac99`, G4). Packets: `wave5-phase5c-c7047ad5-20261213-1738` (final tip `c7047ad5`)
and `wave5-phase5c-20261213-1318` (3-way AC-power baseline `5cae053d` vs. `8b56e11b` vs. QEMU 11.0.2):

| Benchmark (`8b56e11b` → `aebcc451`) | Primary work / exit delta | Measured delta |
|---|---|---|
| **Speedometer 4.02 CPU** (`Cmd+R`, AC power, `n=2`) | `SelfLoopPlan` bounded diamond forward-skip persistence (`NS_JIT_SELF_LOOP_DIAMOND=1`, `diamond=80–81`, eliminating multi-block loop churn in hot `0x0f7d14c8 → 0x0f7d14ec` loop) | Final `c7047ad5`: `176.926 → 233.987` (**`+32.25%`**, `232.6–235.3`, **`1.16×` QEMU `202.008`**); 3-way `5cae053d`: `175.016 → 234.932` (**`+34.2%`**, **`1.163×` QEMU**) |
| **Speedometer 4.02 8-bit QuickDraw** (`Cmd+G`, AC power, `n=2`) | Native `mftb`/`mftbu` leaf trampoline (`NS_JIT_MFTB=1`, `-60.8M` exits / 30 iters) + inline empty-`cache_range` `isync` fast-skip (`NS_JIT_ISYNC_FAST=1`, `-22.3M` exits) + adaptive `pm4_present_tick()` backoff (`-25.6M` `mach_absolute_time` calls) + ATI Rage128 GART MRU/VRAM cache | Quiet 3-way `5cae053d`: `91.058 → 92.579` (**`+1.67%`**, `0.1145 s` vs. QEMU `0.1140 s` / `93.305`, **`0.992×` / within `0.5 ms` of QEMU**); final `c7047ad5`: `78.004 → 79.572` (**`+2.01%`**, `+5.9%` in contended pair) |

### #15 Phase 4 Work-Removed & Performance Summary (`0c9ed411` → `phase4-issue15`, `mftb` Pairing, 25 MHz TB & Direct-RAM PM4 2D Fast-Paths)

Counterbalanced AC-power A/B packets on Apple M5 (`ns-host-lease exclusive --measurement`, 256 MiB RAM, G4, guest VM ON, zero profiler flags, `load5=1.99–3.53 <= 4.0`) against `origin/main` (`0c9ed411`) and QEMU 11.0.2 (`mac99`, G4). Packet: `phase4-issue15-ab-20261215` (pre-red-team-bounds binary `2b1e40aad01a81b8f6394282055c470b`, followed by the 1-line unaligned `page_off <= 0xffcu` bounds guard in `dev_ati_rage128_probe.cpp`).

| Benchmark (`0c9ed411` → `phase4-issue15`) | Primary work / exit delta | Measured delta |
|---|---|---|
| **Speedometer 4.02 8-bit QuickDraw** (`Cmd+G`, `640×480×32`, AC power, `n=2`) | Exact 25 MHz `ns_to_tb` fast-path (`ns / 40u`, eliminating `__udivmodti4`) + contiguous `mftb`/`mftbu` snapshot pairing (`NS_JIT_MFTB_PAIR`, `mftb_pair=22/33`, `#1925` 32-bit `MOV Wd, W0`, `-76%` `VirtClockTB` sample share) + direct guest-RAM PM4 window + steady-state `0x9a`/`0x91` 2D fast-paths + hoisted 4 KiB IB page pointer + inline short `ati_r128_fill_span` (`bpp=1`, `<=16`) + cached BAR0 base / fast-exit writer probe (`-24%` `pm4_observe_indirect_scan` samples) | `92.704 → 100.582` (**`+8.50%`**, `97.880–103.283`, `0.1055 s` vs. `0.1145 s`, **`1.168×`** matched `QEMU` `86.112`, also beating `Wave 5` `QEMU` `93.305` and prior `97.242`) |
| **Speedometer 4.02 Full Suite** (`Cmd+A`, `640×480×32`, AC power, `n=2`) | Same `NS_JIT_MFTB_PAIR` + ATI Rage128 2D PM4 fast-paths | 8-bit QD `93.67` vs. QEMU `94.53` in the full suite, 16-bit QD `228.05` (`227.0–229.1`, **`1.27×` QEMU** `180.0`), Mix **`910.9`** (`2.94×` QEMU), FPU **`425.2`** (`6.42×` QEMU), Math **`23,001`** (`3.86×` QEMU), CPU `234.5` (`n=1`, `1.20×` QEMU `195.5`) |
| **MacBench 5.0** (`800×600×32`, AC power, `n=2`) | Same ATI Rage128 2D PM4 + `mftb` pairing suite | Graphics **`32,015`** (`31,902–32,127`, **`+12.3%`** vs. Wave 3 `28,499`, **`2.06×` QEMU** `15,529`), Processor **`9,494`** (**`1.84×` QEMU** `5,153`), Disk **`24,378`** (`2.87×`), CD-ROM **`63,882`** (`3.24×`), `96.74 s` / `58.63 s` vs. `205.26 s` / `179.31 s` (`3.06×` less CPU) |

### Ptolemy 1.0 benchmarks

**December 18–19, 2026 · Apple M5 on AC power.** We tested
[Ptolemy 1.0](https://github.com/dadanobel/ptolemy/releases/tag/v1.0-gold) with Mac OS 9.2.2,
G4 7455, 512 MiB, Radeon 9000 with Classic NDRV and user networking.
The display was 640×480×32 unless noted. Each launch used its own disk clone and
fresh NVRAM. We checked the release ZIP against its published SHA-256 digest,
used the exclusive measurement lock and recorded load with `ns-loadgate.sh`.
We excluded runs with compiler activity or a load verdict other than QUIET.
The SheepStation and QEMU results come from separate sessions.

Lower times and higher scores are better. The first three rows use medians of
the same three boots. The remaining rows use two-run means.

| Test | Ptolemy 1.0 runs | Summary |
|---|---:|---:|
| Finder | 25.074, 26.088, 27.582 | 26.09 s |
| Control Strip | 27.596, 28.560, 29.851 | 28.56 s |
| Host CPU to Control Strip | 21.620, 22.880, 24.260 | 22.88 s |
| Speedometer CPU | 367.098, 339.459 | 353.3 |
| Speedometer Disk | 4.818, 4.532 | 4.675 |
| Speedometer Math | 25882.285, 22657.465 | 24,269.9 |
| Speedometer Mix | 867.102, 898.772 | 882.9 |
| Speedometer FPU | 542.636, 550.624 | 546.6 |
| Speedometer 8-bit QuickDraw | 243.215, 248.797 | 246.0 |
| Speedometer 16-bit QuickDraw | 318.642, 354.599 | 336.6 |
| CINEBENCH 2003 (CB-CPU) | 360, 356 | 358.0 |
| Render wall time | 78.018, 78.513 | 78.27 s |
| Finder duplicate | 11.266, 11.168 | 11.22 s |
| Fractal Carbon (MFlops) | 4968.9, 4938.6 | 4,953.8 |
| Photoshop Unsharp Mask | 2.434, 2.663 | 2.55 s |
| iMovie H.263 export | 2.954, 2.976 | 2.97 s |
| iTunes 2.0.4 MP3 encode | 2.956, 3.160 | 3.06 s |
| MacBench Processor | 18538, 18545 | 18,541.5 |
| MacBench Disk | 6541, 5810 | 6,175.5 |
| MacBench Graphics | 25447, 22155 | 23,801.0 |
| MacBench CD-ROM | 31218, 32308 | 31,763.0 |

The clean install used ROM v02.28 with guest VM on. Finder requires the menu bar and Trash.
The next milestone also requires the Control Strip. Engine screenshots sampled
both at 0.25 s intervals with the ClassicBench CD attached.

Speedometer 4.02 uses a Quadra 605 as 1.0. We ran the full suite (Cmd+A) with the
benchmark disc and Macintosh HD as the writable target. We read the detailed
panels and foreground CPU panel. Compare 8-bit results with the full-suite
scores above. The standalone Cmd+G test runs separately.

CINEBENCH 2003 used one CPU and the ClassicBench disc. The wall interval includes
pointer positioning and polling for the result. We read the final panels visually
because OCR mistook some leading 3s for 5s. Both 300×305 RGB crops matched the
castle hash below.

Finder duplicated the System Folder on the clean install. Timing starts at Cmd+D and
ends when the copy dialog disappears. We verified the copy in the disk window.
AltiVec Fractal Carbon 1.3 ran from its own prepared image and disc. Its window
title reports MFlops.

For Photoshop 7.0.1 we timed Return in the Unsharp Mask dialog to the first
frame with enabled menus and a repainted canvas (4096×4096 TIFF, 150%, 5 px,
threshold 0). The 230×230 RGB preview crop matched SheepStation in both runs.
For iMovie 2.0.1 we exported the five-second DV fixture at 1024×768
using CD-ROM Movie, Medium. Timing runs from Save until the main window
returns. Both 396,520-byte movies matched the reference H.263 stream
and decoded video and audio hashes. Both tests used separate prepared disks.
Frame polling limits precision, especially on these short tasks.

On December 19, iTunes 2.0.4 converted a 30-second AIFF to a 160 kbps MP3.
We timed the Choose click to the first frame after conversion where the Converting
banner was gone and the library showed two tracks totaling 1:00.
Both 603,433-byte files matched the reference MP3 byte for byte
(SHA-256 `d8d3cbd0e53aa4b3951c18e09e2759a8c001af6c7ccd46332d7c9971171d9682`).

MacBench 5.0 ran on December 19 at 800×600 with its own CD and a fresh clone
of the installed system for each run. Scores are relative to a Power Macintosh
G3/300 at 1,000. We read all four scores from each completed main test panel.
The table above keeps the original two-run means. The medians below include a
third run, with five-minute host load ranging from 1.31 to 1.58 over 33 samples
and no compiler activity detected.

| MacBench 5.0 | Third run | Three-run median |
|---|---:|---:|
| Processor | 18,676 | 18,545 |
| Disk | 7,320 | 6,541 |
| Graphics | 19,534 | 22,155 |
| CD-ROM | 32,758 | 32,308 |

### Earlier Ptolemy sessions under different loads

On December 16, Ptolemy 1.0 rendered the CINEBENCH scene at 266 and 275 CB-CPU
(mean 270.5) under contention. Starting five-minute loads were 9.45 and 8.37.
Three boots averaged 39.7 s to Finder and 44.1 s to the Control Strip, with
starting loads of 15.00, 23.26 and 22.00. SheepStation averaged 37.0 s to Finder
in that session. The quiet nine-run repeat below covered SheepStation only.

Both Ptolemy renders matched both SheepStation renders from the same session across
the 300×305 RGB castle crop (SHA-256 `971cb0539557f803049ddd82c43518a001149f353bfccb29567dbcf7dd022dfd`).

On December 10–11, SheepStation `07c6343a` with 256 MiB reached Finder in 13.1,
13.3 and 14.2 s, and the Control Strip in 15.2, 15.2 and 16.3 s (10.0–11.4 s host CPU).
CINEBENCH scored 270.5 CB-CPU on that build.

**Earlier diagnostic only.** Ptolemy’s [Epicycle CPU core](planning/EPICYCLE-DECISION.md)
translates PowerPC to ARM64 and runs the result inside a Hypervisor.framework vCPU.
Ptolemy beta 6 exposed boot-time `PT_STATS` for
PowerPC instructions that left the vCPU. Its host interpreter
handled 250k–654k NanoKernel `sc` calls per 10 s and 582k `mtmsr`/`mtsr` operations
in the first 10 s. It spent up to 4.5 s per 10 s in the interpreter. We have no
matching 1.0 counters to explain its current boot time.

### Ptolemy 1.0 (v1.0-gold) and Quiet CINEBENCH 2003 Re-verification (2026-12-17)

Same-host comparison against [Ptolemy `v1.0-gold`](https://github.com/dadanobel/ptolemy/commit/0f2112f4686204bd01d5a381d0adaee706b013ab) (`0f2112f4`, released `2026-12-16`, `GPL-2.0-or-later`; `MacRISC2` / `7455`, 512 MiB, Radeon 9000 + `classic` NDRV, 640x480x32, `openbios-ppc-v5`) and quiet re-verification of `a8a2f4ea` (Wave 3 baseline above) versus `5722f765` on the same Mac OS 9.2.2 disk (`installed.dsk`, VM on, `ClassicBench` `.cdr` from `cinebench_2003.sit`):

| Build / Engine & Condition | `n` | CINEBENCH 2003 1-CPU (`CB-CPU`, visual) | Render Wall (median / mean) | Render CPU (mean) | Notes |
|---|---:|---|---:|---:|---|
| SheepStation `a8a2f4ea` (`NS_UI_AUTH=0`, `load5 < 2.5`) | 3 | `348, 346, 328` (median `346`, mean `340.7`) | `79.642 s` / `80.685 s` | `81.217 s` | Quiet baseline (`SheepShaver/e2e/run_cinebench_ab.py`); `fastpath=LIVE`, `0` post-init `DSErrCode [$AF0]` |
| SheepStation `5722f765` (`NS_UI_AUTH=0`, `load5 < 2.5`) | 3 | `344, 331, 345` (median `344`, mean `340.0`) | `79.609 s` / `80.688 s` | `81.297 s` | `-0.04%` median (`+0.004%` mean) wall delta vs `a8a2f4ea`; `fastpath=LIVE`, `0` post-init `DSErrCode` |
| SheepStation `5722f765` (`NS_UI_AUTH=1`, `load5 < 2.5`) | 3 | `348, 343, 345` (median `345`, mean `345.3`) | `79.557 s` / `79.202 s` | `80.100 s` | `NS_UI_AUTH=1` active; zero measurable slowdown, `fastpath=LIVE`, `0` post-init `DSErrCode` |

- **3D castle pixel parity and contention attribution.** Across all 9 interleaved runs (`A/B/C` x 3), the 300x305 castle render crop `(320, 145, 620, 450)` was bit-identical (`max_abs_diff = 0`, `sha256` `971cb0539557f803049ddd82c43518a001149f353bfccb29567dbcf7dd022dfd`). Earlier triage runs under heavy host contention (`load1 = 9.00..82.61`) had depressed SheepStation (`5722f765`) to `182..226 CB-CPU` (while Ptolemy `v1.0-gold` scored `266, 275 CB-CPU` at `103.3 s, 101.3 s` in the contended `n=2` pair); the quiet interleaved re-run confirms zero code regression between `a8a2f4ea` and `5722f765` and zero `NS_UI_AUTH=1` overhead.
- **Cold startup on `installed.dsk` (paired `n=3`, `2026-12-16`):** Under concurrent host load (`load1 = 13..42`), SheepStation (`5722f765`) reached Finder desktop in `37.028 s` median (`37.047 s` mean, `19.30 s` CPU median) and Control Strip in `39.819 s` median (`39.860 s` mean), versus Ptolemy `v1.0-gold` at `38.094 s` Finder median (`39.687 s` mean, `36.03 s` CPU median) and `43.361 s` Control Strip median (`44.108 s` mean).
- **Installer `#2524` (`Big System Morsels`) note:** Ptolemy `v1.0-gold` also reproduces the Mac OS 9.2.2 Universal installer `#2524` abort (`0/2` unpaced, `1/3` at `PT_CPU_SPEED=25`, `1/4` CD-paced; see [`dev/ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md`](dev/ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md)).
- **Not compared (3D performance).** Ptolemy `v1.0-gold` hardware 3D (Radeon 9000 RAVE/OpenGL, Voodoo 5 Glide) was not benchmarked against SheepStation's Rage 128 Pro path here. On this branch, SheepStation's Rage 128 Pro 2D/3D path adds brush 0 (`MONO_FG_BG`), general multi-rect `0x9b`, color-key `0x9c`, `WRAP`/`MIRROR`/`CLAMP_TO_EDGE`, bilinear `1/1` and `2/2`, extended `prim_tex_combine` / `CONSTANT_COLOR_C`, and face-culling/flat-shading `FPU_SETUP` verified byte-identical against the shared CPU oracle in offline tests (`test_ati_pm4_metal`, `test_dev_ati_rage128_probe`), alongside the new in-guest OS 9 RAVE/OpenGL pixel-witness harness (`RaveGlWitness`, `make -C SheepShaver e2e-ati-pixel-witness`; covered by the live Mac OS 9 RAVE/OpenGL and 1-pixel negative-control suite).

### Quake III Arena demo on the ATI games disk

`disk-ref-922` (`/Users/Shared/macemu/macos922-ref-20261229.dsk`) ships with the Quake III Arena
v1.11 demo preinstalled at `untitled:Quake 3 Demo:MacQuake3` and is now the default for
`make -C SheepShaver e2e-quake3-demo` and `make -C SheepShaver bench-quake3-demo` (no `SYSTEM=`
argument required when `disk-ref-922` is staged). The recipe below builds a custom fixture from
another ATI games disk if needed.

Use the classic Mac **v1.11 demo** (`MacQuake3Demo.bin`, about 46 MiB). The
[archived id Software demo](https://github.com/Jason2Brownlee/Quake3OfficialArchive/blob/main/bin/MacQuake3Demo.bin)
is available separately. The preparation tool verifies the installer hash and
preserves the MacBinary resource fork and Finder type when making the installer disc.

From the repository root, prepare a new local fixture based on the existing ATI
9.2.2 games disk. This needs macOS `hdiutil` and room for a copy or APFS clone.

```sh
python3 SheepShaver/e2e/prepare_quake3_demo.py \
  --system /Users/Shared/macemu/macos922-games-installed.dsk \
  --demo /path/to/MacQuake3Demo.bin \
  --output /path/to/quake3-fixture

SheepShaver/tools/ns-boot-lock.sh shared --purpose 'Prepare Quake III demo fixture' -- \
  SheepShaver/tools/sheep boot --profile newworld-ati-cursor-v0228 --gui \
  --system /path/to/quake3-fixture/quake3-system.dsk \
  --optical /path/to/quake3-fixture/quake3-setup.cdr
```

Open **Quake3 Setup**, launch **Quake 3 Demo Install**, and review the demo license.
Install the demo on the system volume, then shut down from Finder and use the
private system disk as the test fixture. Keep the fixture and installer outside
Git. The runner clones the fixture for each boot. It defaults to `untitled:Quake 3 Demo:MacQuake3`.
For another Finder path, set `--volume`, `--folder`, and `--app` through `E2E_QUAKE3_ARGS`.
Use `NATIVE_NVRAM=off` on hosts without the native NVRAM creator.

If the demo installer reports **IO Error (Bad Disk)** after a long idle period, boot
the Mac again and retry the installer promptly. In a VNC-enabled diagnostic run,
the same disc and a private copy of the affected system disk installed successfully
after a cold boot. The delayed run rejected the first optical packet command at
Install while the drive was asleep. The drive sleep and wake sequence still needs
investigation.


```sh
make -C SheepShaver e2e-quake3-demo SYSTEM=/path/to/quake3-fixture/quake3-system.dsk
make -C SheepShaver bench-quake3-demo SYSTEM=/path/to/quake3-fixture/quake3-system.dsk RUNS=3
```

The opt-in smoke target runs one `demo001` timedemo. The benchmark target takes
exclusive boot admission and reports individual guest timings and median FPS.
Both retain the same-run console frame and OCR text, `boot.log`, and `result.json`.
The run needs affirmative timing text, accepted ATI 3D primitives, and a clean
guest shutdown. A workload-period ATI primitive rejection fails the run.
Unreadable timing text alone is unmeasured. Use the same demo build,
screen mode, game graphics settings, and host load conditions for comparisons.
The FPS reports end-to-end rendering speed. Inspect rendered scenes separately
when checking visual correctness.

Initial smoke result on `c3998eeb` with the installed ATI games disk derivative, Mac OS 9.2.2
(`v02.28` ROM), 256 MiB RAM, guest-controlled Virtual Memory, and the Metal Rage 128 backend.
`MacQuake3` launched, but the display showed a largely orange frame with corrupted textures.
The live 3D trace recorded at least 65,536 `texture-state` rejections. No valid FPS baseline
was established. The trace isolates two missing Rage 128 texture states. `PRIM_TEX_CNTL_C`
format `0xf` (ARGB4444) was rejected even with supported `1/1` filtering. The `3/1`
filter tuple was also rejected with supported format `0x3` (ARGB1555). ATI's programming guide
specifies minification mode `3` as bilinear sampling in the nearest mip level and magnification
mode `1` as bilinear sampling in the largest level. These independent misses explain why
adding just one state would leave submitted draws rejected. The run also logged four `context`
rejections whose cause still needs isolation.
[ATI programming guide, tables 6-3 through 6-5](https://edbatalha.info/compaq-n610c/sdk-g04000_rage_128_software_development_guide_aug99_1403388320.pdf#page=152)

The local `feat/rage128-quake3-textures` experiment added both states to the CPU and Metal
renderers. The same installed fixture no longer emitted `texture-state` rejections in the
Quake III smoke window. The captured frame was black, four `context` rejections remained for
`SCALE_3D_CNTL=0x80000200`, and the console yielded no valid timing result. The Metal regression
fixture verifies that the new sampler chooses a single ARGB4444 mip and matches the CPU output.
A control with the existing opt-in `NS_M18_RAGE128PS_TEX_CACHE_SPLIT=1` also emitted no
primitive rejection lines, yet captured a byte-identical black frame without a timing result.

Reference trial on Apple M5 with SheepRazor v0.2.2, Mac OS 9.0, ROM 1.6, 256 MiB RAM,
AArch64 JIT, SheepRazor's OpenGLLibrary, and SLIRP. The same classic Mac demo installer
(v1.11) yielded a textured `demo001` at 640×480 and 32-bit color. The guest console dump
recorded **1,346 frames in 6.0 s, 223.7 fps** in one run. This confirms a working reference
path. The guest OS, graphics path, and networking settings differ from the SheepStation run.
The guest returned to Finder and shut down cleanly. The result and the graphics-path context
are recorded in [PR #44](https://github.com/khawkins98/SheepStation/pull/44#issuecomment-7854698721).
The [integration spike](dev/SHEEPRAZOR-OPENGL-SPIKE.md) tracks the Mac OS 9.2.2 bridge and product work.

### Quake III with Virtual Memory on

[PR #153](https://github.com/khawkins98/SheepStation/pull/153) changed how SheepStation resumes
PowerPC code after a call to a host service. With Virtual Memory on, Mac OS 9 can load
game code at addresses above the size of physical RAM. After an OpenGL call, the
interpreter could keep running that code even when the JIT could compile it.
Returning to compiled code raised the median frame rate **4.48×** in this test.

We ran Quake III Arena v1.11 `demo001` (1,346 frames, 640×480×32) on Mac OS 9.2.2,
ROM `v02.28`, 256 MiB, guest VM on, SheepStation Display and Hosted OpenGL Preview.
One test binary combined the #151 display build (`8f9e43e1`) with the #153 JIT changes.
We alternated `NS_JIT_XLATE_HIGH_VA_HANDOFF` in the order 0, 1, 0, 1.

| Return path | Individual FPS | Median FPS | Median demo time | Median interpreter cache hits |
|---|---:|---:|---:|---:|
| Earlier path (0) | 31.3, 31.2 | 31.25 | 43.05 s | 374.46 million |
| Resume compiled code (1) | 139.6, 140.2 | 139.90 | 9.60 s | 43.51 million |

Interpreter cache hits (`dcache.ir1_hits`) fell 88.4%. All four runs produced PCM
audio through SDL disk output, recorded zero rejected swaps and shut down cleanly.
The JIT fast path was live and the source disk hash stayed unchanged.
The earlier 28.05 FPS result below used a different binary. Only the two rows
above isolate the change. We did not repeat the VM-off tests in this comparison.

### SheepStation Display & Hosted OpenGL Preview Benchmarks (2026-12-20, `8f9e43e1`)

Out-of-tree validation campaign against PR #151 (`git_head=8f9e43e1729ab364eb9d12642df39a659247efc3`,
`binary_build_id=macho-loaded-v1:45c8e11573a17159c4b8d0f48ada7282200d1adb0c6c1617237015c5007456f1`)
on Apple M5 (macOS arm64), Mac OS 9.2.2 (`osVersion=0x0922`), Coherent Memory, with every timed run
serialized under `SheepShaver/tools/ns-boot-lock.sh exclusive`. Arms `1a..5` ran on `ROM v02.28`
(`newworld-native-product-v0228` / `newworld-ati-rage128ps-spike-v0228`); Arms `6a..6b` ran on
`ROM v02.27` (`newworld-audio.prefs`, `policy=hybrid`, `VM off`). Every arm logged
`JIT-FASTPATH state=LIVE (off_checks=0)`, `DSErrCode [$AF0] clean`, `nosound=false`, and live
44.1 kHz 16-bit LE stereo capture (`NS_E2E_SOUND=1`, `NS_AUDIO_OUT_RECEIPT=1`,
`SDL_AUDIODRIVER=disk`, `afinfo` exit `0`). See
[SHEEPSTATION-DISPLAY-PLAN.md](dev/SHEEPSTATION-DISPLAY-PLAN.md) and
[SHEEPRAZOR-OPENGL-SPIKE.md](dev/SHEEPRAZOR-OPENGL-SPIKE.md) for architecture and qualification scope.

| Workload | Adapter / Renderer | Res / Depth | ROM / Guest VM | Measured Result | Audio / Notes |
| --- | --- | --- | --- | --- | --- |
| **Quake III Arena v1.11** (`demo001`, 1,346 frames) | **SheepStation Display** + Hosted OpenGL Preview (SDL3 GPU/Metal) | `640×480×32` | `v02.28` / `VM off` | **`96.85` median FPS** (`98.3`, `95.4`; `10,597` swaps, `0` rejected, `1.73–1.95 ms/swap` readback) | `PASS` (44.1 kHz stereo, `5` audible bursts) |
| **Quake III Arena v1.11** (`demo001`, 1,346 frames) | **SheepStation Display** + Hosted OpenGL Preview (SDL3 GPU/Metal) | `800×600×32` | `v02.28` / `VM off` | **`71.2` FPS** (`5,658` swaps, `0` rejected, `2.18 ms/swap` readback) | `PASS` (44.1 kHz stereo, `6` audible bursts) |
| **Quake III Arena v1.11** (`demo001`, 1,346 frames) | **SheepStation Display** + Hosted OpenGL Preview (SDL3 GPU/Metal) | `640×480×32` | `v02.28` / `VM on` | **`28.05` median FPS** (`27.8`, `28.3`; `6,715` swaps, `0` rejected, `1.76–1.92 ms/swap` readback) | `PASS` (44.1 kHz stereo, `5` audible bursts) |
| **CINEBENCH 2003** (`CB-GFX` OpenGL Hardware Lighting) | **SheepStation Display** + Hosted OpenGL Preview (SDL3 GPU/Metal) | `800×600×32` | `v02.28` / `VM on` | **`1,212 CB-GFX`** (`395` swaps, `0` rejected, `29.1 s` wall) | Silent app (CINEBENCH emits no audio); score visually verified |
| **CINEBENCH 2003** (`CB-GFX` OpenGL Hardware Lighting) | **SheepStation Display** + Hosted OpenGL Preview (SDL3 GPU/Metal) | `800×600×32` | `v02.28` / `VM off` | **`913 CB-GFX`** (`292` swaps, `0` rejected, `29.9 s` wall) | Silent app (CINEBENCH emits no audio); score visually verified |
| **GLTron 0.70** (20 s active race) | **SheepStation Display** + Hosted OpenGL Preview (SDL3 GPU/Metal) | `800×600×32` | `v02.28` / `VM on` | **`321.52` swaps/s** (`6,432` in `20.01 s`, `1.08 ms` readback, `0` rejected, `0` unhandled GL selectors) | `PASS` (44.1 kHz stereo) |
| **GLTron 0.70** (20 s active race) | **SheepStation Display** + Hosted OpenGL Preview (SDL3 GPU/Metal) | `800×600×32` | `v02.28` / `VM off` | **`345.6` swaps/s** (`6,912` in `20.00 s`, `1.05 ms` readback, `0` rejected, `0` unhandled GL selectors) | `PASS` (44.1 kHz stereo) |
| **Stock 2D QuickDraw** (`QdBaselineProbe`, Wave 2, no Guest Tools) | **SheepStation Display** (`ACCEL=on`) vs. deprecated **ATI Rage 128 Pro** vs. **Standard Display** | `640×480` / `1024×768` | `v02.28` / `VM on & off` | **`~1.86B`** vs. `~3.05B` (Rage 128) vs. `~24.9B` (Standard) retired host instructions (`-92.5%` vs. Standard) | `13/13` pixel-exact equivalence checks, `32/32` `QdBaselineProbe` boots |
| **3D Ultra Pinball** (`pinball-smoke`) | **SheepStation Display** (`ACCEL=on`) vs. deprecated **Standard Display** | `640×480` | `v02.27` / `VM off` | **`3.97`** changed FPS (`128` QD2D ops, `907,286` px, `0` invalid) vs. `3.85` changed FPS (Standard) | `PASS` (4-phase mute/unmute audio parity on both) |
| **Deus Ex** (`00_Training`) | Deprecated **ATI Rage 128 Pro** (`RaveDrv`) vs. **SheepStation Display** (`SoftDrv`) | `640×480×32` | `v02.28` / `VM on` | **`16.52`** updates/s (RAVE: `754,048` accepted / `93,595` rejected PM4 draws) vs. **`1.86`** updates/s (`SoftDrv`, `415` QD2D ops) | `PASS` on both; RAVE HUD over dark world (census `rc=0` exit, no Cuda `POWERDOWN`), `SoftDrv` rendered lit/textured UNATCO training room with clean `POWERDOWN` |
| **Bugdom 1.2.1** (Level 1 Lawn) | Deprecated **ATI Rage 128 Pro** (`QD3D/RAVE`) | `640×480×32` | `v02.28` / `VM on` | `2.18` updates/s (`2,123,126` accepted / `0` rejected PM4 draws, `malformed=0`) | `PASS` (`ima4` reject `0`, timer arc advancing); 3D menu & `LEVEL 1` marching-ant intro rendered cleanly, middle 3D gameplay viewport rendered black (tracked for separate Rage 128 Pro follow-up) |

Scope notes: **Hosted OpenGL Preview** is an opt-in Guest Tools component on Apple silicon (SDL3 GPU/Metal) and pauses saved-session snapshots while enabled because host GPU contexts are process-local. Stock 2D QuickDraw acceleration covers 16-bit and 32-bit opaque rectangle fills and `srcCopy` blits (`>= 64 px`) without Guest Tools; 8-bit depths, masked/blended transfers, and complex clips fall back transparently to stock Color QuickDraw. Direct RAVE titles stay on the deprecated **ATI Rage 128 Pro** adapter in Display settings.

### Historical Real PowerPC Mac Reference (Published Era Archives)

For period context against the fastest real Mac OS 9-bootable PowerPC hardware: the fastest stock
factory Mac OS 9-bootable Mac Apple shipped was the **Power Mac G4 Mirrored Drive Doors (MDD,
FireWire 400) Dual 1.25 GHz** (August 2002; dual 1.25 GHz MPC7455, 2 MB L3 per CPU, 167 MHz DDR
bus; also offered as a BTO dual option on the 2003 MDD). Later FireWire 800 MDD towers (up to Dual
1.42 GHz) officially required Mac OS X (OS 9 via Classic or unofficial ROM patches), while
third-party 1.6 to 1.8 GHz G4 upgrades (Sonnet, OWC, Giga Designs) could boot OS 9 natively on
earlier G4 towers. Figures below are published archival benchmarks (not re-measured on vintage
hardware today; original OS versions varied between Mac OS 9 and Mac OS X on CINEBENCH 2003):

| Benchmark | SheepStation (1 emulated G4, Apple M5) | QEMU 11.0.2 (1 emulated G4, Apple M5) | Published real PowerPC Mac reference |
|---|---|---|---|
| **CINEBENCH 2003 v1** (`CB-CPU`) | **`350 CB-CPU`** (`78.8 s` mean, `347–353`, 1 CPU, `a8a2f4ea`) | `56 CB-CPU` (`478.8 s`, 1 CPU) | Single **1.0 GHz G4**: `89` (iMac G4/1.0, ComputerBase), `91` (Sonnet 1.0 GHz, Planting Field), `93` (MDD Single 1.0 GHz, Macinplay); **Power Mac G4 Dual 1.25 GHz MDD**: **`120 CB-CPU`** (1 CPU) / **`220–224 CB-CPU`** (both CPUs, `1.83×` MP scaling; XLR8YourMac, ComputerBase); **1.42 GHz G4** (1 CPU, Mac mini): `128 CB-CPU`; **Dual 1.42 GHz G4 FW800**: `107 s` MP render; **Dual 2.0 GHz G5**: **`219 CB-CPU`** (1 CPU) / `401 CB-CPU` (`51 s`, 2 CPUs; MacRumors / Bare Feats). |
| **AltiVec Fractal Carbon 1.3** (`MegaFlops`) | **`13,498.9 MegaFlops`** (`1.0 s`, 1 CPU, `be08f383`; `40.36B` insns on `a8a2f4ea`) | `388 MegaFlops` (`34.8 s`, 1 CPU) | Single-CPU G4s: **G4/450** `1,500 MFlops` (Dauger Research), **Quicksilver 733** `2,503–2,574 MFlops`, **Quicksilver 800** `2,866 MFlops`, **Quicksilver 867** `3,108–3,339 MFlops` (AppleInsider survey). Dual-CPU G4s: **Dual 1.0 GHz Xserve G4** `~6,580 MFlops` (JPL cluster), **Quicksilver Dual 1.0 GHz** `7,053 MFlops`, **Dual 1.25 GHz MDD** `~10,000 MFlops` (`1.4 s`, Macwelt), **Dual 1.42 GHz FW800** `10,800 MFlops` (Bare Feats). |
| **MacBench 5.0** (`G3/300 = 1,000`, `800×600×32`, `#15 Phase 4` / `a8a2f4ea`) | **`9,494`** CPU (`9,480–9,508`); **`24,378`** Disk; **`32,015`** Graphics; **`63,882`** CD (`68,753` on `a8a2f4ea`) | `5,153` CPU; `8,493` Disk; `15,529` Graphics; `19,717` CD | Built-in **G3/300**: `1,000` all. **Processor:** G4/400–450 Sawtooth `1,218–1,321`, Dual 533 Digital Audio `1,609` (MacsOnly), **1.53 GHz G4 upgrade** `3,714`, **Dual 2.3 GHz G5 Classic** `5,015`, **1.8 GHz 7448 G4 upgrade** `5,347` (Low End Mac / NewerTech). **Graphics:** G3 B&W + G4/400 (Rage 128) `3,365–3,558` (Macinfo.de), Dual 533 Digital Audio `4,308` (GeForce2 MX) / **`4,745`** (ATI Radeon AGP, MacsOnly). **Disk:** G4/400 HDD `1,937`, Dual 1.0 GHz MDD `3,820` (HDD) / `7,994` (OWC SSD), Dual 2.3 GHz G5 Classic `12,118`. |
| **Speedometer 4.02** (`Quadra 605 = 1.0`, `#15 Phase 4` / `aebcc451`) | **`234.5`** CPU (`01-opt`, `234.0` on `aebcc451`); **`425.2`** FPU Avg; **`23,001`** Math; **`4.89`** Disk; **`100.6`** 8-bit QD | `195.5` CPU (`194.6–196.4`); `66.2` FPU Avg; `5,958` Math; `4.81` Disk | **PowerBook G4/400** (OS 9.x): `30.5` CPU, `1,120` Math, `3.26` Disk; **G4/450** (OS 9.1): `32.8` CPU, `1,206` Math, `4.57` Disk; **Dual 1.0 GHz MDD** (OS 9.2.2): `4.61–4.79` Disk; **1.53 GHz G4 upgrade**: `93.4–93.7` CPU, `~3,900` Math; **1.8 GHz 7448 G4 upgrade** (OS 9.1): **`109.8`** CPU, `4,678` Math, `4.67` Disk; **Dual 2.3 GHz G5** (Classic): `81.0` CPU, `39,088` Math, `5.04` Disk (Low End Mac / NewerTech). |
| **Mac OS 9.2.2 cold startup** (Launch / power-on → Finder) | **`13.9–14.2 s`** (`0a5ac363`, mean `14.04 s`; `12.24 s` on Photoshop disk) | `30.2–31.0 s` (median `30.8 s`) | **Power Mac G4 Dual 1.0 GHz MDD** (2 GB RAM, native OS 9.2.2): **`47 s`** on 7200 rpm HDD and **`43 s`** on an OWC Legacy SSD on ATA-5 (`50 s` over FireWire 400, Low End Mac; includes Open Firmware POST and RAM test). |
| **iTunes / SoundJam MP3 encode** | **`~9.6×` realtime** (`1.33–1.41 s` host CPU, `3.07–3.20 s` UI latency, `32.91B` insns for 30 s AIFF, 160 kbps, `a8a2f4ea`) | `~2.6×` realtime (`11.3–11.7 s`, 160 kbps) | **PowerBook G4 867 MHz** (160 kbps): **`11.5×` realtime** (XLR8YourMac); **PowerBook G4 1.25 GHz** (iTunes 4): **`12.0×` realtime** (Macworld); OS 9 **SoundJam 2.1.1** (128 kbps): G4/450 `4.35×`, G4/500 `5.77×`, Dual G4/500 `8.56×` (Macworld Lab). |

Archival sources: [EveryMac OS 9 FAQ](https://everymac.com/mac-answers/mac-os-9-classic-support-faq/last-macs-to-boot-startup-macos-9.html),
[Faq-Mac / XLR8YourMac (2003)](https://www.faq-mac.com/2003/09/nuevos-tests-sobre-g5/),
[ComputerBase (2005)](https://www.computerbase.de/artikel/pc-systeme/apple-mac-mini-test.463/seite-9),
[Macinplay](https://macinplay.de/ati-radeon-9000-pro-mac-edition/),
[Planting Field (2005)](https://mac.planting-field.com/archives/eid220.html),
[MacRumors / XLR8YourMac G5 (2004)](https://www.macrumors.com/2004/07/02/powermac-g5-2-5ghz-benchmarks/),
[Bare Feats G4/G5 Summary (2003)](https://barefeats.com/g5sum.html),
[Dauger Research AltiVec Fractal Carbon](https://daugerresearch.com/fractals/altivecfractalcarbon.shtml) &
[JPL Xserve Cluster](https://daugerresearch.com/clusters/JPLXServes/JPLXServeClusterBenchmark.shtml),
[AppleInsider AltiVec Fractal Survey](https://forums.appleinsider.com/discussion/4079/benchmarking-survey),
[Macinfo.de MacBench 5.0 Database](https://www.macinfo.de/bench/mb5-all.html),
[MacsOnly Dual 533 Review (2001)](https://macsonly.com/article/2001/hands-on-review-of-apple-s-power-mac-g4-533dp),
[Low End Mac MDD Legacy SSD (2011)](https://lowendmac.com/2011/testing-owc-legacy-ssd-in-mirrored-drive-door-power-mac-g4/),
[Low End Mac / NewerTech 1.8 GHz 7448 (2008)](https://www.newertech.com/Static/articles/article_lowendmac_mpproc_020108.php),
[Low End Mac G5 Classic Mode (2014)](https://lowendmac.com/2014/how-fast-is-classic-mode-on-a-power-mac-g5/),
[Macworld Digital Music Superguide](https://www.macworld.com/article/170668/digitalmusicsuperguide.html) &
[Macworld Lab Dual-G4 Test (2000)](https://www.macworld.com/article/158508/28benchmark.html).

### Reproducing the Mac OS 9.2.2 vs. QEMU 11.0.2 Benchmark Suite

Lightweight recipe to recreate any of these head-to-head runs on macOS arm64:

1. **Host & media isolation:**
   - Run under `./SheepShaver/tools/ns-boot-lock.sh exclusive --measurement` on an idle host (no
     other VMs or heavy background builds).
   - Start every run from a fresh APFS copy-on-write clone (`cp -c`) of the same clean-installed
     2 GiB Mac OS 9.2.2 Drive Setup disk (`Macintosh HD`, `Apple_Driver_ATA`, Virtual Memory on)
     or `photoshop701-clean-benchmark-v2.dsk`. Never share a writable image between runs, and
     never mount guest images on the host.
2. **Matched emulator launch configs (256 MiB RAM, G4, 640×480×32):**
   - **SheepStation:** `newworld-native-product-v0228` env (`NS_M18_ATA_DISK_DMA` default ON,
     `NS_SDL_HIDE_WINDOW=1`, `ramsize 268435456`, `screen win/640/480`, `displaycolordepth 32`,
     `vncserver true`, `NS_M18_ATA_IMAGE=<clone.dsk>`, and optional `NS_M18_ATAPI_DEVICE=1` +
     `NS_M18_ATAPI_IMAGE=<disc.cdr>`).
   - **QEMU 11.0.2:** `qemu-system-ppc -M mac99 -m 256 -cpu G4 -g 640x480x32 -drive file=<clone.dsk>,format=raw,media=disk,snapshot=off [-drive file=<disc.cdr>,format=raw,media=cdrom,readonly=on] -boot c -display none -vnc 127.0.0.1:<disp>,share=ignore -qmp unix:<sock>,server=on,wait=off`.
3. **Packaging classic Mac OS 9 apps onto a shared read-only disc (host side):**
   - Extract `.sit` archives on macOS with `unar` (preserves `com.apple.FinderInfo` Type/Creator
     and `com.apple.ResourceFork` extended attributes).
   - Build an Apple Partition Map HFS+ disc master (Mac OS 9 ignores GPT):
     ```bash
     hdiutil create -fs HFS+ -layout SPUD -volname ClassicBench -srcfolder "$STAGE" -format UDTO -ov classic-bench-cd
     ```
   - Pad the resulting `.cdr` to an exact 2048-byte ATAPI sector multiple (`size % 2048 == 0`) so
     both SheepStation's ATAPI loader and QEMU mount it natively. Existing `.toast` APM/HFS images
     (such as `MacBench5.toast`) mount directly once verified 2048-byte aligned.
4. **Boundaries, parity checks, and automation gotchas:**
   - **VNC multi-boot:** `sse2e.vnc.Vnc.close()` stops `vncdotool`'s process-global Twisted
     reactor by default; pass `vnc.close(shutdown_reactor=False)` between runs and call
     `sse2e.vnc.shutdown()` once at process exit.
   - **QEMU pointer automation:** Use QMP `send-key` / `input-send-event`; for Photoshop submenus
     move in small `<= 4 px` relative steps to stay below Mac OS 9's pointer-acceleration
     threshold and avoid dark menu-highlight cursor masking.
   - **Startup time:** Time from `Popen` to Platinum menu bar + `Trash` label (`desktop_s`) and
     Control Strip top bevel `y=456..457` (`strip_s`), interleaving 3 pairs (A/B/A/B/A/B).
   - **Photoshop 7.0.1 Unsharp Mask:** Generate the deterministic 4096×4096 LZW TIFF with
     `SheepShaver/e2e/generate_photoshop_filter_fixture.py`, launch Photoshop 7.0 directly from
     `Applications (Mac OS 9)`, open via `Cmd-O`, set `Amount=150%`, `Radius=5.0`, `Threshold=0`,
     and time from `Return` until the dimmed `Image`/`Filter` menu titles return to solid black
     and the canvas repaints; verify pixel SHA-256 parity across engines.
   - **Speedometer 4.02:** Dismiss winged-Mac splash (`Return`) then shareware nag (`Esc`),
     switch the Choose Disk dialog from read-only CD to writable `Macintosh HD` (`Cmd-D`), and
     auto-dismiss the 32-bit monochrome-graphics skip alert (`Return`).
   - **CINEBENCH 2003:** Click `Rendering (1 CPU)` at `(78, 350)` (640×480), poll until `---`
     becomes `<N> CB-CPU`, and compare the rendered 3D castle crop (`(320, 145, 620, 450)`) for
     pixel parity (`max_abs_diff == 0`).
   - **MacBench 5.0:** Run at **800×600×32** (`screen win/800/600` / `-g 800x600x32`, switching
     Monitors/Control Strip to 800×600 on the shared disk) so the Graphics test runs alongside
     Processor, Disk, and CD-ROM. Scroll the License Agreement to the very bottom before clicking
     `Agree`, fill Name/Organization, and click the Stopwatch toolbar icon `(58, 98)` once
     (`Run main tests`).
   - **Finder `System Folder` duplicate:** Select `System Folder` inside `Macintosh HD`, press
     `Cmd-D`, and time from `Cmd-D` until the `Copy to "Macintosh HD"` modal (`1,855` items)
     closes.
