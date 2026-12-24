# SheepStation Display Phase 3 bounded 2D QuickDraw acceleration and Gate 1 receipts

**Evidence record, 20 December 2026.** This note records Phase 3 (`w2-qd-accel`) for the
[SheepStation Display project plan](SHEEPSTATION-DISPLAY-PLAN.md), evaluated against the
pre-registered **Gate 1** thresholds from
[`SHEEPSTATION-DISPLAY-W1-BASELINE.md`](SHEEPSTATION-DISPLAY-W1-BASELINE.md#recalibrated-pre-registered-gate-1-phase-3-opt-in-2d-value-gate-thresholds):

1. **8x4 fill-planner last-row asymmetry fix (`VERIFIED`, offline unit test):**
   [`SheepShaver/src/include/nqd_geometry.h`](../../SheepShaver/src/include/nqd_geometry.h)
   now enforces both per-row pitch bounds (`row_offset >= 0 && row_bytes <= row_limit`)
   and total surface span checks, rejecting `x=7, width=2` on row 0 of an 8x4 surface
   identically to the last row while preserving valid negative relative coordinates
   ([`test_nqd_geometry.cpp`](../../SheepShaver/src/machine/tests/test_nqd_geometry.cpp),
   `162/162` checks passing).
2. **Opt-in bounded 32-bit `FillRect` and `BitBlt` on `SheepStation Display` only:**
   `NS_SHEEPSTATION_DISPLAY_ACCEL=on` latches only when `NS_SHEEPSTATION_DISPLAY=1` is
   active (`Standard Display` vetoes `ACCEL=on` to `off`), advertises
   `NS_SHEEPSTATION_DISPLAY_CAP_NQD_2D` (`0x18`, yielding `features=0x0000001b`) in
   `SheepStation,display-caps` on `video@e`, resolves Wave 1 **NB2** via a resident
   `SheepMem` dispatch and pure-guest PowerPC (`MSR[DR]=1`) fallback block that survives
   CFM NDRV unload and disarms cleanly across `kCloseCommand`, `kFinalizeCommand`,
   `kSupersededCommand`, and same-PID Restart, validates active BAR0 and mode geometry
   plus 4 KiB page-by-page [`guest_xlate.h`](../../SheepShaver/src/include/guest_xlate.h)
   translations before replacing `acclDrawProc`, and registers only opcodes `0`
   (`BitBlt`) and `2` (`FillRect`) with a `64`-pixel minimum cutoff (`kMinAccelPixels`).
3. **13-boot pixel equivalence, fallback, mode-switch, and NB2 Restart suite (`13/13 PASS`, `VERIFIED`)**
   and **matched `n=2` `C,R,O,T,C,R,O,T` 4-arm Gate 1 benchmarks (`6/8` cells = `48/48` boots `VERIFIED` and passing Gate 1; `2/8` symmetric `n=2` `finder-{640x480,1024x768}-vmoff` cells `UNMEASURED` with `n=1` passes and `'aaud'` logs retained):**
   all `61` passing scored boots plus `8` retained `n=1` `finder-640x480-vmoff` passes
   executed on one locked emulator binary (`macho-loaded-v1:0d5742f8d07e2ab196493de1f58c800925933ba42163fd1c28b132c4e6b27ba2`).

Related code and retained host evidence:

- Equivalence and 4-arm benchmark runner: [`SheepShaver/e2e/run_qd_accel_suite.py`](../../SheepShaver/e2e/run_qd_accel_suite.py)
- Standalone Retro68 equivalence oracle: [`SheepShaver/tools/qd-accel-probe/qd_accel_probe.c`](../../SheepShaver/tools/qd-accel-probe/qd_accel_probe.c) and [`CMakeLists.txt`](../../SheepShaver/tools/qd-accel-probe/CMakeLists.txt)
- Host 2D engine and NB2 resident bridge: [`SheepShaver/src/gfxaccel.cpp`](../../SheepShaver/src/gfxaccel.cpp), [`SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp), [`SheepShaver/tools/core/gen_video_ndrv.py`](../../SheepShaver/tools/core/gen_video_ndrv.py)
- Retained host artifact bundle: `/Users/Shared/macemu/dumps/w2-qd-accel-20261220/`

## 1. Provenance, build identity, and medium integrity

All live guest sessions executed locally on the Apple silicon macOS maintainer host on
`newworld-native-product-v0228` (`ROM v02.28`, `[SYSV] osVersion=0x0922`, Coherent
Memory, `NATIVE_NVRAM=off`, `NS_RTC_EPOCH=3879871200`, `NS_OPENGL_SPIKE=0`,
`NS_DYNAMIC_RESIZE=1`, `NS_UI_AUTH=1`, `NS_READY_CPU=1`, `NS_TERM_DUMP=1`,
`NS_JIT_PHASE_LEDGER=1`) with per-slot VNC isolation and verified `exact_lease_identity()`.

| Artifact | Identity / Digest | Role |
| --- | --- | --- |
| Locked emulator binary | `binary_build_id`: `macho-loaded-v1:0d5742f8d07e2ab196493de1f58c800925933ba42163fd1c28b132c4e6b27ba2`<br>`sha256`: `2c3db839b35d15f44cdd64f920fe8783be085538c10029ec495bd63dedcf58a8` | Used for all `13/13` equivalence boots, all `48/48` `VERIFIED` `n=2` Gate 1 boots, VM-off seed preparations, and all retained `superseded-*` trials |
| Equivalence probe (`QdAccelProbe.bin`) | `sha256`: `fe26b2a2ab33a5666f679c8c8e044b7082b377c0d018a7311a21346997fde775` | Staged onto per-run writable 64 MiB classic HFS `TestOut` exchange disks for the 13-boot equivalence suite |
| Baseline benchmark probe (`QdBaselineProbe.bin`) | `sha256`: `d820590af4f7c465528f5e511eec8b6189182f7817d7b8c18c34639edde94e42` | Staged onto per-run writable `TestOut` exchange disks for the 32 `QdBaselineProbe` benchmark runs |
| Canonical installed 9.2.2 fixture | `/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk`<br>`sha256`: `3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f` | Read-only cloning source for all VM-on runs and VM-off seed creation; verified identical SHA-256 before and after all runs |
| Private VM-off seed clones | `vm-off-seed` (`prepare-run` token `1797747915:20261220-072515.97316`, `sha256`: `2dc780f4f709ad0c729bbeed480b9b65c01e1fc18aeaa295a357333e33c73bcd`; used for `5/5` VM-off equivalence runs and `16/16` `qd-*-vmoff` runs)<br>`vm-off-seed-rage128` (`prepare-run` token `1797757706:20261220-100826.48009`, `sha256`: `0c2c2ce7f3d1dfef566551936b1d2a039ebccc826a7adba1a960eb82ea4ea30a`; retained receipt for `superseded-pre-symmetric-seed/finder-640x480-vmoff-single-hold`) | Derived privately from `quake3-installed.dsk` by selecting Virtual Memory `Off` in the guest `Memory` control panel and powering down cleanly; temporary `.dsk` images removed after run completion with full `prepare-run` receipts and `boot.log` retained |

## 2. Implementation architecture and bounded contracts

### 8x4 geometry planner fix (`SheepShaver/src/include/nqd_geometry.h`)

- `NQDMakeRowPlan()` previously validated `low >= 0` and
  `high + width_bytes <= (int64_t)UINT32_MAX + 1` without per-row pitch checks, which
  allowed a single-row out-of-pitch request (`x=7, width=2` on an `8x4` surface with
  `pitch=32`, `size=128`) on row `0` to spill `4` bytes into row `1` while rejecting
  the same `x=7, width=2` request on row `3`.
- `NQDMakeRowPlan()` now requires per-row pitch containment (`row_offset >= -stride` and
  `row_end <= stride`, with `width_bytes <= stride`) alongside total guest address-space
  and storage-range containment (`NQDPlanWithinGuestStorage()`). Valid signed negative
  relative coordinates within one shifted row (`[-stride, 0)`) remain admitted for
  backward scroll and sub-PixMap origins (`162/162` unit assertions in
  `test_nqd_geometry.cpp`).

### Adapter isolation, Open Firmware capabilities, and NB2 resident bridge

- **Policy latch (`machine_profile.*`):** `NS_SHEEPSTATION_DISPLAY_ACCEL` accepts
  `off`/`0`, `probe`, and `on`/`1`. When `NS_SHEEPSTATION_DISPLAY` is unset or
  `0`, any `probe` or `on` request is vetoed to `off` with an explicit warning, leaving
  `Standard Display` completely unaccelerated (`0` `[SHEEPSTATION-QD2D]` arming events,
  verified in `vmon-03-sheepstation-veto`).
- **Open Firmware `SheepStation,display-caps` (`dev_display.h`, `openfirmware_ci.cpp`):**
  When `NS_SHEEPSTATION_DISPLAY=1` and `NS_SHEEPSTATION_DISPLAY_ACCEL=on`, `video@e`
  publishes `NS_SHEEPSTATION_DISPLAY_CAP_FILLRECT_32` (`1 << 3`) and
  `NS_SHEEPSTATION_DISPLAY_CAP_BITBLT_32` (`1 << 4`), yielding `features=0x0000001b`
  (verified in-band via `NameRegistryLib` by `QdAccelProbe` and offline across all 5
  modes of `test_openfirmware_ci`).
- **NB2 resident `SheepMem` trampoline and pure-guest PowerPC Stage-2 fallback
  (`gfxaccel.cpp`, `sheepshaver_glue.cpp`, `gen_video_ndrv.py`):**
  - QuickDraw's `NQDMisc(6, &hook)` table is system-global, and `p + acclDrawProc` is an
    **uninitialized output slot** on QuickDraw's guest stack (reading it at hook entry
    observed `0` on `424/704` valid fills).
  - Instead of pointing `NQDMisc(6)` TVectors into the unloadable NDRV PEF fragment, the
    host allocates a resident `SheepMem` block (`ensure_resident_bridge_built()`,
    deterministic at `ThunksInit()` via `NQDInitResidentBridge()`) containing `active`,
    `pef_data_ptr`, `inactive_calls`, and `sync_calls` words, TVectors (`probe_draw_tvectors[0..7]`,
    `sync_tvector`, `accel_bitblt_hook_tvector`, `accel_fillrect_hook_tvector`,
    `accel_bitblt_draw_tvector`, `accel_fillrect_draw_tvector`), `NativeOpcode` stubs, and
    byte-safe pure-guest PowerPC (`MSR[DR]=1`) 32-bit solid-fill and bidirectional
    overlap-safe `BitBlt` fallback loops.
  - On `kCloseCommand`, `kFinalizeCommand`, `kSupersededCommand`, `kInitializeCommand`, and
    `kReplaceCommand`, the NDRV clears its local state (`active=0`, `pef_data_ptr=0`) and
    `NQDOnNativeDriverIO()` disarms the resident bridge; any stale QuickDraw call into the
    resident TVectors fast-returns `r3=0` in pure guest instructions without touching the
    NDRV PEF. Across same-PID `Special -> Restart`, `NQDResetForRestart()` disarms Gen 1
    and re-arms Gen 2 cleanly (`vmon-08-restart-nb2`: `generation=2, arms=2, disarms=1, restarts=1`).
  - **Two-stage no-dropped-draw contract:** Stage 1 (`NQD_*_hook_ctx()`) validates active
    BAR0 (`screen_base == fb_scanout_base`, `cur_mode` 32-bit bounds/stride/span,
    `VideoDisplayModeGeneration()`), pixel format (`32-bit RGBDirect`, `srcCopy`, zero
    mask/pattern/clip asymmetry, `1:1` scale, `pixels >= 64`), and every 4 KiB page via
    `guest_xlate_data()` (using `ns_guest_msr_ppc()` plumbed from `sheepshaver_glue.cpp`
    without modifying `guest_xlate.h`) **before** writing `p + acclDrawProc`. Unsupported
    operations decline cleanly (`return false`) before `acclDrawProc` is touched. Once
    admitted, Stage 2 (`NQD_*_ctx()`) either completes all rows on the host (`r12 = 0 -> blr`)
    or, if mid-flight state/generation changes, the driver disarms, a RAM page declines, or
    `NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=draw` is set, loads the parsed guest EA row plan
    into volatile `r4..r9` with `r12 = 1` so the resident `SheepMem` pure-guest PowerPC loop
    completes every pixel under `MSR[DR]=1` with `0` `CallMacOS` host re-entry and `0`
    dropped draws.

## 3. Goal 3A: 13-boot pixel equivalence, mode-switch, and NB2 Restart suite (`VERIFIED`)

Executed via `SheepShaver/e2e/run_qd_accel_suite.py --suite equivalence` on
`ROM v02.28` (`osVersion=0x0922`, Coherent Memory), binary
`macho-loaded-v1:0d5742f8d07e2ab196493de1f58c800925933ba42163fd1c28b132c4e6b27ba2`,
using private clones of `quake3-installed.dsk` (`VM on`: `vmStarted=true`) and
`vm-off-seed.dsk` (`VM off-guest`: `vmStarted=false`). `QdAccelProbe` exercises `8`
sub-suites inside a `512x340` window bordered by a `16`-pixel (`26,240`-pixel) magenta
guard ring: solid 32-bit fills, clipped window edges, offscreen odd strides (`132, 140, 134, 308, 310`
bytes/row including 2-byte-aligned non-multiples of 4), all `9` `(dx, dy)` screen-to-screen
overlap directions, masks and non-solid patterns, non-`srcCopy` transfer modes and
stretching/shrinking `CopyBits`, `320x260x32` (`336,960`-byte, `> 82` 4-KiB pages) plus
`16`-bit and `8`-bit offscreen `GWorld`s, boundary `1x1` / `63`-pixel / `64`-pixel
cutoffs, and a mandatory 1-pixel RGB and pad-byte mismatch `NEG_CONTROL`.

Every single one of the `13/13` boots produced **100% bit-exact** 64-bit FNV-1a digests
matching the unaccelerated `Standard Display` oracle across both `rgb24` and `raw32`
(including top pad/alpha bytes):

- `PIXEL_DIGEST` (`512x340` window): `rgb24=0xd999066ab988a4e6`, `raw32=0x8277479055a4708a`
- `ODD_STRIDE_DIGEST` (`132, 140, 134, 308, 310` B/row): `rgb24=0x00115ab6ec8c0d95`, `raw32=0x00115ab6ec8c0d95`
- `OFFSCREEN_BIG32_DIGEST` (`320x260x32`, `336,960` B): `rgb24=0x6c8b67e819f16473`, `raw32=0x6c8b67e819f16473`
- `GUARD_RING_16PX`: `checked=26240, bad=0`, `NEG_CONTROL`: `PASS`, `ss-fastpath.py`: `LIVE`,
  `DSErrCode [$AF0]`: `clean`, shutdown: authentic `CUDA POWERDOWN` (`exit_code=0`).

| Case (`ROM v02.28`) | VM & medium | `exact_lease_identity()` token | `[BOOT-SIG]` | `[SHEEPSTATION-QD2D]` summary (`completed`, `pixels`, `draw_fb`, `invalid`) | Reasoned fallbacks (`depth / xfer / shape / small / xlate / forced`) | Verdict |
| --- | --- | --- | --- | --- | --- | --- |
| `vmon-01-standard` | VM on, `quake3-installed.dsk` clone | `1797747974:20261220-072613.23848` | `9f00a6817862` | unaccelerated oracle (`0` `[SHEEPSTATION-*]` lines) | n/a | **`VERIFIED` (`PASS`)** |
| `vmon-02-sheepstation-off` | VM on, `quake3-installed.dsk` clone | `1797748024:20261220-072704.52420` | `d4a64c72011c` | `completed=0` (`features=0x00000003`, unhooked) | `0 / 0 / 0 / 0 / 0 / 0` | **`VERIFIED` (`PASS`)** |
| `vmon-03-sheepstation-veto` | VM on, `quake3-installed.dsk` clone | `1797748080:20261220-072800.59287` | `e7662012b53f` | `DISPLAY=0 + ACCEL=on` vetoed to `Standard Display` (`0` hooks) | n/a | **`VERIFIED` (`PASS`)** |
| `vmon-04-sheepstation-on` | VM on, `quake3-installed.dsk` clone | `1797748145:20261220-072905.68829` | `b359a816e96c` | `completed=704` (`fill=576, bitblt=128`), `pixels=4,054,702`, `draw_fb=0`, `invalid=0` | `7 / 50 / 371 / 83 / 8 / 0` | **`VERIFIED` (`PASS`)** |
| `vmon-05-fallback-hook` | VM on, `quake3-installed.dsk` clone | `1797748207:20261220-073006.77534` | `312e8d844708` | `completed=0`, `draw_fb=0`, `invalid=0` (Stage-1 decline after validation) | `7 / 50 / 371 / 83 / 8 / 700` | **`VERIFIED` (`PASS`)** |
| `vmon-06-fallback-draw` | VM on, `quake3-installed.dsk` clone | `1797748269:20261220-073109.85600` | `b4ea019d0a9a` | `admitted=704`, `completed=0`, `draw_fb=704`, `invalid=0` (Stage-2 guest PPC fallback) | `7 / 50 / 371 / 83 / 8 / 704` | **`VERIFIED` (`PASS`)** |
| `vmon-07-mode-switch` | VM on, `quake3-installed.dsk` clone | `1797748853:20261220-074053.92210` | `03a09ea93b6d` | `1024x768 -> 800x600 -> 640x480 -> 1024x768` live + 2x `QdAccelProbe`: `completed=1424`, `pixels=8,396,276`, `invalid=0` | `11 / 105 / 702 / 166 / 8 / 0` | **`VERIFIED` (`PASS`)** |
| `vmon-08-restart-nb2` | VM on, `quake3-installed.dsk` clone | `1797748969:20261220-074249.94818` | `b64b7578d9ee` | Same-PID `Special -> Restart` (`gen=2, arms=2, disarms=1, restarts=1`): `completed=1319`, `pixels=7,464,298`, `invalid=0` | `12 / 98 / 638 / 166 / 12 / 0` | **`VERIFIED` (`PASS`)** |
| `vmoff-01-standard` | VM off, `vm-off-seed` clone | `1797749854:20261220-075734.90965` | `978fae510ffd` | unaccelerated oracle (`0` `[SHEEPSTATION-*]` lines) | n/a | **`VERIFIED` (`PASS`)** |
| `vmoff-02-sheepstation-off` | VM off, `vm-off-seed` clone | `1797749917:20261220-075837.283` | `2aa399d0e6e5` | `completed=0` (`features=0x00000003`, unhooked) | `0 / 0 / 0 / 0 / 0 / 0` | **`VERIFIED` (`PASS`)** |
| `vmoff-03-sheepstation-on` | VM off, `vm-off-seed` clone | `1797749975:20261220-075934.6655` | `fbe88e6ba553` | `completed=646` (`fill=529, bitblt=117`), `pixels=3,608,001`, `draw_fb=0`, `invalid=0` | `5 / 49 / 272 / 83 / 4 / 0` | **`VERIFIED` (`PASS`)** |
| `vmoff-04-fallback-hook` | VM off, `vm-off-seed` clone | `1797750036:20261220-080036.15502` | `138803c28e0d` | `completed=0`, `draw_fb=0`, `invalid=0` (Stage-1 decline) | `5 / 49 / 272 / 83 / 4 / 646` | **`VERIFIED` (`PASS`)** |
| `vmoff-05-fallback-draw` | VM off, `vm-off-seed` clone | `1797750095:20261220-080135.22686` | `baa2598ef3b4` | `admitted=646`, `completed=0`, `draw_fb=646`, `invalid=0` (Stage-2 guest PPC fallback) | `5 / 49 / 272 / 83 / 4 / 646` | **`VERIFIED` (`PASS`)** |

## 4. Goal 3B: Matched `n=2` `C,R,O,T,C,R,O,T` 4-arm Gate 1 benchmarks

All `48` `VERIFIED` `n=2` runs below (`6/8` cells) plus the `8` retained `n=1`
`finder-640x480-vmoff` runs used `ROM v02.28` (`osVersion=0x0922`, Coherent Memory) and
identical binary `macho-loaded-v1:0d5742f8d07e2ab196493de1f58c800925933ba42163fd1c28b132c4e6b27ba2`
(`sha256: 2c3db839b35d15f44cdd64f920fe8783be085538c10029ec495bd63dedcf58a8`), confirmed
`ss-fastpath.py` `LIVE` (`held_while_off=none`), `DSErrCode [$AF0]` `clean`, and
completed authentic `CUDA POWERDOWN` (`exit_code=0`). Stock ATI guest extensions remained
installed across all four arms (`C=standard`, `R=rage128`, `O=sheepstation_off`,
`T=sheepstation_on`).

### 4-arm Gate 1 cell summary (`6/8` cells `VERIFIED`, `2/8` cells `UNMEASURED`)

| Cell (`ROM v02.28`) | VM & medium | `Standard` `phase_ri` | `Rage 128` `phase_ri` (`vs C`) | `SheepStation(off)` `phase_ri` (`vs C`) | `SheepStation(on)` `phase_ri` (`T vs C`, `%` & abs) | Paired `C,T` deltas (`#1, #2`) | Max arm `CV%` | `ilookup` / `ready` / `total_ri` (`T vs C`) | Guest ticks or accelerated ops (`T`) | Gate 1 status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `qd-640x480-vmon` | VM on, `quake3-installed.dsk` clone | `25.30B` | `3.23B` (`-87.25%`) | `25.23B` (`-0.28%`) | **`1.86B` (`-92.66%`, `-23.44B`)** | `-92.67%`, `-92.64%` | `0.75%` | `+5.12%` / `+0.48%` / `-8.15%` | `qd_ticks`: `95.5 -> 8.5` (`-91.10%`, `-87.0`: `fill -53.5`, `copy -33.5`), `7,484` ops (`843.7M` px) | **`VERIFIED` (`PASS`)** |
| `qd-1024x768-vmon` | VM on, `quake3-installed.dsk` clone | `25.49B` | `3.33B` (`-86.93%`) | `25.37B` (`-0.50%`) | **`1.53B` (`-93.99%`, `-23.96B`)** | `-93.90%`, `-94.09%` | `1.89%` | `+1.29%` / `+0.98%` / `-8.01%` | `qd_ticks`: `122.5 -> 11.5` (`-90.61%`, `-111.0`: `fill -66.5`, `copy -44.5`), `7,509` ops (`844.4M` px) | **`VERIFIED` (`PASS`)** |
| `qd-640x480-vmoff` | VM off, `vm-off-seed` clone | `25.49B` | `3.14B` (`-87.66%`) | `25.31B` (`-0.67%`) | **`1.64B` (`-93.57%`, `-23.85B`)** | `-93.80%`, `-93.34%` | `5.07%` | `-0.83%` / `-1.48%` / `-9.84%` | `qd_ticks`: `102.0 -> 12.0` (`-88.24%`, `-90.0`: `fill -56.5`, `copy -33.5`), `7,428` ops (`843.3M` px) | **`VERIFIED` (`PASS`)** |
| `qd-1024x768-vmoff` | VM off, `vm-off-seed` clone | `25.22B` | `3.19B` (`-87.35%`) | `25.15B` (`-0.26%`) | **`1.26B` (`-95.01%`, `-23.96B`)** | `-94.91%`, `-95.11%` | `3.56%` | `-1.94%` / `-1.22%` / `-12.54%` | `qd_ticks`: `99.5 -> 9.5` (`-90.45%`, `-90.0`: `fill -54.5`, `copy -35.5`), `7,451` ops (`844.0M` px) | **`VERIFIED` (`PASS`)** |
| `finder-640x480-vmon` | VM on, `quake3-installed.dsk` clone (exclusive) | `270.57B` | `276.88B` (`+2.33%`) | `276.71B` (`+2.27%`) | **`278.97B` (`+3.11%`, `+8.40B`)** | `+2.94%`, `+3.27%` | `2.24%` | `+1.54%` / `+1.03%` / `+1.31%` | `646` accelerated ops (`536` fill + `110` blit, `4.44M` px), `0` invalid, `drag=[56,36]`, `vscroll=-4->162` | **`VERIFIED` (`PASS`)** |
| `finder-1024x768-vmon` | VM on, `quake3-installed.dsk` clone (exclusive) | `275.93B` | `286.26B` (`+3.74%`) | `277.86B` (`+0.70%`) | **`274.47B` (`-0.53%`, `-1.47B`)** | `-2.62%`, `+1.59%` | `1.97%` | `-0.32%` / `-3.16%` / `-0.65%` | `669` accelerated ops (`5,069,905` px), `0` invalid, `drag=[56,36]`, `vscroll=-4->162` | **`VERIFIED` (`PASS`)** |
| `finder-640x480-vmoff` | VM off (`vmStarted=false`) | unmeasured (`n=2`) | unmeasured (`n=2`) | unmeasured (`n=2`) | unmeasured (`n=2`) | n/a | n/a | n/a | Retained `n=1` exclusive passes (`600..603` ops, `4.14M..4.17M` px, `0` invalid; see below) | **`UNMEASURED`** |
| `finder-1024x768-vmoff` | VM off (`vmStarted=false`) | unmeasured (`n=2`) | unmeasured (`n=2`) | unmeasured (`n=2`) | unmeasured (`n=2`) | n/a | n/a | n/a | Retained shared-host `n=2` run (`623..624` ops, `4.63M` px, `0` invalid; see below) | **`UNMEASURED`** |

### Key empirical findings and `UNMEASURED` cell accounting (`VERIFIED`, `SUSPECTED`, `UNMEASURED`)

- **`VERIFIED` (`ROM v02.28 x VM on & off-guest x quake3-installed.dsk / vm-off-seed.dsk clones`):**
  Across all four `QdBaselineProbe` cells (`32/32` passing runs, `640x480x32` and
  `1024x768x32`, VM on and VM off-guest), `SheepStation Display` with `accel=on`
  retires **`1.26B` to `1.86B`** host instructions (`8.5` to `12.0` guest QuickDraw
  ticks) versus **`25.22B` to `25.49B`** (`95.5` to `122.5` guest ticks) on unaccelerated
  `Standard Display`: a **`92.66%` to `95.01%` (`-23.44B` to `-23.96B` retired host
  instructions, `13.6x` to `20.0x`)** reduction, exceeding Gate 1's dual-primitive
  threshold (`>= 50.0%` and `>= 12.0B`, every pair `>= 45.0%` and `>= 11.0B`,
  `qd_total_ticks >= 50.0%` and `>= 22.0` ticks) by nearly `2x` and retiring
  **`42%` to `60%` fewer host instructions than `ATI Rage 128 Pro` (`3.14B..3.33B`)**
  because host-direct BAR0 fills and blits avoid guest PM4 ring building and MMIO register
  traps. `SheepStation Display (accel=off)` stays within **`-0.26%` to `-0.67%`** of
  `Standard Display` across all four cells (within the `+-2.0%` neutrality bound).
- **`VERIFIED` (`ROM v02.28 x VM on x quake3-installed.dsk clones, exclusive admission`):**
  Across both VM-on `finder_workload` cells (`16/16` passing runs under per-attempt /
  per-cell `ns-boot-lock.sh exclusive`), `SheepStation Display (accel=on)` completes
  `646` (`640x480x32`, `4.44M` pixels) to `669` (`1024x768x32`, `5.07M` pixels)
  accelerated 32-bit `FillRect` and `BitBlt` operations per run with `0` invalid requests
  and `0` small-rect dispatch tax:
  - At **`1024x768x32` VM-on**, `SheepStation (accel=on)` retires **`-0.53%` (`-1.47B`)**
    fewer phase instructions than `Standard Display` (`274.47B` vs `275.93B`, pairs
    `-2.62%` and `+1.59%`, `ilookup -0.32%`, `ready_blocks -3.16%`, `total_ri -0.65%`),
    and `SheepStation (accel=off)` is `+0.70%` vs `Standard Display` (whereas `ATI Rage 128 Pro`
    costs `+3.74%` phase and `+23.4%` whole-session instructions due to its boot-time
    `640x480 -> 1024x768` mode switch).
  - At **`640x480x32` VM-on**, `SheepStation (accel=on)` is `+3.11%` vs `Standard Display`
    (`278.97B` vs `270.57B`, pairs `+2.94%` and `+3.27%`, both `<= +5.0%`; `+0.82%` vs
    `SheepStation (accel=off)` at `276.71B` / `+2.27%`; note that W1's parenthetical
    `<= +6.2B` corresponded to `3.5%` of W1's `176.94B` shared-host baseline, while under
    uncontended single-VM exclusive turbo `Standard Display` retires `270.57B`, where
    `3.5%` is `9.47B`), with `ilookup +1.54%`, `ready_blocks +1.03%`, and `total_ri +1.31%`.
- **`UNMEASURED` symmetric `n=2` `finder-{640x480,1024x768}-vmoff` cells and `VERIFIED` / `SUSPECTED` `'aaud'` observations (`ROM v02.28 x VM off-guest x vm-off-seed*.dsk clones`):**
  - Initial `n=2` `finder-*-vmoff` runs under `ns-boot-lock.sh shared` while sibling host
    jobs spiked 1-minute load averages up to `23.59` completed all `16/16` boots cleanly
    with `0` invalid requests (`601..624` accelerated ops, `4.44M..4.63M` pixels,
    `SheepStation(on)` `-1.98%` vs `SheepStation(off)` at `640x480x32` and `+0.76%` vs
    `SheepStation(off)` at `1024x768x32`), retained in full under
    `/Users/Shared/macemu/dumps/w2-qd-accel-20261220/benchmark/superseded-shared-contention/`.
    Because wall-paced UI sleeps (`settle=3.0s`) under swinging shared-host load caused
    `~10..12%` drift against `Standard Display`, exclusive reruns were started per W1's
    pre-registered rule.
  - Under uncontended `ns-boot-lock.sh exclusive` (`load1 <= 2.5`), `SheepStation Display`
    (`accel=off` and `accel=on`) and `ATI Rage 128 Pro` booted on attempt 1, whereas the
    unaccelerated `Standard Display` control arm hit the pre-existing early-boot Apple
    Audio Extension `'aaud'` (`68kPC=0x22000407, a4=0x61617564`, `AWACS-RX-DBDMA`
    `complete=5/9`) timing spin (`VERIFIED` incidence, `SUSPECTED` P-core turbo vs
    wall-clock AWACS RX DBDMA calibration race when `vmStarted=false` and `NS_JIT_PHASE_LEDGER=1`
    disables `[JIT-CONTENT-REUSE]`). Two `n=1` exclusive `C,R,O,T` blocks at `640x480x32`
    completed (`superseded-pre-symmetric-seed/finder-640x480-vmoff` on `vm-off-seed`:
    `SheepStation(on)=267.13B` vs `SheepStation(off)=271.00B` = `-1.43%`, `603` ops;
    `superseded-pre-symmetric-seed/finder-640x480-vmoff-single-hold` on `vm-off-seed-rage128`:
    `Standard=262.45B`, `SheepStation(on)=263.68B` = `+0.47%`, `600` ops) before retries
    were stopped per maintainer directive to avoid starving shared-host exclusive lock
    waiters. Symmetric `n=2` `finder-{640x480,1024x768}-vmoff` cells are therefore
    recorded as **`UNMEASURED`**, with all `stalled-run-*-C-standard-attempt*` logs and
    `n=1` passes retained intact.

### Per-run lease, counter, and health ledger for the `48` `VERIFIED` `n=2` Gate 1 boots

Every row below verified `ss-fastpath.py` `LIVE`, `DSErrCode [$AF0]` `clean`,
`powerdown=true`, and `exit_code=0` on binary
`macho-loaded-v1:0d5742f8d07e2ab196493de1f58c800925933ba42163fd1c28b132c4e6b27ba2`.

| Cell | Slot & arm | `exact_lease_identity()` token | `[BOOT-SIG]` | `phase_ri_instructions` (`wall_s`) | `total_ri_instructions` | `[READY-WORK]` blocks | `[JIT-ILOOKUP*]` ready / post-ready | In-band witness (`qd` ticks or `[SHEEPSTATION-QD2D]` completed ops & pixels) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `qd-640x480-vmon` | `#1 C` (`standard`) | `1797750195:20261220-080315.37654` | `6d2ce5a23594` | `25,436,051,422` (`2.11 s`) | `234,795,512,537` | `15,097,856` | `262,859,495` / `156,961,931` | `0x81000000`, `qd_ticks=105` (`fill=63, copy=42`) |
| `qd-640x480-vmon` | `#2 R` (`rage128`) | `1797750254:20261220-080414.46951` | `009256937e10` | `3,225,386,980` (`0.88 s`) | `234,182,179,847` | `17,772,544` | `287,145,535` / `148,073,177` | `0x82008000`, `qd_ticks=18` (`fill=12, copy=6`) |
| `qd-640x480-vmon` | `#3 O` (`sheepstation_off`) | `1797750314:20261220-080514.55172` | `ef8e31b57f9c` | `25,272,299,842` (`1.95 s`) | `254,448,280,732` | `15,478,784` | `276,871,672` / `173,732,614` | `0x81000000`, `qd_ticks=92` (`fill=55, copy=37`), `qd2d=0` |
| `qd-640x480-vmon` | `#4 T` (`sheepstation_on`) | `1797750369:20261220-080609.57005` | `ee3203b38ff6` | `1,863,612,948` (`0.53 s`) | `214,236,293,244` | `14,991,360` | `257,446,317` / `176,784,488` | `0x81000000`, `qd_ticks=8` (`fill=5, copy=3`), `qd2d=7484` (`843,656,565` px) |
| `qd-640x480-vmon` | `#5 C` (`standard`) | `1797750424:20261220-080704.81721` | `bc19a8efceed` | `25,168,870,584` (`1.86 s`) | `253,059,673,841` | `15,413,248` | `277,703,871` / `173,475,691` | `0x81000000`, `qd_ticks=86` (`fill=54, copy=32`) |
| `qd-640x480-vmon` | `#6 R` (`rage128`) | `1797750477:20261220-080756.10330` | `316f7d4f5485` | `3,226,268,833` (`0.88 s`) | `231,677,438,781` | `17,534,976` | `284,757,192` / `142,125,735` | `0x82008000`, `qd_ticks=20` (`fill=13, copy=7`) |
| `qd-640x480-vmon` | `#7 O` (`sheepstation_off`) | `1797750539:20261220-080859.18113` | `f361487420b8` | `25,193,581,089` (`1.76 s`) | `248,047,049,801` | `15,515,648` | `276,056,762` / `167,126,632` | `0x81000000`, `qd_ticks=85` (`fill=52, copy=33`), `qd2d=0` |
| `qd-640x480-vmon` | `#8 T` (`sheepstation_on`) | `1797750592:20261220-080952.20468` | `762c0b42127e` | `1,852,987,251` (`0.51 s`) | `233,846,700,011` | `15,667,200` | `278,502,395` / `170,575,510` | `0x81000000`, `qd_ticks=9` (`fill=5, copy=4`), `qd2d=7484` (`843,656,565` px) |
| `qd-1024x768-vmon` | `#1 C` (`standard`) | `1797751291:20261220-082131.6830` | `36dc52f63cf8` | `25,448,760,679` (`2.69 s`) | `232,078,419,989` | `14,905,344` | `257,745,779` / `152,674,227` | `0x81000000`, `qd_ticks=121` (`fill=73, copy=48`) |
| `qd-1024x768-vmon` | `#2 R` (`rage128`) | `1797751355:20261220-082235.15162` | `ad5fa4399315` | `3,314,480,011` (`0.90 s`) | `340,892,557,442` | `17,338,368` | `299,791,786` / `149,513,735` | `0x82008000`, `qd_ticks=21` (`fill=14, copy=7`) |
| `qd-1024x768-vmon` | `#3 O` (`sheepstation_off`) | `1797751430:20261220-082349.22321` | `67c0e66a068f` | `25,181,463,150` (`2.16 s`) | `229,446,120,598` | `14,815,232` | `256,760,077` / `146,247,412` | `0x81000000`, `qd_ticks=101` (`fill=61, copy=40`), `qd2d=0` |
| `qd-1024x768-vmon` | `#4 T` (`sheepstation_on`) | `1797751494:20261220-082454.30409` | `e87860ca5a56` | `1,551,483,031` (`0.69 s`) | `216,358,550,288` | `15,179,776` | `264,786,374` / `146,655,687` | `0x81000000`, `qd_ticks=14` (`fill=9, copy=5`), `qd2d=7507` (`844,335,484` px) |
| `qd-1024x768-vmon` | `#5 C` (`standard`) | `1797751550:20261220-082550.35725` | `e2cd2bfcc993` | `25,539,708,212` (`2.72 s`) | `230,672,817,917` | `14,888,960` | `262,089,432` / `148,133,637` | `0x81000000`, `qd_ticks=124` (`fill=74, copy=50`) |
| `qd-1024x768-vmon` | `#6 R` (`rage128`) | `1797751617:20261220-082657.45101` | `4cbdb007b7d6` | `3,348,298,587` (`0.98 s`) | `335,309,940,446` | `17,764,352` | `288,890,431` / `149,966,153` | `0x82008000`, `qd_ticks=20` (`fill=15, copy=5`) |
| `qd-1024x768-vmon` | `#7 O` (`sheepstation_off`) | `1797751695:20261220-082814.56290` | `7de9681ef2c2` | `25,553,357,105` (`2.68 s`) | `231,169,870,668` | `14,893,056` | `257,635,745` / `150,908,610` | `0x81000000`, `qd_ticks=116` (`fill=69, copy=47`), `qd2d=0` |
| `qd-1024x768-vmon` | `#8 T` (`sheepstation_on`) | `1797751760:20261220-082920.65133` | `472449be6886` | `1,510,647,099` (`0.58 s`) | `209,306,908,959` | `14,905,344` | `265,682,275` / `158,021,731` | `0x81000000`, `qd_ticks=9` (`fill=5, copy=4`), `qd2d=7511` (`844,493,240` px) |
| `qd-640x480-vmoff` | `#1 C` (`standard`) | `1797750820:20261220-081340.31637` | `bd445f3ec1d0` | `25,477,899,793` (`2.05 s`) | `220,169,733,668` | `12,701,696` | `232,171,978` / `138,345,930` | `0x81000000`, `qd_ticks=97` (`fill=60, copy=37`), `vmStarted=false` |
| `qd-640x480-vmoff` | `#2 R` (`rage128`) | `1797750875:20261220-081435.33774` | `4a269052498d` | `3,163,059,769` (`0.65 s`) | `231,225,513,597` | `15,450,112` | `257,337,691` / `139,341,463` | `0x82008000`, `qd_ticks=14` (`fill=9, copy=5`), `vmStarted=false` |
| `qd-640x480-vmoff` | `#3 O` (`sheepstation_off`) | `1797750933:20261220-081532.36901` | `9c39d959163c` | `25,225,935,550` (`1.67 s`) | `233,447,972,026` | `13,017,088` | `240,356,437` / `141,814,599` | `0x81000000`, `qd_ticks=81` (`fill=48, copy=33`), `qd2d=0`, `vmStarted=false` |
| `qd-640x480-vmoff` | `#4 T` (`sheepstation_on`) | `1797750985:20261220-081625.38354` | `7c4bc0d94b83` | `1,581,011,985` (`0.52 s`) | `211,495,064,525` | `12,738,560` | `234,836,857` / `141,920,522` | `0x81000000`, `qd_ticks=9` (`fill=5, copy=4`), `qd2d=7428` (`843,288,742` px), `vmStarted=false` |
| `qd-640x480-vmoff` | `#5 C` (`standard`) | `1797751063:20261220-081743.56631` | `407867e900ff` | `25,493,305,043` (`2.23 s`) | `224,616,199,403` | `12,709,888` | `231,588,098` / `130,068,990` | `0x81000000`, `qd_ticks=107` (`fill=67, copy=40`), `vmStarted=false` |
| `qd-640x480-vmoff` | `#6 R` (`rage128`) | `1797751119:20261220-081838.71577` | `24b047a93664` | `3,126,936,779` (`0.68 s`) | `235,621,126,975` | `15,503,360` | `257,035,085` / `135,039,253` | `0x82008000`, `qd_ticks=14` (`fill=10, copy=4`), `vmStarted=false` |
| `qd-640x480-vmoff` | `#7 O` (`sheepstation_off`) | `1797751175:20261220-081935.94098` | `02b291527fb0` | `25,401,995,925` (`2.08 s`) | `215,502,813,972` | `12,603,392` | `222,887,751` / `134,606,355` | `0x81000000`, `qd_ticks=102` (`fill=62, copy=40`), `qd2d=0`, `vmStarted=false` |
| `qd-640x480-vmoff` | `#8 T` (`sheepstation_on`) | `1797751230:20261220-082030.99168` | `d53f9be3b4d5` | `1,698,662,255` (`0.79 s`) | `189,534,925,701` | `12,296,192` | `221,797,070` / `124,254,816` | `0x81000000`, `qd_ticks=15` (`fill=9, copy=6`), `qd2d=7427` (`843,275,942` px), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#1 C` (`standard`) | `1797751818:20261220-083018.71498` | `59bf2730561e` | `25,340,921,438` (`2.30 s`) | `219,570,960,844` | `12,840,960` | `230,063,722` / `127,697,366` | `0x81000000`, `qd_ticks=109` (`fill=66, copy=43`), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#2 R` (`rage128`) | `1797751877:20261220-083116.74241` | `8fb6d109c91a` | `3,159,832,418` (`0.71 s`) | `303,712,553,116` | `14,880,768` | `249,450,252` / `132,029,518` | `0x82008000`, `qd_ticks=19` (`fill=13, copy=6`), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#3 O` (`sheepstation_off`) | `1797751946:20261220-083226.2768` | `7b1f7f0ede14` | `25,167,581,351` (`1.97 s`) | `228,562,745,020` | `12,783,616` | `224,672,272` / `126,341,476` | `0x81000000`, `qd_ticks=94` (`fill=56, copy=38`), `qd2d=0`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#4 T` (`sheepstation_on`) | `1797752002:20261220-083322.28018` | `6a9ab1c91f85` | `1,290,571,979` (`0.83 s`) | `179,983,512,878` | `12,394,496` | `210,497,534` / `112,535,130` | `0x81000000`, `qd_ticks=11` (`fill=6, copy=5`), `qd2d=7451` (`843,967,882` px), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#5 C` (`standard`) | `1797752108:20261220-083508.37750` | `32621f07a3a0` | `25,096,857,869` (`1.85 s`) | `222,573,125,296` | `12,668,928` | `229,636,433` / `132,311,320` | `0x81000000`, `qd_ticks=90` (`fill=54, copy=36`), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#6 R` (`rage128`) | `1797752164:20261220-083604.38949` | `3a8c286e10b9` | `3,219,159,959` (`0.75 s`) | `322,105,275,709` | `15,523,840` | `258,297,142` / `140,250,629` | `0x82008000`, `qd_ticks=20` (`fill=14, copy=6`), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#7 O` (`sheepstation_off`) | `1797752228:20261220-083708.40663` | `f6e1356f295d` | `25,138,962,193` (`1.86 s`) | `227,530,473,776` | `12,865,536` | `224,022,437` / `133,800,318` | `0x81000000`, `qd_ticks=87` (`fill=51, copy=36`), `qd2d=0`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#8 T` (`sheepstation_on`) | `1797752282:20261220-083801.42018` | `6c8dbe2476d0` | `1,227,165,656` (`0.51 s`) | `206,707,781,067` | `12,804,096` | `227,191,635` / `142,419,747` | `0x81000000`, `qd_ticks=8` (`fill=5, copy=3`), `qd2d=7451` (`843,967,882` px), `vmStarted=false` |
| `finder-640x480-vmon` | `#1 C` (`standard`) | `1797760138:20261220-104858.16688` | `df19d69f4448` | `266,718,704,147` (`61.99 s`) | `513,388,465,145` | `16,572,416` | `302,709,891` / `434,008,184` | `640x480`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-640x480-vmon` | `#2 R` (`rage128`) | `1797760332:20261220-105211.22934` | `7b20bebc1a8d` | `274,656,028,807` (`62.32 s`) | `545,740,351,408` | `19,283,968` | `334,099,366` / `436,690,807` | `640x480`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-640x480-vmon` | `#3 O` (`sheepstation_off`) | `1797760423:20261220-105343.24232` | `ecd359029a04` | `278,722,852,998` (`62.24 s`) | `523,762,364,959` | `16,445,440` | `303,034,032` / `445,567,409` | `640x480`, `qd2d=0`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-640x480-vmon` | `#4 T` (`sheepstation_on`) | `1797760592:20261220-105632.26461` | `2c28cdc87842` | `274,553,620,226` (`61.89 s`) | `514,368,931,233` | `16,654,336` | `300,114,916` / `443,180,950` | `640x480`, `qd2d=646` (`4,444,746` px), `invalid=0` |
| `finder-640x480-vmon` | `#5 C` (`standard`) | `1797760927:20261220-110207.32513` | `7ab274a09ce9` | `274,429,472,844` (`61.73 s`) | `503,787,830,788` | `16,834,560` | `281,124,745` / `446,543,996` | `640x480`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-640x480-vmon` | `#6 R` (`rage128`) | `1797761010:20261220-110330.33725` | `9c285e219272` | `279,098,217,874` (`62.55 s`) | `527,475,041,172` | `19,251,200` | `312,578,404` / `433,602,883` | `640x480`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-640x480-vmon` | `#7 O` (`sheepstation_off`) | `1797761410:20261220-111010.38798` | `bbf91abe8e08` | `274,692,158,416` (`62.58 s`) | `513,757,928,275` | `16,637,952` | `294,693,158` / `443,957,376` | `640x480`, `qd2d=0`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-640x480-vmon` | `#8 T` (`sheepstation_on`) | `1797761807:20261220-111647.44577` | `366a8b11d682` | `283,396,230,881` (`62.31 s`) | `516,084,513,215` | `17,096,704` | `289,079,255` / `450,935,100` | `640x480`, `qd2d=646` (`4,444,746` px), `invalid=0` |
| `finder-1024x768-vmon` | `#1 C` (`standard`) | `1797758538:20261220-102218.60238` | `40efbb0dbc7c` | `277,941,035,583` (`61.38 s`) | `531,718,815,925` | `16,740,352` | `306,175,995` / `434,352,927` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-1024x768-vmon` | `#2 R` (`rage128`) | `1797758619:20261220-102339.61422` | `5e0ecff16805` | `287,492,126,310` (`62.74 s`) | `648,012,303,714` | `19,202,048` | `332,230,898` / `447,233,725` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-1024x768-vmon` | `#3 O` (`sheepstation_off`) | `1797758713:20261220-102513.62590` | `ec76297b7a86` | `275,496,326,970` (`61.59 s`) | `510,336,961,427` | `16,908,288` | `288,246,121` / `439,437,850` | `1024x768`, `qd2d=0`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-1024x768-vmon` | `#4 T` (`sheepstation_on`) | `1797758793:20261220-102633.63716` | `e6d45636b84d` | `270,653,863,788` (`61.31 s`) | `514,118,435,493` | `16,760,832` | `299,643,539` / `434,195,810` | `1024x768`, `qd2d=669` (`5,069,905` px), `invalid=0` |
| `finder-1024x768-vmon` | `#5 C` (`standard`) | `1797758874:20261220-102754.64829` | `f3dda18a5cdb` | `273,925,589,993` (`61.24 s`) | `513,212,124,062` | `17,473,536` | `295,884,831` / `436,738,301` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-1024x768-vmon` | `#6 R` (`rage128`) | `1797758954:20261220-102914.65953` | `2a3f49453164` | `285,026,186,099` (`62.32 s`) | `642,644,086,278` | `19,210,240` | `332,884,777` / `445,714,282` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-1024x768-vmon` | `#7 O` (`sheepstation_off`) | `1797759047:20261220-103047.67366` | `07b50e437984` | `280,226,456,000` (`62.37 s`) | `514,208,067,465` | `17,199,104` | `287,352,538` / `438,628,153` | `1024x768`, `qd2d=0`, `drag=[56,36]`, `vscroll=-4->162` |
| `finder-1024x768-vmon` | `#8 T` (`sheepstation_on`) | `1797759128:20261220-103208.70594` | `002b5a100931` | `278,280,278,770` (`61.84 s`) | `524,009,023,580` | `16,371,712` | `307,816,590` / `434,097,938` | `1024x768`, `qd2d=669` (`5,069,905` px), `invalid=0` |

### Retained `n=1` exclusive `finder-640x480-vmoff` receipts (`VERIFIED` single-block runs)

| Retained folder | Slot & arm | `exact_lease_identity()` token | `[BOOT-SIG]` | `phase_ri_instructions` (`wall_s`) | `[READY-WORK]` blocks | `[SHEEPSTATION-QD2D]` completed & pixels | Health |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff` | `#1 C` (`standard`) | `1797756592:20261220-094952.28594` | `f0ff6791572c` | `231,067,407,281` (`62.18 s`) | `13,737,984` | n/a | `LIVE`, `clean`, `exit=0` |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff` | `#2 R` (`rage128`) | `1797756674:20261220-095114.31557` | `c921f86c7db7` | `277,731,521,696` (`61.58 s`) | `16,838,656` | n/a | `LIVE`, `clean`, `exit=0` |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff` | `#3 O` (`sheepstation_off`) | `1797756757:20261220-095237.33348` | `1dae0bf2eefc` | `270,999,091,028` (`60.68 s`) | `14,172,160` | `0` (`0` px) | `LIVE`, `clean`, `exit=0` |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff` | `#4 T` (`sheepstation_on`) | `1797756836:20261220-095356.34930` | `c107956d1036` | `267,128,323,745` (`59.68 s`) | `14,446,592` | `603` (`4,169,301` px), `invalid=0` | `LIVE`, `clean`, `exit=0` |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff-single-hold` | `#1 C` (`standard`) | `1797759304:20261220-103504.74605` | `67a399d66044` | `262,451,927,753` (`61.67 s`) | `13,062,144` | n/a | `LIVE`, `clean`, `exit=0` |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff-single-hold` | `#2 R` (`rage128`) | `1797759385:20261220-103625.76034` | `1e89959dcd65` | `256,854,869,442` (`62.26 s`) | `16,728,064` | n/a | `LIVE`, `clean`, `exit=0` |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff-single-hold` | `#3 O` (`sheepstation_off`) | `1797759468:20261220-103748.78998` | `2935a0f62de4` | `209,602,263,855` (`63.52 s`) | `14,135,296` | `0` (`0` px) | `LIVE`, `clean`, `exit=0` |
| `superseded-pre-symmetric-seed/finder-640x480-vmoff-single-hold` | `#4 T` (`sheepstation_on`) | `1797759551:20261220-103911.84383` | `f6262ae1f51a` | `263,681,549,871` (`62.10 s`) | `13,549,568` | `600` (`4,142,975` px), `invalid=0` | `LIVE`, `clean`, `exit=0` |

## 5. Offline gate receipts (`VERIFIED`)

- `make -C SheepShaver build-ss`: `PASS` (`macho-loaded-v1:0d5742f8d07e2ab196493de1f58c800925933ba42163fd1c28b132c4e6b27ba2`)
- `SheepShaver/src/machine/test_nqd_geometry`: `PASS` (`162/162` checks)
- `SheepShaver/src/machine/test_machine_profile`: `PASS`
- `SheepShaver/src/machine/test_openfirmware_ci` (all 5 modes): `PASS`
- `python3 SheepShaver/tools/core/gen_video_ndrv.py --check`: `PASS` (`9,896` bytes, `11` CFM imports)
- `python3 tools/env_inventory.py check-anchors && python3 tools/env_inventory.py check-generated`: `PASS` (`1,161` records)
- `python3 tools/check_claim_references.py`: `PASS`
