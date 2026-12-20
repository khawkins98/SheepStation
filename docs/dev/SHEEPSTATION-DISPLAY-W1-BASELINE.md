# SheepStation Display Phase 0 matched baseline and snapshot receipts

**Evidence record, 20 December 2026.** This note records Phase 0 (`w1-bench-baseline`)
for the [SheepStation Display project plan](SHEEPSTATION-DISPLAY-PLAN.md):

1. Matched **Standard Display** (`C`) versus **ATI Rage 128 Pro** (`T`) controls across
   `n=2` interleaved `C,T,C,T` campaigns (`32` passing runs across `8` cells:
   `2` workloads x `2` 32-bit resolutions x `2` guest Virtual Memory states) on universal
   Mac OS 9.2.2 (`v02.28` ROM, `newworld-native-product-v0228`, Coherent Memory, Apple
   silicon macOS) using one identical emulator binary.
2. Live cross-build resume verification on `1644569e` from prior-build (`fa0d937e`)
   stock-OpenGL saved sessions on both Standard Display and ATI Rage 128 Pro, plus
   Hosted-OpenGL and cross-adapter refusal controls.
3. Baseline variance analysis and pre-registered **Gate 1** (Phase 3 opt-in 2D value gate)
   saving and whole-workload non-regression thresholds grounded in the measured noise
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
| Primary emulator (`1644569e`) | `binary_build_id`: `macho-loaded-v1:ae1a75adcc1f8a04fcac8d898f2425a13cc0d4b12cf4cc54ba07d2d089576268`<br>`sha256`: `991755387ac5a5be235fbe0094340b3fa36ad064e0b6b7524a33dd9112958f1d`<br>Snapshot `build_id`: `sheepstation-dev-Dec 20 2026-03:41:31` | Used for all 32 Goal 1 matched-control runs, VM-off seed preparation, and all 4 Goal 2 snapshot resume/refusal target runs |
| Prior-build emulator (`fa0d937e`, `origin/main`) | `binary_build_id`: `macho-loaded-v1:09a07acaaa44f1b6fb7e368db4c712b35d50bbacbb380da45fedfc1a48f515c1`<br>`sha256`: `1ee06fecc467b350974e702133495136c5abb35a43cd221cc97cd1ed2e4734f8`<br>Snapshot `build_id`: `sheepstation-dev-Dec 20 2026-03:37:41` | Used only to capture the two prior-build stock-OpenGL saved sessions for Goal 2 |
| Guest QuickDraw probe (`QdBaselineProbe.bin`) | `sha256`: `332364e1bde7a7850a09c2fae3168fad198e65f89e8a59a6722b9d4cc11e994d`<br>Retro68 Docker image: `ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b` | Staged onto a fresh per-run writable `TestOut` HFS exchange disk for `quickdraw` runs |
| Canonical installed 9.2.2 fixture | `/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk`<br>`sha256`: `3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f` | Read-only cloning source for all VM-on runs, Goal 2 captures, and VM-off seed creation (verified unchanged before and after) |
| Archived installed 9.2.2 fixture | `/Users/Shared/macemu/workloads/quake3-demo/archive-2026-12-18/quake3-installed.dsk`<br>`sha256`: `3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f` | Untouched recovery archive (verified unchanged before and after) |
| Private VM-off seed clone | `vm-off-seed.dsk` (`prepare-run` token `1797737717:20261220-043516.84002`)<br>`sha256`: `6a57a289c03c0f03fb5f2d7067da7597ce6cc96c21d896790df635cc74fcce9c` | Derived privately from `quake3-installed.dsk` by selecting Virtual Memory `Off` in the guest `Memory` control panel and powering down cleanly; cloned per run for `off-guest` campaigns |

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
- **Workload A (`quickdraw` / `QdBaselineProbe`):** Opens `TestOut`, selects
  `QdBaselineProbe`, then brackets `Cmd-O` launch through settled Finder return with C2.0
  `NS_JIT_PHASE_LEDGER` (`PROFILE_START` / `PROFILE_STOP`) and host
  `proc_pid_rusage(RUSAGE_INFO_V4)`. Inside an unclipped `576x360` window
  `{44, 32, 404, 608}` valid at both `640x480` and `1024x768`, the probe paints a 16-px
  magenta guard ring (`0xCC00,0x1100,0x9900`), executes a mandatory 1-pixel mismatch
  negative control (`NEG_CONTROL status=pass`) before restoring the pixel, executes `4`
  batches of `512` opaque solid `PaintRect` pairs (`4,096` timed fills), executes `4`
  batches of `256` overlapping screen-to-screen `CopyBits` (`srcCopy`, `1,024` timed
  blits plus `2,048` 2-band setup fills), verifies 4 interior pixels plus 4 guard-ring
  pixels per batch via `GetCPixel`, writes `qd_baseline.txt`, and quits to Finder.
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
clones of `quake3-installed.dsk` (`VM on`: `vmStarted=true`) or `vm-off-seed.dsk`
(`VM off-guest`: `vmStarted=false`, `NS_M18_GUEST_VM_OFF=0`), recorded
`ss-fastpath.py` `LIVE` (`held_while_off=none`), `DSErrCode [$AF0]` `clean`
(`0000 -> ffff -> 0000` boot/shutdown transitions only), and authentic `CUDA POWERDOWN`
(`exit_code=0`).

### Campaign summary across all 8 cells (`VERIFIED`)

| Campaign (`ROM v02.28`) | VM state & medium | Standard `phase_ri` mean | Rage 128 `phase_ri` mean | Mean delta (`T vs C`) | Paired `C,T` deltas (`#1, #2`) | Max arm `CV%` / `Range%` (`phase_ri`) | Post-ready `ilookup` delta | `[READY-WORK]` blocks delta | Whole-run `total_ri` delta | In-band guest probe / UI witness |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `qd-640x480-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `51.29B` | `29.59B` | **`-42.31%`** | `-43.94%`, `-40.64%` | `2.19%` / `3.10%` | `-1.80%` | `+14.48%` | `+3.80%` | `qd_ticks`: `48.0 -> 7.5` (`-84.38%`), `blit92=1024`, `rej=0` |
| `qd-1024x768-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `55.92B` | `31.97B` | **`-42.82%`** | `-45.29%`, `-40.23%` | `3.18%` / `4.50%` | `+4.96%` | `+13.23%` | `+32.86%` | `qd_ticks`: `56.5 -> 12.0` (`-78.76%`), `blit92=1024`, `rej=0` |
| `qd-640x480-vmoff` | VM off (`vmStarted=false`), `vm-off-seed.dsk` clone | `48.00B` | `27.01B` | **`-43.74%`** | `-44.19%`, `-43.30%` | `2.47%` / `3.49%` | `+7.46%` | `+22.90%` | `+11.90%` | `qd_ticks`: `95.5 -> 12.5` (`-86.91%`), `blit92=1024`, `rej=0` |
| `qd-1024x768-vmoff` | VM off (`vmStarted=false`), `vm-off-seed.dsk` clone | `51.98B` | `30.36B` | **`-41.59%`** | `-41.09%`, `-42.10%` | `1.32%` / `1.86%` | `+8.06%` | `+20.51%` | `+40.02%` | `qd_ticks`: `78.5 -> 17.5` (`-77.71%`), `blit92=1024`, `rej=0` |
| `finder-640x480-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `171.37B` | `170.67B` | **`-0.41%`** | `-2.00%`, `+1.20%` | `1.24%` / `1.76%` | `-5.79%` | `+15.22%` | `+3.55%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |
| `finder-1024x768-vmon` | VM on (`vmStarted=true`), `quake3-installed.dsk` clone | `176.94B` | `196.47B` | **`+11.04%`** | `+13.31%`, `+8.79%` | `2.20%` / `3.11%` | `+5.85%` | `+15.18%` | `+35.33%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |
| `finder-640x480-vmoff` | VM off (`vmStarted=false`), `vm-off-seed.dsk` clone | `164.57B` | `156.49B` | **`-4.91%`** | `-7.12%`, `-2.18%` | `15.00%` / `21.21%` | `-5.21%` | `+20.49%` | `+5.03%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |
| `finder-1024x768-vmoff` | VM off (`vmStarted=false`), `vm-off-seed.dsk` clone | `188.35B` | `181.25B` | **`-3.77%`** | `-9.56%`, `+2.47%` | `5.39%` / `7.62%` | `-0.23%` | `+21.94%` | `+29.27%` | `drag=[56,36]`, `vscroll=-4->162`, `blit92=15`, `hostdata=460` |

### Key empirical findings (`VERIFIED` and `SUSPECTED`)

- **`VERIFIED` (`ROM v02.28 x VM on & off-guest x quake3-installed.dsk / vm-off-seed.dsk clones`):**
  On bulk opaque solid fills and screen-to-screen `CopyBits` (`QdBaselineProbe`), ATI
  Rage 128 Pro reduces measured phase host retired instructions by **`41.59%` to `43.74%`**
  (`-20.99B` to `-23.94B` retired instructions across the `~60.8 s` bracketed launch-to-Finder
  window, with `max_arm_cv_pct <= 3.18%`) and reduces in-guest QuickDraw elapsed ticks by
  **`77.71%` to `86.91%`** (`48.0 -> 7.5` ticks at `640x480x32` VM-on; `56.5 -> 12.0`
  ticks at `1024x768x32` VM-on; `95.5 -> 12.5` ticks at `640x480x32` VM-off;
  `78.5 -> 17.5` ticks at `1024x768x32` VM-off). Every Rage 128 `QdBaselineProbe` run
  logged `blit92={acc:1024,rej:0}` and `total=0` 2D rejects (`[ATI-2D-REJECTS]`).
- **`VERIFIED` (`ROM v02.28 x VM on & off-guest x quake3-installed.dsk / vm-off-seed.dsk clones`):**
  On the whole-workload Finder scroll, window-drag, and `Extensions` icon-grid sequence,
  ATI Rage 128 Pro does **not** deliver a material phase host-instruction saving over
  unaccelerated Standard Display: at `640x480x32` VM-on it is flat (`-0.41%`, pairs
  `-2.00%` and `+1.20%`), at `1024x768x32` VM-on it costs **`+11.04%` more** phase host
  retired instructions (`196.47B` vs `176.94B`, pairs `+13.31%` and `+8.79%`,
  `post_ready_ilookup_hits +5.85%`), and on VM-off its paired deltas span `-7.12% .. -2.18%`
  (`640x480x32`) and `-9.56% .. +2.47%` (`1024x768x32`). `[ATI-2D-REJECTS]` explains why:
  across an entire Finder run, `ATY,Rage128Ps` submits `7,758..8,842` PM4 ring launches
  (`~5,004` type-0 MMIO `0x1748` triggers, `paint={acc:5693}`, `hostdata_general_acc=460`,
  `paint_multi={acc:255}`) for only **`15`** `blit92` screen-to-screen copies.
- **`VERIFIED` (`ROM v02.28 x VM on & off-guest x quake3-installed.dsk / vm-off-seed.dsk clones`):**
  ATI Rage 128 Pro consistently executes **`+13.23%` to `+15.22%`** more `[READY-WORK]`
  guest JIT blocks before settled Finder on VM-on (`17.83M..19.27M` vs `15.47M..16.83M`)
  and **`+20.49%` to `+22.90%`** more `[READY-WORK]` blocks on VM-off (`15.14M..15.74M`
  vs `12.56M..13.06M`). At `1024x768x32`, whole-session `total_ri_instructions` is
  **`+29.27%` to `+40.02%`** higher on Rage 128 Pro because Standard Display boots
  directly into `--screen win/1024/768` (`baseAddr=0x81000000`) while `ATY,Rage128Ps`
  boots at `640x480x32` and executes a full guest Display Manager mode switch to
  `1024x768x32`.
- **`VERIFIED` stall incidence / `SUSPECTED` race mechanism (`ROM v02.28 x VM off-guest x vm-off-seed.dsk clones`):**
  Across `19` cold boots of private clones of `vm-off-seed.dsk` (`vmStarted=false` under
  `NS_M18_GUEST_VM_OFF=0`), `8/8` ATI Rage 128 Pro boots reached settled Finder on
  attempt 1, whereas `8/11` Standard Display boots reached settled Finder and `3/11`
  stalled pre-Finder in the identical early-boot Sound Manager `'aaud'` busy loop
  (`HOT-PC pc=00d3d04c`, `HOT-68K r24=22000407`, `a4=0x61617564`, `AF0=ffff`). All three
  stalled boots are retained in full under `/Users/Shared/macemu/dumps/w1-bench-baseline-20261220/`:
  `vmoff-stall-receipt-01/run-01-C-standard` (`boot_sig=606c54e2c51f`, rundir
  `20261220-043626.86624`), `qd-640x480-vmoff/stalled-run-01-C-standard-attempt1`
  (`boot_sig=aafc7f762f37`, rundir `20261220-045137.11416`), and
  `finder-1024x768-vmoff/stalled-run-03-C-standard-attempt1` (`boot_sig=45677cff0d20`,
  rundir `20261220-051559.97205`). This reproduces the intermittent VM-off pre-Finder
  stall noted in [`SHEEPRAZOR-OPENGL-SPIKE.md`](SHEEPRAZOR-OPENGL-SPIKE.md#title-coverage-on-the-shared-renderer)
  (`SUSPECTED` timing race during AWACS `'aaud'` initialization when `vmStarted=false`).

### Per-run lease, counter, interrupt, and health ledger (`VERIFIED`)

Every row below recorded `fastpath=LIVE` (`ss-fastpath.py`), `dserr=clean`
(`[$AF0]` transitions `0000 -> ffff -> 0000 -> ffff -> 0000`), `powerdown=true`, and
`exit_code=0` on binary `macho-loaded-v1:ae1a75adcc1f8a04fcac8d898f2425a13cc0d4b12cf4cc54ba07d2d089576268`.

| Campaign | Slot & arm | `exact_lease_identity()` token | `[BOOT-SIG]` | `phase_ri_instructions` | `total_ri_instructions` | `[READY-WORK]` blocks | `[JIT-ILOOKUP*]` ready / post-ready | Post-ready `[EXC]` `dec` / `ext` | In-band witness (`qd` ticks or `finder` motion / PM4) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `qd-640x480-vmon` | `#1 C` (`standard`) | `1797735144:20261220-035224.81851` | `b3423c0fcd87` | `51,967,255,832` | `316,138,133,968` | `16,695,296` | `303,313,849` / `211,854,294` | `12,260` / `19,299` | `0x81000000`, `fill=29`, `copy=20` (`49` ticks), `NEG_CONTROL=pass` |
| `qd-640x480-vmon` | `#2 T` (`rage128`) | `1797735245:20261220-035405.83750` | `4f855305b96d` | `29,130,513,927` | `326,922,902,528` | `19,251,200` | `333,979,127` / `201,409,711` | `12,108` / `19,393` | `0x82008000`, `fill=5`, `copy=2` (`7` ticks), `pm4=18496`, `blit92=1024` |
| `qd-640x480-vmon` | `#3 C` (`standard`) | `1797735349:20261220-035548.85519` | `633fe56ee368` | `50,620,695,189` | `310,214,093,267` | `16,961,536` | `297,980,562` / `207,167,583` | `12,049` / `19,203` | `0x81000000`, `fill=29`, `copy=18` (`47` ticks), `NEG_CONTROL=pass` |
| `qd-640x480-vmon` | `#4 T` (`rage128`) | `1797735449:20261220-035729.93610` | `77375f5df572` | `30,047,639,378` | `323,246,755,042` | `19,279,872` | `323,453,575` / `210,058,623` | `12,314` / `19,315` | `0x82008000`, `fill=5`, `copy=3` (`8` ticks), `pm4=18500`, `blit92=1024` |
| `qd-1024x768-vmon` | `#1 C` (`standard`) | `1797735569:20261220-035929.1934` | `231bb8e05573` | `57,131,316,342` | `295,242,412,176` | `16,932,864` | `285,756,266` / `186,147,388` | `12,400` / `19,297` | `0x81000000`, `fill=35`, `copy=24` (`59` ticks), `NEG_CONTROL=pass` |
| `qd-1024x768-vmon` | `#2 T` (`rage128`) | `1797735671:20261220-040111.5984` | `d4b05390ee8e` | `31,255,101,539` | `388,507,149,626` | `18,640,896` | `315,465,241` / `192,392,766` | `12,829` / `20,290` | `0x82008000`, `fill=8`, `copy=4` (`12` ticks), `pm4=18906`, `blit92=1024` |
| `qd-1024x768-vmon` | `#3 C` (`standard`) | `1797735787:20261220-040307.8848` | `eb66cdb4b74f` | `54,701,427,866` | `282,115,482,802` | `16,007,168` | `280,673,555` / `181,897,388` | `12,555` / `19,456` | `0x81000000`, `fill=34`, `copy=20` (`54` ticks), `NEG_CONTROL=pass` |
| `qd-1024x768-vmon` | `#4 T` (`rage128`) | `1797735891:20261220-040451.12999` | `a14eade7173d` | `32,693,140,408` | `378,584,728,964` | `18,657,280` | `301,795,584` / `193,923,194` | `13,649` / `20,196` | `0x82008000`, `fill=8`, `copy=4` (`12` ticks), `pm4=18906`, `blit92=1024` |
| `qd-640x480-vmoff` | `#1 C` (`standard`) | `1797738863:20261220-045422.28443` | `aafc7f762f37` | `47,541,413,420` | `237,246,271,574` | `12,943,360` | `234,410,761` / `134,214,589` | `12,196` / `18,766` | `0x81000000`, `fill=58`, `copy=36` (`94` ticks), `vmStarted=false` |
| `qd-640x480-vmoff` | `#2 T` (`rage128`) | `1797738972:20261220-045612.47835` | `24b3e9361029` | `26,534,060,787` | `248,255,436,184` | `15,417,344` | `255,447,438` / `143,974,855` | `12,112` / `17,611` | `0x82008000`, `fill=9`, `copy=4` (`13` ticks), `pm4=17885`, `vmStarted=false` |
| `qd-640x480-vmoff` | `#3 C` (`standard`) | `1797739084:20261220-045804.69028` | `d7f1a7d89fa0` | `48,456,750,676` | `216,600,139,086` | `12,509,184` | `207,154,656` / `142,406,164` | `12,219` / `18,791` | `0x81000000`, `fill=60`, `copy=37` (`97` ticks), `vmStarted=false` |
| `qd-640x480-vmoff` | `#4 T` (`rage128`) | `1797739195:20261220-045955.75306` | `0e7ed84a79c0` | `27,477,000,065` | `259,599,786,250` | `15,863,808` | `263,319,923` / `153,270,414` | `12,070` / `17,596` | `0x82008000`, `fill=9`, `copy=3` (`12` ticks), `pm4=17881`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#1 C` (`standard`) | `1797739326:20261220-050206.76877` | `0676c5902520` | `52,013,711,752` | `253,257,296,646` | `13,172,736` | `222,872,373` / `143,585,562` | `11,646` / `18,403` | `0x81000000`, `fill=50`, `copy=30` (`80` ticks), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#2 T` (`rage128`) | `1797739432:20261220-050352.78669` | `d0dc13a58cae` | `30,642,512,822` | `351,082,718,408` | `15,781,888` | `271,966,860` / `157,891,522` | `12,634` / `18,165` | `0x82008000`, `fill=12`, `copy=5` (`17` ticks), `pm4=18286`, `vmStarted=false` |
| `qd-1024x768-vmoff` | `#3 C` (`standard`) | `1797739735:20261220-050855.85347` | `c2691778de21` | `51,943,615,072` | `244,303,350,501` | `12,951,552` | `224,442,713` / `141,202,899` | `12,125` / `18,622` | `0x81000000`, `fill=48`, `copy=29` (`77` ticks), `vmStarted=false` |
| `qd-1024x768-vmoff` | `#4 T` (`rage128`) | `1797739843:20261220-051043.88602` | `668fa11a759d` | `30,076,868,674` | `345,585,517,716` | `15,699,968` | `272,961,332` / `149,851,631` | `13,623` / `18,193` | `0x82008000`, `fill=13`, `copy=5` (`18` ticks), `pm4=18286`, `vmStarted=false` |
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

## 4. Goal 3: Baseline variance and pre-registered Gate 1 threshold proposal

### Baseline variance synthesis (`VERIFIED`)

1. **`QdBaselineProbe` (`phase_ri_instructions`):** Across all four cells (`640x480x32`
   and `1024x768x32`, VM on and VM off), within-arm `CV` is **`1.32%` to `3.18%`** and
   within-arm full range is **`1.86%` to `4.50%`**. Paired `C,T` block deltas agree to
   within `0.89` to `5.06` percentage points.
2. **`finder_workload` (`phase_ri_instructions`):** On **VM-on**, within-arm `CV` is
   **`1.24%` (`640x480x32`)** and **`2.20%` (`1024x768x32`)** (`max_range <= 3.11%`). On
   **VM-off** under shared host admission (`ns-host-lease shared` while concurrent slots
   cycled between `load1 ~ 8` and `load1 ~ 4`), wall-paced UI sleeps (`settle=3.0s`)
   caused parallel drift across pairs (pooled `CV` `15.00%` at `640x480x32` and `5.39%`
   at `1024x768x32`), whereas **interleaved paired deltas** `(T_i - C_i) / C_i` absorbed
   most of that host-load drift (`-7.12%` and `-2.18%` at `640x480x32`, spread `4.94 pp`).
3. **Boot and jump-cache counters:** `[READY-WORK]` `ready_blocks` within-arm `CV` is
   **`0.75%` to `3.97%`** across all 8 cells (`<= 2.41%` in 7 of 8 cells). Post-ready
   `[JIT-ILOOKUP*]` within-arm `CV` is **`1.19%` to `4.42%`** in 7 of 8 cells (`6.67%` on
   `finder-640x480-vmoff`).

### Proposed pre-registered Gate 1 (Phase 3 opt-in 2D value gate) thresholds

Gate 1 compares **`SheepStation Display` with Phase 3 2D acceleration enabled (`T`)**
against **matched unaccelerated `Standard Display` (`C`)** (and against
`SheepStation Display` with its 2D acceleration switch set to `0`, once Phase 2 confirms
`SheepStation Display (accel=0)` is within `+-3.5%` of `Standard Display`) on identical
`binary_build_id`, `newworld-native-product-v0228` (`v02.28` ROM, Coherent Memory),
private clones of `quake3-installed.dsk`, and `n=2` interleaved `C,T,C,T` runs per cell:

1. **Repeatable target-operation work saving (`QdBaselineProbe`, `640x480x32` and `1024x768x32`):**
   - **Primary VM-on requirement:** Mean `phase_ri_instructions` reduction **`>= 10.0%`**
     (`delta <= -10.0%`, exceeding `3.1x` the `3.18%` worst-case baseline `CV` and `2.2x`
     the `4.50%` worst-case baseline range), **every** individual interleaved pair must
     achieve **`(T_i - C_i) / C_i <= -7.5%`** (no single-pair outlier rescue), and mean
     in-guest `qd_total_ticks` must drop by **`>= 25.0%`** at both `640x480x32` and
     `1024x768x32`. (If Phase 3 initially accelerates only one of `PaintRect` or
     `CopyBits`, the unaccelerated sub-batch's ticks must not regress by `> +10%` and
     the accelerated sub-batch must drive the `>= 10.0%` whole-probe `phase_ri_instructions`
     reduction.)
   - **Secondary VM-off (`off-guest`) requirement:** Same **`>= 10.0%`** mean
     `phase_ri_instructions` reduction and **`<= -7.5%`** per interleaved pair on
     completed boots, logging any pre-Finder `'aaud'` boot stalls in
     `stalled_boot_attempts`.
2. **Whole-workload Finder and boot non-regression (`finder_workload`, `640x480x32` and `1024x768x32`):**
   - **VM-on `finder_workload`:** Mean `phase_ri_instructions` regression **`<= +3.5%`**
     (just outside the `2.20%` `CV` / `3.11%` range noise floor, with no individual
     interleaved pair exceeding **`+5.0%`**), mean `post_ready_ilookup_hits` delta
     **`<= +5.0%`**, `[READY-WORK]` `ready_blocks` delta **`<= +5.0%`**, and whole-session
     `total_ri_instructions` delta **`<= +5.0%`**. Unlike ATI Rage 128 Pro (`+11.04%`
     Finder phase tax and `+35.33%` session tax at `1024x768x32`), `SheepStation Display`
     must avoid per-small-rect dispatch tax (for example via a minimum pixel-area cutoff)
     and boot directly into the requested desktop resolution.
   - **VM-off `finder_workload`:** Mean paired block delta `mean((T_i - C_i) / C_i)`
     **`<= +5.0%`** and `[READY-WORK]` `ready_blocks` delta **`<= +5.0%`** under
     `ns-host-lease shared` (if shared-host load drift pushes within-arm `CV > 6.0%` and
     a paired delta exceeds `+3.5%`, re-run the cell under exclusive host admission before
     judging).
3. **Equivalence, dispatch authenticity, and health hard vetoes (0 tolerance):**
   - `100%` pixel oracle and 16-px guard-ring parity (`pixels=pass`, `guard=pass`), live
     1-pixel negative control (`NEG_CONTROL status=pass`), forced-fallback parity (`0`
     dropped draws), non-zero in-band admitted-operation counters matching the workload,
     `ss-fastpath.py` **`LIVE`** (`held_while_off=none`), `DSErrCode [$AF0]` **`clean`**,
     verified `exact_lease_identity()`, and authentic `CUDA POWERDOWN` (`exit_code=0`) on
     every run.
