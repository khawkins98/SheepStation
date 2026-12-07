# SheepStation

**Mac OS 9, at home on Apple silicon.**

A descendant of SheepShaver (Christian Bauer, Gwenolé Beauchesne), via kanjitalk755/macemu and
rcarmo/macemu-jit.

SheepStation runs **Mac OS 9.2.2** on Apple Silicon Macs (arm64). The SheepStation engine pairs
SheepShaver's host-cooperative PowerPC-to-ARM64 JIT with thin NewWorld machine emulation, and the
**[SheepStation app](SheepStation/README.md)** is a native macOS app for creating, configuring, and
running Classic Macs without touching configuration files by hand.

NewSheep is the project's internal codename, and SiliconSheep was the app's earlier name, so you
will still meet both in `NS_*` variables, `ns-*` tools, the private archive repository name and older history.
The [Glossary](docs/GLOSSARY.md#the-project-and-its-tools) explains which names keep them.
Current alpha builds are still named SiliconSheep, so their app, menus and Gatekeeper prompt say
SiliconSheep ([alpha notes](docs/ALPHA-RELEASE-NOTES.md)).

("Native" describes the host macOS app and translated execution engine; Mac OS 9.2.2 and Classic
apps still run as PowerPC software.)

SheepStation does **not** include Apple ROM files or Mac OS software — you supply legally obtained
media. For the supported **Mac OS 9.2.2** path, you only need a universal Mac OS 9.2.2 installer
([which installer works and where to find it](docs/INSTALLER-MEDIA.md)); SheepStation reads the
required `v02.28` ROM straight from the boot volume, so no separate ROM file is needed.

## What runs on Apple Silicon

| Area | Current status |
|---|---|
| **Mac OS 9.2.2 (`v02.28`, supported)** | Universal 9.2.2 installer and prepared/installed ATA disks at **128, 256, and 512 MiB** RAM; guest Virtual Memory follows Mac OS's own Memory control panel (64 MiB Macs keep VM off); authentic Restart and Shut Down; ATI Rage 128 Pro and Standard Display modes; shared folders, sound output, NAT networking, and default-on AltiVec (NEON acceleration for hot opcodes). See [Boot support matrix](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#product-boot-support). |
| **SheepStation desktop app** | Guided macOS VM library, 9.2.2 installation assistant, Native SDL3 Console (`SheepStation Machine.app`, with screenshots, logs, and bug-report zip), media, sound, shared folders, SheepSSL secure web, Guest Tools, and backup/restore. Released as GPLv2-compatible builds with zero bundled OpenSSL ([Release notes](docs/ALPHA-RELEASE-NOTES.md), [GitHub Releases](https://github.com/khawkins98/sheepstation/releases), [SheepStation README](SheepStation/README.md)). |
| **Other Classic Mac OS releases (best effort)** | Softly deprecated without scheduled removal: OldWorld 8.6–9.0.4 (supplied ROM) and other NewWorld pairings stay available ([support policy](docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy)). If you need broad full-machine hardware fidelity rather than thin 9.2.2 speed, start with [QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html) ([Positioning](docs/POSITIONING.md)). |

**Newcomer starting points:**
- **Download or build the Mac app:** [SheepStation README](SheepStation/README.md) · [GitHub Releases](https://github.com/khawkins98/sheepstation/releases) · [Alpha release notes & known issues](docs/ALPHA-RELEASE-NOTES.md)
- **Check what you need first:** [Getting Started](docs/GETTING-STARTED.md) · [Installer media guide](docs/INSTALLER-MEDIA.md) · [FAQ](docs/FAQ.md) · [Glossary](docs/GLOSSARY.md)
- **Browse all documentation:** [Documentation map (`docs/README.md`)](docs/README.md) (public guides at `docs/` root; contributor internals under `docs/dev/`)

> **Note on alpha releases:** Packaged SheepStation alphas are currently ad-hoc signed, not
> Developer ID signed or notarised ([#2548](https://github.com/khawkins98/NewSheep/issues/2548)),
> and separate clean-Mac verification remains open ([#2597](https://github.com/khawkins98/NewSheep/issues/2597)).
> Follow the one-time Gatekeeper steps and review known limits (such as silent `'QDM2'` QuickTime
> audio and unimplemented `SoundInput`) in [docs/ALPHA-RELEASE-NOTES.md](docs/ALPHA-RELEASE-NOTES.md).

---

<a id="build"></a>
## Quick start (building and running from source)

[`docs/GETTING-STARTED.md`](docs/GETTING-STARTED.md) lists, tier by tier, exactly what you need:
building and the offline tests need no Apple files, and the supported 9.2.2 path needs only a
universal Mac OS 9.2.2 installer ([which one, and where to find it](docs/INSTALLER-MEDIA.md)).

For the normal SheepStation path, supply universal Mac OS 9.2.2 media: its `v02.28` ROM is read
from the selected boot volume, guest Virtual Memory follows Mac OS's control panel (off at
64 MiB), and an optional manual ROM override remains available. See the
[task guide](SheepStation/README.md#automatic-newworld-rom-selection) for selection and recovery.
Standalone `SheepShaver/tools/sheep boot --optical ISO`, `--system DISK`, or `--media IMAGE` uses
the same admitted identities when `--profile` is omitted (`--rom FILE` selects a validated
override); see [`SheepShaver/tools/README.md`](SheepShaver/tools/README.md) for source roles and
partition limits.

### SheepStation

For the normal desktop experience, start with [`SheepStation/README.md`](SheepStation/README.md).
It covers building the app (`pnpm build` / `pnpm build:release`), creating or importing a VM,
installing Mac OS 9.2.2, configuring media and sound, and using the Native SDL3 Console.

### Standalone SheepShaver

Install the Xcode Command Line Tools (`xcode-select --install`), then the Homebrew dependencies
listed in the repository-root [`Brewfile`](Brewfile):

```sh
brew bundle --file=Brewfile
```

To check without installing, use
`HOMEBREW_NO_AUTO_UPDATE=1 brew bundle check --file=Brewfile --verbose --no-upgrade`
(without `--no-upgrade` it also lists outdated formulae as unsatisfied; without
`HOMEBREW_NO_AUTO_UPDATE=1`, Homebrew may first auto-update and reinstall formulae).
You also need Python 3.11 or newer on `PATH`, which the Brewfile does not install; see the
[toolchain table](docs/GETTING-STARTED.md#toolchain).
Each Brewfile line says what needs it. `libvncserver` is optional (only needed for legacy VNC dev
builds; the Native SDL3 Console and `--without-vnc` release builds do not use it), `hfsutils`
supports the disk tooling, and Node, pnpm and Rust (for SheepStation) are covered in
[`docs/GETTING-STARTED.md`](docs/GETTING-STARTED.md#toolchain).

From the **repository root**, configure the tree, then build:

```sh
cd SheepShaver/src/Unix
NO_CONFIGURE=1 ./autogen.sh
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
  --without-gtk --without-x --without-esd --with-vdeplug \
  CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib \
  CC="$PWD/../../tools/ns-ccache gcc" CXX="$PWD/../../tools/ns-ccache g++"
cd ../..  # now in SheepShaver/, not the repository root
make build  # emulator and ROM harness
```

`autogen.sh` requires the `SheepShaver/src/Unix` working directory. A failed generator
stops setup with a nonzero status, including with `NO_CONFIGURE=1`; correct the reported
failure before running `configure` or building.

⚠ **Re-run those two configure commands whenever `configure.ac` or a `Makefile.in` changes** —
which a `git pull` across commits routinely does. It is not once per checkout. The build refuses
rather than producing a stale binary (`FATAL: Makefile.in/configure.ac is newer than the
configured Makefile`, #1197); remove the generated `SheepShaver/src/Unix/obj` directory, then
start the block above again from the repository root.

**Compile cache.** The `CC`/`CXX` line routes every compile through
[`SheepShaver/tools/ns-ccache`](SheepShaver/tools/ns-ccache), a ccache launcher
(`brew install ccache`; without ccache it runs the compiler directly). All checkouts and worktrees
of one user then share **one** cache (ccache's default directory, or `CCACHE_DIR`), so a fresh
worktree at a commit another checkout already built compiles almost nothing. Plain
`CC="ccache gcc"` does not share across worktrees. The build uses `-g`, so ccache hashes each
checkout's directory. `ns-ccache` sets `CCACHE_BASEDIR` to the checkout root and turns directory
hashing off. The cost is that a cached object's debug info can name the worktree that first
compiled it. `sheep doctor` reports the configured compiler as `compile-cache`, and `ccache -s`
shows the hit rate.
The native NVRAM creator that the 9.2.2 lanes use (`make -C SheepShaver nvram-creator`) has a
similar cache shared across checkouts, keyed by the content of its inputs. It is not a shared
`CARGO_TARGET_DIR`. See [TESTING.md](docs/TESTING.md#native-nvram-on-the-ordinary-922-lanes).

After configuration, an emulator-only rebuild from the **repository root** is
`make -C SheepShaver build-ss`. `make -C SheepShaver build` also builds the ROM harness;
the `build` and `build-ss` targets belong to `SheepShaver/Makefile`.

The recommended standalone build has no in-app preferences editor. Use `make setup`, edit
`~/.sheepshaver_prefs`, or use SheepStation.

### Assets and readiness

The asset manifest records exact accepted filenames, sizes, and checksums. Let the tooling report
what is missing instead of reconstructing the requirements from prose:

```sh
cd SheepShaver
make doctor   # readiness report; each failure names its remedy
make boot     # boot the supported Mac OS 9.2.2 path
```

For the supported path, stage the installer by hand as
[`docs/GETTING-STARTED.md`](docs/GETTING-STARTED.md#2-run-mac-os-922) describes. `make setup`
walks every asset in the manifest, most of them advanced or maintainer-only, and writes
`~/.sheepshaver_prefs` for the OldWorld direct launch; you do not need it for 9.2.2.

`make doctor` checks the configure state, binary, dynamic libraries, assets, preferences, and test
harness requirements. For the supported path you need one asset: universal Mac OS 9.2.2 install
media (`iso-922`; identity and sources in [`docs/INSTALLER-MEDIA.md`](docs/INSTALLER-MEDIA.md)). `make boot` (a bare `tools/sheep boot`) boots that installer read-only with its
own v02.28 ROM; the OldWorld ROM 1.1 and 8.6 disk that `make setup SHEEP_ARGS=--advanced` can also stage are optional,
for the advanced OldWorld path. Detailed asset guidance is in [`assets/README.md`](assets/README.md); NewWorld
boot mechanics are in
[ARCHITECTURE: OldWorld and NewWorld paths](docs/ARCHITECTURE.md#oldworld-and-newworld-paths).

To boot supported media without modifying the source:

```sh
cd SheepShaver
tools/sheep boot --media /path/to/prepared-ata6.dsk
```

Automatic `--media` accepts bootable physical CDs or prepared ATA disks whose selected HFS
partition is physical APM index 6. ATA6 copies preserve geometry and guest writability; CDs
use the locked compatibility wrapper. Bare volumes refuse automatically. Explicit profiles
or manual ROM overrides retain the historical adapter, with bare installed-volume boots
still unqualified. With `--profile` omitted, it extracts the selected exact admitted
ROM from the selected boot volume; no separate ROM file is needed. An optional `--rom FILE`
selects a validated supported manual override. Explicit profiles keep their pinned ROM/prefs
selection. See the [launcher guide](SheepShaver/tools/README.md) for source roles and limits;
`tools/sheep profiles` lists the named recipes, supported 9.2.2 first and advanced/legacy
recipes labelled as such.

### End-user run and developer diagnostics

The direct executable reads `~/.sheepshaver_prefs` and may attach the writable disks named there.
`make setup` writes that file only for the advanced OldWorld 8.6 path; the supported 9.2.2 path
goes through `sheep boot` or SheepStation, which generate their own prefs. Use the direct
executable only for your own interactive, single-instance VM:

```sh
cd SheepShaver/src/Unix
./SheepShaver                 # ARM64 JIT is enabled by default
NS_USE_JIT=0 ./SheepShaver    # interpreter mode for that same personal VM
```

For repository diagnostics, preserve user preferences and shared media by using a named profile.
`sheep boot` preflights assets and prepares disposable writable media; the lower-level slot wrapper
requires an explicit `--profile` or `--prefs`. `heavy-baseline` below is the advanced 9.2.1 HEAVY
diagnostic control on the v02.27 ROM, not the supported product pairing:

```sh
cd ../../..
SheepShaver/tools/sheep boot --profile heavy-baseline
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --env 'NS_USE_JIT=0'
```

Run the differential JIT gate and the supported-path guest lifecycle from `SheepShaver/`:

```sh
make test-jit
# Expected: score=100; query the current vector count with `make harness-count`.
make e2e        # Mac OS 9.2.2 to Finder and authentic shutdown (needs iso-922 and a GUI session)
```

`make e2e-oldworld` runs the advanced OldWorld 8.6 lifecycle; [`docs/TESTING.md`](docs/TESTING.md)
owns the tiers.

Preferences, networking, environment controls, and troubleshooting are documented in the
[`User Handbook`](SheepShaver/docs/USER-HANDBOOK.md).

## Important limits

- NewWorld support is exact-ROM and profile bounded. An unlisted ROM or OS/media combination is
  unverified, even if it appears to boot. The admitted ROM identities are listed in
  [`docs/newworld-boot/SUPPORTED-ROMS.md`](docs/newworld-boot/SUPPORTED-ROMS.md).
- Apple ROMs, operating-system media, and proprietary drivers are not included.
- The standalone `--without-gtk` build uses text preferences; SheepStation supplies the graphical
  configuration experience.
- AltiVec (Velocity Engine) support is enabled by default on NewWorld and OldWorld (`altivec true`
  in prefs, lazy `MSR[VEC]` switching, and AArch64 NEON translation including the 18 hot forms
  nativised in [#3239](https://github.com/khawkins98/NewSheep/issues/3239); remaining forms fall back to the interpreter bridge). `altivec false` (or
  `NS_FORCE_ALTIVEC=0`) disables SheepShaver's OldWorld `'ppcf'` Gestalt shim (`emul_op.cpp`),
  whereas NewWorld ROMs advertise `'ppcf'` directly; under experimental New Classic, AltiVec
  vector registers are saved and restored across context switches ([#3728](https://github.com/khawkins98/NewSheep/issues/3728)), though broad app
  compatibility remains experimental. SheepStation exposes **AltiVec (Vector Unit)**
  under **Mac Settings → Advanced → Expert Settings** (when **Expert mode** is on in
  **SheepStation → Settings…**; `sections.ts`). See the
  [User Handbook](SheepShaver/docs/USER-HANDBOOK.md).
- macOS Apple Silicon is the supported product platform. The asset-free JIT correctness tier also
  runs on qualified native Linux ARM64 hosts; use the direct parent
  [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit) for broader Linux/Raspberry Pi history.

## Architecture in brief

SheepShaver is a hybrid rather than a conventional full-machine emulator. It began as a way to run
PowerPC Mac OS on PowerPC Unix hosts, so guest memory, threads, ROM patches, and selected services
cooperate closely with the host process. On Apple Silicon, SheepStation's JIT translates PowerPC code
to ARM64 while retaining that architecture.

NewWorld Mac OS adds a real NanoKernel, device tree, interrupt system, and 68k/PPC transition
machinery. SheepStation therefore runs authentic guest producers wherever downstream state depends on
them instead of fabricating the expected result. The modeled machine presents a bounded
PowerMac3,1/Core99-compatible contract; this is not a claim of cycle-accurate Sawtooth hardware.

Read [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for implementation structure and
[`docs/POSITIONING.md`](docs/POSITIONING.md) for the tradeoffs relative to QEMU and other emulators.

## Contributing

New to contributing? Start with [`CONTRIBUTING.md`](CONTRIBUTING.md) (PR protocol, gates, and
commit conventions) and [`AGENTS.md`](AGENTS.md) (contributor and coding-agent onboarding).
See [`docs/README.md`](docs/README.md) for the full documentation map (separating user guides at
`docs/` root from internal development docs in `docs/dev/`), and check
[`docs/dev/HANDOFF.md`](docs/dev/HANDOFF.md) for the current engineering frontier and claims
status. How measurements are kept honest here — build fresh, name the arm, a zero needs a liveness
witness in the right window, one PR per measured claim — is binding:
[`docs/dev/HOW-WE-WORK.md`](docs/dev/HOW-WE-WORK.md). A PR body needs three things: the measured
claim with its arm, branch-tip gate evidence, and user impact.

Diagnostic boots may share a host with other work. Never kill SheepShaver by name or reuse another
run's writable disk. Use the leased slot protocol in
[`SheepShaver/tools/README-slots.md`](SheepShaver/tools/README-slots.md).

## Why SheepStation exists

SheepStation explores how far SheepShaver's fast, host-cooperative design can be carried toward a
fast, optimized Mac OS 9.2.2 experience on modern Apple hardware, with substantial guest
execution optimizations and ATI graphics as core development priorities. Full-machine emulators
such as QEMU and frontends such as UTM are often better when broad hardware coverage matters more than this
architecture. This project chooses a narrower, measured baseline and improves it incrementally.

AI tools have been used extensively, with the same requirement applied to every contribution:
claims must be reproducible, implementations must be reviewable, and test evidence must describe
what actually ran. Tooling is not a substitute for authorship or technical accountability.

## Lineage, license, and acknowledgments

SheepStation is an independent project, published at
[khawkins98/sheepstation](https://github.com/khawkins98/sheepstation) (developed in the private
archive `khawkins98/NewSheep`). Its source descends from cebix/macemu through the projects named at
the top of this page; the [lineage](docs/UPSTREAM-LINEAGE-SYNC.md#lineage) and the detailed fork and
backport record are in [`docs/UPSTREAM-LINEAGE-SYNC.md`](docs/UPSTREAM-LINEAGE-SYNC.md).

SheepStation is free software under the GNU General Public License, version 2 or, at your option, any
later version. See [`COPYING`](COPYING) and [`COPYRIGHT`](COPYRIGHT). The project builds on work by
Christian Bauer, Marc Hellwig, the macemu contributors, Gwénolé Beauchesne and the Kheperix project,
kanjitalk755 and the community upstream, Rui Carmo and macemu-jit contributors, and many published
Classic Mac researchers.

The optional SheepSSL HTTPS bridge (`configure --with-sheepssl`, off by default;
[`SheepShaver/src/sheepssl/`](SheepShaver/src/sheepssl/README.md)) statically links GnuTLS 3.8.14 and
libtasn1, taken under LGPL-2.1-or-later, and GMP and Nettle, taken under their GPL-2.0-or-later
options, so an emulator built with it stays GPL-2.0-or-later. It links no OpenSSL, whose Apache-2.0
licence is not GPLv2-compatible ([#3740](https://github.com/khawkins98/NewSheep/issues/3740)). Its
two-line GnuTLS patch is in the same directory. SheepStation release builds are configured with it
(its per-Mac setting defaults to Automatic, which is on by default in release builds
([#3757](https://github.com/khawkins98/NewSheep/issues/3757)), with On and Off overrides) and ship
these libraries' notices, the patch and their source tarballs.

Behavioral and specification references include QEMU, DingusPPC, Dolphin, Elliot Nunn's NanoKernel,
OldKern and tbxi work, Apple system-software documentation and BootX, IEEE 1275 Open Firmware, and
published Open Firmware interrupt-mapping material. We also thank dadanobel's Ptolemy, whose Epicycle
CPU core we evaluated on experimental branches (none of it is on `main`). Their exact roles and
source boundaries are catalogued in
[`docs/newworld-boot/glossary-and-sources.md`](docs/newworld-boot/glossary-and-sources.md).
