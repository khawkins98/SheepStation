# VNC Caller Inventory and Retirement Plan (`#156` A Step 1)

This inventory records every caller in `SheepShaver/e2e/run_*.py`, `SheepShaver/e2e/vde_guest_ui.py`, `SheepShaver/e2e/config/*.template`, `SheepShaver/e2e/sse2e/*.py`, `SheepShaver/mk/e2e.mk`, `SheepShaver/Makefile`, `SheepShaver/e2e/requirements.txt`, `SheepShaver/tools/diagnostics/ss-rage128ps-game-census.py` (invoked by `e2e.mk` game targets), `SheepShaver/tools/tests/test-vde-guest-recovery.sh`, and `.github/workflows/*.yml` that selects VNC (`vnc`, `attach_vnc`, `console_transport`, `vncdotool`, VNC ports/prefs) or relies on VNC-only operations.

Each entry is assigned one of two dispositions:
- **SHM migration**: migrate from VNC/`Vnc` to the owner-bound C2.0 RPC + SHM `RpcConsole` (`GuestSession.attach_console()` / `UiDriver`) in the named Wave 4 step.
- **explicit retirement**: retire the VNC-only dependency, wrapper, or RFB-specific path (either because it tests an RFB/QEMU wire protocol directly, is a retired legacy/one-off script, or is superseded when `--without-vnc` becomes the automated default).

Since this inventory was written, these finished files were deleted: `run_uidump_smoke.py`,
`run_layout_fidelity.py` (with its `make` target and `sse2e/qemu_key_client.py`),
`run_pointer_transport.py`, `run_input_at_failure.py`, `run_carbonlib_install.py` and
`run_fc_discover.py`. Their rows below are kept as the record; the code is at
[88e7e884a](https://github.com/khawkins98/SheepStation/tree/88e7e884a/SheepShaver/e2e).

## 1. Summary by Wave 4 Migration Phase

| Phase | Scope | Key Entries |
|---|---|---|
| **Wave 1 (`#156` A Step 1-2)** | Inventory + close shared `RpcConsole` / `GuestSession` / `UiDriver` transport gaps; default stays `"vnc"` | `sse2e/console_frame.py`, `sse2e/session.py`, `sse2e/driver.py`, `VNC-RETIREMENT-INVENTORY.md` |
| **Wave 4 (`#156` A Step 3a)** | Representative runners first, with matched VNC-vs-SHM live controls | `run_quake3_demo.py`, `run_sheepstation_hosted_opengl.py` |
| **Wave 4 (`#156` A Step 3b)** | Pinned `attach_vnc()` / `console_transport="vnc"` display, QuickDraw, networking, and qualification runners | `run_display_baseline.py`, `run_display_mode_matrix.py`, `run_host_opengl_pixel.py`, `run_qd_accel_suite.py`, `run_qd_dispatch_probe.py`, `run_net_vde_922.py`, `run_sheepstation_w3_qualification.py` |
| **Wave 4 (`#156` A Step 3c)** | Remaining active 9.2.2 runners using direct `Vnc(...)`, `vncport`, or `app_runner.py` | `run_apps_922.py`, `run_appleworks_smoke.py`, `run_photoshop_smoke.py`, `run_native_atapi_install.py`, `run_siliconsheep_*.py`, `run_newworld_*.py`, `sse2e/*`, `ss-rage128ps-game-census.py` |
| **Wave 4 (`#156` A Step 4)** | Flip `resolve_console_transport()` default to `"shm"`, qualify `--without-vnc`, and retire `vncdotool` / `libvncserver-dev` / `Vnc` test dependencies | `sse2e/session.py`, `sse2e/vnc.py`, `sse2e/ports.py` (VNC pool), `e2e/requirements.txt`, `.github/workflows/{tool-tests,drift-gates}.yml`, `SheepShaver/mk/e2e.mk`, `SheepShaver/Makefile` |

---

## 2. Top-Level E2E Runners (`SheepShaver/e2e/run_*.py` & `vde_guest_ui.py`)

Scanned all 75 `run_*.py` files; 59 matched VNC/console symbols (`16` runners have zero VNC/console references and already require no VNC migration), plus standalone helper `SheepShaver/e2e/vde_guest_ui.py`.

### 2.1 Pinned `console_transport="vnc"` / `attach_vnc()` Runners (9)

| Runner | Current VNC Mechanism | Disposition | Target Step / Notes |
|---|---|---|---|
| `SheepShaver/e2e/run_quake3_demo.py` | `console_transport="vnc"`, `guest.attach_vnc()`, `vnc.capture_region`, `vnc.key`/`type_text`/`capture` | **SHM migration** | Wave 4 Step 3a (representative port #1; run matched VNC-vs-SHM live control) |
| `SheepShaver/e2e/run_sheepstation_hosted_opengl.py` | `console_transport="vnc"`, `guest.attach_vnc()`, `vnc.capture_region`, `vnc.click`/`capture` | **SHM migration** | Wave 4 Step 3a (representative port #2; run matched VNC-vs-SHM live control) |
| `SheepShaver/e2e/run_host_opengl_pixel.py` | `console_transport="vnc"`, `guest.attach_vnc()` passed to `UiDriver` | **SHM migration** | Wave 4 Step 3b (switch to `guest.attach_console()` / `console_transport` default) |
| `SheepShaver/e2e/run_display_baseline.py` | `attach_vnc()`, `vnc.capture`, `vnc.capture_region`, `vnc.held_drag` | **SHM migration** | Wave 4 Step 3b (`UiDriver.capture_region` / `guest.attach_console()`) |
| `SheepShaver/e2e/run_display_mode_matrix.py` | `attach_vnc()`, `driver.vnc._client.captureScreen(..., incremental=False)`, `set_guest_geometry`, `move`/`click` | **SHM migration** | Wave 4 Step 3b (replace direct `_client.captureScreen` with `console.capture_joined` / `wait_for_frame_resize`) |
| `SheepShaver/e2e/run_qd_accel_suite.py` | `console_transport="vnc"`, `guest.attach_vnc()`, `vnc.capture` | **SHM migration** | Wave 4 Step 3b (`guest.attach_console()` + `console.capture_joined` / `capture`) |
| `SheepShaver/e2e/run_qd_dispatch_probe.py` | `console_transport="vnc"`, `guest.attach_vnc()` | **SHM migration** | Wave 4 Step 3b (`guest.attach_console()`) |
| `SheepShaver/e2e/run_net_vde_922.py` | `guest.attach_vnc()`, `vnc.capture`, `vnc.key`, `vnc.menu_select` via `hilite` | **SHM migration** | Wave 4 Step 3b (`guest.attach_console()`) |
| `SheepShaver/e2e/run_sheepstation_w3_qualification.py` | Direct `Vnc(port=...)` + `console_transport="vnc"` + `guest.attach_vnc()` | **SHM migration** | Wave 4 Step 3b (unify on `guest.attach_console()` / `RpcConsole`) |

### 2.2 Active Mac OS 9.2.2 Lifecycle, App, and Qualification Runners (27)

| Runner | Current VNC Mechanism | Disposition | Target Step / Notes |
|---|---|---|---|
| `SheepShaver/e2e/run_newworld.py` | Already selects `shm` for `--without-vnc`; falls back to `Vnc(port=...)` when `console_transport == "vnc"` | **SHM migration** | Wave 4 Step 4 (flip default to `"shm"`, retire `Vnc` fallback path) |
| `SheepShaver/e2e/run_newworld_workload.py` | `SlotRunner.vnc_port()`, `Vnc(port=port)`, `UiDriver(..., vnc=vnc)` | **SHM migration** | Wave 4 Step 3c (attach `RpcConsole` via `GuestSession` / `SlotRunner` RPC) |
| `SheepShaver/e2e/run_apps_922.py` | `SlotRunner.vnc_port()`, `Vnc(port=port)`, `UiDriver(..., vnc=vnc)` | **SHM migration** | Wave 4 Step 3c (switch to `RpcConsole` / `GuestSession.attach_console()`) |
| `SheepShaver/e2e/run_appleworks_smoke.py` | `SlotRunner.vnc_port()`, `Vnc(port=port)`, `UiDriver(..., vnc=vnc)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_photoshop_smoke.py` | `SlotRunner.vnc_port()`, `Vnc(port=port)`, `_private_discard_gesture` touching `vnc._client` | **SHM migration** | Wave 4 Step 3c (also decomposed into `sse2e` stage modules under `#98 5C`; remove `vnc._client` access) |
| `SheepShaver/e2e/run_native_atapi_install.py` | Uses `RpcConsole` for `--packaged` and `Vnc(port=...)` for direct slot runs | **SHM migration** | Wave 4 Step 3c (use `RpcConsole` for both packaged and slot runs; prune 9.2.1/VNC scaffolding) |
| `SheepShaver/e2e/run_net_fetch_922.py` | `SlotRunner.vnc_port()`, `Vnc(port=port)`, `UiDriver(..., vnc=vnc)`, `type_url` VNC keysym comment | **SHM migration** | Wave 4 Step 3c (`RpcConsole.type_text` handles US shifted punctuation directly) |
| `SheepShaver/e2e/run_sheepssl_922.py` | `SlotRunner.vnc_port()`, `Vnc(port=port)`, `UiDriver(..., vnc=vnc)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_newworld_922_coexistence.py` | `_wait_vnc_port(boot_log)`, `Vnc(port=...)` | **SHM migration** | Wave 4 Step 3c (use `RpcClient` + `RpcConsole` via `[RPC] C2.0 server listening`) |
| `SheepShaver/e2e/run_newworld_audio.py` | `runner.vnc_port()`, `Vnc(port=port)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_newworld_persistence.py` | `Vnc(port=...)`, `ports.vnc_port` / `prefs` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_newworld_restart.py` | `Vnc(port=...)`, `uidump.sync_guest_geometry`, `hilite` | **SHM migration** | Wave 4 Step 3c (pair with `GuestSession.await_same_pid_restart()` + `reconnect_console()`) |
| `SheepShaver/e2e/run_newworld_virtual_memory.py` | `Vnc(port=...)`, `siliconsheep` / `SlotRunner` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_hilite_persistence.py` | Imports `Vnc` / `sse2e.vnc`; passes `vnc_port` lambda to `hilite` | **SHM migration** | Wave 4 Step 3c (switch `hilite` transport callback to `RpcConsole`) |
| `SheepShaver/e2e/run_printer_922.py` | `wait_for_port(runner.vnc_port())`, `LeaseBoundClient(runner, Vnc(port=...))` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_powerbook_battery_check.py` | `Vnc(port=...)`, `vnc.capture` for Control Strip inspection | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_installed_target_check.py` | `vnc_port(boot_log)`, `GuardedVnc(Vnc(port=...), guard)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_software_stage.py` | `Vnc(port=...)`, `vncport` prefs | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_ati_pixel_witness.py` | `LeaseBoundClient(guard, Vnc(port=port))` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_ati_video.py` | `guard.action(lambda: vnc_mod.Vnc(port=port))` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_isa_conformance.py` | `LeaseBoundClient(guard, Vnc(port=port))` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_cinebench_ab.py` | `vnc_port_from_prefs`, `Vnc(port=vnc_port)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_siliconsheep_exchange_disk.py` | Mixed `RpcConsole` + `Vnc(port=...)` / `isolate_vnc_port` | **SHM migration** | Wave 4 Step 3c (drop `Vnc` / `isolate_vnc_port`, use `RpcConsole` exclusively) |
| `SheepShaver/e2e/run_siliconsheep_install.py` | Mixed `RpcConsole` + `Vnc(port=...)` on non-packaged target legs | **SHM migration** | Wave 4 Step 3c (use `RpcConsole` on all legs) |
| `SheepShaver/e2e/run_siliconsheep_optical.py` | `vnc_port`, `isolate_vnc_port`, `Vnc(port=port)` | **SHM migration** | Wave 4 Step 3c (use `RpcConsole` + `NS_CONSOLE_OWNER_PID`) |
| `SheepShaver/e2e/run_siliconsheep_shared_folder.py` | Unused `from sse2e.vnc import Vnc` type annotation only (`Vnc()` not called) | **SHM migration** | Wave 4 Step 3c (remove `Vnc` import/annotation) |
| `SheepShaver/e2e/run_webview_variation.py` | `declared_vnc_port` forwarding & `vncdotool` reactor hard-exit comment | **SHM migration** | Wave 4 Step 3c (remove VNC port plumbing and reactor-exit workaround) |

### 2.3 Legacy, OldWorld, Diagnostic, Setup, and QEMU Runners (23) + Standalone Helpers

| Runner | Current VNC Mechanism | Disposition | Target Step / Notes |
|---|---|---|---|
| `SheepShaver/e2e/run_golden_path.py` | Comments only mentioning `vncdotool` / VNC | **explicit retirement** | Wave 4 Step 4 (remove stale VNC comments; packaged golden path uses SDL3/WebDriver/RPC) |
| `SheepShaver/e2e/run_nvram.py` | Comment only noting SDL3 Console over RPC/SHM replaces VNC | **explicit retirement** | Already SHM/RPC; no VNC dependency |
| `SheepShaver/e2e/run_appleworks_install.py` | `Vnc(port=...)` setup driver for `NS_E2E_APPLEWORKS_DISK` | **SHM migration** | Wave 4 Step 3c (or retire if AppleWorks disk setup is manual-only) |
| `SheepShaver/e2e/run_benchmark.py` | `ports.vnc_port(5950)` + `vncport` prefs (OldWorld Speedometer) | **SHM migration** | Wave 4 Step 3c (optional SHM attach for capture/exit, or retire with OldWorld) |
| `SheepShaver/e2e/run_newworld_benchmark.py` | `Vnc(port=...)` (NewWorld Speedometer) | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_smoke.py` | `ports.vnc_port(5950)` + `vncport` prefs (OldWorld 8.6 smoke) | **SHM migration** | Wave 4 Step 3c (switch `scenario.run_lifecycle` optional screenshot to `RpcConsole` / drop `vncport`) |
| `SheepShaver/e2e/run_workload.py` | `ports.vnc_port(5950)` + `vncport` prefs (OldWorld 8.6 workload) | **SHM migration** | Wave 4 Step 3c (switch `scenario.run_workload` to `RpcConsole`) |
| `SheepShaver/e2e/run_uidump_smoke.py` | `ports.vnc_port(5950)` + `vncport` prefs | **SHM migration** | Wave 4 Step 3c (drop `vncport` requirement; snapshot-only) |
| `SheepShaver/e2e/run_finder_open_smoke.py` | `ports.vnc_port(5951)`, `Vnc(port=...)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_uidump_live_speedometer.py` | `ports.vnc_port(5952)`, `Vnc(port=...)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_uidump_live_shutdown.py` | `ports.vnc_port(5954)`, `Vnc(port=...)` | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_uidump_live_items.py` | `vnc` parameter (`key`, `capture`, `uidump.click_item`) | **SHM migration** | Wave 4 Step 3c |
| `SheepShaver/e2e/run_pram_roundtrip.py` | `ports.vnc_port(5953)`, `vncport=VNCPORT` | **SHM migration** | Wave 4 Step 3c (drop `vncport`; uses `scenario`) |
| `SheepShaver/e2e/run_hle_disk.py` | Optional desktop capture via `Vnc(port=int(port_text))` | **SHM migration** | Wave 4 Step 3c (optional desktop capture via `RpcConsole`) |
| `SheepShaver/e2e/run_modifier_fidelity.py` | `ports.vnc_port(5952)`, `Vnc(port=...)`, `key_down`/`key_up` | **SHM migration** | Wave 4 Step 3c (`RpcConsole.key_down`/`key_up` preserves `lshift`/`rshift` `0x38`/`0x7B`) |
| `SheepShaver/e2e/run_guest_layout_fidelity.py` | Formerly mixed VNC setup and QEMU key injection | **SHM migration** | #289 uses peer-bound `RpcConsole`, ADB positions and stopped HFS folder names. Covers the 8.6 KCHR consumer only. |
| `SheepShaver/e2e/run_layout_fidelity.py` | Direct RFB `QemuKeyClient` testing QEMU Extended Key Event RFB encoding (`#789`) | **explicit retirement** | Historical wire test. No engine RFB server remains. Do not run on current builds. |
| `SheepShaver/e2e/run_pointer_transport.py` | Compares VNC absolute pointer (`Vnc.move`) vs RPC `MOUSE_MOTION_REL` (`#1128`) | **SHM migration** | Wave 4 Step 3c (compare RPC absolute `INPUT_POINTER` vs `MOUSE_MOTION_REL`) |
| `SheepShaver/e2e/run_input_at_failure.py` | Diagnostic probe for `#1126` using `Vnc(port=port).move` | **explicit retirement** | Single-bug `#1126` diagnostic probe; retire or migrate only if retained |
| `SheepShaver/e2e/run_carbonlib_install.py` | One-off example script (`[ONE-OFF EXAMPLE]`) using `Vnc` | **explicit retirement** | Historical one-off example; retire VNC test dependency |
| `SheepShaver/e2e/run_fc_discover.py` | One-off example script (`[ONE-OFF EXAMPLE]`) using `Vnc` | **explicit retirement** | Historical one-off example; retire VNC test dependency |
| `SheepShaver/e2e/run_qemu_922_visual_route.py` | External QEMU `--vnc` oracle arm check | **explicit retirement** | External QEMU oracle only (no SheepShaver VNC); keep scoped to QEMU |
| `SheepShaver/e2e/run_qemu_q1a_feasibility.py` | External QEMU loopback VNC oracle endpoint | **explicit retirement** | External QEMU oracle only (no SheepShaver VNC); keep scoped to QEMU |
| `SheepShaver/e2e/vde_guest_ui.py` | Imports `Vnc`, accepts `--vnc-port`; invoked by `SheepShaver/tools/tests/test-vde-guest-recovery.sh` (`make test-vde-guest-recovery`) | **SHM migration** | Wave 4 Step 3c (add `--rpc-socket` / `RpcConsole` path alongside `NS_CONSOLE_OWNER_PID` in `test-vde-guest-recovery.sh`; retire `--vnc-port`) |

---

## 3. Shared Harness Modules (`SheepShaver/e2e/sse2e/*.py`)

Scanned all `sse2e/**/*.py` modules; 35 matched VNC/console keywords.

| Module | Current VNC Usage | Disposition | Target Step / Notes |
|---|---|---|---|
| `sse2e/console_frame.py` | `ConsoleFrameClient`, `RpcConsole`, SHM capture, input RPCs | **SHM migration** | **Wave 1 Step 2** (add `capture_region`, resize/generation tracking, Restart/exit stale-session rejection) |
| `sse2e/session.py` | `resolve_console_transport()` (default `"vnc"`), `attach_console()`, `attach_vnc()`, `vnc_port()` | **SHM migration** | **Wave 1 Step 2** (`reconnect_console`, Restart invalidation) + **Wave 4 Step 4** (flip default `"shm"`, retire `attach_vnc`) |
| `sse2e/driver.py` | `UiDriver`, `capture_region()`, `_acquire_vnc()`, `.vnc` / `.console` | **SHM migration** | **Wave 1 Step 2** (transport-neutral `capture_region` + Restart reacquire) + **Wave 4 Step 4** (retire VNC fallback) |
| `sse2e/vnc.py` | `Vnc`, `_ResizeAwareClient`, `vncdotool` / Twisted reactor wrapper | **explicit retirement** | Wave 4 Step 4 (remove `vncdotool` client after Step 3 migration; keep `console_frame` exports clean) |
| `sse2e/ports.py` | `vnc_port()` flock pool (`5960..5999`) + `webdriver_port()` (`4450..4499`) | **explicit retirement** (VNC pool only) | Wave 4 Step 4 (retire `vnc_port` pool once direct runners stop opening VNC ports; retain `webdriver_port`) |
| `sse2e/app_runner.py` | Calls `sess.attach_vnc(timeout=spec.vnc_timeout)` | **SHM migration** | Wave 4 Step 3c (switch to `sess.attach_console()` and `console_timeout`) |
| `sse2e/app_ui.py` | Extracts `driver._vnc_or_none()` / `driver.vnc` | **SHM migration** | Wave 4 Step 3c (use `driver.console` / transport-neutral helper) |
| `sse2e/drive.py` | Imports `Vnc`, types `vnc: Vnc`, calls `drive.reactor_shutdown` | **SHM migration** | Wave 4 Step 3c (type-neutral console protocol; remove `reactor_shutdown` in Step 4) |
| `sse2e/failure_bundle.py` | `vnc.capture(screenshot.png)` | **SHM migration** | Wave 4 Step 3c (prefer `console` / `RpcConsole.capture` with `vnc` alias fallback) |
| `sse2e/file_dialog.py` | `.vnc` parameter / `driver.vnc` lookup | **SHM migration** | Wave 4 Step 3c (accept `.console` / `driver.console` with `.vnc` alias during transition) |
| `sse2e/finder.py` | `.vnc` parameter / `driver.vnc` lookup | **SHM migration** | Wave 4 Step 3c (accept `.console` / `driver.console` with `.vnc` alias during transition) |
| `sse2e/guards.py` | `GuardContext.vnc`, `_resolve_vnc()` | **SHM migration** | Wave 4 Step 3c (resolve `console` or `vnc`) |
| `sse2e/harness.py` | Releases VNC port claims + comments on Twisted reactor exit | **explicit retirement** | Wave 4 Step 4 (remove `ports.release_all` VNC claim & reactor comment after `vncdotool` removal) |
| `sse2e/hilite.py` | Imports `Vnc`, takes `vnc_port` callback, uses `menu_select`/`held_menu_review_select` | **SHM migration** | Wave 4 Step 3c (`RpcConsole` already implements `menu_select`, `held_menu_review_select`, `move`) |
| `sse2e/inspect_ui.py` | Imports `Vnc, map_display_axis`, reads `vncport` | **SHM migration** | Wave 4 Step 3c (switch `map_display_axis` import to `console_frame`; drop `Vnc` screenshot fallback) |
| `sse2e/journey.py` | `JourneyContext.vnc` property (`driver.vnc` / `session.vnc`) | **SHM migration** | Wave 4 Step 3c (expose `JourneyContext.console`, alias `.vnc` during transition) |
| `sse2e/menus.py` | `_resolve_vnc`, `_run_vnc_action`, `held_menu_review_select`, `open_menu_and_capture`, `submenu_select` | **SHM migration** | Wave 4 Step 3c (`RpcConsole` supports all menu verbs identically) |
| `sse2e/modal_alert.py` | `dismiss_known(vnc, ...)` using `held_click` | **SHM migration** | Wave 4 Step 3c (`RpcConsole` supports `held_click` and `set_guest_geometry`) |
| `sse2e/nvram_app.py` | `self.vnc.held_menu_review_select(...)` + `NS_CONSOLE_OWNER_PID` comment | **SHM migration** | Wave 4 Step 3c (works with `RpcConsole`) |
| `sse2e/nvram_lane.py` | `GuardedVnc` generic synchronous lease wrapper | **SHM migration** | Wave 4 Step 3c (works with `RpcConsole`; rename/alias `GuardedConsole` if desired) |
| `sse2e/nvram_reset_lane.py` | Comment on `hilite.main` ending Twisted reactor + `NS_CONSOLE_OWNER_PID` | **explicit retirement** | Wave 4 Step 4 (remove stale Twisted reactor comment once `hilite` uses `RpcConsole`) |
| `sse2e/repair.py` | `check_and_dismiss(runner, vnc, artifacts)` using `capture`, `key`, `held_click` | **SHM migration** | Wave 4 Step 3c (`RpcConsole` supports `capture`, `key`, `held_click`) |
| `sse2e/scenario.py` | `from .vnc import Vnc`, `vncport` args, `drive.reactor_shutdown()` | **SHM migration** | Wave 4 Step 3c (optional `RpcConsole` / remove `vncport` and `reactor_shutdown` in Step 4) |
| `sse2e/uidump.py` | `sync_guest_geometry`, `click_item`, `click_window`, `finder_open` (transport-agnostic methods, VNC prose) | **SHM migration** | Wave 4 Step 3c / Wave 5 docs (update docstrings/comments from VNC to console) |
| `sse2e/waits.py` | `vnc` kwarg forwarded to `GuardContext` and `failure_bundle` | **SHM migration** | Wave 4 Step 3c (accept `console` / `vnc`) |
| `sse2e/disk.py` | Renders `vncport` into `SheepShaver/e2e/config/test.prefs.template` and `SheepShaver/e2e/config/test.prefs.iso.template` | **explicit retirement** | Wave 4 Step 4 (remove `vncserver true` / `vncport {vncport}` from `test.prefs.template`, `test.prefs.iso.template`, and `disk.py` when VNC prefs are retired) |
| `sse2e/__init__.py` | Package docstring says `"VNC test harness"` | **explicit retirement** (wording) | Wave 4 Step 4 / Wave 5 |
| `sse2e/bench_export.py` | Comment only mentioning VNC | **explicit retirement** (wording) | Wave 4 Step 4 |
| `sse2e/runner.py` | Comment only (`"No VNC needed."`) | **explicit retirement** (wording) | Wave 4 Step 4 |
| `sse2e/finder_presentation.py` | Regex for `[VNC] SDL2 dirty producer rects=...` (historical SDL2 log probe) | **explicit retirement** | Retire when SDL2 VNC presentation probe is retired |
| `sse2e/modifier_fidelity.py` | Regex `[input] VNC key ...` alongside `input_key` trace | **SHM migration** | Wave 4 Step 3c (accept `[input]` key trace from RPC `INPUT_KEY` as well as VNC) |
| `sse2e/qemu_key_client.py` | Minimal raw RFB client for QEMU Extended Key Event test (`#789`) | **explicit retirement** | Historical RFB-only client used by `run_layout_fidelity.py`. No native consumer dependency. |
| `sse2e/qemu_ui.py` | Comment only (`"VNC frames guide input"`) | **explicit retirement** (wording) | QEMU oracle module; update comment |
| `sse2e/memory_navigation_evidence.py` | Comment only (`"QEMU has no Backend-A UIDUMP. A VNC click..."`) | **explicit retirement** (wording) | QEMU oracle module |
| `sse2e/visual_evidence.py` | Rejects `action.transport != "vnc"` for QEMU QMP visual evidence | **explicit retirement** | QEMU oracle module (out of SheepShaver SHM scope; retire or widen only if QEMU oracle changes) |

---

## 4. `SheepShaver/tools/` VNC Callers (`ss-rage128ps-game-census.py`, `test-vde-guest-recovery.sh`)

Invoked by `SheepShaver/mk/e2e.mk` targets (`game-lifecycle-gate`, `sacrifice-lifecycle-gate`, `sacrifice-fatal-frontier-gate`) and `make test-vde-guest-recovery`:

| File | Current VNC Usage | Disposition | Target Step / Notes |
|---|---|---|---|
| `SheepShaver/tools/diagnostics/ss-rage128ps-game-census.py` | `from sse2e.vnc import Vnc, frame_receipt_unique_exact`, `vnc.capture_joined`, `vnc.capture`, `vnc.open_menu_and_capture`, `vnc.click_when_converged`, `vnc.key`/`move` | **SHM migration** | Wave 4 Step 3c (`RpcConsole` already provides `capture_joined`, `capture`, `open_menu_and_capture`, `click_when_converged`, `key`, `move`) |
| `SheepShaver/tools/tests/test-vde-guest-recovery.sh` | Reads `vncport` from `$RUN_DIR/prefs` (`L111`) and passes `--vnc-port` (`L124`) to `SheepShaver/e2e/vde_guest_ui.py` | **SHM migration** | Wave 4 Step 3c (resolve `[RPC] C2.0 server listening` / `NS_CONSOLE_OWNER_PID` and invoke `vde_guest_ui.py` over `RpcConsole`) |

---

## 5. Build Targets (`SheepShaver/mk/e2e.mk`, `SheepShaver/Makefile`) & Dependencies

| File / Target | Current VNC Usage / Dependency | Disposition | Target Step / Notes |
|---|---|---|---|
| `SheepShaver/e2e/requirements.txt` | Pins `vncdotool==1.3.0` | **explicit retirement** | Wave 4 Step 4 (remove `vncdotool==1.3.0`) |
| `SheepShaver/mk/e2e.mk`: `e2e-quake3-demo`, `bench-quake3-demo` | Invokes `run_quake3_demo.py` (currently pins `"vnc"`) | **SHM migration** | Wave 4 Step 3a |
| `SheepShaver/mk/e2e.mk`: `e2e-host-opengl-pixel` | Invokes `run_host_opengl_pixel.py` (currently pins `"vnc"`) | **SHM migration** | Wave 4 Step 3b |
| `SheepShaver/mk/e2e.mk`: `e2e-net-vde-922`, `e2e-sheepssl-922`, `e2e-net-fetch-922`, `e2e-sound-panel-922`, `e2e-simpletext-922`, `e2e-clipboard-922`, `e2e-newworld-coherent-vmon`, `e2e-ati-video`, `e2e-ati-pixel-witness`, `e2e-isa-conformance`, `e2e-newworld-workload*`, `e2e-newworld-photoshop*`, `e2e-newworld-appleworks*`, `e2e-newworld-bench*`, `e2e-newworld-persistence`, `e2e-newworld-native-install`, `e2e-installed-target`, `e2e-hilite-persistence`, `e2e-siliconsheep-*`, `e2e-software-stage`, `e2e-pram-roundtrip`, `e2e-finder-open`, `e2e-uidump-live*`, `e2e-modifier-fidelity`, `e2e-guest-layout-fidelity`, `e2e-bench`, `e2e-workload`, `e2e-hle-disk`, `e2e-newworld-restart` | Invokes migrated `run_*.py` runners (some comments mention VNC ports / `VNC/UIDUMP`) | **SHM migration** | Wave 4 Step 3c / Step 4 |
| `SheepShaver/mk/e2e.mk`: `e2e-layout-fidelity` | Invokes `run_layout_fidelity.py` (`QemuKeyClient` RFB wire test) | **explicit retirement** | Obsolete target after engine VNC removal. Native guest layout measures only the consumer. |
| `SheepShaver/mk/e2e.mk`: `game-lifecycle-gate`, `sacrifice-lifecycle-gate`, `sacrifice-fatal-frontier-gate` | Sets `NS_E2E_VNC_CALL_TIMEOUT=120` and runs `ss-rage128ps-game-census.py` | **SHM migration** | Wave 4 Step 3c/4 (switch census script to `RpcConsole` and remove `NS_E2E_VNC_CALL_TIMEOUT`) |
| `SheepShaver/Makefile`: `VNC_PORT := 5999`, `ensure-prefs`, `run`, `run-jit`, `run-tmux`, `run-jit-tmux`, `screenshot` | Linux-only dev convenience targets launching with `vncserver true` / `vncport $(VNC_PORT)` and `vncdotool` `screenshot` | **explicit retirement** | Wave 4 Step 4 (retire `vncdotool` `screenshot` target and `vncserver`/`vncport` prefs when `--without-vnc` is default) |
| `SheepShaver/Makefile`: `e2e`, `e2e-oldworld`, `e2e-powerbook` comments/runners | Invokes `run_newworld.py`, `run_smoke.py`, `run_powerbook_battery_check.py` | **SHM migration** | Wave 4 Step 3c / Step 4 |

---

## 6. CI Workflows (`.github/workflows/*.yml`)

| Workflow | Current VNC Usage | Disposition | Target Step / Notes |
|---|---|---|---|
| `.github/workflows/tool-tests.yml` | Installs `vncdotool==1.3.0` (`L238-239`) so `run_newworld.py` imports succeed under `test_sdl2_finder_handoff.py` | **explicit retirement** | Wave 4 Step 4 (remove `vncdotool==1.3.0` install and import check once `run_newworld.py` drops `sse2e.vnc` / `vncdotool`) |
| `.github/workflows/drift-gates.yml` | Installs `libvncserver-dev` (`L60`) in `ubuntu-24.04-arm` offline/link gate | **explicit retirement** | Wave 4 Step 4 (drop `libvncserver-dev` when `--without-vnc` qualification completes; engine `vnc_server.cpp` deletion itself is deferred post-epic per `#154`) |
| `.github/workflows/e2e-harness.yml` | Installs `SheepShaver/e2e/requirements.txt` (`vncdotool==1.3.0`) and runs offline `pytest` | **SHM migration** | Wave 4 Step 4 (automatically drops `vncdotool` when `requirements.txt` is cleaned; offline units pass without Twisted/VNC) |
| `.github/workflows/e2e.yml` | Installs `SheepShaver/e2e/requirements.txt` and runs `make e2e-oldworld` / `make e2e-bench` | **SHM migration** | Wave 4 Step 3c / Step 4 (`run_smoke.py` / `run_benchmark.py` migrated to SHM or retired; `requirements.txt` drops `vncdotool`) |
