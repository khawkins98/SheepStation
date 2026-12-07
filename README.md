# SheepStation

**A classic Mac. With rocket boots.** — Mac OS 9.2.2, at home on Apple silicon.

SheepStation is a **hard fork** of SheepShaver (Christian Bauer, Gwenolé Beauchesne), via
`kanjitalk755/macemu` and `rcarmo/macemu-jit`. It pairs a PowerPC-to-ARM64 JIT and thin New World
machine layer with a native macOS app (**[SheepStation](SheepStation/README.md)**) so you can
install, configure, and run **Mac OS 9.2.2** on Apple silicon Macs without editing prefs files by
hand. *(Mac OS 9.2.2 and Classic apps still run as PowerPC software; "native" refers to the host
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

## What runs on Apple silicon

| Area | Status |
|---|---|
| **Mac OS 9.2.2 (`v02.28`, supported)** | Universal 9.2.2 installer and ATA disks at **128, 256, and 512 MiB** RAM; guest-controlled Virtual Memory (off at 64 MiB); in-place **Special → Restart** and persistent PRAM; ATI Rage 128 Pro (with Follow Window Size and experimental 3D) and Standard Display; streaming PCM audio, outbound NAT + DHCP, SheepSSL HTTPS, and default-on AltiVec (hot ops compiled to ARM NEON). See the [boot support matrix](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#product-boot-support). |
| **SheepStation macOS app** | Guided 9.2.2 setup, Mac List library, **Native SDL3 Console** (`SheepStation Machine.app`, with two-way Unicode clipboard, drag-and-drop media, screenshots, and bug-report ZIPs), Software Library, Work Disks, Shared Folders, Guest Tools, and Recovery backups. GPLv2-compatible builds with zero bundled OpenSSL ([app guide](SheepStation/README.md)). |
| **Other Classic Mac OS (best effort)** | Softly deprecated without scheduled removal: OldWorld 8.6–9.0.4 (supplied ROM) and other New World pairings remain available under Advanced ([support policy](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy)). If you need full-machine hardware coverage rather than a thin 9.2.2 target, start with [QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html) ([positioning](docs/POSITIONING.md)). |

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
