# SheepStation Display Wave 3: Integrated End-to-End Qualification

**Date:** 2026-12-20
**Branch:** `khawkins98/w3-qualification` (fast-forwarded to `khawkins98/graphics` at `1439d0e0`)
**Profile:** `newworld-native-product-v0228` (Mac OS 9.2.2 + `ROM v02.28`, Coherent Memory, Apple silicon macOS arm64, SDL3)
**Harness:** [`SheepShaver/e2e/run_sheepstation_w3_qualification.py`](../../SheepShaver/e2e/run_sheepstation_w3_qualification.py)
**Retained Evidence Root:** `/Users/Shared/macemu/dumps/w3-qualification-20261220/` ([`w3_qualification_summary.json`](/Users/Shared/macemu/dumps/w3-qualification-20261220/w3_qualification_summary.json))

Related Wave 1 and Wave 2 design and evidence documents:
- [`docs/dev/SHEEPSTATION-DISPLAY-PLAN.md`](SHEEPSTATION-DISPLAY-PLAN.md)
- [`docs/dev/SHEEPSTATION-DISPLAY-W1-DISPATCH.md`](SHEEPSTATION-DISPLAY-W1-DISPATCH.md)
- [`docs/dev/SHEEPSTATION-DISPLAY-W1-BASELINE.md`](SHEEPSTATION-DISPLAY-W1-BASELINE.md)
- [`docs/dev/SHEEPSTATION-DISPLAY-W2-MODES.md`](SHEEPSTATION-DISPLAY-W2-MODES.md)
- [`docs/dev/SHEEPSTATION-DISPLAY-W2-2D.md`](SHEEPSTATION-DISPLAY-W2-2D.md)
- [`docs/dev/SHEEPSTATION-DISPLAY-W2-OPENGL.md`](SHEEPSTATION-DISPLAY-W2-OPENGL.md)

---

## 1. Executive Summary and Cross-Phase Falsification Progression (`VERIFIED`)

Wave 3 qualifies one integrated `SheepShaver` binary with Phases 1 (adapter selection, Open Firmware identity, and saved-session metadata), 2 (mode catalogue and transactional SDL3 reopen recovery), 3 (bounded 32-bit QuickDraw 2D acceleration with `guest_xlate.h` page validation and resident `SheepMem` NB2 lifecycle hooks), and 4 (Hosted OpenGL on SheepStation Display with mode-generation invalidation and `Restore Apple OpenGL`) compiled together.

Before reaching the final **27/27 PASS** run on `1439d0e0`, live execution of [`run_sheepstation_w3_qualification.py`](../../SheepShaver/e2e/run_sheepstation_w3_qualification.py) caught two real cross-phase defects that unit tests had missed, serving as live in-band negative controls for the qualification harness:

| Candidate Commit | `SheepShaver` `binary_build_id` | `SheepShaver` `sha256` | Qualification Outcome (`VERIFIED`) | Retained Evidence Directory |
| :--- | :--- | :--- | :--- | :--- |
| `75ccd13a` | `macho-loaded-v1:f26b8c547ef0aa196286efe8bb966c1875f4fa65cfa552e51902161ea1f0a248` | `c60321b8ec4f36f3867a60e7ea5283add59f2ff11b4bd685c4afdc0dd3bf674e` | Passed Scenarios 1, 2, 3, and Scenario 4 refusals; **FALSIFIED** Scenario 4 `NS_SHEEPSTATION_DISPLAY_ACCEL=on` snapshot resume (`wrapper_pid=95803`, `emu_pid=96068`, `rundir=/tmp/ss-slots/slot0/runs/20261220-143415.95803`): `gfxaccel.cpp` built its resident `SheepMem` 2D trampoline (`0x50510000`) lazily inside `NQDOnNativeDriverIO`, so restored `ram.bin` carried `NQDMisc(6)` TVectors pointing into zeroed `SheepMem` (`[ILLEGAL-OPCODE] hit #1 pc=00000008 lr=3f87b130`, `[UI-AUTH] AF0-LIVE t_ms=429 from=0000 to=0002` `dsAddressErr`). | `retained_pre_cfed2145_75ccd13a/` |
| `cfed2145` | `macho-loaded-v1:af9d348c4c1c76a9b6427c92655fef800f95879a00a2f77542e461c9fc347458` | `d445eaca77182d79a6f2d3b2ce42d00c8c20ff8f6a9ba47b828e4debab9b5eec` | Moved `NQDInitResidentBridge()` into `ThunksInit()` and wired `NQDOnSnapshotRestore()`; **FALSIFIED** on first live boot (`wrapper_pid=98824`, `emu_pid=99105`, `rundir=/tmp/ss-slots/slot0/runs/20261220-144224.98824`): `ThunksInit()` runs in `InitAll()` before `init_emul_ppc()` constructs `ppc_cpu`, so `FlushCodeCache()` dereferenced `nullptr` at `0x430` (`[SIGSEGV] fault at 0x430 with NO CPU object yet`). | `retained_cfed2145_startup_sigsegv/` |
| **`1439d0e0` (Qualified)** | **`macho-loaded-v1:7321469f767ad4e7780406e4b312a1a046ee97b5fb67e565b29b6634cdb71fc2`** | **`64bba595ff950bd6173ade74eb19505c53fa96feba10133e5100d5496788dd8b`** | Guarded `FlushCodeCache()` via `NsCpuRef cpu; if (!cpu) return;` (`sheepshaver_glue.cpp:15589-15599`); **27/27 PASS** across Scenarios 1, 2, 3, 4, 5, and 6 on one locked binary, zero leaked wrappers, and unchanged canonical fixture digests. | `/Users/Shared/macemu/dumps/w3-qualification-20261220/` |

### Locked Guest Probe and Disc Artifacts (`probes-manifest.json`, `VERIFIED`)

| Artifact | Path | `sha256` |
| :--- | :--- | :--- |
| `ModeQualProbe.bin` | `SheepShaver/build/mode-qual-probe/ModeQualProbe.bin` | `39ef4733919f7ef847c4cf8fa0e31100fa28fc1775f8d23f9194eb92c0aea967` |
| `QdAccelProbe.bin` | `SheepShaver/build/qd-accel-probe/QdAccelProbe.bin` | `cae5484ae8b53ddac865d5b211913ffef4f20c35ea4a804861fa8b80fe018ed9` |
| `DisplayNodeProbe.bin` | `SheepShaver/build/guest-testbench/DisplayNodeProbe.bin` | `afb53c776c9f47151efea9916009ea0ef07293bec92daa78d6ab0ead2ce251e4` |
| `OpenGLTexturedProbe.bin` | `SheepShaver/build/guest-testbench/OpenGLTexturedProbe.bin` | `1308de868be7c21da28270fbe7f939a485759f3e85306c8a872bd714455a5bd3` |
| `Hosted OpenGL Setup.iso` | `SheepShaver/build/hosted-opengl-setup/Hosted OpenGL Setup.iso` | `66581a6b029606d3acc130962fdcb3cbde2c01683683bf6f30965b0adf230b77` |
| `OpenGLStockProbe.bin` | `/Users/Shared/macemu/dumps/w3-qualification-20261220/helper_probes/bin/OpenGLStockProbe.bin` | `5d8dcbe19d072855c9bc3decf8438f73e9e4a1242b1a8a4b95cf80a715cf4f67` |

---

## 2. Scenario 1: Clean `iso-922` Install and ISO-Free First Boot to Finder (`VERIFIED`)

Both `NS_SHEEPSTATION_DISPLAY_ACCEL=on` and `NS_SHEEPSTATION_DISPLAY_ACCEL=off` arms ran a full clean optical boot from `[iso-922]` (`macos-922-uni.iso`) on `newworld-native-product-v0228` with `NS_SHEEPSTATION_DISPLAY=1` and native NVRAM (`silicon-sheep --nvram-exec --create`), installed Mac OS 9.2.2 onto a fresh 2 GiB preformatted HFS+ target disk, powered down via authentic Cuda `POWERDOWN`, and then booted the freshly installed 9.2.2 target disk ISO-free (`--nvram-exec --device`) to Finder, dismissed `Mac OS Setup Assistant`, and ran `QdAccelProbe` (`800x600x32`).

| Leg (`1439d0e0` Binary) | Arm (`ROM x VM x Boot Medium`) | `boot_sig` | `exact_lease_identity()` (`wrapper_pid` / `emu_pid` / `start_token`) | `ss-fastpath.py` / `DSErrCode [$AF0]` | In-Band Witness and `[SHEEPSTATION-QD2D]` Summary (`VERIFIED`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `s1_install_boot_on` | `ROM v02.28 x VM off (iso-922 CD) x iso-922 -> 2 GiB HFS+ target (accel=on)` | `6f93f3c9cffa` | `27173` / `27433` / `1797776043:20261220-151403.27173` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 70 samples) | `osVersion=0x0922`; OF `SheepStation,Display features=0x0000001b accel=on`; full Mac OS 9.2.2 install completed in `52.57s` copy phase, APM `blessed!=0`; `completed={total:1472,fillrect:973,bitblt:499}`, `7,144,138` px, `draw_fallbacks=0`, `invalid_requests=0`; Cuda `POWERDOWN` (`EXIT=0`). |
| `s1_target_boot_on` | `ROM v02.28 x VM on (guest-controlled, started) x freshly installed 9.2.2 ATA disk (accel=on)` | `3f809c080abb` | `27852` / `28110` / `1797776159:20261220-151558.27852` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 70 samples) | ISO-free first boot defaulted to `vmStarted=True` (`#3451`); `Mac OS Setup Assistant` quit cleanly; `QdAccelProbe` `NameRegistryLib` `PASS DISPLAY_CAPS expect=sheepstation_on`, `PIXEL_DIGEST rgb24=0xd999066ab988a4e6 raw32=0x8277479055a4708a`, `ODD_STRIDE_DIGEST 0x00115ab6ec8c0d95`, `OFFSCREEN_BIG32_DIGEST 0x6c8b67e819f16473`, `GUARD_RING_16PX bad=0`, `NEG_CONTROL PASS`; `completed={total:730,fillrect:583,bitblt:147}`, `invalid_requests=0`; Cuda `POWERDOWN` (`EXIT=0`). |
| `s1_install_boot_off` | `ROM v02.28 x VM off (iso-922 CD) x iso-922 -> 2 GiB HFS+ target (accel=off)` | `9d374774c0d1` | `28710` / `28970` / `1797776209:20261220-151648.28710` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 70 samples) | `osVersion=0x0922`; OF `SheepStation,Display features=0x00000003 accel=off`; full Mac OS 9.2.2 install completed in `54.87s` copy phase, APM `blessed!=0`; `arms=0, attempts=0, completed=0`; Cuda `POWERDOWN` (`EXIT=0`). |
| `s1_target_boot_off` | `ROM v02.28 x VM on (guest-controlled, started) x freshly installed 9.2.2 ATA disk (accel=off)` | `56f04ea95c83` | `29355` / `29615` / `1797776326:20261220-151846.29355` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 70 samples) | ISO-free first boot (`vmStarted=True`), `Mac OS Setup Assistant` quit cleanly; `QdAccelProbe` `PASS DISPLAY_CAPS expect=sheepstation_off`, bit-exact `PIXEL_DIGEST` / `ODD_STRIDE_DIGEST` / `OFFSCREEN_BIG32_DIGEST` matching `accel=on` and Standard Display oracle, `arms=0, completed=0`; Cuda `POWERDOWN` (`EXIT=0`). |

*Retained earlier observation (`VERIFIED` symptom, `SUSPECTED` `#3245`-class sub-installer obituary race under concurrent host load):* on `75ccd13a`, while sibling `qd140-*` slots were running concurrently on the host, the first `s1_install_off` attempt completed all three `Apple Software Restore` passes and parked in `Mac OS Install`'s post-ASR `_WaitNextEvent` (`68kPC=0x00088142`), retained at `retained_pre_cfed2145_75ccd13a/s1_iso922_install/accel_off/retained_stall_attempt1/`. Subsequent runs on both `75ccd13a` and `1439d0e0` passed 4/4 on attempt 1.

---

## 3. Scenario 2: Live Resolution/Depth Change and Injected Reopen Failure Recovery with 2D Accel Active (`VERIFIED`)

With `NS_SHEEPSTATION_DISPLAY=1`, `NS_SHEEPSTATION_DISPLAY_ACCEL=on`, `NS_VIDEO_MODE_LIST=full`, and `NS_DYNAMIC_RESIZE=1`, Scenario 2 drove `ModeQualProbe` through live resolution and depth changes plus `NS_VIDEO_REOPEN_FAIL_TEST` single-failure (`1280x800:once`, under both VM on and VM off-guest) and double-failure (`1440x900:twice -> safe_fallback 640x480x32`, VM on) recovery, then quit `ModeQualProbe` and executed `QdAccelProbe` at `1024x768x32` in the same session.

| Leg (`1439d0e0` Binary) | Arm (`ROM x VM x Boot Medium`) | `boot_sig` | `exact_lease_identity()` (`wrapper_pid` / `emu_pid` / `start_token`) | `modeGeneration` Sequence | In-Band Recovery, `DSErrCode [$AF0]`, and `[SHEEPSTATION-QD2D]` Receipt (`VERIFIED`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `s2_reopen_once_vmon` | `ROM v02.28 x VM on (guest-controlled, started) x private quake3-installed.dsk clone` | `6adcaa7d0702` | `31122` / `31383` / `1797776430:20261220-152030.31122` | `4 -> 7 -> 10 (8b) -> 13 (16b) -> 16 (32b) -> 20 (reopen fail) -> 23 (1280x800 retry) -> 26 (1024x768)` | `NS_VIDEO_REOPEN_FAIL_TEST=1280x800:once` returned `controlErr (-17)` without `exit()`, logged `[VIDEO-REOPEN-RECOVERY] reopen failed for target=1280x800(id=0x8b,depth=0x85); recovered=prior active=1024x768(id=0x85,depth=0x85,stride=4096)`, passed 4-corner pointer hit checks at `1024x768` and `1280x800`, declined non-32-bit draws cleanly (`fallbacks.depth=118`), and passed bit-exact post-recovery `QdAccelProbe` (`completed={total:1157,fillrect:996,bitblt:161}`, `draw_fallbacks=0`, `invalid_requests=0`, `[$AF0]=clean`, `LIVE`, Cuda `POWERDOWN` `EXIT=0`). |
| `s2_reopen_once_vmoff` | `ROM v02.28 x VM off (guest-controlled, saved Memory Off) x private quake3-installed.dsk clone` | `3cd9e7327eaf` | `32399` / `32662` / `1797776529:20261220-152209.32399` | `4 -> 7 -> 10 (8b) -> 13 (16b) -> 16 (32b) -> 20 (reopen fail) -> 23 (1280x800 retry) -> 26 (1024x768)` | `vmStarted=False`; `1280x800:once` recovered to `1024x768x32` (`stride=4096`) without `exit()`, 1280x800 retry succeeded with verified 4-corner hit targets, non-32-bit draws declined (`fallbacks.depth=116`), and post-recovery `QdAccelProbe` matched all bit-exact digests (`completed={total:1105,fillrect:953,bitblt:152}`, `draw_fallbacks=0`, `invalid_requests=0`, `[$AF0]=clean`, `LIVE`, Cuda `POWERDOWN` `EXIT=0`). |
| `s2_reopen_double_fallback_vmon` | `ROM v02.28 x VM on (guest-controlled, started) x private quake3-installed.dsk clone` | `b61c5d2ede13` | `33682` / `33945` / `1797776632:20261220-152351.33682` | `4 -> 7 (1024x768) -> 15 (double reopen fail -> 640x480 safe_fallback)` | `NS_VIDEO_REOPEN_FAIL_TEST=1440x900:twice` returned `controlErr (-17)` without `exit()`, logged `[VIDEO-REOPEN-RECOVERY] reopen failed for target=1440x900(id=0x8c,depth=0x85); recovered=safe_fallback active=640x480(id=0x81,depth=0x85,stride=2560)`, verified 4-corner pointer hits after fallback, returned to `1024x768x32`, and passed bit-exact `QdAccelProbe` (`completed={total:984,fillrect:832,bitblt:152}`, `draw_fallbacks=0`, `invalid_requests=0`, `[$AF0]=clean`, `LIVE`, Cuda `POWERDOWN` `EXIT=0`). |

*Harness and fixture notes (`VERIFIED`, retained under `retained_pre_cfed2145_75ccd13a/s2_mode_reopen_accel/`):*
1. On fresh `--create` native NVRAM after switching `800x600 -> 1024x768`, Mac OS 9 Display Manager can leave the floating Control Strip expanded at `y=389..412`, overlapping 3 bottom guard-ring rows (`y=389..391`) of `QdAccelProbe`'s `(48, 52)..(560, 392)` window (`retained_reopen_once_vmon_control_strip_overlap/`). Clicking the Control Strip's left collapse box `(7, y_top + 11)` collapses it to its `13 px` left-edge tab (`x=0..12`), outside `x>=48`.
2. When `vm-off-seed.dsk` is prepared via `Memory` Control Panel under legacy OFCI NVRAM (`native_nvram="off"`, `prepare_symmetric_vm_off_seed`), booting that seed under `--nvram-exec --create` (blank native NVRAM) hits the pre-Finder `Apple Audio Extension` (`'aaud'`, `r24=0x22000407, a4=0x61617564`) spin (`retained_reopen_once_vmoff_aaud_attempt1/`), whereas symmetric `native_nvram="off"` + `NS_RTC_EPOCH=3879871200` (matching `run_qd_accel_suite.py` and `run_sheepstation_hosted_opengl.py`) passed on attempt 1 across both Scenarios 2 and 3.

---

## 4. Scenario 3: Authentic Finder `Special -> Restart` (Same `emu_pid`) and Cuda `POWERDOWN` (`VERIFIED`)

With `NS_SHEEPSTATION_DISPLAY=1` and `NS_SHEEPSTATION_DISPLAY_ACCEL=on`, Scenario 3 ran `QdAccelProbe` in Generation 1 (`800x600x32`), triggered authentic Finder `Special -> Restart` (`[CUDA] authentic guest RESET acknowledged`), verified identical `emu_pid` and `start_token` across restart into Generation 2 Finder `[READY]`, verified resident `SheepMem` disarm (`reason=same_pid_restart`) and Generation-2 re-arm, ran `QdAccelProbe` again in Generation 2, and executed authentic Cuda `POWERDOWN`.

| Leg (`1439d0e0` Binary) | Arm (`ROM x VM x Boot Medium`) | `boot_sig` | `exact_lease_identity()` (`wrapper_pid` / `emu_pid` / `start_token`) | `modeGeneration` (`Gen-1 -> Gen-2`) | `DSErrCode [$AF0]` and `[SHEEPSTATION-QD2D]` Lifecycle Receipt (`VERIFIED`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `s3_restart_vmon` | `ROM v02.28 x VM on (guest-controlled, started) x private quake3-installed.dsk clone` | `9b743da6e5f2` | `34878` / `35136` / `1797776713:20261220-152513.34878` | `1 -> 3` | Same `emu_pid=35136` preserved across restart; `[$AF0]` `0000->ffff->0000->ffff->0000->ffff->0000` (`clean`, 72 samples); `generation=2 arms=2 disarms=1(guest=0) restarts=1`, `completed={total:1363,fillrect:1128,bitblt:235}`, `7,967,025` px, `draw_fallbacks=0`, `invalid_requests=0`; Gen-1 and Gen-2 `QdAccelProbe` bit-exact; `LIVE`; Cuda `POWERDOWN` (`EXIT=0`). |
| `s3_restart_vmoff` | `ROM v02.28 x VM off (guest-controlled, saved Memory Off) x private quake3-installed.dsk clone` | `a372f3f410c8` | `36464` / `36726` / `1797776808:20261220-152648.36464` | `1 -> 3` | Same `emu_pid=36726` preserved across restart (`vmStarted=False`); `[$AF0]` `0000->ffff->0000->ffff->0000->ffff->0000` (`clean`, 72 samples); `generation=2 arms=2 disarms=1(guest=0) restarts=1`, `completed={total:1307,fillrect:1085,bitblt:222}`, `7,565,223` px, `draw_fallbacks=0`, `invalid_requests=0`; Gen-1 and Gen-2 `QdAccelProbe` bit-exact; `LIVE`; Cuda `POWERDOWN` (`EXIT=0`). |

---

## 5. Scenario 4: Saved-Session Create/Resume and Non-Destructive Refusals (`VERIFIED`)

Scenario 4 exercised all 11 saved-session sub-legs on `1439d0e0` using `RPC_METHOD_SAVE_SNAPSHOT` (`65`), `RPC_METHOD_GET_SNAPSHOT_STATUS` (`66`), and `--restore-snapshot`:

1. **Live Snapshot Captures (`01`, `02`, `10`):**
   - `01_capture_sheepstation` (`ACCEL=on`, `wrapper_pid=2207`, `emu_pid=2475`, `token=1797774472:20261220-144752.2207`, `boot_sig=89e89b1d20ce`): saved `bundle-sheepstation` (`snapshot_digest=96eaf173acf2cdbdc6112553ec1fea2aed9285b042846135c99854457c544f95`, `manifest.json` `sha256=8342feaec7bcaeb99123bd5e3934a5b48427c428fd01d22790b0e44426c8a3b3`, `graphics_adapter="sheepstation"`, `graphics_capability_version=1`, `completed=257`, `[$AF0]=clean`, Cuda `POWERDOWN` `EXIT=0`). Retained intact at `/Users/Shared/macemu/dumps/w3-qualification-20261220/s4_snapshot_lifecycle/bundle-sheepstation/`.
   - `02_capture_default` (`Standard Display`, `wrapper_pid=2964`, `emu_pid=3231`, `token=1797774494:20261220-144814.2964`, `boot_sig=fb060d151a88`): saved `bundle-default` (`snapshot_digest=45787f2ac112249db411d99ce6b0eb3f54ee14b1f7ead587130043fe98487646`, `manifest.json` `sha256=ec9fb7c5fa8383f5c55d023e1fb3adda1b8e3c13350d491df07c995dc97241c0`, legacy-compatible v1 manifest omitting `graphics_adapter`, `[$AF0]=clean`, Cuda `POWERDOWN` `EXIT=0`).
   - `10_capture_sheepstation_accel_off` (`ACCEL=off` stock-OpenGL product default, `wrapper_pid=10722`, `emu_pid=10985`, `token=1797774826:20261220-145346.10722`, `boot_sig=a3bd22619c10`): saved `bundle-sheepstation-accel-off` (`snapshot_digest=ea0dab2c596819539fadee76fd62105e41432f1f7c9d5a05ddefd6ae7e89de6f`, `graphics_adapter="sheepstation"`, `graphics_capability_version=1`, `arms=0, completed=0`, `[$AF0]=clean`, Cuda `POWERDOWN` `EXIT=0`).

2. **Non-Destructive Save and Restore Refusals (`03`..`07`, `VERIFIED`):**

| Leg (`1439d0e0` Binary) | Operation and Mismatch Condition | Exit / Reply | Exact Refusal Reason | Snapshot Bundle Integrity Check (`VERIFIED`) |
| :--- | :--- | :--- | :--- | :--- |
| `03_refuse_save_hosted_opengl` | Live `RPC_METHOD_SAVE_SNAPSHOT` with `NS_SHEEPSTATION_DISPLAY=1`, `ACCEL=on`, `NS_OPENGL_SPIKE=1` (`emu_pid=3721`, `token=1797774517:20261220-144837.3457`) | `ok=false`, guest continued cleanly to Cuda `POWERDOWN` (`EXIT=0`, `[$AF0]=clean`) | `[SNAPSHOT-SAVE] status=refused reason=Hosted OpenGL is enabled. Turn it off before saving a session.` | Output bundle directory was not created. |
| `04_refuse_resume_hosted_opengl` | `--restore-snapshot bundle-sheepstation` with `NS_SHEEPSTATION_DISPLAY=1` and `NS_OPENGL_SPIKE=1` | `rc=2` | `[SNAPSHOT-RESTORE] status=refused reason=Hosted OpenGL is enabled. Turn it off before restoring a session.` | All 8 files in `bundle-sheepstation` preserved byte-for-byte (`manifest.json` `sha256=8342feae...`). |
| `05_refuse_cross_sheepstation_to_default` | `--restore-snapshot bundle-sheepstation` with `NS_SHEEPSTATION_DISPLAY=0` (`default`) | `rc=2` | `[SNAPSHOT-RESTORE] status=refused reason=graphics_adapter mismatch: snapshot='sheepstation' runtime='default'` | All 8 files in `bundle-sheepstation` preserved byte-for-byte (`manifest.json` `sha256=8342feae...`). |
| `06_refuse_cross_sheepstation_to_rage128` | `--restore-snapshot bundle-sheepstation` with `NS_M18_DEV_ATI=1` (`rage128`) | `rc=2` | `[SNAPSHOT-RESTORE] status=refused reason=graphics_adapter mismatch: snapshot='sheepstation' runtime='rage128'` | All 8 files in `bundle-sheepstation` preserved byte-for-byte (`manifest.json` `sha256=8342feae...`). |
| `07_refuse_cross_default_to_sheepstation` | `--restore-snapshot bundle-default` with `NS_SHEEPSTATION_DISPLAY=1` (`sheepstation`) | `rc=2` | `[SNAPSHOT-RESTORE] status=refused reason=graphics_adapter mismatch: legacy snapshot without graphics_adapter cannot be restored on 'sheepstation'` | All 8 files in `bundle-default` preserved byte-for-byte (`manifest.json` `sha256=ec9fb7c5...`). |

3. **Live Same-Adapter Resumes Across `ACCEL=on -> ACCEL=on`, `ACCEL=on -> ACCEL=off`, and `ACCEL=off -> ACCEL=off` (`08`, `09`, `11`, `VERIFIED`):**

| Leg (`1439d0e0` Binary) | Source Snapshot -> Resume Config | `exact_lease_identity()` (`wrapper_pid` / `emu_pid` / `start_token`) | Restore Time / `DSErrCode [$AF0]` / `ss-fastpath.py` | Post-Restore QuickDraw, Visual, and Shutdown Witness (`VERIFIED`) |
| :--- | :--- | :--- | :--- | :--- |
| `08_resume_sheepstation_accel_on` | `bundle-sheepstation` (`ACCEL=on`, after surviving all 3 restore refusals) -> resumed with `NS_SHEEPSTATION_DISPLAY=1`, `ACCEL=on` | `8591` / `8852` / `1797774707:20261220-145147.8591` | `ms=3374` / `clean` (`0000`, 68 samples) / `LIVE` | Zero illegal-opcode hits (`generic=0`); opened/rendered/closed `Quake 3 Demo` and `System Folder:Control Panels` (`800x600` PNGs verified non-blank); `arms=1, draw_fallbacks=0, invalid_requests=0, resident_inactive=1064`; `bundle-sheepstation` unchanged; Cuda `POWERDOWN` (`EXIT=0`). |
| `09_resume_sheepstation_accel_off` | `bundle-sheepstation` (`ACCEL=on` with `NQDMisc(6)` registered) -> resumed with `NS_SHEEPSTATION_DISPLAY=1`, `ACCEL=off` | `9662` / `9925` / `1797774766:20261220-145246.9662` | `ms=3384` / `clean` (`0000`, 68 samples) / `LIVE` | Proves deterministic `ThunksInit()` resident `SheepMem` fast-decline leaf (`0x50510000`, `active=0`): `arms=0, completed=0, invalid_requests=0, resident_inactive=1064`, zero illegal-opcode hits (`generic=0`), crisp `Quake 3 Demo` and `Control Panels` rendering, `bundle-sheepstation` unchanged, Cuda `POWERDOWN` (`EXIT=0`). |
| `11_resume_sheepstation_default_accel_off` | `bundle-sheepstation-accel-off` (`ACCEL=off` product default) -> resumed with `NS_SHEEPSTATION_DISPLAY=1`, `ACCEL=off` | `11218` / `11484` / `1797774849:20261220-145409.11218` | `ms=3434` / `clean` (`0000`, 68 samples) / `LIVE` | Stock Apple OpenGL + unregistered `NQDMisc(6)` (`arms=0, completed=0, resident_inactive=0, invalid_requests=0`), crisp `Quake 3 Demo` and `Control Panels` rendering, bundle unchanged, Cuda `POWERDOWN` (`EXIT=0`). |

*Wave 4 post-Step-7 reconciliation (`VERIFIED`):* `VideoLoadNdrvSnapshotState()` (Step 5) now calls `NQDOnSnapshotRestore(0u)` to disarm safely before RAM mapping, and `ss_snapshot_complete_restore_on_cpu_thread()` invokes `VideoReconcileNdrvSnapshotAfterRamRestore()` (`NQDOnSnapshotRestore(video_import_table)`) immediately after Step 7 (`s1_restore_alias()` / `emu_lowmem.bin` restore) so `video_import_table` reads the restored `probe_active` flag accurately. Re-running Scenario 4 legs `01`, `08`, `09`, `10`, and `11` on `w4-promote` (`binary_build_id=macho-loaded-v1:4de8c8915a438099ea3c87553f5eaf379453962baf887b4c91fee41d89c835cf`, `sha256=1c0e185c332a13331afb101d4939eb18155c2273ada51ae77d577d9ef9b8a5fe`, artifacts `/Users/Shared/macemu/dumps/w4-promotion-20261220/s4_snapshot_lifecycle/`):

| Leg (Wave 4 Binary) | Source Snapshot -> Resume Config | `exact_lease_identity()` (`wrapper_pid` / `emu_pid` / `start_token`) | Restore Time / `DSErrCode [$AF0]` / `ss-fastpath.py` | Post-Restore QuickDraw Path and Witness (`VERIFIED`) |
| :--- | :--- | :--- | :--- | :--- |
| `01_capture_sheepstation` | Fresh `quake3-installed.dsk` clone (`ACCEL=on`) -> `bundle-sheepstation` | `71112` / `71409` / `1797783257` (`20261220-171417.71112`) | capture / `clean` (`0000->ffff->0000`, 29 samples) / `LIVE` | `arms=1`, `completed={total:257,fillrect:229,bitblt:28}`, `pixels=1,091,701`, `draw_fallbacks=0`, `invalid_requests=0`, Cuda `POWERDOWN` (`EXIT=0`). |
| `08_resume_sheepstation_accel_on` | `bundle-sheepstation` (`ACCEL=on`) -> resumed with `NS_SHEEPSTATION_DISPLAY=1`, `ACCEL=on` | `72295` / `72666` / `1797783284` (`20261220-171444.72295`) | `ms=4514` / `clean` (`0000`, 68 samples) / `LIVE` | **`host_accelerated`**: `arms=1`, `attempts={total:1081,fillrect:998,bitblt:83}`, `admitted={total:382,fillrect:300,bitblt:82}`, `completed={total:382,fillrect:300,bitblt:82}`, `pixels=2,573,365`, `draw_fallbacks=0`, `invalid_requests=0`, `resident_inactive=0`, non-blank `800x600` PNGs, bundle unchanged, Cuda `POWERDOWN` (`EXIT=0`). |
| `09_resume_sheepstation_accel_off` | `bundle-sheepstation` (`ACCEL=on`) -> resumed with `NS_SHEEPSTATION_DISPLAY=1`, `ACCEL=off` | `75148` / `75426` / `1797783353` (`20261220-171552.75148`) | `ms=4256` / `clean` (`0000`, 68 samples) / `LIVE` | **`resident_fast_decline_stock_qd`**: `arms=0`, `completed=0`, `resident_inactive=1084`, `invalid_requests=0`, non-blank `800x600` PNGs, bundle unchanged, Cuda `POWERDOWN` (`EXIT=0`). |
| `10_capture_sheepstation_accel_off` | Fresh `quake3-installed.dsk` clone (`ACCEL=off`) -> `bundle-sheepstation-accel-off` | `76863` / `77138` / `1797783415` (`20261220-171655.76863`) | capture / `clean` (`0000->ffff->0000`, 26 samples) / `LIVE` | `arms=0`, `completed=0`, `resident_inactive=0`, `invalid_requests=0`, Cuda `POWERDOWN` (`EXIT=0`). |
| `11_resume_sheepstation_default_accel_off` | `bundle-sheepstation-accel-off` (`ACCEL=off`) -> resumed with `NS_SHEEPSTATION_DISPLAY=1`, `ACCEL=off` | `77554` / `77825` / `1797783438` (`20261220-171718.77554`) | `ms=3877` / `clean` (`0000`, 68 samples) / `LIVE` | **`stock_qd_unregistered`**: `arms=0`, `completed=0`, `resident_inactive=0`, `invalid_requests=0`, non-blank `800x600` PNGs, bundle unchanged, Cuda `POWERDOWN` (`EXIT=0`). |

*Superseded Wave 3 note (`1439d0e0`):* prior to Wave 4's post-Step-7 reconciliation, `08_resume_sheepstation_accel_on` read `probe_active=0` at Step 5 and routed all `1,064` post-restore QuickDraw calls safely through the resident `SheepMem` fast-decline leaf (`state.active=0`) with zero pixel loss. Wave 4 supersedes that ordering limitation while preserving the safe fast-decline path for `ACCEL=on -> ACCEL=off`.

---

## 6. Scenario 5: Hosted OpenGL, `Restore Apple OpenGL`, Adapter Rollback, Geometry, and `r100` Retention (`VERIFIED`)

Scenario 5 executed one continuous 6-boot lifecycle across a single persistent APFS CoW clone of `quake3-installed.dsk` (with all 8 stock ATI extensions intact on disk), followed by live `silicon-sheep --acceptance` CLI and unit/integration witnesses:

| Leg (`1439d0e0` Binary) | Step and Adapter Configuration | `boot_sig` | `exact_lease_identity()` (`wrapper_pid` / `emu_pid` / `start_token`) | `ss-fastpath.py` / `DSErrCode [$AF0]` | In-Band Positive Control and Regression Witness (`VERIFIED`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `01_install_hosted_opengl` | `SheepStation Display` (`ACCEL=on`, `NS_OPENGL_SPIKE=0`) + runtime ATAPI insert of `Hosted OpenGL Setup.iso` -> `Install Hosted OpenGL` | `c36e378bb244` | `15607` / `15870` / `1797775209:20261220-150009.15607` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 70 samples) | Modal dialog confirmed `"Hosted OpenGL has been prepared."`; `completed={total:396,fillrect:327,bitblt:69}`, `invalid_requests=0`; Cuda `POWERDOWN` (`EXIT=0`). |
| `02_run_hosted_opengl_accel_on` | `SheepStation Display` with **both** `NS_SHEEPSTATION_DISPLAY_ACCEL=on` and `NS_OPENGL_SPIKE=1` -> `OpenGLTexturedProbe` | `220848fcb950` | `16444` / `16707` / `1797775253:20261220-150053.16444` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 69 samples) | `OpenGLTexturedProbe` passed all 3D texture/depth/subimage/scissor/alpha/matrix/GLU checks (`entry-word=5058fcf8`, `HOST_SUMMARY swaps=6, rejected=0`) while 2D QuickDraw simultaneously completed `291` ops (`251` FillRect, `40` BitBlt, `1,511,633` px, `invalid_requests=0`); Cuda `POWERDOWN` (`EXIT=0`). |
| `03_restore_apple_opengl` | `SheepStation Display` (`ACCEL=on`, `NS_OPENGL_SPIKE=0`) + `Hosted OpenGL Setup.iso` -> `Restore Apple OpenGL` | `cec77d1ccfbb` | `17126` / `17388` / `1797775293:20261220-150133.17126` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 70 samples) | Modal dialog confirmed `"Apple OpenGL is active on disk."`; `completed={total:336,fillrect:278,bitblt:58}`, `invalid_requests=0`; Cuda `POWERDOWN` (`EXIT=0`). |
| `04_rollback_standard_display` | Cold-boot rollback of that disk to **Standard Display** (`NS_SHEEPSTATION_DISPLAY=0`, `ACCEL=off`, `NS_OPENGL_SPIKE=0`) -> `OpenGLStockProbe` | `2d8259f9d543` | `17892` / `18151` / `1797775336:20261220-150216.17892` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 70 samples) | Zero `[SHEEPSTATION-*]` lines; `opengl_stock.txt` verified `entry-word=00000000`, `display-model=NewSheep Virtual Display`, `shared-library=1`, and stock Apple software renderer `renderer=00020200 accelerated=0`; Cuda `POWERDOWN` (`EXIT=0`). |
| `05_rollback_ati_video_gate` | Cold-boot rollback of that disk to **ATI Rage 128 Pro** via [`run_ati_video.py`](../../SheepShaver/e2e/run_ati_video.py) (`newworld-ati-cursor-v0228`, `--native-nvram on`) | `run_ati_video.py` (`rundir=/tmp/ss-slots/slot0/runs/20261220-150254.18607`) | Wrapper `18607` (`native-nvram` device `c402668d5589d90f7201561bda488a69`) | `LIVE` / `PASS` | `PM4 launches=6712`, `GART fail=0`, `malformed=0`, `SDL cursor span x[7..629] y[7..470]` across `787` distinct positions, `pointer coverage x=100% y=100%`, native NVRAM bank 0 generation `3` verified (`PASS`). |
| `06_rollback_ati_powerdown` | Cold-boot rollback of that disk on product profile `newworld-native-product-v0228` with **ATI Rage 128 Pro** (`NS_M18_DEV_ATI=1`) at `1024x768` + Cuda `POWERDOWN` | `d9494a31d39f` | `20225` / `20486` / `1797775676:20261220-150756.20225` | `LIVE` / `clean` (`0000->ffff->0000->ffff->0000`, 29 samples) | PCI `1002:5046` / `ATY,Rage128Ps` active in Finder desktop (`1024x768`), zero `[SHEEPSTATION-*]` output, `[$AF0]=clean`, authentic Cuda `POWERDOWN` (`EXIT=0`). |
| `07_launcher_geometry_and_r100` | Production `silicon-sheep --acceptance` CLI round-trip + Rust/Vitest/C++ adapter, geometry, snapshot, and `r100` suites | Offline CLI + unit/integration | `silicon-sheep` release binary + Cargo/Vitest/clang++/unittest | `PASS` | `--acceptance create` (`win/1280/800`) -> `default` -> `sheepstation` (resized to `win/1024/768`) -> `rage128` -> `default` (restored `win/1280/800`) -> `sheepstation` (restored `win/1024/768`) -> `r100` (`r100_graphics=true, ati_graphics=false, adapter="r100"`) -> `default` (restored `win/1280/800`); 10 targeted Cargo tests, 4 Vitest suites, 4 C++ machine test binaries (`test_machine_profile`, `test_vm_snapshot`, `test_nqd_geometry`, `test_display_modes`), and 12 `test_video_mode_policy.py` tests all `PASS`. |

---

## 7. Scenario 6: Clean Host Census and Canonical Fixture Integrity (`VERIFIED`)

1. **Bound-Lease Cleanup and Slot Census (`./SheepShaver/tools/ss-reap.sh --list`, `VERIFIED`):**
   - Every boot leg in [`run_sheepstation_w3_qualification.py`](../../SheepShaver/e2e/run_sheepstation_w3_qualification.py) binds its exact `wrapper_pid`, `emu_pid`, `rundir`, and `start_token` from `/tmp/ss-slots/slot<N>/lease` and reaps only its own bound PIDs on abnormal exit.
   - Post-suite `./SheepShaver/tools/ss-reap.sh --list` ([`ss-reap-list-after.txt`](/Users/Shared/macemu/dumps/w3-qualification-20261220/ss-reap-list-after.txt)) confirmed **zero** active, running, or orphaned `ss-slot-boot.sh` wrappers or `SheepShaver` processes from `w3-qualification` (`orphans: []`, `(none)` unleased live emulator processes, `(none)` live `ss-visual-capture.py` wrappers).

2. **Canonical `quake3-installed.dsk` Fixture SHA-256 Verification ([`fixtures-before.json`](/Users/Shared/macemu/dumps/w3-qualification-20261220/fixtures-before.json) and [`fixtures-after.json`](/Users/Shared/macemu/dumps/w3-qualification-20261220/fixtures-after.json), `VERIFIED`):**

| Canonical Fixture Path | Size (Bytes) | `mtime_ns` | `sha256` Before and After Suite (`VERIFIED`) |
| :--- | :--- | :--- | :--- |
| `/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk` | `7794071040` | `1797628621784963602` | `3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f` |
| `/Users/Shared/macemu/workloads/quake3-demo/archive-2026-12-18/quake3-installed.dsk` | `7794071040` | `1797628621784963602` | `3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f` |

---

## 8. Reproduction Commands

```sh
# Syntax and claim-reference checks:
python3 -m py_compile SheepShaver/e2e/run_sheepstation_w3_qualification.py
python3 tools/check_claim_references.py

# Full Wave 3 integrated qualification suite under shared host-boot admission:
./SheepShaver/tools/ns-host-lease shared --purpose "w3-qualification" -- \
  env NS_BOOT_ADMITTED=shared ./SheepShaver/e2e/.venv/bin/python -u \
  SheepShaver/e2e/run_sheepstation_w3_qualification.py --scenarios all
```

## Stage-specific pixel checks (#326)

The [roundup S3 failure](FINDER-ROUNDUP.md#w3-s3-after-restart) compared two
different drawing sequences. W2 ended after Suite 8. Commit `7b0f77839`
added Suites 9 and 10 before the final 32-bit digest. The later depth change
in #313 happens after that digest.

On 29 December 2026 both probes were built in Release mode with the
[documented Retro68 image](../../SheepShaver/tools/qd-accel-probe/README.md).
The Standard Display runs used engine `97fbcbd6b64c` from `f2e77b6c1`,
Mac OS 9.2.2, ROM v02.28, guest VM on, private `quake3-installed.dsk`
clones, 800 by 600 and native console input. The stopped journals from
`74e3d8574` (probe SHA-256 prefix `b2943452321b`) and `f2e77b6c1`
(`08a1a54188cf`) matched on all eight shared stage lines, including zero
bad guard pixels. The old guest completed its handshake. The modern
parser rejected that old run for missing later stages as expected.

| Stage | RGB24 | Raw32 |
| --- | --- | --- |
| 8, geometry and W2 final | `0xd999066ab988a4e6` | `0x8277479055a4708a` |
| 9, threshold | `0x826374cba378bd82` | `0x80d5b79a094fa3b6` |
| 10, colored XOR and current final | `0x9779774f7ed5c71e` | `0xfbfe4e67020b8b72` |

The W3 check keeps the W2 reference at geometry and independently
checks the two added stages and final digest against Standard Display.
One-bit mutations in either channel at every checkpoint fail.
Accelerated S3 run `20261229-143539.56555` on the same configuration
passed both launches across Restart, the stopped journal check and the
bit-exact assertions. Host load excludes performance claims.
