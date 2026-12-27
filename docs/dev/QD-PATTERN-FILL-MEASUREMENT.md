# QuickDraw Patterned-Fill Measurement (Issue #205 Section 4)

Measurement-only evidence report for [Issue #205](https://github.com/khawkins98/SheepStation/issues/205)
Section 4 ("Separate QuickDraw fallback reasons"). QuickDraw admission and drawing semantics are
unchanged; no patterned-fill acceleration prototype is included.

## Verdict and recommendation

**Recommendation: `RECORD_AND_DEFER` (do not prototype patterned `patCopy` acceleration yet).**

1. **Steady-state Finder has virtually no patterned `patCopy` work (`VERIFIED`):**
   - Separating boot/startup (`177` patterned ops, `80,780` px) from 3 consecutive repeats of a
     fixed Finder interaction cycle (open `untitled` -> `System Folder`, 2-pass scroll sweep,
     scrollbar trough page-down/page-up, window title-bar drag and return, open `Extensions`,
     close all windows to desktop) shows **exact zero-variance** steady-state counts across all 3
     repeats (`IQR = 0`, `MAD = 0`): **`303` patterned FillRects** (`101,310` px = `4.16%` of
     Finder's `2,432,569` total FillRect pixels; solid accelerated fills account for `95.84%`).
   - **`288 / 303` (`95.0%` of patterned ops; `92,176` px = `91.0%` of patterned pixels)** are
     small 1-bit **`notPatXor`** (`acclPenMode = 14`) window-drag outlines, not `patCopy`.
   - All patterned `patCopy` fills combined in steady-state Finder are only **`15` ops / `9,134`
     pixels (`0.38%` of total FillRect pixels; `0.25%` in medium+large across `6` ops/cycle)**:
     `color_pixpat|patCopy` has `1` tiny, `8` small, `6` medium, and `0` large ops;
     `mono_1bit|patCopy` has **`0` ops**.
2. **Host rejection overhead vs. actual guest QuickDraw fallback drawing cost (`VERIFIED`):**
   - Inside `NQD_fillrect_hook_ctx`, `gfxaccel.cpp`'s `shape_declines` timer stops before guest
     QuickDraw draws the declined fill. Across `17,280` patterned fills (`69,593,600` px) in the
     clean-room `QdPatternMeasure` drawing workload:
     - **Host rejection time** (`NQD_fillrect_hook_ctx` C++ body): **`8.040 ms` total**
       (`0.465 us/op` mean) = **`1.01%`** of total patterned-fill execution time (`798.17 ms` on
       `ACCEL=on`, vs. `782.83 ms` pure guest QuickDraw on `ACCEL=off`).
     - **Guest QuickDraw fallback drawing cost**: **`98.99%`** of total patterned-fill time
       (`99.83-99.84%` at `256x192` large rects, where host rejection is `0.16-0.17%`).
     - On tiny/small rects (`7x7` and `16x16`), the full PPC-to-host NativeOp round-trip adds
       roughly `1.5-2.3 us/op` (`on` vs. `off`), which makes host dispatch slower than guest
       QuickDraw on `16x16` fills (even for accelerated solid fills: `0.45x` at `16x16`).
3. **When to revisit:**
   - In the synthetic drawing-app workload (`QdPatternMeasure`), large (`256x192`, `49,152 px`)
     patterned `patCopy` fills in guest QuickDraw take `~20.0-20.2 ms` per 64-op repeat (`~315
     us/op`) vs. `1.14 ms` (`~17.8 us/op`) for host-accelerated solid `patCopy` fills: a
     **`17.77x` (1-bit `Pattern`) / `17.58x` (32-bit `PixPat`) theoretical headroom** ceiling,
     and `3.5-4.5x` at `64x64` (`4,096 px`).
   - Revisit a narrow `patCopy` patterned-fill prototype only if a real drawing/painting app
     workload (for example AppleWorks Paint/Draw, Photoshop, or Canvas) demonstrates sustained
     medium/large (`>= 4,096 px`) patterned `patCopy` fills dominating steady-state interaction
     cost.

## Method and instrumentation

- **Read-only host breakdown (`#if NS_ENABLE_DIAGNOSTICS`):**
  [`nqd_geometry.h`](../../SheepShaver/src/include/nqd_geometry.h) and
  [`gfxaccel.cpp`](../../SheepShaver/src/gfxaccel.cpp) record declined non-solid `FillRect` calls
  by `(pattern_type, transfer_mode, size_bucket)` using fields already inside the existing
  `kAcclParamsReadBytes = 0x288` read (`accl_params + 0x280` for Mac OS 9 QuickDraw pattern kind:
  `0 = mono_1bit`, `1 = color_pixpat`, `2 = rgb_dither`, else `other`; `acclPenMode` in `[8..15]`
  with fallback to `acclTransferMode` so `notPatCopy` (`12`) and `notPatXor` (`14`) stay distinct;
  pixel buckets `tiny < 64`, `small 64..1023`, `medium 1024..16383`, `large >= 16384`).
- **Strict startup vs. steady-state separation:**
  `RPC_METHOD_PROFILE_PHASE` (`START=1`, `STOP=2`) invokes `NQDOnProfilePhase()` (compiled out
  under `-DNS_ENABLE_DIAGNOSTICS=0`) to emit seqlock-protected `[SHEEPSTATION-QD2D]
  pattern_snapshot` and `pattern_bucket` lines before and after each measured window. Startup
  counters are subtracted and conservation (`sum(buckets) == shape_fill_{count,pixels,ns}`) is
  enforced fail-closed by [`qd_pattern_measure.py`](../../SheepShaver/tools/qd_pattern_measure.py).
- **Clean-room guest drawing probe (`QdPatternMeasure`):**
  [`qd_pattern_measure.c`](../../SheepShaver/tools/qd-pattern-measure/qd_pattern_measure.c) uses
  only `<Multiverse.h>`, `InterfaceLib` (`Microseconds`), `NameRegistryLib`, and standard libc
  (zero SheepStation testbench headers, low-memory signatures, or inline assembly). It executes
  17 cases x 5 repeats across `noop`, solid `patCopy`, 1-bit `Pattern` (`patCopy`, `patOr`,
  `patXor`, `notPatCopy`), 32-bit 8x8 multi-color `PixPat` (`patType=1`, `patCopy` and `patXor`),
  and `MakeRGBPat` (`patType=2`, `patCopy`), verifying a 28,928-pixel outer guard ring and
  recording 64-bit FNV-1a `rgb24` and `raw32` pixel digests for bit-exact cross-arm parity.

## Live Mac OS 9.2.2 `v02.28` run provenance and verdicts

- **Arm:** universal Mac OS 9.2.2 (`osVersion=0x0922`), exact ROM `v02.28`, profile
  `newworld-native-product-v0228`, Coherent Memory, `VM on` (guest-controlled), canonical bench
  fixture `quake3-installed.dsk` (private APFS clone per boot), `640x480x32`, shared host lease
  (`/tmp/ns-boot-flock`), pinned `NS_RTC_EPOCH=3879103029`.
- **Single fresh binary across all 5 boots:**
  - `binary_sha256`: `cf05947fb5bcc8de872545b53ba70e4084007b755a95d51b333fecd0905aea8e`
  - `binary_build_id`: `macho-loaded-v1:cd3c3f613361ef8b2dd48c1c56740e91ba337c8166e52ce11926f74a94ff3d94`
- **Runner:** `SheepShaver/e2e/run_qd_pattern_measure_922.py --suite all --finder-repeats 3`

| Boot | Full verdict line | `ss-fastpath.py` | `boot_sig` | Host `loadavg` (start -> end) |
|---|---|---|---|---|
| `drawing/off` | `PASS arm=sheepstation_off rom=v02.28 os=0x0922 rtc=3879103029 shutdown=EXITED dserr=clean fastpath=LIVE` | `JIT-FASTPATH LIVE` (557,220,547 hits, 0 OFF) | `a240c1af4e53` | `[13.93, 22.77, 22.39]` -> `[11.06, 19.84, 21.30]` |
| `drawing/on` | `PASS arm=sheepstation_on rom=v02.28 os=0x0922 rtc=3879103029 shutdown=EXITED dserr=clean fastpath=LIVE` | `JIT-FASTPATH LIVE` (578,032,717 hits, 0 OFF) | `1bca336d2c17` | `[11.06, 19.84, 21.30]` -> `[9.28, 17.45, 20.28]` |
| `drawing/fallback_hook` | `PASS arm=sheepstation_fallback_hook rom=v02.28 os=0x0922 rtc=3879103029 shutdown=EXITED dserr=clean fastpath=LIVE` | `JIT-FASTPATH LIVE` (547,996,860 hits, 0 OFF) | `eabf3be48a17` | `[9.28, 17.45, 20.28]` -> `[27.31, 20.37, 21.08]` |
| `finder/on` (3 repeats) | `PASS arm=sheepstation_on rom=v02.28 os=0x0922 rtc=3879103029 shutdown=EXITED dserr=clean fastpath=LIVE` | `JIT-FASTPATH LIVE` (755,707,101 hits, 0 OFF) | `2a24d4218714` | `[27.31, 20.37, 21.08]` -> `[13.01, 19.17, 20.63]` |
| `finder/off` (3 repeats) | `PASS arm=sheepstation_off rom=v02.28 os=0x0922 rtc=3879103029 shutdown=EXITED dserr=clean fastpath=LIVE` | `JIT-FASTPATH LIVE` (774,172,371 hits, 0 OFF) | `e589d3d0e352` | `[13.01, 19.17, 20.63]` -> `[14.47, 17.92, 19.68]` |

All 5 boots recorded `DSErrCode [$AF0]` clean transitions (`['0000', 'ffff', '0000', 'ffff', '0000']`,
69-73 samples each), `guard_bad = 0`, and 100% bit-exact `rgb24` and `raw32` pixel parity across
all 17 `QdPatternMeasure` cases on `off`, `on`, and `fallback_hook`.

## Measurement 1: Finder startup vs. steady-state interaction (`n = 3` repeats)

### Startup-only snapshot (before first interaction window)

| Bucket `(pattern_type \| mode \| size)` | Ops | Requested pixels | Host reject (`us`) |
|---|---:|---:|---:|
| `mono_1bit \| notPatXor \| small` | 140 | 55,824 | 119.2 |
| `mono_1bit \| notPatXor \| medium` | 4 | 4,680 | 5.0 |
| `color_pixpat \| patCopy \| small` | 20 | 7,914 | 27.3 |
| `color_pixpat \| patCopy \| medium` | 12 | 12,330 | 21.0 |
| `color_pixpat \| patCopy \| tiny` | 1 | 32 | 1.7 |
| **Total startup patterned declines** | **177** | **80,780** | **174.1** |
| Startup solid admitted FillRects (context) | 166 | 436,716 | N/A |

### Steady-state Finder interaction delta per repeat (`n = 3`, startup subtracted)

| Bucket `(pattern_type \| mode \| size)` | Median ops (IQR / MAD) | Median pixels | Share of FillRect px | Median host reject `us` (IQR / MAD) |
|---|---:|---:|---:|---:|
| `mono_1bit \| notPatXor \| small` | 288 (0 / 0) | 92,176 | 3.79% | 265.4 (21.0 / 3.5) |
| `color_pixpat \| patCopy \| medium` | 6 (0 / 0) | 6,144 | 0.25% | 8.7 (4.2 / 1.6) |
| `color_pixpat \| patCopy \| small` | 8 (0 / 0) | 2,958 | 0.12% | 12.7 (2.1 / 0.6) |
| `color_pixpat \| patCopy \| tiny` | 1 (0 / 0) | 32 | 0.001% | 2.3 (0.1 / 0.04) |
| **All steady-state patterned FillRects** | **303 (0 / 0)** | **101,310** | **4.16%** | **290.0 (27.0 / 9.3)** |
| Solid admitted FillRects (accelerated) | 332 (16.5 / 1.0) | 2,331,259 | 95.84% | N/A |
| Admitted BitBlts (context) | 73 | 1,161,046 | N/A | N/A |

Finder `proc_pid_rusage` per-repeat context (shared-host load; indicative only, because Finder
repeats contain fixed ADB pointer-convergence sleeps):
- `finder/on`: median `ri_instructions = 86,546,085,928` (`IQR = 19.99B`, `MAD = 5.31B`),
  median `ri_cpu_s = 18.00 s`, median `wall_s = 78.86 s`.
- `finder/off`: median `ri_instructions = 80,954,270,436` (`IQR = 17.77B`, `MAD = 2.01B`),
  median `ri_cpu_s = 14.05 s`, median `wall_s = 70.64 s`.

## Measurement 2: Drawing-app (`QdPatternMeasure`) host reject vs. guest fallback cost

Startup-subtracted `drawing/on` phase counters confirmed exact 1:1 accounting of all `17,280`
patterned ops (`69,593,600` pixels; `8,039,874 ns` = `8.040 ms` host rejection time), including
confirming that `MakeRGBPat` (`patType = 2`) arrives at `accl_params + 0x280 == 2` (`rgb_dither`,
1,280 ops).

Phase `proc_pid_rusage` across the exact `'g' .. 'QD Pattern Done'` window:
- `drawing/on`: `ri_instructions = 12,933,297,002`, `ri_cpu_s = 1.110 s`, `wall_s = 1.437 s`
- `drawing/off`: `ri_instructions = 13,298,344,115`, `ri_cpu_s = 1.218 s`, `wall_s = 1.554 s`
- `drawing/fallback_hook`: `ri_instructions = 13,569,105,380`, `ri_cpu_s = 1.221 s`, `wall_s = 1.611 s`

Per-case guest `Microseconds()` across 5 repeats (all values in microseconds per repeat):

| Case | Rect (`ops/rep`) | `ACCEL=off` med (IQR / MAD) | `ACCEL=on` med (IQR / MAD) | `FALLBACK=hook` med | Host reject (`us/rep`) | Host reject % of `on` | Guest draw % of `on` | `off / on` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `noop_control` | `0x0` (256) | 2.0 (1.0 / 1.0) | 1.0 (0.0 / 0.0) | 2.0 | 0.0 | N/A | N/A | 2.00x |
| `solid_patcopy_tiny` | `7x7` (512) | 1,372 (258 / 52) | 2,252 (264 / 133) | 2,573 | N/A (`<64px`) | N/A | N/A | 0.61x |
| `solid_patcopy_small` | `16x16` (512) | 1,396 (33 / 11) | 3,102 (147 / 111) | 2,653 | N/A (accel) | N/A | N/A | 0.45x |
| `solid_patcopy_medium` | `64x64` (256) | 2,508 (442 / 77) | 1,822 (90 / 60) | 4,033 | N/A (accel) | N/A | N/A | **1.38x** |
| `solid_patcopy_large` | `256x192` (64) | 5,645 (79 / 43) | 1,136 (165 / 7) | 6,527 | N/A (accel) | N/A | N/A | **4.97x** |
| `pat1_patcopy_tiny` | `7x7` (512) | 1,450 (221 / 13) | 2,649 (68 / 39) | 3,015 | 223.0 | 8.42% | 91.58% | 0.55x |
| `pat1_patcopy_small` | `16x16` (512) | 2,199 (430 / 166) | 3,187 (200 / 36) | 3,836 | 212.2 | 6.66% | 93.34% | 0.69x |
| `pat1_patcopy_medium` | `64x64` (256) | 6,728 (391 / 334) | 8,116 (175 / 98) | 7,588 | 108.5 | 1.34% | 98.66% | 0.83x |
| `pat1_patcopy_large` | `256x192` (64) | 20,195 (1,857 / 351) | 20,191 (525 / 298) | 19,413 | 33.4 | 0.17% | 99.83% | 1.00x |
| `pat1_pator_medium` | `64x64` (256) | 33,755 (380 / 344) | 32,324 (552 / 121) | 35,446 | 124.8 | 0.39% | 99.61% | 1.04x |
| `pat1_patxor_medium` | `64x64` (256) | 14,293 (1,776 / 980) | 13,597 (175 / 73) | 11,654 | 121.2 | 0.89% | 99.11% | 1.05x |
| `pat1_notpatcopy_medium` | `64x64` (256) | 7,628 (378 / 232) | 7,911 (143 / 87) | 7,405 | 120.0 | 1.52% | 98.48% | 0.96x |
| `pixpat_color_patcopy_small` | `16x16` (512) | 2,514 (334 / 314) | 3,162 (194 / 145) | 2,209 | 246.5 | 7.80% | 92.20% | 0.80x |
| `pixpat_color_patcopy_medium` | `64x64` (256) | 7,710 (643 / 281) | 7,885 (279 / 275) | 7,927 | 123.2 | 1.56% | 98.44% | 0.98x |
| `pixpat_color_patcopy_large` | `256x192` (64) | 20,247 (194 / 193) | 19,976 (223 / 144) | 18,846 | 32.6 | 0.16% | 99.84% | 1.01x |
| `pixpat_rgb_patcopy_medium` | `64x64` (256) | 6,476 (158 / 127) | 6,366 (186 / 151) | 6,920 | 121.2 | 1.90% | 98.10% | 1.02x |
| `pixpat_color_patxor_medium` | `64x64` (256) | 33,371 (1,347 / 724) | 34,270 (296 / 279) | 34,481 | 141.5 | 0.41% | 99.59% | 0.97x |

## Epistemic boundaries and non-claims

- **What is `VERIFIED`:** Startup-subtracted Finder patterned-fill op/pixel taxonomy on Mac OS
  9.2.2 `v02.28` (`quake3-installed.dsk`, `640x480x32`, `VM on`), `accl_params + 0x280` pattern
  kind classification (`0/1/2`), bit-exact pixel equivalence across `off`/`on`/`fallback_hook`,
  and separation of host rejection overhead (`1.01%`) from guest fallback drawing cost (`98.99%`)
  in `QdPatternMeasure`.
- **What is `UNMEASURED`:** Proprietary commercial drawing applications (AppleWorks Paint/Draw,
  Photoshop patterned fills, MacPaint) under interactive user workflows; `VM off` and `1024x768`
  Finder sessions (where desktop background tiling would scale with window/desktop size if a user
  enables a textured Appearance desktop pattern).
- **No-forging line:** All counts, digests, and timings came from unmodified Mac OS 9.2.2 Native
  QuickDraw execution on fresh private APFS clones; no guest counter, PixMap, or timer was forged.
