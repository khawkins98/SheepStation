# SheepStation Display Wave 1: QuickDraw Dispatch Probe & Open Firmware Identity

Status: **Gate 1 `GO` (`VERIFIED` on `ROM v02.28` x `VM on` and `VM off`)**
Date: 2026-12-20
Branch: `khawkins98/w1-qd-dispatch` (based on `khawkins98/graphics` `1644569e`)
Plan: [SHEEPSTATION-DISPLAY-PLAN.md](SHEEPSTATION-DISPLAY-PLAN.md)
Retained raw bundle: `/Users/Shared/macemu/dumps/20261220-w1-qd-dispatch-1644569e` (earlier `fa0d937e` matrix and raw-fixture control logs retained in `/Users/Shared/macemu/dumps/20261220-w1-qd-dispatch`)

## Scope and Gate 1 Verdict

Wave 1 executes Phase 0 (QuickDraw `NQDMisc(6, &hook)` dispatch proof) and Phase 1 (latched SheepStation Display Open Firmware identity and versioned capability record) on universal Mac OS 9.2.2 (`ROM v02.28`, profile `newworld-native-product-v0228`, Coherent Memory, Apple silicon macOS arm64, `800x600x32`).

- **Gate 1 recommendation: `GO` (`VERIFIED`).**
  - Both app task-time `InterfaceLib!NQDMisc(6, &hook)` registration (`NqdDispatchProbe_APPL`) and stock native-driver `DoDriverIO` post-startup `kTaskLevel` registration (`NS_SHEEPSTATION_DISPLAY=1 NS_SHEEPSTATION_DISPLAY_ACCEL=probe`) install all 8 QuickDraw acceleration hooks cleanly, receive live `NQDAccelParams` callbacks (`> 0`) across `VM on` and `VM off`, decline cleanly (`r3 = 0`) without host `CallMacOS2` re-entry (`host_reentry_calls=0`), and produce bit-exact framebuffer pixels (`rgb24=0x73710cf86ad7dd16`, `raw32=0x73710cf86ad7dd16`) matching the unhooked Standard Display control.
  - Because stock Finder issues an immediate `kStatusCommand` (`code=5`, `kind=4`) at `CurrentExecutionLevel() == kTaskLevel (0)` as soon as `[READY] desktop settled` is reached, stock NDRV `DoDriverIO` registration succeeded directly with zero Guest Tools and **did not require** the `EMUL_OP` post-Finder idle fallback (`SheepShaver/src/emul_op.cpp` remained untouched).

## Implementation Summary

1. **Latched policy (`MachineConfig`):**
   - [machine_profile.h](../../SheepShaver/src/include/machine_profile.h), [machine_profile.cpp](../../SheepShaver/src/machine/machine_profile.cpp), and [test_machine_profile.cpp](../../SheepShaver/src/machine/tests/test_machine_profile.cpp) add `NS_SHEEPSTATION_DISPLAY=1` and `NS_SHEEPSTATION_DISPLAY_ACCEL=off|probe` (with `NS_SHEEPSTATION_DISPLAY_ACCEL=probe` implying `NS_SHEEPSTATION_DISPLAY=1` unless `NS_SHEEPSTATION_DISPLAY=0` explicitly vetoes it).
   - Scoped strictly to NewWorld with `NS_M18_DISPLAY_DEVICE=1`, latched once at `MachineConfigCapture()`, and mutually exclusive with `MachineAtiDisplayProbeEnabled()` (`NS_M18_DEV_ATI=1` wins and logs a refusal warning). When unset or `0`, behavior is 100% inert (preserving OldWorld and Standard Display).
2. **Open Firmware identity and versioned capability record:**
   - [dev_display.h](../../SheepShaver/src/include/dev_display.h) and [openfirmware_ci.cpp](../../SheepShaver/src/machine/openfirmware_ci.cpp) publish `model="SheepStation,Display"`, `compatible="SheepStation,Display\0NewSheep,Display"` (38 bytes), and 16-byte 4-cell big-endian `SheepStation,display-caps` (`magic=0x53534443 "SSDC"`, `version=0x00010000`, `features`, `control_abi=0x00010000`) on `/pci@f2000000/video@e`.
   - `features` advertises only implemented contracts: `0x00000003` (`SCANOUT_BAR0 | VBL_IRQ_BAR1`) when `accel=off` and `0x00000007` (`+ NQD_PROBE`) when `accel=probe`. PCI IDs (`0x1234:0x1111`, class `0x00030000`), BAR0 (`0x81000000+0x01000000`), BAR1 (`0x82000000+0x00001000`), OpenPIC `0x1d` VBL routing, and scanout remain unchanged.
3. **Stock NDRV v4 guest-PPC `kTaskLevel` probe (`DoDriverIO`):**
   - [gen_video_ndrv.py](../../SheepShaver/tools/core/gen_video_ndrv.py), [VideoDriverNativeStub.i](../../SheepShaver/src/VideoDriverNativeStub.i), [video_ndrv_abi.h](../../SheepShaver/src/include/video_ndrv_abi.h), and [video.cpp](../../SheepShaver/src/video.cpp) extend the embedded PEF NDRV to import table v4 (9,720 bytes, 11 CFM imports including `DriverServicesLib!CurrentExecutionLevel` and `InterfaceLib!NQDMisc`) with 8 per-opcode count-and-decline `draw_func` TVectors (`op=0..7`, returning `r3=0`) and 1 `sync_func` TVector (`r3=1`).
   - Host `VideoDoDriverIO` sets `NQD_PROBE_ARMED=1` only when `MachineSheepStationDisplayEnabled() && MachineSheepStationDisplayAccelProbeEnabled() && EmulOpGuestDesktopReady()` on a runtime `kControlCommand`/`kStatusCommand` (`video_host_nqdmisc_calls=0`), guaranteeing Standard Display stays unprobed even if `NS_SHEEPSTATION_DISPLAY=0` vetoes `NS_SHEEPSTATION_DISPLAY_ACCEL=probe`.
   - Guest PEF `DoDriverIO` checks `CurrentExecutionLevel() == kTaskLevel (0)`, allocates an 80-byte PowerOpen sub-frame around `CurrentExecutionLevel` and `NQDMisc` (preventing Mixed Mode's variadic `CallOSTrapUniversalProc` register-spill area `32..52(r1)` from overwriting `DoDriverIO`'s saved locals at `24..44(r1)`), registers opcodes `0..7` via `NQDMisc(6, &hook)`, and clears `ACTIVE=0` on `kCloseCommand`/`kFinalizeCommand`/`kSupersededCommand`.
4. **Retro68 guest probes and E2E harness:**
   - [nqd_dispatch_probe.c](../../SheepShaver/tools/guest-testbench/nqd_dispatch_probe.c) (`NqdDispatchProbe_APPL`), [display_node_probe.c](../../SheepShaver/tools/guest-testbench/display_node_probe.c) (`DisplayNodeProbe_APPL`), [CMakeLists.txt](../../SheepShaver/tools/guest-testbench/CMakeLists.txt), and [run_qd_dispatch_probe.py](../../SheepShaver/e2e/run_qd_dispatch_probe.py).
5. **Diagnostic inventory:**
   - [instruments.yaml](../../SheepShaver/docs/diagnostics/instruments.yaml) and regenerated [DIAGNOSTIC-INDEX.md](../../SheepShaver/docs/DIAGNOSTIC-INDEX.md) register `NS_SHEEPSTATION_DISPLAY` and `NS_SHEEPSTATION_DISPLAY_ACCEL`.

## Measured Identities and Positive Controls

- **Host and machine:** Apple silicon macOS arm64, profile `newworld-native-product-v0228`, `ROM v02.28` (`osVersion=0x0922`), Coherent Memory (`[ARCHITECTURE] architecture=coherent source=default rom=v02.28`), `800x600x32` (`base=0x81000000`, `stride=3200`).
- **Emulator binary (built on `1644569e` base):**
  - 8-boot matrix build (`f4ddea6f`): `binary_build_id` `macho-loaded-v1:48df927a1a650502d0ea20c6c0c9104eb4c71baad54bd2df5be2a0ebe9d07d7d`, `binary_sha256` `282aba68dded131c5a93d48e26e108798b11054fb328ff47f6b9968d96dad540`
  - Post-review NB1 contract-tightening rebuild (implies `NS_SHEEPSTATION_DISPLAY=1` on `ACCEL=probe` alone, vetoes `ACCEL=probe` when `DISPLAY=0|off`, and double-gates `video.cpp` on `MachineSheepStationDisplayEnabled()`; resolved `MachineConfig` is identical for all 8 explicit matrix arms): `binary_build_id` `macho-loaded-v1:b267e6b56bb24c3d408ee725173c10a51570b8ee2aa1bbb0e88312992a8ef450`, `binary_sha256` `564682f0c1f0ebc3e8c9c1497fceef32a6e2eba2ec3cdab1854e23011414321e`
- **Retro68 guest probes:**
  - `NqdDispatchProbe.bin` `sha256`: `7c492af1913e6e265d9088bab37ddc063f4b16c0d1268386e0f732ea9597a44a`
  - `DisplayNodeProbe.bin` `sha256`: `d1113f1a682b09d6686fe214ef2cbdf079415100137a77e51d972fc3e62ce6d7`
- **Boot medium:** Private clones of `/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk` (`size=7794071040`, `mtime_ns=1797628621784963602`, verified unchanged post-matrix).
  - Setup boot `prep_disable_ati` (`exact_lease_identity`: `emu_pid=83058`, `start_token=1797739607:20261220-050647.82781`, `VM on`, `JIT-FASTPATH LIVE`, `DSErrCode [$AF0]` `none -> 0000 -> ffff -> 0000` clean, authentic Cuda `POWERDOWN` `exit_code=0`) moved the 8 stock `ATI *` / `OpenGLRendererATI` files into `Extensions (Disabled)` via guest `PBCatMoveSync` (`moved_count=8, active_count=0, disabled_count=8`) on a private base clone (`sha256: 9ddb654a878bf5f688bc94ef1be9d6c343d61e2ea47904b7546014b1ec94f682`), from which all 8 matrix arms cloned fresh per-run private disks.
- **In-band positive controls (`VERIFIED` in every run):**
  - `NEG_CONTROL`: 1-pixel XOR mutation inside the 320x200 BAR0 canvas changes `rgb24` from `0x73710cf86ad7dd16` to `0xca49e71608dbf1b3` and restores cleanly.
  - `GUARD_BORDER`: 4,096 sentinel border pixels (`0x13579b`) surrounding the 320x200 canvas recorded `bad=0`.
  - `PIXMAP_AUTH`: window local `(0,0)` authenticated against direct BAR0 sentinel readback (`0x2468ac`) at screen `(48,56)`.
  - `STUB_SELFTEST` (`appl_hook_standard`): direct call into the System-Heap PPC callback block before `NQDMisc` confirmed `r3=0` return and counter increment.
  - `VBL` interrupt service: `[VIDEO-NDRV] guest service stats` recorded `installed=1`, `guestVSLDo.calls` `2139..2302`, `guestVSLDo.errors=0` across all 8 runs.

## Matched 8-Boot Matrix Receipts (`ROM v02.28` x `VM on` / `VM off`)

All 8 runs booted on first attempt (`boot_attempts=1`, `pre_ready_aaud_stall_attempts=[]`), confirmed `ss-fastpath.py` `JIT-FASTPATH LIVE` (`off_checks=0`), recorded `DSErrCode [$AF0]` transitions `none -> 0000 -> ffff -> 0000` (`dserr=clean`), produced bit-exact 320x200 32-bit canvas digests **`rgb24=0x73710cf86ad7dd16`** and **`raw32=0x73710cf86ad7dd16`** (`samples=13579b,898864,a2ab70,a91863,c46d56,bb40f1,9a7562,13579b`), and completed authentic Cuda `POWERDOWN` (`exit_code=0`).

| Arm | Guest VM witness | `exact_lease_identity()` (`emu_pid` / `start_token`) | `ss-fastpath.py` | `[$AF0]` | NameRegistry `Devices:device-tree:pci:video` | QuickDraw dispatch callbacks | Pixel `rgb24` / `raw32` |
|---|---|---|---|---|---|---|---|
| `control_standard` | `vm-on(guest-controlled, started)` | `84264` / `1797739655:20261220-050735.83989` | `LIVE` | `clean` | `NewSheep Virtual Display`, `caps=absent (-2539)` | unhooked baseline | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |
| `appl_hook_standard` | `vm-on(guest-controlled, started)` | `85003` / `1797739700:20261220-050819.84749` | `LIVE` | `clean` | `NewSheep Virtual Display`, `caps=absent (-2539)` | `APPL` `total=1574`, `window_total=1563` (`fill=935, copybits=500, mask_shapes=128`, `ops=[500,32,938,0,0,56,48,0]`) | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |
| `sheepstation_off` | `vm-on(guest-controlled, started)` | `86159` / `1797739744:20261220-050904.85901` | `LIVE` | `clean` | `SheepStation,Display`, `compat=2`, `caps=0x53534443 v1.0 features=0x00000003` | unhooked (`accel=off`) | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |
| `sheepstation_ndrv_probe` | `vm-on(guest-controlled, started)` | `87179` / `1797739790:20261220-050950.86907` | `LIVE` | `clean` | `SheepStation,Display`, `compat=2`, `caps=0x53534443 v1.0 features=0x00000007` | NDRV `kTaskLevel` (`exec_level=0, cmd=5, kind=4, hooks=8, host_reentry=0`), `draw_calls=3855`, `ops=[548,44,1488,67,175,1447,86,0]` | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |
| `control_standard` | `vm-off(hybrid, declined)` | `88370` / `1797739835:20261220-051035.88096` | `LIVE` | `clean` | `NewSheep Virtual Display`, `caps=absent (-2539)` | unhooked baseline | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |
| `appl_hook_standard` | `vm-off(hybrid, declined)` | `89633` / `1797739881:20261220-051120.89362` | `LIVE` | `clean` | `NewSheep Virtual Display`, `caps=absent (-2539)` | `APPL` `total=1574`, `window_total=1563` (`fill=935, copybits=500, mask_shapes=128`, `ops=[500,32,938,0,0,56,48,0]`) | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |
| `sheepstation_off` | `vm-off(hybrid, declined)` | `90696` / `1797739924:20261220-051203.90417` | `LIVE` | `clean` | `SheepStation,Display`, `compat=2`, `caps=0x53534443 v1.0 features=0x00000003` | unhooked (`accel=off`) | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |
| `sheepstation_ndrv_probe` | `vm-off(hybrid, declined)` | `92184` / `1797739967:20261220-051247.91916` | `LIVE` | `clean` | `SheepStation,Display`, `compat=2`, `caps=0x53534443 v1.0 features=0x00000007` | NDRV `kTaskLevel` (`exec_level=0, cmd=5, kind=4, hooks=8, host_reentry=0`), `draw_calls=3852`, `ops=[549,43,1487,67,175,1445,86,0]` | `0x73710cf86ad7dd16` / `0x73710cf86ad7dd16` |

## Standing Findings and Boundaries for Phase 2/3

1. **PowerOpen variadic caller-spill hazard around `InterfaceLib!NQDMisc` (`VERIFIED`):**
   - `InterfaceLib!NQDMisc` dispatches via Mixed Mode `CallOSTrapUniversalProc` (`$ABC3`), which spills variadic registers `r5..r10` into the caller's parameter area `32(r1)..52(r1)`. Any guest-PPC `DoDriverIO` caller invoking `NQDMisc` must push a dedicated outgoing stack frame (`>= 64` bytes; 80 bytes in `gen_video_ndrv.py`) so `DoDriverIO`'s saved `commandID` / `commandKind` slots are not clobbered.
2. **System-global lifetime of `NQDMisc(6, &hook)` and Phase 2/3 NDRV teardown contract (`VERIFIED`, standing Phase 2/3 requirement NB2):**
   - Installed `NQDMisc(6, &hook)` entries persist in QuickDraw's system-global dispatch table until overwritten or unregistered. `APPL` probes must allocate callback code/TVectors in the System Heap (`NewPtrSysClear` + `MakeDataExecutable`) and disarm before exit.
   - Wave 1's resident NDRV stub clears `ACTIVE=0` on `kCloseCommand`/`kFinalizeCommand`/`kSupersededCommand` (causing its relocated callbacks to fast-return `r3=0`), which is safe while the ROM/DT-backed PEF fragment remains mapped. Before shipping Phase 2/3 NDRV acceleration, driver teardown (`kFinalizeCommand` / `kSupersededCommand`) **must** either explicitly unregister/restore QuickDraw's `NQDMisc` hooks at `kTaskLevel` or route hooks through a resident System-Heap trampoline so CFM fragment unload or driver replacement can never jump into unmapped PEF code.
3. **Separate pre-Finder `VM off` observation on raw ATI-bearing clones (`VERIFIED` symptom, `SUSPECTED` audio-extension race):**
   - Consistent with [SHEEPRAZOR-OPENGL-SPIKE.md](SHEEPRAZOR-OPENGL-SPIKE.md), booting an unprepared `quake3-installed.dsk` clone (8 active `ATI *` extensions) on Standard Display (`NS_M18_DEV_ATI=0`) with `NS_M18_GUEST_VM_OFF=1` stalled before Finder at `68kPC(r24)=0x22000407` with `a4=0x61617564` (`'aaud'`, `Apple Audio Extension`) right after `[AUDIO-AWACS] skipping nift -20489 HLE patch` (retained in `/Users/Shared/macemu/dumps/20261220-w1-qd-dispatch/raw-fixture-preprep/`). Parking the unused `ATI *` extensions on a private base clone succeeded 8/8 on first attempt in both the `1644569e` matrix above and the earlier `fa0d937e` matrix, and [run_qd_dispatch_probe.py](../../SheepShaver/e2e/run_qd_dispatch_probe.py) explicitly logs and retains any pre-Finder `'aaud'` spin if host contention triggers it.

## Offline and Task Gate Receipts

Verified on the rebased `1644569e` tree (`macho-loaded-v1:48df927a1a650502d0ea20c6c0c9104eb4c71baad54bd2df5be2a0ebe9d07d7d`):

- `test_machine_profile` and `test_openfirmware_ci` (782 checks): `ALL PASS`
- `test_video_call_context`, `test_display_gate_consistency`, `test_graduated_gate_consistency`, `test_hle_guest_span` (54 tests): `OK`
- `gen_video_ndrv.py --check` (9,720 bytes / 11 CFM imports) and `env_inventory.py check-generated` (1,160 records): `PASS`
- `tools/gates.sh task-observer` (shared host lock): `PASS` (`14/14 gates`, `test-jit` `1487/1487 score=100`, `e2e-test` offline `5367 passed, 28 skipped`, host integration `34 passed`)