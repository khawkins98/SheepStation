# SheepStation

[![Latest release](https://img.shields.io/github/v/release/khawkins98/sheepstation?include_prereleases&sort=semver&label=release)](https://github.com/khawkins98/sheepstation/releases)
[![Platform: Apple silicon](https://img.shields.io/badge/platform-Apple%20silicon-555)](#requirements)
[![Guest: Mac OS 9.2.2](https://img.shields.io/badge/guest-Mac%20OS%209.2.2-6a5acd)](docs/newworld-boot/SUPPORTED-ROMS.md)
[![License: GPL-2.0-or-later](https://img.shields.io/badge/license-GPL--2.0--or--later-blue)](COPYING)
[![Website](https://img.shields.io/badge/website-SheepStation-orange)](https://khawkins98.github.io/SheepStation/)

**A classic Mac. With rocket boots.** Mac OS 9.2.2, at home on Apple silicon.

SheepStation is a hard fork of [SheepShaver](https://github.com/cebix/macemu) that runs Mac OS
9.2.2 in a native macOS app. Classic SheepShaver stopped at Mac OS 9.0.4; SheepStation keeps its
lightweight, host-integrated design, adds a PowerPC-to-ARM64 JIT, and boots Apple's real New World
startup ROM.

<p align="center">
  <a href="https://media.allaboutken.com/n/blog/20261210-sheepstation-mac-os-9-2-2-apple-silicon-release-candidate/sheepstation-tour.mp4"><img src="https://media.allaboutken.com/n/blog/20261210-sheepstation-mac-os-9-2-2-apple-silicon-release-candidate/sheepstation-tour.gif" alt="A real-time recording of Mac OS 9.2.2 in SheepStation: the Mac OS 9.2 startup screen, the Finder desktop, the Apple menu opening About This Computer with 256 MB of memory and Virtual Memory on, then Adobe Photoshop 7.0 launching, its color settings prompt, the Open dialog, and an image opening in Photoshop. It ends on the SheepStation CD cover." width="640"></a>
  <br>
  <sub>Power-on to Photoshop 7 in real time, about 70 seconds. <a href="https://media.allaboutken.com/n/blog/20261210-sheepstation-mac-os-9-2-2-apple-silicon-release-candidate/sheepstation-tour.mp4">Watch the MP4</a> for full quality and playback controls.</sub>
</p>

> [!IMPORTANT]
> **Bring your own media.** SheepStation ships no Apple ROMs or Mac OS software. Supply a legally
> obtained Mac OS 9.2.2 installer ISO; SheepStation reads the matching ROM from the disc. The
> universal Mac OS 9.2.2 install CD is the gold-standard tested image, though other admitted Mac OS
> 9.2 ROM variants also work (see the [installer media guide](docs/INSTALLER-MEDIA.md)).

## Features

- **Guided setup.** Point the New Mac assistant at your 9.2.2 installer and pick a disk size; no
  separate ROM hunt.
- **Native macOS windows.** Each Mac runs in its own window with Command-Tab, drag-and-drop
  media, shared clipboard and screenshots.
- **Behaves like a real Mac.** Virtual Memory from the Memory control panel, in-place Restart, and
  PRAM settings that persist.
- **PowerPC-to-ARM64 JIT.** AltiVec vector code compiles to ARM NEON where it can.
- **Graphics and sound.** ATI Rage 128 Pro graphics that follow the window size (3D is
  experimental and varies by title), and Mac sound through your Mac, startup chime included.
- **Files and the web.** A Work Disk that keeps resource forks, a Software Library, and
  experimental HTTPS browsing in Netscape and IE through SheepSSL.

[See all features →](https://khawkins98.github.io/SheepStation/product.html)

## Performance

Measured head-to-head on Apple silicon (Apple M5, macOS) running the same Mac OS 9.2.2 workloads
(256 MB RAM, G4, Virtual Memory on) against QEMU 11.0.2 (`mac99`, G4; the same emulator engine used
under UTM):

| Workload (Mac OS 9.2.2) | SheepStation | QEMU 11.0.2 (UTM class) | Relative speed |
|---|---:|---:|---:|
| **AltiVec Fractal Carbon 1.3** (G4 vector) | **2.2 s** (`6,090 MFlops`) | 34.8 s (`388 MFlops`) | **~15.8× faster** |
| **CINEBENCH 2003 3D render** (1 CPU) | **148.0 s** (`184 CB-CPU`) | 478.8 s (`56 CB-CPU`) | **~3.2× faster** |
| **iTunes 2.0.4 MP3 encode** (30 s AIFF → 160 kbps) | **3.7–4.4 s** | 11.3–11.7 s | **~2.7× faster** |
| **Finder `System Folder` duplicate** (1,855 items) | **8.6 s** | 18.7 s | **~2.2× faster** |
| **Mac OS 9.2.2 cold startup** (Launch → Finder) | **14.2–14.5 s** | 30.2–31.0 s | **~2.15× faster** |
| **Photoshop 7.0.1 Unsharp Mask** (4096×4096 TIFF) | **2.52 s** | 5.03 s | **2.00× faster** |
| **iMovie 2.0.1 H.263 export** (5 s DV → CD-ROM) | **3.1–3.7 s** | 6.2–6.6 s | **~1.7–2.0× faster** |

For period context, single-CPU CINEBENCH 2003 (`184 CB-CPU`) and AltiVec Fractal Carbon
(`6,090 MFlops`) outpace every real single-CPU Power Mac G4 ever shipped (`120 CB-CPU` 1-CPU /
`220–224 CB-CPU` dual-CPU on a Dual 1.25 GHz Power Mac G4 MDD; `1,500 MFlops` on a G4/450), and
cold startup (`14.3 s` on the 2 GB clean disk, `12.7 s` on the Photoshop disk) is ~3× faster than a
real Dual 1.0 GHz MDD G4 (`43–47 s`). On classic Mac suites, SheepStation leads all four 800×600
MacBench 5.0 tests: Processor (`8,345–8,371` vs. `5,364`, `1.56×`), Graphics (`23,846–24,114` vs.
`15,582`, `1.54×`), Disk (`20,893–21,343` vs. `8,909`, `2.37×`), and CD-ROM (`56,664–60,730` vs.
`20,005`, `2.93×`), finishing the full 4-test suite ~2.0× faster (`103.1 s` vs. `203.6 s`) at 2.7×
less host CPU (`66.1 s` vs. `178.0 s`). On Speedometer 4.02, SheepStation leads FPU (~5.5×), Math
(~4.0×), and Benchmark Mix (~2.0×), reaches near-parity on 16-bit QuickDraw color blits (`175.6`
vs. `176.3`, within `0.4%`), while QEMU 11.0.2 still leads the short CPU micro-loop (`199.6` vs.
`170.8`, ~1.17×) and 8-bit QuickDraw color blits (`95.0` vs. `81.7`, ~1.16×).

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

## Install

Download **`v1.0.0-rc.1`**, the first public release candidate, from
[GitHub Releases](https://github.com/khawkins98/sheepstation/releases) and follow the
[setup guide](https://khawkins98.github.io/SheepStation/setup.html). What's in it and what to
watch for: [release notes](docs/RELEASE-NOTES.md). You can also [build from source](#build).

<a id="requirements"></a>
**Requirements:** an Apple silicon Mac running **macOS Tahoe 26.2 or later**. The release
candidate is not notarized yet, so the first launch needs **System Settings → Privacy & Security → Open
Anyway**. Known issues are in the [release notes](docs/RELEASE-NOTES.md#known-issues).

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

Thanks to Christian Bauer, Gwenolé Beauchesne, Marc Hellwig and the macemu contributors,
kanjitalk755, Rui Carmo, and the Classic Mac researchers whose work made this possible, including
QEMU, DingusPPC, Dolphin and Elliot Nunn. Full credits are in [`COPYRIGHT`](COPYRIGHT), on the
[credits page](https://khawkins98.github.io/SheepStation/credits.html), and in
[sources](docs/newworld-boot/glossary-and-sources.md). The project story is in the
[August 2026 blog post](https://www.allaboutken.com/posts/20260810-newsheep-sheepshaver-mac-os-9-2-apple-silicon-jit/)
and the [December 2026 release post](https://www.allaboutken.com/posts/20261210-sheepstation-mac-os-9-2-2-apple-silicon-release-candidate/).

## License and trademarks

SheepStation is free software under the **GNU General Public License, version 2 or later**
([`COPYING`](COPYING)): you are free to use, study, modify, fork and redistribute it under those
terms. Bundled third-party components and their licenses are summarised in the
[bundled component licence closure](SheepStation/DEVELOPMENT.md#bundled-component-licence-closure-3740),
and release apps carry the full list. The SheepSSL HTTPS bridge statically links GnuTLS and
libtasn1 (LGPL-2.1-or-later) and GMP and Nettle (GPL-2.0-or-later), so the engine stays
GPL-2.0-or-later with no OpenSSL
([SheepSSL README](SheepShaver/src/sheepssl/README.md)).

"SheepStation" and the SheepStation logo are trademarks of Ken Hawkins. The GPL covers the code,
not the name: if you distribute a modified version, please give it a different name so it isn't
mistaken for official SheepStation releases. This is a trademark request, not an additional
condition on the GPL.

SheepStation is an independent project. It is not affiliated with or endorsed by Apple Inc. or
the original SheepShaver authors and maintainers. Mac OS and Macintosh are trademarks of Apple Inc.
