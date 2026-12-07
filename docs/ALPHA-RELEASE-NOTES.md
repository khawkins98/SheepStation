# SheepStation public alpha: release notes and known issues

> **Status:** Active · **Created:** 2026-10-22 · **Owner:** the maintainer publishes each release; each known issue below links its own tracking issue
> **Why this doc exists:** one plain-language page for someone downloading the alpha: what it
> supports, how to open it, and what can still go wrong and what to do about it.
> **Retire or rewrite when:** the next release replaces the alpha. Each known issue links its
> tracking issue; when that issue closes, remove its entry here in the same PR.

> **Latest private pre-release (`2026-12-02`): `v0.1.0-alpha.3`** (replacing `v0.1.0-alpha.2`; built from `61342f4b2a5c556062fe3dfc38a5bd41580a8c47`, ad-hoc signed [`#2548`](https://github.com/khawkins98/NewSheep/issues/2548)). The download is `SiliconSheep.app` in a zip; it contains no Apple ROMs or Mac OS media.
> - Alphas up to and including `alpha.3` shipped under the app's earlier name, **SiliconSheep**, so
>   the download, the Gatekeeper prompt and the app's menus say SiliconSheep. The next release is
>   named SheepStation ([what the names mean](GLOSSARY.md#the-project-and-its-tools)).
> - This page is the self-contained public record of the alphas: the `alpha.3` download name and
>   sha256 are under [What's new](#whats-new-in-v010-alpha3). The full release bodies given to
>   invited testers are kept privately (`docs/release-drafts/`, not exported).

Alpha.1 showed that Mac OS 9.2.2 could be installed and reach the Finder in one app, and Alpha.2 added persistent PRAM, NAT networking, pre-formatted disks, and sleep/ATI stability. **Alpha.3** (`v0.1.0-alpha.3`, `61342f4b2a5c556062fe3dfc38a5bd41580a8c47`) brings **Virtual Memory following Mac OS by default**, in-place **Special → Restart** in the same window, a standalone **Mac Settings** window, streaming audio in **Panic Audion**, more native AltiVec to NEON translation, and the installer driver-update stall fix. Rare installer read failures (`#2524`), compressed QuickTime audio and live PCM pause drain limits (`#3630`), and ad-hoc signing (`#2548`) remain open; see [Known issues](#known-issues) below.

This is an **alpha**. It is for people who are comfortable with a few rough edges and willing to
report what they find. Keep backups of any Mac disk you care about.

## What is supported

- **Mac OS 9.2.2, from the universal installer CD.** You supply a disc image of the universal
  Mac OS 9.2.2 install CD. You do not need a separate ROM file: the app reads the Mac OS ROM
  from the installer and checks it before creating anything. Which image is accepted, and where
  people usually find one, is on [INSTALLER-MEDIA.md](INSTALLER-MEDIA.md). SheepStation never ships
  Apple ROMs or Mac OS media.
- **Apple silicon Macs only, macOS 26.2 or later.** There is no Intel or universal build.
  The macOS version comes from the newest program bundled inside the app (verified 2026-12-02 on the `alpha.3` release bundle: `LSMinimumSystemVersion = 26.2`, all 12 bundled Mach-O binaries/dylibs `minos <= 26.2`,
  [details](../SheepStation/README.md#release-app-with-a-built-in-engine)).
- **Self-contained `SiliconSheep.app`.** `SiliconSheep.app` bundles its emulator engine,
  runtime libraries, Python `3.13.16` environment, `unar` (`v1.10.7`), and `GPL-2.0-or-later` /
  dependency license notices (`#3534`, `#3565`, `#3660`), with zero `/opt/homebrew` or `/usr/local`
  runtime dependencies, so supported Mac OS 9.2.2, Work Disk, and Exchange Disk flows work without
  Homebrew or a source checkout. Optional **VDE Bridge** networking needs a running VDE switch.

Older Classic Mac OS releases (System 7.5 to Mac OS 9.0.4) are still in the app under
**Advanced**, but they are less tested and best effort
([support policy](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy)).

## What's new in v0.1.0-alpha.3

Built from `61342f4b2a5c556062fe3dfc38a5bd41580a8c47` (`SiliconSheep-v0.1.0-alpha.3-macos-arm64.zip`, sha256 `b202c29dccda66c8421bfe89741386c86d95a3520774c199dee4204ecdf72932`, `tools/gates.sh golden` PASS `6/6` stages in `10.1 min`). Developer ID signing and notarisation remain deferred (`#2548`; `alpha.3` ships ad-hoc signed).

- **Virtual Memory follows Mac OS by default (`#3451`, `#2871`):** Under **Follow Mac OS** in **Mac Settings → Mac Memory**, universal Mac OS 9.2.2 (`v02.28`) at 128, 256, or 512 MiB uses Mac OS's own Memory control panel setting on Coherent Memory (legacy Routed Memory retired in `#3501`/`#3509`/`#3510`). Choose **On** or **Off** per Mac if needed; 64 MiB, experimental New Classic, and older ROMs stay off by default.
- **Same-process Restart (`#3360`, `#3505`, `#3507`):** **Special → Restart** restarts NewWorld Macs cleanly in the same process and Console window while keeping PRAM (`#3411`) and **Startup Disk** selection (`#3414`). OldWorld / New Classic configs stop cleanly on Restart (`#3547`).
- **Independent Mac Settings window & inactive control cleanup (`#3589`):** Per-Mac controls live in their own **Mac Settings** window (`Mac Name`, `Mac Memory`, `Drive 1 · System Disk`, `Drive 2 · Work Disk`, `CD/DVD`, `Shared Folders`, `Networking`, `Sound`, `Display`, `Mouse & Keyboard`, `PRAM`, `Storage & Recovery`, `ROM & Compatibility`, `Advanced`) rather than the Console drawer, with unsupported legacy options hidden on `v02.28` without erasing saved prefs.
- **ATI Rage 128 Pro Ps Follow Window Size (`#3050`, `#2826`) & derived RAM (`#3080`):** **Follow Window Size** adapts resolution as you resize the window (within ATI driver modes), and RAM choices support `64` / `128` / `256` / `512 MiB`.
- **Software Update disable offer & stalled-Shut Down help (`#3013`):** SiliconSheep offers at launch to turn off scheduled weekly Software Update checks on stopped owned 9.2.2 Macs (**Turn Off** / **Not Now** / **Don't Ask Again**, `47781ef04`) and explains a 60-second stalled Shut Down with a confirmed **Force Stop** prompt (`d0053df8f`).
- **Streaming audio output (`#3598`, `#3627`, `#3573`, `#3639`):** Sound Manager buffer completion streaming (`completionRtn`/`moreRtn`) plays uncompressed PCM streams with VM on or off — verified in Panic Audion 3.0.2 Classic (AIFF and MP3 encode/playback across G4 NEON JIT, G4 interpreter oracle `NS_JIT_SKIP_OPC=4`, and `NS_CPU_MODEL=g3` scalar in `#3639`/`#3638`: bit-identical MP3 & decoded WAV; SoundJam/iTunes remains open in `#3536`) and uncompressed QuickTime `'raw '` PCM (`spFdRes.mov`). Compressed QuickTime `'QDM2'` audio (`Sample Movie`) plays silently (`0` PCM frames emitted; `nift -20489` sits above Apple Mixer), and `StopSource(262)` pause drain on live streaming PCM bleeds `0.38–0.49 s` (`16,600–21,709` frames measured on `spFdRes.mov`; Option 1 gated off in `#3630`, post-`alpha.3` fix path committed to Option 2 `dev_awacs` + DBDMA); `SoundInput` recording is not implemented.
- **More native AltiVec & scalar PPC FP fixes (`#3239`, `#3129`, `#3625`):** AltiVec (`altivec true`, lazy `MSR[VEC]` switching, NEON JIT) is on by default with 18 additional NEON forms (`106/172` native/pinned/hint routes; `-96.16%` Photoshop fallbacks, with an honest `+1.00%` NULL wall-clock Photoshop delta; live `1221.6 MegaFlops` verified on AltiVec Fractal Carbon 1.3 in `#3625`) plus 24 scalar PPC FP fixes (`#3129`).
- **Installer driver-update pause fixed (`#3245`, `#3254`):** The universal Mac OS 9.2.2 installer pauses roughly 10 seconds at **"Updating Apple hard disk drivers"** and continues instead of hanging indefinitely (present in `alpha.3`, not in the 2026-11-01 `alpha.2` zip).
- **Bundled `unar`, `native-hfsplus.py`, and `GPL-2.0-or-later` packaging (`#3534`, `#3565`, `#3660`):** Work Disk, Managed Exchange Disk, and Software Library unpacking run without Homebrew `hfsutils` or system `unar`, and `SiliconSheep.app` carries explicit `GPL-2.0-or-later` metadata, updated `COPYRIGHT`, and bundled third-party notices.
- **Individually measured JIT & disk optimizations (`#3242`, `#3174`, `#3492`, `#3493`):** Cumulative multi-sector ATA I/O batching (`#3437`: `-5.59%`), JIT dispatch/MSR trims (`#3480`: `~11.6%` cumulative through `#3480` vs pre-`#3425` on VM-off Copy-Install), clean byte/insn-limit split blocks (`#3568`: `-17.354%` VM-on host instructions), exact coalesced icache flush + batched W^X (`#3555`: `-5.148%` cycles / `-6.403%` copy cycles), and targeted `lmw`/`stmw`, arena jump-cache, GPR pinning, MMIO fast-path, and 4 KiB page-index trims.

**Carried forward from `alpha.1` and `alpha.2`:** persistent native PRAM (`#2681`), NAT Ethernet (`Internet (NAT)` + DHCP + HTTP in IE 5), pre-formatted 2–32 GiB install disks, fast CD startup without the 25-second blinking `?`, sleep wake, ATI 2D drawing fixes across depths, and Power commands. Full details live in [CHANGELOG.md](../CHANGELOG.md).

## Coming next: secure websites (SheepSSL)

Builds on `main` (for the release after `alpha.3`) add **SheepSSL**, which lets Mac OS 9.2.2's
own browsers, Netscape Navigator 4.77 and Internet Explorer 5, open modern `https://` sites by
their normal addresses. Those browsers only speak SSL 3.0, which no current site accepts. SheepSSL
answers them on your computer, connects to the real site with modern encryption, and lets macOS
check the site's certificate; if macOS refuses it, you see a SheepStation page instead and the site
gets no request.

- **Per-Mac setting (on by default):** **Mac Settings → Networking → SheepSSL secure web
  (experimental)** offers **Automatic (default)**, **On**, and **Off** with **Internet (NAT)**
  networking. **Automatic** follows SheepStation's built-in default, which is **on** by default in
  release builds (`#3757`) for new and existing Macs unless **Off** was explicitly saved.
- **One-time certificate install:** While the Mac is running with an empty CD/DVD drive, choose
  **Insert Guest Tools** from the Console's **Optical Drive** menu or **Mac Settings → CD/DVD**,
  open **SheepStation Guest Tools** → **Secure Web Certificate** → **Install Certificate** (for
  Navigator or Internet Explorer; IE5 asks for a certificate password that can be left empty), or
  open `http://10.0.2.2:4430/` (`http://10.0.2.2:4430/sheepssl-ca.crt`) inside the Mac.
- **Compatibility & limits:** Covers secure web pages (port 443) only; the browser's padlock shows
  SheepStation's certificate rather than the site's; bridged HTTPS stylesheets automatically escape
  non-ASCII characters so modern UTF-8 CSS does not trip a Navigator 4.77 crash (`#3774`), though
  many modern pages are still too much for these browsers; hostnames containing underscores (`_`)
  are refused immediately (`bad-host` / `io:bad-host`, no retry, failing closed; `#3775`). Details
  are in the [user handbook](../SheepShaver/docs/USER-HANDBOOK.md#secure-websites-sheepssl).

## If something breaks

If one of the new features causes trouble, you can switch it off for a Mac in the app. Shut the
Mac down first. Tell us if you needed to.

| To change or turn off | In the app |
|---|---|
| Virtual Memory policy (Mac OS 9.2.2) | **Mac Settings → Mac Memory**, choose **Off** (or **On** / **Follow Mac OS**) |
| Networking (the Ethernet card) | **Mac Settings → Networking**, choose **None** |
| ATI graphics (Follow Window Size or full ATI adapter) | **Mac Settings → Display**, toggle **Follow Window Size** off or choose **Default Display** (**Standard Display**) |
| Remember PRAM settings | **Mac Settings → PRAM**, set **Remember PRAM settings** to **Off** |

**For developers building from source.** These switches turn off one change at a time. Each row
says where the setting has to be.

| To turn off | Setting | Where to set it |
|---|---|---|
| Guest Virtual Memory | `NS_M18_GUEST_VM_OFF=1` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_M18_GUEST_VM_OFF=1` |
| Ethernet card on 9.2.2 | `NS_NW_GMAC=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_NW_GMAC=0` |
| ATI picture following the Mac's resolution | `NS_ATI_HOST_FOLLOW_GUEST=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_ATI_HOST_FOLLOW_GUEST=0` |
| ATI 2D drawing at more resolutions and depths | `NS_ATI_2D_GENERAL=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_ATI_2D_GENERAL=0` |
| Pre-formatted Fresh Install disk (creates a blank disk instead) | `NS_PREFORMAT_SYSTEM_DISK=0` | In the environment that **creates** the disk: the environment the app runs in, or `sheep media create --preformat-from`. It has no effect on `sheep boot`. |

## Opening the app the first time

The alpha is signed ad hoc rather than notarised with an Apple Developer ID
([#2548](https://github.com/khawkins98/NewSheep/issues/2548)), so macOS blocks the first
double-click on a downloaded copy with **"SiliconSheep.app" Not Opened**. Follow the one-time
**Open Anyway** steps (or the Terminal `xattr` alternative) in
[Release app with a built-in engine](../SheepStation/README.md#release-app-with-a-built-in-engine).

## Virtual Memory

Builds from current `main` (since 2026-11-28, [#3451](https://github.com/khawkins98/NewSheep/issues/3451))
follow Mac OS's own Memory control panel setting by default on Coherent Memory
([#2871](https://github.com/khawkins98/NewSheep/issues/2871), [#3381](https://github.com/khawkins98/NewSheep/pull/3381)):

- A new Mac starts with **Follow Mac OS (default)** in **Mac Settings → Mac Memory**. At 128,
  256, or 512 MB on universal Mac OS 9.2.2 (`v02.28`), Mac OS starts Virtual Memory if its Memory
  control panel asks for it (a fresh Mac OS 9.2.2 install defaults to on). Virtual Memory uses
  about 11% more host CPU instructions.
- At 64 MB, under experimental New Classic, or on other ROMs, Virtual Memory stays off unless
  explicitly turned on where supported.
- Choosing **Off** in **Mac Settings → Mac Memory** sets `NS_M18_GUEST_VM_OFF=1` and declines
  guest Virtual Memory requests cleanly (hybrid policy).

**In the published 2026-11-01 `v0.1.0-alpha.2` zip:** Virtual Memory was not yet supported, new
Macs started with **Virtual Memory Off** (under `Configure → Overview → How Mac OS 9.2.2 runs`),
and Mac OS's own VM requests were declined through the earlier hybrid policy unless the
experimental switch was enabled. See the [glossary](GLOSSARY.md) for more detail.

## Known issues

| What you see | What to do | Tracking |
|---|---|---|
| The Mac OS installer stops partway through copying with **"Problems were encountered reading the source file"**. This happened in about 3 in 100 test installs. | Quit the installer and run **Install** again. | [#2524](https://github.com/khawkins98/NewSheep/issues/2524) |
| **Startup can take longer after a Force Stop or crash.** Mac OS checks the disk on the next boot. Four boots from the same unclean disk image reached Finder in 56–133 seconds. | Let the disk check finish. | [#2649](https://github.com/khawkins98/NewSheep/issues/2649) |
| **Compressed QuickTime audio (`'QDM2'`, such as `Sample Movie`) plays silently**, and pausing live streaming QuickTime PCM (`spFdRes.mov` `'raw '`) exhibits `0.38–0.49 s` `StopSource(262)` buffer drain bleed. | Uncompressed QuickTime PCM (`'raw '` / `'twos'`) and Panic Audion AIFF/MP3 playback work; Option 1 was gated off in `#3630` and the post-`alpha.3` fix path is Option 2 (`dev_awacs` + DBDMA). | [#3630](https://github.com/khawkins98/NewSheep/issues/3630) |
| **Panic Audion 3.0.2 Classic:** encoding an MP3 and then opening a file in the same session can trigger an upstream `Encoding Progress` window port crash (reproduced on QEMU too). | Quit and relaunch Audion between MP3 encoding and opening/playing tracks. | [#3536](https://github.com/khawkins98/NewSheep/issues/3536) |
| macOS says the app "could not be verified" the first time you open it. | Follow the one-time Gatekeeper steps linked [above](#opening-the-app-the-first-time) ([SheepStation README](../SheepStation/README.md#release-app-with-a-built-in-engine)). Developer ID signing and Apple notarisation aren't done yet. | [#2548](https://github.com/khawkins98/NewSheep/issues/2548) |

If you are still running the published 2026-11-01 `v0.1.0-alpha.2` zip, the `"Updating Apple hard disk drivers"` installer hang (`#2626`, fixed on `main` by `#3245`) can still occur (`Options… → Update Apple Hard Disk Drivers` cleared works around it), and Virtual Memory defaults to Off.

Other limits that are already documented:

- **Sound recording (`SoundInput`)** is not implemented.
- **VDE networking** needs a running switch at the configured endpoint. Homebrew's `vde` package
  provides `vde_switch` if you want to run your own.
  [Networking FAQ](FAQ.md#does-networking-work), [SheepStation README](../SheepStation/README.md#release-app-with-a-built-in-engine)
- **Internet (NAT)** is the default and works without a VDE switch. It cannot carry AppleTalk or
  accept inbound connections. HTTPS sites are untested in `alpha.3`. For SheepSSL on `main`, see
  [Coming next: secure websites (SheepSSL)](#coming-next-secure-websites-sheepssl).
- **ATI Rage 128 Pro** supports **Follow Window Size** (**Mac Settings → Display**) using the valid
  modes supplied by Mac OS's ATI driver (in the `v0.1.0-alpha.2` zip, drag-to-resize required
  Default Display); **Standard Display** (Default Display) is required for custom startup sizes or
  the broader mode list. The experimental **ATI Radeon R100** option is 2D only and fixed at
  640×480 ([details](../SheepStation/README.md)).

## Reporting a problem

Choose **Help → Create Bug Report…** in the app (or **Create Bug Report** in a Mac's
**Actions** menu). It collects screenshots and logs into a zip file. Then open an issue at
[SheepStation issues on GitHub](https://github.com/khawkins98/sheepstation/issues) and attach the zip. Say
which Mac and macOS version you used, and what you were doing when it went wrong. More
questions and answers are in the [FAQ](FAQ.md).
