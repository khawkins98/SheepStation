# Doom-Inspired AArch64 JIT Instruction-Count Optimizations

**Status:** VERIFIED (Round 1 + out-of-line seq-span cold-tail split; offline JIT/ISA suites + quiet-host interleaved guest A/B runs; all 7 switches default ON with `=0` rollback).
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
