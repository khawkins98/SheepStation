# Doom-Inspired AArch64 JIT Instruction-Count Optimizations

**Status:** VERIFIED (Round 1 + out-of-line seq-span cold-tail split; see [Round 2 Follow-Up](#round-2-follow-up-2026-12-25-b1daca9ec--7b03bd5e), [Round 3A Follow-Up](#round-3a-follow-up-2026-12-25-3b1f73b6--3164f19a), and [Round 3B Follow-Up](#round-3b-follow-up-2026-12-26-fbfd4f2c8--7b542322) below for Round 2/3A/3B default-ON promotions, Track 3.3 same-page EBB, Track 3.4 straddle + Track 3.2 `sink_cr_mem`, and Track 3.1 `NS_JIT_PIN_R1_R2` negative-evidence removal).
**Base commit:** `4ddbd490` (`origin/main`)
**Measured branch binary (`cd881585`):** `a890d9d11041c5057236897196064f6f8f5874f34d181fc6123518ab5195171e`

## Inspiration and Credit

This optimization sweep was inspired by Tony Samaritano's engineering video,
["I Let DOOM Design Its Own CPU (from scratch)"](https://youtu.be/YTV8YVuc9YU)
(`tonysamaritano/doom-cpu`). Four ideas from that methodology translated directly to SheepStation's
PowerPC-to-AArch64 JIT (`SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp`):

1. **Let the hot instruction stream tell you what to fuse** (multi-instruction idiom fusion like
   Doom's `FixedMul` / D-extension -> `lis+ori`/`lis+addi` fusion, `mulli` strength reduction,
   direct-destination integer loads).
2. **Eliminate per-iteration inner-loop stalls and redundant state writes** (sinking the 9-insn
   PPC CR field write out of `SL_BC`/`SL_BDNZ_COND` self-loop hot paths, wiring live-NZCV into
   68k DR Arena conditional `bclr`/`bcctr` to remove CR store-to-load stalls).
3. **Coalesce memory/translation overhead across inner-loop spans** (widening `#3493`
   sequential-base XLATE coalescing to mixed load+store RMW, leading/chained update forms, and
   `rlwinm` bridging).
4. **Verify bit-exact parity on every single optimization** (exact `REGDUMP` equivalence against
   the interpreter on 1,487 opcode vectors, `NS_ICOUNT_EXACT`, mutation-tested XLATE fixtures, and
   clean `dserr_clean=True` Mac OS 9.2.2 runs).

## Summary of Implemented Optimizations

All measurements below used exact retired host instructions (`proc_pid_rusage`,
`RUSAGE_INFO_V4 -> ri_instructions`) with 100% `REGDUMP` parity against the interpreter.

| Optimization | Env Switch & Default | Mechanism | Microbenchmark Retired Host Insns (`ri_instructions`) | Offline Verification |
|---|---|---|---|---|
| **Extended XLATE Coalescing + OOL Cold Tails** | `NS_JIT_SEQ_SPAN_EXT` (default ON, `=0` rolls back) | Widens `#3493` `try_emit_seq_span_coalesce` to mixed load+store (RMW) via store-TLB probe, leading/chained update forms (`lwzu`/`stwu`/etc.), `rlwinm` bridging, direct-dest cached loads/ALU, and out-of-line `emit_seq_span_cold_tails()` deferral of the `keep:` fallback (`-14.4%` to `-21.3%` hot-path insns on seq-span golden blocks). | `rmw-4x-lwzu`: `113.1 -> 37.1`/iter (**-67.2%**)<br>`struct-rmw-rlwinm`: `56.0 -> 25.2`/iter (**-55.1%**)<br>`chained-4x-lwzu`: `57.2 -> 29.0`/iter (**-49.3%**) | `run.sh` 1487/1487; `run-xlate-fast-hit.py` 1037/1037 + mutants RED; codegen golden 74/74 |
| **Self-Loop CR Write Sinking** | `NS_JIT_SELF_LOOP_SINK_CR` (default ON, `=0` rolls back) | Sinks the 9-insn `emit_cr_field_from_nzcv_core` CR write out of `SL_BC`/`SL_BDNZ_COND` self-loop hot paths to cold `loop_exit` and `spcflags_bail` when closing `bc` uses live NZCV. | `SL_BC cmpw+blt`: **-9.29 insns/iter (-12.5% proc, -60.0% hot loop)**<br>`SL_BDNZ_COND`: **-8.88 insns/iter (-11.9%)**<br>Segmented diamond: **-8.98 insns/iter (-9.4%)** | `run.sh` 1487/1487; `run-self-loop-persist.py` 77/77 |
| **32-bit Immediate Fusion** | `NS_JIT_FUSE_IMM32` (default ON, `=0` rolls back) | Fuses same-dest `lis+ori` and `lis+addi` (`rD != 0`) from 3-4 AArch64 insns to 1-2 (`MOVZ`/`MOVN`/`MOVZ+MOVK`), preserving live NZCV carry. | Immediate-heavy loop: `24.10 -> 16.28`/iter (**-32.5%**, **-7.82 insns/iter**) | `run.sh` 1487/1487; `NS_ICOUNT_EXACT=verify` OK |
| **1-insn `emit_load_imm32` (`lo==0`)** | `NS_JIT_IMM32_LO0_OPT` (default ON, `=0` rolls back) | Emits `MOVZ Xd, #hi, LSL #16` (1 insn) instead of `MOVZ #0; MOVK #hi, LSL #16` (2 insns) when `lo16 == 0 && hi16 != 0`. Audited all ~170 callers for fixed-offset patch safety. | 4x `lis`/`addis` loop: `26.15 -> 22.09`/iter (**-15.3%**, **-4.00 insns/iter**) | `run.sh` 1487/1487; `run-xl-cross-chain.py` 80/80; `run-arena-lookup.py` PASS |
| **68k DR Arena Live-NZCV `bclr`/`bcctr`** | `NS_JIT_ARENA_LIVE_NZCV` (default ON, `=0` rolls back) | Wires `jit_live_nzcv_branch_cond` into conditional `bclr` and `bcctr` (including arena fallthrough-continuation), skipping `LDR PPCR_CR` right after storing it. | Arena `cmpwi+bgelr`: **-1.00 insn/iter (-3.3%)**<br>Combined `bgtctr+bgelr`: **-2.00 insns/iter (-4.6%)** + removes CR STL stall | `run-arena-lookup.py` PASS; `run-indirect-lookup.py` PASS |
| **Direct-Destination Integer Loads** | `NS_JIT_LOAD_DIRECT_DEST` (default ON, `=0` rolls back) | Adds `ra_reserve_store`/`ra_commit_store` so integer loads (`lwz`/`lhz`/`lbz`/`lha` + indexed/update/byte-reversed/`lwarx`) target `hD` directly, eliminating trailing `MOV hD, W1` while preserving precise fault replay and `A64IsPairedSwap`. | 8-load loop: **-8.26 insns/iter (-3.92% insns, -4.67% cycles)** | `run.sh` 1487/1487; `run-xlate-fast-hit.py` 1037/1037; `run-ea-wrap.py` 107/107 |
| **`mulli` Strength Reduction** | `NS_JIT_MULLI_STRENGTH` (default ON, `=0` rolls back) | Replaces `emit_load_imm32 + MUL` with 1-2 single-cycle 32-bit shift/add/sub ops for `0, 1, -1, +/-2^s, 2^s+1, 1-2^s, 2^s-1, (2^s+1)*2^t`. | 12-`mulli` loop: **-12.11 insns/iter (-9.65% insns, -2.35% cycles)** | `run.sh` 1487/1487; 62/62 edge-case vectors PASS |

Combined ALL-ON offline verification (`ab6b4ec9`, all 7 switches `=1` simultaneously):
- `NS_HARNESS_MODE=jit NS_HARNESS_BATCH=1 bash SheepShaver/jit-test/run.sh`: **1487/1487 PASS (`score=100`)**
- `bash SheepShaver/jit-test/run-icount.sh`: **ICOUNT-GATE PASS (0 bad, 5 declared exclusions)**
- `python3 SheepShaver/jit-test/run-self-loop-persist.py`: **77/77 PASS**
- `python3 SheepShaver/jit-test/run-xlate-fast-hit.py`: **1037/1037 PASS + all mutants RED**
- `python3 SheepShaver/jit-test/run-arena-lookup.py`: **ALL PASS**
- `python3 SheepShaver/jit-test/run-ea-wrap.py`: **107/107 PASS**

## Real-Guest Benchmarks (Single Binary `a890d9d11041` at `cd881585`)

An earlier leave-one-out Speedometer 4.02 ablation on `2b7041ef496b` (`e766836d`) showed that
`NS_JIT_LOAD_DIRECT_DEST` was a pure win (`-452 KB` code size; disabling it dropped Integer Matrix
Multiply `-16.6%`), while `NS_JIT_SEQ_SPAN_EXT`'s inline `keep:` fallback added `+290 KB` of inline
cold code that slightly depressed `FPU` and `Sieve`. Moving `keep:` to out-of-line
`emit_seq_span_cold_tails()` (`cd881585`) shrank hot code by `-14.4%` (`160 -> 137` insns) and
`-21.3%` (`164 -> 129` insns) on the two seq-span codegen golden vectors, cut `[XL-HOT-COLD] refused`
from `44 -> 0` on Speedometer 4.02, and eliminated the earlier code-layout trade-offs.

Both guest campaigns below compared **Arm OFF (all 7 switches `=0`)** vs **Arm ON (default binary,
all 7 switches `=1`)** on the exact same binary (`cd881585`,
`sha256=a890d9d11041c5057236897196064f6f8f5874f34d181fc6123518ab5195171e`).

### 1. NewWorld Speedometer 4.02 (`v02.27` / 9.2.1 `newworld-e2e`, VM-off, exclusive lease)

- **Arm:** `rom=v02.27` (`newworld-e2e`) x `VM=off` (`NS_M18_GUEST_VM_OFF=1`) x derived
  `newworld-speedometer.dsk`, slot 2, `ns-host-lease exclusive`, `6/6 BOOT-VERDICT: PASS`.
- **Schedule:** Interleaved `ON_1, OFF_1, ON_2, OFF_2, ON_3, OFF_3` (`load1` `2.44` to `3.42`,
  `load5` `2.73` to `3.15`; `ON_2` had a transient host-scheduler dip on Graphics `77.2`).
- **In-band compiler witnesses (`ON_1` vs `OFF_1`):**
  - `[XL-SEQ-COALESCE] ops_saved`: `41,270` -> **`48,543`** (**+17.6%**, `+7,273` extra XLATE probes eliminated)
  - `[XL-SEQ-COALESCE] alu_bridged`: `5,120` -> **`8,965`** (**+75.1%**)
  - `[XL-HOT-COLD] refused`: `44` -> **`0`** (`fast_hit bytes_per_site`: `141.0 -> 138.8 B`)
  - `[JIT-SELF-LOOP] sink_cr`: `0` -> **`17`** self-loops; `compile_ms`: `218 -> 216 ms`

| Speedometer 4.02 Metric | ON Median (`ON_1, ON_2, ON_3`) | OFF Median (`OFF_1, OFF_2, OFF_3`) | Median Delta | Quiet Pair `ON_3` vs `OFF_3` (`load1=2.44`) |
|---|---:|---:|---:|---:|
| **CPU** | 221.99 (`222.0, 191.5, 236.6`) | 232.00 (`219.7, 232.0, 234.8`) | -4.32% | **236.56 vs 234.81 (+0.75%)** |
| **Graphics** | 107.82 (`107.8, 77.2, 118.6`) | 115.03 (`112.4, 115.0, 118.6`) | -6.27% | **118.65 vs 118.62 (+0.02%)** |
| **Math** | **22,870.10** (`22652, 22870, 23492`) | 22,631.78 (`22632, 22747, 20856`) | **+1.05%** | **23,492.25 vs 20,856.36 (+12.64%)** |
| **Benchmark Average** | **838.31** (`780.1, 838.3, 885.6`) | 759.85 (`876.9, 759.9, 710.6`) | **+10.33%** | **885.55 vs 710.6 (+24.61%)** |
| **Integer Matrix Multiply** | **614.28** (`593.2, 614.3, 646.6`) | 547.29 (`547.3, 543.9, 570.9`) | **+12.24%** | **646.59 vs 570.9 (+13.25%)** |
| **Dhrystones** | **295.16** (`259.9, 295.9, 295.2`) | 242.94 (`268.8, 242.9, 216.8`) | **+21.49%** | **295.16 vs 216.8 (+36.14%)** |
| **KWhetstones** | **4,857.66** (`4421.8, 4857.7, 5128.8`) | 4,187.64 (`5431.9, 4187.6, 3586.9`) | **+16.00%** | **5,128.76 vs 3,586.9 (+42.99%)** |
| **Bubble Sort** | **325.96** (`319.2, 326.0, 351.8`) | 320.01 (`302.1, 320.0, 336.7`) | **+1.86%** | **351.78 vs 336.7 (+4.49%)** |
| **Towers** | **323.75** (`313.0, 323.7, 341.1`) | 321.31 (`297.6, 321.3, 337.6`) | **+0.76%** | **341.07 vs 337.6 (+1.02%)** |
| **QuickSort** | 552.38 (`552.4, 542.0, 613.4`) | 572.70 (`515.7, 572.7, 595.9`) | -3.55% | **613.45 vs 595.9 (+2.95%)** |
| **Sieve** | 385.56 (`370.7, 385.6, 400.2`) | 392.49 (`390.2, 392.5, 403.2`) | -1.77% | 400.18 vs 403.2 (-0.75%) |
| **FPU Test Average** | **416.95** (`395.9, 417.0, 428.2`) | 407.38 (`404.4, 407.4, 421.7`) | **+2.35%** | **428.23 vs 421.7 (+1.54%)** |
| **FPU F.P. Matrix Mult.** | **371.09** (`348.2, 371.4, 371.1`) | 342.94 (`341.4, 343.8, 342.9`) | **+8.21%** | **371.09 vs 342.9 (+8.21%)** |

### 2. Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) Photoshop 7.0.1 Full Lifecycle

- **Arm:** `rom=v02.28` x `VM=on` (Coherent Memory) x `photoshop701-clean-benchmark-v2.dsk`, slot 2,
  `--coherent-vmon --native-nvram off`, `2/2 PASS` (`flushes=0`, `EXIT=0`, `load5=3.47`).
- **Load-invariant in-band compiler witnesses (`cd881585`, ON vs OFF):**
  - `[XL-SEQ-COALESCE] ops_saved`: `122,160` -> **`144,865`** (**+22,705 extra XLATE probes eliminated, +18.6%**)
  - `[XL-SEQ-COALESCE] runs`: `77,305` -> **`86,826`** (**+12.3%**)
  - `[XL-SEQ-COALESCE] alu_bridged`: `22,264` -> **`34,364`** (**+54.3%**)
  - `[XL-HOT-COLD] refused`: `1,123` -> **`1,042`** (**-7.2%**); `fast_hit bytes_per_site`: `133.5 -> 131.1 B`
  - `[JIT-SELF-LOOP] sink_cr`: `0` -> **`74`** self-loops with 9-insn CR write sunk out of hot loop
  - `jit_blocks{keyed}` compile time: `773 ms` (`2.5 us/block`) -> **`714 ms`** (`2.3 us/block`, **-7.6%**)
  - Total lifecycle wall time: `86.0 s` (OFF) -> **`84.2 s`** (ON; settle-to-Finder `3.5 s -> 2.8 s`).
  - (Matches the earlier `dfc451b27e51` `4/4` counterbalanced ABBA sweep which recorded `+19.5%`
    `ops_saved`, `sink_cr=77`, and `-8.7%` to `-10.1%` shared-host wall reductions.)

### 3. Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) Quake III Arena v1.11 `demo001`

- **Arm:** `rom=v02.28` x `VM=on` (Coherent Memory) x `quake-preview-fixture-locked/system.dsk`,
  SheepStation Display + Hosted OpenGL Preview (`640x480x32`, `--runs 2 --benchmark`), slot 2,
  `ns-host-lease exclusive`, interleaved `ON_1, OFF_1, ON_2, OFF_2` (`4/4 PASS`, 8 timedemo samples).
- **FPS (`1,346` frames per sample):**
  - **ON:** `131.3, 125.2, 126.3, 123.8 FPS` (**median `125.75 FPS`**, mean `126.65 FPS`)
  - **OFF:** `137.6, 117.9, 126.4, 121.7 FPS` (**median `124.05 FPS`**, mean `125.90 FPS`)
  - **Delta:** **+1.4% median / +0.6% mean** (near-flat at 125+ FPS because SDL3/Metal Hosted OpenGL
    swaps, `~1.9 ms/swap` readback, and HLE/audio dominate frame time).
- **Load-invariant in-band compiler witnesses (`ON_1` vs `OFF_1`):**
  - `[XL-SEQ-COALESCE] ops_saved`: `103,856` -> **`184,280`** (**+80,424 extra XLATE probes eliminated, +77.4%**)
  - `[XL-SEQ-COALESCE] alu_bridged`: `24,284` -> **`51,179`** (**+110.8%**)
  - `[XL-HOT-COLD] refused`: `579` -> **`89`** (**-84.6%**); `fast_hit bytes_per_site`: `132.9 -> 128.8 B`
  - `[JIT-SELF-LOOP] sink_cr`: `0` -> **`62`** self-loops.

### 4. Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) Cold Boot to Finder

- **Arm:** `rom=v02.28` x `VM=on` (Coherent Memory) x `photoshop701-clean-benchmark-v2.dsk`, slot 2,
  `ns-host-lease exclusive`, interleaved `ON_1, OFF_1, ON_2, OFF_2, ON_3, OFF_3` (`6/6 PASS`).
- **Time to Finder desktop:**
  - **ON:** `15.645, 15.778, 15.535 s` (**median `15.645 s`**)
  - **OFF:** `15.652, 15.655, 15.651 s` (**median `15.652 s`**)
  - **Delta:** **-0.04%** (flat, confirming cold boot wall time is paced by fixed guest 60 Hz timer
    waits and driver initialization rather than compute loops).
### 5. Mac OS 9.2.2 (`v02.28`, Coherent Memory, VM-on) CINEBENCH 2003 1-CPU Render

- **Arm:** `rom=v02.28` x `VM=on` (Coherent Memory) x clean RC3 9.2.2 system disk +
  `ClassicBench.cdr`, `ns-host-lease exclusive`, `2/2 PASS` (`fastpath=LIVE`, `af0_cnt=0`).
- **Host load caveat:** Background host load sat at `load5=7.80 -> 8.80` (ON) and `8.37 -> 7.94`
  (OFF), so wall time was host-contention limited (`126.06 s / 216 CB-CPU` ON vs `126.04 s / 217
  CB-CPU` OFF vs `76.57 s / 359 CB-CPU` on an idle host).
- **Load-invariant host CPU & compiler witnesses (ON vs OFF):**
  - Render host CPU time: `124.66 s` -> **`122.39 s`** (**-1.82%**, `-2.27 s`)
  - `[XL-SEQ-COALESCE] ops_saved`: `108,993` -> **`129,537`** (**+18.8%**, `+20,544` extra XLATE probes eliminated)
  - `[XL-SEQ-COALESCE] alu_bridged`: `16,650` -> **`27,738`** (**+66.6%**)
  - `[XL-HOT-COLD] refused`: `1,628` -> **`1,588`** (`fast_hit bytes_per_site`: `134.7 -> 132.7 B`)
  - `[JIT-SELF-LOOP] sink_cr`: `0` -> **`67`** (out of `1,796` compiled `mem_loops` — motivating Round 2 Item #1)
  - JIT `compile_ms`: `858 ms` (`3.0 us/block`) -> **`720 ms`** (`2.5 us/block`, **-16.1%**).

## Existing Candidate Switch Evaluation (From `OPTIMIZATION-STATUS.md`)

On 4M-iteration Doom/Mac OS 9 inner-loop kernels (`ri_instructions`, 100% interpreter parity):
- `NS_JIT_SELF_LOOP_SEGMENTED=1`: **-15.48%** (Doom texel/span loop, 11 GPRs), **-17.93%** (wide
  filter/checksum, 13 GPRs), **-12.50%** (struct read+branch, 13 GPRs).
- `NS_JIT_SIGNED_UPDATE_DIRECT=1`: **-2.30%** (signed-update `lhau`/`lhaux` walk), **-0.31%**
  (struct read+branch, additive with segmented).
- `NS_XLATE_CROSS_PAGE_CCMP=1`: no-op in flat-RAM loops (`0.00%`); keep off pending VM-on mismatch
  telemetry.

## Remaining High-ROI Audit Backlog (Not Implemented in This PR)

1. **Pin `r1` (SP) and `r2` (TOC) across PPC-to-PPC chains** (`ppc-jit.cpp:4689-4743`): mirrors
   `NS_JIT_ARENA_PIN_GPRS` to eliminate 2-4 `LDR`/`STR` reloads per chained PPC block.
2. **`lwz+stw` `REV` cancellation on word copy loops** (dead intermediate `rT`): drops 2 cancelling
   `REV` ops per word (**-3 insns/word**, or 64-bit `LDR X`/`STR X` for pairs).
3. **16.16 Fixed-Point quad fusion (`mulhw`+`mullw`+`srwi`+`rlwimi`)**: collapses Mac OS `FixMul`
   from 5 insns (2 multiplies) to 2-3 insns (1 `SMULL` + `UBFX`).
4. **Allow `NS_JIT_SELF_LOOP_SINK_CR` on XLATE memory loops**: materialize CR on cold XLATE
   slow-exit stubs so memory-heavy `SL_BC` loops also get the -9 insn/iter win under VM-on.

## Round 2 Follow-Up (2026-12-25, `b1daca9ec` / `7b03bd5e`)

**Status:** `VERIFIED` on `perf/jit-round2` (`Gated code tip: b1daca9eceb2ee1100a5a3b7d879c6c972a7c51e`,
branched from `origin/main` `a9a14bc67` / merged `3a852b0d6`).
- **Single gated binary:** `SheepShaver/src/Unix/SheepShaver`, `sha256=7b03bd5e7bffe693a14cb7db1e71f83ceabb0d73c977755348797c3b66260aee`, `binary_build_id=macho-loaded-v1:dca6231fe9f7c971e8129dbeb6e6d91eaa44beb788f516164fa538a34542207a`. (Quiet-host A/B below ran on prior `bb2fae126a` / `86fae0c5` before the surgical `b1daca9ec` cold-exit/live-route safety fix, which adds zero hot-path instructions on default config.)
- **Branch-tip gates (`VERIFIED`):** `tools/gates.sh task-observer` (`15/15 PASS`, exit `0`, receipt `/tmp/gates.t9qvST/invocation.json`, `source_endpoint_equal=true`, `observer tool units`: `3153 executed; 16 skipped subcases NOT MEASURED`, `machine suite`: `35 ALL PASS`, `e2e-test (offline)`: `5281 passed, 28 skipped`, `e2e-test (host integration)`: `33 passed, 5309 deselected`), plain `make -C SheepShaver test-jit` (exit `0`, `1512/1512` `run.sh`, `1512/1512` `run-icount.sh` with 5 declared non-Round-2 exclusions, `74/74` codegen goldens, `11/11` switch toggles in `run-r1-r2-switches.py`, `1037/1037` `run-xlate-fast-hit.py`, `4 arms x 11 cases` `run-xlate-stwcx.py` incl. `rev_cancel_dsi_*`, `drop_slow_rev` mutant RED `9/9`), `check_claim_references.py`, and `env_inventory.py check` (1,080 in-scope `NS_*` controls, 1,085 source anchors, 292 printer anchors).

### Shipped Default-ON Round 2 Optimizations (`=0` Rollback)

| Item | Env Switch & Default | Mechanism & Offline / Pixel Evidence (`VERIFIED`) |
|---|---|---|
| **Segmented Self-Loops** | `NS_JIT_SELF_LOOP_SEGMENTED` (promoted default ON, `=0` rollback) | Segments wide integer/memory self-loops to persist hot GPRs across sub-spans (`segmented=4` Cold Boot, `5` Photoshop lifecycle, `7` Photoshop Unsharp Mask). Offline retired instructions (`ri_instructions`): **-40.70%** (`seg-pure-14gpr`), **-35.76%** (`seg-mem-12gpr`). `segmented-poll iter=5/6` interrupt delivery/recovery PASS; Photoshop 7.0.1 Unsharp Mask `9.2.2 x v02.28 x Coherent Memory x VM-on` pixel-reference bit-exact (`dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e`, `max=0` diff). |
| **Direct Signed-Update Loads** | `NS_JIT_SIGNED_UPDATE_DIRECT` (promoted default ON, `=0` rollback) | Targets `hD` directly in `lhau`/`lhaux` (`SXTH` into allocated guest slot), eliminating trailing `MOV hD, W1`. Offline `ri_instructions`: **-2.53%** (`18.22 -> 18.00 a64/op`) on 8M `lhau`+`lhaux` loop; `run-ea-wrap.py` 107/107 PASS; Photoshop 7.0.1 Unsharp Mask VM-on pixel-reference bit-exact (`dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e`). |
| **Scalar Dead-`rT` `REV` Cancellation** | `NS_JIT_REV_CANCEL` (new default ON, `=0` rollback) | Cancels byte-swap `REV` pairs on adjacent `(lwz\|lwzu) rT + (stw\|stwu) rT` copies (including `try_emit_seq_span_coalesce` `fast_path` pairs) when intra-block liveness proves `rT` is dead after the store and `rT != rDst` (`rT != rSrc` for `lwzu`). Preserves `a64_mmio_decode.h` (`RAW_LOAD` mode 3 + raw `STR` mode 1), tracks pending raw `rT` through terminal `k_def` (reloading/swapping via `rev_host_reg == 0xffu` on `k_def` load XLATE slow exits so DSI `0x300` sees architectural BE `rT`), refuses `guest_dsi_live_route_enabled()`, `ns_core99_native_engine_active()`, `jit_pointer_chase_armed`, `wp4_native_site`, and `NS_JIT_XLATE_COLD_FLUSH=0`, and fail-closes on `!compile_one(...)`. Restores architectural byte-swapped `RSTATE.gpr[rT]` via `XlColdEntry` / `XlWrapSlowColdEntry` (`rev_gpr_plus1`) on `stw`/`stwu` XLATE slow exits. 2M 16-pair copy microbenchmark (`run-rev-cancel.py`): **-6.14% to -6.18%** (`63.93M-64.31M` `ri_instructions`, **31.96-32.15 insns/iter** saved); mutant `drop_slow_rev` RED 9/9; 6 `rev_cancel_*` vectors PASS in `run.sh`; `run-xlate-stwcx.py` 4 arms x 11 cases + `rev_cancel_dsi_*` PASS. 64-bit `LDR X`/`STR X` pairing was **DROPPED** (`VERIFIED` Phase 1 telemetry: only `2.08M` contiguous 64-bit pairs in CINEBENCH 2003, `1.43M` in Photoshop 7.0.1, `526k` in Cold Boot). |
| **`NS_JIT_EXIT_CENSUS=1` `TBZ` Fix + Track C (`#179`) Hardening** | No user opt-out (bugfix + tests) | Added `&& !jit_exit_census_armed()` to `xl_cold_entry_max_bytes()` (`ppc-jit.cpp`) matching `emit_xl_slow_exit_body()` and `xl_wrap_slow_cold_entry_max_bytes()`, fixing the `TBZ imm14` overflow abort (`EXIT=134`) on `9.2.2 x v02.28 x Coherent Memory x VM-on` with `NS_JIT_EXIT_CENSUS=1` (regression test `exit-census-tbz` in `run-xlate-fast-hit.py`). Track C (`#179`) added vectors for all 9 `mulli` emit shapes (`0, 1, -1, +2^s, 2^s+1, 2^s-1, (2^s+1)*2^t, -2^s` incl. `-32768`, `1-2^s`) + fallback + `divwo`/`addmeo`/`subfzeo` (`1512/1512` `run.sh`, `ICOUNT-GATE PASS`), plus `11/11` switch toggle parity/activation checks in `run-r1-r2-switches.py` (`23 arms x 33 vectors`). |

### Quiet-Host Interleaved A/B on Gated Binary (`bb2fae126a`, `86fae0c5`, `VERIFIED`)

- **Arm & setup:** `9.2.2` (`[SYSV] osVersion=0x0922`) x `v02.28` x Coherent Memory (`[ARCHITECTURE] architecture=coherent ... rom=v02.28 vm=on`) x Guest VM-on (`[VM-STATE] policy=guest-controlled` / `state=guest-controlled`, `newworld-native-product-v0228`, `photoshop701-clean-benchmark-v2.dsk` private APFS clone per boot), `ns-host-lease exclusive` + `ns-loadgate.sh wait` (`load5` in `1.94` to `2.90`), single gated binary `sha256=86fae0c5e1b07011eb5613d378ee053f6c0687f3fc554d92e4af14d54c3ebb8b` (`binary_build_id=macho-loaded-v1:721578649eaf64fe3bdce0ee9463d9eff9811728bff8e32769d2e57b23acf6d7`).
- **Arms (`n=2` `C,T,C,T` per workload):** **Arm C** (Control = Round 1 / `origin/main` baseline: `NS_JIT_SELF_LOOP_SEGMENTED=0`, `NS_JIT_SIGNED_UPDATE_DIRECT=0`, `NS_JIT_REV_CANCEL=0`; `NS_JIT_PIN_R1_R2` unset = default OFF) vs **Arm T** (Treatment = Round 2 shipped defaults, all unset). Every run (`12/12`) verified `verdict=PASS`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, and `[JIT-PIN-R1R2] armed=0`.

| Workload (`n=2` `C,T,C,T`) | Metric | Arm C Median | Arm T Median | Delta (C -> T) | Per-Boot Verdicts & `load5` |
|---|---|---:|---:|---:|---|
| **Cold Boot to Finder** | `[READY-INSN]` `ri_instructions` | `287,471,076,174` | `285,275,882,223` | **-0.76% (-2.20B)** | Run 1 C: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.90->2.73`<br>Run 2 T: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.73->2.86`<br>Run 3 C: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.86->2.77`<br>Run 4 T: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.77->2.66` |
| | `ready_ticks` | `1104.5` | `1093.5` | -1.00% (`-11.0 ticks`) | |
| | `ready_wall_s` (`[READY-WALL]`) | `17.400 s` | `17.600 s` | +1.15% (`+0.200 s`) | |
| | `[READY-INSN]` `ri_cycles` | `49,494,828,424` | `50,049,538,693` | +1.12% | |
| **Photoshop 7.0.1 Unsharp Mask** (`--native-nvram on`) | `ri_instructions` (pre-shutdown) | `1,256,364,986,587` | `1,250,960,799,446` | **-0.43% (-5.40B)** | Run 1 C: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.86->2.33`<br>Run 2 T: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.30->2.17`<br>Run 3 C: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.17->2.25`<br>Run 4 T: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.25->2.26` |
| | `launch_s` | `13.745 s` | `13.360 s` | **-2.80% (-0.385 s)** | Bit-exact `dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e` across 4/4 runs (`pixel_rms=0.39482121151541494`). |
| | `filter_s` / `doc_s` / `quit_s` | `3.108 s` / `60.417 s` / `3.143 s` | `3.165 s` / `60.702 s` / `3.148 s` | +1.84% / +0.47% / +0.15% | |
| **CINEBENCH 2003 1-CPU** | Render `ri_instructions` | `2,077,111,975,960` | `2,066,860,961,527` | **-0.49% (-10.25B)** | Run 1 C: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.28->2.21`<br>Run 2 T: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.21->2.05`<br>Run 3 C: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.05->2.14`<br>Run 4 T: `verdict=PASS shutdown=clean dserr=clean fastpath=LIVE load5=2.13->1.94` |
| | Total `ri_instructions` (pre-SD) | `2,534,074,313,855` | `2,521,458,614,427` | **-0.50% (-12.62B)** | Bit-exact `castle_crop_sha256=971cb0539557f803049ddd82c43518a001149f353bfccb29567dbcf7dd022dfd` (`max_abs_diff=0`) across 4/4 runs; `jcc` `83.7-83.9 MB` (`cold_bps=126.2-126.3 B`) on both arms. |
| | `CB-CPU` score | `356.5` | `353.0` | -0.98% (`-3.5`) | |
| | Render `wall_s` / `cpu_s` | `77.723 s` / `77.860 s` | `78.397 s` / `78.590 s` | +0.87% / +0.94% | |

### Investigated and Kept OFF / Experimental / Parked / Dropped

- **Experimental, kept default OFF (`NS_JIT_PIN_R1_R2=1` opt-in, `VERIFIED`):** Phase 1 telemetry (`cb-telem`) measured `7.34B` `r1+r2` RSTATE `LDR`/`STR` ops in CINEBENCH 2003 (`581.5M` Photoshop, `320.6M` Cold Boot). Pinning `r1`->`W6` and `r2`->`W7` across non-arena PPC-to-PPC chains kept all 8 callee-saved RA slots (`x21..x28`), passed `12/12` offline cases in `run-pin-r1-r2.py`, and cut `ri_instructions` by **-6.69%** (`540,250,730 -> 504,088,725`) on a 4M x 3-block `r1`/`r2` chain microbenchmark. However, quiet-host CINEBENCH 2003 ablation (`dcea4399b7` / `5395a41f`) proved `+5.5 MB` `jcc` code-cache bloat (`83.7 -> 89.2 MB`, `[XL-HOT-COLD] cold_bps` `126.3 -> 133.7 B`) and a `360 -> 357` (`336` on `jRAM=24M` spill) score regression, so `74963f4a1` flipped the default OFF. **Round 3 reopen path:** avoid unconditional prologue/cold-tail `W6`/`W7` emission in blocks that do not touch `r1`/`r2` or cross via `emit_ilk_ram_stub` / `chain_code` without bloating every XLATE cold exit.
- **Experimental, kept default OFF (`NS_XLATE_CROSS_PAGE_CCMP`, `VERIFIED`):** Phase 1 telemetry (`NS_SCOUT_XL_CROSS_TELEM=1`) on `9.2.2 x v02.28 x Coherent Memory x VM-on` measured early key-mismatch rates of **0.286%** (Photoshop 7.0.1, `99.232%` pass) and **0.392%** (Cold Boot, `99.552%` pass) against a `20.0%` break-even threshold. Uninstrumented `n=2` Photoshop lifecycle A/B showed `-0.74%` mean `ri_instructions` (`-1.28%`, `-0.20%`), but exact counter conservation puts the net host work saved at `+63.9M` insns (`0.0086%` of `740B` total insns), which sits in the noise floor; fixed the stale `instruments.yaml` source anchor to `ppc-jit-mem.cpp:ns_xl_cross_ccmp_enabled`.
- **PARKED (`NS_JIT_SELF_LOOP_SINK_CR` on XLATE memory loops, Track B1, `VERIFIED`):** Phase 1 telemetry measured `147.0M` CINEBENCH iters (`21.6%` of self-loop iters) and `18.4M` Photoshop iters (`45.1%`) refused solely by `mem_side_exit`, but **98.0%** (CINEBENCH) / **87.1%** (Photoshop) are `mem_before_cr` where iter-0 host `NZCV` holds unrelated pre-loop flags (and skipping cold CR materialization leaves `iter >= 1` DSI faults with stale CR). The iter-0-safe `mem_after_cr` subset is only `2.0%` (`~2.9M` CB iters, `~0.002%` total host insns).
- **PARKED for Round 3+ (Superblock / Trace compilation, Track B4b, `VERIFIED` signal):** CINEBENCH 2003 executes `23.54B` non-loop conditional `bc` sites across `29.52B` non-arena block entries (`~4.4` insns/block in Cold Boot); deferred due to `icbi` partial invalidation, `TBZ imm14` reach, and multi-PC snapshot complexity.
- **DROPPED (16.16 `FixMul` quad fusion, Track B4a, `VERIFIED`):** `0` matched `mulhw+mullw+srwi+rlwimi` quads across Cold Boot, Photoshop 7.0.1, and CINEBENCH 2003 (`mulhw` totals `8.5k` / `54.7k` / `10.62M`).

### What Did Not Happen (`UNMEASURED`)

- **Instruments (`xctrace`):** `UNMEASURED` (`xctrace` is absent on this CommandLineTools-only host; host CPU profiling used `/usr/bin/sample` at `1 ms` + `NS_JIT_NATIVE_MAP` + `proc_pid_rusage` `RUSAGE_INFO_V4`).
- **MacBench 5:** `UNMEASURED` (`MacBench5.toast` was subsequently located in SeaDrive and staged copy-only at `/Users/Shared/macemu/MacBench5.toast`, `356,247,552` bytes, `mod2048=0`, `sha256=b1bcb5f0ad51986c70f3fc8932772f7bde587b4e1bd54a2d6c657592bb973d6d`; registration and benchmarking deferred to Round 3).
- **Speedometer 4.02 on `9.2.2 x v02.28 x Coherent Memory x VM-on`:** `UNMEASURED` (`macos922-bench-ata-drv526.dsk` stalls with VM off at Finder `modal=1` on `v02.28`, `macos922-speedometer.dsk` is bare HFS without APM, and `run_newworld_benchmark.py` targets `v02.27` VM-off).

## Round 3A Follow-Up (2026-12-25, `3b1f73b6` / `3164f19a`)

**Status:** `VERIFIED` on `perf/jit-round3a` (`3b1f73b61798ed1c6e83b4c86530dc856e4b651f`, tree `cc66f49084639280d46611a28dfaeab741299e6c`).
- **Single gated binary:** `SheepShaver/src/Unix/SheepShaver`, `sha256=3164f19a228402550fa002370de762ef7aff6f81c23fdde10c42e4f48d8a4f00`, `binary_build_id=macho-loaded-v1:5eb62a03224dc9588b32f42e87ea200ce71b4553f0e1fc820eb22deca2eaed54`, `LC_UUID=3483BF03-F695-3911-8F7D-2C556589E505`.
- **Branch-tip gates (`VERIFIED`):** `tools/gates.sh task-observer` (`15/15 PASS`, exit `0`, `38m04s`, receipt `/tmp/gates.iYhA11/invocation.json`, `source_endpoint_equal=true`, `observer tool units`: `3154 executed; 16 skipped subcases NOT MEASURED`, `machine suite`: `35 ALL PASS`, `5 advisory FAIL`, `e2e-test (offline)`: `5281 passed, 28 skipped`, `e2e-test (host integration)`: `33 passed, 5309 deselected`, `check-portable` / `test-rom-compat-plan` CI-certified for `SheepShaver/Makefile`), plain `make -C SheepShaver test-jit` (exit `0`, `1512/1512` `run.sh`, `1512/1512` `run-icount.sh` with 5 declared exclusions, `74/74` codegen goldens `total_hot=8054 total_cold=2368`, `12/12` switch toggles in `run-r1-r2-switches.py`, `1037/1037` `run-xlate-fast-hit.py`, `4 arms x 11 cases + 13 straddle cases` `run-xlate-stwcx.py`, `102/102` `run-self-loop-persist.py` + 3 RED mutants, `run-rev-cancel.py` incl. `rev-cancel-split`, `107/107` `run-ea-wrap.py`), `check_claim_references.py` (`claims=27 tagged_references=61`), `env_inventory.py check` (`1083 in-scope NS_*`), and `check_doc_links.py`.

### Shipped Default-ON Round 3A Optimizations (`=0` Rollback) & Soundness Fixes

| Item | Env Switch & Default | Mechanism & Offline / Live-Guest Evidence (`VERIFIED`) |
|---|---|---|
| **Track 3.4: 2-Page-Straddle `lmw`/`stmw` Fast Path** | `NS_JIT_XLATE_STRADDLE` (default ON, `=0` rollback) | Routes 2-page-straddling `lmw`/`stmw` XLATE sites through cold `ns_xlate_multi_straddle_stub` -> `ns_xlate_multi_straddle_c` (`q0-q31`, `x0-x18`, `x29-x30`, `NZCV`, `FPSR/FPCR` preserved), returning `0=ok`, `1=slow_exit`, `2=keep` (`W11`). Eliminated `straddle_ram_wide` slow exits on CINEBENCH 2003 (`189,608 -> 0`, **-100.00%** in `NS_JIT_EXIT_CENSUS=1` Runs 5-6) and handled `~38.7k` fast straddle hits in Cold Boot, `~147.4k` in Photoshop, `~96.1k` in CINEBENCH `256M`, and `~882.4k` in MacBench 5 (`2-5` slow fallbacks/run). `run-xlate-stwcx.py` (`4 arms x 11 cases + 13 straddle cases`, incl. `lmw-r3-ra12-nomulti-dsi` and `lmw-r3-keep-p2-dsi`) + `test_xlate_multi_straddle` + `test_jit_blr_fp_cache.py` `9/9` PASS. |
| **Track 3.2: XLATE `mem_before_cr` Self-Loop CR Sinking** | `NS_JIT_SELF_LOOP_SINK_CR_MEM` (default ON, `=0` rollback) | Unlocks `NS_JIT_SELF_LOOP_SINK_CR` on XLATE `mem_before_cr` self-loops via an impossible `0x50000000` (`Z=1, C=1` impossible) sentinel in `NZCV` before `sl_loop_top` and cold CR materialization after `MSR NZCV, X9` on `in_self_loop_mem && s_sl_sink_cr_mem_committed` slow exits. Executed `214k-215k` hits in Cold Boot, `11.63M` in Photoshop, `40.05M` in CINEBENCH, and `15.72M-50.79M` in MacBench 5. `run-self-loop-persist.py` `102/102` PASS (incl. iter-0/iter->=1 DSI, `lwz+stw` `rev_cancel` iter->=1 DSI, TLB miss `served`, and 3 required-RED mutants: `DROP_PREHEADER_SENTINEL`, `DROP_SLOW_EXIT_MAT`, `XLFH_MUT_FLAGS`). |
| **2 Non-Pinning Soundness Fixes (Kept from Wave 2A)** | Always active (bugfixes + tests) | (1) `emit_flush_rc_pending()` in-place `REV WhT, WhT` + `STR WhT` when `ra_ppc_to_host[rev_rT] >= 0` plus the 2 missed split sites (`jit_compile_byte_limit` and `try_emit_fuse_imm32`/`s_max_insns`), verified by `rev-cancel-split` in `run-rev-cancel.py`. (2) `lmw` `!multi_try` RA-eviction fix (`ppc-jit-alu.cpp`: use `ra_ppc_to_host[r]` without mid-loop `ra_store`/`ra_evict` under `s_xl_jit_emit`), verified by `lmw-r3-ra12-nomulti-dsi` and `lmw-r3-keep-p2-dsi` in `run-xlate-stwcx.py`. |

### Track 3.1 (`NS_JIT_PIN_R1_R2`) Negative Evidence & Removal (`VERIFIED`)

- Measured cleanly on `8adf98e50` (binary `sha256=7d21983d02f169567c34c2125aafd9305415be4f453a55d89361ddf9c1e54a21`, `binary_build_id=macho-loaded-v1:465ba90f3ad67d768047137e3d0c72fc17bd78ac1961bea9950637fa965eccc0`, `e618a0927` zero-bloat 2-word stub pre-entries) across an `18/18` PASS interleaved `C,T,C,T` sweep (`9.2.2 x v02.28 x Coherent Memory x VM-on`, `--native-nvram on`, `ns-host-lease exclusive`).
- Although `0 B` `jcc` bloat was verified (`jcc_peak` `-1.18%..-1.28%`, `cold_bps` `-0.28%..-0.39%`, `jRAM=24M` forced flushes `32 -> 31`), `NS_JIT_PIN_R1_R2=1` **regressed `ri_instructions`** on Cold Boot (`+5.01%` median, `+0.68%` C1 vs T2), Photoshop 7.0.1 Unsharp Mask (`+3.68%` median, `+1.66%..+1.98%` vs C3), and CINEBENCH `24M` (`+1.09%` render / `+1.57%` total), with no compute-score win on CINEBENCH `256M` or MacBench 5 (`C3` vs `T4` Processor `10399 -> 10381`, `-0.17%`).
- Removed `NS_JIT_PIN_R1_R2` (`~1,000` LOC, switch, stubs, and `pin-r1-r2` fixture) in `9f4e5dce` while keeping the 2 non-pinning Wave 2A soundness fixes above.

### PR #1 Final 18-Run `C,T,C,T` Interleaved A/B Sweep (`3b1f73b6` / `3164f19a`)

- **Configuration & Arms:** `9.2.2` (`osVersion=0x0922`) x `v02.28` x Coherent Memory x Guest VM-on (`NS_M18_GUEST_VM_OFF=0`) x `--native-nvram on`, `ns-host-lease exclusive`, interleaved `C, T, C, T` (`n=2` per workload; `4` Cold Boot + `4` Photoshop + `4` CINEBENCH `256M` + `2` CINEBENCH `NS_JIT_EXIT_CENSUS=1` + `4` MacBench 5):
  - **Arm C:** `NS_JIT_XLATE_STRADDLE=0`, `NS_JIT_SELF_LOOP_SINK_CR_MEM=0`
  - **Arm T:** PR #1 defaults (both unset -> `armed=1`, `sink_cr_mem=1`)
- **Host-Load Caveat (`UNMEASURED` quiet-host wall/score deltas):** All 18 runs ran under external host load (`load5` `9.66-80.40`, `LOADGATE=ACCEPTED-HIGH/INVADED`), so quiet-host wall times, CINEBENCH `CB-CPU`, and time-bounded MacBench 5 scores / `suite_ri_instructions` are `UNMEASURED` (confounded by host load). **No quiet-host wall-time speedup is claimed for PR #1.**

| Workload (`C,T,C,T`) | Load-Invariant / Architectural Result (`VERIFIED`) | Stability & Output Parity (`18/18` PASS) |
|---|---|---|
| **Cold Boot to Finder** (`n=2`) | `ready_ri_instructions` `238.54B -> 234.35B` (**-1.76%**, `-4.19B`), `straddle_hits` `0 -> 38,534 / 38,887` (`slow=2/3`), `sink_cr_mem_exec` `214k / 215k`, `jcc_peak` `133.08 -> 133.91 MB` (`+0.62%`) | `4/4 PASS`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, `flushes=0` |
| **Photoshop 7.0.1 Unsharp Mask** (`n=2`, `--native-nvram on`) | `pre_shutdown_ri_instructions` `1,102.52B -> 1,111.86B` (`+0.85%`), `ri_cycles` `-3.71%`, `straddle_hits` `0 -> 153,375 / 141,333` (`slow=2`), `sink_cr_mem_exec` `11.63M`, `jcc_peak=255.50 MB` (`0+1` flush) | `4/4 PASS`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, bit-exact `dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e` (`pixel_rms=0.394821`) |
| **CINEBENCH 2003 (1-CPU, `256M`, `n=2` + `2` census)** | `render_ri_instructions` `2,263.20B -> 2,103.26B` (**-7.07%**, `-159.94B`), `pre_shutdown_ri_instructions` `2,719.01B -> 2,536.57B` (**-6.71%**), `straddle_hits` `0 -> 97,148 / 94,969` (`slow=2`), `sink_cr_mem_exec` `40.05M`, `jcc_peak` `134.90 -> 134.58 MB`, **`straddle_ram_wide` (Runs 5-6 census) `189,608 -> 0` (-100.00%)**; quiet-host `CB-CPU`/`wall_s` `UNMEASURED` (`load5=9.66-35.25`) | `6/6 PASS`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, bit-exact `castle_crop_sha256=971cb0539557f803049ddd82c43518a001149f353bfccb29567dbcf7dd022dfd` (`max_abs_diff=0`) |
| **MacBench 5.0 Main Suite** (`800x600x32`, `n=2`, `--native-nvram on`) | `straddle_hits` `0 -> 877,116 / 887,624` (`slow=5`), `sink_cr_mem_exec` `50.79M` (Run 2) / `15.72M` (Run 4), `jcc_peak` `161.98 -> 162.43 MB`; quiet-host scores & `suite_ri_instructions` `UNMEASURED` (`load5=13.21-53.41`) | `4/4 PASS`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`, `flushes=0` |

## Round 3B Follow-Up (2026-12-26, `fbfd4f2c8` / `7b542322`)

**Status:** `VERIFIED` on `perf/jit-round3b` (`fbfd4f2c8f304741fa83d1e22094999311727b6f`, merged `origin/main` `0e624980b`, source tree `19f79eae23fcbc5658efbb1d19a8ddcf8bfca8bb`).
- **Single gated binary:** `SheepShaver/src/Unix/SheepShaver`, `sha256=7b542322928a4c5c6df16ea9dfe39499d2533203e2af4f4fa9fac7f2c6c5dbbe`, `binary_build_id=macho-loaded-v1:4e901c665a68e25ec73f882f4dcdf683cd38eadf162c3cfda3e8a952e60b7bd7`, `LC_UUID=0AAFA61C-85F9-3519-AB9A-A786D138FE77`.
- **Branch-tip gates (`VERIFIED`):** `tools/gates.sh task-observer` (`15/15 PASS`, exit `0`, `39m42s`, receipt `/tmp/gates.yY69C0/invocation.json`, `source_endpoint_equal=true`, `observer tool units`: `3154 executed; 16 skipped subcases NOT MEASURED`, `machine suite`: `35 ALL PASS`, `5 advisory FAIL`, `e2e-test (offline)`: `5281 passed, 28 skipped`, `e2e-test (host integration)`: `33 passed, 5309 deselected`, `check-portable` / `test-rom-compat-plan` CI-certified for `SheepShaver/Makefile`), plain `make -C SheepShaver test-jit` (exit `0`, `19m29s` standalone / `1215s` inside `task-observer`; `1512/1512` `run.sh` `score=100`, `1512/1512` `run-icount.sh` with 5 declared exclusions, `74/74` codegen goldens `total_hot=8134 total_cold=2388`, `13/13` switch toggles in `run-r1-r2-switches.py`, `run-same-page-ebb.py` `selftest-ebb-default/on/off/icount-verify` + `13/13` batch `ICOUNT=1`, `run-installer-psn-fix.py` `default-on/off/other-value-on/ebb-off`, `run-scalar-fp-native.py` `forms=21 chains=6 fast=24 nan_only=12 fpscr=14 failures=0`, `1037/1037` `run-xlate-fast-hit.py`, `107/107` `run-ea-wrap.py`), `test_jit_blr_fp_cache.py` (`9/9`), `check_claim_references.py` (`claims=27 tagged_references=61`), `env_inventory.py check` (`1085 in-scope NS_*`), and `check_doc_links.py`.

### Shipped Default-ON Round 3B Optimization (`NS_JIT_SAME_PAGE_EBB`, Track 3.3)

| Item | Env Switch & Default | Design & Soundness Guarantees (`VERIFIED`) |
|---|---|---|
| **Track 3.3: Same-Page Extended Basic Blocks (`K=4`)** | `NS_JIT_SAME_PAGE_EBB` (default ON `JIT_SAME_PAGE_EBB_DEFAULT=1`, `=0` rollback) | Single stateless pre-scan helper `jit_collect_same_page_ebb_trace()` builds the linear EBB PC/word trace `ebb_insns[0..N)` strictly within one 4 KiB page (`(next_pc & 0xfffff000u) == (entry_pc & 0xfffff000u)`), stopping after at most `EBB_SIDE_EXIT_MAX = 4` eligible condition-only non-linking `bc` ops (`!sl_plan.active`, `!s_crtrace_pc`, `!passive_native_emission.active`, `!s_arena_bcctr_continued`, `!jit_profile_enabled`, `rc_pending_gpr_plus1 == 0`). Stops before any compiled block (`jit_bc_lookup`), self-loop head (`jit_self_loop_prescan`), chain-break / emulop / `[0x6806d700, 0x6806d800)` / phase-auto / WP4-poll / `seq_span` observer / zero word / active compile-entry signature anchor (`installer_psn_fix`, `fastappletalk`, `jit_target_words`, `jit_pointer_chase`), and feeds the exact same trace into `fp_ni`, `vscr_hoist`/`sat_qc`/`vfp_nj1`, `xl_msr_hoist`, and `compile_block` (dynamic `jit_ebb_has_cold_headroom(jit)` / `ebb_cold_pending_bytes()` / `s_max_insns` can only shorten the trace). Hot `bc` flushes `s_vfp_spec_unfixed_mask`, `emit_flush_live_ca`, and `lazy_flush_cr0`, emits direct `B.<taken_cond> ebb_side_exit_i` when `fused_cond >= 0` (advancing `s_live_nzcv_code_ptr` so 3-way compares fuse consecutive branches) or `TST` + `B.<NE/EQ>` on `CR[bi]`, and defers cold `EbbColdExit` tails via `emit_ebb_cold_tails(jit)` **after** `TBZ imm14`-bounded tails (`ebb_cold_pending_bytes()` accounted in `jit_compile_byte_limit` and `rc_byte_lim`, excluded from `28672`-byte `TBZ` bounds), preserving `icount_pos`, `r24_state`, `arena_pin_active`, `vscr_sat_qc_armed`, `dirty_snap`, `jit_chain_refuse_skip_poll_cycle`, and `JitContentReuseContext` (`same_page_ebb`, `ebb_side_exit_max`). |

### PR #2 Final 16-Run `C,T,C,T` Interleaved A/B Sweep (`fbfd4f2c8` / `7b542322`)

- **Configuration & Arms:** `9.2.2` (`osVersion=0x0922`) x `v02.28` x Coherent Memory (`NS_M18_XLATE=1`) x Guest VM-on (`NS_M18_GUEST_VM_OFF=0`) x `--native-nvram on`, `ns-host-lease exclusive`, `n=2` `C,T,C,T` per workload (`16/16` `verdict=PASS`, `shutdown=clean`, `dserr=clean`, `fastpath=LIVE`):
  - **Arm C (post-PR#1 `main` baseline):** `NS_JIT_SAME_PAGE_EBB=0` (PR #1 defaults `NS_JIT_XLATE_STRADDLE=1` and `NS_JIT_SELF_LOOP_SINK_CR_MEM=1` active)
  - **Arm T (PR #2 default):** `NS_JIT_SAME_PAGE_EBB` unset (`armed=1 max_exits=4 (NS_JIT_SAME_PAGE_EBB; default)`, PR #1 defaults active)
- **Host-load disclosure:** Tour-start `load5` sat near threshold at `3.86..5.01` (`LOADGATE=ACCEPTED-HIGH / INVADED` via `NS_LOADGATE_ACCEPT_HIGH=1`, except MacBench 5 Run 1 pre `3.98` `PASS`). Exact per-run `load5` values are listed in `docs/BENCHMARKS.md`.

| Workload (`n=2` `C,T,C,T`) | Metric | Arm C Median | Arm T Median | Delta (`T - C`) | EBB Counters & Bit-Exactness (`16/16` PASS) |
|---|---|---:|---:|---:|---|
| **Cold Boot to Finder** (`load5` `4.65..5.01`, `ACCEPTED-HIGH/INVADED`) | `ready_ri_instructions`<br>`pre_shutdown_ri_instructions`<br>`ready_ri_cycles`<br>`ready_wall_s` (`ready_ticks`)<br>`jcc_peak_mb` (`forced_flushes`) | `277.33B`<br>`359.81B`<br>`52.11B`<br>`21.45s` (`1263.5`)<br>`133.64` (`0`) | `269.19B`<br>`346.06B`<br>`50.44B`<br>`19.75s` (`1204.0`)<br>`144.67` (`0`) | **-2.94%** (`-8.14B`)<br>**-3.82%** (`-13.75B`)<br>**-3.20%**<br>**-7.93%** (`-4.71%`)<br>+8.25% (`+11.03 MB`) | `blocks=49,273.5`, `side_exits=77,522.0` (`65,836.5` fused / `11,685.5` cr), `three_way_fused=1,487.5`; `4/4 PASS` |
| **Photoshop 7.0.1 Unsharp Mask** (`load5` `4.09..4.67`, `ACCEPTED-HIGH/INVADED`) | `pre_shutdown_ri_instructions`<br>`filter_s` (`launch_s` / `doc_s`)<br>`jcc_peak_mb` (`flushes`) | `1,237.20B`<br>`3.218s` (`13.869` / `65.844`)<br>`255.50` (`1 forced / 0 full`) | `1,237.02B`<br>`3.276s` (`14.193` / `66.073`)<br>`255.50` (`1 forced / 0 full`) | **-0.02%** (`-0.19B`)<br>+1.82% (+2.33% / +0.35%)<br>0.00% (no extra flushes) | `blocks=119,421.5`, `side_exits=191,801.5` (`160,673.5` fused / `31,128` cr), `three_way_fused=3,778.0`; `4/4` bit-exact `dst_sha=099f5972a718ec145d7a25fb18bef90af840ae8d30d91abfeea3bdad2039bc9e` (`pixel_rms=0.394821`) |
| **CINEBENCH 2003 (1-CPU, `256M`)** (`load5` `4.08..4.64`, `ACCEPTED-HIGH/INVADED`) | `render_ri_instructions`<br>`pre_shutdown_ri_instructions`<br>`render_ri_cycles`<br>`CB-CPU` score (`render_wall_s`)<br>`jcc_peak_mb` (`forced_flushes`) | `2,032.00B`<br>`2,493.65B`<br>`334.41B`<br>`326.0` (`84.443s`)<br>`135.20` (`0`) | `1,948.32B`<br>`2,414.45B`<br>`319.30B`<br>`331.0` (`82.883s`)<br>`146.14` (`0`) | **-4.12%** (`-83.67B`)<br>**-3.18%** (`-79.20B`)<br>**-4.52%**<br>**+1.53%** (**-1.85% wall**)<br>+8.09% (`+10.94 MB`) | `blocks=88,725.0`, `side_exits=141,062.0` (`116,734.5` fused / `24,327.5` cr), `three_way_fused=3,313.5`; `4/4` bit-exact `castle_crop_sha256=971cb0539557f803049ddd82c43518a001149f353bfccb29567dbcf7dd022dfd` (`max_abs_diff=0`); scores visually verified (`333, 341, 319, 321`) |
| **MacBench 5.0 Main Suite** (`load5` `3.86..4.54`, Run 1 pre `3.98 PASS`, rest `ACCEPTED-HIGH/INVADED`) | `Processor` / `Graphics` / `CD-ROM` / `Disk`<br>`suite_ri_instructions`<br>`pre_shutdown_ri_instructions`<br>`jcc_peak_mb` (`forced_flushes`) | `9,218.5` / `26,836.0` / `18,898.0` / `7,215.0`<br>`1,780.63B`<br>`2,200.82B`<br>`162.03` (`0`) | `9,426.5` / `27,312.0` / `19,275.5` / `7,178.5`<br>`1,742.45B`<br>`2,152.42B`<br>`177.03` (`0`) | **+2.26%** / **+1.77%** / **+2.00%** / -0.51%<br>**-2.14%** (`-38.18B`)<br>**-2.20%** (`-48.39B`)<br>+9.26% (`+15.01 MB`) | `blocks=59,385.5`, `side_exits=94,785.5` (`79,860.5` fused / `14,925` cr), `three_way_fused=1,788.0`; `4/4` scores visually verified |

## Round 3 Polish & Cumulative Quiet-Host A/B (2026-12-26, `10e67208c` / `f653dcf2`)

**Status:** `VERIFIED` on `perf/jit-round3-polish` (`10e67208c0b727e8ed815082789148e7f191f24b`, based on `origin/main` `92fb5a154`).
- **Single gated binary:** `SheepShaver/src/Unix/SheepShaver`, `sha256=f653dcf26ea0c8e403e3def1e352366574f7b1bf8b80857432077d7910cbc6b4`, `binary_build_id=macho-loaded-v1:49b7c5209e6630b161a760d1f34e7fe7bfe924354e5d0970840aac2f1c3bb9a4`, `LC_UUID=D673ABFD-5406-3330-91D8-DC425FEA2064`.
- **Carbon red-team:** First audit (`d7fb28255`) returned `BLOCK` after finding two extra non-terminating `opc == 16` pre-scan breaks (self-loop diamond forward skips and non-self-loop `bdnz`/`bdz` fall-throughs) alongside PR #204's `is_ebb_bc` / `opc == 19` bug. All 3 new regression vectors (`ebb_vfp_mtfsfi_rn_after_bdnz`, `sl_diamond_vfp_mtfsfi_rn`, `sl_diamond_vscr_sat_qc_sticky`) reproduced RED before fixing (`0x3f800001` vs `0x3f800000` rounding and `VSCR[SAT]` `0` vs `1`). Delta audit of `10e67208c` returned `MERGE READY` (0 blocking, 0 non-blocking defects).
- **Branch-tip gates (`VERIFIED`):** `tools/gates.sh task-observer` (`14/14 PASS`, exit `0`, `23m52s`, receipt `/tmp/gates.9DKliy/invocation.json`, `source_endpoint_equal=true`, `source_valid=true`, `machine suite`: `35 ALL PASS`, `5 advisory FAIL`, `e2e-test (offline)`: `5283 passed, 28 skipped`, `e2e-test (host integration)`: `33 passed, 5311 deselected`, `check-portable` / `test-rom-compat-plan` CI-certified; authoritative plain `test-jit`: `pass=1512 fail=0 total=1512 score=100`, `1199s`, `R1-R2-SWITCHES 13/13`, `run-same-page-ebb.py` `18/18` Phase 2 `ICOUNT=1` + `18/18` Phase 3 `diamond=2`, `run-self-loop-persist.py` `104/104` + 3 RED mutants, `test-jit-codegen` `74/74`).

### Changes in `10e67208c`

1. **AltiVec VFP / VSCR pre-scan soundness across all non-terminating `opc == 16` and non-branch `opc == 19`:** `jit_collect_same_page_ebb_trace()` now takes `const SelfLoopPlan &sl_plan`, continues across `i < sl_plan.branch_idx` for self-loop diamond skips, latches `allow_ebb_bc = false` and continues across non-self-loop CTR-only `bdnz`/`bdz` fall-throughs, and stops at every block-terminating `opc == 16`. The VFP/VSCR pre-scan drops its redundant `sopc == 16` break and breaks on `sopc == 19` only for `sxo == 16 || sxo == 528`.
2. **Gate `s_sl_sink_cr_mem_exec` behind opt-in `=trace`/`=2`:** Eliminates the unconditional 7-instruction pre-header counter emit and global RMW on every `NS_JIT_SELF_LOOP_SINK_CR_MEM` loop entry (0 default hot-path instructions; `[JIT-SELF-LOOP] REPORT` omits `sink_cr_mem_exec=` by default; `JitContentReuseContext` keys `sl_sink_cr_mem_trace_exec`).
3. **Housekeeping:** Aligned `docs/BENCHMARKS.md` Round 2 refs (`b1daca9ec`, `9/9`), restamped `docs/dev/HANDOFF.md` to `92fb5a154`, and documented the Photoshop `jcc_peak_mb=255.50 MB` (`EBB_SIDE_EXIT_MAX <= 4`) caution in `docs/dev/OPTIMIZATION-STATUS.md`.

### Cumulative Round 2 + 3A + 3B Quiet-Host `C,T,C,T` A/B (`10e67208c` / `f653dcf2`)

Arm: `9.2.2` (`osVersion=0x0922`) x `v02.28` x Coherent Memory (`NS_M18_XLATE=1`) x Guest VM-on (`NS_M18_GUEST_VM_OFF=0`) x `--native-nvram on`, `ns-host-lease exclusive`, `ns-loadgate.sh wait` (`NS_LOADGATE_MAX=4.0`). Arm C sets all 6 Round 2+3A+3B switches to `=0`; Arm T leaves all 6 unset (defaults ON; `sink_cr_mem_exec=` verified absent in `8/8` runs).

| Workload | Run | Arm | `verdict` / `shutdown` / `dserr` / `fastpath` | Primary Work & Time | `jcc_peak_mb` (`flushes`) | `ebb_blocks` / `side_exits` / `sink_cr_mem` | `load5` (pre -> post, during) |
|---|---:|:---:|---|---|---:|---|---|
| Cold Boot | 1 | C | PASS / clean / clean / LIVE | `21.0s` (`1278` ticks), `ready_ri=275.30B`, `pre_sd=353.51B` | `132.97` (`0`) | `0` / `0` / unset | `2.76 -> 2.83` (`2.78..2.82`) `PASS` |
| Cold Boot | 2 | T | PASS / clean / clean / LIVE | `18.9s` (`1148` ticks), `ready_ri=275.59B`, `pre_sd=363.18B` | `144.49` (`0`) | `49,236` / `77,523` / `292` | `2.64 -> 2.64` (`2.64..2.70`) `PASS` |
| Cold Boot | 3 | C | PASS / clean / clean / LIVE | `19.0s` (`1165` ticks), `ready_ri=270.66B`, `pre_sd=355.90B` | `132.92` (`0`) | `0` / `0` / unset | `2.53 -> 2.53` (`2.53..2.60`) `PASS` |
| Cold Boot | 4 | T | PASS / clean / clean / LIVE | `18.9s` (`1152` ticks), `ready_ri=271.53B`, `pre_sd=338.57B` | `144.48` (`0`) | `49,231` / `77,492` / `292` | `2.50 -> 2.45` (`2.45..2.50`) `PASS` |
| CINEBENCH 2003 | 1 | C | PASS / clean / clean / LIVE | **`350 CB-CPU`**, `81.228s` (`79.246s` cpu), `render_ri=2,059.92B`, `pre_sd=2,525.55B` | `134.14` (`0`) | `0` / `0` / unset | `2.92 -> 3.01` (`2.87..3.01`) `PASS` |
| CINEBENCH 2003 | 2 | T | PASS / clean / clean / LIVE | **`373 CB-CPU`**, `75.954s` (`74.369s` cpu), `render_ri=1,925.31B`, `pre_sd=2,390.89B` | `144.70` (`0`) | `88,489` / `140,474` / `455` | `3.05 -> 3.15` (`2.98..3.18`) `PASS` |
| CINEBENCH 2003 | 3 | C | PASS / clean / clean / LIVE | **`346 CB-CPU`**, `86.212s` (`81.766s` cpu), `render_ri=2,037.37B`, `pre_sd=2,502.53B` | `134.13` (`0`) | `0` / `0` / unset | `3.70 -> 4.13` (`3.65..4.35`) `PASS` |
| CINEBENCH 2003 | 4 | T | PASS / clean / clean / LIVE | **`363 CB-CPU`**, `79.138s` (`75.997s` cpu), `render_ri=1,930.05B`, `pre_sd=2,384.25B` | `144.66` (`0`) | `88,466` / `140,454` / `458` | `3.71 -> 4.24` (`3.71..4.65`) `PASS` |

- **Medians (`n=2` per arm):**
  - Cold Boot: `ready_wall_s` `20.00s -> 18.90s` (**-5.50%**), `ready_ticks` `1,221.5 -> 1,150.0` (**-5.85%**), `pre_shutdown_ri_instructions` `354.70B -> 350.88B` (`-1.08%`).
  - CINEBENCH 2003: **`CB-CPU` `348.0 -> 368.0` (+5.75%)**, **`render_wall_s` `83.720s -> 77.546s` (-7.37%)**, **`render_cpu_s` `80.506s -> 75.183s` (-6.61%)**, **`render_ri_instructions` `2,048.64B -> 1,927.68B` (-5.90%, `-120.96B`)**, **`render_ri_cycles` `329.56B -> 310.09B` (-5.91%)**, `pre_shutdown_ri_instructions` `2,514.04B -> 2,387.57B` (**-5.03%**), bit-exact `castle_crop_sha256=971cb0539557f803049ddd82c43518a001149f353bfccb29567dbcf7dd022dfd` (`4/4`).
- **What did not happen (`UNMEASURED`):** MacBench 5.0 and Photoshop 7.0.1 cumulative runs on `f653dcf2` are `UNMEASURED` due to an external host load spike (`load1=36.31`, `load5=17.02`) that started during MacBench 5 Run 1 (`macbench-r1-C` also timed out on toolbar click). Round 3B's `4/4` MacBench 5 and `4/4` bit-exact Photoshop 7.0.1 receipts remain on `7b542322` (PR `#204`).
