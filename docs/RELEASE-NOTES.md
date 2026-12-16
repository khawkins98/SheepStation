# SheepStation v1.0.0-rc.1 release notes

<!--
Status: Active. Owner: the maintainer publishes each release; each known issue links its tracking issue.
Why this doc exists: one plain-language page for someone downloading SheepStation: what it supports,
how to open it, what can still go wrong and what to do about it.
Rewrite when: the next release replaces rc.1. When a known issue's tracking issue closes, remove its
row here in the same PR.
-->

> **`v1.0.0-rc.1`** is SheepStation's first public release and the release candidate for 1.0.
> Download `SheepStation-v1.0.0-rc.1-macos-arm64.zip` from
> [GitHub Releases](https://github.com/khawkins98/sheepstation/releases), where its sha256 is
> published. It contains no Apple ROMs or Mac OS media.

A release candidate is meant to be 1.0 unless testing finds a problem worth fixing first, so please
report what you find. Keep backups of any Mac disk you care about.

## What works

- **Mac OS 9.2.2, from the universal installer CD.** You supply a disc image of the universal Mac
  OS 9.2.2 install CD; no separate ROM file is needed, because the app reads the ROM from the
  installer and checks it before creating anything. Which image is accepted, and where people
  usually find one: [INSTALLER-MEDIA.md](INSTALLER-MEDIA.md). SheepStation never ships Apple ROMs
  or Mac OS media.
- **Apple silicon Macs with macOS 26.2 or later.** There is no Intel or universal build. The
  minimum is set by the newest program bundled inside the app; release packaging pins it to macOS
  26.2 and refuses any bundled program that needs something newer
  ([how it is checked](../SheepStation/DEVELOPMENT.md#packaging-licences-and-limits)).
- **One self-contained app.** The emulator, its libraries, Python and the archive tools are inside
  the app, so Mac OS 9.2.2, Work Disk and Exchange Disk work without Homebrew or a source
  checkout. Only optional **VDE Bridge** networking needs something extra: a running VDE switch.

Older Classic Mac OS releases (System 7.5 to Mac OS 9.0.4) are still in the app under
**Advanced**, but they are less tested and best effort
([support policy](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy)).

## What's in v1.0.0-rc.1

New since the alphas:

- **Faster on Apple silicon.** Most AltiVec vector and floating-point instructions now run as
  native Apple silicon code, alongside lighter memory and dispatch work. In the maintainer's
  benchmarks on an Apple M5 against QEMU 11.0.2 (256 MB, Virtual Memory on), Mac OS 9.2.2 starts in
  about half the time[^spread-boot] and apps such as Photoshop 7.0.1 and iTunes run noticeably
  faster,[^spread-apps] with identical output. Figures and method:
  [README Performance](../README.md#performance) and [BENCHMARKS.md](BENCHMARKS.md).
- **Faster disks.** Hard disks and CDs use DMA transfers by default (the install copy is about 15% quicker).
  **Mac Settings → Advanced → Storage bus** changes the mode if a disk misbehaves.
- **More installer discs work.** The MacOS9Lives "Unsupported G4s" disc and some other 9.2.2 discs
  are now accepted, and picking a `.zip` or other archive instead of a disc image tells you to
  extract it first. The universal 9.2.2 installer is still the tested, recommended image
  ([installer media guide](INSTALLER-MEDIA.md)).
- **Each Mac runs in its own native macOS window** with a compact toolbar and menus, close and
  resize confirmations, drag-and-drop for files and discs, and two-way Unicode clipboard sharing.
  The Library window handles setup, settings, media and bug reports.
- **Secure websites (experimental, on by default).** Netscape Navigator 4.77 and Internet Explorer 5
  can open modern `https://` sites through SheepSSL; see
  [Secure websites](#secure-websites-sheepssl) below.
- **SheepStation Guest Tools.** **Insert Guest Tools** mounts a disc with a **Setup Guest Tools**
  wizard and tools to install the web certificate, start classic web browsing (Classic Web
  Starter), set the time zone, check the network, help with a Shared Folder and make a system
  report. The app tells you when newer tools are available.
- **Mac window titles follow the front application**, and Mac OS 9.2.2 Macs can attach extra
  writable disks.
- **Experimental SheepStation Ethernet adapter** in **Mac Settings → Networking**, alongside the
  default Apple Ethernet.
- **Release builds contain no OpenSSL** and are licensed `GPL-2.0-or-later`.
- **Setup fixes:** clearer errors when installer media or storage access fails, and the default
  fresh install refuses older ROM families.

Also included, from the last alpha:

- **Virtual Memory follows Mac OS.** With **Follow Mac OS** (the default, in **Mac Settings → Mac
  Memory**), universal Mac OS 9.2.2 at 128, 256 or 512 MB uses the setting in Mac OS's own Memory
  control panel, which a fresh install turns on. Virtual Memory uses about 11% more host CPU
  instructions.[^spread-vm] It is always off at 64 MB and under experimental New Classic. With a ROM
  other than 9.2.2's own, it is off unless you choose **On**. You can choose **On** or **Off** per Mac.
- **Restart in place.** **Special → Restart** restarts New World Macs in the same window, keeping
  PRAM and the **Startup Disk** choice. Old World and New Classic Macs shut down cleanly instead.
- **Mac Settings in its own window**, with options that don't apply to 9.2.2 hidden (your saved
  settings are kept).
- **ATI graphics follow the window size.** With **Follow Window Size**, the ATI Rage 128 Pro Ps
  changes resolution as you resize the window (within the modes Mac OS's ATI driver offers). 3D is
  experimental and varies by title.
- **Help with Software Update stalling Shut Down.** At launch, the app offers to turn off Mac OS
  9.2.2's weekly Software Update check (**Turn Off** / **Not Now** / **Don't Ask Again**), and it
  explains a Shut Down that has stalled for 60 seconds, offering **Force Stop**.
- **Streaming sound.** Uncompressed audio streams play, with Virtual Memory on or off: AIFF and MP3
  in Panic Audion 3.0.2 Classic, and uncompressed QuickTime sound. Compressed QuickTime sound is
  still silent (see [Known issues](#known-issues)).
- **More native vector code and floating-point fixes.** More AltiVec instructions run as native
  Apple silicon code (AltiVec is on by default), and 24 PowerPC floating-point results were
  corrected. These are correctness and efficiency changes; Photoshop filter timing did not
  measurably change.
- **Installer no longer hangs at "Updating Apple hard disk drivers".** It pauses for about 10
  seconds and continues.
- **No Homebrew needed** for Work Disk, Exchange Disk or Software Library unpacking; the app
  carries its own tools and licence notices (`GPL-2.0-or-later`).
- **Less work in the JIT and disk access**, measured as fewer host instructions and cycles (see
  [Details for developers](#details-for-developers)); this is not a wall-clock speed claim.

Earlier alphas added persistent PRAM settings, Internet (NAT) networking, pre-formatted 2–32 GiB
install disks, fast CD startup, waking from sleep, ATI 2D drawing fixes and the Power commands. Full
history: [CHANGELOG.md](../CHANGELOG.md).

## Secure websites (SheepSSL)

Netscape Navigator 4.77 and Internet Explorer 5 only speak SSL 3.0, which no current site accepts. SheepSSL answers them on your
Mac, connects to the real site with modern encryption, and lets macOS check the site's certificate.
It works with **Internet (NAT)** networking and is **Automatic** (on) unless you choose **Off** in
**Mac Settings → Networking**. Install the SheepStation certificate once in each browser, from
**Insert Guest Tools** → **Secure Web Certificate**. It is experimental: secure pages on port 443
only, the padlock shows SheepStation's certificate rather than the site's, and many modern pages are
too much for these browsers. Full guide, limits and troubleshooting:
[Secure websites (SheepSSL)](../SheepShaver/docs/USER-HANDBOOK.md#secure-websites-sheepssl).

**Coming in the next release ([#47](https://github.com/khawkins98/SheepStation/issues/47)):**
SheepSSL also simplifies modern secure pages so these browsers can show them: scripts removed,
newer layout and images replaced with ones the browser knows (WebP and AVIF pictures are
converted to JPEG or PNG, at most 800 pixels wide), and text the Mac can display. Each
simplified page starts with a "Simplified by SheepStation · View original" line, and View original
shows the page as the site sent it. It is on by default, best effort, and not a safety filter;
**Mac Settings → Networking → Simplify modern web pages** turns it off
([Simplified pages](../SheepShaver/docs/USER-HANDBOOK.md#simplified-pages)).

## Compatibility

- **Data folders (`v1.0.0-rc.1` onward):** App data lives under
  `~/Library/Application Support/SheepStation` and the ROM cache under
  `~/Library/Caches/SheepStation/roms`. Earlier `SiliconSheep` alpha folders do not migrate
  automatically; move them manually and leave compatibility symlinks (or rewrite paths in
  `VMs/vms.json` and per-Mac `prefs`) per [`SheepStation/README.md`](../SheepStation/README.md#upgrading-from-siliconsheep).
- **Shared Folder default (`#56` / `#38`):** `v1.0.0-rc.1` turned the Shared Folder default off
  (`#33`) because the single-owner `.Disk` conflicted with `.AppleCD` on unit 62. Subsequent builds
  towards 1.0 move single-owner `.Disk` to a free unit (with classic ExtFS fallback) and turn the
  default back on for eligible Macs.
- **Snapshots & cross-build restore (`#50`, `#74`):** `v1.0.0-rc.1` shipped without whole-machine
  snapshots. Builds towards 1.0 add immutable snapshots (`manifest.json` `format_version: 1`,
  `state.bin` `SSVMST01` v1 with TLV section `schema_version: 1`). Since `#74`, `build_id` is kept
  as provenance while exact-build matching defaults off (`require_exact_build_id = false`), so
  snapshots and `"Suspended"` Macs restore across compatible builds/updates as long as wire
  versions, ROM digest/version, profile, machine form factor, CPU PVR, RAM layout, network mode,
  and disk SHA-256 digests match (fail-closed on mismatch).
- **Library and bundle formats:** `vms.json` uses `schema: 2` (one-way upgrade from legacy bare
  arrays, preserving originals in `.manifest-originals/`), native NVRAM uses `NSNVRAM1` v1,
  full-state archive/restore uses `NSFSAR01`/`NSFSRS01` v1, Software Update receipts use
  `schema: 2` (reading `1` and `2`), Guest Tools uses `sheepstation-guest-tools/1`, and
  `.sheepstation` Mac pointer documents use `sheepstation-mac-pointer/1`. See
  [`PERSISTENT-FORMATS.md`](dev/PERSISTENT-FORMATS.md).

## Opening the app the first time

`v1.0.0-rc.1` isn't signed with an Apple Developer ID or notarised by Apple yet
([#2548](https://github.com/khawkins98/NewSheep/issues/2548)), so the first time you open a
downloaded copy, macOS shows **"SheepStation.app" Not Opened** with only **Done** and **Move to
Trash**. That is expected for an unsigned app. To open it anyway:

1. Click **Done** (not Move to Trash).
2. Open **System Settings → Privacy & Security** and scroll down to the security section. You'll
   see a message that "SheepStation.app" was blocked. Click **Open Anyway**.
3. Confirm with **Open Anyway** again if asked, and enter your password or use Touch ID.

macOS remembers this, so later launches open normally. On macOS 15 and later, the old
Control-click → **Open** shortcut no longer works; use the steps above.

**Prefer Terminal?** After moving the app to Applications, this removes the download quarantine
from the whole app in one step:

```sh
xattr -dr com.apple.quarantine /Applications/SheepStation.app
```

Only do either for a copy downloaded from the
[release page](https://github.com/khawkins98/sheepstation/releases/tag/v1.0.0-rc.1), whose
SHA-256 you can compare with `shasum -a 256 SheepStation-v1.0.0-rc.1-macos-arm64.zip`. More detail:
[Opening a downloaded release app](../SheepStation/README.md#opening-a-downloaded-release-app-gatekeeper).

## Known issues

| What you see | What to do | Tracking |
|---|---|---|
| The Mac OS installer stops partway through copying with **"Problems were encountered reading the source file"** (about 3 in 100 test installs). | Quit the installer and run **Install** again. | [#2524](https://github.com/khawkins98/NewSheep/issues/2524) |
| **Startup takes longer after a Force Stop or crash**, because Mac OS checks the disk. In testing this took 56–133 seconds to reach the Finder. | Let the disk check finish. | [#2649](https://github.com/khawkins98/NewSheep/issues/2649) |
| **Some QuickTime movies play without sound**: those with compressed audio, such as Apple's "Sample Movie". | Uncompressed QuickTime sound and Panic Audion AIFF/MP3 playback work. A fix is planned after rc.1. | [#3630](https://github.com/khawkins98/NewSheep/issues/3630) |
| **Pausing a playing QuickTime sound lets up to about half a second more play** (in `rc.1`). | Fixed on `main` after `rc.1` ([#89](https://github.com/khawkins98/SheepStation/pull/89) clears the queued native audio stream on Stop/Pause). | [#3630](https://github.com/khawkins98/NewSheep/issues/3630) |
| **Panic Audion 3.0.2 Classic** can crash if you encode an MP3 and then open a file in the same session (an Audion bug; it happens on QEMU too). | Quit and reopen Audion between encoding and opening or playing tracks. | [#3536](https://github.com/khawkins98/NewSheep/issues/3536) |
| **A Mac occasionally quits early in startup** before Mac OS appears (seen twice in launch testing, with no crash report). | Start the Mac again; it started normally on retry. If it keeps happening, make a bug report. | Not yet tracked publicly (see [Details for developers](#details-for-developers)) |
| macOS says the app "could not be verified" the first time you open it. | Follow [Opening the app the first time](#opening-the-app-the-first-time). Developer ID signing and Apple notarisation aren't done yet. | [#2548](https://github.com/khawkins98/NewSheep/issues/2548) |
| With a **Shared Folder** connected (it is off by default), its **Unix** volume does not appear in the Mac in `v1.0.0-rc.1`. | To move files, use a **Work Disk** instead. The next release mounts it again: the newer Shared Folder driver now works alongside the CD drive, and if it cannot start, the Mac falls back to the older driver, which can occasionally make the Finder quit while a Shared Folder is connected. If that happens, restart the Mac and use a Work Disk for important files. The fix is still being tested on real Macs. | [#33](https://github.com/khawkins98/sheepstation/pull/33), [#38](https://github.com/khawkins98/sheepstation/issues/38) |

Other limits:

- **Sound recording and webcam capture** are not implemented in `rc.1` (opt-in `.AppleSoundInput` microphone capture landed on `main` after `rc.1` in [#109](https://github.com/khawkins98/SheepStation/pull/109) and opt-in QuickTime `'vdig'` webcam capture in [#110](https://github.com/khawkins98/SheepStation/pull/110)).
- **Internet (NAT)**, the default, works without extra software but cannot carry AppleTalk or
  accept incoming connections.
- **VDE networking** needs a running switch at the configured endpoint; Homebrew's `vde` package
  provides `vde_switch` if you want to run your own ([networking FAQ](FAQ.md#does-networking-work)).
- **Display.** The ATI Rage 128 Pro's **Follow Window Size** (**Mac Settings → Display**) uses the
  modes Mac OS's ATI driver offers. For custom startup sizes or the broader mode list, choose
  **Standard Display** (Default Display). The experimental **ATI Radeon R100** option is 2D only
  and fixed at 640×480 ([details](../SheepStation/README.md#graphics-adapters-and-input)).

### Reported, not yet tested

Observations from launch testing and known coverage boundaries that remain unverified or untested across setups:

- **Intermittent early-startup `SIGTRAP` (exit `133`):** Observed twice in launch testing with no matching crash report (retrying reached Finder).
- **Pasted Save filename ignored once:** Reported once (the file saved under a content-derived name); cause unresolved.
- **RPC ACK send/flush errors:** Currently ignored by the dispatcher; failure behaviour on send error is unmeasured.
- **Clean-Mac `v1.0.0-rc.1 → 1.0` upgrade & quarantined download path:** Formal clean-second-Mac verification of the upgrade and browser-quarantined first-open rows (`U1`, `C1`, `C2`, `Q1`, `S1`, `G1` in [`RELEASE-CLEAN-MAC-TEST.md`](dev/RELEASE-CLEAN-MAC-TEST.md)) remains pending.
- **Non-universal Mac OS 9 installers:** Translated and machine-specific Mac OS 9 installers are untested for the "Updating Apple hard disk drivers" 10-second pause patch (US 9.0.4/9.1/9.2.1 match by code inspection only).
- **VDE, AppleTalk, 3D titles & older Mac OS pairings:** VDE bridged networking, AppleTalk bridging, Rage 128 Pro 3D rendering across games, and softly deprecated pairings (`7.5–9.0.4`, `9.2.1`, non-`v02.28` ROMs) are best-effort and unverified end-to-end.

## If something breaks

You can turn each new feature off for one Mac in the app. Shut the Mac down first, and please tell
us if you needed to.

| To change or turn off | In the app |
|---|---|
| Virtual Memory | **Mac Settings → Mac Memory**, choose **Off** (or **On** / **Follow Mac OS**) |
| Networking (the Ethernet card) | **Mac Settings → Networking**, choose **None** |
| ATI graphics (Follow Window Size or the ATI adapter) | **Mac Settings → Display**: turn **Follow Window Size** off, or choose **Default Display** (**Standard Display**) |
| Secure websites (SheepSSL) | **Mac Settings → Networking**, set **SheepSSL** to **Off** |
| Simplified secure pages (next release, [#47](https://github.com/khawkins98/SheepStation/issues/47)) | **Mac Settings → Networking**, set **Simplify modern web pages** to **Off** |
| Disk DMA transfers | **Mac Settings → Advanced → Storage bus**, choose **PIO: Compatibility** |
| Remembered PRAM settings | **Mac Settings → PRAM**, set **Remember PRAM settings** to **Off** |

## Reporting a problem

Choose **Help → Create Bug Report…** in the app (or **Create Bug Report** in a Mac's **Actions**
menu). It collects screenshots and logs into a zip file. Open an issue at
[SheepStation issues on GitHub](https://github.com/khawkins98/sheepstation/issues), attach the zip,
and say which Mac and macOS version you used and what you were doing when it went wrong. Before
attaching it, open the zip and check it for anything personal: SheepStation masks common personal
details, but not everything ([what it collects](../SheepShaver/docs/USER-HANDBOOK.md#bug-reports-and-personal-information)).
More answers are in the [FAQ](FAQ.md).

## Details for developers

**rc.1 build.** Built from the `v1.0.0-rc.1` tag; the zip's sha256 is on the GitHub release. Ad hoc
signed; Developer ID signing and notarisation are deferred
([#2548](https://github.com/khawkins98/NewSheep/issues/2548)). Packaging pins
`MACOSX_DEPLOYMENT_TARGET=26.2` and rejects any bundled Mach-O with a newer `minos`
([details](../SheepStation/DEVELOPMENT.md#packaging-licences-and-limits)).

**Unresolved observations from launch testing (7–8 December 2026).** None has a public issue yet;
evidence is in the [overnight report](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-OVERNIGHT-STRESS-2026-12-07.md) and
[follow-up](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md).

- **Intermittent exit 133 (SIGTRAP) early in startup**, with no matching crash report; a retry
  reached Finder. Cause unknown. Launch with the retain-to option so a recurrence keeps its logs; a
  separately scoped debugger-controlled spawn can capture the first signal.
- **Shared Folder in rc.1:** the app opted eligible Macs into the single-owner Shared Folder
  driver, which needs unit 62; on an installed 9.2.2 Mac with its CD drive attached, `.AppleCD`
  already holds that unit, the install refuses and `Unix` never mounts. #33 turns the default off.
  The classic free-slot path mounts and passes the golden round trip, but it brings back the
  intermittent Finder quit that single-owner was built to remove (seen in the earlier
  switch-off control). #38 moves the single owner to a free unit (never unit 62), labels
  `Unix` with that unit, falls back to the classic path when it cannot install, and turns
  the app default back on. Offline fixtures cover it; live golden verification with the CD
  drive attached, and the Finder-quit comparison, are pending
  ([SHARED-FOLDER-SINGLE-OWNER](dev/SHARED-FOLDER-SINGLE-OWNER.md)).
- **Window title** may name a background app briefly instead of the foreground one.
- **A pasted Save filename** was ignored once (the file was saved under a content-derived name);
  cause unresolved.
- **The RPC dispatcher ignores ACK send/flush errors** (predates the launch work); behaviour on send
  failure is unmeasured.

**Switches for source builds.** Each turns off one change at a time; note where each must be set.

| To turn off | Setting | Where to set it |
|---|---|---|
| Guest Virtual Memory | `NS_M18_GUEST_VM_OFF=1` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_M18_GUEST_VM_OFF=1` |
| Ethernet card on 9.2.2 | `NS_NW_GMAC=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_NW_GMAC=0` |
| ATI picture following the Mac's resolution | `NS_ATI_HOST_FOLLOW_GUEST=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_ATI_HOST_FOLLOW_GUEST=0` |
| ATI 2D drawing at more resolutions and depths | `NS_ATI_2D_GENERAL=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_ATI_2D_GENERAL=0` |
| Pre-formatted Fresh Install disk (creates a blank disk instead) | `NS_PREFORMAT_SYSTEM_DISK=0` | In the environment that **creates** the disk: the environment the app runs in, or `sheep media create --preformat-from`. It has no effect on `sheep boot`. |

### From the alphas

**alpha.3 build (2026-12-02, private).** Built from `61342f4b2a5c556062fe3dfc38a5bd41580a8c47`;
`SiliconSheep-v0.1.0-alpha.3-macos-arm64.zip`, sha256
`b202c29dccda66c8421bfe89741386c86d95a3520774c199dee4204ecdf72932`; `tools/gates.sh golden` PASS
`6/6` stages in `10.1 min`. Ad hoc signed; Developer ID signing and notarisation deferred
([#2548](https://github.com/khawkins98/NewSheep/issues/2548)). The bundle carries Python
`3.13.16`, `unar` `v1.10.7`, `native-hfsplus.py` and `GPL-2.0-or-later` / dependency licence
notices (updated `COPYRIGHT`), with zero `/opt/homebrew` or `/usr/local` runtime dependencies and
no need for Homebrew `hfsutils` or system `unar` (`#3534`, `#3565`, `#3660`). macOS minimum:
`LSMinimumSystemVersion = 26.2`, all 12 bundled Mach-O binaries/dylibs `minos <= 26.2`.

**Issue references for the alpha.3 changes.**

- Virtual Memory: `#3451` (default since 2026-11-28 on `main`), `#2871`, PR `#3381`; legacy Routed
  Memory retired in `#3501`/`#3509`/`#3510`. **Off** sets `NS_M18_GUEST_VM_OFF=1` and declines guest
  Virtual Memory requests cleanly (hybrid policy).
- Same-process Restart: `#3360`, `#3505`, `#3507`; PRAM kept `#3411`, Startup Disk kept `#3414`;
  OldWorld / New Classic stop on Restart `#3547`.
- Mac Settings window: `#3589`. Follow Window Size: `#3050`, `#2826`; derived RAM `#3080`.
- Software Update offer and stalled Shut Down help: `#3013` (`47781ef04`, `d0053df8f`).
- Streaming audio: `#3598`, `#3627`, `#3573`, `#3639`. Sound Manager buffer completion streaming
  (`completionRtn`/`moreRtn`) plays uncompressed PCM with VM on or off. Verified in Panic Audion
  3.0.2 Classic (AIFF and MP3 encode/playback across the G4 NEON JIT, the G4 interpreter oracle
  `NS_JIT_SKIP_OPC=4`, and `NS_CPU_MODEL=g3` scalar in `#3639`/`#3638`: bit-identical MP3 and
  decoded WAV; SoundJam/iTunes remains open in `#3536`) and uncompressed QuickTime `'raw '` PCM
  (`spFdRes.mov`); uncompressed `'raw '` / `'twos'` QuickTime PCM works.
- Known audio limits (`#3630`): compressed QuickTime `'QDM2'` audio (`Sample Movie`) emits `0` PCM
  frames (`nift -20489` sits above Apple Mixer); `StopSource(262)` pause drain on live streaming
  PCM bleeds `0.38–0.49 s` (`16,600–21,709` frames measured on `spFdRes.mov`). Option 1 was gated
  off in `#3630`; the post-`alpha.3` fix path is Option 2 (`dev_awacs` + DBDMA). `SoundInput`
  recording is not implemented.
- AltiVec and scalar FP: `#3239`, `#3129`, `#3625`. AltiVec (`altivec true`, lazy `MSR[VEC]`
  switching, NEON JIT) on by default with 18 additional NEON forms (`106/172` native/pinned/hint
  routes; `-96.16%` Photoshop fallbacks, with an honest `+1.00%` NULL wall-clock Photoshop delta;
  live `1221.6 MegaFlops` on AltiVec Fractal Carbon 1.3 in `#3625`), plus 24 scalar PPC FP fixes
  (`#3129`).
- Installer driver-update pause: `#3245`, `#3254` (present in `alpha.3`, not in the 2026-11-01
  `alpha.2` zip).
- JIT and disk optimisations (`#3242`, `#3174`, `#3492`, `#3493`), each measured individually:
  multi-sector ATA I/O batching (`#3437`: `-5.59%`), JIT dispatch/MSR trims (`#3480`: `~11.6%`
  cumulative through `#3480` vs pre-`#3425` on VM-off Copy-Install), clean byte/insn-limit split
  blocks (`#3568`: `-17.354%` VM-on host instructions), exact coalesced icache flush + batched W^X
  (`#3555`: `-5.148%` cycles / `-6.403%` copy cycles), and targeted `lmw`/`stmw`, arena jump-cache,
  GPR pinning, MMIO fast-path and 4 KiB page-index trims.
- Carried forward: persistent native PRAM `#2681`; NAT Ethernet (`Internet (NAT)` + DHCP + HTTP in
  IE 5).

- **alpha.2 (2026-11-01) differences.** The installer can hang at **"Updating Apple hard disk
  drivers"** ([#2626](https://github.com/khawkins98/NewSheep/issues/2626); fixed in `alpha.3` by
  [#3245](https://github.com/khawkins98/NewSheep/issues/3245)). To work around it, reinstall with
  **Options… → Update Apple Hard Disk Drivers** cleared. Virtual Memory was not yet supported: new
  Macs started with **Virtual Memory Off** (under `Configure → Overview → How Mac OS 9.2.2 runs`), and
  Mac OS's own requests for it were declined unless an experimental switch was on
  ([glossary](GLOSSARY.md)). Resizing the window by dragging needed Default Display.

[^spread-boot]: Cold boot to Finder desktop on Apple M5: SheepStation `13.1 / 13.3 / 14.2 s` (3 interleaved runs; `13.9–14.2 s` on `0a5ac363`) vs. QEMU 11.0.2 `30.2–31.0 s` (mean `30.8 s`) and Ptolemy 1.0b6 `26.0–28.5 s` (7 runs, mean `27.5 s`, excluding 3 runs under heavy host load; [`BENCHMARKS.md`](BENCHMARKS.md#ptolemy-10-beta-6-on-the-same-mac-os-922-disk-2026-12-1011)).
[^spread-apps]: Apple M5 run-to-run ranges: CINEBENCH 2003 1-CPU `347–353 CB-CPU` (2-run mean `350.0`, wall `78.83 s`, `a8a2f4ea`); Photoshop 7.0.1 Unsharp Mask `2.12 s` wall (`1.72 s` CPU); iTunes 2.0.4 MP3 encode `3.07–3.20 s` wall (`1.33–1.41 s` CPU); AltiVec Fractal Carbon `1.0 s` (`13,499 MFlops`, paired load spread `6,302.8–7,535.4 MFlops`; [`BENCHMARKS.md`](BENCHMARKS.md)).
[^spread-vm]: Guest Virtual Memory adds ~`11%` host CPU instructions ([ARCHITECTURE.md](ARCHITECTURE.md#system-architecture-coherent-memory-default-and-new-classic-experimental) / [BENCHMARKS.md](BENCHMARKS.md)), measured across controlled VM-on vs. VM-off arms on Mac OS 9.2.2 (`v02.28`).
