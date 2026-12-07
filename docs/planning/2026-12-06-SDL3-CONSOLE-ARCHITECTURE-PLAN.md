# Native SDL3 Console Architecture Plan (Two-Window Tauri Supervisor + SDL3 Display Window)

- **Date:** 2026-12-06
- **Architecture Name:** **Native SDL3 Console** (UTM / Parallels two-window process model)
- **Target Release:** Pre-1.0 (`#3646`) — land the full `#3811`–`#3815` pivot before public 1.0 so architectural churn completes prior to launch and `#3740` (OpenSSL removal) is solved via `--without-vnc`
- **Related Issues:** `#3816` (epic tracker; `#3811`–`#3815`), `#2842` (native Metal evaluation — closed **DEFERRED** on 2026-12-06), `#3740` (keep release builds GPLv2-compatible by dropping bundled OpenSSL via `libvncserver`), `#3731` (cohesive desktop integration epic), `#3646` (1.0 public launch)
- **Baseline Reference:** Originally drafted against `origin/main` (`e4f6e445d`; opt-in Metal B1–B3 prototypes later retired in `#3818`)
- **Status:** **Implemented and cut over on `main`** (`#3812`–`#3815` / `#3819`–`#3825` / `#3829` `17ddc07b1`): Native SDL3 Console (`SheepStation Machine.app`) is now the default, noVNC is removed, and release builds ship `--without-vnc` with zero bundled OpenSSL (`#3740`).
- **Retirement condition:** Fold steady-state architecture details into `docs/ARCHITECTURE.md` post-1.0.

---

## 1. Motivation and Measured Evidence

On 2026-12-06, the matched B4 active comparison (`W2_drag`, 10 s 60 Hz continuous Finder titlebar drag inside a 12 s qualified ScreenCaptureKit capture, signed `b4bd1330` binaries, Mac OS 9.2.2 × `v02.28` × 256 MiB Coherent × `NS_M18_GUEST_VM_OFF=1` × JIT `state=LIVE` × Rage128Ps × `800×600×32` at `1×`, `n=1` per arm; sealed packet `/Users/Shared/macemu/dumps/20261206-i2842-b4-prospective-visibility.2kWYHi/REPORT.md`) measured:

| Arm | Visible body cadence | Update gap `p50 / p95 / max` | Target CPU (1-core %) | Target Footprint / RSS |
| :--- | :--- | :--- | :--- | :--- |
| **Standalone SDL3** | **48.69 Hz** (497 chg) | `16.8 / 34.6 / 84.9 ms` | **105.91%** | **389.3 / 375.5 MiB** |
| **Managed noVNC (default)** | **24.88 Hz** (254 chg) | `33.9 / 67.2 / 134.1 ms` | **131.46%** (WebKit `24.09%`) | **745.3 / 730.1 MiB** (WebKit `308.0 MiB`) |
| **Managed Metal (`#3804` draft)** | **18.42 Hz** (188 chg) | `18.3 / 150.6 / 166.7 ms` | **135.94%** (WebKit `26.17%`) | **768.2 / 955.7 MiB** (WebKit `286.3 MiB`) |

Two conclusions follow from this evidence and from `#3740`:

1. **In-Tauri Metal presentation is expensive to finish and non-portable.** Making Metal beat noVNC would require disconnecting active RFB updates from the Console WebView, replacing JS→Rust→RPC polling (and its 125 ms repeat-hint backoff) with push-based GPU presentation, migrating all keyboard/cursor/resize paths off noVNC, and then building a second native compositor from scratch for Linux (Wayland/Vulkan/DMA-BUF).
2. **SDL3 already achieves the performance, memory, portability, and GPLv2 goals.** Standalone SDL3 renders ~2× faster than noVNC with ~356 MiB less physical memory footprint and ~25 pp less CPU, runs on Metal natively under the hood on macOS (`SDL_Renderer driver: metal`) and Vulkan/OpenGL/Wayland/X11 on Linux, and allows shipped release builds to drop `libvncserver` and OpenSSL (`#3740`).

---

## 2. Core Architectural Decision: Two-Window Process Split

### Why `SheepShaver` remains a child process
`SheepShaver` is the PPC→ARM64 JIT and Coherent Memory runtime engine — not a removable legacy wrapper — and cannot be linked in-process with Tauri:
- Its JIT and Coherent Memory MMU rely on fixed guest virtual address arenas (`NATMEM_OFFSET = 0x400000000000`, `NATMEM_EMU = 0x440000000000`) and hardware `SIGSEGV`/Mach fault handlers for ATI MMIO, VIA, and guest VM paging.
- Keeping JIT execution inside a child worker process keeps `com.apple.security.cs.allow-unsigned-executable-memory` off the host Tauri/WebKit UI and isolates guest crashes per VM.
- Desktop hypervisors and emulators (UTM/QEMU, Parallels, VMware Fusion, VirtualBox) follow the exact same one-worker-process-per-VM model.

### Why we adopt two coordinated windows instead of cross-process embedding
Neither macOS (AppKit/WindowServer) nor Linux (Wayland) supports general cross-process native child-window embedding. Rather than fighting OS boundaries with private SPIs or maintaining dual per-OS GPU compositors, SheepStation adopts the standard **two-window split**:

1. **SheepStation (Tauri) — Library, Setup, Configuration, and Supervisor**
   - Single cross-platform management shell on macOS and Linux.
   - Owns the Mac Library, Setup Assistant, Settings, Media/Disk/CD/Work Disk management, `stage_software` archive/image staging, queued `[BOOT-ADMISSION]` UI, Guest Tools & Software Update banners, accessible confirmation dialogs (4-way Close, Resize Confirmation, Activity), Snapshots/Bug Reports, and VM lifecycle supervision over authenticated Unix-socket RPC.
   - **No Console WebView** is opened for a running Mac under the Native SDL3 Console transport — eliminating WebKit's ~308 MiB footprint and ~24% CPU overhead per active VM.
2. **SDL3 (`SheepShaver`) — Native Mac Display, Input, Audio & Clipboard Window**
   - Owns the live guest framebuffer presentation (Metal on macOS, Vulkan/OpenGL/Wayland/X11 on Linux), keyboard/modifier translation, relative/absolute pointer capture, hardware/XOR cursor, clipboard bridge, audio, fullscreen, and native HiDPI/integer scaling.
   - Exchanges commands and reverse UI events (`close requested`, `resize requested`, `files dropped`, `menu action`) with SheepStation over a **non-blocking, bidirectional authenticated Unix-socket RPC** channel.

### Explicit Non-Goal: No Dear ImGui Overlay
We explicitly **reject** adding Dear ImGui or a custom C++ overlay toolbar inside SDL3:
- It adds a new C++ dependency and license surface to audit under `#3740`.
- It provides zero VoiceOver / screen-reader accessibility (`#2549` / macOS accessibility expectations) and looks foreign alongside Classic Platinum UI and macOS chrome.
- It introduces pointer-lock and keyboard-capture routing conflicts.
- All interactive dialogs (`BootAdmission`, 4-way Close, Resize Confirm, Software Update, Guest Tools, Activity) stay in the **single Tauri Library/Supervisor WebView**, paired with thin native host menus table-driven from `MENU_COMMANDS`.

---

## 3. Metal Console Sunset & Rip-Out Plan (B1–B3 Landed Code)

Three opt-in Metal Console PRs landed on `origin/main` before `#2842` was deferred:
- **B1 (`5f8548a8a`, `#3798`):** 18 files (+1544/-2) — opt-in Metal scanout underlay + `METHOD_CONSOLE_FRAME = 46` SHM snapshot transport.
- **B2 (`aff8281e8`, `#3801`):** 10 files (+499/-10) — repeat-frame throttle & diagnostic counters.
- **B3 (`e2ff26f0c`, `#3799`):** 19 files (+1446/-56) — opt-in Metal absolute pointer injection (`RPC_METHOD_CONSOLE_POINTER`).
- **Draft `#3804` (`b4bd1330`):** never merged; closed directly without revert.

### Split Decision: Retire Metal Presentation/Pointer, Keep Narrowed SHM Frame Snapshots
The red-team audit identified an important reuse opportunity: B1's authenticated, zero-copy `shm_open` + `unlink` + `SCM_RIGHTS` frame-snapshot RPC (`METHOD_CONSOLE_FRAME = 46`) is **transport-independent** and immediately solves three Native SDL3 Console requirements (10 s Library thumbnails `screenshot.png`, `bug_report.rs:442` `guest-screen.png`, and `sse2e` visual verification on `--without-vnc` builds) without touching the SDL3 redraw thread or encoding PNGs inside `SheepShaver`.

| Action | Files / Symbols | Rationale |
| :--- | :--- | :--- |
| **DELETE (Metal underlay & Objective-C presentation)** | Extract pure-C `ss_console_receive()` (`metal_console_macos.m:33-94`) into `SheepStation/src-tauri/src/console_frame_shm.c`, then delete `SheepStation/src-tauri/src/metal_console_macos.m`; rename `metal_console.rs` -> `console_frame.rs` (keeping only SHM snapshot helpers, deleting `Session`, `FocusEpoch`, `PresentationRun`, `PointerOwner`, `offer_pointer`, `revoke_pointer`, `Rect`, `present`, and its two Metal presentation tests); switch `build.rs` to pure-C `console_frame_shm.c` (dropping `-fobjc-arc` and `AppKit`/`QuartzCore`/`Metal` links); remove Metal wiring in `main.rs` (`RESERVED_VM_ENV_KEYS`, `update_metal_pointer`, `get_vm_console_transport` Metal fields, `require_console_window`, `MetalConsoleUpdate`, `metal_presentation_for_reader`, `metal_console` fields), `vm.rs:9623`, `main.ts`, `ipc-types.ts` | Eliminates all macOS-only Metal/CAMetalLayer overlay maintenance (~1,100+ lines) and Objective-C framework links while preserving the pure-C SHM receiver. |
| **DELETE (Metal pointer injection — B3)** | `SheepShaver/src/include/console_pointer.h`, `SheepShaver/tools/fixtures/console_pointer_test.cpp`, `SheepStation/src/shared/metal-console-pointer.ts`, `SheepStation/src/shared/metal-console-pointer.test.ts`, `RPC_METHOD_CONSOLE_POINTER` (`ConsolePointerDeadline`, `console_pointer`, pointer tests) in `shared/Unix/rpc.h`, `SheepShaver/src/Unix/rpc_server.cpp`, `SheepStation/src-tauri/src/rpc_client.rs`, `shared/SDL/video_sdl3.cpp`, and `SheepShaver/e2e/tests/test_video_same_pid_reset.py` (`455-463,536-540`) | SDL3 handles host pointer input natively; the RPC pointer bridge was only needed for WebView/Metal underlay. |
| **DELETE (B2 repeat-throttle & Metal probe docs/tests)** | `SheepShaver/tools/test_console_frame_throttle.py`, `SheepShaver/Makefile` `test-tools-ci` entry (triggers full `task-observer` fanout), repeat-throttle diagnostic paths in `shared/SDL/video_sdl3.cpp`, `docs/dev/METAL-CONSOLE-B1.md`, `docs/dev/METAL-CONSOLE-B2-WORK.md`, `docs/dev/METAL-CONSOLE-B3-POINTER.md`, and all retired `NS_CONSOLE_*` entries in `SheepShaver/docs/diagnostics/instruments.yaml:9714-9919` (regenerating `DIAGNOSTIC-INDEX.md` via `python3 tools/env_inventory.py emit > SheepShaver/docs/DIAGNOSTIC-INDEX.md`) | Repeat throttling was specific to the 125 ms Metal poll loop and caused the B4 `p95 = 150.6 ms` stall. |
| **RETAIN & NARROW (Read-only SHM frame snapshot)** | `SheepShaver/src/include/console_frame.h` (stripped of Metal-only throttle flags), `METHOD_CONSOLE_FRAME = 46` in `shared/Unix/rpc.h`, `shared/Unix/rpc_unix.cpp` (`SCM_RIGHTS` fd send), `SheepShaver/src/Unix/rpc_server.cpp` (snapshot export authenticated via renamed `NS_CONSOLE_OWNER_PID`), `shared/SDL/video_sdl3.cpp:563-571` (decoupled from `NS_CONSOLE_TRANSPORT=metal` so managed sessions can capture frames), `SheepStation/src-tauri/src/console_frame_shm.c`, `console_frame.rs`, `rpc_client.rs`, and `SheepStation/test/metal-console-shm-offline.c` (renamed to `console-frame-shm-offline.c`) | Zero-copy authenticated BGRA snapshot channel used directly by Library thumbnails, `bug_report.rs`, and `--without-vnc` `sse2e` verification. |

**Wave 1 sequencing & verification gates for `#3811`:** Land `#3811` **first** before `#3812` and `#3813` merge (they overlap non-additively on `video_sdl3.cpp`, `rpc_server.cpp`, `rpc_client.rs`, `main.rs`, and `instruments.yaml`). Required gates: `tools/gates.sh task-observer`, `tools/gates.sh product-smoke`, `make test-jit`, `pnpm check` / `pnpm test`, and `cargo test`.

---

## 4. Phased Implementation Plan (Red-Team Sequenced)

### P0: Engine, RPC, Build & Clipboard Prerequisites (Must Land Before Phase 1)

These four P0 prerequisites were identified against `origin/main` and **must** be solved before shipping even an opt-in SDL3 Console:

1. **Decouple PPC CPU execution thread from the Cocoa main thread**
   - *Current hazard:* `shared/SDL/SDLMain.m:311-316,365-388`, `SheepShaver/src/Unix/main_unix.cpp:20744`, and `shared/SDL/video_sdl3.cpp` (`do_video_refresh` at `7040-7110`) execute `emul_func()` directly on thread 0 (Cocoa main thread), while `NS_HOST_PUMP_HZ` is disabled by default (`#1148` boot-time regression) so Cocoa events only drain inside `HandleInterrupt()`. Any guest hang freezes the SDL3 window and deadlocks `SDL_RunOnMainThread` (including Force Quit), while dragging a resize border, holding a macOS menu, or opening an `SDL_ShowMessageBox` stalls guest CPU and audio.
   - *Fix:* Run `emul_func()` on a dedicated PPC CPU worker thread — keeping `VirtClockInitHost` and `gclk_on_owner()` bound to that thread — and let Cocoa `[NSApp run]` own thread 0 cleanly for responsive windowing, menus, drag-and-drop, and shutdown even during a guest stall. Re-benchmark boot time to confirm zero `#1148` regression.
2. **Non-blocking, bidirectional RPC + Linux `SO_PEERCRED` auth**
   - *Current hazard:* `shared/Unix/rpc_unix.cpp:51-53,204`, `SheepShaver/src/Unix/rpc_server.cpp:49-55`, and `SheepStation/src-tauri/src/rpc_client.rs:69-100` accept at most one peer (`listen(..., 1)`), poll only inside 60 Hz `do_video_refresh` (stalling during mode switches and `VideoPlatformPauseForRestart`), have no reverse push channel (`SDL3 -> Tauri`), and fail closed on Linux (`LOCAL_PEERPID` is macOS-only).
   - *Fix:* Move RPC I/O off the 60 Hz redraw loop onto a dedicated non-blocking poll/event thread (or multi-client `poll()` loop with safe bounded concurrent peers for Tauri + diagnostic probes), add an event/notification stream (`SDL3 -> Tauri`) for `close_requested`, `resize_requested`, `files_dropped`, `focus_changed`, and `menu_action`, and implement Linux `SO_PEERCRED` UID/PID verification in `rpc_client.rs` and `rpc_unix.cpp`.
3. **Explicit `--with-vnc` / `--without-vnc` configure flag & split `NS_SILICONSHEEP_CONSOLE`**
   - *Current hazard:* `SheepShaver/src/Unix/configure.ac:289-301,847` unconditionally links `libvncserver` whenever installed and hardcodes `../SDL/vnc_server.cpp` in `VIDEOSRCS`. Meanwhile `NS_SILICONSHEEP_CONSOLE=1` (`shared/SDL/video_sdl3.cpp:567,3318-3349`, `shared/SDL/vnc_server.cpp:1985-1989`, `SheepShaver/tools/ss-slot-boot.sh:1825-1837`) conflates three unrelated behaviors: SDL window visibility, VNC modifier mapping, and `ss-slot-boot.sh` clipboard policy.
   - *Fix:* Add explicit `--with-vnc` / `--without-vnc` configure switch (excluding `vnc_server.cpp` and `libvncserver` cleanly when disabled, with clean `vnc_server.h` stubs so `shared/SDL/video_sdl2.cpp` keeps compiling and `test_autogen`/`test_configure_addressing` stay green) and split `NS_SILICONSHEEP_CONSOLE` into orthogonal flags (regenerating `DIAGNOSTIC-INDEX.md` via `env_inventory.py emit`).
4. **Linux SDL3 clipboard backend**
   - *Current hazard:* `SheepShaver/src/Unix/configure.ac:849-866` compiles `../dummy/clip_dummy.cpp` on non-Carbon builds; Linux clipboard sync currently works *only* via `vnc_server.cpp` + noVNC.
   - *Fix:* Implement `shared/SDL/clip_sdl3.cpp` using `SDL_GetClipboardText` / `SDL_SetClipboardText` with UTF-8 ↔ MacRoman (`utxt` where supported via `#3733`) conversion before VNC can be turned off on Linux.

---

### Phase 1: Opt-In Native SDL3 Console Mode (`NS_CONSOLE_TRANSPORT=sdl3`) with Day-1 Safety Parity

**Goal:** Launch a managed Mac directly into a native SDL3 window with zero noVNC WebView and zero VNC runtime traffic, while preserving noVNC as default fallback and preventing every safety regression flagged by the red team.

- **Supervisor & launch path (`SheepStation/src-tauri/src/vm.rs`, `main.rs`):**
  - Add `sdl3` console transport (`NS_CONSOLE_TRANSPORT=sdl3` / opt-in setting).
  - Launch `SheepShaver` with SDL window shown, omit `vncserver true` / `vncport` from generated prefs, and open **no** Console WebView.
  - Keep all VM controls (Power / Shut Down / Restart / Force Quit, Mount/Eject Media, Open Work Disk, Bring Display to Front, Screenshot, Settings) accessible on the active VM panel in the Tauri Library, and keep queued `[BOOT-ADMISSION]` status + `Cancel Start`, Guest Tools, Software Update, and VDE notices rendered in the Tauri Library supervisor before and during boot.
- **Day-1 safety parity in `shared/SDL/video_sdl3.cpp` (managed mode, mandatory before opt-in exposure):**
  - **Gate `Ctrl+Esc` emergency quit:** Disable the unconfirmed `video_sdl3.cpp:4449` `emerg_quit = true` shortcut in managed mode so users cannot instantaneously dirty HFS+ volumes.
  - **Wire 4-way Close & `ShutdownWatch`:** Intercept `SDL_EVENT_WINDOW_CLOSE_REQUESTED` and push `close_requested` over reverse RPC to Tauri so the Library supervisor presents the existing accessible 4-way dialog (`Keep Running` default per `console-decisions.ts:25-47`, `Shut Down`, `Restart` gated on `canRestartMac()`, `Force Quit`) and `#3013` `ShutdownWatch` stall notices.
  - **Wire Resize Confirmation & Bit-Depth Picker:** In managed mode, replace the unconditional 350 ms `VideoRequestDynamicMode` call (`video_sdl3.cpp:4750,4796`) with a `resize_requested` reverse RPC event routed through `ConsoleResizeCoordinator` (preserving confirmation tickets, revert-on-timeout, and color-depth choices).
  - **Gate raw `CDROMDrop` & route through `stage_software` / Work Disk:** Replace raw `CDROMDrop` in `video_sdl3.cpp:4663` with a `files_dropped` reverse RPC event so Tauri runs its existing `stage_software` pipeline (`unar`, APM checks, cancelable staging, copy-on-attach) and `drop_files_on_volume` Work Disk handover.
  - **Respect `SheepStation` `pnpm check` ratchets:** Keep all user-facing strings on `"Mac"` (`check:vocabulary`), avoid bare `confirm`/`prompt`/`alert` (`check:native-dialogs`), and keep `check:webview-specs` green.
- **Thumbnails & Bug Reports via retained `METHOD_CONSOLE_FRAME = 46` SHM:**
  - Replace `<canvas>.toDataURL()` 10 s Library thumbnails (`screenshot.png`) and `bug_report.rs:442` (`guest-screen.png`) with the narrowed zero-copy SHM snapshot RPC in Phase 1 (do not defer to Phase 3).

---

### Phase 2: Cohesive Cross-Platform UX, Packaging, Signing & Polish

**Goal:** Make the two-window experience feel indistinguishable from a cohesive native Mac/Linux desktop app while keeping notarization, `host-menu-check.sh`, and Wayland ergonomics rock solid.

- **macOS Helper `.app` Bundle, Bottom-Up Signing & Sustainable Dock/Menu-Bar Policy:**
  - Audit and update all hardcoded binary/resource paths together: `emulator_locator.rs:5,29-33`, `main.rs:235,9982` (`ether-ndrv/ethernet-pci.pef` relative paths), `@executable_path/../Frameworks/` dylib install names, `Info.plist.in` (bump stale `10.7.0` to match `minos <= 26.2`), and `SheepStation/tools/package-release.py:70-72,824-835,916-949,2501-2503` + `verify_app()`.
  - **Notarization-safe bottom-up signing:** Replace any `codesign --deep` usage with explicit bottom-up signing of frameworks/dylibs -> helper executable (carrying `SheepShaver.entitlements` with `allow-unsigned-executable-memory` strictly on the helper, never on the Tauri host) -> helper bundle -> main `SheepStation.app`.
  - **Explicit Dock & menu-bar policy (choose the most sustainable, forward-looking design via prototype):** Compare:
    - *Option A (Helper `LSUIElement=1` / single-owner menu bar):* No duplicate Dock icon per Mac; `SheepStation` owns the top macOS menu bar while the SDL3 window accepts focus and forwards menu/shortcut commands via RPC.
    - *Option B (Branded `SheepStation Machine.app` helper, `LSUIElement=0`):* Dedicated thin `NSMenu` bar table-driven from `MENU_COMMANDS` (matching `host-menu-check.sh` contract) with branded SheepStation Machine icon in Dock/Switcher.
    - Prototype and score both on `Command+Tab`, Mission Control, multi-Mac window switching when SDL3 has focus, `SheepStation/test/host-menu-check.sh`, and zero private AppKit SPIs before locking the packaging layout.
- **Window Title, Grab UX, Audio Mute & Geometry Persistence:**
  - Stop `video_sdl3.cpp:7063-7086` from clobbering the SDL3 title every 2 s with JIT stats in managed mode; mirror `<Mac Name> — <FrontApp>` via `#3734` (`CurApName`).
  - Align grab/release UI copy and behavior with the actual SDL3 chords (`hotkey + F5` / `Ctrl+F5` and `Esc`, per `console-pointer-lock.ts:46-86`) and document/verify host chord forwarding (`Cmd+C/V/X/A/Z`, `video_sdl3.cpp:2624`).
  - Wire `audio_sdl3.cpp`'s `audio_set_host_quiet(bool)` over RPC so Library mute toggles work without VNC.
  - Persist and restore logical window frames (`width × height`, and `x, y` on macOS/X11 where global positioning exists).
- **Linux / Wayland Ergonomics:**
  - Set `SDL_SetAppMetadata` / `WM_CLASS` / Wayland `app_id` so the desktop shell groups VM windows under SheepStation.
  - Handle Wayland-specific constraints gracefully: omit unsupported global `SDL_SetWindowPosition`, use `xdg-activation-v1` tokens for Library -> Display "Bring to Front", verify relative pointer capture (`zwp_relative_pointer_v1`), and normalize `file://` drop URIs before sending over RPC.

---

### Phase 3: E2E Migration, Default Cutover & GPLv2 / OpenSSL Removal (`#3740`)

**Goal:** Ship Native SDL3 Console as the default transport on `--without-vnc` release builds with zero `libvncserver` and zero OpenSSL (`libssl`/`libcrypto`), with CI testing the exact release binary.

- **Migrate E2E and Product Smoke off VNC/Console WebView:**
  - Audit and migrate the ~15 of 24 `SheepStation/test/webview/` (`wdio`) phases that currently assert DOM nodes inside the Console WebView (`wdio.conf.ts:15-40`, `SheepStation/test/check-webview-specs.py:20-35`) onto Library supervisor UI assertions + authenticated RPC state + `METHOD_CONSOLE_FRAME` SHM snapshot verification (and macOS window-binding verification proven in B4).
  - Upgrade `SheepShaver/e2e/sse2e` (`vnc.py`) to support authenticated RPC input + `METHOD_CONSOLE_FRAME` SHM frame verification so `make e2e` and `product-smoke` exercise the exact `--without-vnc` shipping binary rather than diverging onto a `--with-vnc` CI-only binary.
- **Default Cutover & noVNC Removal:**
  - Flip default transport from `novnc` to `sdl3` after matched acceptance passes (cadence, CPU, footprint, 4-way close, resize, drop, clipboard on macOS & Linux, `host-menu-check.sh`, `product-smoke`, `make e2e`).
  - Remove noVNC bundle assets, Console WebView window code, and VNC runtime startup from `SheepStation` once SDL3 is proven across a soak window.
  - Build shipped releases with `--without-vnc`, enable the `package-release.py --verify` GPLv2 licence guard (`#3740`) asserting zero `libssl`/`libcrypto` in `otool -L` across every bundled Mach-O, and update `SheepStation/test/test_package_release.py` mocks to match.
- **Pre-1.0 Target & Emergency `#3740` Fallback:**
  - **Maintainer decision (2026-12-06):** Land the full `#3811`–`#3815` pivot **before 1.0 (`#3646`)** so the architectural churn finishes prior to public launch. Step 2 of `#3740` (pinned `libvncserver` without OpenSSL / against GnuTLS) is kept solely as an emergency contingency if an unexpected blocker delays `#3815` past `#3646`.

---

## 5. Open-Source Precedents

- **UTM (`utmapp/UTM`):** Library window + separate VM display window per VM, child-process engine (`qemu`), media/power/capture UX on macOS.
- **DuckStation / PCSX2 / Dolphin:** Cross-platform macOS + Linux architecture pairing a rich Library/Settings frontend with a high-FPS native SDL3/Metal/Vulkan display window, drag-and-drop, and scaling.
- **86Box (`86Box/86Box`):** Classic computer emulator on macOS + Linux separating machine configuration from the native display window with drive/media/power controls.
- **QEMU SDL frontend:** Pointer grab/release hints, keyboard/modifier passthrough, fullscreen toggles, and graceful close confirmation.

---

## 6. Tracking Issue Map

| Phase / Track | Issue | Scope |
| :--- | :--- | :--- |
| **Epic / Tracker** | `#3816` | Native SDL3 Console (Tauri supervisor + SDL3 display window) — supersedes `#2842`, linked from `#3731` and `#3740` |
| **Metal Sunset** | `#3811` | Retire opt-in Metal underlay & pointer code (`#3798`, `#3801`, `#3799`), retaining narrowed `METHOD_CONSOLE_FRAME = 46` SHM snapshot RPC |
| **P0 — Threading & RPC** | `#3812` | Decouple PPC CPU thread from Cocoa main thread + non-blocking bidirectional RPC + Linux `SO_PEERCRED` |
| **P0 — Build & Linux Parity** | `#3813` | Explicit `--with-vnc`/`--without-vnc`, split `NS_SILICONSHEEP_CONSOLE`, Linux SDL3 clipboard backend (`clip_sdl3.cpp`) |
| **Phase 1–2 — SDL3 Console & UX** | `#3814` | Opt-in `sdl3` transport, day-1 safety parity (4-way close, resize confirm, `stage_software` drops, gate `Ctrl+Esc`), SHM thumbnails/bug reports, helper `.app` + bottom-up signing + Dock/menu policy (`host-menu-check.sh`), title/grab/mute/Wayland polish |
| **Phase 3 — E2E & noVNC Cutover** | `#3815` | Migrate `wdio` Console phases & `sse2e` off VNC, default cutover to SDL3, remove noVNC/OpenSSL from shipped release builds (`#3740`) |
