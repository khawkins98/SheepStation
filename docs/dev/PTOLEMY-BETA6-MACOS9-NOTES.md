# Ptolemy 1.0 beta 6 — Mac OS 9 Device & Architecture Review Notes

Architectural and behavioral notes from reviewing [`dadanobel/ptolemy`](https://github.com/dadanobel/ptolemy)
`v1.0-beta6` (released 2026-12-10, plus `docs/architecture.md`, `docs/graphics.md`, and
`v1.0-beta6` PRs `#21`/`#23`). **Behavioral reference only:** Ptolemy targets `Hypervisor.framework`
on macOS arm64 exclusively, whereas SheepStation supports both macOS and Linux via a userspace
PPC→ARM64 JIT and its own NewWorld/Rage128Ps device contracts. Do not import code or alter
SheepStation device contracts without local guest traces and A/B evidence.

## 1. Mac OS 9.2.2 Machine & Device Findings (`v1.0-beta6`)

| Subsystem | Ptolemy `v1.0-beta6` approach | Relevance to SheepStation |
|---|---|---|
| **Machine identity & ROM** | Emulates `PowerMac3,1` (Sawtooth, UniNorth + KeyLargo) with G3 750 / G4 7400 / G4 7455 for Mac OS 9.2.2 because the Mac OS 9 ROM does not know `PowerBook5,8` (`os9Compatible`). | Confirms ROM board-model sensitivity on NewWorld 9.2.2 (`v02.28`). SheepStation anchors its supported product boot on `newworld-native-product-v0228` (`docs/dev/AGENT-CONTEXT.md`). |
| **Sound (Screamer / Core Audio)** | KeyLargo Screamer audio (`src/audio.c`, `src/dma.c`) feeds Core Audio's render callback from a lock-free FIFO. | Reinforces keeping host audio render callbacks lock-free and isolated from guest CPU / device-lock contention (SDL3 audio path). |
| **Input (OHCI USB HID vs ADB)** | Uses pure OHCI USB (`src/ohci.c`, `src/hid.c`, `src/input.c`: keyboard, absolute tablet, relative mouse) with no ADB dependency in Mac OS 9.2.2. | Confirms Apple USB HID mouse/keyboard path in 9.2.2; SheepStation covers both USB HID and Cuda/ADB through one shared button-transition queue (`shared/include/mouse_button_queue.h`). |
| **Storage (ATA LBA48, ATAPI, USB MSC)** | Prepares disks with Apple's own CD driver, supports 48-bit LBA (`> 128 GiB`), SCSI/MMC over ATAPI (`src/ata.c`, `src/atapi.c`, `src/scsi.c`), and USB mass storage (`src/usb_msc.c`). | Useful reference when validating Apple CD/DVD ATAPI MMC edge cases and large-volume readiness, complementing SheepStation's `test_dev_ata` / `test_dev_atapi` suite. |
| **PCI / Graphics (Radeon 9000 + NDRV + Voodoo 5)** | Radeon 9000 (`1002:4966`, RV250) + custom Mac OS 9 display NDRV (`guest/ndrv/display.c`: 17 modes 640×480–3840×2160 at 8/16/32 bpp, 64×64 ARGB cursor, gamma, VBL) + Metal backend (`Optics`). Optional secondary/sole Voodoo 5 5500 (`121a:0009`). | Confirms NDRV cursor/mode/gamma/VBL surface expectations in Mac OS 9.2.2 (`test_display_modes`, Rage128Ps Metal path). |
| **ATI OpenGL idle-poll timing** | ATI's Mac OS 9 OpenGL renderer polls up to 100× at 1 ms intervals waiting for 2D and 3D engines to report idle/clean before pixel readback (`glReadPixels`). Reporting idle state promptly avoids 100 ms per-frame stalls. | Actionable check for SheepStation's Rage128Ps PM4 Metal submission queue (`SheepShaver/src/machine/`): any ATI OpenGL readback workload should be inspected for engine-idle status polling before blaming Metal latency. |
| **RAVE `1/W` perspective & Glide bulk LFB** | ATI RAVE sends screen-space vertices with `1/W`; interpolating `S,T` with `1/W` fixes perspective swimming. 3dfx Voodoo 5 Glide 16-bit linear framebuffer writes go into guest-owned RAM flushed in bulk rather than trapping per word. | Standard hardware-accurate rendering and MMIO trap-amortization lessons applicable to any future PM4 / 3D driver study. |
| **Timing & Tools extension** | Dedicated ticker thread wakes vCPUs for timer deadlines (`architecture.md`). `Ptolemy Tools Classic` (Mac OS 9 Extension) provides bidirectional clipboard, host file transfer, and orderly shutdown. | Parallels SheepStation's guest-tools / clipboard / `NS_UI_AUTH` / orderly-shutdown boundaries while keeping SheepStation's host-gated verification invariants. |
| **FFT benchmark context** | `v1.0-beta6` README calls out `vecLib` FFT throughput as a known bottleneck relative to Geekbench 2. | Already tracked in SheepStation via the native `bench-vmx-fft` gate (`SheepShaver/jit-test/bench-vmx-fft.py`, `#87`). |

## 2. August 2026 Related-Project Roundup Verification

Re-checked against `origin/main` (`docs/UPSTREAM-LINEAGE-SYNC.md`) to verify no coverage gap remains:

1. **Snow ADB button-burst red test (`twvd/snow` `f23dda7d78`, Glenn Schmidt, MIT):**
   **Verified covered and passing.** Bounded transition queue implemented in
   `shared/include/mouse_button_queue.h` and `shared/include/adb_button_queue.h` (`#903`), wired in
   `shared/adb.cpp` (`hw_mouse_button_queue`), cleared across restarts via `ADBResetForRestart()`
   (verified in `SheepShaver/e2e/tests/test_extfs_same_pid_reset.py`), and exercised directly by
   `SheepShaver/src/machine/test_mouse_button_queue.cpp` (50 checks covering single-poll press+release
   burst preservation, duplicate coalescing, multi-button ordering, overflow convergence, and reset).
2. **DingusPPC `VX`/`FEX` cross-check (`dingusdev/dingusppc` `c916954187`, GPL-3.0 behavioral oracle):**
   **Verified covered and parity-checked.** `c916954187` fixed missing `VX` and `FEX` summary
   recomputation in `ppc_mtfsf`, `ppc_mtfsb0`, `ppc_mtfsb1`, and `ppc_mcrfs`. Inspection of
   SheepStation confirms parity in both execution engines:
   - Interpreter (`SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp`): `execute_mcrfs`,
     `execute_mtfsf`, `execute_mtfsfi`, and `execute_mtfsb` all call `record_fpscr(0)`, which
     recomputes derived `VX` and `FEX` from sticky causes and enables on every build.
   - Native AArch64 JIT (`SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp`): `mtfsf`,
     `mtfsfi`, `mtfsb0`, and `mtfsb1` (`Rc=0`) all emit `emit_fpscr_recompute_vx_fex()`, while
     `mcrfs` and `Rc=1` forms use the interpreter bridge.
   - Differential suite (`SheepShaver/jit-test/gen-fp-vectors.py` / `SheepShaver/jit-test/run.sh`,
     `#889`/`#896`/`#897`): verified against QEMU 11.0.2 (`750` oracle) including
     `fpscr_mtfsf_field0`, `fpscr_mtfsb_protected`, `fpscr_exc_enable_fex`, `fpscr_exc_ve_valid`,
     and `fpscr_exc_mcrfs_recompute`.

## 3. Ptolemy 1.0 (v1.0-gold) Addendum (2026-12-17)

Re-checked against [Ptolemy `v1.0-gold`](https://github.com/dadanobel/ptolemy/commit/0f2112f4686204bd01d5a381d0adaee706b013ab) (`0f2112f4`, released `2026-12-14`, `GPL-2.0-or-later`; zero Ptolemy source imported):

1. **Quiet CINEBENCH 2003 A/B resolution (`a8a2f4ea` vs `5722f765`):**
   An earlier contended check had shown `5722f765` lower (`182..226` / `313 CB-CPU`) under `load1 = 9..82`. A quiet (`load5 < 2.5`) 3-round interleaved measurement (`SheepShaver/e2e/run_cinebench_ab.py`, exclusive lock) measured `a8a2f4ea` (`348, 346, 328 CB-CPU`, `79.642 s` median wall), `5722f765` `NS_UI_AUTH=0` (`344, 331, 345 CB-CPU`, `79.609 s` median wall), and `5722f765` `NS_UI_AUTH=1` (`348, 343, 345 CB-CPU`, `79.557 s` median wall) with `9/9` identical 3D castle crop SHA-256 (`max_abs_diff = 0`) and `[JIT-FASTPATH] state=LIVE`. See [`BENCHMARKS.md`](../BENCHMARKS.md#ptolemy-10-v10-gold-and-quiet-cinebench-2003-re-verification-2026-12-17).
2. **`#2524` (`Big System Morsels`) installer cross-check:**
   Ptolemy `v1.0-gold` also reproduces the Mac OS 9.2.2 Universal installer `#2524` abort (`0/2` unpaced, `1/3` at `PT_CPU_SPEED=25`, `1/4` CD-paced) with `0` ATA/SCSI errors, matching SheepStation's PIO and MWDMA failure signatures. Full QEMU `mac99` + SheepStation + Ptolemy witness comparison is recorded in [`ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md`](ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md).
