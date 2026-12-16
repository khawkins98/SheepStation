# UnClassic 3D Spike (Track 4): `libkrun` + Virtio-GPU Venus on Apple Silicon

> **Status:** Exploratory spike on isolated branch `spike/uc-venus-3d` (integrated onto `feat/uc-next-architecture` for PR `#116`). Default product runtime remains `--vm-backend=qemu --gpu=off`, and `GALLIUM_DRIVER=zink` inside `uc-mux` is gated behind `UC_ENABLE_ZINK=1`.
> **Related docs:** [`UNCLASSIC-NEXT-ARCHITECTURE-RFC.md`](UNCLASSIC-NEXT-ARCHITECTURE-RFC.md), [`UNCLASSIC.md`](UNCLASSIC.md), [`UNCLASSIC-SETUP.md`](UNCLASSIC-SETUP.md)

## 1. Objective & Verdict

Track 4 evaluated **Virtio-GPU Venus via `libkrun` + Metal-backed Vulkan ICDs** (**KosmicKrisp** and **MoltenVK**) against the shipping **QEMU `llvmpipe`** software baseline on macOS arm64 (`Apple M5`, `macOS 27.0`), rather than QEMU VirGL/ANGLE.

**Verdict: No-Go for enabling Zink OpenGL/WebGL by default on `virglrenderer-krun 0.10.4e` + `Mesa 25.0.7`; Go (opt-in) for the `--vm-backend=krun` VM backend, `uc.audio` CoreAudio bridge, and Vulkan-Loader ICD seam.**

- **Raw compute/geometry throughput is 2.5x–3.8x faster** (`glmark2` `507 -> 1932/1924`; Firefox WebGL `33.67 FPS -> 60 FPS`) and boots in **`3.7s–5.7s`**.
- **However, visual inspection proved Wayland OpenGL/WebGL presentation via Zink inside headless Sway (`WLR_RENDERER=pixman`) is currently broken:** direct Wayland EGL/SDL2 clients (`glmark2-es2-wayland`, `ffplay`) render **solid black frames** because `virglrenderer-krun 0.10.4e` lacks `dma-buf` / working `zink_kopper` `wl_shm` readback, and Firefox WebGL renders an **identical severely clipped 2-triangle polygon artifact** on both KosmicKrisp and MoltenVK while falling back to `WebGL 1.0`.
- Accordingly, `uc-mux` exposes `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/virtio_icd.json` when Venus is active (so native Vulkan clients can target Venus), while **gating `GALLIUM_DRIVER=zink` behind explicit `UC_ENABLE_ZINK=1`** so desktop GUI/WebGL/video apps continue rendering reliably.

---

## 2. Test Environment

| Component | Measured Version / Identity |
|---|---|
| Host hardware / OS | `Apple M5`, macOS `27.0` |
| Host `libkrun` stack | `krunkit 1.3.2`, Homebrew `libkrun 1.19.8`, `libkrunfw 5.6.4` (`krun_features: blk=1 net=1 gpu=1 snd=0 efi=0 map2=0`), plus source build of `libkrun v1.19.8` + `virglrenderer 0.10.4e-krunkit` |
| Host Vulkan ICDs | **KosmicKrisp** (`mesa 26.3.2`, `/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json`, `vulkan-loader 1.4.363.0`), **MoltenVK** (`molten-vk 1.4.2`, `MoltenVK_icd.json`) |
| Host baseline VMM | `qemu 11.0.2` (`qemu-system-aarch64`) |
| Guest OS & kernel | Debian 13 (`trixie`), 4 KiB baseline + `linux-image-arm64-16k` (`6.12.121+deb13-arm64-16k`) |
| Guest Mesa / Vulkan / Apps | `mesa-vulkan-drivers 25.0.7-2+deb13u1` (`/usr/share/vulkan/icd.d/virtio_icd.json`), `vulkan-tools 1.4.304.0+dfsg1-1`, Sway `1.10.1`, `wayvnc 0.9.1`, `firefox-esr 153.9.0esr`, `ffmpeg`/`ffplay 7.1.6-0+deb13u1`, `vlc 3.0.24-0+deb13u1` |

---

## 3. Benchmark Results (`800x600` Sway `pixman` + Wayland)

### 3A. Synthetic `glmark2-es2-wayland` (with `GALLIUM_DRIVER=zink` on Venus arms)

| Configuration | Kernel | Guest GL Renderer | Boot | Score | `build` | `texture` | `shading` | `conditionals` | `desktop` | Standalone `desktop` |
|---|---|---|---|---|---|---|---|---|---|---|
| **QEMU `llvmpipe` (baseline)** | 4 KiB | `llvmpipe (LLVM 19.1.7, 128 bits)` (`GLES 3.2`) | — | **507** | 651 | 927 | 380 | 492 | 90 FPS | — |
| **`libkrun` Venus + KosmicKrisp** | 16 KiB | `zink Vulkan 1.3(Virtio-GPU Venus (Apple M5))` (`GLES 2.0`) | `5.12s` | **1932** | 2300 | 2313 | 2056 | 2314 | 683 FPS | 957 FPS |
| **`libkrun` Venus + MoltenVK** | 16 KiB | `zink Vulkan 1.2(Virtio-GPU Venus (Apple M5))` (`GLES 2.0`) | `5.73s` | **1924** | 2158 | 2179 | 1963 | 2208 | 1117 FPS | 1156 FPS |

### 3B. Real Application Workloads (Firefox WebGL Torus + Canvas 2D, and `ffplay` / VLC `testsrc2` + 440 Hz Stereo Audio)

| Configuration | Kernel | Boot | WebGL Version / Renderer | WebGL FPS (`measFrames` / `elapsed`) | Canvas 2D Draws | WebGL Visual Verdict (`grim` PNG) | Audio Bridge (`[UC-KRUN-AUDIO]`) |
|---|---|---|---|---|---|---|---|
| **QEMU `llvmpipe` (baseline)** | 4 KiB | `3.72s` | `WebGL 2.0` / `llvmpipe, or similar` | **33.67 FPS** (`119` / `3.534s`) | 132 | **Pass:** smooth shaded rotating torus + 2D HUD | — |
| **`libkrun` Venus + KosmicKrisp** (Zink forced) | 16 KiB | `3.73s` | `WebGL 1.0` / `Generic Renderer` (`zink Vulkan 1.3`) | **60 FPS** (`211` / `3.517s`) | 250 | **Artifact:** clipped 2-triangle wedge polygon (2D HUD OK) | `pcm_bytes=5062656 nonzero_frames=190427` |
| **`libkrun` Venus + MoltenVK** (Zink forced) | 16 KiB | `3.77s` | `WebGL 1.0` / `Generic Renderer` (`zink Vulkan 1.2`) | **60 FPS** (`211` / `3.517s`) | 243 | **Artifact:** identical clipped 2-triangle wedge polygon (2D HUD OK) | `pcm_bytes=4972544 nonzero_frames=190427` |

*(Note: Firefox's sanitizer maps unrecognized `"zink Vulkan 1.x(Virtio-GPU Venus (Apple M5) (MESA_VENUS))"` strings to `"Generic Renderer"`.)*

### 3C. Visual Inspection & Media Playback Findings

- **Wayland EGL/SDL2 black frames under Zink (`task-6940` vs `task-6947`):** Capturing Sway `HEADLESS-1` via `grim` showed that both `glmark2-es2-wayland` (`1844 FPS` console score) and `ffplay` (`SDL_VIDEODRIVER=wayland` + `GALLIUM_DRIVER=zink`) painted **solid black frames** inside their Wayland windows. Re-running without `GALLIUM_DRIVER=zink` (`LIBGL_ALWAYS_SOFTWARE=1` `glmark2` and software `ffplay`) immediately restored full-color `testsrc2` video frames and the shaded 3D `glmark2` cat.
- **Identical WebGL geometry corruption across both host ICDs:** Because both **KosmicKrisp** (`Vulkan 1.3`) and **MoltenVK** (`Vulkan 1.2`) produced the exact same clipped 2-triangle polygon in Firefox WebGL 1.0 while `llvmpipe` WebGL 2.0 rendered the full torus cleanly, the defect lies in guest **Mesa `25.0.7` Zink + Firefox WebGL over Venus**, not one Metal Vulkan driver alone. Meanwhile, the animated 2D Canvas HUD rendered cleanly across all arms.
- **VLC vs `ffplay` under headless Sway `1.10.1`:** Debian `vlc 3.0.24` failed video output creation (`wl_shm` requires `wl_shell`, removed in Sway/wlroots `0.18`; `libqt_plugin.so` links `libxcb.so.1` while `xwayland disable` is active). Even without a video window, VLC decoded the 4s `440 Hz` stereo MP4 track through PipeWire into `uc.audio` (`vlc_rc=0`, `190,427` non-zero stereo frames across both `kosmickrisp` and `moltenvk` runs — matching `~3.97s` at 48 kHz). `ffplay -autoexit` rendered both full-color `testsrc2` video (software SDL2) and live PipeWire -> `uc.audio` PCM (`[UC-KRUN-AUDIO-LIVE] pcm_bytes=696320 nonzero_frames=1024`).

---

## 4. Packaging, Audio, & Kernel Discoveries

1. **Source-built `virglrenderer 0.10.4e-krunkit` + `libkrun v1.19.8` with `vulkan-loader` & `VK_KHR_portability_enumeration`:**
   - Homebrew `libkrun 1.19.8` and `virglrenderer-krun` hard-link `/opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib`. Rebuilding `virglrenderer 0.10.4e-krunkit` static against Homebrew `vulkan-loader` + `vulkan-headers` and `libkrun v1.19.8` yielded a single `libkrun.1.dylib` linking `/opt/homebrew/opt/vulkan-loader/lib/libvulkan.1.dylib` directly (`otool -L` confirmed zero `libMoltenVK.dylib` linkage).
   - Because `MoltenVK_icd.json` sets `"is_portability_driver": true`, `vulkan-loader` rejected `vkCreateInstance` (`VK_ERROR_INCOMPATIBLE_DRIVER`) until `virglrenderer`'s `vkr_dispatch_vkCreateInstance` (`vkr_instance.c`) queried `vkEnumerateInstanceExtensionProperties` and enabled `"VK_KHR_portability_enumeration"` + `VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR` when advertised. With that patch, both KosmicKrisp and MoltenVK switch cleanly at runtime via `VK_ICD_FILENAMES` (`--vk-icd=kosmickrisp|moltenvk`).
2. **Audio parity on macOS (`uc.audio` multiport bridge instead of `libkrun` `SND=1`):**
   - Inspecting upstream `libkrun v1.19.8` (`src/devices/src/virtio/snd/audio_backends`) confirmed `SND=1` only supports Linux PipeWire (`pw = 0.9.2`) and does not build on macOS (and upstream `libkrun` `main` removed in-tree `virtio/snd`).
   - Instead of forking `libkrun`, `uc-krun` now exposes an extra multiport virtio-console channel (`"uc.audio"`) when `--audio` is requested and `KRUN_FEATURE_SND != 1`. Inside Debian, `udev` grants `GROUP="audio", MODE="0660"` to `uc.audio` and `unclassic-audio-launch.sh` streams 48 kHz 16-bit LE stereo PCM from `pw-cat --record --target=auto_null` when `/proc/asound/card0` is absent. On the macOS host, `uc-krun` plays incoming PCM via `AudioToolbox` `AudioQueueNewOutput` (with `UC_KRUN_AUDIO_NULL=1` for silent CI/headless metering).
3. **16 KiB guest page kernel is mandatory for Venus on Apple Silicon:**
   Apple Silicon `Hypervisor.framework` (`hv_vm_map`) requires 16 KiB alignment for `VIRGLRENDERER_VENUS` GPU memory maps. Booting a 4 KiB kernel fails `vkCreateInstance` with `Error adding memory map: MemoryMap` / `[drm] *ERROR* response 0x1200 (command 0x208)`. Installing Debian's stock **`linux-image-arm64-16k`** (`PAGESIZE=16384`) resolves it with zero guest Mesa patches.
4. **Sway stays on `WLR_RENDERER=pixman`:**
   `wlroots 0.18` `vulkan` and `gles2` renderers fail to initialize against `virglrenderer-krun` (`VK_KHR_external_memory_fd` / `EGL_EXT_image_dma_buf_import` unavailable because macOS/`virglrenderer` lacks Linux `dma-buf`). Also `99-unclassic-drm.rules` grants `MODE="0666"` to `renderD*|card*` so unprivileged `ucsess*` users do not hit `Permission denied` on `/dev/dri/card0`.
5. **`libkrun` networking (`features = 0`) & orderly shutdown (`krun_get_shutdown_eventfd`):**
   - `uc-krun` passes `features = 0` to `krun_add_net_unixstream` so Linux computes full TCP/UDP checksums over 4-byte BE length-prefixed raw Ethernet frames to `uc-egress` (`COMPAT_NET_FEATURES` enabled TX checksum offload, leaving `allowed_dns=0, allowed_tcp=0`).
   - Because `libkrun v1.19.8` exits via `libc::_exit(exit_code)` inside `krun_start_enter` (skipping `atexit()`), `uc-krun` installs a `SA_RESETHAND` `SIGTERM`/`SIGINT` handler that flushes `[UC-KRUN-AUDIO]` async-signal-safely to `stderr` before writing to `krun_get_shutdown_eventfd()`, and `vm.rs` keeps `stdin` open across `try_wait()` to avoid `krun_devices::legacy::aarch64::serial` `READ_HANG_UP` spin loops.
6. **Licensing upside vs. QEMU:**
   `libkrun` (`Apache-2.0`) + `virglrenderer`/`Mesa` (`MIT`) avoids bundling `GPLv2` `qemu-system-aarch64` if an embedded runtime later ships.

---

## 5. Implemented Seam (`SheepShaver/tools/unclassic/`)

All code remains opt-in behind `--vm-backend=krun`, `--gpu=venus`, `--vk-icd=...`, and guest `UC_ENABLE_ZINK=1`:

- [`uc-krun.c`](../../SheepShaver/tools/unclassic/krun-helper/uc-krun.c) and [`build.sh`](../../SheepShaver/tools/unclassic/applications/build.sh): isolated C launcher using `krun_set_gpu_options2`, multiport `uc.mux`/`uc.pkg`/`uc.print`/`uc.audio`, `AudioToolbox` `AudioQueueNewOutput` PCM bridge (`--audio`, `UC_KRUN_AUDIO_NULL=1`), `krun_add_net_unixstream(..., features=0, 0)`, `krun_get_shutdown_eventfd()`, and optional `UC_KRUN_PREFIX` override, codesigned with `UnClassicHelper.entitlements`.
- [`vm.rs`](../../SheepShaver/tools/unclassic/supervisor/src/vm.rs) and [`main.rs`](../../SheepShaver/tools/unclassic/supervisor/src/main.rs): added `--vm-backend=qemu|krun` (default `qemu`), `--gpu=off|venus`, `--vk-icd=auto|kosmickrisp|moltenvk`, `--gpu-shm-mb` (512 MiB floor / 2048 MiB RAM floor for Venus), `--audio` forwarding to `uc-krun`, `spawn_unix_relay`, and `SIGTERM` shutdown.
- [`keys.go`](../../SheepShaver/tools/unclassic/applications/mux/keys.go), [`main.go`](../../SheepShaver/tools/unclassic/applications/mux/main.go), and [`main_test.go`](../../SheepShaver/tools/unclassic/applications/mux/main_test.go): added `DetectVenusRenderNode` (`/dev/dri/renderD128` + `/usr/share/vulkan/icd.d/virtio_icd.json`) and `BuildAppEnv` (sets `VK_ICD_FILENAMES`, gates `GALLIUM_DRIVER=zink` behind `UC_ENABLE_ZINK=1`).
- [`provision.py`](../../SheepShaver/tools/unclassic/debian/provision.py) and [`test_debian.py`](../../SheepShaver/tools/unclassic/debian/test_debian.py): added `uc.audio` udev rule (`GROUP="audio", MODE="0660"`) and `pw-cat --record --target=auto_null` bridge in `unclassic-audio-launch.sh`, plus opt-in `--with-3d` installing `linux-image-arm64-16k`, Mesa Vulkan/GL/EGL packages, `99-unclassic-drm.rules` (`renderD*|card*`), and `vmlinuz-16k`/`initrd-16k.img` exports.

---

## 6. Live Verification Receipts

1. **Suite checks (`check.sh` after Zink gate & audio bridge):**
   - `C/C++` ASan/UBSan tests (`sessions`, `test_rfb`): passed.
   - Python `test_debian.py`: `4/4` (`OK`).
   - Go `-race` + `go vet` across all 7 modules (`egress`, `mux`, `pkgd`, `print`, `notes`, `terminal`, `volume`): `7/7` passed.
   - Rust `uc-supervisor`: `12/12` unit tests + `cargo clippy -- -D warnings` passed.
2. **`uc-supervisor --vm-backend=krun --gpu=venus --vk-icd=kosmickrisp --audio --verify-live` (source-built `libvulkan.1.dylib` prefix, `UC_KRUN_AUDIO_NULL=1`):**
   - Exited `0` in `1m51s` with `UC_SUPERVISOR_LIVE_VERIFY_PASS=1`.
   - Verified `uc-mux` (`distro="debian 13" zram=true audio=true`), `VERIFY_LIST count=7 bytes=11520`, live Flatpak `org.gnome.Calculator` install (`VERIFY_INSTALL_REPLY ok payload_bytes=1660`), `firefox` + `geany` + `org.gnome.calculator` `1228820`-byte non-blank frames (`px0=[ff, 60, 60, 60]`), resize (`VERIFY_RESIZED app=geany size=640x480`), `[UC-KRUN-AUDIO] pcm_bytes=19406848 nonzero_frames=0` (idle PipeWire silence metered cleanly), and `[UC-EGRESS-STATS] allowed_tcp=18 allowed_udp=2 allowed_dns=13 blocked_tcp=0 blocked_udp=1 blocked_dns_rebind=0`.
3. **Headless Mac OS 9.2.2 + Software Center + Firefox (`newworld-native-product-v0228`):**
   - `rom=v02.28`, `osVersion=0x0922`, `vm=on` (`architecture=coherent`), completed in `49s` (`HEADLESS_FIREFOX_PROOF_DONE=1`).
   - Firefox (`Firefox - UnClassic`) rendered Platinum-framed content (`distinct_colors=1102` over `496x388` crop), `[UC3-STATS] session=1 frames=3 traps=437 rx_bytes=2678868 frame_bytes=2359296`, and `[UC-EGRESS-STATS] allowed_tcp=26 allowed_udp=3 allowed_dns=63 blocked_tcp=0 blocked_udp=1 blocked_dns_rebind=2`.

---

## 7. Recommended Next Steps (Post-Spike)

1. Keep `--vm-backend=qemu --gpu=off` as default and keep `GALLIUM_DRIVER=zink` gated behind `UC_ENABLE_ZINK=1`.
2. Upstream or bottle a `virglrenderer-krun` + `libkrun` formula built with `libvulkan.1.dylib` (`vulkan-loader`) and `VK_KHR_portability_enumeration` so Homebrew installations support runtime KosmicKrisp/MoltenVK switching without local source builds.
3. Revisit default `GALLIUM_DRIVER=zink` only after fixing Wayland client frame presentation without `dma-buf` (either `virglrenderer`/compositor `dma-buf` support or verified `zink_kopper` `wl_shm` readback + WebGL 2.0 correctness on newer Mesa).

---

## 8. Roadmap Dependencies & Graduation Checklist

An end-to-end dependency audit of `/Users/khawkins/Documents/git/unclassic-library` (`abb8272d`) plus upstream macOS Venus tooling identified the exact host, guest, packaging, signing, and licensing blockers separating this opt-in seam from a user-selectable GPU mode in SheepStation Settings.

### 8A. Host Dependency & Relocation Matrix

| Component | Current State | Graduation Requirement |
|---|---|---|
| [`uc-krun.c`](../../SheepShaver/tools/unclassic/krun-helper/uc-krun.c) & [`build.sh`](../../SheepShaver/tools/unclassic/applications/build.sh) | Defaults to `UC_KRUN_PREFIX=/opt/homebrew/opt/libkrun` with `-Wl,-rpath`, ad-hoc codesigned (`-s -`), and omitted from `build.sh` `pins`. | Add a relocatable staging script (`stage-krun-bundle.py`, parallel to `stage-qemu-bundle.py`) that rewrites `uc-krun` to `@loader_path/krun/lib/libkrun.1.dylib`, strips `/opt/homebrew` `LC_RPATH`s, resolves all symlinks (`package-runtime.py` rejects symlinks), and includes `uc-krun` in `pins`. |
| `libkrun.1.dylib` (~8.1 MiB) + `virglrenderer` + `libepoxy.0.dylib` (~1.1 MiB) | Stock Homebrew `libkrun` hard-links `libMoltenVK.dylib` and `libepoxy.0.dylib` (no `vulkan-loader`). | Provide a reproducible CI/build recipe for `libkrun v1.19.8` statically linked against patched `virglrenderer` (`libvulkan.1.dylib` + `VK_KHR_portability_enumeration` in `vkr_dispatch_vkCreateInstance`), with `libepoxy.0.dylib` BFS-staged under `krun/lib/` at `@loader_path/libepoxy.0.dylib`. |
| `libkrunfw.5.dylib` (~23 MiB) | Only `dlopen()`ed if `krun_set_kernel` is omitted (`uc-krun.c` always passes `--kernel` via `krun_set_kernel`). | Confirm zero-`libkrunfw` boot on a clean host and omit from the bundle (saves ~23 MiB + avoids shipping a third Linux kernel). |
| `vulkan-loader` (`libvulkan.1.dylib`, ~667 KiB) | Symlinked under `/opt/homebrew/opt/vulkan-loader/lib/`. | Copy target regular file into `krun/lib/libvulkan.1.dylib` and always resolve `VK_ICD_FILENAMES` (even under `--vk-icd=auto`) to `<kit>/krun/share/vulkan/icd.d/`. |
| `MoltenVK` (~5.1 MiB) vs `KosmicKrisp` (~13.0 MiB+) | `MoltenVK` (`libMoltenVK.dylib`) links Apple frameworks only and already uses relative `"library_path"` in `MoltenVK_icd.json`. Homebrew `KosmicKrisp` hardcodes a Cellar path in `kosmickrisp_mesa_icd.aarch64.json`, links `libSPIRV-Tools` + `libzstd` + 6 X11/XCB dylibs, and requires **macOS 26+ (Metal 4)**. | Stage `MoltenVK` as universal Apple Silicon fallback; build `KosmicKrisp` headless (without X11/XCB WSI), rewrite its ICD JSON `"library_path"` to relative `../../../lib/libvulkan_kosmickrisp.dylib`, and gate auto-selection by host macOS version. *(Note: Khronos deprecated MoltenVK in 2025/2026 in favor of Vulkan 1.4-conformant KosmicKrisp for modern macOS.)* |
| [`vm.rs`](../../SheepShaver/tools/unclassic/supervisor/src/vm.rs) | `vk_icd_path()` checks only `/opt/homebrew` and `/usr/local`, and sets nothing under `--vk-icd=auto`. | Probe `<build_dir>/krun/share/vulkan/icd.d/` first so Homebrew-free user Macs work out of the box. |

### 8B. Signing, Notarization & Library Validation

- Under Apple Hardened Runtime (`--options runtime --timestamp`), macOS Library Validation blocks `libvulkan.1.dylib` from `dlopen()`ing a staged Vulkan ICD if their signatures differ. Every staged binary and dylib (`uc-krun`, `krun/lib/libkrun.1.dylib`, `libvulkan.1.dylib`, `libepoxy.0.dylib`, `libMoltenVK.dylib`, `libvulkan_kosmickrisp.dylib`) must be signed with the **same Developer ID Team ID**, rather than ad-hoc `-s -` (avoiding `com.apple.security.cs.disable-library-validation`).
- [`SheepShaver/src/MacOSX/UnClassicHelper.entitlements`](../../SheepShaver/src/MacOSX/UnClassicHelper.entitlements) (`com.apple.security.hypervisor` only) is notarization-safe, and `package-release.py` needs a runtime-tarball signing/notarization hook alongside in-bundle `UnClassicQEMU`.

### 8C. Guest Kernel, Graphics Pipeline & Flatpak Blockers

1. **16 KiB kernel provisioning bug & export image cap ([`provision.py`](../../SheepShaver/tools/unclassic/debian/provision.py)):**
   - Under `--with-3d`, `VMLINUZ=$(ls -1 /boot/vmlinuz-* | sort -V | tail -n1)` selects the `-16k` kernel ahead of the 4 KiB kernel, overwriting `vmlinuz`/`initrd.img` with duplicate 16k images. Default 4k export must explicitly exclude `*-16k`.
   - The `.boot-export.raw` staging disk is capped at `128 MiB`, which must grow (e.g. `256 MiB`) to hold both 4k and 16k kernel+initrd pairs cleanly.
2. **Wayland / `dma-buf` / `IOSurface` blob scanout & Zink:**
   - Upstream macOS Venus progress in 2025/2026 (QEMU macOS-Venus RFCs using `IOSurface` native blob scanouts + 16 KiB `BLOB_ALIGNMENT` patches) shows why `libkrun` + `virglrenderer-krun 0.10.4e` hits solid black Wayland EGL frames and broken Sway `vulkan`/`gles2` init: macOS lacks Linux `dma-buf` (`VK_KHR_external_memory_fd` / `EGL_EXT_image_dma_buf_import`). Either native `IOSurface`/blob scanout or working `zink_kopper` `wl_shm` readback + newer Mesa WebGL 2.0 is required before enabling `GALLIUM_DRIVER=zink` or unsetting `gfx.webrender.all=false` / `layers.acceleration.disabled=true` in [`firefox-user.js`](../../SheepShaver/tools/unclassic/debian/firefox-user.js).
   - Similarly, hardware video decode (`VK_KHR_video_decode`) is not exposed through layered Metal drivers (`MoltenVK`), whereas host decode uses VideoToolbox.
3. **Flatpak GPU sandbox & ICD mismatches ([`pkgd/main.go`](../../SheepShaver/tools/unclassic/applications/pkgd/main.go), [`mux/main.go`](../../SheepShaver/tools/unclassic/applications/mux/main.go)):**
   - `pkgd` enforces `--nodevice=all` without `--device=dri`, denying Flatpak apps access to `/dev/dri/renderD128`.
   - `mux` forwards host Debian's `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/virtio_icd.json` into `flatpak run`, which does not match Flatpak runtime paths (`/usr/lib/aarch64-linux-gnu/GL/default/...`), and `org.freedesktop.Platform.GL.default` ships its own Mesa version independent of Debian `25.0.7` vs `virglrenderer-krun 0.10.4e`.

### 8D. SheepStation Settings UI, Validation, Licensing & Bundle Size

- **Settings & spawn wiring:** `Installation` in `SheepStation/src-tauri/src/unclassic_mac.rs` currently stores only `{ enabled, token }`, and `unclassic_mac.rs` never passes `--vm-backend`, `--gpu`, `--vk-icd`, `--gpu-shm-mb`, or a host-to-guest `UC_ENABLE_ZINK` signal to `uc-supervisor` / `uc-mux`. (`unclassic.ts` / `hardware-pages.ts` only display passive staged text.)
- **Tar allowlist & status validation ([`unclassic_runtime.rs`](../../SheepStation/src-tauri/src/unclassic_runtime.rs)):** `validate_runtime_tar_listing` already allows `uc-krun`, `krun/*`, `debian/vmlinuz-16k`, and `debian/initrd-16k.img` (plus `verify_extracted_runtime_tree` chmods direct children of `krun/lib`), **but** `krun_backend_valid_in()` only checks `uc-krun` + `vmlinuz-16k` and must be tightened to require `initrd-16k.img`, `libkrun.1.dylib`, `libvulkan.1.dylib`, and at least one staged ICD JSON + dylib.
- **Multi-license compliance:** Adding `krun` + Venus adds **Apache-2.0** (`libkrun`, `vulkan-loader`, `MoltenVK`, `SPIRV-Tools`), **MIT** (`virglrenderer`, `libepoxy`, `Mesa`/`KosmicKrisp`), and **GPLv2** (`linux-image-arm64-16k` Complete Corresponding Source + publishing the `virglrenderer` patch) alongside `GPL-2.0-or-later`. Keep QEMU and `libkrun` as separate executables so GPLv2 and Apache-2.0 never link into one binary.
- **Bundle size & RAM impact:** Host `krun` + MoltenVK (~15 MiB) or MoltenVK + headless KosmicKrisp (~31 MiB) plus dual 16k kernel/modules inside Debian adds roughly **~85–145 MiB compressed** to the current `711.5 MB` (`678.5 MiB`) bundle (staying well under `unclassic_runtime.rs`'s 2 GiB cap). Active Venus sessions raise guest RAM from `1536 MiB` to `2048 MiB` + `>= 512 MiB` (default `1024 MiB`) GPU SHM.
