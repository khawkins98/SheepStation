# UnClassic

UnClassic runs ARM64 Linux applications inside native Mac OS 9.2.2 windows on Apple silicon Macs. Each Linux application runs in a shared Debian 13 + Flatpak appliance VM with its own private headless Wayland compositor and appears inside a Mac Toolbox window managed by a generic PowerPC wrapper (`UnclassicApp.bin`).

For the binary ABI and framed transport specification, see [`UNCLASSIC-FE67-V3-CONTRACT.md`](UNCLASSIC-FE67-V3-CONTRACT.md).

## Architecture

```text
Mac OS 9.2.2 (`UnclassicApp.bin` + `SoftwareCenter`)
        │ FE67 v3 (`[UNCLASSIC3]`) + host AF_UNIX `$NS_UNCLASSIC_DIR/uc3`
        ▼
SheepShaver ([unclassic_sessions.h](../../SheepShaver/src/include/unclassic_sessions.h), [unclassic_bridge.h](../../SheepShaver/src/include/unclassic_bridge.h))
        │ RFB 003.008 terminator, NEON BE ARGB32/RGB555 pixel conversion,
        │ ADB->X11 KeySyms, clipboard gate, egress firewall, print bridge
        ▼
Host Supervisor ([uc-supervisor](../../SheepShaver/tools/unclassic/supervisor/src/main.rs))
        │ Framed `uc.mux` + `uc.pkg` + `uc.print` virtio-serial channels
        │ QEMU (`--vm-backend=qemu`, default) or opt-in `libkrun`
        ▼
Debian 13 ARM64 VM ([provision.py](../../SheepShaver/tools/unclassic/debian/provision.py), [uc-mux](../../SheepShaver/tools/unclassic/applications/mux/main.go), [uc-pkgd](../../SheepShaver/tools/unclassic/applications/pkgd/main.go), [uc-print](../../SheepShaver/tools/unclassic/applications/print/main.go))
        └─ Per-session unprivileged user + private Sway (`xwayland disable`) + `wayvnc`
```

- **Mac OS 9 client ([calc.c](../../SheepShaver/tools/unclassic/applications/mac/calc.c), [store.c](../../SheepShaver/tools/unclassic/applications/mac/store.c)):** `UnclassicApp.bin` reads its `UPrf` v2 resource ([profile.h](../../SheepShaver/tools/unclassic/applications/mac/profile.h)), registers a single QuickDraw `GWorld` backing buffer once at `Open`, polls `Acquire`/`Present` for dirty rects, forwards ADB virtual keycodes and raw modifiers, pauses on WindowShade collapse/occlusion, and handles live resize via `inGrow`. `SoftwareCenter` lists the pre-installed + Flathub catalog over FE67 v3 (`List`/`InstallRequest`) and clones app shortcuts onto `UnClassic.dsk` ([store_clone.h](../../SheepShaver/tools/unclassic/applications/mac/store_clone.h)).
- **Emulator engine:** `UnclassicSessions` allocates dynamic graphical session slots (`1..UC3_MAX_SESSIONS`), validates every 4 KiB page of guest read/write spans via `vm_guest_buffer_host_access_ex` under Coherent Guest VM-ON (refusing LowMem, ROM, MMIO, `SheepMem`, `KernelDataAddr`, and overlapping session buffers), enforces focus grants, and re-arms across warm restarts (`Special -> Restart`).
- **Host supervisor ([rfb](../../SheepShaver/tools/unclassic/supervisor/src/rfb/mod.rs), [tight.rs](../../SheepShaver/tools/unclassic/supervisor/src/tight.rs), [pixel.rs](../../SheepShaver/tools/unclassic/supervisor/src/pixel.rs), [keys.rs](../../SheepShaver/tools/unclassic/supervisor/src/keys.rs), [vm.rs](../../SheepShaver/tools/unclassic/supervisor/src/vm.rs)):** Starts the Linux VM lazily on first session open and stops it after an idle timeout; terminates RFB (`Raw`, `CopyRect`, `Tight` + JPEG); byte-swaps little-endian pixels to big-endian `k32ARGBPixelFormat` (or RGB555 BE); translates ADB virtual keycodes to X11 KeySyms; forwards `GURL` links and `odoc` Finder drops (`InboxPut`); and routes CUPS PDF jobs (`uc.print`) into SheepStation's Prints folder.

## Setup

### SheepStation End-User Flow

1. Open **SheepStation Settings -> UnClassic Linux Runtime** and click **Install Runtime** to download and SHA-256-verify the runtime bundle into `~/Library/Application Support/SheepStation/tools/unclassic/` ([unclassic_runtime.rs](../../SheepStation/src-tauri/src/unclassic_runtime.rs)).
2. Create or select a **Mac OS 9.2.2** machine with at least **128 MB** of RAM, enable **UnClassic** in **Mac Settings**, and start the Mac ([unclassic_mac.rs](../../SheepStation/src-tauri/src/unclassic_mac.rs)).
3. Open apps from the **UnClassic** volume or install additional Flathub apps through **Software Center** (install/remove prompts require native host confirmation via Tauri).

### Developer Build & Host Verification

- Build host binaries, Go appliance daemons, and Retro68 Mac targets:
  ```sh
  SheepShaver/tools/unclassic/applications/build.sh <out-dir> <retro68-ppc-toolchain.cmake>
  ```
- Provision the Debian 13 ARM64 disk image and Flatpak catalog:
  ```sh
  python3 SheepShaver/tools/unclassic/debian/provision.py --help
  ```
- Stage runtime archives with [package-runtime.py](../../SheepShaver/tools/unclassic/package-runtime.py) and [stage-qemu-bundle.py](../../SheepShaver/tools/unclassic/stage-qemu-bundle.py).
- Run fast host checks (C++ ASan/UBSan session tests, C unit tests, Python unit tests, Go `-race` + `go vet`, and `uc-supervisor` tests + strict `clippy`):
  ```sh
  SheepShaver/tools/unclassic/check.sh
  ```

## Trust Boundary & Security

- **Mac guest scope:** All Mac OS 9 software shares access to `FE67` v3; treat Mac OS 9 and UnClassic workspaces as single-user disposable environments without secrets.
- **Network firewall ([egress](../../SheepShaver/tools/unclassic/applications/egress/)):** QEMU runs behind a host-side user-mode egress proxy blocking loopback, RFC1918/link-local, metadata endpoints, and raw DNS tunneling.
- **Flatpak sandboxing:** `uc-pkgd` applies mandatory overrides (`--nofilesystem=host`, `--nofilesystem=home`, `--nosocket=x11`, `--nosocket=session-bus`, `--nosocket=system-bus`, etc.) at install time and startup.
- **Clipboard gating:** `uc-supervisor` drops unsolicited RFB `ServerCutText` / `ClientCutText` unless explicitly armed by user Copy/Paste under the active focus grant.
- **Snapshots:** Suspend and snapshot capture/restore are disabled while UnClassic is enabled on a Mac.

## Opt-In `libkrun` + Virtio-GPU Venus 3D Backend

The default product path uses QEMU (`--vm-backend=qemu --gpu=off`). An opt-in `libkrun` + Virtio-GPU Venus seam ([uc-krun.c](../../SheepShaver/tools/unclassic/krun-helper/uc-krun.c), [vm.rs](../../SheepShaver/tools/unclassic/supervisor/src/vm.rs), [UnClassicHelper.entitlements](../../SheepShaver/src/MacOSX/UnClassicHelper.entitlements)) is present for `--vm-backend=krun --gpu=venus --vk-icd=kosmickrisp|moltenvk`:

- Boots a Debian 16 KiB page kernel (`linux-image-arm64-16k`) required by Apple Silicon `hv_vm_map` alignment for Venus GPU memory regions.
- Bridges guest PipeWire audio over a multiport `uc.audio` channel into macOS `AudioToolbox` `AudioQueueNewOutput`.
- **Exposes Venus ICD discovery (`VK_ICD_FILENAMES`) for host apps while excluding Flatpak sandboxes** and keeping `GALLIUM_DRIVER=zink` gated behind `UC_ENABLE_ZINK=1`: on `virglrenderer-krun 0.10.4e` with both `Mesa 25.0.7` and `trixie-backports` `Mesa 26.1.6`, Wayland EGL/SDL2 clients via Zink render black frames under `WLR_RENDERER=pixman` and Firefox WebGL exhibits geometry clipping due to missing host `dma-buf` / `EXT_custom_border_color` support. Relocatable `krun/` staging is handled by [stage-krun-bundle.py](../../SheepShaver/tools/unclassic/stage-krun-bundle.py).

## Known Limitations

- **Client-side window decorations:** Linux apps such as Firefox still draw inner minimize/maximize/close buttons inside the Mac Platinum window frame; use Mac OS 9 window controls / menus instead.
- **Right-click mapping:** Mac OS 9 has no native two-button mouse event; use **Control-click** for context menus inside Linux apps.
- **Snapshots & volume sharing:** Mac suspend/snapshot capture is unavailable while UnClassic is active, and host HFS volume sharing into Linux is not present.
- **3D acceleration:** Opt-in `libkrun`/Venus/Zink remains disabled by default until upstream Wayland/WebGL presentation under headless Sway works cleanly.
