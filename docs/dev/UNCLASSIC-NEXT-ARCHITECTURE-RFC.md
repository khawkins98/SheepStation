# UnClassic, reconsidered

> **Status:** Draft RFC — hardened after codebase and upstream red-team review; display transport and GPU configurations remain unmeasured.
> **Date:** 2026-12-14
> **Baseline branch inspected:** `feat/uc-expanded-workspace` @ `841b442e`
> **Target branch:** `feat/uc-next-architecture`
> **Related docs:** [UNCLASSIC.md](UNCLASSIC.md), [UNCLASSIC-SETUP.md](UNCLASSIC-SETUP.md)

**I would build UnClassic as a Classic Mac application runtime backed by a small Linux application server.** Keep Linux responsible for running modern software, Mac OS 9 responsible for the desktop experience, and macOS responsible for providing the machine resources.

The most important simplification is to change the unit of integration from a Linux window to **an application session with a private display**.

That decision eliminates a surprising amount of engineering.

I would also keep QEMU for now, retain QuickDraw, adopt Flatpak, and investigate a considerably shorter route to hardware-accelerated OpenGL.

## 1. Where the previous plan got over-engineered

There are five sources of accidental complexity.

| Previous assumption | My recommendation |
|---|---|
| Every application needs a bespoke integration | Every application implements the same session contract |
| Linux needs one shared desktop whose windows are extracted individually | Give each running application a private virtual display |
| SheepStation needs a new compositor to display modern applications | Let QuickDraw continue doing window composition |
| A credible GPU requires Venus, Zink and Metal 4 | Investigate VirGL over ANGLE and Metal first |
| SheepStation must manage Linux package installation itself | Delegate installation, dependencies and updates to Flatpak |

### The prototype is already closer than it looks

I inspected the actual `feat/uc-expanded-workspace` checkout at `841b442e`. It has progressed substantially beyond the original calculator experiment.

It already has:

- One Linux VM serving multiple applications.
- Per-application compositor and user isolation.
- Native Classic Software Center and Finder integration.
- A common PowerPC executable, `UnclassicApp.bin`, configured through `UPrf` resources.
- Retained QuickDraw images, cooperative event handling and focus generations.

Those are good architectural decisions.

The problem is that application identity has leaked into almost every layer. Adding Writer means changing package assembly, boot profiles, channel assignments, launch validation, VM memory sizing, menu configuration and Classic resources.

**Installing a new application should change data, with no change to SheepStation's executable code or Linux boot topology.**

### The sentinel compositor solves the wrong problem first

The proposed sentinel-keyed compositor is clever, particularly for Retina rendering. But it would create another window composition system inside an emulator that already has one.

In [video_sdl3.cpp](../../shared/SDL/video_sdl3.cpp), VNC receives the staging surface before SDL draws the final texture and cursor. Console snapshots are sampled separately in `sample_console_frame_locked`. The ATI Metal implementation is a guest graphics renderer with its own synchronization and readback responsibilities.

An overlay introduces a second answer to what is currently visible on the Mac screen.

That affects screenshots, VNC, menu tracking, window dragging, occlusion, cursor ordering, damage tracking and automated tests.

I would postpone that entire problem until measurements demonstrate that QuickDraw cannot deliver the desired experience.

---

## 2. The architecture I would build

### One Linux appliance, many independent application displays

```text
                    SheepStation on macOS
         ┌─────────────────────────────────────┐
         │ Tauri / Rust                        │
         │ Approval UI, egress proxy, RFB, VM  │
         └──────────┬──────────────────┬───────┘
                    │                  │
        ┌───────────▼────────┐   ┌─────▼──────────────────────┐
        │ SheepStation       │   │ Linux application VM       │
        │ Machine            │   │ QEMU / HVF / ARM64         │
        │                    │   │                            │
        │ Mac OS 9.2.2       │   │ Flatpak + Flathub + zram   │
        │                    │   │ Session & pkg daemons      │
        │ Software Center    │   │                            │
        │                    │   │ Firefox                    │
        │ ┌────────────────┐ │   │ └ Private Sway + wayvnc    │
        │ │ Firefox        │◄├───┤   (/dev/vport* or MUX)     │
        │ └────────────────┘ │   │ LibreOffice                │
        │ ┌────────────────┐ │   │ └ Private Sway + wayvnc    │
        │ │ LibreOffice    │◄├───┤                            │
        │ └────────────────┘ │   │ Persistent qcow2 + fstrim  │
        │                    │   │                            │
        │ QuickDraw → SDL3   │   │ virtio-snd → CoreAudio     │
        └────────────────────┘   └────────────────────────────┘
```

There is no Linux desktop visible to the user. There is no second macOS application window. There is no general-purpose remote desktop interface.

The user double-clicks Firefox in Finder. A Platinum window opens. Firefox runs inside it.

### A. Keep the VM boring

My concrete production candidate would be:

| Component | Choice |
|---|---|
| Virtual machine | QEMU `aarch64`, HVF, direct kernel boot |
| Linux | Minimal Debian 13 ARM64 (or Fedora if newer graphics/Mesa prove necessary) |
| System lifecycle | systemd, narrow `unclassic-sessiond` and `unclassic-pkgd` services, `zram` (`zstd`) |
| Application distribution | Flatpak, Flathub, AppStream (with host-enforced overrides) |
| Application display | Headless Sway (`wlroots`) per running application |
| Display transport | `wayvnc >= 0.9` / `neatvnc >= 0.9`, private RFB over framed/dedicated `virtio-serial` |
| Audio | PipeWire, `virtio-snd`, QEMU CoreAudio backend (playback-only) |
| Storage | Replaceable read-only system image + persistent `qcow2` (or raw `virtio-blk`/`virtio-scsi`) with `discard=unmap,detect-zeroes=unmap` + `fstrim` |
| Initial graphics | Pixman and Mesa software rendering |
| Accelerated graphics candidate | VirGL, ANGLE, Metal (via isolated feasibility spike) |

Debian is my preference for a long-lived, uninteresting appliance. Fedora is perfectly defensible if newer graphics components prove necessary. Flatpak makes this a much less consequential choice than it was under the Alpine package model.

Retain the HVF QEMU direct-kernel boot model (now supervised natively by [vm.rs](../../SheepShaver/tools/unclassic/supervisor/src/vm.rs) and provisioned by [provision.py](../../SheepShaver/tools/unclassic/debian/provision.py)). It already understands HVF, direct kernel boot, private inherited sockets and independent process lifetimes. Switching to `libkrun-efi` buys insufficient immediate value to justify replacing this working foundation, though keeping the guest/Mac protocol transport-agnostic preserves it as a future option.

#### Storage, memory, and warm-restart lifecycle

- **Sparse space reclamation & backups:** On APFS, raw sparse images never shrink when Flatpak updates or prunes OSTree objects. Use `qcow2` (or `virtio-blk`/`virtio-scsi`) configured with `discard=unmap,detect-zeroes=unmap` plus periodic/idle `fstrim` inside Linux so deleted objects reclaim host SSD space. Mark the Linux system image, persistent data disk, and caches with `NSURLIsExcludedFromBackupKey` so OSTree and browser caches do not bloat Time Machine or iCloud backups.
- **Swap compression:** Enable guest `zram` (`zstd`) so 2–4 GiB of VM RAM accommodates 3–4 concurrent per-app Sway/Wayland sessions without sudden OOM kills.
- **Lazy startup & Mac warm restarts:** Always pass a deterministic per-VM runtime control directory (`NS_UNCLASSIC_DIR`) to `SheepShaver` at Mac launch even while the Linux VM is stopped, and remove [unclassic_mac.rs](../../SheepStation/src-tauri/src/unclassic_mac.rs)'s startup refusals for attached `exchange_disk` volumes or non-Guest-Tools optical media. Start QEMU and the Rust supervisor lazily when Mac OS 9 first opens Software Center or invokes `List`/`Open`, keep it warm while sessions remain open, and shut it down after an idle timeout.
- **Re-arm across warm restarts (implemented in Milestone 1):** Previously [unclassic_sessions.h](../../SheepShaver/src/include/unclassic_sessions.h) set `pair_sealed = true` in `reset()`, permanently disabling UnClassic after `Special → Restart` until SheepShaver exited. As of Milestone 1, `EmulOpResetGuestServices()` retires open sessions cleanly and **re-arms** the session table (`pair_sealed` retired) for fresh handshakes across Mac warm restarts.

### B. Treat Flathub as the application store

Keep the native Classic Software Center. It is one of the most distinctive parts of the existing design.

Replace the host-side package assembly machinery with an out-of-band host-supervised workflow backed by AppStream and `libflatpak`:

1. Open **Software Center** in Mac OS 9.
2. Browse categories, search and inspect application descriptions (including Flathub verification badge and requested permissions).
3. Choose **Install**. `FE67` `InstallRequest(app_id)` is accepted **only** while the Mac VM holds host foreground focus (`GuestFocusGate`, matching [guest_settings.rs](../../SheepStation/src-tauri/src/guest_settings.rs)).
4. **SheepStation (Tauri) presents a native macOS confirmation sheet** showing app identity, Flathub publisher verification status, and the effective permissions remaining after policy stripping. An unconfirmed Classic `FE67` call can never trigger an install.
5. Upon macOS user approval, the least-privilege Linux daemon (`unclassic-pkgd`) installs the app and runtime via `libflatpak` and immediately re-applies the mandatory `flatpak override --system` sandbox restrictions.
6. The host/Linux AppStream helper returns pre-quantized Classic icon resources (`ICN#`/`icl8`/`ics#`/`ics8` + `-16455`) over `FE67`, Software Center writes the local Finder shortcut immediately, and double-clicking launches the app without restarting either machine.

Flatpak already provides the repository, architecture filtering, dependency management, transactional updates and application metadata that the prototype is gradually recreating. Its [command reference](https://docs.flatpak.org/en/latest/flatpak-command-reference.html) and [libflatpak API](https://docs.flatpak.org/en/latest/libflatpak-api-reference.html) cover the underlying operations. Because Mac OS 9 has no PNG/SVG decoder for AppStream icons, icon quantization into the Classic 8-bit Apple CLUT must remain on Linux/host before transferring ready-to-write resource payloads.

Expose three catalogue categories:

- **Recommended** for tested applications with polished integration.
- **Available** for compatible ARM64 packages that have not been individually evaluated.
- **Experimental** for applications requiring XWayland, GPU support or unusual permissions.

An application is represented by a catalogue record containing its package identity, pre-quantized Classic icon suite, display name, approved permissions and optional integration hints. No per-app Python launcher, no new boot profile and no rebuilding the Linux image.

### C. Keep application displays private

This is the decision I feel most strongly about.

**One Linux VM, one private graphical session per running application.**

For example:

```text
Firefox
  ├─ private application identity and home
  ├─ private D-Bus session and portals
  ├─ private headless Sway output (xwayland disable)
  └─ wayvnc

LibreOffice
  ├─ private application identity and home
  ├─ private D-Bus session and portals
  ├─ private headless Sway output (xwayland disable)
  └─ wayvnc
```

Each application gets a maximized, borderless main view. Its dropdowns, context menus, tooltips, secondary windows and save dialogs remain inside that display. Mac OS 9 owns the surrounding window.

This sidesteps most of the difficult problems with extracting individual Wayland surfaces from a shared compositor. A file chooser, for example, might belong to a portal process with a different PID; a popup might be a separate Wayland surface. A shared compositor requires a reliable ownership model for all of them, whereas a private output naturally contains the entire interaction.

Retain private users and lifecycle boundaries with a persistent home per installed application. A system-wide Flatpak installation shares runtimes without sharing homes.

#### XWayland socket containment & WindowShade capture throttling

- **Disable XWayland by default (`xwayland disable`):** Sway manages XWayland internally without exposing `-nolisten local`, leaving abstract sockets (`@/tmp/.X11-unix/X<n>`) reachable across processes sharing a Linux kernel network namespace (letting a networked app like Firefox connect to and keylog another XWayland session). Force `xwayland disable` for all `Recommended`/`Available` apps; run any opted-in `Experimental` XWayland session inside its own isolated `PrivateNetwork=yes` namespace (or disallow running concurrently with networked apps).
- **WindowShade & occluded capture pause:** Because RFB is pull-based, when a Classic proxy window is collapsed (WindowShade) or its QuickDraw visible region is empty (`EmptyRgn(visRgn)`), the Classic client stops requesting updates and pauses RFB `FramebufferUpdateRequest`. Unfocused/background sessions can similarly be throttled to ~2 fps, cutting idle Sway/Mesa/QEMU CPU and battery draw to near-zero.

### D. Replace the custom capture stack with a standard display protocol

The most interesting off-the-shelf component here is **[wayvnc](https://manpages.debian.org/trixie/wayvnc/wayvnc.1.en.html)**.

It attaches to headless `wlroots` compositors, captures an output, creates virtual input devices and serves clients through Unix sockets (`--unix-socket`). That retires most of the custom Wayland protocol, keyboard injection, damage acquisition and frame encoding in `waylinux/`.

Use a deliberately narrow subset of [RFB](https://www.rfc-editor.org/rfc/rfc6143.html):

- Raw incremental framebuffer rectangles.
- Negotiated 32-bit pixel format.
- Pointer and keyboard events.
- Cursor shape updates where supported.
- Resize negotiation (`SetDesktopSize` / `ExtendedDesktopSize`).
- Explicitly host-gated text clipboard only (`ServerCutText`/`ClientCutText` filtered; see below).

#### Concrete transport, input, resize, and pixel hardenings

1. **Framed or dedicated `virtio-serial` transport (`vhost-vsock` unavailable on macOS):** On QEMU HVF for macOS, `vhost-vsock-pci` is Linux-KVM-only, while `wayvnc` listens on a Unix socket inside Linux rather than `/dev/vport*` directly. A lightweight Linux session daemon must bridge `wayvnc --unix-socket` to QEMU `virtio-serial`. Because raw `virtio-serial` ports lack TCP FIN/RST framing, reusing a pooled raw port after a mid-frame crash poisons the next session's `RFB 003.008` stream. Either **bind one dedicated `virtio-serial` port per active slot** and flush/reset on `VIRTIO_CONSOLE_PORT_OPEN` host disconnects, **or wrap streams in a tiny `(channel_id, epoch, flags, len, payload)` MUX** so every session launch bumps `epoch` and drops stale pre-epoch bytes cleanly.
2. **Pin `wayvnc >= 0.9` / `neatvnc >= 0.9` & dynamic resize:** `wayvnc` supports dynamic `SetDesktopSize` only on `HEADLESS-*` outputs and requires clients to echo server-assigned `ExtendedDesktopSize` screen IDs rather than inventing ID `0`. The host Rust RFB terminator must handle screen IDs correctly and test resize directly in Milestone 1.
3. **RFB clipboard quarantine:** Upstream `wayvnc` has no option to disable `wlr-data-control` clipboard mirroring. To preserve §2.H's explicit-only clipboard rule, the **host Rust RFB terminator must silently drop unsolicited `ServerCutText` (type 3) and block `ClientCutText` (type 6)** outside user-triggered Mac Copy/Paste operations.
4. **ADB KeyCode → X11 KeySym mapping & stuck-modifier sweep:** Mac `EventRecord` supplies MacRoman `charCode` mutated by `Option` dead-keys. Never map `charCode` to RFB `KeyEvent`; translate **ADB virtual keycode + raw modifier bits** (`Cmd ↔ Ctrl`, matching `shared/SDL/keycodes`) to X11 KeySyms. Whenever Classic enters `MenuSelect`, loses focus (`activateEvt`/`suspendEvt`), or detaches, emit synthetic RFB `KeyUp` for all held modifiers and `PointerUp` so Linux never sticks `Shift`/`Ctrl`/mouse buttons.
5. **Host pixel normalization & 16bpp handling:** Linux little-endian `XRGB8888`/`BGRA8888` differs from Mac big-endian `k32ARGBPixelFormat` (`0xFF, R, G, B` bytes). Perform AArch64 NEON `rev32` byte-swapping in the host Rust terminator before passing dirty rectangles toward guest RAM. When Mac OS 9 runs at 16bpp (`Thousands`), either down-convert to `RGB555 BE` on the host (avoiding slow PPC QuickDraw dithering) or surface a clear UI notice.

A small Rust companion terminates RFB, enforces frame bounds, normalizes pixels, filters clipboard traffic, and holds the latest composed surface per session. There is no externally listening VNC server and no dependency on `libvncserver`.

### E. Make FE67 a control interface with bulk transfer

This is where the custom engineering effort belongs — while fixing a critical Coherent VM-ON trap in the original draft.

The earlier Milestone 0 [unclassic_sessions.h](../../SheepShaver/src/include/unclassic_sessions.h) transport returned 12 bytes per ordinary read (or 24 bytes in the Firefox `groupStub`), requiring up to 65,536 crossings for a raw `512×384×32` image. Earlier drafts considered an emulator-owned 4 KiB transfer mailbox in `SheepMem`; however, codebase inspection shows why that breaks:

1. **`SheepMem` fails for PPC apps under Coherent Guest VM-ON:** `SheepMem` (`0x50510000`, 512 KiB shared globally) is not mapped in guest Nanokernel HTAB/BATs for PPC user processes under `MSR[DR]=1` (and [UI-INTROSPECTION.md](../../SheepShaver/docs/UI-INTROSPECTION.md) explicitly retired `SheepMem` guest output routes).
2. **Global mailbox races & Mixed Mode overhead:** A shared mailbox across concurrent Classic apps creates cross-app aliasing races if an app yields mid-transfer, and a 4 KiB mailbox at `1024×768×32bpp` still takes 768 `FE67` traps + 768 Mixed Mode 68k↔PPC crossings + 768 copies per frame.

Instead, reuse **SheepShaver's proven safe bulk-write mechanism** already used by `OP_GET_SCRAP` ([emul_op.cpp](../../SheepShaver/src/emul_op.cpp)) and `vm_guest_buffer_host_access_ex`:

- **Guest-registered buffer + host page-wise validation:** `UnclassicApp.bin` allocates its own per-app `GWorld` pixel buffer (`NewPtrClear`, backed in guest virtual memory) and registers `(guest_base, byte_len)` with its session once at `Open`.
- **Single-trap dirty-rect direct write:** During `Acquire`, the host validates that every destination scanline lies strictly within that session's registered buffer, **explicitly refuses** `ROM`, `MMIO`, `SheepMem`, `KernelDataAddr`, and LowMem (`< 0x2000`), and writes **only changed dirty rectangles** directly into the guest `GWorld` page-by-page across discontiguous 4 KiB pages via `vm_guest_buffer_host_access_ex(..., VMGB_ACCESS_WRITE, ...)`.
- **No `Receiver.staging` double-copy:** Writing dirty rects straight into the retained `GWorld` during synchronous `FE67` execution eliminates the retired `receive.h` second 4 MB framebuffer (`Receiver.staging`) and halves client RAM.
- **Result:** **1 `FE67` trap per frame** instead of 192–768, zero cross-app aliasing, and native Coherent VM-ON safety.

Introduce a **transport-agnostic, versioned `FE67` session ABI** (keeping RFB, `wayvnc`, and QEMU invisible to Classic code so VM backends remain swappable):

| Operation | Purpose |
|---|---|
| `List` | Enumerate approved / installed applications |
| `InstallRequest` | Forward focus-gated install request to host confirmation sheet |
| `Open` | Launch session and register per-app `GWorld` backing buffer `(addr, len)` |
| `Acquire` | Write latest coalesced dirty rects into registered buffer and return damage rects + revision |
| `Present` | Acknowledge completed QuickDraw update |
| `Focus` | Acquire or release input ownership (with modifier-release sweep) |
| `Input` | Send validated ADB keycode / modifier / pointer events |
| `Resize` | Request new display geometry (`inGrow`), re-registering buffer as needed |
| `ClipboardOp` | Explicit UTF-8 ↔ Scrap Manager Copy/Paste on user shortcut/menu |
| `Pause` | Suspend/resume capture on WindowShade collapse or empty `visRgn` |
| `Close` | Request graceful shutdown / retire session |

On the Classic side ([wrapper.h](../../SheepShaver/tools/unclassic/applications/mac/wrapper.h), [calc.c](../../SheepShaver/tools/unclassic/applications/mac/calc.c), [web.r](../../SheepShaver/tools/unclassic/applications/mac/web.r)):

- Increase `UnclassicApp.bin`'s `SIZE` partition in `web.r` from `6 MiB` to **`16–24 MiB`** so larger windows (`1024×768`, `1280×800`) never hit `memFullErr` even if Classic allocates a resizable `GWorld`.
- Enforce QuickDraw's `< 0x4000` `rowBytes` ceiling (max 4,095 px wide at 32bpp).
- Preserve all core loop invariants: no blocking I/O on the emulation thread, bounded work between `WaitNextEvent` calls, one active input grant, generation checks across launch/close/resize/restart, coalesced changes while busy, and QuickDraw handling clipping, exposure, and overlapping windows.

**The existing SDL3, Metal, VNC and console sampling paths remain unchanged.**

### F. Let Mac OS 9 create its own applications

Remove host Rust HFS+ image manufacturing and the disposable Gallery disk (`UDsk`). Install two things once through Guest Tools:

- **UnClassic Software Center**
- **`UnclassicApp.bin`** (the shared PowerPC generic launcher template)

When the user installs an app, Software Center uses the Classic File Manager and Resource Manager to copy `UnclassicApp.bin` onto the ordinary Mac disk and populate its metadata:

- **`'UPrf'` #128:** Opaque installation ID (`app_id`) plus declarative capability/menu flags. Host always resolves `app_id` against its approved local installation registry; editing a resource fork never grants additional authority.
- **Finder icons & `Desktop DB` hygiene:** Because Mac OS 9 lacks PNG/SVG decoders, the host/Linux AppStream helper supplies pre-quantized `ICN#`, `ics#`, `icl8`, and `ics8` resource bytes over `FE67`. To avoid Finder `Desktop DB` icon collisions across cloned stubs, either assign unique deterministic Creator Codes from a reserved host-tracked range (`U000`–`UZZZ`) with `BNDL`/`FREF` + `-16455` + `PBDTAddAPPL` + `FlushVol` + parent folder mod-date bump, or keep `kHasCustomIcon` + `-16455` primary until document association requires distinct Creators.
- **Upgrading cloned stubs cleanly:** Users may eventually scatter 15+ cloned UnClassic stubs across their Mac disk, where future Guest Tools updates won't touch them. Keep `FE67` backward-compatible via explicit protocol version negotiation in `Open`, **and** let Software Center detect an outdated `UnclassicApp.bin` template version and atomically refresh cloned launchers' data forks + `cfrg` while preserving `'UPrf'` and custom icons.

This preserves individual Classic processes, Finder icons, Application Menu switching, `Cmd+Q` and native menu ownership while eliminating Gallery disk conflicts with optical and Exchange media.

### G. Keep menus honest

Trying to reconstruct an arbitrary GTK, Qt or Electron menu hierarchy as a native Mac OS 9 menu bar is an enormous integration project.

Provide a native common shell:

- Apple menu and About.
- File, including Close and Quit.
- Edit, including standard clipboard operations.
- Window.
- Application-specific shortcuts when supported.

Leave application-specific controls inside the application. A reviewed Firefox profile can add Command-L and Command-R; a Writer profile can add Save and Print. These should be optional declarative mappings.

Menu tracking must temporarily suspend input forwarding, flush synthetic key/button releases so modifiers don't stick, and tolerate stalled drawing. The current [Classic event handler](../../SheepShaver/tools/unclassic/applications/mac/calc.c) already handles the suspension core.

### H. Audio, clipboard, files, and Milestone 2 Classic polish

- **Audio:** Route playback cleanly through standard VM audio (`Linux app → PipeWire → virtio-snd → QEMU CoreAudio → macOS speakers`), keeping QEMU's playback-only stream config and microphone capture disabled.
- **Clipboard:** Bridge text strictly on explicit user Copy/Paste (`Cmd+C`/`Cmd+V` or Edit menu) for the focused app, converting UTF-8 ↔ Classic Scrap Manager formats while respecting SheepStation's clipboard-sharing setting and filtering out `wayvnc`'s background `ServerCutText`/`ClientCutText`.
- **Files:** Keep an explicit document exchange folder or host-staged transfer (`~/Shared`) as the standard user path; never hand an online browser write access to the Mac OS 9 startup volume.
- **High-leverage Milestone 2 Classic hooks (low incremental cost once §2.E–§2.F are in place):**
  - **Finder drag-and-drop (`odoc`) & browser `GURL` handoff:** Opening a dropped file stages a read/write copy into a quarantined per-app `~/Inbox` folder (`virtio-fs` / staged copy, never exposing the whole Mac disk); `GURL` validates strictly `http:`/`https:` schemes so links clicked in Classilla or Eudora open in UnClassic Firefox.
  - **Host CUPS `lp` printing reuse:** Pipe guest PDF print jobs over a private `virtio-serial` printer endpoint (never loopback `10.0.2.2`, which the egress proxy blocks) straight into SheepStation's existing host print pipeline ([printer.rs](../../SheepStation/src-tauri/src/printer.rs), saving PDFs or invoking macOS `lp`).
  - **Platinum theming & crisp 1× text:** Inject read-only `platinum.css` rules into Flatpak `~/.config/gtk-3.0`/`gtk-4.0` overrides and set `FREETYPE_PROPERTIES="truetype:interpreter-version=35"` (grayscale/crisp hinting without LCD subpixel fringing) so 1× QuickDraw windows feel authentically Mac OS 9.

---

## 3. Why this is simpler, and what it trades away

### The 3D opportunity — and why `VirGL → ANGLE → Metal` must stay an isolated spike

Instead of making `libkrun` + Venus + KosmicKrisp (macOS 26+ Metal 4) a Day-1 prerequisite, investigate a shorter OpenGL path on QEMU first:

```text
Linux OpenGL application
        ↓
Mesa VirGL
        ↓
virtio-gpu-gl-pci
        ↓
virglrenderer → ANGLE → Metal → Apple GPU
```

[UTM's Linux graphics docs](https://docs.getutm.app/guest-support/linux/#graphics-acceleration) and [macOS renderer docs](https://docs.getutm.app/preferences/macos/) show VirGL over ANGLE/Metal in production across broader macOS versions, and [milesbuckton/homebrew-qemu-virgl](https://github.com/milesbuckton/homebrew-qemu-virgl) provides a useful feasibility lead.

**Verified macOS caveats that keep this strictly a measured spike before commitment:**

1. **No native macOS `egl-headless`:** Upstream QEMU `ui/egl-headless.c` depends on Linux DRM/GBM (`/dev/dri/renderD*`, `dma-buf`), which do not exist on macOS. Running VirGL on macOS requires patched QEMU/UTM ANGLE-on-Metal offscreen `IOSurface`/Cocoa plumbing and `-accel hvf,ipa-granule-size=0x1000`.
2. **ANGLE capability & Electron pitfalls:** Documented ANGLE-on-Metal caps (~OpenGL 2.1 compat / ES context limits) can trip Chromium/Electron (`EGL_BAD_ATTRIBUTE`) or force GTK4 `ngl` fallbacks to `llvmpipe`.
3. **Readback remains bounded by `wayvnc` + `CopyBits`:** Even with GPU rendering, `sway` (`WLR_RENDERER=gles2`) + `wayvnc` still incurs Metal → `glReadPixels` → guest RAM → RFB → QuickDraw `CopyBits`. The concrete win is unlocking hardware WebGL, creative viewports, and casual OpenGL games inside the guest while keeping `llvmpipe` / `pixman` fallback clean. At `800×600`, 32-bit, 30 fps, raw full-frame bandwidth is already 57.6 MB/s (230.4 MB/s at 2×) — measure the entire pipeline before deciding whether QuickDraw stays sufficient.

Keep [Venus](https://docs.mesa3d.org/drivers/venus.html) + [KosmicKrisp](https://docs.mesa3d.org/drivers/kosmickrisp.html) (conformant Vulkan 1.4 over Metal 4, macOS 26+) in reserve as an optional future backend behind the same transport-agnostic `FE67` ABI if VirGL/ANGLE stalls.

### Why I would reject the other architectures

| Alternative | Assessment |
|---|---|
| Native macOS applications via ScreenCaptureKit | Excellent native performance, but screen-recording consent, input control, focus, application ownership and duplicate host windows make seamless embedding difficult. |
| A macOS-hosted Wayland compositor | Beautiful in principle. SheepStation inherits Wayland protocol implementation, buffer transport, synchronization and substantial toolkit compatibility work. |
| Apple's Virtualization.framework | Strong choice for a CPU-only appliance. Built-in audio and sockets are attractive. There is no equivalent established turnkey Linux VirGL path in its documented standard devices. |
| `libkrun` / `krunkit` | Attractive for lightweight Vulkan/Venus VMs (`Apache-2.0`), though missing macOS `virtio-snd` out of the box and heavier to pair with desktop display protocols today. Keep behind the backend seam. |
| Containers | Useful inside Linux, especially through Flatpak. macOS still needs a Linux kernel to run ordinary Linux applications. |
| RDP / WSLg-style integration | Capable, particularly for true remote application windows. Considerable protocol, compositor and client infrastructure for the experience being targeted. |
| Xvnc with a minimal window manager | Simpler legacy fallback, but weaker modern Wayland toolkit future-proofing. |
| A BSD guest | No compelling advantage over Linux for this application catalogue. |

### The honest compromises

1. **One Classic window represents an application session.** Secondary documents or detached dialogs stay inside that private display initially; independent multi-window Mac proxies can come later.
2. **No initial Retina-resolution application interiors.** Apps render at Classic logical resolution, trading HiDPI sharpness for authentic QuickDraw composition without an overlay compositor.
3. **QuickDraw imposes a performance ceiling.** Well-suited to browsers, office apps, and light/casual 3D; high-fps gaming is not an initial target.
4. **Per-application Sway instances cost memory.** Mitigated with `zram` (`zstd`), `xwayland disable`, and WindowShade idle throttling; measure RSS before ever unifying compositors.

### Security, sandboxing, and redistribution rules

Moving from an offline pilot to an online Flathub catalogue requires hard host-enforced boundaries:

1. **Process & Entitlement Separation:** Run QEMU inside a separately signed helper binary holding [`com.apple.security.hypervisor`](https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.hypervisor). Leave the JIT-enabled SheepStation Machine binary untouched with zero new privileges.
2. **Hardened Runtime & Bundled Dylibs:** Bundling QEMU + `virglrenderer` + `ANGLE` + `libepoxy` + `glib` + `pixman` under macOS Hardened Runtime triggers `dyld` Library Validation crashes unless every `.dylib` uses `@loader_path`/`@rpath` and is signed with the same Developer ID Team ID (no `disable-library-validation` shortcuts).
3. **Host-Enforced Egress Firewall (Not Plain QEMU SLIRP):** QEMU `-netdev user,restrict=on` cuts off all networking (breaking Flathub/browsers), default SLIRP exposes `10.0.2.2` (macOS loopback) and local RFC1918 subnets, and `vmnet-shared` requires Apple's non-self-serve `com.apple.vm.networking` entitlement. Connect QEMU (`-netdev stream`/`dgram`) through a **macOS host-side userspace proxy** (patched `gvproxy` or small Rust TCP/UDP forwarder) that **hard-drops at host `connect()`/`sendto()`**: `127.0.0.0/8`, `::1`, `0.0.0.0/8`, `10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`, `169.254.0.0/16`, `100.64.0.0/10` (CGNAT/Tailscale), `fc00::/7`, `fe80::/10`, and strips DNS responses resolving into those ranges (**DNS rebinding protection**). Keep in-guest `nftables` purely as defense-in-depth.
4. **Mandatory `flatpak override --system` Strip List:** Never honor permissive Flathub manifests blindly. Unconditionally strip on install/update via `unclassic-pkgd`:
   - `--talk-name=org.freedesktop.Flatpak` (blocks `flatpak-spawn --host` sandbox escape)
   - `--system-talk-name=*`
   - `--filesystem=host`, `--filesystem=home`, `--filesystem=host-os`
   - `--device=all`, `--allow=devel`
   - `--socket=session-bus`, `--socket=system-bus`
5. **Host Approval & No Guest Authority:** All Classic apps share `FE67`. Never accept guest shell strings, paths, binaries, or unconfirmed `Install` requests. Any install or permission grant requires `GuestFocusGate` + explicit click in Tauri's native macOS confirmation sheet.
6. **Optional Runtime Download & GPLv2 Compliance:** Ship QEMU + signed Linux base image as an optional SheepStation download modeled on [printer.rs](../../SheepStation/src-tauri/src/printer.rs)'s verified manifest pipeline: pinned HTTPS SHA-256 verification, symlink/path-traversal rejection on extraction, bundled `COPYING`/`LICENSE` notices, and published **Complete Corresponding Source** (`source_url` + `source_sha512`) for [GPLv2 QEMU](https://github.com/qemu/qemu/blob/master/LICENSE), Linux kernel, and [GPL rootfs packages](https://www.debian.org/legal/licenses/gpl2). Fetching Flathub apps directly inside the user's VM keeps end-user redistribution minimal, targeting a notarized Developer ID app with zero Homebrew, Python, or CLI prerequisites.

### Steam and Windows applications

**Leave both outside the supported product architecture.** While projects like [krun-gaming](https://michaellocher.github.io/krun-gaming/) explore `FEX + Proton + Venus`, supporting CPU translation, Windows/DXVK compatibility, DRM, controllers, and per-game regressions is a separate product — and Valve's [Steam Frame image agreement](https://store.steampowered.com/steamos/download/?ver=steamframe) restricts redistribution without a separate licence. Keeping the `FE67` session interface transport-agnostic lets third parties or enthusiasts experiment later while UnClassic focuses on ARM64 browsers, creative tools, and native Linux apps.

---

## 4. First milestone: "Prove the ninth application needs zero new code"

Before swapping to Debian/Flatpak or committing to a 3D driver, prove the permanent runtime contract on one narrow vertical slice using the existing **Alpine VM, QEMU HVF launcher, Sway, `UnclassicApp.bin`, and Mac OS 9.2.2 (`osVersion=0x0922`, `rom=v02.28`)**:

### Vertical slice steps (with frozen contract header first)

| Step | Work |
|---|---|
| 1 | Freeze the transport-agnostic `FE67` v3 session ABI (`Open` buffer registration, dirty-rect `Acquire`, `Present`, `Focus`, `Input`, `Resize`, `ClipboardOp`, `Pause`, `Close`) and replace hardcoded `WCMAGRLP` lookup with dynamic session IDs + warm-reset re-arming. |
| 2 | Implement host→guest scanline/page-wise dirty-rect writes via `vm_guest_buffer_host_access_ex(..., VMGB_ACCESS_WRITE, ...)` (refusing `ROM`/`MMIO`/`SheepMem`/`KernelDataAddr`/LowMem `< 0x2000`) and verify **1 `FE67` trap per frame** under Coherent Guest VM-ON. |
| 3 | Attach `wayvnc` (`>= 0.9`) to private headless Sway (`xwayland disable`) over framed or dedicated `virtio-serial` ports with epoch reset on crash/disconnect, host NEON byte-swap, ADB-to-X11 KeySym translation, modifier release sweep, and RFB `CutText` filtering. |
| 4 | Update `UnclassicApp.bin` to drop `Receiver.staging`, raise `SIZE` to `16–24 MiB`, wire `inGrow` window resizing (`< 0x4000` `rowBytes`), and suspend RFB frame requests on WindowShade / empty `visRgn`. |
| 5 | Launch an unmodified 9th ARM64 application using **only** a manifest entry and the generic `UnclassicApp.bin` template, concurrently with Firefox, while relaxing `unclassic_mac.rs`'s optical/`exchange_disk` block via deterministic `NS_UNCLASSIC_DIR`. |

Primary files touched in Milestone 1:

- [unclassic_sessions.h](../../SheepShaver/src/include/unclassic_sessions.h) & [emul_op.cpp](../../SheepShaver/src/emul_op.cpp) (`FE67` v3 + `vm_guest_buffer_host_access_ex` dirty-rect writes + non-sealing reset)
- [bridge.h](../../SheepShaver/tools/unclassic/applications/mac/bridge.h), [profile.h](../../SheepShaver/tools/unclassic/applications/mac/profile.h), [calc.c](../../SheepShaver/tools/unclassic/applications/mac/calc.c), & [web.r](../../SheepShaver/tools/unclassic/applications/mac/web.r) (generic client, no `Receiver.staging`, `16–24 MiB` `SIZE`, `inGrow`, WindowShade pause)
- [uc-supervisor](../../SheepShaver/tools/unclassic/supervisor/src/main.rs) (Rust host RFB terminator, NEON LE->BE compositor, `uc-pkgd` client, and QEMU launcher; retired Python prototype `shared.py` at Milestone 2)
- [unclassic_mac.rs](../../SheepStation/src-tauri/src/unclassic_mac.rs) (deterministic `NS_UNCLASSIC_DIR`, remove `exchange_disk`/CD restrictions)

Leave `video_sdl3.cpp`, the ATI Metal renderer and `sample_console_frame_locked` untouched.

### Tightened Milestone 1 acceptance criteria

Milestone 1 passes only when **all** of the following hold on authentic `osVersion=0x0922` / `rom=v02.28` with Coherent Guest VM-ON:

1. **Zero-code 9th app:** A new ARM64 app launches concurrently alongside Firefox with no new Classic binary compilation or `FE67` slot constant.
2. **Coherent VM-ON & span safety:** Bulk dirty-rect writes succeed across discontiguous 4 KiB guest pages above `RAMSize`, and synthetic write attempts to `ROM`, `MMIO`, `SheepMem`, `KernelDataAddr`, or LowMem (`< 0x2000`) fail closed.
3. **Crash & channel isolation:** Killing Firefox or `wayvnc` mid-frame leaves Mac OS 9 and the 9th app intact, and reusing the session slot/channel launches cleanly with zero stale-byte RFB desync.
4. **Dynamic resize & larger geometry:** Resizing a live window (or launching at `1024×768`+) succeeds with aligned `rowBytes`, no `memFullErr`, and accurate pointer hits and menus.
5. **Warm Mac restart survival:** Running `Special → Restart` inside Mac OS 9 lets UnClassic apps re-attach cleanly without restarting SheepShaver (`pair_sealed` retired).
6. **Classic desktop fidelity:** Overlapping Finder windows and native menus obscure Linux content cleanly; console snapshots (`sample_console_frame_locked`) match what the user sees; file choosers, context menus, and save dialogs work inside each app's display.
7. **Input, clipboard, and idle hygiene:** Holding `Shift`/`Cmd` into menu tracking or switching to Finder releases all modifiers cleanly in Linux; copying text inside Linux Firefox leaves the Mac OS 9 Scrap untouched until explicit Copy/Paste; collapsing a window via WindowShade drops RFB frame traffic near zero.
8. **Measured scroll & typing budget:** Compare `FE67` traps/sec, bytes/sec, missed inputs, Mac CPU%, and tail latency against the baseline on **both** the existing Firefox typing test and fast full-viewport Firefox scrolling at `800×600`+.

Only after Milestone 1 passes all 8 criteria should work proceed to Milestone 2 (Debian 13 + Flatpak + Rust RFB/egress-proxy supervisor) and an isolated VirGL/ANGLE 3D spike.

---

## 5. Dead-code retirement plan

Refactoring across two architectures risks leaving thousands of lines of dual-path prototype code behind. Retiring superseded code is a **blocking exit gate** on both milestones — never leave two Linux providers or two display transports active past parity.

### Mandatory deletion manifests

| Exit Gate | Delete / Retire |
|---|---|
| **Milestone 1 exit** (once `wayvnc` + generic `FE67` v3 passes all 8 criteria) | • Custom Wayland capture/input Go worker: `SheepShaver/tools/unclassic/waylinux/`<br>• Bespoke trial profile & Python worker glue: `SheepShaver/tools/unclassic/wayland_bridge.py`, `SheepShaver/tools/unclassic/applications/codec.py`, and single-app trial/capture scaffolding in `SheepShaver/tools/unclassic/applications/mousepad/`<br>• Legacy byte-stream / RLE / static-slot Classic glue: `applications/mac/group_read.h`, `applications/mac/receive.h`, `test_group_read.c`, `test_receive.c`, hardcoded `WCMAGRLP` slot switching, and separate `UnclassicWeb`/`UnclassicCalc` targets once `UnclassicApp.bin` replaces them<br>• Obsolete single-purpose demos under `SheepShaver/tools/unclassic/mac/` once unreferenced by CI/docs |
| **Milestone 2 exit** (once Debian + Flatpak + Rust supervisor + `Software Center` cloning reaches parity) | • Bespoke Alpine staging & offline archive assemblers: `SheepShaver/tools/unclassic/alpine/`, `applications/prepared/`, and `applications/{combined,documents,catalog,packages,trials,featured,library_index,provision,prepare_kit}.py`<br>• Host-side MacBinary / Gallery builders under `applications/icons/` (retaining **only** PNG→Classic CLUT quantization logic moved into the Rust/Linux icon helper)<br>• Python host supervisor (`shared.py`, `store.py`) and disposable Gallery lifecycle checks in `SheepStation/src-tauri/src/unclassic_mac.rs` |

### Mechanical enforcement

1. **Dedicated deletion commit at each milestone exit:** Neither Milestone 1 nor Milestone 2 is considered complete until a dedicated cleanup commit deletes the legacy directory/targets listed above and prunes them from [check.sh](../../SheepShaver/tools/unclassic/check.sh) and `applications/build.sh`.
2. **Compiler & linter unused-code gates:** Enable/verify `-Werror -Wunused-function -Wunused-variable` on C/C++ Classic & bridge builds, `cargo clippy -- -D dead_code -D unused_imports` on Rust supervisor/Tauri crates, and `ruff check --select F401,F841` on remaining Python scripts.
3. **Read-only harvest sweep & doc check:** Run an independent read-only dead-code harvest audit and `tools/check_doc_links.py` / `tools/check_claim_references.py` before closing each milestone so docs ([UNCLASSIC.md](UNCLASSIC.md), [UNCLASSIC-SETUP.md](UNCLASSIC-SETUP.md)) and CI targets match the retired code cleanly.

---

## My bottom line

The architectural principle guiding UnClassic remains:

**Mac OS 9 owns the experience. Linux owns application execution. macOS owns the hardware.**

Each environment already has excellent machinery for its respective job. The distinctive engineering contribution is the small, transport-agnostic `FE67` v3 bridge between them, rock-solid isolation and host-enforced security around Flathub/networking, and the pleasure of installing and using a modern application seamlessly from Finder.

*This hardened RFC is based on read-only inspection of `os-x`, `feat/uc-expanded-workspace` @ `841b442e`, and upstream documentation. The proposed bulk-transfer path, `wayvnc` RFB bridge, and VirGL/ANGLE GPU path remain unmeasured.*
