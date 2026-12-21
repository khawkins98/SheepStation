# SheepStation Display Phase 0 matched baseline and snapshot receipts

**Evidence record, 20 December 2026.** This note records Phase 0 (`w1-bench-baseline`)
for the [SheepStation Display project plan](SHEEPSTATION-DISPLAY-PLAN.md):

1. Matched **Standard Display** (`C`) versus **ATI Rage 128 Pro** (`T`) controls across
   `n=2` interleaved `C,T,C,T` campaigns (`32` passing runs across `8` cells:
   `2` workloads x `2` 32-bit resolutions x `2` guest Virtual Memory states) on universal
   Mac OS 9.2.2 (`v02.28` ROM, `newworld-native-product-v0228`, Coherent Memory, Apple
   silicon macOS) using one identical emulator binary and an un-padded, fail-closed
   foreground QuickDraw phase window.
2. Live cross-build resume verification on `1644569e` from prior-build (`fa0d937e`)
   stock-OpenGL saved sessions on both Standard Display and ATI Rage 128 Pro, plus
   Hosted-OpenGL and cross-adapter refusal controls.
3. Baseline variance analysis and pre-registered **Gate 1** (Phase 3 opt-in 2D value gate)
   saving and whole-workload non-regression thresholds (both relative `%` and absolute
   host retired instructions and guest QuickDraw ticks) grounded in the measured noise
   floor, per [performance rules](HOW-WE-WORK.md#accepting-performance-work).

Related code and retained evidence:

- Matched-control runner: [`SheepShaver/e2e/run_display_baseline.py`](../../SheepShaver/e2e/run_display_baseline.py)
- Standalone Retro68 QuickDraw probe: [`SheepShaver/tools/qd-baseline-probe/qd_baseline_probe.c`](../../SheepShaver/tools/qd-baseline-probe/qd_baseline_probe.c) and [`CMakeLists.txt`](../../SheepShaver/tools/qd-baseline-probe/CMakeLists.txt)
- Historical non-matched context: [`docs/BENCHMARKS.md`](../BENCHMARKS.md)
- Retained host artifact bundle: `/Users/Shared/macemu/dumps/w1-bench-baseline-20261220/`

## 1. Machine, build, and medium provenance

All runs executed locally on the Apple silicon macOS maintainer host under shared
count-based boot admission (`SheepShaver/tools/ns-host-lease shared`) with per-slot VNC
isolation, `NATIVE_NVRAM=off`, and `NS_RTC_EPOCH=3879871200`.

| Artifact | Identity / Digest | Role |
| --- | --- | --- |
| Primary emulator (`1644569e`) | `binary_build_id`: `macho-loaded-v1:ae1a75adcc1f8a04fcac8d898f2425a13cc0d4b12cf4cc54ba07d2d089576268`<br>`sha256`: `991755387ac5a5be235fbe0094340b3fa36ad064e0b6b7524a33dd9112958f1d`<br>Snapshot `build_id`: `sheepstation-dev-Dec 20 2026-03:41:31` | Used for all 32 Goal 1 matched-control runs, VM-off seed preparations, and all 4 Goal 2 snapshot resume/refusal target runs |
| Prior-build emulator (`fa0d937e`, `origin/main`) | `binary_build_id`: `macho-loaded-v1:09a07acaaa44f1b6fb7e368db4c712b35d50bbacbb380da45fedfc1a48f515c1`<br>`sha256`: `1ee06fecc467b350974e702133495136c5abb35a43cd221cc97cd1ed2e4734f8`<br>Snapshot `build_id`: `sheepstation-dev-Dec 20 2026-03:37:41` | Used only to capture the two prior-build stock-OpenGL saved sessions for Goal 2 |
| Guest QuickDraw probe (`QdBaselineProbe.bin`) | `sha256`: `c525c73051238eb89a12695c658aebbe62f97c1c550f6bb39ceb0c18cefaa35e`<br>Retro68 Docker image: `ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b` | Staged onto a fresh per-run writable `TestOut` HFS exchange disk for `quickdraw` runs |
| Canonical installed 9.2.2 fixture | `/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk`<br>`sha256`: `3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f` | Read-only cloning source for all VM-on runs, Goal 2 captures, and VM-off seed creation (verified unchanged before and after) |
| Archived installed 9.2.2 fixture | `/Users/Shared/macemu/workloads/quake3-demo/archive-2026-12-18/quake3-installed.dsk`<br>`sha256`: `3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f` | Untouched recovery archive (verified unchanged before and after) |
| Private VM-off seed clones | `vm-off-seed` (`prepare-run` token `1797737717:20261220-043516.84002`, `sha256`: `6a57a289c03c0f03fb5f2d7067da7597ce6cc96c21d896790df635cc74fcce9c`, Finder `off-guest` runs)<br>`vm-off-seed-qd` (`prepare-run` token `1797742810:20261220-060010.20581`, `sha256`: `2d27d40bc6350f68b1b7810dca129efafe2a5bb6dd94b2fe07282cd7ea5d4ccd`, QuickDraw `off-guest` runs) | Derived privately from `quake3-installed.dsk` by selecting Virtual Memory `Off` in the guest `Memory` control panel and powering down cleanly; cloned per run for `off-guest` campaigns |

### Matched profile, mode attainment, and workload definitions

- **Matched profile (`newworld-native-product-v0228`):** Both arms boot universal Mac OS
  9.2.2 with `v02.28` ROM (`[SYSV] osVersion=0x0922`, `[ARCHITECTURE] architecture=coherent ... rom=v02.28 vm=on xlate=requested`), `256 MiB` RAM, SLIRP GMAC networking, AWACS audio,
  `NS_OPENGL_SPIKE=0`, `NS_DYNAMIC_RESIZE=1`, `NS_UI_AUTH=1`, `NS_READY_CPU=1`,
  `NS_TERM_DUMP=1`, and `NS_JIT_PHASE_LEDGER=1` (with `NS_JIT_PROFILE` unset so
  `[JIT-FASTPATH] when=exit state=LIVE` holds throughout). Stock ATI guest extensions
  remain installed on both arms per [`SHEEPSTATION-DISPLAY-PLAN.md`](SHEEPSTATION-DISPLAY-PLAN.md#mode-and-2d-acceptance-tests).
  - **ATI Rage 128 Pro (`T`):** Uses `newworld-native-product-v0228`'s shipping ATI route
    (`NS_M18_DEV_ATI=1`, `NS_M18_ATI_APERTURES=1`, `NS_M18_ATI_AGP_TOPOLOGY=1`,
    `NS_M18_ATI_PM4_2D=1`, `NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY=1`,
    `NS_M18_RAGE128PS_FINDER_HOSTDATA=1`). Witnessed in `boot.log` by
    `[ATI-RAGE128PS-SPIKE] identity only: authored ATY,Rage128Ps` and in-band by
    `GetMainDevice()` `baseAddr=0x82008000` (`gdRefNum=-49`) and C2.0 RPC display status
    `driver_opened=true, active_2d=true`.
  - **Standard Display (`C`):** Overlays `NS_M18_DEV_ATI=0`, `NS_M18_ATI_APERTURES=0`,
    `NS_M18_ATI_AGP_TOPOLOGY=0`, `NS_M18_ATI_PM4_2D=0`,
    `NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY=0`, `NS_M18_RAGE128PS_FINDER_HOSTDATA=0`,
    and `NS_EXPERIMENTAL_ATI_R100_IDENTITY=0`. Witnessed in `boot.log` by
    `[M11-FB] aperture mapped: BAR0=0x81000000+0x1000000 scanout=0x81000000` and in-band
    by `GetMainDevice()` `baseAddr=0x81000000` (`gdRefNum=-49`).
- **Attained 32-bit mode qualification before phase start:** Passing `--screen win/1024/768`
  boots Standard Display directly at `1024x768x32`, whereas `ATY,Rage128Ps` boots at the
  fixture's saved `640x480x32` mode. Before attaching VNC or starting the measured phase
  window, `ensure_guest_mode()` queries C2.0 `RPC_METHOD_GET_DISPLAY_STATUS` (`46`) and,
  when needed on Rage 128 Pro, drives `RPC_METHOD_DISPLAY_RESIZE` (`45`: `action=4`
  preview, `action=2` confirm `1024x768`) until the real guest Display Manager transaction
  reaches `phase="complete"` at `1024x768x32`. Both VNC framebuffer geometry and
  in-band `GetMainDevice()` (`depth=32`, `mode=640x480` with `rowBytes=2560`, or
  `mode=1024x768` with `rowBytes=4096`) verify the exact attained mode on every run.
- **Workload A (`quickdraw` / `QdBaselineProbe`, un-padded foreground phase window):**
  Opens `TestOut` and launches `QdBaselineProbe` via `finder.open_app()` **before**
  starting phase counters. Inside an unclipped `576x360` window `{44, 32, 404, 608}` valid
  at both `640x480` and `1024x768`, `QdBaselineProbe` creates `"QD Baseline Ready"`,
  records `GetMainDevice()`, paints a 16-px magenta guard ring (`0xffff,0x0000,0xffff`),
  executes a mandatory 1-pixel mismatch negative control (`PASS NEG_CONTROL`), clears the
  canvas, validates `updateRgn`, and idles in `WaitNextEvent` until the host observes
  `[APP] frontApp='QdBaselineProbe' ... title='QD Baseline Ready'` (fail-closed). Only
  then does the host start C2.0 `NS_JIT_PHASE_LEDGER` (`PROFILE_START`) and
  `proc_pid_rusage(RUSAGE_INFO_V4)` and send `'g'`. Upon receiving `'g'`, the probe sets
  `"QD Baseline Running"`, runs `4` batches of `512` opaque solid `PaintRect` pairs
  (`4,096` timed fills: `544x328` navy canvas + `432x232` gold accent) and `4` batches of
  `256` overlapping screen-to-screen `CopyBits` (`srcCopy`, `1,024` timed `384x192` blits
  plus `2,048` setup fills), verifies 4 interior pixels plus 4 guard-ring pixels per batch
  via `GetCPixel`, commits `SUMMARY probe=pass` to `TestOut:qd_baseline.txt`, sets
  `"QD Baseline Done"`, and enters `WaitNextEvent` so `[APP]` immediately emits
  `title='QD Baseline Done'` with zero 0.5 s debounce. The host polls at `10 ms`, stops
  `proc_pid_rusage` and `PROFILE_STOP` immediately on `'QD Baseline Done'` (fail-closed,
  `wall_s = 0.37..1.41 s`), captures `quickdraw-post.png` while the window is still live,
  sends `'q'`, requires `[APP] frontApp='Finder'` return and `PASS HANDSHAKE start=g done=title quit=q`,
  and closes `TestOut` to `Desktop`.
- **Workload B (`finder` / `run_finder_workload`):** Brackets an identical scripted
  Finder sequence from settled Desktop: `finder.open_path(("untitled", "System Folder"))`,
  two 7-prefix type-to-select scroll sweeps (`14` sweeps across distant `System Folder`
  items) plus top reset, vertical scrollbar trough page-down and page-up clicks
  (`settle=3.0s`, verified in-band by `ControlRecord` `vscroll -4 -> 162` and VNC content
  crop SHA-256 change `scroll_changed_pixels=true`), title-bar `held_drag` by `(56, 36)`
  pixels and back (`settle=3.0s`, verified in-band by `WindowRecord` `contentBounds`
  `drag_delta=[56, 36]`), `finder.open_folder("Extensions")` to lay out the large
  extension icon grid, and `finder.close_to_desktop()` back to `Desktop`.

## 2. Goal 1: Matched Standard Display vs. ATI Rage 128 Pro (`n=2` `C,T,C,T`)

All `32` passing runs below used `ROM v02.28` (`osVersion=0x0922`, Coherent Memory),
primary binary `macho-loaded-v1:ae1a75adcc1f8a04fcac8d898f2425a13cc0d4b12cf4cc54ba07d2d089576268`
(`sha256: 991755387ac5a5be235fbe0094340b3fa36ad064e0b6b7524a33dd9112958f1d`), private
clones of `quake3-installed.dsk` (`VM on`: `vmStarted=true`) or `vm-off-seed*.dsk`
(`VM off-guest`: `vmStarted=false`, `NS_M18_GUEST_VM_OFF=0`), recorded
`ss-fastpath.py` `LIVE` (`held_while_off=none`), `DSErrCode [$AF0]` `clean`
(`0000 -> ffff -> 0000` boot/shutdown transitions only), and authentic `CUDA POWERDOWN`
(`exit_code=0`).

### Campaign summary across all 8 cells (`VERIFIED`)

| Campaign (`ROM v02.28`) | VM state & medium | Standard `phase_ri` mean | Rage 128 `phase_ri` mean | Mean delta (`T vs C`, `%` & abs) | Paired `C,T` deltas (`#1, #2`) | Max arm `CV%` / `Range%` (`phase_ri`) | Post-ready `ilookup` delta | `[READY-WORK]` blocks delta | Whole-run `total_ri` delta | In-band guest probe / UI witness |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `qd-640x480-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `24.94B` (`1.32 s`) | `3.05B` (`0.43 s`) | **`-87.79%`** (`-21.89B`) | `-87.71%`, `-87.86%` | **`0.53%`** / `0.74%` | `-4.79%` | `+16.00%` | `+5.77%` | `qd_ticks`: `62.0 -> 9.5` (`-84.68%`: `fill 38.5->7.0`, `copy 23.5->2.5`), `blit92=1024`, `rej=0` |
| `qd-1024x768-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `24.58B` (`1.17 s`) | `3.09B` (`0.46 s`) | **`-87.43%`** (`-21.49B`) | `-87.44%`, `-87.42%` | **`0.32%`** / `0.45%` | `+7.28%` | `+14.54%` | `+40.86%` | `qd_ticks`: `53.5 -> 11.5` (`-78.50%`: `fill 33.5->7.5`, `copy 20.0->4.0`), `blit92=1027`, `rej=0` |
| `qd-640x480-vmoff` | VM off (`vmStarted=false`), `vm-off-seed-qd` clone | `24.86B` (`1.07 s`) | `3.00B` (`0.37 s`) | **`-87.91%`** (`-21.85B`) | `-87.91%`, `-87.92%` | **`0.12%`** / `0.17%` | `+3.27%` | `+16.06%` | `+9.77%` | `qd_ticks`: `48.5 -> 7.0` (`-85.57%`: `fill 30.0->5.0`, `copy 18.5->2.0`), `blit92=1024`, `rej=0` |
| `qd-1024x768-vmoff` | VM off (`vmStarted=false`), `vm-off-seed-qd` clone | `24.52B` (`1.02 s`) | `3.08B` (`0.45 s`) | **`-87.45%`** (`-21.44B`) | `-87.46%`, `-87.44%` | **`0.29%`** / `0.41%` | `+11.13%` | `+19.77%` | `+41.30%` | `qd_ticks`: `45.5 -> 9.5` (`-79.12%`: `fill 28.0->6.5`, `copy 17.5->3.0`), `blit92=1027`, `rej=0` |
| `finder-640x480-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `171.37B` | `170.67B` | **`-0.41%`** (`-0.71B`) | `-2.00%`, `+1.20%` | `1.24%` / `1.76%` | `-5.79%` | `+15.22%` | `+3.55%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |
| `finder-1024x768-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `176.94B` | `196.47B` | **`+11.04%`** (`+19.53B`) | `+13.31%`, `+8.79%` | `2.20%` / `3.11%` | `+5.85%` | `+15.18%` | `+35.33%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |
| `finder-640x480-vmoff` | VM off (`vmStarted=false`), `vm-off-seed` clone | `164.57B` | `156.49B` | **`-4.91%`** (`-8.08B`) | `-7.12%`, `-2.18%` | `15.00%` / `21.21%` | `-5.21%` | `+20.49%` | `+5.03%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |
| `finder-1024x768-vmoff` | VM off (`vmStarted=false`), `vm-off-seed` clone | `188.35B` | `181.25B` | **`-3.77%`** (`-7.10B`) | `-9.56%`, `+2.47%` | `5.39%` / `7.62%` | `-0.23%` | `+21.94%` | `+29.27%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |

### Key empirical findings (`VERIFIED` and `SUSPECTED`)

- **`VERIFIED` (`ROM v02.28 x VM on & off-guest x quake3-installed.dsk / vm-off-seed-qd.dsk clones`):**
  On the un-padded foreground QuickDraw batch (`QdBaselineProbe`: `4,096` opaque solid
  `PaintRect`s + `1,024` overlapping `CopyBits` + `2,048` setup fills, `16/16` runs
  confirming `saw_probe_ready=true`, `saw_probe_done=true`, `returned_finder_event=true`,
  and `PASS HANDSHAKE`), Standard Display retires **`24.52B` to `24.94B`** host
  instructions (`1.02..1.32 s` wall, `45.5..62.0` guest ticks), whereas ATI Rage 128 Pro
  retires **`3.00B` to `3.09B`** host instructions (`0.37..0.46 s` wall, `7.0..11.5` guest
  ticks): an **`87.43%` to `87.91%` (`-21.44B` to `-21.89B` retired host instructions,
  `8.0x` to `8.3x`)** reduction with within-arm `CV` of **`0.12%` to `0.53%`** and paired
  `C,T` deltas agreeing to `0.01..0.15` percentage points! Guest QuickDraw ticks drop by
  **`78.50%` to `85.57%`** (`fill_ticks` `-76.8%` to `-83.3%`, `copy_ticks` `-80.0%` to
  `-89.4%`), with `blit92={acc:1024..1027,rej:0}` and `total=0` 2D rejects
  (`[ATI-2D-REJECTS]`). Because the `576x360` probe window sits wholly unclipped inside
  both `640x480` and `1024x768`, both resolutions execute nearly identical pixel work
  (`24.52B..24.94B` on Standard Display; `3.00B..3.09B` on Rage 128 Pro).
- **`VERIFIED` (`ROM v02.28 x VM on & off-guest x quake3-installed.dsk / vm-off-seed.dsk clones`):**
  On the whole-workload Finder scroll, window-drag, and `Extensions` icon-grid sequence,
  ATI Rage 128 Pro does **not** deliver a material phase host-instruction saving over
  unaccelerated Standard Display: at `640x480x32` VM-on it is flat (`-0.41%`, `-0.71B`,
  pairs `-2.00%` and `+1.20%`), at `1024x768x32` VM-on it costs **`+11.04%` (`+19.53B`)
  more** phase host retired instructions (`196.47B` vs `176.94B`, pairs `+13.31%` and
  `+8.79%`, `post_ready_ilookup_hits +5.85%`), and on VM-off its paired deltas span
  `-7.12% .. -2.18%` (`640x480x32`) and `-9.56% .. +2.47%` (`1024x768x32`).
  `[ATI-2D-REJECTS]` explains why: across an entire Finder run, `ATY,Rage128Ps` submits
  `7,758..8,842` PM4 ring launches (`~5,004` type-0 MMIO `0x1748` triggers,
  `paint={acc:5693}`, `hostdata_general_acc=460`, `paint_multi={acc:255}`) for only
  **`15`** `blit92` screen-to-screen copies.
- **`VERIFIED` (`ROM v02.28 x VM on & off-guest x quake3-installed.dsk / vm-off-seed*.dsk clones`):**
  ATI Rage 128 Pro consistently executes **`+14.54%` to `+16.00%`** more `[READY-WORK]`
  guest JIT blocks before settled Finder on VM-on (`18.77M..19.31M` vs `15.47M..16.86M` on
  the final runs) and **`+16.06%` to `+21.94%`** more `[READY-WORK]` blocks on VM-off
  (`15.14M..17.10M` vs `12.56M..14.47M`). At `1024x768x32`, whole-session
  `total_ri_instructions` is **`+29.27%` to `+41.30%`** higher on Rage 128 Pro because
  Standard Display boots directly into `--screen win/1024/768` (`baseAddr=0x81000000`)
  while `ATY,Rage128Ps` boots at `640x480x32` and executes a full guest Display Manager
  mode switch to `1024x768x32`.
- **`VERIFIED` stall incidence / `SUSPECTED` race mechanism (`ROM v02.28 x VM off-guest x vm-off-seed*.dsk clones`):**
  Across `27` cold boots of private clones of the guest-Memory-VM-Off seeds
  (`vmStarted=false` under `NS_M18_GUEST_VM_OFF=0`, including all `8/8` attempt-1 passes
  in the un-padded `qd-*-vmoff` campaigns plus the `Finder` and superseded trials),
  `12/12` ATI Rage 128 Pro boots reached settled Finder on attempt 1, whereas `12/15`
  Standard Display boots reached settled Finder and `3/15` stalled pre-Finder in the
  identical early-boot Sound Manager `'aaud'` busy loop (`HOT-PC pc=00d3d04c`,
  `HOT-68K r24=22000407`, `a4=0x61617564`, `AF0=ffff`). All three stalled boots are
  retained in full under `/Users/Shared/macemu/dumps/w1-bench-baseline-20261220/`:
  `vmoff-stall-receipt-01/run-01-C-standard` (`boot_sig=606c54e2c51f`, rundir
  `20261220-043626.86624`), `superseded-60s-padded-qd/qd-640x480-vmoff/stalled-run-01-C-standard-attempt1`
  (`boot_sig=aafc7f762f37`, rundir `20261220-045137.11416`), and
  `finder-1024x768-vmoff/stalled-run-03-C-standard-attempt1` (`boot_sig=45677cff0d20`,
  rundir `20261220-051559.97205`). This reproduces the intermittent VM-off pre-Finder
  stall noted in [`SHEEPRAZOR-OPENGL-SPIKE.md`](SHEEPRAZOR-OPENGL-SPIKE.md#title-coverage-on-the-shared-renderer)
  (`SUSPECTED` timing race during AWACS `'aaud'` initialization when `vmStarted=false`).

### Per-run lease, counter, interrupt, and health ledger (`VERIFIED`)

Every row below recorded `fastpath=LIVE` (`ss-fastpath.py`), `dserr=clean`
(`[$AF0]` transitions `0000 -> ffff -> 0000 -> ffff -> 0000`), `powerdown=true`, and
`exit_code=0` on binary `macho-loaded-v1:ae1a75adcc1f8a04fcac8d898f2425a13cc0d4b12cf4cc54ba07d2d089576268`.
Every `qd-*` row also verified `saw_probe_ready=true`, `saw_probe_done=true`,
`returned_finder_event=true`, `PASS NEG_CONTROL`, and `PASS HANDSHAKE start=g done=title quit=q`.

| Campaign | Slot & arm | `exact_lease_identity()` token | `[BOOT-SIG]` | `phase_ri_instructions` (`wall_s`) | `total_ri_instructions` | `[READY-WORK]` blocks | `[JIT-ILOOKUP*]` ready / post-ready | Post-ready `[EXC]` `dec` / `ext` | In-band witness (`qd` ticks & `[APP]` ticks, or `finder` motion / PM4) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `qd-640x480-vmon` | `#1 C` (`standard`) | `1797742219:20261220-055019.12390` | `b3423c0fcd87` | `24,847,163,931` (`1.24 s`) | `262,650,563,117` | `16,281,600` | `278,847,622` / `182,004,942` | `3,829` / `12,362` | `0x81000000`, `fill=37`, `copy=23` (`60` ticks), `[APP] 2309->2398->2423` |
| `qd-640x480-vmon` | `#2 T` (`rage128`) | `1797742265:20261220-055105.26185` | `4f855305b96d` | `3,052,541,206` (`0.42 s`) | `281,147,339,002` | `18,644,992` | `320,010,326` / `172,669,276` | `3,716` / `12,265` | `0x82008000`, `fill=7`, `copy=2` (`9` ticks), `[APP] 2322->2363->2388`, `pm4=18578`, `blit92=1024` |
| `qd-640x480-vmon` | `#3 C` (`standard`) | `1797742311:20261220-055150.40219` | `633fe56ee368` | `25,032,682,948` (`1.41 s`) | `262,620,072,780` | `16,080,896` | `278,492,461` / `180,404,070` | `3,633` / `12,209` | `0x81000000`, `fill=40`, `copy=24` (`64` ticks), `[APP] 2125->2220->2251` |
| `qd-640x480-vmon` | `#4 T` (`rage128`) | `1797742354:20261220-055234.51975` | `77375f5df572` | `3,038,322,303` (`0.44 s`) | `274,440,660,502` | `18,894,848` | `307,344,391` / `172,387,778` | `3,593` / `12,144` | `0x82008000`, `fill=7`, `copy=3` (`10` ticks), `[APP] 2284->2326->2353`, `pm4=18578`, `blit92=1024` |
| `qd-1024x768-vmon` | `#1 C` (`standard`) | `1797742400:20261220-055320.57587` | `231bb8e05573` | `24,636,852,092` (`1.29 s`) | `259,900,060,572` | `16,506,880` | `279,293,750` / `170,614,799` | `3,592` / `12,209` | `0x81000000`, `fill=37`, `copy=22` (`59` ticks), `[APP] 2131->2220->2250` |
| `qd-1024x768-vmon` | `#2 T` (`rage128`) | `1797742443:20261220-055403.61758` | `d4b05390ee8e` | `3,093,747,168` (`0.48 s`) | `370,385,120,673` | `18,862,080` | `318,182,421` / `180,209,998` | `4,907` / `13,193` | `0x82008000`, `fill=8`, `copy=4` (`12` ticks), `[APP] 2943->2985->3013`, `pm4=18985`, `blit92=1027` |
| `qd-1024x768-vmon` | `#3 C` (`standard`) | `1797742693:20261220-055813.18497` | `eb66cdb4b74f` | `24,525,221,687` (`1.05 s`) | `290,268,968,521` | `17,215,488` | `298,560,123` / `186,648,532` | `3,988` / `12,597` | `0x81000000`, `fill=30`, `copy=18` (`48` ticks), `[APP] 2207->2341->2365` |
| `qd-1024x768-vmon` | `#4 T` (`rage128`) | `1797742738:20261220-055858.19669` | `a14eade7173d` | `3,084,280,849` (`0.43 s`) | `404,593,816,066` | `19,763,200` | `335,128,445` / `203,043,766` | `5,258` / `13,460` | `0x82008000`, `fill=7`, `copy=4` (`11` ticks), `[APP] 2942->3038->3098`, `pm4=18985`, `blit92=1027` |
| `qd-640x480-vmoff` | `#1 C` (`standard`) | `1797742866:20261220-060105.21514` | `aeffb5b67b70` | `24,837,740,980` (`1.11 s`) | `268,567,276,124` | `14,618,624` | `234,027,480` / `167,169,597` | `4,400` / `11,815` | `0x81000000`, `fill=31`, `copy=19` (`50` ticks), `[APP] 2406->2543->2567`, `vmStarted=false` |
| `qd-640x480-vmoff` | `#2 T` (`rage128`) | `1797742912:20261220-060152.22331` | `c5ddae389cd5` | `3,003,537,497` (`0.38 s`) | `290,768,717,707` | `16,785,408` | `291,658,209` / `169,490,274` | `4,430` / `10,757` | `0x82008000`, `fill=5`, `copy=1` (`6` ticks), `[APP] 2433->2530->2551`, `pm4=17963`, `vmStarted=false` |
| `qd-640x480-vmoff` | `#3 C` (`standard`) | `1797742960:20261220-060240.23119` | `67f5cdff5c5e` | `24,879,957,782` (`1.04 s`) | `266,218,476,721` | `14,311,424` | `239,283,697` / `161,908,943` | `4,580` / `11,898` | `0x81000000`, `fill=29`, `copy=18` (`47` ticks), `[APP] 2344->2475->2498`, `vmStarted=false` |
| `qd-640x480-vmoff` | `#4 T` (`rage128`) | `1797743007:20261220-060327.23943` | `b75fd9af892c` | `3,005,517,545` (`0.36 s`) | `296,236,306,528` | `16,789,504` | `296,731,360` / `170,367,156` | `4,402` / `10,679` | `0x82008000`, `fill=5`, `copy=3` (`8` ticks), `[APP] 2424->2517->2539`, `pm4=17963`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#1 C` (`standard`) | `1797743055:20261220-060415.24743` | `1d78545c7a09` | `24,477,567,154` (`1.00 s`) | `271,303,918,988` | `14,176,256` | `240,118,718` / `158,135,367` | `3,731` / `11,645` | `0x81000000`, `fill=28`, `copy=17` (`45` ticks), `[APP] 2248->2380->2403`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#2 T` (`rage128`) | `1797743100:20261220-060500.25562` | `ec066a48f6b5` | `3,070,545,185` (`0.44 s`) | `377,602,062,677` | `16,826,368` | `293,540,051` / `174,426,749` | `5,252` / `11,483` | `0x82008000`, `fill=6`, `copy=3` (`9` ticks), `[APP] 2889->2982->3007`, `pm4=18365`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#3 C` (`standard`) | `1797743156:20261220-060556.26351` | `1bf7421a63f4` | `24,554,656,972` (`1.05 s`) | `267,836,360,072` | `14,372,864` | `237,730,490` / `156,599,129` | `4,488` / `11,890` | `0x81000000`, `fill=28`, `copy=18` (`46` ticks), `[APP] 2286->2416->2442`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#4 T` (`rage128`) | `1797743201:20261220-060641.27151` | `a10da65ebb63` | `3,083,068,475` (`0.45 s`) | `384,211,842,440` | `17,367,040` | `291,255,427` / `175,325,107` | `5,288` / `11,504` | `0x82008000`, `fill=7`, `copy=3` (`10` ticks), `[APP] 2896->2995->3019`, `pm4=18365`, `vmStarted=false` |
| `finder-640x480-vmon` | `#1 C` (`standard`) | `1797736667:20261220-041747.49910` | `3674067d46c4` | `172,623,740,828` | `376,671,475,626` | `15,532,032` | `282,644,504` / `333,181,171` | `9,506` / `23,789` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `scroll_changed=true` |
| `finder-640x480-vmon` | `#2 T` (`rage128`) | `1797736766:20261220-041926.52466` | `f835dea95f6f` | `169,164,512,208` | `380,973,684,968` | `17,731,584` | `293,889,763` / `310,278,319` | `10,173` / `24,082` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=8483` |
| `finder-640x480-vmon` | `#3 C` (`standard`) | `1797736870:20261220-042110.55416` | `06022e16965a` | `170,118,194,893` | `361,679,680,658` | `15,409,152` | `274,240,972` / `336,131,876` | `9,671` / `23,790` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `scroll_changed=true` |
| `finder-640x480-vmon` | `#4 T` (`rage128`) | `1797736970:20261220-042250.58451` | `10bbd6949ac6` | `172,166,039,287` | `383,591,704,696` | `17,920,000` | `291,966,240` / `320,302,426` | `10,282` / `24,046` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=8493` |
| `finder-1024x768-vmon` | `#1 C` (`standard`) | `1797737083:20261220-042443.61760` | `8ccb72c2dd6a` | `176,084,713,013` | `360,987,967,926` | `15,273,984` | `277,237,742` / `318,102,566` | `10,053` / `24,069` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `scroll_changed=true` |
| `finder-1024x768-vmon` | `#2 T` (`rage128`) | `1797737184:20261220-042624.66932` | `e2b69cbc207b` | `199,524,433,533` | `505,039,847,110` | `17,809,408` | `302,913,165` / `348,121,540` | `10,921` / `24,709` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=8842` |
| `finder-1024x768-vmon` | `#3 C` (`standard`) | `1797737297:20261220-042817.68952` | `4d460c5fe814` | `177,796,551,793` | `379,445,098,946` | `15,679,488` | `279,426,378` / `329,476,797` | `10,090` / `23,995` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `scroll_changed=true` |
| `finder-1024x768-vmon` | `#4 T` (`rage128`) | `1797737397:20261220-042957.71292` | `e675c76eeec6` | `193,422,613,812` | `496,996,213,060` | `17,842,176` | `294,534,186` / `337,326,144` | `11,366` / `25,185` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=8785` |
| `finder-640x480-vmoff` | `#1 C` (`standard`) | `1797738214:20261220-044334.54459` | `ecb33acc1eea` | `182,021,777,821` | `339,438,068,556` | `12,644,352` | `210,715,134` / `302,237,343` | `10,427` / `23,451` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `vmStarted=false` |
| `finder-640x480-vmoff` | `#2 T` (`rage128`) | `1797738317:20261220-044517.64940` | `82a59eeb108b` | `169,069,497,648` | `352,237,238,025` | `15,151,104` | `256,425,213` / `284,035,610` | `10,297` / `22,357` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=7793`, `vmStarted=false` |
| `finder-640x480-vmoff` | `#3 C` (`standard`) | `1797738423:20261220-044702.75934` | `4256c61a6fae` | `147,112,665,042` | `306,048,570,447` | `12,484,608` | `228,799,483` / `275,013,759` | `11,096` / `23,709` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `vmStarted=false` |
| `finder-640x480-vmoff` | `#4 T` (`rage128`) | `1797738529:20261220-044848.89733` | `a0185c6adabe` | `143,900,513,523` | `325,703,383,398` | `15,126,528` | `254,526,217` / `263,156,443` | `10,716` / `22,612` | `640x480`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=7758`, `vmStarted=false` |
| `finder-1024x768-vmoff` | `#1 C` (`standard`) | `1797739962:20261220-051242.91424` | `2236c3b55d71` | `195,535,094,874` | `372,979,775,721` | `12,759,040` | `238,313,534` / `312,578,126` | `9,231` / `22,126` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `vmStarted=false` |
| `finder-1024x768-vmoff` | `#2 T` (`rage128`) | `1797740053:20261220-051413.93260` | `72c67d1895fd` | `176,849,891,487` | `474,329,952,983` | `15,732,736` | `273,142,486` / `306,847,535` | `9,801` / `22,396` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=8146`, `vmStarted=false` |
| `finder-1024x768-vmoff` | `#3 C` (`standard`) | `1797740239:20261220-051719.109` | `45677cff0d20` | `181,172,621,161` | `359,182,724,824` | `12,951,552` | `223,665,712` / `307,362,429` | `9,540` / `22,819` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `vmStarted=false` |
| `finder-1024x768-vmoff` | `#4 T` (`rage128`) | `1797740333:20261220-051853.1917` | `75412384ab56` | `185,656,077,155` | `472,108,164,559` | `15,618,048` | `266,753,884` / `311,667,718` | `11,293` / `22,852` | `1024x768`, `drag=[56,36]`, `vscroll=-4->162`, `pm4=8286`, `vmStarted=false` |

## 3. Goal 2: Live resume from prior-build stock-OpenGL saved sessions (`VERIFIED`)

To execute the previously unverified live cross-build resume check (`ROM v02.28 x VM on x private clones of quake3-installed.dsk, 640x480x32, NS_OPENGL_SPIKE=0`), two stock-OpenGL
saved sessions were first captured on clean `origin/main` (`fa0d937e`,
`binary_build_id`: `macho-loaded-v1:09a07acaaa44f1b6fb7e368db4c712b35d50bbacbb380da45fedfc1a48f515c1`,
`sha256`: `1ee06fecc467b350974e702133495136c5abb35a43cd221cc97cd1ed2e4734f8`, snapshot
`build_id`: `sheepstation-dev-Dec 20 2026-03:37:41`) via C2.0 `RPC_METHOD_SAVE_SNAPSHOT`
(`65`, `clock_policy_mode=1`) after settled Finder desktop, followed by clean
`CUDA POWERDOWN`:

- **Prior-build Standard Display bundle:**
  `/Users/Shared/macemu/dumps/w1-bench-baseline-20261220/prior-build-fa0d937e/snapshot-standard-vmon-640`
  (capture rundir `20261220-033940.63228`, `boot_sig=569bf376478e`,
  `snapshot_digest: 2b0c12ff92ddc611d83e847623440179f50ddbffef93e117d385d73bcbd660b7`,
  `manifest.json` `sha256: 3d91a82421d1de1161ce53145a7826cd9b04ce99ceefa186ea38a3d701f25029`,
  `fastpath=LIVE`, `dserr=clean`, `exit_code=0`).
- **Prior-build ATI Rage 128 Pro bundle:**
  `/Users/Shared/macemu/dumps/w1-bench-baseline-20261220/prior-build-fa0d937e/snapshot-rage128-vmon-640`
  (capture `exact_lease_identity()` token `1797734436:20261220-034036.64074`,
  `snapshot_digest: 314c1d4d08e0e992194cca59cda8efbd5921b03e482b64f183a6ee79250f8db1`,
  `manifest.json` `sha256: 144a9015b31ab7d54d3fd70994540590b3f43a24f42c3c39a435ccd630910461`,
  `fastpath=LIVE`, `dserr=clean`, `exit_code=0`).

After fast-forwarding to `1644569e` and rebuilding the primary binary
(`macho-loaded-v1:ae1a75adcc1f8a04fcac8d898f2425a13cc0d4b12cf4cc54ba07d2d089576268`,
`sha256: 991755387ac5a5be235fbe0094340b3fa36ad064e0b6b7524a33dd9112958f1d`, runtime
snapshot `build_id`: `sheepstation-dev-Dec 20 2026-03:41:31`), four live restore/refusal
cases were executed and retained under
`/Users/Shared/macemu/dumps/w1-bench-baseline-20261220/goal2-snapshot-resume-1644569e/`:

| Case (`ROM v02.28 x VM on x quake3-installed.dsk clone`) | Runtime config | `exact_lease_identity()` / retained run | Outcome & witnesses | Status |
| --- | --- | --- | --- | --- |
| `resume-standard-stock-opengl` | Standard Display, `NS_OPENGL_SPIKE=0` | `1797734560:20261220-034240.68751` | `[SNAPSHOT-RESTORE] cross_build=1 ... status=ok ... ms=3900`; C2.0 `restore_completed=true`; post-resume Finder navigated `"untitled" -> "Quake 3 Demo"` (exercising Resource Manager TVECTs preserved when `NS_OPENGL_SPIKE=0`, disk driver reuse, and VNC input); `DSErrCode [$AF0]` `clean` (`67` samples, all `0000`); `ss-fastpath.py` `LIVE` (`72,335,105` hits); authentic `CUDA POWERDOWN` `exit_code=0`; `manifest.json` `sha256` unchanged (`3d91a824...`). | **`VERIFIED` (`PASS`)** |
| `resume-rage128-stock-opengl` | ATI Rage 128 Pro, `NS_OPENGL_SPIKE=0` | `1797734595:20261220-034314.69595` | `[SNAPSHOT-RESTORE] cross_build=1 ... status=ok ... ms=3603`; C2.0 `restore_completed=true`; post-resume Finder navigated `"untitled" -> "Quake 3 Demo"`; `DSErrCode [$AF0]` `clean` (`67` samples, all `0000`); `ss-fastpath.py` `LIVE` (`96,000,163` hits); authentic `CUDA POWERDOWN` `exit_code=0`; `manifest.json` `sha256` unchanged (`144a9015...`). | **`VERIFIED` (`PASS`)** |
| `refuse-hosted-opengl` | Standard Display, `NS_OPENGL_SPIKE=1` | `retained/20261220-034542.71358` | Exited `2` before guest execution with `[SNAPSHOT-RESTORE] status=refused reason=Hosted OpenGL is enabled. Turn it off before restoring a session.`; `manifest.json` `sha256` unchanged (`3d91a824...`). | **`VERIFIED` (`PASS`)** |
| `cross-adapter-standard-on-rage128` | Standard bundle on ATI Rage 128 Pro runtime | `retained/20261220-034544.71769` | Exited `2` before guest execution with `[SNAPSHOT-RESTORE] status=refused reason=PCI AGP enablement mismatch between snapshot and runtime`; `manifest.json` `sha256` unchanged (`3d91a824...`). | **`VERIFIED` (`PASS`)** |

**Design implication for Phase 1 (`VERIFIED`):** Cross-adapter refusal between Standard
Display and ATI Rage 128 Pro currently triggers on PCI AGP topology mismatch. Because
`SheepStation Display` shares Standard Display's non-AGP PCI topology, Phase 1 snapshot
sections and full-state manifests must explicitly persist and validate the resolved
display adapter identity (`standard` vs `sheepstation`) and active capability version so
cross-adapter restores fail closed without relying on AGP enablement mismatch.

## 4. Goal 3: Baseline variance and recalibrated pre-registered Gate 1 thresholds

### Baseline variance synthesis (`VERIFIED`)

1. **Un-padded `QdBaselineProbe` (`phase_ri_instructions`):** Across all four cells
   (`640x480x32` and `1024x768x32`, VM on and VM off), within-arm `CV` is **`0.12%` to
   `0.53%`** (`<= 0.13B` retired host instructions on a `24.52B..24.94B` Standard Display
   baseline) and within-arm full range is **`0.17%` to `0.74%`** (`<= 0.19B` retired host
   instructions). Paired `C,T` block deltas agree to within **`0.01` to `0.15` percentage
   points** (`-87.42%` to `-87.92%`, saving `21.44B..21.89B` retired host instructions on
   ATI Rage 128 Pro). Guest `qd_total_ticks` (`45.5..62.0` ticks on Standard Display:
   `fill_ticks = 28.0..38.5`, `copy_ticks = 17.5..23.5`) has `1..9` tick within-arm range
   at `1/60 s` tick quantization (`7.0..11.5` total ticks on Rage 128 Pro).
2. **`finder_workload` (`phase_ri_instructions`):** On **VM-on**, within-arm `CV` is
   **`1.24%` (`640x480x32`)** and **`2.20%` (`1024x768x32`)** (`max_range <= 3.11%`). On
   **VM-off** under shared host admission (`ns-host-lease shared` while concurrent slots
   cycled between `load1 ~ 8` and `load1 ~ 4`), wall-paced UI sleeps (`settle=3.0s`)
   caused parallel drift across pairs (pooled `CV` `15.00%` at `640x480x32` and `5.39%`
   at `1024x768x32`), whereas **interleaved paired deltas** `(T_i - C_i) / C_i` absorbed
   most of that host-load drift (`-7.12%` and `-2.18%` at `640x480x32`, spread `4.94 pp`).
3. **Boot and jump-cache counters:** `[READY-WORK]` `ready_blocks` within-arm `CV` is
   **`0.75%` to `3.30%`** across all 8 cells. Post-ready `[JIT-ILOOKUP*]` within-arm `CV`
   is **`0.62%` to `8.43%`**.

### Recalibrated pre-registered Gate 1 (Phase 3 opt-in 2D value gate) thresholds

Gate 1 compares **`SheepStation Display` with Phase 3 2D acceleration enabled (`T`)**
against **matched unaccelerated `Standard Display` (`C`)** (and against
`SheepStation Display` with its 2D acceleration switch set to `0`, once Phase 2 confirms
`SheepStation Display (accel=0)` is within `+-2.0%` of `Standard Display` on un-padded
`QdBaselineProbe` and `+-3.5%` on `finder_workload`) on identical `binary_build_id`,
`newworld-native-product-v0228` (`v02.28` ROM, Coherent Memory), private clones of
`quake3-installed.dsk`, and `n=2` interleaved `C,T,C,T` runs per cell:

1. **Repeatable target-operation work saving (`QdBaselineProbe`, `640x480x32` and `1024x768x32`, VM on and VM off-guest):**
   - **If Phase 3 accelerates a single first primitive (`CopyBits`-only OR `PaintRect`-only):**
     - Mean `phase_ri_instructions` reduction **`>= 12.0%` AND `>= 3.0B` (`3,000,000,000`)
       fewer retired host instructions** (`> 22x` the `0.53%` / `0.13B` worst-case
       un-padded baseline `CV`), with **every** individual interleaved `C,T` pair saving
       **`>= 10.0%` AND `>= 2.5B` instructions**; AND
     - Targeted sub-batch guest ticks (`qd_copy_ticks` for `CopyBits`-first, or
       `qd_fill_ticks` for `PaintRect`-first) reduced by **`>= 20.0%` AND `>= 4.0` ticks**,
       with the untargeted sub-batch regressing by **`<= +2.0` ticks (`<= +10.0%`)**.
       (Rationale: in `QdBaselineProbe`'s `24.52B..24.94B` Standard Display total, the
       `6,144` `PaintRect` calls across both loops account for `~20.5B..21.0B` and the
       `1,024` `CopyBits` blits account for `~3.5B..4.0B`, so `>= 12.0%` / `>= 3.0B` is
       `> 22x` outside baseline noise while remaining reachable by a `CopyBits`-only slice.)
   - **If Phase 3 accelerates both opaque 32-bit `PaintRect` and same-format screen `CopyBits`:**
     - Mean `phase_ri_instructions` reduction **`>= 50.0%` AND `>= 12.0B` (`12,000,000,000`)
       fewer retired host instructions** (`> 90x` baseline noise, compared against ATI
       Rage 128 Pro's `-87.43%..-87.91%` / `-21.44B..-21.89B` reference ceiling), with
       **every** individual interleaved `C,T` pair saving **`>= 45.0%` AND `>= 11.0B`
       instructions**; AND
     - Mean guest `qd_total_ticks` reduced by **`>= 50.0%` AND `>= 22.0` ticks**
       (`qd_fill_ticks` saving `>= 15.0` ticks and `qd_copy_ticks` saving `>= 7.0` ticks)
       at both `640x480x32` and `1024x768x32`.
2. **Whole-workload Finder and boot non-regression (`finder_workload`, `640x480x32` and `1024x768x32`):**
   - **VM-on `finder_workload`:** Mean `phase_ri_instructions` regression **`<= +3.5%`
     (`<= +6.2B` instructions)** (outside the `2.20%` `CV` / `3.11%` range noise floor,
     with no individual interleaved pair exceeding **`+5.0%`**), mean
     `post_ready_ilookup_hits` delta **`<= +5.0%`**, `[READY-WORK]` `ready_blocks` delta
     **`<= +5.0%`**, and whole-session `total_ri_instructions` delta **`<= +5.0%`**.
     Unlike ATI Rage 128 Pro (`+11.04%` / `+19.53B` Finder phase tax and `+35.33%` session
     tax at `1024x768x32`), `SheepStation Display` must avoid per-small-rect dispatch tax
     (for example via a minimum pixel-area cutoff) and boot directly into the requested
     desktop resolution.
   - **VM-off `finder_workload`:** Mean paired block delta `mean((T_i - C_i) / C_i)`
     **`<= +5.0%`** and `[READY-WORK]` `ready_blocks` delta **`<= +5.0%`** under
     `ns-host-lease shared` (if shared-host load drift pushes within-arm `CV > 6.0%` and
     a paired delta exceeds `+3.5%`, re-run the cell under exclusive host admission before
     judging).
3. **Equivalence, dispatch authenticity, and health hard vetoes (0 tolerance):**
   - `100%` pixel oracle and 16-px guard-ring parity (`pixels=pass`, `guard=pass`), live
     1-pixel negative control (`NEG_CONTROL status=pass`), forced-fallback parity (`0`
     dropped draws), fail-closed foreground `[APP]` handshake (`saw_probe_ready=true`,
     `saw_probe_done=true`, `returned_finder_event=true`, `PASS HANDSHAKE`), non-zero
     in-band admitted-operation counters matching the workload, `ss-fastpath.py`
     **`LIVE`** (`held_while_off=none`), `DSErrCode [$AF0]` **`clean`**, verified
     `exact_lease_identity()`, and authentic `CUDA POWERDOWN` (`exit_code=0`) on every run.
