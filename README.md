# SheepStation

**A classic Mac. With rocket boots.** Mac OS 9.2.2, at home on Apple silicon.

Ever wished you could run **Mac OS 9.2.2** the lightweight, host-integrated SheepShaver way,
without hitting the MMU ceiling that kept classic SheepShaver stuck at 9.0.4, or giving up host
integration for a heavy full-machine QEMU setup? Do you want SSL support and better host-guest
integration?

**SheepStation** is a **hard fork** of [SheepShaver](https://github.com/cebix/macemu) (Christian
Bauer, Gwenolé Beauchesne, via [`kanjitalk755/macemu`](https://github.com/kanjitalk755/macemu) and
[`rcarmo/macemu-jit`](https://github.com/rcarmo/macemu-jit)), rebuilt for Apple silicon (and
perhaps Linux later). Classic SheepShaver patched older ROMs over a direct-mapped memory layout;
SheepStation runs authentic New World `v02.28` startup with **Coherent Memory**, a
PowerPC-to-ARM64 JIT with NEON-accelerated AltiVec, and a native macOS app
(**[SheepStation](SheepStation/README.md)**) that brings sound, ATI graphics, Virtual Memory, and
everyday macOS integration into one place.

**Website:** [khawkins98.github.io/SheepStation](https://khawkins98.github.io/SheepStation/)
([Features](https://khawkins98.github.io/SheepStation/product.html) ·
[Setup guide](https://khawkins98.github.io/SheepStation/setup.html) ·
[How it works](https://khawkins98.github.io/SheepStation/architecture.html) ·
[Compare](https://khawkins98.github.io/SheepStation/compare.html) ·
[Download](https://khawkins98.github.io/SheepStation/download.html)) ·
**Releases:** [GitHub Releases](https://github.com/khawkins98/sheepstation/releases) (`v1.0.0-rc.1` coming soon) ·
**Origin story:** [Bringing SheepShaver to Mac OS 9.2 on Apple silicon](https://www.allaboutken.com/posts/20260810-newsheep-sheepshaver-mac-os-9-2-apple-silicon-jit/)
<!-- TODO: Link the upcoming follow-up blog post beside the August 2026 origin post once published. -->

<p align="center">
  <img src="website/assets/console-native-about.webp" alt="Mac OS 9.2.2 About This Computer running inside a native SheepStation macOS window with Virtual Memory enabled" width="640">
</p>

<!-- TODO: Expand this visual showcase once packaged captures and matched measurements are ready:
     - App screenshots / animated GIF: Panic's Audion (MP3 encoding & playback), Photoshop 7.0.1, classic apps in action.
     - Matched cross-emulator benchmark comparison: classic SheepShaver vs. SheepStation vs. QEMU (link to docs/BENCHMARKS.md). -->

> **Bring your own media.** SheepStation never includes Apple ROM files or Mac OS software. For the
> supported **Mac OS 9.2.2** path, supply a legally obtained universal Mac OS 9.2.2 installer ISO
> ([installer media guide](docs/INSTALLER-MEDIA.md) — avoid the 2013 "MacOS9Lives" edition, which
> carries a different ROM). SheepStation reads the required `v02.28` ROM straight from the disc, so
> no separate ROM file is needed.

**Choose your path:**
- **Running Mac OS 9.2.2:** [Website](https://khawkins98.github.io/SheepStation/) · [Setup guide](https://khawkins98.github.io/SheepStation/setup.html) · [App handbook](SheepStation/README.md) · [FAQ](docs/FAQ.md) · [Release notes & known limits](docs/ALPHA-RELEASE-NOTES.md)
- **Building & hacking on the engine:** [Build from source](#build) · [Getting Started by tier](docs/GETTING-STARTED.md) · [Architecture](docs/ARCHITECTURE.md) · [Testing & gates](docs/TESTING.md) · [Documentation map](docs/README.md)
- **Why this project exists:** [Project story](https://khawkins98.github.io/SheepStation/story.html) · [August 2026 development blog post](https://www.allaboutken.com/posts/20260810-newsheep-sheepshaver-mac-os-9-2-apple-silicon-jit/)

## What SheepStation does

- **Guided Mac OS 9.2.2 setup, no ROM hunt.** Point the New Mac assistant at your universal
  Mac OS 9.2.2 installer ISO, pick a 2–32 GB system disk, and install. SheepStation reads the
  matching ROM straight from the disc and keeps multiple named Macs organized in one Library.
- **Every Mac in its own native macOS window.** Running Macs open as standalone macOS windows with
  a compact toolbar, Command-Tab switching, drag-and-drop media mounting, two-way Unicode clipboard
  sharing, screenshots, and bug-report ZIPs — no VNC viewer required.
- **Acts like a real Mac.** Coherent Memory lets Mac OS's own Memory control panel run Virtual
  Memory (128, 256, or 512 MB RAM; off at 64 MB), **Special → Restart** resets the Mac in place,
  and PRAM preferences persist across restarts.
- **PowerPC-to-ARM64 JIT + NEON-accelerated AltiVec.** Translates PowerPC instructions to ARM64 on
  the fly (replacing classic SheepShaver's slow interpreter on Apple silicon), with hot AltiVec
  vector ops compiled directly to ARM NEON and interpreter fallback for the rest.
- **ATI graphics & host sound.** Managed 9.2.2 Macs default to ATI Rage 128 Pro with **Follow
  Window Size** (plus experimental 3D and a Standard Display 2D fallback) and Mac OS sound straight
  through your Mac, startup chime included.
- **Files, classic web, and backups.** Move Classic apps and documents with resource forks intact on
  a **Work Disk** (or connect an optional Shared Folder), browse freeware and demos in the
  **Software Library**, go online over default outbound NAT + DHCP with **SheepSSL** HTTPS and
  **Guest Tools** (Netscape 4.77 & IE 5), and back up shut-down system disks in **Storage &
  Recovery**.

*Other Classic Mac OS releases (Old World 8.6–9.0.4 and other New World pairings) remain available
under Advanced on a best-effort basis ([support policy](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy),
[boot matrix](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#product-boot-support)). Need broad
multi-OS or cycle-accurate Power Mac hardware coverage? Start with
[QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html) ([side-by-side comparison](https://khawkins98.github.io/SheepStation/compare.html),
[positioning](docs/POSITIONING.md)).*

## Architecture & verification

SheepStation preserves SheepShaver's thin, host-cooperative design — guest memory, threads, minimal
ROM hooks, and host services cooperate closely with macOS while the JIT translates PowerPC code to
ARM64 — and supplies a bounded PowerMac3,1/Core99 machine contract for authentic New World
Trampoline/NanoKernel boot rather than cycle-accurate motherboard emulation.

- **Coherent Memory:** Emulator and guest share one view of every page with ROM `v02.28`, enabling
  guest-controlled Virtual Memory (~11% extra host instructions when VM is active) and in-place
  Restart while retiring BasiliskII and ~6,700 LOC of legacy Routed memory code.
- **Mutation-tested instruction audits:** Every instruction suite injects deliberate wrong answers
  to prove the harness catches defects:
  - **AltiVec:** 172 implemented forms mapped (101 ARM NEON, 2 native with pinned fallback, 66
    interpreter, 3 no-op hints); 24,602 comparisons across 10,980 test programs, 21 bugs fixed.
  - **Scalar floating point:** 82 forms across 71,657 comparisons, 24 defects fixed against the
    PowerPC manuals.
  - **Integer:** 1,000/1,000 randomized integer, CR, and XER programs verified against Unicorn.
- **Native SDL3 Console + Tauri app:** The Tauri supervisor manages the Library while each running
  Mac renders in an isolated SDL3/Metal helper (`SheepStation Machine.app`), removing
  `libvncserver` and OpenSSL from the emulator engine.

Read [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md), [`docs/TESTING.md`](docs/TESTING.md), or the
visual walkthrough at [How it works](https://khawkins98.github.io/SheepStation/architecture.html).

---

<a id="build"></a>
## Build and run from source

Building SheepStation and running its offline tests require **no Apple ROMs or Mac OS media**. See
[`docs/GETTING-STARTED.md`](docs/GETTING-STARTED.md) for the full toolchain table (Xcode CLT,
Homebrew, Python 3.11+, Node 26/pnpm, and Rust) and tier-by-tier setup.

<a id="standalone-sheepshaver"></a>
### 1. Build the emulator engine

Install Xcode Command Line Tools (`xcode-select --install`) and Homebrew dependencies from the
repository-root [`Brewfile`](Brewfile), then configure and build the C++ engine (the source tree
still lives under `SheepShaver/` from the upstream fork) from the **repository root**:

```sh
brew bundle --file=Brewfile
cd SheepShaver/src/Unix
NO_CONFIGURE=1 ./autogen.sh
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
  --without-gtk --without-x --without-esd --with-vdeplug \
  CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib \
  CC="$PWD/../../tools/ns-ccache gcc" CXX="$PWD/../../tools/ns-ccache g++"
cd ../..  # now in SheepShaver/
make build
```

> On macOS, `./configure` enables the SheepSSL HTTPS bridge (`--with-sheepssl`) by default
> (reusing or building the pinned static GnuTLS stack under
> `~/Library/Caches/SheepStation/sheepssl-deps/`; pass `--without-sheepssl` to omit it, and see
> [`SheepShaver/src/sheepssl/README.md`](SheepShaver/src/sheepssl/README.md)). Re-run `autogen.sh`
> and `configure` whenever `configure.ac` or a `Makefile.in` changes (remove
> `SheepShaver/src/Unix/obj` first). For `ns-ccache`, `--media`, and direct vs. slot diagnostics,
> see [`docs/GETTING-STARTED.md`](docs/GETTING-STARTED.md#1-build-and-offline-tests).

### 2. Build the SheepStation macOS app

Once the engine is built, follow [`SheepStation/README.md`](SheepStation/README.md) (`pnpm build`
for dev; see [Release app with a built-in engine](SheepStation/README.md#release-app-with-a-built-in-engine)
for self-contained `NS_RELEASE_TAG=... pnpm build:release` packaging).

### 3. Check readiness, boot, and test

From `SheepShaver/`:

```sh
make doctor                       # check configure state, libs, assets, and available test tiers
make test-jit                     # asset-free differential JIT gate (~3 min; wait for final score=100)
make boot SHEEP_ARGS="--gui"      # boot universal 9.2.2 installer in a window (bare `make boot` runs headless/VNC for 240s)
make e2e                          # 9.2.2 installer -> Finder -> shutdown (needs iso-922, clean git tree, Rust+pnpm, GUI session)
```

Preferences, networking, and troubleshooting live in the
[User Handbook](SheepShaver/docs/USER-HANDBOOK.md); CLI launcher recipes and diagnostic tools live
in [`SheepShaver/tools/README.md`](SheepShaver/tools/README.md).

## Platform requirements & known limits

- **Platform:** Apple silicon Macs running **macOS Tahoe 26.2 or later** for packaged pre-release
  bundles (determined by bundled binary `minos`; building from source may work on earlier Apple
  silicon macOS releases). Linux desktop is not yet supported, though the asset-free JIT test suite
  runs on Linux ARM64 (for broader Linux/Raspberry Pi lineage, see
  [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit)).
- **Pre-release signing & audio:** Packaged pre-release bundles are ad-hoc signed, not Apple
  notarized — macOS Gatekeeper requires a one-time **System Settings → Privacy & Security → Open
  Anyway**. Some older compressed QuickTime audio (`QDM2`) currently plays silently, and sound
  recording is not yet implemented ([release notes](docs/ALPHA-RELEASE-NOTES.md)).
- **Bounded New World support:** Only admitted ROMs and OS/media pairings are verified
  ([`docs/newworld-boot/SUPPORTED-ROMS.md`](docs/newworld-boot/SUPPORTED-ROMS.md)); unlisted
  combinations are unverified even if they boot.
- **AltiVec & 3D compatibility:** NEON-accelerated AltiVec is enabled by default, though broad app
  compatibility remains experimental (toggle per Mac in **Mac Settings → Advanced → Expert
  Settings** with **Expert mode** enabled in **SheepStation → Settings…**, or via `altivec false`;
  see [User Handbook](SheepShaver/docs/USER-HANDBOOK.md)). ATI Rage 128 Pro 3D acceleration is
  experimental and varies by title.

## Contributing

Start with [`CONTRIBUTING.md`](CONTRIBUTING.md) (PR protocol, gates, commit conventions),
[`AGENTS.md`](AGENTS.md) (contributor and coding-agent onboarding),
[`docs/dev/HANDOFF.md`](docs/dev/HANDOFF.md) (live frontier), and
[`docs/dev/HOW-WE-WORK.md`](docs/dev/HOW-WE-WORK.md) (binding measurement rules).

AI tools have been used extensively during development under the same bar as every contribution:
reproducible claims, reviewable code, and test receipts describing what actually ran.

## Lineage, license, and acknowledgments

SheepStation is an independent **hard fork** of [SheepShaver](https://github.com/cebix/macemu),
published at [khawkins98/sheepstation](https://github.com/khawkins98/sheepstation) (developed in
the private archive `khawkins98/NewSheep`; internal codenames `NewSheep` and `SiliconSheep` still
appear in `NS_*` variables, `ns-*` tools, and history — see
[Glossary](docs/GLOSSARY.md#the-project-and-its-tools)). Its upstream lineage runs
[`cebix/macemu`](https://github.com/cebix/macemu) →
[`kanjitalk755/macemu`](https://github.com/kanjitalk755/macemu) →
[`rcarmo/macemu-jit`](https://github.com/rcarmo/macemu-jit) → SheepStation; see
[`docs/UPSTREAM-LINEAGE-SYNC.md`](docs/UPSTREAM-LINEAGE-SYNC.md#lineage) for the full fork and
backport record.

SheepStation is free software under the **GNU General Public License, version 2 or later**
([`COPYING`](COPYING), [`COPYRIGHT`](COPYRIGHT)). The optional SheepSSL HTTPS bridge
(`--with-sheepssl`, enabled in release builds) statically links GnuTLS and libtasn1
(LGPL-2.1-or-later) plus GMP and Nettle (GPL-2.0-or-later), keeping the emulator engine
GPL-2.0-or-later with zero OpenSSL; see [`SheepShaver/src/sheepssl/README.md`](SheepShaver/src/sheepssl/README.md)
and [bundled component license closure](SheepStation/README.md#bundled-component-licence-closure-3740).

SheepStation stands on the work of Christian Bauer, Marc Hellwig, the macemu contributors,
Gwenolé Beauchesne (Kheperix), kanjitalk755, Rui Carmo (`macemu-jit`), and published Classic Mac
researchers including QEMU, DingusPPC, Dolphin, Elliot Nunn (NanoKernel/OldKern/tbxi), Apple
system-software documentation, and IEEE 1275 Open Firmware. Exact roles and source boundaries are
cataloged in [`docs/newworld-boot/glossary-and-sources.md`](docs/newworld-boot/glossary-and-sources.md).
