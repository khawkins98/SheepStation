# SheepShaver macOS arm64 — User Handbook

Runtime and command-line handbook for SheepStation's SheepShaver backend on Apple Silicon Macs.
**Mac OS 9.2.2** is the recommended product setup (thin emulation, execution optimizations, ATI
graphics). Other Classic Mac OS releases are
[softly deprecated and less tested](../../docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy):
they have worked in testing, but your mileage may vary; the legacy setup below stays available.

> **Prefer a GUI?** [SheepStation](../../SheepStation/README.md) provides first-run setup, VM
> library, settings, and **Inspector**; this handbook covers CLI, prefs, and runtime behavior.

| Audience | Start at | Covers |
|---|---|---|
| **Using / Running** | [Recommended 9.2.2 setup](#recommended-mac-os-922-setup) · [System architecture](#system-architecture) · [New Classic](#new-classic-experimental) · [Legacy OldWorld](#legacy-standalone-oldworld-setup-softly-deprecated) · [Prefs Reference](#prefs-reference) · [PRAM & NVRAM](#pram-and-nvram-settings) · [Networking](#networking) · [Guest Tools & Setup Wizard](#guest-tools--setup-wizard) · [Troubleshooting](#troubleshooting) | Product setup, prefs keys, display/input, shutdown/Restart, PRAM behavior, NAT/VDE, Guest Tools disc & setup wizard, user troubleshooting |
| **Building, Testing & Internals** | [Building from Source](#building-from-source) · [Performance](#performance) · [Environment Variables](#environment-variables) · [RPC Inspection](#rpc-guest-memory-inspection) · [Benchmarking](#benchmarking) · [Physical write observer range](#physical-write-observer-range) | Autotools/SDL3 build, JIT & diagnostic `NS_*` switches, RPC memory inspection, benchmarks, research observers ([DIAGNOSTICS.md](DIAGNOSTICS.md), [DIAGNOSTIC-INDEX.md](DIAGNOSTIC-INDEX.md), [e2e/README.md](../e2e/README.md)) |

## Recommended Mac OS 9.2.2 setup

Use [SheepStation's setup guide](../../SheepStation/README.md#create-your-first-vm) for universal
Mac OS 9.2.2 installation or a supported installed ATA disk. Boot media supplies its exact
`v02.28` ROM automatically, and managed Rage128Ps is the default display. Virtual Memory follows Mac
OS's Memory control panel at 128, 256, and 512 MB (fresh/unconfigured 9.2.2 disks default to VM on)
and stays off at 64 MB; override per Mac in **Mac Settings → Mac Memory** (**Follow Mac OS**,
**On**, or **Off**; VM costs ~11% more host CPU work). Standalone launches use the same default: set
`NS_M18_GUEST_VM_OFF=1` to keep VM off (logged on `[VM-STATE] policy=`). For standalone setup, see
[Getting Started](../../docs/GETTING-STARTED.md#configure-and-build) and the [launcher guide](../tools/README.md);
bare `sheep boot` boots the universal 9.2.2 installer read-only with its own ROM.

## New Classic (experimental)

Opt-in architecture modelled on Apple's Classic environment: runs the retail Mac OS 9.2.2 ROM
(`v02.28`) with **no NanoKernel, no Open Firmware/Trampoline, and no emulated device models**. A
host PseudoKernel handles 68k kernel and Multiprocessing calls while the host handles disk, video,
PRAM, Egret/Cuda power, the 60 Hz tick, and ADB input directly.

Enable via `architecture newclassic` in prefs, `NS_ARCHITECTURE=newclassic`, **Mac Settings →
Advanced → System architecture** ([details](#system-architecture)), `machine newclassic`, or the
launcher profiles (which boot private per-run copies):

```sh
SheepShaver/tools/sheep boot --profile newclassic-iso-922    # 9.2.2 installer CD, read-only
SheepShaver/tools/sheep boot --profile newclassic-disk-922   # private copy of an installed 9.2.2 disk
```

Both profiles attach the boot disk via the `.Disk` driver (`NS_II_BOOT_DISK_HLE=1`, image in
`NS_M18_ATA_IMAGE`; read-only unless `NS_PK_DISK_RW=1`). SheepStation's launch
(`newclassic-product-v0228 --system DISK`) writes the Mac's real disk after taking an APFS
snapshot (see [System architecture](#system-architecture)); run by hand, make your own copy first.

Measured on [#2851](https://github.com/khawkins98/NewSheep/issues/2851): boots installer CD and installed 9.2.2 disk to Finder with extensions on, opens
apps, passes 30-minute idle, Disk First Aid, Shut Down sound, and clean Shut Down; mouse movement,
clicks, double-clicks, and drags work in SheepStation and VNC. With no display interrupt, the host
runs the cursor task on the 60 Hz tick (`[PK-DEV] cursor task`). Reached Finder in ~0.55× the
default architecture's CPU time (measured on PK-13 before WP3/WP4). Subsequent updates added
host-side AltiVec vector-register save/restore across context switches ([#3728](https://github.com/khawkins98/NewSheep/issues/3728)), ExtFS shared folder
with unit-62 Shut Down safety ([#3747](https://github.com/khawkins98/NewSheep/issues/3747)), single-volume runtime `.Disk` attach ([#3750](https://github.com/khawkins98/NewSheep/issues/3750)), and paravirtual
`slirp` Ethernet (DHCP/HTTP/Shut Down verified on `newclassic-disk-922`, [#3767](https://github.com/khawkins98/NewSheep/issues/3767)).

Known gaps ([#2851](https://github.com/khawkins98/NewSheep/issues/2851)):

- no ATI Rage 128 acceleration (not in New Classic's device tree);
- no USB; VDE/AppleTalk networking and SheepStation app-launched ExtFS/Ethernet remain unverified;
- guest virtual memory unavailable;
- mounts only the first HFS partition; no CD drive (`.AppleCD`);
- broad app compatibility remains unverified (Photoshop 7.0.1 VM-off still faults at `0x55590000`,
  ruled out as a vector-register clobber bug);
- 60 Hz tick averages 60 Hz but jitters (strict clock checks fail);
- unserved kernel calls stop with `[PK] UNIMPLEMENTED`; a 68k dead-spin or 60 s without new 68k
  progress stops with `[PK] PARK`.

New Classic switches (all default on there): `NS_PK_VBL=0` (VBL rail),
`NS_PK_ALT_PREEMPT=0|delay` (preemption), `NS_PK_ARENA_JIT=0` (run 68k emulator in interpreter),
`NS_PK_ROM_HISHADOW=0` (ROM high window). See [DIAGNOSTIC-INDEX](DIAGNOSTIC-INDEX.md) under
`NS_PK_*`.

## Legacy standalone OldWorld setup (softly deprecated)

Direct SheepShaver/prefs recipe for Mac OS through 9.0.4 (for NewWorld 9.2.1–9.2.2, use
SheepStation or `SheepShaver/tools/sheep` with a NewWorld profile). SheepStation automatically
discovers `v02.28` from boot media (with optional overrides in **Advanced: use a different ROM** and
**Mac Settings → ROM & Compatibility**; `v02.24`/`v02.27` still need supported manual overrides and
do not widen OS/VM pairings — see
[SheepStation task guide](../../SheepStation/README.md#automatic-newworld-rom-selection)). OldWorld
follows the supplied-ROM setup below:

1. **Get a ROM**: You need an OldWorld Power Mac ROM (e.g., `Mac OS ROM 1.1`).
   Place it somewhere accessible, e.g., `/Users/Shared/macemu/`.

2. **Get a disk image**: Create one with `dd` or use an existing `.dsk` file
   with Mac OS 8.1–9.x installed.

3. **Configure** `~/.sheepshaver_prefs`:
   ```
   # ROM and disk
   rom /Users/Shared/macemu/Mac OS ROM 1.1.rom
   disk /Users/Shared/macemu/macos86.dsk

   # Hardware
   ramsize 256M
   screen win/1024/768
   nosound false

   # Networking (outbound NAT via slirp)
   ether slirp

   # Boot from hard disk (not CD)
   bootdriver 0
   nocdrom true
   ```

4. **Run**: `./SheepShaver` from `src/Unix/`.

## Prefs Reference

### Syntax

One `key value` per line (`#` or `;` comments). Integers accept `K`, `M`, `G` suffixes and `0x` hex.

### Common Settings

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `rom` | path | — | Path to OldWorld PPC ROM file |
| `disk` | path | — | Path to disk image (repeat for multiple disks) |
| `ramsize` | int | 16M | Guest RAM size (e.g., `256M`) |
| `screen` | string | `win/640/480` | Display: `win/W/H` or `dga/W/H` |
| `nosound` | bool | false | Disable audio |
| `nocdrom` | bool | false | Disable CD-ROM |
| `bootdriver` | int | 0 | Boot device: `0` = hard disk, `-62` = CD-ROM |
| `ether` | string | — | Network: `slirp` for NAT, an interface name, or `vde:<dest>` for a VDE switch (see Networking) |
| `sheepssl` | string | (unset = `auto`, on by default) | SheepSSL secure websites for Navigator 4.77 and IE5 (`on`, `off`, or `auto`; `true`/`false` accepted), in builds configured `--with-sheepssl` and only with `ether slirp`. `auto` follows the build default (`SHEEPSSL_PRODUCT_DEFAULT_ON`, `1` in `--with-sheepssl` builds; `#3757`); `NS_SHEEPSSL=0`/`1`/`auto` overrides per run. See [Secure websites (SheepSSL)](#secure-websites-sheepssl). |
| `vncserver` | bool | false | Start a VNC server **in addition to** the SDL window (remote viewing and the supported guest-image capture path) |
| `nogui` | bool | false | Skip the settings (prefs editor) window at launch, and show guest `DebugStr` messages as a host warning. Does **not** hide the video window — see callout below |
| `jitcachesize` | int | 256M | JIT code cache size (virtual memory, no cost until used) |
| `vncport` | int | 5900 | VNC server port |
| `title` | string | `SheepShaver` | Window title so concurrent runs stay distinguishable (JIT stats suffix appended; overridden per run by `NS_WINDOW_TITLE`) |
| `architecture` | string | (unset = `coherent`) | System architecture: `coherent` (default; guest VM on or off) or `newclassic` (experimental; see [New Classic](#new-classic-experimental)). Legacy `routed` retired in [#2871](https://github.com/khawkins98/NewSheep/issues/2871) and refused at startup. Overridden per run by `NS_ARCHITECTURE`. See [System architecture](#system-architecture). |
| `mousegrabscale` | int | 150 | Captured/relative mouse speed percentage, clamped to 25–400 (`150` = 1.5×; ungrabbed/absolute unchanged) |
| `mouseedgerelease` | bool | true | Release captured input by pushing pointer off a screen edge (see below) |
| `mouseedgedwell` | int | 250 | Sticky edge dwell (ms) before pushing counts, preventing accidental release on fast arrival |
| `mouseedgepush` | int | 80 | Required push strength in guest pixels (pressure drains continuously, requiring sustained speed rather than resting pressure) |
| `adbpollhz` | int | 0 | **Advanced.** NewWorld ADB poll rate in Hz (`0` = device autopoll ~91 Hz, recommended; nonzero values clamp at device rate to slow polling, or `-1` to disable; lower values degrade input — see `DIAGNOSTICS.md`) |
| `dynamic_resize` | bool | false | Ask Classic Mac OS to follow settled SheepStation Console or native guest-window resizes via nearest mode (enabled on new Rage128Ps Macs; existing choices kept; R100 and standalone profiles stay fixed unless enabled) |
| `video_mode_list` | string | `legacy` | Available resolutions: `legacy` caps pre-[#632](https://github.com/khawkins98/NewSheep/issues/632) list below startup size; `full` advertises every host-fitting catalogue mode (new SheepStation VMs use `full`) |
| `altivec` | bool | true | Advertise AltiVec (`'ppcf'` gestalt; JIT always compiles AltiVec→NEON, OldWorld lacks gestalt without it). Default on since [#1272](https://github.com/khawkins98/NewSheep/issues/1272) — see caveat below |
| `autorepair` | bool | true | Auto-confirm completed unclean-shutdown "Disk First Aid" alert via ADB Return (never dismisses an in-progress repair; override with `NS_AUTO_CONFIRM_REPAIR=0`; see `DIAGNOSTICS.md` for logs and tick-thread polling) |

SheepStation has no BIN/CUE parser; native NewWorld ATAPI accepts read-only, 2,048-byte-aligned ISOs
(`--with-bincue` was a stale BasiliskII option and is removed; multi-track BIN/CUE needs a separate
tested backend).

### Changing the guest resolution

`screen` sets boot resolution. `video_mode_list full` advertises every host-fitting catalogue mode
(`640x480–1600x1200`) for live switching in **Monitors** without restarting; `legacy` caps the list
below startup size (`NS_VIDEO_MODE_LIST=legacy|full` overrides, invalid values fall back to legacy).
Startup logs offered modes as `[VIDEO] advertising 7 resolution(s), boot=800x600 host=2560x1600: ...`.

- **Display adapters (NewWorld):** Managed 9.2.2 VMs offer **ATI Rage 128 Pro**
  (`1002:5046 / ATY,Rage128Ps`; default, sole ATI 3D option, rendering still in development; follows
  host window changes using valid native modes on 9.2.2/v02.28), **ATI Radeon R100 / 7200-class**
  (needs extracted `ATY,Rage6ag`, fixed at `640x480`, boots Finder with repaint, driver-wait, and
  unaccepted-3D limits), and **Default Display** / **Standard Display** (2D compatibility fallback
  with broader sizes and custom startup sizes within host limits; live switches stay a bounded list).
  Before each fresh **Start** of a stopped NewWorld Mac, SheepStation asks which adapter to use
  (saved preselected; **Remember for this Mac** skips future prompts, restore **Ask** in Display
  settings; guest **Restart** keeps current hardware and remembering does not skip resize
  confirmation).
- **Follow Window Size (`dynamic_resize`):** Enabled by default on new managed Rage128Ps Macs
  (existing prefs kept; set `dynamic_resize false` or `NS_DYNAMIC_RESIZE=0` for fixed resolution +
  scaling/letterboxing; fullscreen and chroma-key overlays stay fixed). After a Console drag settles
  for `NS_DYNAMIC_RESIZE_SETTLE_MS` (350 ms), SheepStation previews current/selected size, depth,
  and scaled rectangles and asks before switching (**Keep Current Resolution**, **Change Resolution**,
  or **Choose another size** from the validated driver catalogue; failed queries are not reported
  as empty; stale proposals and no-op current-size selections do not switch; nearest-fit resizes the
  window to the new framebuffer while manual picks fit inside the current window). Startup defers to
  the latest size until Finder settles; switches can pause several seconds (classic gray desktop;
  safety wait requires 300 advancing guest Ticks + qualified End IRQ). Larger ATI modes may drop
  colour depth (retained until changed in Monitors). Standalone native window following remains
  automatic when enabled. **Available Resolutions** configures Default Display independently of
  Follow.
- **Input capture & edge release:** With the software cursor, one click inside a released guest
  window captures relative input (click is not forwarded); focus loss or `Ctrl-F5` (default hotkey)
  releases. Hardware-cursor and VNC input remain absolute. Pushing off any screen edge releases
  without a hotkey (`[input] edge release: ...`): pauses for `mouseedgedwell`, ignores stops at a
  menu bar or held mouse buttons, and requires sustained push (`mouseedgepush`; corner axes do not
  sum — simultaneous diagonal crossings pick horizontal deterministically). Tune via prefs or
  `edge_release 0|1` in `runtime_control`, or disable with `mouseedgerelease false`. Without a guest
  cursor feed, falls back to integrated host deltas (`position source=integrated`), which can lead
  during fast clamped movement (`Ctrl-F5` stays exact). `mousegrabscale` (**Mac Settings → Mouse &
  Keyboard → Captured Mouse Speed**) is a linear multiplier; `SDL_MOUSE_RELATIVE_SPEED_SCALE` is
  an advanced override.

> **Window, settings dialog and capture are three separate controls ([#1849](https://github.com/khawkins98/NewSheep/issues/1849)).** `nogui true` only
> skips the settings dialog, never making a run headless. The native SDL guest window hides when
> `NS_SDL_HIDE_WINDOW=1` is set (window only; e2e lanes set it via `NS_E2E_HIDE_WINDOW=1`) or when
> `NS_SILICONSHEEP_CONSOLE` is set, which also selects the SheepStation VNC modifier profile.
> `NS_SILICONSHEEP_SHOW_SDL=1` shows it anyway. Capture guest
> pixels via VNC (`vncserver true`): native macOS window captures of the SDL window can fail
> (`could not create image from window`) while visible. `[WINDOW] intent` and `[WINDOW] created`
> log requested vs SDL flags, not on-screen presence.

> **`altivec` caveat.** The AArch64 JIT compiles PPC AltiVec to ARM NEON regardless of this pref
> (including 18 hot forms nativised in [#3239](https://github.com/khawkins98/NewSheep/issues/3239); others use the interpreter bridge). `altivec` only
> controls SheepShaver's OldWorld `'ppcf'` Gestalt shim (`emul_op.cpp`, verified on OldWorld:
> AltiVec Fractal Carbon runs its vector kernel through the JIT); NewWorld ROMs register `'ppcf'`
> directly regardless of `altivec false`. Default on since [#1272](https://github.com/khawkins98/NewSheep/issues/1272) ([#1260](https://github.com/khawkins98/NewSheep/issues/1260)/[#1249](https://github.com/khawkins98/NewSheep/issues/1249) closed; real lazy
> `MSR[VEC]` switching default on since [#2079](https://github.com/khawkins98/NewSheep/issues/2079)). Under New Classic, AltiVec registers are not saved
> across MP task switches. Where available, SheepStation calls this setting **AltiVec Gestalt
> Shim** under **Mac Settings → Advanced → Expert Settings** (with **Expert mode** on).
> For the detected Mac OS 9.2.2 ROM in Coherent Memory, Settings explains that the ROM advertises
> AltiVec directly. Report vector-app issues on [#2087](https://github.com/khawkins98/NewSheep/issues/2087) (dev override:
> `NS_FORCE_ALTIVEC=1`/`=0` for the Gestalt shim).

## System architecture

The `architecture` setting selects how Mac OS 9.2.2 runs; startup logs report it on `[ARCHITECTURE]`:

| Value | Name | What it is |
|---|---|---|
| `coherent` | **Coherent Memory** (default) | Every Mac memory access goes through one translation that follows Mac OS's own page tables, so the emulator and Mac OS always agree on where memory is. |
| `newclassic` | **New Classic** (experimental) | A rebuilt, lightweight kernel like Apple's Classic environment, with no NanoKernel, Open Firmware or emulated devices ([#2851](https://github.com/khawkins98/NewSheep/issues/2851)). Fast, but ATI acceleration, networking, guest Virtual Memory and other features are missing. It needs a boot disk served through `.Disk`; see [New Classic](#new-classic-experimental). |

Coherent Memory is the default (runs 9.2.2 with VM on or off; other NewWorld ROMs run with VM off
best-effort; legacy `routed` retired in [#2871](https://github.com/khawkins98/NewSheep/issues/2871) and falls back to Coherent at startup). From CLI/prefs,
use `architecture newclassic` or `NS_ARCHITECTURE=newclassic`.

**In SheepStation**, set per Mac while stopped in **Mac Settings → Advanced → System architecture**
(unset = Coherent Memory, saved per Mac and copied by **Duplicate**; `newclassic` writes
`architecture` for `source=pref` while Coherent writes `source=default`; SheepStation ignores
`NS_ARCHITECTURE`). New Classic is offered only for installed 9.2.2 system disks with VM off and
launches via `newclassic-product-v0228` attaching the Mac's **own system disk** read-write through
`.Disk` (CD/DVD, work/removable disks, shared folder, ATI graphics, and remembered PRAM stay
unattached; PRAM store stays untouched for Coherent; see [New Classic](#new-classic-experimental)).

**New Classic APFS snapshots (since 2026-11-07):** New Classic writes the real disk, so SheepStation
takes an instant APFS clone (`newclassic-snapshot.dsk`) before each start and refuses to launch if
the volume lacks APFS or free space (no un-snapshotted writes or slow full copy):

- **One snapshot per Mac:** each New Classic start replaces the previous snapshot (guest Restart
  keeps the current session's snapshot).
- **Revert:** shut down, choose **Mac Settings → Advanced → System architecture → Revert to before
  last New Classic session…**, and confirm; restores the snapshot and discards later changes
  (including Coherent edits), consuming the snapshot.
- **Delete Snapshot…** removes it without touching the disk. Coherent starts leave it untouched;
  **Duplicate** does not copy it. Not a backup (same volume — use **Back Up** in Storage).

## Shutdown and Restart

- **Special > Shut Down:** Cleanly exits, runs cleanup, and prints JIT coverage/missed-opcode summary.
- **Special > Restart:** On NewWorld profiles, resets in-process in the same PID
  (`ns_newworld_reset_machine()`, `[RESTART-POLICY] mode=same-pid source=default`), keeping process,
  Console, and native NVRAM wire intact ([#3360](https://github.com/khawkins98/NewSheep/issues/3360); exits 70 if durability/runtime reopen fails, [#3512](https://github.com/khawkins98/NewSheep/issues/3512)).
  The `#460` exit-75 relaunch loop and `NS_NEWWORLD_RESTART` are retired. OldWorld and New Classic
  stop cleanly on Restart.
- **Closing the window:** Triggers a clean exit.
- **Force quit:** Verify the exact owned PID (`emu_pid` in slot lease, or executable/args/image for
  direct runs) and send `SIGTERM` first; escalate that same PID only if needed. Never kill by
  process name.

### Software Update and Shut Down

Mac OS 9.2.2 enables a weekly Software Update check on first boot whose background run can dismiss
the Shut Down dialog without shutting down
([#3013](https://github.com/khawkins98/NewSheep/issues/3013)). SheepStation clears that weekly day
in Mac OS's `Software Update Preferences` on first stopped shutdown after install (recording the
original in `software-update-schedule.json`; re-enable in guest **Control Panels > Software
Update**). Pre-existing/imported stopped 9.2.2 Macs prompt on startup (**Turn Off**, **Not Now**,
or **Don't Ask Again**).

### Starting several Macs at once

SheepStation runs up to 3 Macs concurrently. Starting another (or during a solo dev test) shows
**Waiting for another Mac to shut down…** (or **Waiting for a test run on this computer…**) with
**Cancel Start** and remaining time, waiting up to ~1 minute before reporting **did not start**.
After an unexpected quit, a full slot pool shows **Clearing up after a Mac that quit
unexpectedly…** and may wait up to a minute (or need **Retry Start**); slots held by another host
login require restarting the computer. Launcher failures quote the last launcher line. CLI
`sheep boot` keeps a 2-hour `NS_HOST_WAIT` default; only the app caps waits at 1 minute
([#2979](https://github.com/khawkins98/NewSheep/issues/2979)).

## PRAM and NVRAM settings

<!-- Maintainer note: labels and behaviour below follow SheepStation as merged (#2759, #2769,
     #2773: src/shared/native-nvram-choice.ts and the backend messages in main.rs/vm.rs).
     Re-check them if those strings change. Technical detail: docs/newworld-boot/NVRAM.md. -->

New Mac OS 9.2.2 Macs persist PRAM/NVRAM settings by default (can be toggled or reset per Mac).

### What PRAM is

Classic Mac OS stores early-startup settings in **PRAM** (on 9.2.2-era Macs, flash **NVRAM**; used
interchangeably here): highlight colour, startup disk, and some sound/time settings. Only highlight
colour is tested end-to-end; other PRAM settings should behave the same but are untested. Current
date/time always comes from the host on start.

### What you get

- **Per-Mac storage:** kept with each Mac's bundle; starts from Mac OS factory defaults (e.g.,
  lavender highlight colour — SheepStation sets nothing).
- **Persistence:** changes (such as Appearance highlight colour) survive **Special > Restart** and
  **Special > Shut Down** + relaunch. Crashes or Force Stop can lose only the latest unsaved change.

### Which Macs can use it

New 9.2.2 Macs tick **Remember PRAM settings (recommended)** on **Mac Name**; pre-feature Macs can
be switched on. Shows **Unavailable for this Mac** (greyed out, with reason) if the Mac does not
run 9.2.2, lacks its own system disk, or uses a custom ROM rather than its installer/disk ROM.

### Turning it on or off

1. Shut down the Mac (**Shut down to change** shows while running).
2. Open **Mac Settings → PRAM**, set **Remember PRAM settings** to **On (recommended)** or **Off**,
   and confirm.

- **Off:** starts with standard settings (black highlight colour) and preserves existing saved PRAM
  without deleting it.
- **On again:** resumes previously saved PRAM.
- **On for the first time:** starts with fresh factory PRAM (nothing from when it was off carries
  over).

### Duplicating a Mac

**Duplicate** copies disks and settings, not PRAM (*"Mac duplicated. PRAM settings are not copied:
the copy starts with Mac OS's factory PRAM settings."*): the copy keeps the **Remember PRAM
settings** toggle state, starts with fresh factory PRAM if on, and retains on-disk Preferences.

### Restoring a disk

Restoring from a backup leaves PRAM unchanged (*"Restoring the disk doesn't change this Mac's PRAM
settings."*), matching real-Mac separation between machine PRAM and disk.

### If a Mac won't start because of its PRAM

If **this Mac's saved PRAM settings can't be used** (missing, damaged, or from another Mac),
SheepStation stops rather than silently resetting. Shut down, open **Mac Settings → PRAM**, and
either turn **Remember PRAM settings** off (preserves file) or choose **Reset PRAM...** (archives
and starts fresh). Minor corruption self-heals silently via Mac OS's dual-copy PRAM.

### Not everything lives in PRAM

Mac OS also stores preferences in System Folder **Preferences files** (e.g., highlight colour lives
in both PRAM and `Mac OS Preferences`), so resetting PRAM may not revert highlight colour, whereas
turning **Remember PRAM settings** off always yields black.

### Setting your time zone

If Setup Assistant was skipped, set your time zone in **Apple menu → Control Panels → Date & Time
→ Set Time Zone...** (persists across restarts when PRAM is on; forgotten on restart when off), or
use **Set Time Zone** from the [Guest Tools disc](#guest-tools--setup-wizard) to match your host
computer's time zone and Daylight Saving Time automatically.
Until set, Date & Time notes **"The time zone has not been specified."** and startup may flash
**"The Date & Time Preferences file is damaged."** — the file is fine; setting the time zone clears
it without deleting anything.

### Resetting ("zapping") PRAM

Command-Option-P-R at startup is unsupported; use **Mac Settings → PRAM → Reset PRAM...** instead
(shut down first; shown once **Remember PRAM settings** has been on, and confirm **Reset This Mac's
PRAM?**). Fresh factory PRAM initializes on next start with Remember PRAM on; old settings are
archived (not deleted); disks and the Remember toggle stay unchanged (though `Mac OS Preferences`
may reapply highlight colour); and reset also repairs damaged/foreign PRAM.

If a reset is interrupted, the Mac refuses to start until you re-run **Reset PRAM...**; if
unrecognized files prevent completion, it refuses rather than deleting anything (keep the folder and
report the bug).

## Networking

### Connect Mac OS 9.2.2 to the internet

On a new Coherent Mac OS 9.2.2 Mac, start the guest and open a familiar HTTP page by name.
The launcher defaults to **Apple GMAC** and **Internet (NAT)**. With the guest set to DHCP,
it gets its IP address, router and DNS server automatically. You can leave all three fields alone.

If you imported a disk, previously disconnected the Mac, or used a manual network configuration:

1. Shut down the guest. In the SheepStation launcher, open **Mac Settings → Networking** for that Mac
   and choose **Internet (NAT)** under **Networking**.
2. Start the guest. In Mac OS 9, open **Apple menu → Control Panels → TCP/IP**. Set **Connect via**
   to **Ethernet** and **Configure** to **Using DHCP Server**. Close the control panel and save if asked.
3. Open an HTTP page by hostname in the guest browser. This checks both the connection and DNS.
   A typical NAT lease shows IP address `10.0.2.15`, router `10.0.2.2`, and name server `10.0.2.3`.
   An address beginning with `169.254` means the Mac assigned its own address. Recheck the two
   menus above if you see that after trying the connection.

**Optional host-call Ethernet adapter.** On a stopped Coherent Mac OS 9.2.2 Mac with separate storage
and automatic ROM v02.28, open **Mac Settings → Networking → Ethernet adapter** and choose
**SheepStation host-call Ethernet (experimental)**. Keep **Internet (NAT)** for outbound internet.
The adapter choice is saved per Mac. Both adapters use the same guest DHCP settings, and you can
switch back to **Apple GMAC (default)** at shutdown. IE5 on the host-call adapter has loaded an
HTTP page by hostname with the existing guest settings.

NAT accepts outbound connections. For inbound connections or AppleTalk between Macs, use
[VDE Bridge](#vde-virtual-distributed-ethernet) and configure the guest for that network.

**Standalone launches.** The supported `sheep boot` profile enables GMAC and uses `ether slirp`
for NAT. For a direct launch, select the backend in prefs. Research profiles and direct
`./SheepShaver` launches keep GMAC off unless `NS_NW_GMAC=1`. To remove the card from the
supported installer profile, use
`sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_NW_GMAC=0`.
[GMAC support and AppleTalk startup](https://github.com/khawkins98/NewSheep/issues/2670)

### Secure websites (SheepSSL)

<!-- Maintainer note: behaviour below matches origin/main (#3725, #3754, #3755, #3757, #3758,
     #3760, #3771, #3774, #3775, #3782) and docs/dev/SHEEPSSL-BRIDGE-SPIKE.md. Release builds ship
     --with-sheepssl with SHEEPSSL_PRODUCT_DEFAULT_ON=1. -->

Netscape Navigator 4.77 and Internet Explorer 5, the usual browsers on Mac OS 9.2.2, only speak
SSL 3.0. No modern website accepts that, so on their own they can't open `https://` pages.
SheepSSL fixes this from outside the Mac. When a browser in the Mac connects to a secure site,
SheepStation answers its old-style handshake itself, opens its own modern connection to the real
site, and has macOS check that site's certificate with its own trust settings. Then it passes the
page back. You type the site's normal `https://` address; there's no proxy to set up.

The old SSL 3.0 connection never leaves your computer. Only the modern connection goes out to
the internet.

**When it is on.** The per-Mac setting in **Mac Settings → Networking → SheepSSL secure web
(experimental)** has three choices: **Automatic (default)**, **On**, and **Off**. **Automatic**
follows SheepStation's built-in default (`SHEEPSSL_PRODUCT_DEFAULT_ON`, which is **on** by default
in release builds; [#3757](https://github.com/khawkins98/NewSheep/issues/3757)), so SheepSSL is on
for both new and existing Macs unless you chose **Off**. SheepSSL only works with **Internet
(NAT)** networking; with **None** or **VDE Bridge**, it is off. Change the setting with the Mac
shut down; it takes effect the next time the Mac starts. If the setting is greyed out, the line
under it says why: the Mac isn't using Internet (NAT), or the SheepShaver engine in use was built
without `--with-sheepssl` (release builds include it). A saved **On** or **Off** choice is kept
while the setting is greyed out.

Plain `http://` pages work exactly as before, with or without SheepSSL.

#### Install the SheepStation certificate once in each browser

Each browser has to trust SheepStation before it will accept the secure pages SheepStation
hands it. You do this once per browser, inside the Mac. SheepStation makes this certificate on
your computer the first time SheepSSL starts, and every Mac on the same computer uses the same
one. If you use both Navigator and Internet Explorer, install it in both.

**From the Guest Tools disc (recommended in SheepStation):**

See [Guest Tools & Setup Wizard](#guest-tools--setup-wizard) for the full disc and wizard guide;
to install just the certificate:

1. Start the Mac with SheepSSL **On** and an empty CD/DVD drive. (You can still insert Guest Tools
   when SheepSSL is off — SheepStation notes *"SheepSSL is off for this Mac, so the certificate is
   not used yet."* — and install the certificate, though `https://` sites won't use SheepSSL until
   it is turned on.)
2. Choose **Insert Guest Tools** in the Console's **Optical Drive** menu or **Mac Settings →
   CD/DVD**. It only inserts while the Mac is running and the drive is empty (it never ejects a
   disc and is never attached at startup).
3. On the Mac OS desktop, run **Setup Guest Tools** (or open **SheepStation Guest Tools** →
   **Secure Web Certificate** and double-click **Install Certificate**). If both browsers are
   installed, **Install Certificate** defaults to a guided **Both** flow (Netscape Navigator
   first, then pausing for you to finish Netscape's wizard before opening Internet Explorer 5),
   or lets you **Choose One...**. The folder also holds **Install in Netscape**, **Install in
   Internet Explorer**, `SheepStation CA.crt`, `Fingerprints`, and `Read Me`.

**From the built-in web page (fallback or standalone SheepShaver):**

If you don't insert Guest Tools (or are running standalone SheepShaver with `sheepssl on` /
`NS_SHEEPSSL=1`), open this address in the browser inside the Mac:

```
http://10.0.2.2:4430/
```

That guided page, **Install the SheepStation certificate**, puts your browser's steps first and
links to `http://10.0.2.2:4430/sheepssl-ca.crt`, which launches the same browser dialogs.

**Browser dialogs (same for both routes):**

- **Netscape Navigator:** a **New Certificate Authority** window opens. Click **Next** three times
  (on the third screen it shows *Certificate for: SheepStation*). Tick *Accept this Certificate
  Authority for Certifying network sites* and click **Next**. Leave *Warn me* unticked, click
  **Next**, type a name such as `SheepStation`, and click **Finish**. The first time you open a
  secure page, Navigator says *You have requested a secure document*; click **OK** or **Don't
  Show Again**.
- **Internet Explorer 5:** it says *You have been sent a Certificate Authority*. Click **View
  Certificate Authority**, tick *I have verified that the Certificate is not a forgery* and *I
  trust the Issuer to verify Internet security*, then click **Accept**. Internet Explorer then asks
  for a **certificate password** three times: to define it, to confirm it, and to add the
  certificate. You can leave it empty and click **OK** each time. Click **OK** when it says the
  certificate authority was added successfully.

From then on, Internet Explorer asks for that certificate password the first time it opens a
secure page after each launch. If you left it empty, click **OK**. This is how Internet Explorer
protects its certificate store, and SheepStation can't turn it off. Internet Explorer may also
say *You are entering a page which is secure*; click **OK**.

To check that it worked, open `https://example.com/`. The page should load with a closed padlock
and no warning.

**Removing the certificate.** In Navigator, click **Security** in the toolbar, then **Signers**
under Certificates, select the name you typed and click **Delete**. In Internet Explorer, choose
**Edit → Preferences**, then **Security** under Web Browser, select *SheepStation Local CA* and
click **Delete**.
<!-- Note: deleting the certificate is UNMEASURED live in both browsers (#3755); steps above are
     unexercised against Navigator 4.77 / IE5 delete controls. -->

The certificate and its keys live on your computer in
`~/Library/Application Support/SheepStation/sheepssl/`. Don't share that folder. If you delete it,
SheepStation makes a new certificate the next time SheepSSL starts, and every browser needs the
install again.

#### When a site's certificate is bad

If macOS doesn't trust a site (for example its certificate has expired, or names a different
site), the browser doesn't get the site. It gets a SheepStation page instead, titled **This site could not
be verified**, naming the site and the reason (for example `trust:expired`). There's no button to
continue anyway, because the browser only ever sees SheepStation's certificate; a warning you
could click past would skip the check that macOS just made. The check happens before the browser's
request is sent, so the page says **No request was sent to the site**: nothing you typed or
submitted reached it.

A page titled **This site could not be reached** means SheepStation couldn't open a connection to
the site at all (`io:` reasons) or refused the destination name (`bad-host`, `io:bad-host`, or
`no-host`), which is a network or hostname refusal, not a certificate verdict. Again, no request
was sent. SheepStation retries transient `io:` connection failures at most twice (up to three
attempts total) before showing it, and never retries trust failures, timeouts, cancellations, or
`bad-host` / `io:bad-host` refusals (`#3782`).

Navigator 4.77 sometimes shows this page in place of the whole page when only one part of it,
such as a style sheet, failed.

#### Limits

- **Only 2001-era browsers are bridged.** SheepSSL answers browsers that offer SSL 3.0, TLS 1.0
  or TLS 1.1 without naming the site in the handshake (SNI), which is what Navigator 4.77 and IE5
  do. Navigator 4.77 and IE5 on Mac OS 9.2.2 are the only browsers tested. Apps that already speak
  modern TLS and keep their own certificates, such as Classilla, are passed straight to the site
  untouched, as if SheepSSL were off.
  <!-- Note: modern-TLS passthrough is host/unit-verified only, not exercised live with Classilla. -->
- **Hostnames containing underscores (`_`) are refused (`#3775`).** Per strict DNS/SNI hostname
  validation (`bad-host` / `io:bad-host`, no retry), hostnames must use only standard DNS
  hostname characters (ASCII letters, digits, hyphens, and dots). Sites or subdomains whose
  hostname contains an underscore (`_`) — as well as IPv6 bracketed literals or
  control/percent/userinfo characters — are refused immediately with the **This site could not be
  reached** error page and fail closed rather than falling back to DNS guessing or bypassing
  verification.
- **Secure web pages on port 443 only.** Secure mail (IMAP, POP or SMTP over TLS), news and other
  ports are not bridged.
- **The padlock describes the connection to SheepStation, not to the site.** The browser's
  padlock and certificate details show the SheepStation certificate, not the site's real one.
  macOS checked the real certificate before the page reached you, and refused it if it was bad;
  the browser can't show you which certificate that was. SheepStation's own error page also
  shows a closed padlock, so read the page rather than the padlock.
- **Old browsers can't render much of the modern web (CSS compatibility `#3774`).** SheepSSL gets
  the page to the browser, but many current sites rely on scripts, layouts, and HTTP features
  these browsers don't understand, so pages may look broken, unstyled, blank, or very slow.
  Navigator 4.77 also quits on stylesheets containing raw non-ASCII bytes in `0x80`–`0x9F`
  followed by substantial CSS (`#3756`); by default SheepSSL rewrites non-ASCII characters in
  bridged HTTPS `text/css` responses (identity-encoded, up to 2 MiB, UTF-8 or windows-1252) as
  6-digit CSS escapes and strips `Accept-Encoding` on `.css` requests (`#3774`, disable with
  `NS_SHEEPSSL_CSS_ESCAPE=0`). Sheets over 2 MiB, compressed responses on non-`.css` paths, other
  character sets, plain HTTP sheets, and Navigator's own unrelated memory/layout limits remain
  unchanged and can still render poorly or quit.
- **Site names come from the Mac's own lookups.** These browsers don't say which site they want
  until after the handshake, so SheepStation names its certificate after the names the Mac
  recently looked up for that address (UDP DNS only; DNS over TCP is not observed). When several
  sites share one address, the certificate lists all of them. Each request is then sent to the
  site named in the request, and macOS checks that site. If a single connection switches to a
  different site, SheepStation closes it and the browser opens a new one, so each site gets its own
  check. A request that doesn't name its site is answered only when exactly one name is known for
  the address; otherwise you get the "could not be reached" page.
- **Not with VDE Bridge or None.** SheepSSL lives in the Internet (NAT) networking.

#### Privacy

SheepStation decrypts each page in order to check the real site and pass the page on; that's how
the bridge works. It doesn't write page contents or headers to its logs. By default `boot.log`
records only each secure request's method, site name, and the **first** path segment (for example
`GET example.com /account/...`, truncated at 16 bytes or at `;`/`=`/`%2F`, with `/` for the
root) — no query string, query length, or hash is logged. Setting `NS_SHEEPSSL_LOG_URLS=1` logs
full request lines (including queries) and the CA page's User-Agent, for local debugging only;
don't post such a log.

#### Turning it off

In the app: shut the Mac down, open **Mac Settings → Networking**, and set **SheepSSL secure web
(experimental)** to **Off**. The Mac then behaves as if SheepSSL didn't exist: port 443 connects
straight to the site, and Navigator and IE5 can't open modern `https://` sites.

Advanced users launching SheepShaver directly can set `sheepssl off` (or `sheepssl false`) in
the prefs file, or `NS_SHEEPSSL=0` (or `off`) in the environment, which overrides the pref for
that run (`sheepssl auto` and `NS_SHEEPSSL=auto` follow `SHEEPSSL_PRODUCT_DEFAULT_ON`, which is on).
The app ignores an inherited `NS_SHEEPSSL` and uses the Mac's setting. `boot.log` prints one line
saying which one won, for example `[SHEEPSSL] state=off reason=pref-off` or
`[SHEEPSSL] state=on reason=default(auto)`. Developer detail is in
[DIAGNOSTICS.md](DIAGNOSTICS.md#sheepssl-https-bridge-sheepssl-ns_sheepssl-3725).

#### Troubleshooting SheepSSL

- **Navigator says "no common encryption algorithm(s)", or IE5 can't open any `https://` site:**
  SheepSSL isn't running for this Mac. Check that **Mac Settings → Networking → SheepSSL secure web
  (experimental)** is **Automatic (default)** or **On** (not **Off**), networking is **Internet
  (NAT)**, and you restarted the Mac after changing it. In `boot.log`, the `[SHEEPSSL] state=` line
  says why it's off.
- **The browser questions the certificate on every secure site:** the SheepStation certificate
  isn't installed in that browser yet (for example Navigator shows *New Site Certificate*), or the
  certificate folder was deleted and a new one made. Install it again as above.
  <!-- Note: exact missing-CA prompt wording in IE5 is UNMEASURED; quote once recorded. -->
- **Navigator shows Certificate Name Check, or IE5 says the certificate name is not correct:**
  SheepStation didn't see a recent lookup of that site's name, so the certificate doesn't list
  it. Reload the page or retype the address. macOS still checks the real site either way.
- **Internet Explorer asks for the certificate password:** expected, once per launch. Click
  **OK** if you left it empty.
- **"This site could not be reached":** try again, or check the site's hostname. Some servers drop
  macOS's initial connection and SheepStation retries transient `io:` errors at most twice (up to
  three attempts total); hostnames containing underscores (`_`) or invalid host syntax (`bad-host`
  / `io:bad-host`) fail closed immediately without retrying. If a browser on your computer can't
  open a valid site either, the problem is your network or the site.
- **"This site could not be verified":** macOS doesn't trust that site. SheepSSL won't load it.
- **Pages stall or the browser seems stuck on a secure site:** press Stop and reload. If that
  doesn't help, choose **Special → Restart** in Mac OS; a Restart closes every secure connection
  and makes SheepStation forget the names and sessions it learned.
- **Navigator quits on launch or on a heavy modern page:** Navigator's stock home page loads
  `https://www.apple.com`, whose raw UTF-8 stylesheets previously caused Navigator 4.77 to quit
  (`#3756`). SheepSSL now escapes non-ASCII stylesheet bytes automatically (`#3774`), so `apple.com`
  survives by default, though sheets over 2 MiB, unsupported charsets, `NS_SHEEPSSL_CSS_ESCAPE=0`,
  or Navigator's own layout/memory bugs can still crash it. Open Navigator's **Edit → Preferences →
  Navigator** and set a blank or simpler home page if a heavy page causes trouble.

### VDE (virtual distributed Ethernet)

With `--with-vdeplug` and `vdeplug` (`brew install vde`; `libvdeplug.h`), VDE enables bidirectional
Ethernet, bridging, inbound connections, and TAP devices (`ether vde` for default socket;
`ether vde:<dest>` persists a `vdeplug` URL across runs; changes apply next launch). Local/default
VDE reconnects on classified failures with `250 ms–5 s` backoff and sanitized logs; `cmd://` and
remote URL plugins require an emulator restart after loss. If the build did not find `libvdeplug`,
VDE support is compiled out and `vde`/`vde:` prefs are ignored (`configure` prints
`VDE support ...... : yes` when enabled).

Example — remote TAP over ssh:

```
sheepshaver --ether 'vde:cmd://ssh root@server vde_plug tap://tap0'
```

## Guest Tools & Setup Wizard

**SheepStation Guest Tools** is a virtual CD packaged inside SheepStation that helps Classic Mac OS
fit with your host Mac and modern websites without installing background patches or system
extensions. Nothing on the disc modifies your Mac until you open a tool and confirm its prompt.

### Inserting the Guest Tools disc

Guest Tools is inserted only while Mac OS is running — never attached at startup (a disc in the
optical drive at startup makes the ROM try to boot it) and never ejecting an existing disc:

1. Start your Mac and wait for the Finder desktop. Ensure the CD/DVD tray is empty (if another
   disc is mounted, eject it in Finder with **Special → Eject** and click **Eject Disc** in
   SheepStation).
2. Choose **Insert Guest Tools** in the Console's **Optical Drive** menu or under **Mac Settings →
   CD/DVD → Guest Tools**. (Unavailable while stopped, while another disc is inserted, or while a
   removable disk is attached.)
3. The **SheepStation Guest Tools** disc appears on the Mac OS desktop with a top-level `Read Me`,
   **Setup Guest Tools**, a hidden `Guest Tools Index` (`kIsInvisible` in Finder), and one folder per component.

### Guided setup with Setup Guest Tools

Double-click **Setup Guest Tools** at the root of the disc to open a native Mac OS checklist of
setup steps read from `Guest Tools Index`:

- Toggle any component checkbox on or off, then click **Continue** (or press Return/Enter) to run
  the checked steps in order. Click **Cancel** (or press Escape / Command-`.`) to exit without
  changing anything.
- If SheepSSL has not created `SheepStation CA.crt` yet, **Secure Web Certificate** starts
  unchecked with `(CA not ready)` so you are not stuck on an unavailable certificate.
- Steps run in one of two modes:
  - **Automatic-advance steps (`"run"`):** used for **Set Time Zone**, **Shared Folder Helper**,
    and **Guest System Report**. The wizard launches the tool, waits cooperatively while you answer
    its dialogs, and advances automatically as soon as that tool quits.
  - **Interactive steps (`"interactive"`):** used for **Secure Web Certificate**, **Network
    Check**, **Desktop Setup**, **System Preset**, and **Get Classic Software**. The wizard launches
    the tool and waits at a prompt so you can complete browser certificate dialogs, adjust
    **TCP/IP**, personalize your Desktop, preview or apply extension presets, or choose and copy
    classic software before choosing **Next** (or stopping the wizard).
- When the selected steps finish, **Setup Guest Tools** shows a summary of which components ran and
  which were skipped or failed.

### Running components standalone

Every component works on its own without the wizard. Open any component folder on **SheepStation
Guest Tools**, read its `Read Me` first, and double-click its application or open its HTML files
directly.

### Included components

| Component | What it does | Wizard default |
|---|---|---|
| **Secure Web Certificate** | Installs this host's SheepStation CA certificate in Netscape Navigator 4.77 and/or Internet Explorer 5 via each browser's own certificate dialog (`Install Certificate` defaults to **Both** or **Choose One...**, alongside `Install in Netscape`, `Install in Internet Explorer`, `SheepStation CA.crt`, `Fingerprints`; fallback `http://10.0.2.2:4430/`). See [Secure websites (SheepSSL)](#secure-websites-sheepssl). | Checked (`interactive`; unchecked if CA not ready) |
| **Classic Web Starter** | Provides `Open Start Page` (finder-safe launcher), `Start Page.html`, and `Bookmarks.html` (`SheepStation Classic Web` bookmark folder) in classic HTML for Navigator 4.77 and IE5, linking both plain `http://` classic sites and SheepSSL `https://` sites. | Standalone (open from its folder) |
| **Set Time Zone** | Reads the host-generated `Host Time Zone` file (`SHEEPSTATION-TIMEZONE/1`), compares your Mac's current setting with the host's GMT offset and Daylight Saving Time, and updates `WriteLocation` (preserving latitude/longitude) on confirmation. | Checked (`run`) |
| **Network Check** | Queries Open Transport (`OTInetGetInterfaceInfo`) for IP address, subnet mask, router, and DNS server, probes SheepSSL bridge reachability at `http://10.0.2.2:4430/`, and provides an **Open TCP/IP** button to open `System Folder:Control Panels:TCP/IP` directly. | Checked (`interactive`) |
| **Shared Folder Helper** | Checks whether SheepStation's ExtFS `Unix` shared volume is mounted, offers **Open Unix** in Finder or **Make Alias…** to place a `Unix` alias on the Desktop or in `Apple Menu Items` (asking before replacing an existing item), or explains how to configure **Mac Settings → Shared Folders** while stopped. | Checked (`run`) |
| **Desktop Setup** | Personalizes your Mac OS 9 Desktop: creates a `Classic Mac Links` Desktop folder of native Internet Location shortcuts (Macintosh Garden, Mac OS 9 Lives, FrogFind, 68k.news, SheepStation, and SheepStation Secure Web), reversibly moves stock Mac OS 9 Desktop aliases (`Register with Apple`, `Browse the Internet`, `Mail`, `QuickTime Player`) into `Unused Desktop Items`, and installs four SheepStation artworks into `System Folder:Appearance:Desktop Pictures:` while setting your chosen wallpaper via Appearance. | Unchecked (`interactive`) |
| **Guest System Report** | Read-only diagnostic tool that writes `SheepStation System Report.txt` (`SimpleText`) on your Desktop after confirmation, recording Mac OS version, machine type, Virtual Memory/RAM, display mode, Open Transport IP/DNS, mounted volumes, and time zone GMT offset/DST. | Unchecked (`run`) |
| **System Preset** | Reversibly disables unused Mac OS 9 services for a single-user Mac (Multiple Users, USB Printer Sharing, and unused iTunes portable device drivers), previewing every file before moving active items to `(Disabled)` folders and recording moved items in `System Folder:Preferences:SheepStation Preset Snapshot`. Credited to Mac OS 9 Lives contributors DieHard and macTron. | Unchecked (`interactive`) |
| **Get Classic Software** | Copies selected classic apps, add-ons, and native Mac OS 9 Appearance Manager themes (`System Folder:Appearance:Theme Files:`) to Mac OS 9. For a 1-click flow without swapping discs, choose **Devices → Optical Drive → Software Library…** in SheepStation: the host downloads and prepares your selections and inserts a single self-contained Classic Software disc containing both this app and the payload (works with SheepSSL off). Advanced users can also stage/prepare on the host (`sheep classic-software stage` / `prepare`) or open a payload folder via **Choose Folder**. | Unchecked (`interactive`) |

### Guest Tools updates

SheepStation remembers which Guest Tools disc version and component versions each Mac has inserted.
When a newer release ships an updated disc or component:

- The menu item reads **Insert Guest Tools (Update Available)** in the Console's **Optical Drive**
  menu.
- **Mac Settings → CD/DVD** displays an **Update available:** banner listing the new disc version
  and updated components (and, if an older Guest Tools disc is still in the drive, reminds you to
  eject it first before inserting the new one).

### Ejecting and reversing changes

Guest Tools installs **zero extensions, zero INITs, and zero background software**. When you are
done, select **SheepStation Guest Tools** in Finder and choose **Special → Eject** (Command-E),
then click **Eject Disc** in SheepStation. Each component is individually reversible:

- **Secure Web Certificate:** delete the SheepStation CA in Netscape (**Security → Signers →
  Delete**) or Internet Explorer (**Edit → Preferences → Security → Delete**).
- **Classic Web Starter:** reset your Home Page in browser preferences (**Use Default**), and delete
  the **SheepStation Classic Web** folder from Bookmarks or Favorites.
- **Set Time Zone:** open **Apple menu → Control Panels → Date & Time → Set Time Zone…** (or toggle
  Daylight Saving Time) to choose any time zone.
- **Network Check:** read-only; changes nothing on your Mac (any manual **TCP/IP** changes can be
  reverted in that control panel).
- **Shared Folder Helper:** drag any `Unix` alias from your Desktop or `System Folder:Apple Menu
  Items` to the Trash; to disconnect the shared folder itself, clear **Shared Folders** in **Mac
  Settings** while the Mac is stopped.
- **Desktop Setup:** open **Desktop Setup** and click **Restore Tidied** to move stock Desktop
  aliases back out of `Unused Desktop Items`; drag `Classic Mac Links` to the Trash to remove the
  link folder; or switch or clear the Desktop picture in **Apple menu → Control Panels → Appearance
  → Desktop**.
- **Guest System Report:** drag `SheepStation System Report.txt` from your Desktop to the Trash.
- **System Preset:** open **System Preset** and click **Restore Snapshot** to move every recorded
  item still in `(Disabled)` back to its active folder (then restart Mac OS 9), or re-enable any
  item individually in **Apple menu → Control Panels → Extensions Manager**.

## Performance

The JIT translates PPC to ARM64 on demand. Both GPR (`ra_load`/`ra_store`, caching up to 8 PPC GPRs
in callee-saved ARM64 `x21`–`x28` with LRU eviction and block-exit flush) and FP
(`ra_fp_load`/`ra_fp_store`, caching up to 8 PPC FPRs in `V16`–`V23`) register allocators are on by
default in `ppc-jit.cpp`; unconverted handlers stay coherent via `emit_load_gpr`/`emit_store_gpr`
and `emit_load_fpr`/`emit_store_fpr`.

### Environment Variables

| Variable | Description |
|----------|-------------|
| `NS_USE_JIT=0` | Force interpreter mode (JIT is on by default) |
| `NS_WP3=<stages>` | CPU-contract stage selector (`ns_wp3.h`). `no-dec-ipl-copy`, `line`, `apply`, `trap-latch`, and `rfi-latch` are **default ON** (`line` and `apply` permanent; `NS_WP3=none` retired in [#3340](https://github.com/khawkins98/NewSheep/issues/3340) and refuses startup). Stage 6 `edp-one-page` auto-arms under Coherent VM-on (opt-in under VM-off); Stage 8 `irp-one-page` is opt-in. Comma-separated lists override defaults; unknown, empty, duplicate, or conflicting (`no-dec-ipl-copy`/`edp-one-page` with `NS_M18_EDP_REDIRECT=1`) values refuse startup. See [bounds](DIAGNOSTICS.md#wp3-cpu-contract-experiment-default-off). |
| `NS_ARCHITECTURE=coherent`/`newclassic` | System architecture; overrides the `architecture` pref ([details](#system-architecture)). Unset = Coherent Memory (VM on or off; Routed retired in [#2871](https://github.com/khawkins98/NewSheep/issues/2871) Phase C); `newclassic` selects New Classic (experimental). Logged as `[ARCHITECTURE]`. |
| `NS_M18_GUEST_VM_OFF` | Guest Virtual Memory policy. Unset = Mac OS decides on supported 9.2.2 (`v02.28`, Coherent, 128/256/512 MB) and VM stays off elsewhere; `0` = Mac OS decides; any other value (`1`) = keep VM off. Logged as `[VM-STATE] policy=` ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)). |
| `NS_READY_CPU=1` | Developer-only, default-off: prints emulator CPU seconds (`[READY-CPU]`) and JIT work counters (`[READY-WORK]` C dispatches; `[JIT-ILOOKUP] hits=` ROM jumps skipping dispatcher) at `[READY]` for busy-host timing comparisons. |
| `NS_IJIT_ROUTE_CENSUS=1` | Developer-only, default-off: counts eligible postpublication canonical IJIT cache lookups and hit routes (exit report separates no lookup from no hit; does not measure CPU time or Finder progress). See [canonical IJIT cache route census](DIAGNOSTICS.md#canonical-ijit-cache-route-census-ns_ijit_route_census). |
| `NS_UI_AUTH=1` | Developer-only, default-off: bounded reads of opaque UI candidates and current ROM window. Requires Darwin (no census since [#2235](https://github.com/khawkins98/NewSheep/issues/2235); default on in `heavy-finder-v0227-vmon`); read failures stay unavailable, not absent alerts. See [measurement scope and limitations](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1419-WINDOW-AUTH.md). |
| `NS_UI_SELECTION=1` | Developer-only, default-off: candidate producer capture (requires `UI_AUTH` + caller continuation). Bounds interpreter handler pairs and source-frame candidates without identifying an error from a cell value ([measured selection campaign](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1419-SELECTION-PROVENANCE.md)). |
| `NS_UI_SOURCE_ROUTE=1` | Developer-only, default-off: current source/frame route capture after authenticated survey return (requires `UI_AUTH` + continuation; mutually exclusive with `UI_SELECTION`; selected accessor backing is not architectural PA). See [measured scope and refusals](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1440-SOURCE-FRAME-ROUTE.md). |
| `NS_WINDOW_TITLE=text` | Per-run window title; beats `title` pref (`ss-slot-boot.sh` sets it from `--label` as `slot N · #issue · branch · label`; e2e sets `e2e · #issue · branch · script`). Empty = unset. |
| `NS_JIT_NO_HEARTBEAT=1` | Suppress periodic heartbeat, diagnostic-log, boot-stall, and HOT-PC/HOT-68K output (exact `1` only; explicitly armed ring/memory dumps and periodic seeds stay live). |
| `NS_JIT_VERIFY=1` | Differential verify: re-run every JIT block through interpreter and compare. Extremely slow. |
| `NS_JIT_NO_ROM=1` | Keep ROM interpreter-only, JIT only RAM |
| `NS_M18_DR_STACK_TRANSITIONS=1` | Developer-only exact-`v02.27` stack/context census (default off, observe-only; incomplete/rejected evidence reports `INCONCLUSIVE`). |
| `NS_JIT_NO_CHAIN=1` | Disable block chaining |
| `NS_JIT_TRACE_RING=1` | Enable block-level execution history ring |
| `NS_JIT_CACHE_KB=N` | Override code cache size in KB (default 262144 = 256 MB) |
| `NS_JIT_DIAG_LOG=/path` | Write diagnostic evidence verbatim to an explicit durable path (does not update `/tmp/jit_diag.log`). See `DIAGNOSTICS.md` “Diagnostic-log retention.” |
| `NS_JIT_PROFILE=/path` | Write execution profile on clean shutdown (hot blocks + `[JIT-COMPILED-MIX]` per-class op counts incl. `AltiVec=N`) |
| `NS_FORCE_ALTIVEC=1`/`=0` | Dev override for the `altivec` pref (force AltiVec advertisement on/off regardless of prefs) |
| `NS_TIME_MODE=deterministic`/`host`/`clamp` | Guest-time preset ([#2036](https://github.com/khawkins98/NewSheep/issues/2036)): `deterministic` (work-paced), `host` (wall time), or `clamp` (default). Explicit time switches override it with `[TIME-MODE] UNSUPPORTED`. |
| `NS_DUMP_ROM=/path` | Dump full decompressed post-patch ROM image at startup for offline disassembly (NewWorld `.rom` files are compressed). |
| `NS_PROBE_PC=0xADDR[:fields][;…]` | No-recompile register/memory dump at block-entry PCs (`rN`, `[0xADDR]`, or omit for full dump; logarithmic sampling; up to 8 PCs, 16 fields each). See `DIAGNOSTICS.md` env-var table for examples. |
| `NS_SEED_MEM=…` | No-recompile guest-memory poke: immediate `0xADDR=0xVAL` (at NW-trampoline-end) or PC-triggered `0xPC:0xADDR=0xVAL` (first JIT visit of `0xPC`); up to 16 semicolon-separated 32-bit writes; MMIO refused. See `DIAGNOSTICS.md`. |
| `NS_ROM_LENIENT=1` | **ROM porting tool.** Force lenient `PatchROM()` mode on unadmitted `ROMTYPE_NEWWORLD` (no-op on OldWorld): pattern misses log `[ROMPATCH] SKIP <name>` and continue instead of aborting. Sealed-manifest families auto-use bounded relocated search; 9.0.4 G4 ROM auto-enables by checksum. See `DIAGNOSTICS.md`. |
| `NS_ROM_PATCH_TRACE=1` | **ROM porting tool.** Log every `find_rom_data` search as `[ROMPATCH] find_rom_data [...] -> HIT/RELOCATED/MISS` (zero cost when unset; pair with `NS_ROM_LENIENT=1`). |
| `NS_ROM_NO_904=1` | Opt out of checksum auto-detected 9.0.4 lenient mode (does not disable manual `NS_ROM_LENIENT=1`). |
| `NS_ROM_COMPAT_PARITY=/absolute/container` | **Developer safety gate.** Re-decode container, apply [#391](https://github.com/khawkins98/NewSheep/issues/391)'s sealed plan + 4 modeled mutators, require exact 4 MiB equality, and exit before guest run (does not widen ROM support; prefer `make test-rom-patch-parity`). |
| `NS_GUEST_DATA_MMU=1` | **Test-harness-only (inert in production).** Gates canonical Effective data-MMU route only in synthetic `v02.27` opcode tests (`jit-test/run-data-mmu.sh` / `run-instruction-mmu.sh`), not `guest_dsi_live.cpp`. |
| `NS_M18_AUDIO_REFILL=0` | Opt-out for NewWorld's default callback-backed AWACS `moreRtn` PCM refill (an empty `SoundParamBlock` carrying `moreRtn` reaches SDL; `0` isolates callback regressions and may hang/mute double-buffered games; `=1` enables on legacy profiles). |
| `NS_M18_AUDIO_NATIVE_PASSTHROUGH=1` | Legacy silent escape hatch resuming native `PlaySourceBuffer` without mirroring PCM (differential diagnosis only; superseded by default refill). |

### RPC Guest Memory Inspection

A running SheepShaver exposes a C2.0 RPC server at `/tmp/sheepshaver-<pid>` (`rpc.h`) for live
inspection without lldb:

| Method (id) | Args | Reply |
|---|---|---|
| `mem_search` (23) | `(uint32 value, uint32 start, uint32 end)` — `0` defaults to full RAM | `{"matches":["0x..."],"count":N,"truncated":bool}` (max 1000 hits) |
| `mem_read_json` (24) | `(uint32 addr, uint32 count)` — `count=0` defaults to 64, max 4096 | `{"addr":"0x...","hex":"word0 word1 ..."}` (4-byte aligned, big-endian) |
| `input_trace_phase` (40) | `(int32 phase)` | ACK. Advances gated input-trace phase marker so captures cover the test window rather than filling from boot (observation-only). |
| `input_cursor_point` (41) | `()` | `"x,y"` — guest's **current** cursor point via dual-page low-mem view (deliberately a point, not cumulative min/max bounds which caused a retracted FROZEN verdict in [#1128](https://github.com/khawkins98/NewSheep/issues/1128); read-only). |

`mem_search`/`mem_read_json` validate RAM/ROM/kernel bounds (`mem_read_json` returns `0xDEADC0DE` for
unmapped addresses) and have no standalone CLI wrapper (consumed over Unix socket by Inspector or
scripts).

### Benchmarking

- **Quick A/B (no boot):**
  ```bash
  cd SheepShaver/rom-harness
  make bench BARGS=--save-baseline=/tmp/before.txt   # before a change
  # ... make your codegen change, rebuild ...
  make bench BARGS=--compare=/tmp/before.txt          # after — shows % deltas
  ```
- **In-guest Speedometer 4.02:** tracks Benchmark Mix (integer ALU), Dhrystones, and CPU score.
  Baseline (2026-06-03, Mac OS 8.6 on Apple Silicon): Benchmark Mix `634`, Dhrystones/sec `1,475K`,
  CPU score `64.2`.
- **E2E:** `make e2e` is the supported 9.2.2 boot-to-shutdown smoke (`make e2e-oldworld` runs
  softly deprecated 8.6); `make e2e-bench` / `make e2e-newworld-bench` drive Speedometer over VNC
  (see `SheepShaver/e2e/README.md`). `make e2e-bench` extracts Speedometer's report via `hfsutils`
  (`brew install hfsutils`) into gitignored `SheepShaver/e2e/artifacts/benchmark-history/`
  (`report.txt`/`scores.csv` + `history.csv`) and prints deltas (collect-and-report only; never fails
  the run).

### Diagnosing a "?" boot disk

A flashing **`?` floppy** means classic Mac OS found no bootable System, possibly because another
SheepShaver holds the same writable image:

```bash
pgrep -lf SheepShaver       # inspect executable paths and arguments; do not kill by name
```

Match slot PIDs via `/tmp/ss-slots/slotN/lease` (or executable/args/image for direct runs) and stop
only that exact PID with `SIGTERM` first (`ss-reap.sh` repairs stale leases while sparing healthy
wrappers). If `pgrep` is empty yet `?`-hangs persist after many session launches, macOS's
graphics/VBL timer has degraded — **log out/in or restart**. The E2E harness preflights its image
and refuses (never kills) a held process.

## Building from Source

```bash
cd SheepShaver/src/Unix
NO_CONFIGURE=1 ./autogen.sh
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
            --without-gtk --without-x --without-esd --with-vdeplug
cd ../..
make build
```

`--with-vdeplug` (default yes) needs `vdeplug` (`brew install vde`). If `configure` reports
`VDE support ...... : no`, pass `CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib`.

### Video backend (SDL3 default, SDL2 opt-out)

`configure` defaults to **SDL 3.x** (`sdl3` pkg-config module; `brew install sdl3`, tested with `3.4.10`). Opt out to SDL2
(`brew install sdl2`) with `--with-sdl2`:

```bash
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
            --without-gtk --without-x --without-esd --with-sdl2
```

> **SDL3 is boot-verified.** Links `libSDL3.0.dylib`; Mac OS 8.6 boots to Finder (verified
> 2026-06-04). Report display issues and fall back with `--with-sdl2` if needed.

See repo `README.md` (Build / Prerequisites) and `CONTRIBUTING.md` for full build commands, test
harness usage, and debugging workflow.

## Troubleshooting

- **Black screen on boot:** Check ROM/disk paths and machine family match. Direct quick-start prefs
  require an OldWorld ROM; for NewWorld, use SheepStation or `sheep preflight`.
- **Mac OS 9 installer pauses (~10 s) or hangs at "Updating Apple hard disk drivers":** Fast
  emulated Macs can finish Apple's Drive Setup / CleanupApp helper before the installer checks it
  (over half of installs on fast idle hosts; rare on slow/busy ones). The emulator patches this on
  load by default so the installer resumes after its 10-second timer:
  - Tested on universal 9.2.2; US 9.0.4/9.1/9.2.1 share identical code (disc comparison, not tested
    installs); 8.6 lacks it; translated/machine-specific 9.x discs unchecked.
  - Applies only under JIT (disabled with `NS_USE_JIT=0`). Boot log
    `[INSTALL-PSN-FIX] summary boundary=exit` reports `status=applied` or `status=signature-not-seen`.
  - If stuck >1 minute, stop and reinstall with **Options… → Update Apple Hard Disk Drivers**
    cleared ([SheepStation install steps](../../SheepStation/README.md#install-mac-os-922-on-a-new-disk)).
    `NS_NW_INSTALLER_PSN_FIX=0` disables the patch (developer details: [DIAGNOSTICS.md](DIAGNOSTICS.md)).
- **Slow/sticky/"steppy" captured mouse:** Booting an **installer CD** (minimal System with only
  AppleTalk + Startup Disk and **no Mouse control panel**) leaves Mac OS pointer tracking unapplied.
  1. Boot a full Mac OS 9 installation, not the installer CD.
  2. Adjust guest **Control Panels → Mouse → Mouse Tracking** first.
  3. Only then tune host `mousegrabscale` (very high values make the pointer step per Mac OS tick).
  Context: emulated ADB mice cap at ±63 units/report authentically ([#416](https://github.com/khawkins98/NewSheep/issues/416)).
- **No network:** Check the [launcher connection and guest TCP/IP settings](#connect-mac-os-922-to-the-internet).
- **`https://` sites won't open in Navigator or IE5:** see the SheepSSL
  [troubleshooting list](#troubleshooting-sheepssl).
- **AppleTalk startup policy:** `fastappletalk` defaults to `true`, shortening the interval between
  the 5 `GetMyZone` discovery attempts from 500 to 50 ms (~2.7 s faster startup; TCP/IP and Open
  Transport stay normal). The ~300 ms window can miss real/slow AppleTalk routers; set
  `fastappletalk false` for bridged/VDE AppleTalk or original cadence. Fails closed outside the
  AArch64 PPC JIT (retaining Apple's interval). SheepStation exposes this at **Mac Settings →
  Networking → AppleTalk startup** (explicit saved preferences persist).
- **Slow performance:** Ensure JIT is active (no `NS_USE_JIT=0`); `jNK`/`jRAM` in stderr heartbeat
  should show millions of blocks/s.
- **Game hangs on launch or won't quit to Finder:** NewWorld services Sound Manager
  `SndPlayDoubleBuffer` pull callbacks by default. Compare `NS_M18_AUDIO_REFILL=0` (keeping
  `[AUDIO-AWACS-REFILL]` from the boot log) to isolate regressions;
  `NS_M18_AUDIO_NATIVE_PASSTHROUGH=1` is the legacy silent escape hatch for differential diagnosis.
- **Standalone instance says disk is already in use:** Never run two processes against one writable
  image (SheepStation and `sheep boot` isolate media; `ss-slot-boot.sh` isolates prefs/ports while
  caller-supplied `NS_M18_ATA_IMAGE` stays shared unless `--clone-ata` or a private image is used).
  Verify the exact owned PID and send `SIGTERM` first (escalating only that PID). Never kill by
  name. `ss-reap.sh` cleans orphaned slot leases while leaving healthy wrappers alone.

## Physical write observer range

*(Developer and research observers — off by default, not for ordinary guest runs.)*

- **`NS_LOWMEM_WRITE_OBS=1` / `NS_LOWMEM_WRITE_OBS_END`:** `=1` prints stderr summaries; a file path
  writes per-page reports. `NS_LOWMEM_WRITE_OBS_END=01000000` extends the exclusive physical upper
  bound through the NanoKernel window (default `00eff000`). Parsed once at arming as hex digits
  (optional `0x`/`0X`) within `00eff000..01000000` inclusive; empty, signed, whitespace, junk,
  overflowing, or out-of-range values refuse with a receipt (end knob alone does not arm). Counts
  assign to write start page; pre-bomb bitmap clips spans at the end. Perturbs timing, misses
  flat/legacy-JIT inline stores, and does not replace `NS_M18_NK_WINDOW_GUARD`; zero counts need a
  phase-local positive witness (`consulted` counts alone do not certify). See
  [diagnostic index](DIAGNOSTIC-INDEX.md).
- **`NS_INPUT_PHASE_RUN`:** Requires a 32-char lowercase hex token for bounded ordered VNC/SDL3
  keyboard-phase receipts on hardware ADB; requires a separate genuine guest endpoint, refuses
  contamination/incomplete coverage, and does not prove app completion
  ([ordered phase accounting](DIAGNOSTICS.md#ordered-keyboard-phase-accounting-default-off)).
- **`NS_M18_ACTUAL_TAIL_SCALAR=1`:** Retains bounded history of interpreted `SUBPAGE` tail scalar
  buffers with backing pointers and DR-local controls; establishes neither 68k opcode, branch
  producer, nor successful mapping
  ([accessor observation contract](DIAGNOSTICS.md#actual-detached-tail-scalar-buffer-observer)).
- **`NS_NATIVE_TRANSITION_OBSERVER=1`:** Requires `NS_NATIVE_TRANSITION_NONCE` (16–64 ASCII
  letters, digits, `_`, or `-`; invalid identity refuses). Latches at first architectural register
  setter; records pre/post `MSR`, `SDR1`, `SR0..15`, and initialized `BAT0..3` at the shared MSR
  setter and interpreted `SDR1` assignment with PID/CPU and ordered packets (`BAT4..7` uninitialized
  and never read). Emits ≤128 ordinary + 3 reserved first-edge/nonzero records plus exit
  coverage/drop summary (missing summary = incomplete). Proves neither native ownership nor VM
  activity; data/fetch/HLE/device coverage unmeasured; changes no policy; timing cost unmeasured.
- **`NS_PASSIVE_CALLER_OBSERVER=1`:** Requires independent `NS_PASSIVE_CALLER_NONCE` (16–64 ASCII
  letters, digits, `_`, or `-`; invalid identity refuses). Records bounded writer/branch window
  without changing serving policy; caller readiness, native ownership, and runtime coverage stay
  unmeasured; nonce does not replace slot/build/media identity
  ([passive caller observer contract](PASSIVE-CALLER-OBSERVER.md)).
- **`NS_TEST_PRAGMATIC=1`:** Private synthetic opcode fixture (`_STATE`/`_MEMORY`) owned by the
  [bounded CPU differential driver](../jit-test/PPC-DIFFERENTIAL.md); runs before prefs/device
  startup and is not a guest launch setting.
