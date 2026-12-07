# SheepStation

**A classic Mac. With rocket boots.** — Mac OS 9.2.2, at home on Apple silicon.

Ever wished you could run **Mac OS 9.2.2** the fast, lightweight SheepShaver way — without hitting
the MMU wall that kept classic SheepShaver stuck at 9.0.4, or giving up host integration for a
heavy full-machine QEMU setup?

**SheepStation** is a **hard fork** of SheepShaver (Christian Bauer, Gwenolé Beauchesne, via
`kanjitalk755/macemu` and `rcarmo/macemu-jit`), rebuilt for Apple silicon. It keeps SheepShaver's
thin, host-cooperative design and adds the New World memory, ROM, and machine layer Mac OS 9.2.2
needs — wrapped in a native macOS app (**[SheepStation](SheepStation/README.md)**) that brings
sound, ATI graphics, native AltiVec, Virtual Memory, and everyday macOS integration together in one
place. *(Mac OS 9.2.2 and Classic apps still run as PowerPC software; "native" refers to the host
macOS app and translated ARM64 engine.)*

**Website:** [khawkins98.github.io/sheepstation](https://khawkins98.github.io/sheepstation/) ·
**Releases:** [GitHub Releases](https://github.com/khawkins98/sheepstation/releases) (`v1.0.0-rc.1` coming soon)

> **Bring your own media.** SheepStation never includes Apple ROM files or Mac OS software. For the
> supported **Mac OS 9.2.2** path, supply a legally obtained universal Mac OS 9.2.2 installer ISO
> ([installer media guide](docs/INSTALLER-MEDIA.md)) — SheepStation reads the required `v02.28` ROM
> straight from the disc, so no separate ROM file is needed.

*Internal codenames:* `NewSheep` (engine) and `SiliconSheep` (earlier app name) still appear in
`NS_*` variables, `ns-*` tools, and older history — see the
[Glossary](docs/GLOSSARY.md#the-project-and-its-tools).

## What SheepStation does

- **Guided Mac OS 9.2.2 setup — no ROM hunt.** Point the New Mac assistant at your universal
  Mac OS 9.2.2 installer ISO, pick a 2–32 GiB system disk, and install. SheepStation reads the
  matching `v02.28` ROM straight from the disc and keeps multiple named Macs organized in one
  Library.
- **Native SDL3 Console.** Every running Mac opens in its own macOS window (`SheepStation Machine.app`)
  with a compact native toolbar, Command-Tab switching, drag-and-drop media mounting, two-way
  Unicode clipboard sharing, screenshots, and bug-report ZIPs — GPLv2-compatible builds with zero
  bundled OpenSSL.
- **Acts like a real Mac.** Coherent Memory lets Mac OS's own Memory control panel run Virtual
  Memory (128, 256, or 512 MiB RAM; off at 64 MiB), **Special → Restart** resets the Mac in place,
  and PRAM preferences persist across restarts.
- **PowerPC-to-ARM64 JIT + AltiVec.** Translates PowerPC instructions to ARM64 on the fly, with hot
  AltiVec vector ops compiled directly to ARM NEON and interpreter fallback for the rest.
- **ATI graphics & host sound.** Managed 9.2.2 Macs default to ATI Rage 128 Pro with **Follow
  Window Size** (plus experimental 3D and a Standard Display 2D fallback) and streaming PCM audio
  straight through your Mac, startup chime included.
- **Files, classic web, and backups.** Move Classic files with resource forks intact on a **Work
  Disk** (or connect an optional Shared Folder), browse freeware and demos in the **Software
  Library**, go online over default outbound NAT + DHCP with **SheepSSL** HTTPS and **Guest Tools**
  (Netscape 4.77 & IE 5), and snapshot shut-down system disks in **Recovery**.

*Other Classic Mac OS releases (OldWorld 8.6–9.0.4 and other New World pairings) remain available
under Advanced on a best-effort basis ([support policy](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy),
[boot matrix](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#product-boot-support)). Need broad
multi-OS or cycle-accurate Power Mac hardware coverage? Start with
[QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html) ([positioning](docs/POSITIONING.md)).*

**Start here:**
- **Use the Mac app:** [SheepStation app guide](SheepStation/README.md) · [GitHub Releases](https://github.com/khawkins98/sheepstation/releases) · [Release notes & known limits](docs/ALPHA-RELEASE-NOTES.md)
- **Check prerequisites:** [Getting Started](docs/GETTING-STARTED.md) · [Installer media guide](docs/INSTALLER-MEDIA.md) · [FAQ](docs/FAQ.md) · [User Handbook](SheepShaver/docs/USER-HANDBOOK.md)
- **Explore all docs:** [Documentation map (`docs/README.md`)](docs/README.md) (user guides at `docs/` root; contributor internals under `docs/dev/`)

---

<a id="build"></a>
## Build and run from source

Building and running offline tests require **no Apple ROMs or Mac OS media**. See
[`docs/GETTING-STARTED.md`](docs/GETTING-STARTED.md) for the full toolchain table (Xcode CLT,
Homebrew, Python 3.11+, Node 26/pnpm, and Rust) and tier-by-tier setup.

### SheepStation app

For the desktop app, build the emulator below (`make -C SheepShaver build-ss`), then follow
[`SheepStation/README.md`](SheepStation/README.md) (`pnpm build` for dev, `pnpm build:release` for
a self-contained bundle).

### Standalone SheepShaver

Install the Xcode Command Line Tools (`xcode-select --install`) and Homebrew dependencies from the
repository-root [`Brewfile`](Brewfile), then configure and build from the **repository root**:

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

> Re-run `autogen.sh` and `configure` whenever `configure.ac` or a `Makefile.in` changes (remove
> `SheepShaver/src/Unix/obj` first). For shared `ns-ccache` details, `--media` boot rules, and
> direct `./SheepShaver` vs. slot-diagnostic invocations, see
> [`docs/GETTING-STARTED.md`](docs/GETTING-STARTED.md#1-build-and-offline-tests).

### Check readiness, boot, and test

From `SheepShaver/`:

```sh
make doctor     # check configure state, libs, assets, and available test tiers
make test-jit   # asset-free differential JIT gate (expect score=100)
make boot       # boot the universal 9.2.2 installer read-only (add SHEEP_ARGS="--gui" for a window)
make e2e        # 9.2.2 installer -> Finder -> authentic shutdown (needs iso-922 + GUI session)
```

Preferences, networking, and troubleshooting live in the
[User Handbook](SheepShaver/docs/USER-HANDBOOK.md); CLI launcher recipes and diagnostic tools live
in [`SheepShaver/tools/README.md`](SheepShaver/tools/README.md); test tiers live in
[`docs/TESTING.md`](docs/TESTING.md).

## Important limits

- **Pre-release signing & audio:** Packaged pre-release bundles are ad-hoc signed, not Developer ID
  notarized — macOS Gatekeeper requires a one-time **System Settings → Privacy & Security → Open
  Anyway**. Compressed QuickTime audio (`QDM2`) currently plays silently, and sound recording is not
  yet implemented ([release notes](docs/ALPHA-RELEASE-NOTES.md)).
- **Bounded New World support:** Admitted ROMs and OS/media pairings are explicitly bounded
  ([`docs/newworld-boot/SUPPORTED-ROMS.md`](docs/newworld-boot/SUPPORTED-ROMS.md)); unlisted
  combinations are unverified even if they boot.
- **AltiVec:** Enabled by default (hot vector ops compile to ARM NEON; remaining forms fall back to
  the interpreter), though broad application compatibility remains experimental. Toggle per Mac in
  **Mac Settings → Advanced → Expert Settings** or via `altivec false`
  ([User Handbook](SheepShaver/docs/USER-HANDBOOK.md)).
- **Platform focus:** macOS Apple silicon is the supported desktop platform. The asset-free JIT
  correctness suite also runs on Linux ARM64; for broader Linux/Raspberry Pi lineage, see
  [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit).

## Architecture & scope

SheepStation keeps SheepShaver's thin, host-cooperative design — guest memory, threads, ROM hooks,
and host services work closely with macOS while the JIT translates PowerPC code to ARM64 — and adds
a bounded PowerMac3,1/Core99 machine contract for New World Mac OS 9.2.2 rather than attempting
cycle-accurate motherboard emulation.

Full-machine emulators like QEMU (and frontends like UTM) are a better fit when broad hardware or
multi-OS coverage matters more than a focused 9.2.2 desktop. Read
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for implementation details and
[`docs/POSITIONING.md`](docs/POSITIONING.md) for tradeoffs.

AI tools have been used extensively during development under the same bar as every contribution:
reproducible claims, reviewable code, and test receipts describing what actually ran.

## Contributing

Start with [`CONTRIBUTING.md`](CONTRIBUTING.md) (PR protocol, gates, commit conventions),
[`AGENTS.md`](AGENTS.md) (contributor and coding-agent onboarding),
[`docs/dev/HANDOFF.md`](docs/dev/HANDOFF.md) (live frontier), and
[`docs/dev/HOW-WE-WORK.md`](docs/dev/HOW-WE-WORK.md) (binding measurement rules). On shared hosts,
never kill SheepShaver by process name or share writable disks — use the leased slot protocol in
[`SheepShaver/tools/README-slots.md`](SheepShaver/tools/README-slots.md).

## Lineage, license, and acknowledgments

SheepStation is an independent **hard fork** of SheepShaver, published at
[khawkins98/sheepstation](https://github.com/khawkins98/sheepstation) (developed in the private
archive `khawkins98/NewSheep`). Its lineage runs
`cebix/macemu → kanjitalk755/macemu → rcarmo/macemu-jit → SheepStation`; see
[`docs/UPSTREAM-LINEAGE-SYNC.md`](docs/UPSTREAM-LINEAGE-SYNC.md#lineage) for the full fork and
backport record.

SheepStation is free software under the **GNU General Public License, version 2 or later**
([`COPYING`](COPYING), [`COPYRIGHT`](COPYRIGHT)). The optional SheepSSL HTTPS bridge
(`--with-sheepssl`, enabled in release builds) statically links GnuTLS and libtasn1
(LGPL-2.1-or-later) plus GMP and Nettle (GPL-2.0-or-later), keeping release builds GPL-2.0-or-later
with zero OpenSSL; see [`SheepShaver/src/sheepssl/README.md`](SheepShaver/src/sheepssl/README.md).

SheepStation stands on the work of Christian Bauer, Marc Hellwig, the macemu contributors,
Gwenolé Beauchesne (Kheperix), kanjitalk755, Rui Carmo (`macemu-jit`), and published Classic Mac
researchers including QEMU, DingusPPC, Dolphin, Elliot Nunn (NanoKernel/OldKern/tbxi), dadanobel's
Ptolemy (evaluated on experimental branches, not on `main`), Apple system-software documentation,
and IEEE 1275 Open Firmware. Exact roles and source boundaries are cataloged in
[`docs/newworld-boot/glossary-and-sources.md`](docs/newworld-boot/glossary-and-sources.md).
