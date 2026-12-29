# RC4 `#279` Physical Mouse Checklist and Section 4 Triage Packet

> **Status:** Physical-mouse check (section 2) signed off for RC4 on `a687fb497`; the rest is a read-only triage memo (base `origin/main` `b0ce23680d734a5e27f7adbd9e7639ba275902fb`).
> **Scope:** [Issue #279](https://github.com/khawkins98/SheepStation/issues/279) Section 3 item 1 (prep), Section 3 item 3 verification, and Section 4 items 4.1-4.4. Zero emulator runtime code changes. Keep `#205`, `#228`, and `#270` closed.

---

## 1. Static `#272` settings verification (`VERIFIED`)

Checked read-only against `origin/main` (`b0ce23680d734a5e27f7adbd9e7639ba275902fb`):

| Layer | File and line | Observed default / contract |
|---|---|---|
| Engine prefs | [`prefs_items.cpp`](../../SheepShaver/src/prefs_items.cpp) lines 82, 183 | `usbmouse16bit` (`TYPE_BOOLEAN`), default `true` (16-bit relative axes in Report Protocol; `false` for 8-bit compatibility). |
| USB wiring | [`newworld_bus_wiring.cpp`](../../SheepShaver/src/Unix/newworld_bus_wiring.cpp) line 6245; [`usb_hid_mouse.h`](../../SheepShaver/src/include/usb_hid_mouse.h) line 161 | Calls `usb_hid_mouse_wide(PrefsFindBool("usbmouse16bit"))`; explicit `NS_USB_HID_16BIT=0` overrides to 8-bit at launch. |
| Rust supervisor | [`supervisor.rs`](../../SheepStation/src-tauri/src/supervisor.rs) lines 2362, 2446-2449 | Validates and replaces `mousebus` (`auto`/`usb`/`adb`) and `usbmouse16bit` (`true`/`false`). Unit-tested in `main_tests.rs` lines 5877-5896. |
| Settings UI | [`sections.ts`](../../SheepStation/src/settings/sections.ts) lines 1126-1131; [`mac-settings.ts`](../../SheepStation/src/settings-window/mac-settings.ts) line 545 | **Mac Settings -> Mouse & Keyboard -> USB Mouse Movement** defaults to **16-bit (standard)** with **8-bit (compatibility)** fallback. |
| User docs | [`SheepStation/README.md`](../../SheepStation/README.md) (`Mouse connection`); [`USB-OHCI.md`](../newworld-boot/USB-OHCI.md) lines 23, 37-42 | Documents 5-byte Report Protocol, 3-byte Boot Protocol, 10 ms polling, and snapshot width matching. |
| Release notes | [`docs/RELEASE-NOTES.md`](../RELEASE-NOTES.md) | Updated in this PR to document `#272` and the 8-bit compatibility toggle (gap closed). |

---

## 2. Manual physical mouse test checklist (1 page, maintainer)

> **Done for RC4:** the maintainer signed off on the shipped mouse path on 28 December 2026, from two
> physical-mouse sessions on `a687fb497` (Mac OS 9.2.2, `v02.28`, VM on, SheepStation Display,
> 16-bit axes, Quake III Demo): one seamless, one captured
> ([sign-off and evidence](https://github.com/khawkins98/SheepStation/issues/279#issuecomment-8151505275)).
> Finder was smooth. Quake III was clean in captured mode; in seamless mode its cursor re-centering
> spun the camera, which was judged a mode boundary and not a `#272` regression (follow-up `#288`).
> **Special -> Restart (row 5) was not rerun in that session**; the sign-off cites earlier, separate
> checks. Results were not recorded row by row, so the form below stays blank for reuse.

**Purpose:** Verify physical-mouse feel and correctness on the shipped `#272` path (16-bit relative HID axes at 10 ms polling) in a visible Mac OS 9.2.2 game before RC4 sign-off.

**Boundary:** The automated gesture RPC in `#269` is a separate deterministic harness result and does **not** certify physical mouse feel. Leave `#228` and `#270` closed regardless of findings here (open a new bug referencing `#279` if a regression reproduces).

### Test setup

- **Candidate binary / commit:** record exact `SheepStation.app` build or commit SHA: `_______________`
- **Arm:** Mac OS 9.2.2, `v02.28` ROM, Coherent Memory, **SheepStation Display**, VM: `On / Off`
- **Visible game:** `___________________________` (windowed or fullscreen: `_______________`)
- **Primary arm:** **Mouse Connection = Standard (automatic)**, **USB Mouse Movement = 16-bit (standard)** (`usbmouse16bit=true`, `NS_USB_HID_16BIT` unset). Confirm `[USB-HID] hid16=1` in log.
- **Physical device:** `___________________________` (wired / Bluetooth / trackpad, polling rate if known)
- **Control arm (only if a failure appears):** shut down Mac, switch **USB Mouse Movement** to **8-bit (compatibility)** (`usbmouse16bit=false`), confirm `[USB-HID] hid16=0`, and rerun the failing row. (Do not resume a snapshot saved with the opposite width.)

### Checklist (record Pass / Fail / Notes for each row)

| # | Scenario | Action | Check for | Result (`16-bit`) | Control (`8-bit`, if failed) |
|---|---|---|---|---|---|
| 1 | **Immediate move-click** | Sweep the physical mouse rapidly across the game window and click immediately on a target. Repeat 5x (short, medium, fast sweeps). | Cursor lands at target before click; click registers once at the final spot; no unintended drag or stale coordinate. | `[ ] Pass  [ ] Fail` | `[ ] Pass  [ ] Fail  [ ] N/A` |
| 2 | **Held drag** | Press and hold primary button, drag smoothly in a loop/line for 2 s, release at a known point. Repeat 3x with fast acceleration. | Drag tracks pointer without jumps; release stops drag immediately; no stuck mouse-down hold after release. | `[ ] Pass  [ ] Fail` | `[ ] Pass  [ ] Fail  [ ] N/A` |
| 3 | **Reversal** | Sweep rapidly left/right and up/down with crisp direction reversals during aiming/tracking. | No overshoot oscillation, dropped reversal, sign flip, or perceived lag spike relative to physical motion. | `[ ] Pass  [ ] Fail` | `[ ] Pass  [ ] Fail  [ ] N/A` |
| 4 | **Capture loss** | Hold movement or button, trigger capture release (`Ctrl-F5` or screen-edge release / Cmd-Tab), move outside window, re-enter and click to recapture. | Clean ungrab; no stuck button hold after loss or recapture; cursor coordinates match after recapture. | `[ ] Pass  [ ] Fail` | `[ ] Pass  [ ] Fail  [ ] N/A` |
| 5 | **Same-PID restart** | From Finder choose **Special -> Restart**; wait for Finder, re-enter the game, repeat rows 1 and 2 once. | USB mouse re-enumerates at 16-bit; no stuck holds, wrong coordinates, or degraded lag after restart. | `[ ] Pass  [ ] Fail` | `[ ] Pass  [ ] Fail  [ ] N/A` |

### Summary fields

- **Stuck holds observed?** `No / Yes (row #___)`
- **Incorrect coordinates observed?** `No / Yes (row #___)`
- **Perceived lag / feel note:** `_________________________________________________`
- **Operator / date:** `___________________________`
- **Outcome for `#279`:** `VERIFIED` / `REGRESSION (open issue)` / `UNMEASURED (deferred by maintainer)`

---

## 3. Section 4 read-only triage packet (4.1-4.4)

No runtime optimizations are implemented in this PR. Each item records verified evidence, explicit unknowns, a proposed follow-up issue summary, and reopening conditions.

| Item | Current verdict | Follow-up / disposition |
|---|---|---|
| **4.1** Small solid QuickDraw fills | `MEASURED_FUNCTIONAL_PARTIAL` (`n=2` completed steady-state Finder repeats on shared lease; `tiny` = `0`, `small` = `51.4%` of solid ops / `4.69%` of solid px) | Do not conflate with patterned-decline counts or `#275` 16-bit Speedometer signal. |
| **4.2** Graphics costs beyond `demo001` | `TRIAGED` (first consumer traced from source; `33.6%` share treated as unverified lead) | Separate profiling plans for subimage uploads and playable depth clears under `#147`. |
| **4.3** Next measured workload | `TRIAGED` (`#273` draft, `#274` open, `#275` open; `#234` build-mode caveat recorded) | Recommend **CINEBENCH 2003 (OpenGL HW-L)** as the one additional scene-level workload. |
| **4.4** Upstream review carryover | `TRIAGED` (82-commit `32Silicon` compare + `#30`/`#36` + inventory audit verified) | Independent Mac OS 9 verification required before adopting any `kelvSYC` expectation. |

### 4.1 Small solid QuickDraw fills

- **Verified data from [`QD-PATTERN-FILL-MEASUREMENT.md`](QD-PATTERN-FILL-MEASUREMENT.md) (lines 138-148, `QdPatternMeasure`):**
  - `solid_patcopy_tiny` (`7x7`, below 64-px floor): `1,372 us` (`ACCEL=off`) vs `2,252 us` (`ACCEL=on`), ratio `0.61x` (1.64x as long with acceleration enabled).
  - `solid_patcopy_small` (`16x16`, admitted): `1,396 us` (`ACCEL=off`) vs `3,102 us` (`ACCEL=on`), ratio `0.45x` (2.22x as long with acceleration enabled).
  - `solid_patcopy_medium` (`64x64`, admitted): `2,508 us` off vs `1,822 us` on (`1.38x` faster).
  - `solid_patcopy_large` (`256x192`, admitted): `5,645 us` off vs `1,136 us` on (`4.97x` faster).
- **Important separation (do not conflate):**
  - Steady-state Finder aggregate solid admissions reported in `QD-PATTERN-FILL-MEASUREMENT.md` are `332` ops / `2,331,259` px (`95.84%` of FillRect pixels).
  - The `484`/`485` patterned-decline count cited in `#279` concerns **non-solid patterned declines** (and cannot establish solid-fill prevalence).
  - The Speedometer 16-bit QuickDraw gap in `#275` (`210.7-212.3` in 4 RC4 runs vs `229.8` in 1 RC3 run, ~8%) is tracked separately pending an RC3 repeat.
- **Retained-artifact audit & shared-lease functional Finder measurement (`VERIFIED`, load-recorded / timing-unqualified):**
  - All 91 pre-existing entries under `/Users/Shared/macemu/dumps/` contained no retained `#257` `repeat_metrics[].pattern_delta` JSON or boot logs.
  - With coordinator approval (`#7`), ran **one** shared-lease functional Finder capture (`SheepShaver/tools/ns-boot-lock.sh shared -- python3 SheepShaver/e2e/run_qd_pattern_measure_922.py --suite finder --finder-repeats 3 --artifacts-dir /Users/Shared/macemu/dumps/2026-12-28-rc4-279-qd-finder-pattern-delta`), zero C++ edits (`gfxaccel.cpp` untouched; `solid_admitted`/`solid_declined` were already emitted by `pattern_snapshot`).
  - **Provenance & full verdict:** base `b0ce23680d734a5e27f7adbd9e7639ba275902fb` (`git_dirty=yes git_dirty_files=6` Markdown only), binary `sha256=f2c448467dbf17ffb660e03963ffc628d4ab85cb02b2c1e920aeabe68c7c5b2b`, arm `newworld-native-product-v0228` x `ROM v02.28` x `osVersion=0x0922` x `vm=on` (`guest-controlled`, `[XLATE] VM-SHADOW DECLINED`) x `SheepStation,Display accel=on`, `quake3-installed.dsk` clone, host `loadavg=39.35 29.50 22.37` (functional / timing-unqualified). Verdict: `top-level=INCOMPLETE_REPEAT3_TIMEOUT` (repeats 1 and 2 completed; repeat 3 timed out after `10.00s` waiting for `System Folder`), `shutdown=ABORTED_ON_REPEAT3_TIMEOUT`, `dserr=clean (AF0-LIVE value=0000 through t_ms=325974)`, `ss-fastpath.py=JIT-FASTPATH LIVE` (`564,012,551` probe hits on last `[HB]`, no exit receipt).
  - **Classified solid FillRects by size (`tiny < 64`, `small 64..1023`, `medium 1024..16383`, `large >= 16384`; exact conservation verified via `qd_pattern_measure.extract_phase_windows`):**

| Window | `solid_admitted` (`tiny / small / medium / large`) | `solid_admitted_px` (`tiny / small / medium / large`) | `solid_declined` (`tiny / small / medium / large`) | `solid_declined_px` (`tiny / small / medium / large`) | Patterned declines (separate) | `attempts_fillrect` check |
|---|---:|---:|---:|---:|---:|---:|
| Startup (`epoch 1`) | `0 / 132 / 33 / 5` (`170`) | `0 / 51,841 / 112,643 / 353,990` | `0 / 19 / 5 / 3` (`27`) | `0 / 7,274 / 29,690 / 336,546` | `177` (`80,780 px`) | `170+27+177 = 374` |
| Repeat 1 (`epoch 1->2`) | `0 / 190 / 142 / 28` (`360`) | `0 / 115,193 / 394,760 / 1,982,344` | `0 / 8 / 3 / 2` (`13`) | `0 / 2,958 / 21,606 / 141,596` | `303` (`101,310 px`) | `360+13+303 = 676` |
| Repeat 2 (`epoch 3->4`) | `0 / 166 / 142 / 25` (`333`) | `0 / 107,767 / 385,624 / 1,769,950` | `0 / 8 / 0 / 1` (`9`) | `0 / 2,958 / 0 / 70,798` | `303` (`101,310 px`) | `333+9+303 = 645` |
| **Sum (repeats 1+2, `n=2`)** | **`0 / 356 / 284 / 53` (`693`)** | **`0 / 222,960 / 780,384 / 3,752,294`** | **`0 / 16 / 3 / 3` (`22`)** | **`0 / 5,916 / 21,606 / 212,394`** | **`606` (`202,620 px`)** | **`693+22+606 = 1,321`** |
| Session exit snapshot | `0 / 625 / 433 / 78` (`1,136`) | `0 / 365,059 / 1,191,278 / 5,522,244` | `0 / 38 / 8 / 6` (`52`) | `0 / 14,698 / 51,296 / 548,940` | `883` (`312,492 px`) | `1,136+52+883 = 2,071` |

  - **Takeaway:** `tiny` (`< 64 px`) solid FillRects were **zero** across the entire Finder session (`fallbacks.small=0`). `small` (`64..1023 px`) solid admissions accounted for **`356 / 693` (`51.4%`) of steady-state solid ops** (`222,960 / 4,755,638 = 4.69%` of solid pixels; mean `626 px/op`, well above `16x16 = 256 px`). Because the bucket spans both `16x16` (regressed `2.22x` in `QdPatternMeasure`) and sizes near `64x64` (`1.38x` faster), a threshold decision should wait for fine-grained sub-bucket sizing or a target-app timing delta.
  - Note: session `fallbacks={inactive:0,mode:0,depth:2,transfer:39,shape:884,small:0,geometry:0,xlate:12,forced:0}` (53 non-shape declines across 2,071 FillRects + 243 BitBlts; 1 non-shape BitBlt decline plus 52 `solid_declined` FillRects). Repeat 1 cumulative patterned declines = `177 + 303 = 480` (separate from the `484`/`485` citation in `#279`).
- **Proposed follow-up issue:** `perf(qd2d): evaluate small solid FillRect early rejection vs threshold`. Isolate early guest-side rejection (avoiding the NativeOp round-trip below floor) separately from raising `kMinAccelPixels`.
- **REOPENING CONDITIONS:** Reopen for implementation only if sub-bucket profiling in steady-state Finder (or a real target app) shows `64..511 px` solid FillRects causing a measurable share of guest QuickDraw time or host work, **or** if `#275`'s Speedometer 16-bit repeat confirms a persistent regression attributable to small solid fills.

### 4.2 Graphics costs beyond `demo001` (under `#147`)

- **First consumer of completed window pixels (traced read-only from `origin/main`):**
  1. `present_window()` ([`opengl_spike.cpp`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp) lines 456-534) is invoked synchronously by `aglSwapBuffers` (line 1031) and front-buffer `glFlush`/`glFinish` (line 668).
  2. It calls `read_pixels()` -> `gl::ContextRead()` -> `rave_gpu::Finish()` ([`rave_gpu.cpp`](../../SheepShaver/src/opengl_spike/rave/rave_gpu.cpp) lines 366-386, 743-750), then writes XRGB directly into `Mac2HostAddr(window.base)` via `copy_xrgb()` (`opengl_spike.cpp` lines 440-448, 520-532) **before returning to guest PPC code**.
  3. **First possible consumer (guest):** Mac OS 9 and the guest application itself immediately on return from `aglSwapBuffers`/`glFlush`/`glFinish` (for example `GetCPixel`, `CopyBits`, overlapping QuickDraw window repaints, or direct reads of `window.base`).
  4. **First host presentation consumer:** The 60 Hz redraw loop (`video_refresh_window_static()` in [`video_sdl3.cpp`](../../SheepShaver/src/SDL/video_sdl3.cpp) lines 10089-10120) -> `update_display_static_bbox()` (lines 8701-8830), which polls `the_buffer` vs `the_buffer_copy` in 64x64 tiles via `memcmp` (no dirty-rect push from `opengl_spike.cpp`), copies changed tiles to `drv->s->pixels` when `s_native_bar0_staging` is enabled (`MachineNativeDisplayEnabled()`, lines 3678-3683), and unions `sdl_update_video_rect` for `present_sdl_video()` (lines 3185-3310, `SDL_LockTexture` or L5 `IOSurface` plus optional Seamless reveal baseline) and on-demand `sample_non_ati_console_frame_if_requested()` (lines 1423-1435).
- **Readback share status:** Treat the `33.6%` synchronous readback share cited in `#279` as a **lead, not a predicted gain** (that exact percentage was not found in this checkout's docs). Prior Wave 1B profiling ([`ISSUE-205-WAVES.md`](ISSUE-205-WAVES.md) lines 258-267) measured `swap_win` fence waits at `1,651.681 ms` / `1,088` swaps (`1,518.09 us/swap`, `18.6-19.7%` playback wall) and verified an inverted boolean in Homebrew SDL3 3.4.14 `_METAL_QueryFence`.
- **Separate profiling plan (dynamic subimage uploads):** `tex_sub_image()` ([`gl_context.cpp`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp) lines 735-755) calls `rave_gpu::TextureUpdateRect()` (`rave_gpu.cpp` lines 665-675) -> `upload_texture()` (lines 121-161), which creates and destroys a new `SDL_GPUTransferBuffer` per upload and calls `flush(t, NULL)` on every target referencing that texture. Measure upload count, byte volume, upload-triggered flushes, and `SDL_CreateGPUTransferBuffer`/`Submit` duration per frame in a scene with dynamic updates before proposing transfer-buffer pooling.
- **Separate profiling plan (playable depth clears):** `clear()` (`gl_context.cpp` lines 1590-1635) calls `rave_gpu::Clear()` (`rave_gpu.cpp` lines 718-731), flushing queued `t->batches` on whole-target depth clears. Instrument mid-frame depth-only pass splits separately from upload and capacity flushes on playable scenes (extending the synthetic count in [`32SILICON-STUDY.md`](32SILICON-STUDY.md) lines 56-75) before changing render passes.
- **Proposed follow-up issue:** `perf(opengl): profile readback consumers, dynamic uploads, and depth clears under #147`.
- **REOPENING CONDITIONS:** (a) Async presentation: reopen only after specifying guest-coherence handling (for `GetCPixel`/`CopyBits`/overlapping QuickDraw windows) and proving non-inverted fence readiness on the pinned SDL3 version. (b) Upload pooling: reopen only if `upload_texture` + upload-forced flushes exceed 5% of frame time on a real game/app scene. (c) Render-pass depth-clear batching: reopen only if mid-frame depth-only splits occur >= 1/frame in real gameplay and a masked-rect pass beats pass splitting on GPU+wall time with identical pixels.

### 4.3 Next measured workload

- **Live PR/issue snapshot (2026-12-28):**
  - `#273` (`fix: harden app, MCP and engine ahead of RC4`): **OPEN (`draft=true`)**.
  - `#274` (`docs(bench): publish the RC4 benchmark sweep`): **OPEN (ready for review; waits for `#273`)**.
  - `#275` (`RC4 benchmark follow-ups`): **OPEN** (iMovie 2.0.1 on the deprecated ATI Rage 128 Pro no longer hangs since `#273`, and its preview pane is drawn since `#297`; still tracks Speedometer 16-bit ~8% gap vs RC3, and default-display timed sweep).
- **`#234` attribution caveat (`VERIFIED`):** `#234` (`b0f0d84c3`) gated three release-hot CPU observers behind `#if NS_ENABLE_DIAGNOSTICS` and inlined dispatch checks. A **release-vs-diagnostics** comparison cannot isolate `#234` because it confounds `#234` with other `NS_ENABLE_DIAGNOSTICS=0` differences. If attribution matters, compare parent and treatment commits in the **same build mode** under `ns-host-lease exclusive`.
- **Recommended single additional workload:** **CINEBENCH 2003 (OpenGL HW-L)** (already registered/staged as `ClassicBench.cdr`, avoiding duplication of `#274`/`#275` sweeps). Unlike Quake III `demo001`, it exercises fixed-function lighting, matrix round-trips, and four currently unhandled GL selectors (`glHint` 132, `glLightf` 154, `glLineStipple` 158, `glPolygonStipple` 239; [`SHEEPSTATION-DISPLAY-W2-OPENGL.md`](SHEEPSTATION-DISPLAY-W2-OPENGL.md) section 6).
- **Concrete measurement plan:**
  1. **PEF imports:** inspect imported `OpenGLLibrary`/`AGL`/`InterfaceLib` symbols from the app binary locally (do not commit proprietary binary dumps).
  2. **Observed calls:** capture call counts and unhandled selectors via `NS_OPENGL_SPIKE_STARTUP_TRACE=1` on a functional run (keep tracing off for timing).
  3. **Advertised capabilities:** record `GL_VENDOR`, `GL_RENDERER`, `GL_VERSION`, `GL_EXTENSIONS` (CVA on/off), and AGL pixel-format attributes.
  4. **Selected route:** verify `[ARCHITECTURE]`, `[VM-STATE]`, `[SYSV] osVersion=0x0922`, `SheepStation Display`, and `[OPENGL-SPIKE] swaps=... rejected=...`.
  5. **Time by scene:** break down startup/load, 3D room/city flyover (202 swaps observed in Wave 2), score screen, and quit under matched build mode; compare against Apple GL only on visual correctness/errors, not FPS.
- **Proposed follow-up issue:** `bench(opengl): capture CINEBENCH 2003 HW-L scene profile and unhandled selectors`.
- **REOPENING CONDITIONS:** Reopen to run a new `#234` A/B only if exact `#234` attribution is requested for release notes; reopen for a different additional workload (such as a drawing app for 4.1 or Photoshop/Myth II) once `#275` closes its default-display sweep and iMovie disposition.

### 4.4 Upstream review carryover

- **Preserved 82-commit `32Silicon` comparison (`VERIFIED` via `gh api`, 2026-12-28):**
  - Compare URL: [`c32c949ccf...b817253966`](https://github.com/JacksonDam/32Silicon/compare/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29...b81725396610461268901016dd42e6f2dd554e08)
  - Metadata: `ahead_by=82`, `behind_by=0`, `files_changed=268`, repo root SPDX `MIT`.
  - Commit authors in range: `Jackson Dam` (61), `Scott Lampert` (14), `Kelvin Chung` (6), `Sushan Shrestha` (1).
- **`kelvSYC` (Kelvin Chung) test ideas (Classic-specific; independent Mac OS 9 verification required):**
  - [`32Silicon#30`](https://github.com/JacksonDam/32Silicon/pull/30) (fixes `#29`, head `69aa564129795816d61fe80c85e740d48c3191de`, merge `1ee5b75ae10d8e82f0d9517c7e8fed7a97f4df05`): *handle an event once when its handler runs a modal loop* (`WaitNextEvent` dequeues before dispatching; re-inserts only if unhandled and excluded by caller mask). Classic test idea: fire an event whose handler enters a nested modal `WaitNextEvent` loop and assert single delivery.
  - [`32Silicon#36`](https://github.com/JacksonDam/32Silicon/pull/36) (fixes `#35`, head `2f97006bbc94887d5cfae09ace3560f82732c2a4`, merge `e2be16cde9ed7b18a12f09c353f2ea97b1926c84`): *give a control click the details of its mouse down* (button, click count, and chord propagated to `kEventControlClick` created from a mouse event, not `kEventControlHit`). Classic test idea: verify button, click count, and modifier propagation on CarbonLib/Classic control-click dispatch on Mac OS 9.2.2 (`v02.28`).
  - Note: 32Silicon targets Carbon/Mach-O semantics; verify expected Classic Mac OS 9 behavior independently before turning either into a failing assertion.
- **Inventory audit of [`emulator-inventory-2026-12-26.tsv`](emulator-inventory-2026-12-26.tsv) (`634` rows: `549 metadata`, `81 selected`, `4 unresolved`):**
  - **Unresolved entries (all 4 verified HTTP 404 via `gh api`, 2026-12-28):** `emendelson/macemu`, `Link4Electronics/macemu`, `Lockl00p/macemu-WiiU`, `mabam/macemu`.
  - **Sampled active feature branches (verified via `gh api`, 2026-12-28; verify file-level headers before any code reuse):**

| Repository | TSV tip / root SPDX | Active branches sampled (`sha`) | Contributors / licence scope notes |
|---|---|---|---|
| `alollini/ShapeShiftShaver` | `608e906b37` / `-` (`6` branches) | `main` (`8e1f646f71`), `ci` (`714473a9a4`), `dist` (`3eef280e96`), `emset-button` (`2a3012e4de`), `ports` (`8dc5e0ea49`), `r71` (`4623200654`) | Alexandre Lollini; `BasiliskII/src/adb.cpp` header is `GPL-2.0-or-later` (Christian Bauer). Motion-draining commit `230fbe6871` remains research only. |
| `asvitkine/macemu` | `4bbeb591eb` / `-` (`39` branches, `3` open) | `extfs-macos9-fixes` (`b5205563aa`), `address_translation` (`b8b08df6b1`), `cleanz_it` (`1f5465ad77`), `cleanup_headers` (`3b1868ae56`) | Alexei Svitkine; `BasiliskII/src/adb.cpp` header is `GPL-2.0-or-later` (Christian Bauer). Motion-draining commit `4f23f94e8f` remains research only. |
| `ibraud/SheepRazor` | `ef60a89cb1` / `GPL-2.0` (`13` branches) | `main` (`2ed102d633`), `altivec-interp-speed` (`e1be2b5579`), `release-0.2.2` (`781c360681`) | Isaac Braud; `GPL-2.0-or-later` headers. Hosted GL ported from `v0.2.2` (`781c360681`). |
| `pappadf/granny-smith` | `3244fed397` / `MIT` (`19` branches, `9` open) | `bench-data` (`3bc829c030`), plus active feature branches (`claude/*`) | Check per-file licence headers before reuse. |
| `JacksonDam/32Silicon` | `c32c949ccf` / `MIT` (`1` branch; `+82` commits to `b817253966`) | `main` (`b817253966` per `#279` compare) | Jackson Dam, Scott Lampert, Kelvin Chung (`kelvSYC`), Sushan Shrestha; verify SDK/vendor terms per file. |

- **Proposed follow-up issue:** `research: post-RC4 upstream review (32Silicon 82-commit delta + Classic event tests)`.
- **REOPENING CONDITIONS:** Reopen if any unresolved repository reappears online, if a tracked project merges a fix for an open SheepStation bug, or when adding Classic event/control-click cases to the API compatibility suite (with independent Mac OS 9.2.2 hardware/guest verification).
