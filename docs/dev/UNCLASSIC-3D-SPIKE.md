# UnClassic 3D Spike (Track 4): `libkrun` + Virtio-GPU Venus on Apple Silicon

> **Status:** Exploratory spike on isolated branch `spike/uc-venus-3d` (branched off `feat/uc-next-architecture` at `b1861a41`). Default product runtime remains `--vm-backend=qemu --gpu=off`.
> **Related docs:** [`UNCLASSIC-NEXT-ARCHITECTURE-RFC.md`](UNCLASSIC-NEXT-ARCHITECTURE-RFC.md), [`UNCLASSIC.md`](UNCLASSIC.md), [`UNCLASSIC-SETUP.md`](UNCLASSIC-SETUP.md)

## 1. Objective & Verdict

Track 4 evaluated **Option B (Virtio-GPU Venus via `libkrun` + Metal-backed Vulkan ICDs)** against the shipping **QEMU `llvmpipe`** software baseline on macOS arm64 (`Apple M5`, `macOS 27.0`), rather than QEMU VirGL/ANGLE.

**Verdict: Conditional Go (staged behind `--vm-backend=krun --gpu=venus`).**

- Venus + Zink accelerates Wayland client GLES workloads by **~3.8x** (`glmark2-es2-wayland` `507 -> 1932` / `1924`) inside a **Debian 13 arm64** appliance using unmodified Debian `mesa-vulkan-drivers` (`25.0.7-2+deb13u1`).
- End-to-end headless **Mac OS 9.2.2 (`rom=v02.28`, `osVersion=0x0922`) + Software Center + Firefox** and **`uc-supervisor --verify-live`** both pass under `--vm-backend=krun --gpu=venus`.
- Two host-packaging gaps in Homebrew `libkrun 1.19.8` (`snd=0` audio disabled; direct linkage to `libMoltenVK.dylib` instead of `libvulkan.1.dylib`) keep `qemu` as the default backend until a custom/updated `libkrun` build with `SND=1` and Vulkan-Loader linkage lands.

---

## 2. Test Environment

| Component | Measured Version / Identity |
|---|---|
| Host hardware / OS | `Apple M5`, macOS `27.0` |
| Host `libkrun` stack | `krunkit 1.3.2`, `libkrun 1.19.8`, `libkrunfw 5.6.4` (`krun_features: blk=1 net=1 gpu=1 snd=0 efi=0 map2=0`) |
| Host Vulkan ICDs | **KosmicKrisp** (`mesa 26.3.2`, `/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json`, loader `vulkan-loader 1.4.363.0`), **MoltenVK** (`molten-vk 1.4.2`) |
| Host baseline VMM | `qemu 11.0.2` (`qemu-system-aarch64`) |
| Guest OS & kernel | Debian 13 (`trixie`), 4 KiB baseline + `linux-image-arm64-16k` (`6.12.121+deb13-arm64-16k`) |
| Guest Mesa / Vulkan / Desktop | `mesa-vulkan-drivers 25.0.7-2+deb13u1`, `vulkan-tools 1.4.304.0+dfsg1-1`, Sway `1.10.1`, `wayvnc 0.9.1`, `firefox-esr 153.9.0esr` |

---

## 3. Benchmark Results (`800x600` Sway + `wayvnc`, `glmark2-es2-wayland`)

| Configuration | Guest Kernel | Guest GL Renderer | Boot Time | `glmark2` Score | `build` FPS | `texture` FPS | `shading` FPS | `conditionals` FPS | `desktop` FPS | Standalone `desktop` FPS |
|---|---|---|---|---|---|---|---|---|---|---|
| **QEMU `llvmpipe` (baseline)** | 4 KiB | `llvmpipe (LLVM 19.1.7, 128 bits)` (`OpenGL ES 3.2`) | — | **507** | 651 | 927 | 380 | 492 | 90 | — |
| **`libkrun` Venus + KosmicKrisp** | 16 KiB | `zink Vulkan 1.3(Virtio-GPU Venus (Apple M5))` (`GLES 2.0`) | `5.12s` | **1932** | 2300 | 2313 | 2056 | 2314 | 683 | 957 |
| **`libkrun` Venus + MoltenVK** | 16 KiB | `zink Vulkan 1.2(Virtio-GPU Venus (Apple M5))` (`GLES 2.0`) | `5.73s` | **1924** | 2158 | 2179 | 1963 | 2208 | 1117 | 1156 |

### Vulkan / Zink observations

- **KosmicKrisp (`mesa 26.3.2`):** Requires routing `libkrun` through `libvulkan.1.dylib` (`vulkan-loader`) instead of direct `libMoltenVK.dylib` linkage (tested via `install_name_tool` + `VK_ICD_FILENAMES`). Exposes **Vulkan `1.3.252`** (`DRIVER_ID_MESA_VENUS`) to the guest; Zink warns only on missing `fillModeNonSolid` and `EXT_custom_border_color`.
- **MoltenVK (`1.4.2`):** Works out of the box with stock Homebrew `libkrun 1.19.8`. Exposes **Vulkan `1.2.0`** (`fillModeNonSolid = true`); Zink warns on missing `logicOp`, `EXT_custom_border_color`, and `VK_EXT_depth_clip_enable`. Scores virtually identically on synthetic geometry/texture/shader passes (`1924` vs `1932`) and higher on `[desktop]` (`1117`/`1156` vs `683`/`957`).
- Both Venus configurations passed `firefox-esr --headless --screenshot` cleanly (`20146` bytes output).

---

## 4. Key Technical Findings & Architectural Gaps

1. **16 KiB guest page kernel is mandatory for Venus on Apple Silicon:**
   Apple Silicon `Hypervisor.framework` (`hv_vm_map`) requires 16 KiB alignment for host GPU/Venus memory mappings (`VIRGLRENDERER_VENUS`). Booting a 4 KiB Debian kernel under `krun_set_gpu_options2` failed on `vkCreateInstance` with `Error adding memory map: MemoryMap` and guest `[drm] *ERROR* response 0x1200 (command 0x208)`. Installing Debian's stock **`linux-image-arm64-16k`** (`PAGESIZE=16384`) resolved `MemoryMap` cleanly with zero Mesa patches.
2. **Sway stays on `WLR_RENDERER=pixman`; Wayland clients use `GALLIUM_DRIVER=zink`:**
   `wlroots` `vulkan` and `gles2` renderers both fail to initialize against `virglrenderer` Venus (`Failed to create a Vulkan renderer` due to missing `VK_KHR_external_memory_fd`, and missing `EGL_EXT_image_dma_buf_import` because macOS/`virglrenderer` lacks Linux `dma-buf`). Keeping headless Sway on `WLR_RENDERER=pixman` while exporting `GALLIUM_DRIVER=zink` and `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/virtio_icd.aarch64.json` to launched clients accelerates 3D/GL client apps while preserving `wayvnc` frame capture cleanly.
3. **`libkrun` `unixstream` netdev needs `features = 0` for `uc-egress`:**
   `uc-krun` initially passed `COMPAT_NET_FEATURES` (`NET_FEATURE_CSUM`, `NET_FEATURE_HOST_TSO4`, etc.) to `krun_add_net_unixstream`. Because `libkrun`'s `Unixstream` backend strips `virtio_net_hdr` and writes 4-byte big-endian length-prefixed raw Ethernet frames to `uc-egress`, enabling TX checksum offload left guest TCP/UDP packets with partial checksums — DHCP (`AF_PACKET`) worked (`192.168.127.2`), while `uc-egress` dropped DNS/TCP (`allowed_dns=0, allowed_tcp=0`). Passing `features = 0` makes Linux compute full checksums in-guest, restoring normal filtered egress.
4. **Orderly `libkrun` shutdown (`krun_get_shutdown_eventfd` + keeping console stdin open):**
   Closing `uc-krun`'s `stdin` pipe before `try_wait()` caused `krun_devices::legacy::aarch64::serial` to spin on `IN | READ_HANG_UP from source: 0`. Keeping `stdin` open across `try_wait()` and handling `SIGTERM`/`SIGINT` via `krun_get_shutdown_eventfd()` produced clean ACPI/PSCI guest shutdown (`reboot: Restarting system`).
5. **Audio parity gap (`snd=0`) in Homebrew `libkrun 1.19.8`:**
   `krun_has_feature(KRUN_FEATURE_SND)` returns `0` in Homebrew `libkrun 1.19.8`. `uc-krun` wires `krun_set_snd_device(ctx, true)` conditionally when `KRUN_FEATURE_SND == 1`, so `--vm-backend=krun` currently runs without `virtio-snd` until `libkrun` is built with `SND=1`.
6. **Licensing upside vs. QEMU:**
   `libkrun` (`Apache-2.0`) + `virglrenderer`/`Mesa` (`MIT`) avoids bundling `GPLv2` `qemu-system-aarch64` if SheepStation later ships an embedded UnClassic runtime.

---

## 5. Implemented Seam (`spike/uc-venus-3d`)

All code remains strictly opt-in behind `--vm-backend=krun` and `--gpu=venus`:

- [`uc-krun.c`](../../SheepShaver/tools/unclassic/krun-helper/uc-krun.c) and [`build.sh`](../../SheepShaver/tools/unclassic/applications/build.sh): isolated C launcher using `krun_set_gpu_options2(VIRGLRENDERER_VENUS | VIRGLRENDERER_NO_VIRGL, shm_bytes)`, `krun_add_virtio_console_multiport` (`uc.mux`, `uc.pkg`, `uc.print`), `krun_add_net_unixstream(..., features=0, 0)`, and `krun_get_shutdown_eventfd()`, signed with `UnClassicHelper.entitlements` (`com.apple.security.hypervisor`).
- [`vm.rs`](../../SheepShaver/tools/unclassic/supervisor/src/vm.rs) and [`main.rs`](../../SheepShaver/tools/unclassic/supervisor/src/main.rs): added `--vm-backend=qemu|krun` (default `qemu`), `--gpu=off|venus`, `--gpu-shm-mb` (512 MiB floor / 2048 MiB RAM floor for Venus), `spawn_unix_relay` bridging `uc.pkg`/`uc.print` Unix listeners onto `libkrun` multiport socketpairs, and `SIGTERM` orderly shutdown.
- [`keys.go`](../../SheepShaver/tools/unclassic/applications/mux/keys.go) and [`main.go`](../../SheepShaver/tools/unclassic/applications/mux/main.go): added `DetectVenusRenderNode` (`/dev/dri/renderD128` + `virtio_icd.aarch64.json`) and `BuildAppEnv` (`GALLIUM_DRIVER=zink`, `VK_ICD_FILENAMES`).
- [`provision.py`](../../SheepShaver/tools/unclassic/debian/provision.py) and [`test_debian.py`](../../SheepShaver/tools/unclassic/debian/test_debian.py): added opt-in `--with-3d` installing `linux-image-arm64-16k`, Mesa Vulkan/GL/EGL packages, and `99-unclassic-drm.rules`, plus exporting optional `vmlinuz-16k` / `initrd-16k.img`.

---

## 6. Live Verification Receipts

1. **Suite checks (`check.sh`):**
   - `C/C++` ASan/UBSan tests: passed.
   - Python `test_debian.py`: `4/4` (`OK`).
   - Go `-race` + `go vet` across all 7 modules (`egress`, `mux`, `pkgd`, `print`, `notes`, `terminal`, `volume`): `7/7` passed.
   - Rust `uc-supervisor`: `12/12` unit tests + `cargo clippy -- -D warnings` passed.
2. **`uc-supervisor --vm-backend=krun --gpu=venus --verify-live`:**
   - Exited `0` in `1m24s` with `UC_SUPERVISOR_LIVE_VERIFY_PASS=1`.
   - Verified `uc-mux` (`distro="debian 13" zram=true audio=true`), `VERIFY_LIST count=7 bytes=11520`, live Flatpak `org.gnome.Calculator` install (`VERIFY_INSTALL_REPLY ok payload_bytes=1660`), `firefox` + `geany` + `org.gnome.calculator` `1228820`-byte non-blank frames (`px0=[ff, 60, 60, 60]`), resize (`VERIFY_RESIZED app=geany size=640x480`), `[UC-EGRESS-STATS] allowed_tcp=21 allowed_udp=1 allowed_dns=13 blocked_tcp=0 blocked_udp=1 blocked_dns_rebind=0`, and clean `reboot: Restarting system` console shutdown.
3. **Headless Mac OS 9.2.2 + Software Center + Firefox (`newworld-native-product-v0228`):**
   - `rom=v02.28`, `osVersion=0x0922`, `vm=on` (`architecture=coherent`), completed in `49s` (`HEADLESS_FIREFOX_PROOF_DONE=1`).
   - Firefox (`Firefox - UnClassic`) rendered Platinum-framed content with `distinct_colors=1102` over `496x388` crop, `[UC3-STATS] session=1 frames=3 traps=437 rx_bytes=2678868 frame_bytes=2359296`, and `[UC-EGRESS-STATS] allowed_tcp=26 allowed_udp=3 allowed_dns=63 blocked_tcp=0 blocked_udp=1 blocked_dns_rebind=2`.

---

## 7. Recommended Next Steps (Post-Spike)

1. Build `libkrun` + `libkrunfw` from source (or CI bottle) with **`SND=1`** and **`libvulkan.1.dylib`** (`vulkan-loader`) linkage so `virtio-snd` and runtime ICD selection (`KosmicKrisp` vs `MoltenVK`) work without `install_name_tool`.
2. Re-measure video playback (e.g. VLC) and Firefox WebGL/canvas workloads under `KosmicKrisp` (`1.3`) vs `MoltenVK` (`1.2`) once `SND=1` is available, and determine whether MoltenVK `logicOp`/`depth_clip_enable` warnings cause visual artifacts.
3. Evaluate upstreaming or carrying `libkrun` packaging only after PR `#116` lands on `main`.
