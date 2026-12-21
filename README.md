# SheepStation

[![App release](https://img.shields.io/github/v/release/khawkins98/SheepStation?include_prereleases&filter=v*&sort=semver&label=release)](https://github.com/khawkins98/SheepStation/releases?q=SheepStation+v1)
[![Platform: Apple silicon](https://img.shields.io/badge/platform-Apple%20silicon-555)](#requirements)
[![Guest: Mac OS 9.2.2](https://img.shields.io/badge/guest-Mac%20OS%209.2.2-6a5acd)](docs/newworld-boot/SUPPORTED-ROMS.md)
[![License: GPL-2.0-or-later](https://img.shields.io/badge/license-GPL--2.0--or--later-blue)](COPYING)
[![Website](https://img.shields.io/badge/website-SheepStation-orange)](https://khawkins98.github.io/SheepStation/)

**Mac OS 9. Better than it ever was.**

SheepStation runs Apple’s Mac OS 9.2.2 on Apple silicon. Open a document in your favorite
classic app, paste in text from macOS, then save it in a folder both Macs share.

SheepStation is a hard fork of [SheepShaver](https://github.com/cebix/macemu). Classic SheepShaver
stopped at Mac OS 9.0.4. SheepStation keeps its lightweight design, adds a PowerPC-to-ARM64 JIT
and boots Apple’s real New World ROM.

| Finder with the optional Dock | Internet Explorer 5 with SheepSSL |
|:---:|:---:|
| ![Finder showing Classic Mac Links above the SheepStation Dock](https://media.allaboutken.com/n/sheepstation/website/gt12-dock.webp?v=rc2) | ![Internet Explorer 5 displaying a simplified Hacker News page over HTTPS](https://media.allaboutken.com/n/sheepstation/website/rc2-live-sheepssl-hn.webp) |

> [!IMPORTANT]
> **Bring your own media.** SheepStation ships no Apple ROMs or Mac OS software. Supply a legally
> obtained Mac OS 9.2.2 installer ISO; SheepStation reads the matching ROM from the disc. The
> universal Mac OS 9.2.2 install CD is the gold-standard tested image, though other admitted Mac OS
> 9.2 ROM variants also work (see the [installer media guide](docs/INSTALLER-MEDIA.md)).

## Install

Choose the newest **SheepStation** app in [GitHub Releases](https://github.com/khawkins98/SheepStation/releases?q=SheepStation+v1).
Download the file ending in `-macos-arm64.zip`, unzip it and move **SheepStation.app** to Applications.
The UnClassic runtime and PDF converter are optional downloads.

<a id="requirements"></a>
**Requirements:** an Apple silicon Mac running **macOS Tahoe 26.2 or later**. The release
candidate is not notarized yet, so the first launch needs **System Settings → Privacy & Security → Open
Anyway**.

Follow the [setup guide](https://khawkins98.github.io/SheepStation/setup.html) to create your
first Mac. See the [app guide](SheepStation/README.md) for everyday use and the
[release notes](docs/RELEASE-NOTES.md) for changes and known issues.

## Features

- **Guided setup.** Point the New Mac assistant at your 9.2.2 installer (including localized
  discs) and pick a 2–32 GiB disk size; no separate ROM hunt.
- **Native macOS windows & Seamless Mode.** Each Mac runs in its own window with Command-Tab,
  drag-and-drop for files/folders/discs, shared clipboard, screenshots, and opt-in **Seamless
  Mode** to float Mac OS 9 windows over macOS.
- **Behaves like a real Mac.** Up to 1 GB RAM (Virtual Memory at 128–768 MB from the Memory control
  panel), in-place Restart, persistent PRAM, whole-machine Snapshots, **Suspend & Close**, and
  **Finder Hibernate**.
- **PowerPC-to-ARM64 JIT.** AltiVec vector code compiles to ARM NEON where it can.
- **Graphics, sound, mic & camera.** **SheepStation Display** is the default for new Macs
  (accelerated 2D QuickDraw, **Follow Window Size**, and optional **Hosted OpenGL Preview** via
  Guest Tools; deprecated **Standard Display** and **ATI Rage 128 Pro** options remain in Display
  settings), with KeyLargo Screamer sound, startup chime, and opt-in macOS microphone and QuickTime
  webcam bridges.
- **Files, printing & Guest Tools 12.** A Work Disk that keeps resource forks, live multi-root
  Shared Folders, one-click PDF & macOS CUPS printing, the curated Software Library, and **Guest
  Tools 12** (**Direct Pointer**, **SheepStation Settings**, **SheepStation Dock**, and more).
- **Classic web & UnClassic.** Experimental HTTPS browsing with simplified HTML 4 pages through
  SheepSSL, plus opt-in **UnClassic** to run modern Debian 13 ARM64 Linux apps (Firefox, Geany,
  GIMP, Flathub) inside Mac OS 9 windows.

<img src="https://media.allaboutken.com/n/sheepstation/website/unclassic-live-gimp.webp?v=rc2" width="400" alt="GIMP 3.2 running through UnClassic with its toolbox, canvas and layers in a Mac OS 9 window">

[See all features →](https://khawkins98.github.io/SheepStation/product.html)

## Performance

December 2026 results from multiple builds on Apple silicon (Apple M5, macOS) running the same Mac OS 9.2.2 workloads
(256 MB RAM, G4, Virtual Memory on) against QEMU 11.0.2 (`mac99`, G4; the same emulator engine used
under UTM):

| Workload (Mac OS 9.2.2) | SheepStation | QEMU 11.0.2 (UTM class) | Relative speed |
|---|---:|---:|---:|
| **AltiVec Fractal Carbon 1.3** (G4 vector) | **1.0 s** (`13,499 MFlops`) | 34.8 s (`388 MFlops`) | **~35× faster** |
| **CINEBENCH 2003 3D render** (1 CPU) | **78.8 s** (`350 CB-CPU`) | 478.8 s (`56 CB-CPU`) | **~6.1× faster** (`6.25×` score) |
| **iTunes 2.0.4 MP3 encode** (30 s AIFF → 160 kbps) | **1.33–1.41 s CPU** (`3.07–3.20 s` wall) | 11.3–11.7 s | **~3.7× faster** |
| **Photoshop 7.0.1 Unsharp Mask** (4096×4096 TIFF) | **2.12 s** (`1.72 s` CPU) | 5.03 s (`5.05 s` CPU) | **2.38× faster** (`2.94×` less CPU) |
| **Finder `System Folder` duplicate** (1,855 items) | **8.6 s** | 18.7 s | **~2.2× faster** |
| **Mac OS 9.2.2 cold startup** (Launch → Finder) | **13.9–14.2 s** | 30.2–31.0 s | **~2.2× faster** |
| **iMovie 2.0.1 H.263 export** (5 s DV → CD-ROM) | **3.1–3.7 s** | 6.2–6.6 s | **~1.7–2.0× faster** |

- **G5-class AltiVec on one core:** Fractal Carbon (`13,499 MFlops`, `40.36B` retired ARM64 instructions in Wave 3) outpaces every real dual-CPU Power Mac G4 and a Dual 2.0 GHz Power Mac G5 (`11,260 MFlops`).
- **G5-class 3D rendering:** The original two-run CINEBENCH 2003 single-CPU test averaged `350 CB-CPU` (`78.8 s`, peak `353`, `6.25×` QEMU), beating a 1-CPU 2.0 GHz Power Mac G5 (`219`) and a Dual 1.25 GHz Power Mac G4 MDD (`224` using both CPUs).
- **Faster real apps & low idle power:** Bit-exact Photoshop 7.0.1 Unsharp Mask (`2.12 s`, `10.89 s` cold launch, `-11.6%` in Wave 3) and iTunes 2.0.4 MP3 encoding (`3.14 s`, `32.91B` insns); quiescent Finder idle drops to `4.0–5.1%` host CPU with `-76.3%` interrupt wakeups (`1,588/s`) and `-97–98%` package-idle wakeups (`65–99/s`).
- **Classic Mac suites:** Leads all four MacBench 5.0 tests (`1.84×` to `3.24×` QEMU: Graphics `32,015` [`2.06×`], Processor `9,494` [`1.84×`], Disk `24,378` [`2.87×`], CD-ROM `63,882` [`3.24×`]) in the December comparison. Speedometer 4.02 results include FPU (`6.42×`), Math (`3.86×`), Mix (`2.94×`, `910.9`), CPU (`234.5` vs. `195.5`, `1.20×`), 16-bit QuickDraw (`228.05` vs. `180.0`, `1.27×`), standalone 8-bit QuickDraw (`100.58` vs. `86.1`, `1.17×`, compared with `93.67` vs. `94.53` in the full suite), and Disk (`4.89` vs. `4.81`, `1.02×`).

**Ptolemy beta 6 vs. 1.0.** In six alternating boots on the same M5, median time to
Finder fell from **28.31 to 26.09 seconds**. In Speedometer 4.02, 8-bit QuickDraw rose
10.7% and FPU fell 5.1%. CINEBENCH was nearly unchanged at 357 vs. 358 CB-CPU. [See the paired results and earlier samples](docs/BENCHMARKS.md#ptolemy-beta-6-and-10-side-by-side).

[Charts & full comparison →](https://khawkins98.github.io/SheepStation/compare.html#performance) · [Methodology & parity receipts (`docs/BENCHMARKS.md`)](docs/BENCHMARKS.md)

## Is SheepStation right for you?

SheepStation is built around **one** target: Mac OS 9.2.2 on Apple silicon, with tight macOS
integration. Older releases (Old World System 7.5 through Mac OS 9.0.4, and other New World
pairings) remain under Advanced on a
[best-effort basis](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy). Only
universal 9.2.2 with its own `v02.28` ROM is supported. New World ROMs must be listed in
[`SUPPORTED-ROMS.md`](docs/newworld-boot/SUPPORTED-ROMS.md) to start, and a listed ROM does not make
every OS and media pairing supported: unlisted combinations are unverified even if they boot.

If you need many guest operating systems or cycle-accurate Power Mac hardware, use
[QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html) instead. The
[comparison page](https://khawkins98.github.io/SheepStation/compare.html) sets the two side by side.
SheepStation runs on macOS only for now (its asset-free JIT tests also run on Linux ARM64); for
Linux and Raspberry Pi, see [`rcarmo/macemu-jit`](https://github.com/rcarmo/macemu-jit).

<a id="build"></a>
<a id="standalone-sheepshaver"></a>
## Build from source

Building and running the offline tests need no Apple ROMs or Mac OS media. Follow
[Getting Started](docs/GETTING-STARTED.md#configure-and-build) for the toolchain and the one-time
`configure` step; after that, the everyday loop from the repository root is:

```sh
make -C SheepShaver doctor           # check build state, assets and runnable test tiers
make -C SheepShaver build            # build the emulator engine
make -C SheepShaver test-jit         # asset-free JIT gate (~3 min); expect a final score=100
```

To build the app itself, see the
[SheepStation developer guide](SheepStation/DEVELOPMENT.md#build-the-engine-and-development-app).

## Documentation

- [Website](https://khawkins98.github.io/SheepStation/): features, setup guide, and
  [how it works](https://khawkins98.github.io/SheepStation/architecture.html)
- [App guide](SheepStation/README.md) and [FAQ](docs/FAQ.md): using the SheepStation app day to day
- [User Handbook](SheepShaver/docs/USER-HANDBOOK.md): settings in depth, networking and SheepSSL,
  PRAM, troubleshooting, and command-line use
- [Architecture](docs/ARCHITECTURE.md), [Benchmarks](docs/BENCHMARKS.md), and [Testing](docs/TESTING.md):
  how the engine works, how fast it runs, and how it is verified
- [Documentation map](docs/README.md): which document covers what

## Contributing

Read [`CONTRIBUTING.md`](CONTRIBUTING.md) for the PR process, test gates and commit conventions,
and [`AGENTS.md`](AGENTS.md) for contributor and coding-agent onboarding.

AI tools have been used extensively during development, held to the same bar as every
contribution: reproducible claims, reviewable code, and test receipts describing what actually ran.

## Lineage and credits

SheepStation descends from [`cebix/macemu`](https://github.com/cebix/macemu) →
[`kanjitalk755/macemu`](https://github.com/kanjitalk755/macemu) →
[`rcarmo/macemu-jit`](https://github.com/rcarmo/macemu-jit). Its internal codename is *NewSheep*
and the app's earlier name was *SiliconSheep*, which is why `NS_*` and `ns-*` names still appear
([glossary](docs/GLOSSARY.md#the-project-and-its-tools)).

Christian Bauer, Gwenolé Beauchesne, Marc Hellwig, kanjitalk755, Rui Carmo and the macemu
contributors built the foundations of SheepStation. [QEMU](https://www.qemu.org/) gave us a
working Mac OS 9 boot to compare against. We learned from how
[DingusPPC](https://github.com/dingusdev/dingusppc) handles device interrupts, how
[Dolphin](https://github.com/dolphin-emu/dolphin) maps PowerPC memory, and how
[Elliot Nunn](https://github.com/elliotnunn/NanoKernel) documented Apple's NanoKernel.

The people who wrote classic Mac software gave us a reason to do this work. Our tests include
applying Unsharp Mask in Adobe Photoshop and encoding audio in Apple's iTunes.
Thanks to the volunteers at [Macintosh Garden](https://macintoshgarden.org/) for preserving
the applications and games you can rediscover through the
[Software Library](https://khawkins98.github.io/SheepStation/software.html#library).

You can find more credits in [`COPYRIGHT`](COPYRIGHT), on the
[credits page](https://khawkins98.github.io/SheepStation/story.html#credits), and in
[sources](docs/newworld-boot/glossary-and-sources.md). The project story is in the
[August 2026 blog post](https://www.allaboutken.com/posts/20260810-newsheep-sheepshaver-mac-os-9-2-apple-silicon-jit/)
and the [December 2026 release post](https://www.allaboutken.com/posts/20261210-sheepstation-mac-os-9-2-2-apple-silicon-release-candidate/).

## License and trademarks

SheepStation is free software under the **GNU General Public License, version 2 or later**
([`COPYING`](COPYING)): you are free to use, study, modify, fork and redistribute it under those
terms. Bundled third-party components and their licenses are summarised in the
[bundled component licence closure](SheepStation/DEVELOPMENT.md#bundled-component-licence-closure),
and release apps carry the full list (also readable offline inside the app via **Help →
Third-Party Acknowledgements…**). The SheepSSL HTTPS bridge statically links GnuTLS and
libtasn1 (LGPL-2.1-or-later) and GMP and Nettle (GPL-2.0-or-later), so the engine stays
GPL-2.0-or-later with no OpenSSL
([SheepSSL README](SheepShaver/src/sheepssl/README.md)).

"SheepStation" and the SheepStation logo are trademarks of Ken Hawkins. The GPL covers the code,
not the name: if you distribute a modified version, please give it a different name so it isn't
mistaken for official SheepStation releases. This is a trademark request, not an additional
condition on the GPL.

SheepStation is an independent project. It is not affiliated with or endorsed by Apple Inc. or
the original SheepShaver authors and maintainers. Mac OS and Macintosh are trademarks of Apple Inc.
