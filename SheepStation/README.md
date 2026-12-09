# SheepStation

> **Status:** Active · **Created:** 2026-06-05
> **Why this doc exists:** User and developer guide for the SheepStation macOS desktop app (Tauri v2 launcher and VM manager for the [SheepStation engine](../README.md)).

SheepStation targets **Mac OS 9.2.2 on Apple Silicon** with thin emulation, guest execution
optimizations, and managed ATI Rage128Ps graphics. Older Classic Mac OS releases remain available
but are [softly deprecated and less tested](../docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy).
For broad compatibility through a conventional full-machine model, consider
[QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html).

| Audience | Start at | Covers |
|---|---|---|
| **Using / Running** | [Using SheepStation](#using-sheepstation) · [Release app](#release-app-with-a-built-in-engine) · [Create your first VM](#create-your-first-vm) · [Alpha release notes](../docs/ALPHA-RELEASE-NOTES.md) | Gatekeeper first-launch steps, creating/importing VMs, media & ROM selection, display/input/networking, [recovery](#managed-newworld-recovery), [common remedies](#common-remedies) |
| **Building, Testing & Internals** | [Prerequisites](#prerequisites) · [Development](#development) · [Build](#build) · [Test](#test) · [Architecture](#architecture) | Toolchain, release packaging & licence closures, module/prefs boundaries, Vitest/Rust/WebView gates, [clean-Mac test plan](../docs/dev/RELEASE-CLEAN-MAC-TEST.md) |

## Using SheepStation

**Renamed from SiliconSheep ([#3651](https://github.com/khawkins98/NewSheep/issues/3651)).** There is no automatic data migration. If you ran an
earlier alpha, quit it before the first SheepStation launch and move both folders, then leave a
compatibility symlink behind each one. Existing Macs store absolute paths (`disk_paths`,
`system_disk` and `rom_path` in `VMs/vms.json`, and the `rom` line in each Mac's `prefs`) that still
name the old folders.

First check that the new folders do not exist yet. If
`~/Library/Application Support/SheepStation` or `~/Library/Caches/SheepStation` is already there
(an earlier SheepStation launch or a test run can create it), `mv` would put the old folder
*inside* it instead of renaming it. Run `ls -d ~/Library/Application\ Support/SheepStation
~/Library/Caches/SheepStation`. If either exists, look at what it holds and move or remove it
before you continue.

```sh
cd ~/Library/Application\ Support && mv SiliconSheep SheepStation && ln -s SheepStation SiliconSheep
cd ~/Library/Caches && mv SiliconSheep SheepStation && ln -s SheepStation SiliconSheep
```

Instead of the symlinks, you can rewrite those paths in `vms.json` and in every `prefs` file.

Built from the NewSheep source tree. Current published alpha: `v0.1.0-alpha.3` (2026-12-02), a
private GitHub pre-release for invited testers replacing `v0.1.0-alpha.2`
([release notes](../docs/ALPHA-RELEASE-NOTES.md)). Release builds are ad-hoc signed, not Developer
ID signed or notarised ([#2548](https://github.com/khawkins98/NewSheep/issues/2548)).

Build the emulator and development app from the repository root:

```bash
# After running the configure block in ../docs/GETTING-STARTED.md#configure-and-build (a fresh clone has no generated Makefile)
cd SheepShaver
make build-ss

cd ../SheepStation
pnpm install
pnpm build
open src-tauri/target/release/bundle/macos/SheepStation.app
```

A development app needs Python 3.11+ on `PATH` (`sheep` imports `tomllib`; Command Line Tools'
`/usr/bin/python3` 3.9 is too old) and a `SheepShaver` binary. A release app bundles both. All
`.app` builds bundle the open-source `sheep` launcher runtime, never Apple ROMs or Mac OS media.

**Engine selection order**, first match wins (`src-tauri/src/emulator_locator.rs`):

1. `$NS_SLOT_BINARY` (developer and test-harness override)
2. **Choose SheepShaver…** selection (`~/Library/Application Support/SheepStation/emulator-path`)
3. Built-in engine inside a release app (`Contents/MacOS/SheepShaver`)
4. Enclosing NewSheep checkout, then `PATH`, `/opt/homebrew/bin`, and `/usr/local/bin`

**SheepStation → Settings… → Emulator engine** shows the active path and source; **Use Built-in
Engine** clears an override over a release app's built-in binary.

**Engine marker check (`engine_identity.rs`).** SheepStation inspects binary bytes (without executing
the file) for `NewSheep-Engine-Marker/1` (`ns_newsheep_engine_marker` in
`SheepShaver/src/Unix/user_strings_unix.cpp`). If missing (upstream SheepShaver, pre-[#2529](https://github.com/khawkins98/NewSheep/issues/2529) builds,
or other binaries), the app still uses it ([#2529](https://github.com/khawkins98/NewSheep/issues/2529)) while showing an **Unverified** badge and
warnings in the library banner, Settings, and picker. The marker confirms NewSheep provenance, not
freshness (`binary_build_id`, [#1957](https://github.com/khawkins98/NewSheep/issues/1957), checks exact build identity). For a quarantined `SheepShaver`
binary, SheepStation offers **Clear Quarantine** before launch.

### Release app with a built-in engine

`pnpm build` produces a development app using the checkout's emulator (expected by e2e runners).
`pnpm build:release` builds a standalone release app carrying its own engine, libraries, and Python
3.13 ([#2529](https://github.com/khawkins98/NewSheep/issues/2529)):

```bash
cd SheepStation && pnpm install && NS_RELEASE_TAG=v0.1.0-alpha.N pnpm build:release
# -> src-tauri/target/release/bundle/release-app/SheepStation.app
# Pre-cutover private build (the public repository does not exist yet):
cd SheepStation && pnpm install && NS_RELEASE_TAG=v0.1.0-alpha.N \
  NS_SOURCE_OFFER_URL=https://github.com/khawkins98/NewSheep pnpm build:release
```

A release build must name its tag (`NS_RELEASE_TAG` or `--release-tag`, the same string as
the release zip). Its GPL source offer must resolve: the default, the public repository, is
checked before the engine build. Until the public repository exists (cutover, [#3646](https://github.com/khawkins98/NewSheep/issues/3646)), a
pre-cutover private build names the private archive with `NS_SOURCE_OFFER_URL`, which is
checked with your `gh` credentials; after cutover no override is needed.

#### Opening a downloaded release app (Gatekeeper)

Release builds are signed ad hoc, not notarised. A build runs on the machine that built it, whereas
a downloaded copy is quarantined and refused on first double-click with **"SheepStation.app" Not
Opened**: *"Apple could not verify "SheepStation.app" is free of malware that may harm your Mac or
compromise your privacy."* The only buttons are **Done** and **Move to Trash** (**Move to Bin** in
British English); there is no **Open**.

1. Click **Done**.
2. Open **System Settings → Privacy & Security**, scroll to the SheepStation message, and click
   **Open Anyway**.
3. Confirm the second prompt if shown, and authenticate with your password or Touch ID.

macOS remembers the choice for later launches. Verified on macOS 27.0 on 2026-10-21 ([#2529](https://github.com/khawkins98/NewSheep/issues/2529)); macOS
15 and later removed the older Control-click → **Open** bypass. Terminal alternative for the whole
bundle:

```bash
xattr -dr com.apple.quarantine /Applications/SheepStation.app
```

Use either only on a copy from this project's releases. Developer ID signing and notarisation require
the maintainer's Apple credentials and hardened-runtime JIT entitlements; deferred on 2026-10-19
([#2529](https://github.com/khawkins98/NewSheep/issues/2529)), tracked in [#2548](https://github.com/khawkins98/NewSheep/issues/2548).

#### Packaging, licences, and limits (developers)

`pnpm build:release` runs [`tools/build-release.sh`](tools/build-release.sh) then
[`tools/package-release.py`](tools/package-release.py) (re-verify an existing bundle with
`python3 tools/package-release.py --verify PATH/TO/SheepStation.app`):

- **Engine, `unar`, & dylibs:** `build-release.sh` pins `MACOSX_DEPLOYMENT_TARGET=26.2`, configures with
  `--without-vnc` (`#3813`, `#3815`) and the canonical shared-cache flags, cleans/rebuilds `SheepShaver`
  (host Rust proc-macros keep debug data to avoid the macOS 27 linker's stripped-dylib `LINKEDIT`
  alignment failure without altering the shipped release profile), and verifies with `otool -L` that
  `SheepShaver` links zero `libvncserver`, `libssl`, or `libcrypto` before packaging.
  `package-release.py` rejects binaries lacking the NewSheep marker, copies `SheepShaver` into the
  Option B helper (`Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver`) and `unar`
  (from `brew install unar` or `--unar PATH`, `#3534`) to `Contents/MacOS/`, copies non-system dylibs
  (`otool -L`: SDL3 `Zlib` and `libvdeplug` `GPL-2.0-or-later AND LGPL-2.1-or-later` — zero
  `libvncserver`, `libjpeg`, `libpng`, or OpenSSL — see
  [Bundled component licence closure](#bundled-component-licence-closure-3740)) to
  `Contents/Helpers/SheepStation Machine.app/Contents/Frameworks/` (and any outer/unar non-system
  dylibs to `Contents/Frameworks/`) rewritten to `@executable_path/../Frameworks/`, signs bottom-up
  ad hoc (JIT entitlement strictly on the helper app/binary), pins `LSMinimumSystemVersion` to `26.2`,
  rejects any bundled Mach-O (including `unar`, launcher, and Python) with unknown or `>26.2` `minos`,
  moves the bundle out of `bundle/macos/` so dev builds never carry a stale engine, and prints
  `VERIFY PASS` only when no external references remain, bundled `unar --version` succeeds with
  minimal `PATH`, every dylib and `unar` has a GPLv2-compatible licence notice, and zero
  `libvncserver`/`libssl`/`libcrypto` Mach-Os or dependencies appear anywhere in the bundle (`#3740`).
  On a build host whose `/opt/homebrew` carries newer `minos > 26.2` bottles, pass
  `--cellar-override /path/to/Cellar` or set `NS_RELEASE_CELLAR_OVERRIDE=/path/to/Cellar` (an
  isolated directory named `Cellar` holding single-version `minos <= 26.2` formula kegs, e.g.
  `arm64_tahoe` bottles) so `package-release.py` stages and notices those kegs instead while
  preserving `LSMinimumSystemVersion = 26.2` and failing closed on missing, ambiguous, escaping,
  `> 26.2`, or GPLv2-incompatible dependencies.
- **SheepSSL ([#3757](https://github.com/khawkins98/NewSheep/issues/3757)):** release engines are built `--with-sheepssl` (the per-Mac setting defaults
  to **Automatic (default)**, which is on with `SHEEPSSL_PRODUCT_DEFAULT_ON` = `1` (`#3757`), with
  **On** and **Off** overrides). `build-release.sh` builds the pinned, patched GnuTLS 3.8.14 stack
  (gmp 6.3.0, nettle 4.0, libtasn1 4.21.0; [`build-gnutls.sh`](../SheepShaver/src/sheepssl/build-gnutls.sh))
  into its own prefix, `~/Library/Caches/SheepStation/sheepssl-deps/release-macos-26.2/`
  (`$SHEEPSSL_DEPS_ROOT` moves the root), with `MACOSX_DEPLOYMENT_TARGET=26.2`. The development
  cache (`gnutls-3.8.14-p1/` beside it) is built for the host OS and is never linked into a release.
  Before configure, `package-release.py --check-sheepssl-deps PREFIX` requires the pinned stamp and
  `minos <= 26.2` for every object in the five static archives, and rebuilds the prefix otherwise.
  Tarballs are always checked by SHA-256; their GPG signatures are checked only when
  `GNU_KEYRING` and `GNUTLS_KEYRING` name keyrings (`gnu-keyring.gpg`, `gnutls-release-keyring.gpg`)
  and `gpgv` is installed. The prefix records which (`share/sheepssl-release.stamp`:
  `signatures=gpg-verified` or `checksum-only`). After the build, the compiler's `obj/sheepssl_*.d`
  records must name the prefix's GnuTLS headers, not Homebrew's. Packaging refuses an engine
  without `NewSheep-Engine-Capability/sheepssl/2` and `NewSheep-Engine-SheepSSL-Auto/on|off`, and
  `--verify` also fails if the engine links any GnuTLS/nettle/gmp/libtasn1 dylib, links
  `libssl`/`libcrypto` itself, defines an OpenSSL symbol, or defines no `gnutls_*` symbol. Release
  builds configure `--without-vnc` (`#3813`, `#3815`) so neither `libvncserver` nor OpenSSL enters
  the bundle ([#3740](https://github.com/khawkins98/NewSheep/issues/3740)); SheepSSL adds none.
- **Guest Tools ([#3757](https://github.com/khawkins98/NewSheep/issues/3757), [#3769](https://github.com/khawkins98/NewSheep/issues/3769)):** `build-release.sh` first builds the Guest Tools PowerPC helper
  and wizard programs ([`guest-tools-launcher`](../SheepShaver/tools/guest-tools-launcher/)) in the
  pinned Retro68 image (`make -C SheepShaver guest-tools-launcher`; **Docker must be running**), or
  takes a cached artifact directory from `NS_GUEST_TOOLS_LAUNCHER_DIR` (or a single cached
  `InstallCertificate.bin` from `NS_GUEST_TOOLS_LAUNCHER`). Then
  `SheepShaver/tools/make-guest-tools-disc.py --release-bundle --artifact-dir ...` (hfsutils) writes
  the disc template, and packaging ships it as `Contents/Resources/guest-tools/`
  (`guest-tools.json`, `guest-tools-bundle.json`, the template). `--verify` checks `Guest Tools
  Index` and any top-level `wizard` entry, and refuses an app whose template lacks a manifest file
  or any artifact's resource fork, or whose host-generated files are not all-zero placeholders (no
  build host's CA or timezone ships). The programs' shared runtime notice is
  `Licenses/guest-tools/NOTICE.txt` (Retro68 libretrocrt and libgcc: GPL-3.0-or-later with the GCC
  Runtime Library Exception 3.1; newlib: BSD-style). Users need neither Docker nor hfsutils.
- **Licence notices (`Contents/Resources/Licenses/`):** `package-release.py` copies each bundled
  library's and `unar`'s Homebrew keg notices (`LICENSE*`/`COPYING*`/`NOTICE*`) into
  `Licenses/<formula>-<version>/`, [`../COPYING`](../COPYING) and [`../COPYRIGHT`](../COPYRIGHT)
  into `Licenses/NewSheep/`, and writes `Licenses/README.txt` (package, Homebrew SBOM licence,
  upstream source URL). The closure comes from the bundled binaries and fails on any missing keg or
  licence file; there is no in-app acknowledgements view yet (**Show Package Contents → Contents →
  Resources → Licenses**). SheepStation and SheepShaver are GPL-2.0-or-later; bundled Homebrew
  packages are unmodified upstream builds whose matching source lives at each upstream URL (with
  SheepStation's source in this repo). Release builds ship `--without-vnc` (`#3813`, `#3815`),
  dropping `libvncserver` and `openssl@4` (`Apache-2.0`) from the engine closure (`#3740`), and
  both `stage_licences` and `--verify` fail closed if any bundled Homebrew package carries a
  GPLv2-incompatible or unknown SPDX expression or if any bundled Mach-O carries or links
  `libvncserver`, `libssl`, or `libcrypto`.
  SheepSSL's static libraries have no keg, so their notices come from the pinned tarballs (each
  re-hashed against `build-gnutls.sh`): the top-level `COPYING*`/`LICENSE*` files go into
  `Licenses/gnutls-3.8.14/`, `libtasn1-4.21.0/`, `nettle-4.0/` and `gmp-6.3.0/`, and
  `Licenses/sheepssl/` holds our `gnutls-sslv2-hello-resume.patch` and `build-gnutls.sh`. The
  licences taken (recorded on [#3740](https://github.com/khawkins98/NewSheep/issues/3740)): **LGPL-2.1-or-later** for GnuTLS and libtasn1; the
  **GPL-2.0-or-later** option for gmp, nettle and GnuTLS's included libunistring, so the engine stays
  GPL-2.0-or-later. `Licenses/README.txt` gives each one's licence, upstream URL and SHA-256.
  **Source offer:** the README names the four tarballs, the patch and the build script (also under
  `SheepShaver/src/sheepssl/` at the release tag), and packaging writes
  `release-app/SheepStation-<tag>-sheepssl-sources.tar` (tarballs, their `.sig` files, patch,
  script, `SHA256SUMS`). **Attach that tar to the GitHub release** beside the app zip: the shipped
  README says the release carries it.
- **App dependencies ([#2549](https://github.com/khawkins98/NewSheep/issues/2549)):** `Licenses/rust/<crate>-<version>/` covers normal `cargo metadata`
  dependencies from `src-tauri/Cargo.lock` for `aarch64-apple-darwin` default features (no build/dev
  deps); `Licenses/npm/<package>-<version>/` covers `vite build` output chunks via
  [`vite.config.ts`](vite.config.ts) plus `pnpm list --prod` (for `html2canvas` and vite/rolldown
  runtime helpers); `Licenses/third-party.json` indexes all of them. Packages lacking licence text
  must appear in [`licences/overrides.json`](licences/overrides.json) (shipping SPDX text from
  [`licences/texts/`](licences/texts/) with `NOTICE-SheepStation.txt`), and packaging stops if a
  listed package changes its declared licence. `--verify` enforces coverage against the checkout's
  lockfiles (requires `cargo` and `pnpm`; fails on older-checkout bundles). The normal Rust crates from
  `src-tauri/Cargo.lock` and the production npm closure (`@tauri-apps/api`,
  `@tauri-apps/plugin-dialog`, `@tauri-apps/plugin-shell`, `html2canvas` with its inlined
  dependencies, and vite/rolldown runtime helpers) include 5 `MPL-2.0` Rust crates (`cssparser`,
  `cssparser-macros`, `dtoa-short`, `option-ext`, `selectors`), whose source remains available on
  crates.io (`@novnc/novnc` was retired in `#3815`). See
  [Bundled component licence closure](#bundled-component-licence-closure-3740)
  for the GPLv2-compatibility analysis across processes and crates.
- **Bundled Python ([#2543](https://github.com/khawkins98/NewSheep/issues/2543)):** Installs relocatable arm64 CPython (`python-build-standalone`,
  `install_only_stripped`; version and sha256 pinned in `package-release.py`) into
  `Contents/Resources/python/`, with notices in `Licenses/python-<version>/` and `Licenses/README.txt`
  (CPython PSF plus linked OpenSSL, SQLite, libffi from the matching `full` archive, since
  `install_only` carries only `LICENSE.txt`). Cached in
  `~/Library/Caches/NewSheep/python-build-standalone/` (`--python-cache` / `$NS_PYTHON_CACHE`),
  checksum-verified, never committed; prunes pip, Tcl/Tk, IDLE, headers, and tests, and precompiles
  stdlib. At launch, `src-tauri/src/python_runtime.rs` prepends `bin/` to `PATH` so `sheep` avoids
  launchd's `/usr/bin/python3` (dev apps still use `python3` on `PATH`).

##### Bundled component licence closure ([#3740](https://github.com/khawkins98/NewSheep/issues/3740))

This table is the single reference for every non-system component shipped in a release
`SheepStation.app`, verified against Homebrew formula/SBOM metadata, `SheepShaver/src/sheepssl/build-gnutls.sh`,
`SheepStation/tools/package-release.py`, `SheepStation/src-tauri/Cargo.lock`, and
`SheepStation/package.json` as of 2026-12-07. **This is an engineering reading of primary licence
texts and package metadata, not legal advice.**

| Component | Bundle path & linkage | Licence (verified) | GPLv2 compatibility (engineering reading) |
|---|---|---|---|
| **SheepShaver engine** | `Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver` (executable) | `GPL-2.0-or-later` (`COPYING`, `COPYRIGHT`) | Base engine licence (matches upstream `cebix/macemu`, `kanjitalk755/macemu`). |
| **SDL3** (`sdl3`) | `Contents/Helpers/SheepStation Machine.app/Contents/Frameworks/libSDL3.0.dylib` (dynamic, linked by engine) | `Zlib` | **GPLv2-compatible** (permissive). |
| **libvdeplug** (`vde`) | `Contents/Helpers/SheepStation Machine.app/Contents/Frameworks/libvdeplug.3.dylib` (dynamic, linked by engine) | `LGPL-2.1-or-later` (`COPYING.libvdeplug`; Homebrew `vde` formula SBOM: `GPL-2.0-or-later AND LGPL-2.1-or-later`) | **GPLv2-compatible**. Only `libvdeplug` ships; `vde_switch` is not bundled. |
| **GnuTLS 3.8.14** (+ `gnutls-sslv2-hello-resume.patch`) | Static in `SheepShaver` (`--with-sheepssl`, `#3725`, `#3758`, `#3788`) | `LGPL-2.1-or-later` (`COPYING.LESSERv2`; CLI tools GPL-3.0-or-later, not linked) | **GPLv2-compatible**. Built from SHA-256-pinned upstream tarball; never Homebrew. |
| **libtasn1 4.21.0** | Static in `SheepShaver` (`--with-sheepssl`) | `LGPL-2.1-or-later` (`COPYING.LESSERv2`) | **GPLv2-compatible**. |
| **Nettle 4.0** (`libnettle.a`, `libhogweed.a`) | Static in `SheepShaver` (`--with-sheepssl`) | `GPL-2.0-or-later` taken (`COPYINGv2`; upstream `GPL-2.0-or-later OR LGPL-3.0-or-later`) | **GPLv2-compatible** under the elected `GPL-2.0-or-later` option. |
| **GMP 6.3.0** (`libgmp.a`) | Static in `SheepShaver` (`--with-sheepssl`) | `GPL-2.0-or-later` taken (`COPYINGv2`; upstream `LGPL-3.0-or-later OR GPL-2.0-or-later`) | **GPLv2-compatible** under the elected `GPL-2.0-or-later` option. |
| **libunistring** (included in GnuTLS) | Static in `SheepShaver` (`--with-included-unistring`) | `GPL-2.0-or-later` taken (`COPYINGv2` shipped via `gmp`/`nettle`; upstream `LGPL-3.0-or-later OR GPL-2.0-or-later`, with 45 files `LGPL-2.1-or-later`) | **GPLv2-compatible** under the elected `GPL-2.0-or-later` option. |
| **unar** (`unar`) | `Contents/MacOS/unar` (separate executable, links only macOS system frameworks) | `LGPL-2.1-or-later` (`LICENSE`) | **GPLv2-compatible**, and invoked across a process boundary by `sheep stage`. |
| **Bundled CPython 3.13.16** (`python-build-standalone`, `#2543`) | `Contents/Resources/python/` (separate executable) | `PSF-2.0` (`LICENSE.cpython.txt`) plus statically linked libraries (`python/licenses/`, including OpenSSL 3 / `Apache-2.0`, SQLite, libffi) | **Separate process (aggregation).** Spawned as an independent interpreter to run the stdlib-only `sheep` launcher scripts; never linked into `SheepShaver`. |
| **Guest Tools disc** (`#3757`, `#3769`) | `Contents/Resources/guest-tools/` (PowerPC Mac OS 9 helper apps) | `GPL-2.0-or-later` (SheepStation C sources) + Retro68 `libretrocrt` / GCC `libgcc` (`GPL-3.0-or-later` with GCC Runtime Library Exception 3.1) + `newlib` (BSD-style) | **GPLv2-compatible.** The GCC Runtime Library Exception 3.1 permits distributing the compiled guest helpers under `GPL-2.0-or-later`, and they execute inside the Mac OS 9 guest, separate from the host engine. |
| **First-party launcher, guest Ethernet NDRV & assets** | `Contents/Resources/launcher/` (`sheep`, `sheeplib/*.py`, `ether-ndrv/ethernet-pci.pef`), `Contents/Resources/docs/FAQ.md`, `icon.icns`, embedded `newsheep-startup-chime.wav` | `GPL-2.0-or-later` (first-party repo sources and synthesized chime; no Apple or third-party media) | **GPLv2-compatible.** |
| **SheepStation Tauri app & frontend** (`#2549`) | `Contents/MacOS/SheepStation` (separate executable + bundled web assets) | `GPL-2.0-or-later` (`Cargo.toml`, `package.json`) with Rust crates + bundled npm packages (`Licenses/third-party.json`) | **Separate process from `SheepShaver` (aggregation); see Rust/npm note below.** |

**Summary — engine vs. Tauri app boundary (aggregation vs. combined work):**

- **Engine (`SheepShaver`) GPLv2 compatibility:** Release builds configure `--without-vnc`
  (`#3813`, `#3815`), so `libvncserver`, `libjpeg-turbo`, `libpng`, and `openssl@4` (`Apache-2.0`)
  are absent from `SheepStation.app`. Every library linked into the shipped `SheepShaver` engine
  (`SDL3`, `libvdeplug`, and the statically linked SheepSSL GnuTLS/libtasn1/Nettle/GMP/libunistring
  stack) is GPLv2-compatible, keeping `SheepShaver` in the same `GPL-2.0-or-later` position as
  upstream (`cebix/macemu`, `kanjitalk755/macemu`). `package-release.py` (`stage_licences` and
  `--verify`) enforces this fail-closed by checking every bundled Mach-O and `otool -L` reference for
  zero `libvncserver`/`libssl`/`libcrypto` and auditing every bundled Homebrew package's SPDX
  expression against `is_gplv2_compatible_spdx`. Local development builds that opt into `--with-vnc`
  are not distributed and are licence-neutral.
- **Tauri `SheepStation` executable (`#2549`) — process boundary and crate/npm audit:**
  `SheepStation` is a separate macOS executable that launches `SheepShaver` (as well as `sheep` via
  bundled Python and `unar`) as child processes and communicates across OS/IPC boundaries
  (command-line arguments, preferences files, stdout/stderr logs, local RPC/sockets, and read-only
  `ConsoleFrameHeader` POSIX shared-memory snapshots via `SCM_RIGHTS`) without linking into the
  `SheepShaver` engine or sharing live emulator/guest memory. The only C/C++ sources compiled into
  `SheepStation` from `SheepShaver/src/` (`src-tauri/build.rs`) are SheepStation's own first-party
  `GPL-2.0-or-later` NVRAM store/archive units (`nvram_*.cpp`) and the narrow `console_frame.h` IPC
  header; because those shared sources are `GPL-2.0-or-later` (not GPLv2-only) and `SheepShaver`
  executes as an independent process, on an engineering reading of GPLv2 §2 `SheepStation`'s
  compiled Rust and JavaScript dependencies do not change `SheepShaver`'s GPL-2.0-or-later
  compatibility. Within the `SheepStation` executable itself (`Cargo.toml` and `package.json`
  declare `GPL-2.0-or-later`), the 2026-12-07 lockfile closure (`248` normal crates for
  `aarch64-apple-darwin`) is mostly MIT, BSD, Zlib, Unlicense, CC0, or dual `MIT OR Apache-2.0`,
  plus five `MPL-2.0` crates without an Exhibit B incompatibility notice (`cssparser`,
  `cssparser-macros`, `dtoa-short`, `option-ext`, `selectors`, combinable with `GPL-2.0-or-later`
  under MPL-2.0 §3.3) and nineteen crates carrying permissive `Unicode-3.0` (18 `Unicode-3.0`
  crates such as `icu_*`, `litemap`, `yoke`, `zerovec`, plus `unicode-ident` under
  `(MIT OR Apache-2.0) AND Unicode-3.0`); bundled npm packages are MIT or `MIT OR Apache-2.0`
  (`@tauri-apps/*`, `html2canvas` and its inlined deps, vite/rolldown helpers; `@novnc/novnc` was
  retired in `#3815`). However, Tauri v2 and `zip` link three crates
  requiring `Apache-2.0` (`tao 0.35.3` and `zopfli 0.8.3` under `Apache-2.0`, plus `dpi 0.1.2`
  under `Apache-2.0 AND MIT`). Because `Apache-2.0` is generally read as GPLv3-compatible rather
  than GPLv2-compatible, distributing the compiled Tauri `SheepStation` binary itself relies on the
  `"or later"` (**GPLv3**) option of `GPL-2.0-or-later`, while `SheepShaver` itself remains
  GPLv2-compatible (`--without-vnc`, `#3815`, `#3740`). Per-release notices and SPDX declarations for
  all Rust and npm dependencies are enforced and indexed in
  `Contents/Resources/Licenses/third-party.json` (`#2549`).

Other release-app limits:

- **arm64 only; minimum macOS set by bundled `minos`** (`26.2` on the build host as of 2026-10-19,
  from `SheepShaver` and `silicon-sheep` SDK defaults; Homebrew dylibs were `minos 26.0`). Supporting older
  macOS requires rebuilding all binaries with a lower deployment target.
- **Pinned Python adds ~39 MB** (`31 MB` to `70 MB` on the build host); updates require changing
  release, version, and both sha256 constants together in `package-release.py`.
- **VDE client library only.** Optional VDE networking needs a running switch at the configured
  endpoint. Homebrew's `vde` package provides `vde_switch` if you want to run your own.
  [VDE setup](../docs/FAQ.md#does-networking-work)
- **Not yet tested on a clean second Mac:** see [RELEASE-CLEAN-MAC-TEST.md](../docs/dev/RELEASE-CLEAN-MAC-TEST.md) ([#2597](https://github.com/khawkins98/NewSheep/issues/2597)).
- **Engine `binary_build_id` differs** from the checkout binary because rewritten dylib references are
  part of what dyld loads ([#1957](https://github.com/khawkins98/NewSheep/issues/1957)).

### Create your first VM

SheepStation targets **Mac OS 9.2.2**. Choose **New Mac…**; **Select a Setup Method** defaults
to **Mac OS 9.2.2 (recommended)** with **Install Mac OS onto a new Mac** and **Use an existing Mac
OS system disk**. Older releases live in the collapsed **Advanced: older Mac OS releases (less
tested)** disclosure; they are less tested, so your mileage may vary:

| I want to run | Choose | What you provide |
|---|---|---|
| **Mac OS 9.2.2 or its installer (recommended)** | **Install Mac OS onto a new Mac** or **Use an existing Mac OS system disk** under **Mac OS 9.2.2 (recommended)** (NewWorld) | Universal 9.2.2 installer ISO for a fresh install, or a writable ATA/APM system disk to import into a managed copy |
| System 7.5 through Mac OS 9.0.4 (softly deprecated, less tested) | **Advanced: older Mac OS releases (less tested) → System 7.5 to Mac OS 9.0.4** (OldWorld) | A compatible Power Macintosh ROM, plus a new or existing writable disk; an install CD is optional |

Default 9.2.2 settings: **ATI Rage 128 Pro Ps** graphics (**Mac Settings → Display**; 3D
acceleration on, **Default Display** turns it off) and **Virtual Memory** (**Mac Settings → Mac
Memory**; locked while running), shown as **Follow Mac OS** on **Review Your Mac**:

- **Follow Mac OS** (default): uses Mac OS's Memory control panel setting (starts VM on Mac OS
  9.2.2's own ROM and Coherent Memory at 128, 256, or 512 MB; stays off at 64 MB, under New
  Classic, or with another ROM); writes no env var at launch.
- **On**: applies the same guest-controlled policy outside the default setup; writes
  `NS_M18_GUEST_VM_OFF=0`.
- **Off**: keeps Virtual Memory off even if Mac OS asks for it; writes `NS_M18_GUEST_VM_OFF=1`.

Virtual Memory uses ~11% more host instructions (measured). The choice lives in `vms.json`
(`guest_virtual_memory`: absent = Follow Mac OS, `true` = On, `false` = Off), so **Duplicate**
carries it and Diagnostics reports it. Earlier builds stored Off as an absent key (those Macs now
follow Mac OS); values saved in earlier per-Mac storage migrate into the manifest on first load.

Mac generation (New World vs Old World, shown in **Mac Settings → Mac Name**) is fixed at creation
because it sets the ROM, media ownership, and launch path; create a separate Mac for the other
generation.

- **OldWorld:** expand **Advanced: older Mac OS releases (less tested)** → **System 7.5 to Mac OS
  9.0.4**, complete **Select a Setup Method → Macintosh ROM File → Choose a Disk Image → Select a
  Mac Name → Review Your Mac**, and click **Create & Start**. The disk remains directly writable
  with ordinary SheepShaver semantics.
- **NewWorld:** pick universal Mac OS 9.2.2 media on **Choose Your Mac OS Installer** (validated
  with its embedded ROM; no separate ROM file needed). **Advanced: use a different ROM (optional)**
  allows a manual override, but only Mac OS 9.2.2/v02.28 with Follow Mac OS Virtual Memory is the
  supported product path; other admitted ROMs do not establish supported OS/VM pairings.

#### Existing NewWorld VMs

Earlier-release VMs keep their bootable HFS/APM source or combined-disk topology without disk
reinterpretation; ROM selection becomes automatic unless overridden (see
[ROM selection](#automatic-newworld-rom-selection)). Display config migrates once to managed
Rage128Ps with Follow Window Size off unless experimental R100 was already selected; picking
Default Display afterward stays sticky.

#### Import an existing Mac OS 9.2.2 system disk

1. Under **Select a Setup Method**, pick **Use an existing Mac OS system disk**, then choose the
   image on **Choose an Existing System Disk** (**Import Existing System Disk**).
2. SheepStation accepts only writable ATA/APM images with `Apple_Driver_ATA` and a bootable
   `Apple_HFS` partition (optical images, bare HFS volumes, locked installer masters, and malformed
   maps are refused).
3. Review logical size, filesystem allocation, host free space, worst-case full-copy cost, and the
   256 MiB safety reserve (prefers APFS copy-on-write clone; prompts before full-copy fallback and
   warns at 20 GiB+).
4. SheepStation hashes the source, stages/validates `system.dsk` inside the new `.sheepvm`,
   re-verifies the source, and publishes the manifest. The source file stays outside the VM and is
   never attached.
5. Start the Mac. Import stays provisional until the managed copy reports Mac OS 9.2.2 at a settled
   Finder desktop; Guest Restart, backup, restore, and writes use only the managed copy.

#### Install Mac OS 9.2.2 on a new disk

1. Select the universal Mac OS 9.2.2 installer image in **Choose Your Mac OS Installer**.
2. Pick **Disk size** (2–32 GiB, default 4 GiB; sparse file). SheepStation checks host free space
   before creating the VM, then attaches the ISO as read-only native optical media.
3. If prompted, initialize the disk in **Utilities → Drive Setup**, run **Install Mac OS**, and
   finish Setup (click **Continue** if the in-app Help driver-update notice appears).
4. Choose **Special → Shut Down** inside Mac OS, then in SheepStation choose **Eject Installer
   CD…** (or **Actions → Finish Installation…**) → **Eject CD & Start Mac**.
5. Mac OS 9.2.2 boots from its new disk and shows **Installation complete** at the Finder desktop.
   Use **Boot Installer Again** to repair or **Locate Installer ISO…** if the ISO moved.

**A ~10-second pause at "Updating Apple hard disk drivers" is normal.** Apple's installer has a
timing bug triggered by fast emulated Macs (over half of installs on a fast, idle host; rare on slow
or busy ones) that otherwise hangs indefinitely. The emulator patches the installer as it loads
([#3245](https://github.com/khawkins98/NewSheep/issues/3245)), so the installer resumes after its
own 10-second timer expires:

- **Tested:** universal Mac OS 9.2.2 installer.
- **Recognised, untested:** US Mac OS 9.0.4, 9.1, and 9.2.1 installers (identical code).
- **Unknown:** translated or machine-specific Mac OS 9 installers (patch does not apply).

If the message sticks past one minute, choose **Actions → Force Stop**, boot the installer CD again,
and on the final **Install Macintosh Software** screen open **Options…**, uncheck **Update Apple
Hard Disk Drivers**, click **OK**, and click **Start** (safe for SheepStation-prepared disks,
which already carry drivers; untested on user-initialized/imported disks).

SheepStation verifies the installed disk before marking installation complete; ejecting the
installer selects the system disk without modifying either image. The installer stays read-only
outside the bundle, while guest writes go to the bundle's `My Mac.dsk` (`system.dsk` pre-[#2653](https://github.com/khawkins98/NewSheep/issues/2653) and
for imports), resolved via the manifest's `system_disk`. Use **Mac Settings → Storage & Recovery →
Back Up Now…** to back up, or **Mac List → Actions → Show Files** to open the bundle. Backups live
inside the VM bundle and are deleted with it; restore transactionally through Recovery rather than
copying over `system.dsk`.

#### Use a disc after installation

Use **Insert Disc…** in the Console or **Mac Settings → CD/DVD** to attach a read-only disc image
through the normal ATAPI path (persisted across starts; separate from the repair-installer ISO and
writable `system.dsk`). To eject while running, first select the CD in Finder and choose
**Special → Eject** (Command-E), wait for its desktop icon to vanish, then click **Eject Disc** in
SheepStation so Mac OS releases the volume before the host closes it. When stopped, **Eject Disc**
clears the selection immediately. If VM creation succeeds but launch fails, use **Retry Start** or
**Review Media**.

#### Guest Tools

**Insert Guest Tools** (the Console's Optical Drive menu, or **Mac Settings → CD/DVD**) puts the
*SheepStation Guest Tools* disc in a running Mac. It is enabled only while the Mac is running and its
drive is empty; otherwise it is disabled with the reason. It never ejects a disc and is never
attached for the next start: a disc in the drive at startup makes the ROM try to boot it, so the
disc goes in through the same runtime insert the Software Library uses. The disc carries a generated
top-level `Read Me`, `Setup Guest Tools` (the guided wizard app), `Guest Tools Index`, and one
folder per component (**Secure Web Certificate**, **Classic Web Starter**, **Set Time Zone**,
**Network Check**, **Shared Folder Helper**, **Desktop Setup**, **Guest System Report**, **System
Preset**, and **Get Classic Software**). **Desktop Setup** optionally adds a `Classic Mac Links`
folder on the Desktop (Macintosh Garden, Mac OS 9 Lives, FrogFind, 68k.news, and SheepStation),
reversibly moves stock Mac OS 9 Desktop aliases into `Unused Desktop Items`, and installs four
SheepStation wallpapers into `System Folder:Appearance:Desktop Pictures:` while setting your
chosen Desktop picture. **System Preset** (credited to Mac OS 9 Lives contributors DieHard and
macTron) previews and reversibly disables unused Mac OS 9 services (Multiple Users, USB Printer
Sharing, and unused iTunes portable device drivers); undo any change with **System Preset → Restore
Snapshot** or Mac OS 9's **Extensions Manager**. For **Get Classic Software**, **Devices → Optical
Drive → Software Library…** provides a 1-click workflow that downloads and prepares your
selected classic apps, add-ons, and native Mac OS 9 Appearance Manager themes on the host and inserts
a single self-contained Classic Software disc holding both the installer app and the software
payload (works with SheepSSL off, with no disc swap). See
[Guest Tools & Setup Wizard](../SheepShaver/docs/USER-HANDBOOK.md#guest-tools--setup-wizard) for
user steps and reversal paths.

**Host-side disc assembly (`guest_tools.rs`).** The app builds the disc per host in
`~/Library/Application Support/SheepStation/guest-tools/` from the shipped template
(`Contents/Resources/guest-tools/`). It fills every `host`-generated file in place from host inputs:
`sheepssl-ca-der` (`sheepssl/sheepssl-ca.der`, read-only; the private key is never read),
`sheepssl-ca-fingerprints`, and `host-timezone` (`SHEEPSTATION-TIMEZONE/1`, recording
`GMT_OFFSET_SECONDS`, `DST`, and `TZ_NAME` from the host's local timezone). The minimal HFS writer
([`guest_tools.rs`](src-tauri/src/guest_tools.rs)) writes into the template's preallocated
single-extent zero placeholders and sets their logical lengths; it never allocates or restructures
the B-tree, and refuses any file that is not an untouched placeholder. Nothing is mounted on the
host, and users need no hfsutils. A stamp (`current.json`) beside the disc records `disc_version`,
each component's `version`, `template_sha256`, and `host_inputs` fingerprints; any change builds a
new, content-addressed disc, while any older disc a running Mac still holds in its drive is kept.

**Per-Mac update tracking (`guest_tools_seen`).** Each Mac profile stores `guest_tools_seen`
(`disc_version` and the per-component `version` map last inserted for that Mac). When a newer app
bundle ships a higher `disc_version` or any new/upgraded component compared to `guest_tools_seen`
(unseen Macs never show an update banner), `guest_tools::status` sets `update_available = true`,
listing `updated_components` and setting `holding_older_disc` if the Mac's drive still holds an
older Guest Tools image. The UI surfaces this as **Insert Guest Tools (Update Available)** in the
Optical Drive menu and an **Update available:** cue in **Mac Settings → CD/DVD**.

**Manifest, wizard metadata, and `Guest Tools Index`.**
[`SheepShaver/tools/guest-tools/guest-tools.json`](../SheepShaver/tools/guest-tools/guest-tools.json)
(schema `sheepstation-guest-tools/1`) defines the disc:

- Top-level `wizard` (optional object with `name`, `artifact`, `type`, `creator`, e.g.
  `Setup Guest Tools` / `setup-guest-tools` / `APPL` / `NSGT`) places the wizard app at the disc
  root.
- Each component defines `id`, `name`, `version`, `description`, `folder` (31-character HFS limit),
  optional `instructions` and `guide_url`, optional `applies_when` (`sheepssl-on`) with
  `not_applicable_note`, and `files` (each with `name`, `type`, `creator`, and exactly one of
  `source`, `artifact`, or `host` with `reserve_bytes`).
- Components participating in the wizard set all four wizard fields: `wizard_order` (integer
  `>= 1`, sorted by `(wizard_order, id)`), `wizard_default` (`bool`), `wizard_entry` (file name in
  that component's folder), and `wizard_mode` (`"run"` to wait cooperatively until the launched
  tool quits, or `"interactive"` to launch the tool and prompt the user with **Next** / **Stop
  Wizard** before continuing).
- From those fields, `make-guest-tools-disc.py` generates the root-level `Guest Tools Index`
  (`TEXT`/`ttxt`, hidden from Finder with `hattrib +i`, schema `SHEEPSTATION-WIZARD/1`,
  `DISC_VERSION=<n>`, followed by
  `ITEM|<order>|<default>|<mode>|<id>|<name>|<folder>|<entry>|<applies_when_or_->|<summary>` lines).
  `Setup Guest Tools` reads `Guest Tools Index` from beside itself at runtime and contains no
  hardcoded component list, so adding, removing, or reordering wizard steps requires only manifest
  edits and rebuilding the bundle, not C changes.

**Multi-artifact Retro68 builds.** `make -C SheepShaver guest-tools-launcher` builds all PowerPC
CFM targets in [`guest-tools-launcher/CMakeLists.txt`](../SheepShaver/tools/guest-tools-launcher/CMakeLists.txt)
inside the pinned Retro68 Docker image (`SheepShaver/build/guest-tools/launcher/*.bin`, never
committed). `make-guest-tools-disc.py --release-bundle` (or `--template --bundle-dir ...
--artifact-dir DIR`) maps every manifest `artifact` ID (across both `components` and `wizard`) via
`ARTIFACT_FILENAMES` (or explicit `--artifact ID=PATH` flags), checks each MacBinary header, writes
`guest-tools-bundle.json` (with per-artifact SHA-256 digests), and copies
`guest-tools-launcher/NOTICE.txt`. `build-release.sh` runs `make guest-tools-launcher` followed by
`make-guest-tools-disc.py --release-bundle --artifact-dir "$PWD/build/guest-tools/launcher"` (or
accepts `NS_GUEST_TOOLS_LAUNCHER_DIR`; single-file `NS_GUEST_TOOLS_LAUNCHER` is rejected because a
release bundle needs all helper artifacts), and `package-release.py`
verifies every artifact's resource fork, `Guest Tools Index`, `wizard`, and untouched placeholders
before staging `Contents/Resources/guest-tools/` and `Licenses/guest-tools/NOTICE.txt`.

To add a component, add its manifest entry and files, bump its `version` (and `disc_version` when
the disc layout changes), and rebuild with `make -C SheepShaver guest-tools-launcher` (if it adds
or changes a Retro68 binary, also registering the artifact in `ARTIFACT_FILENAMES` and `NOTICE.txt`)
followed by `python3 SheepShaver/tools/make-guest-tools-disc.py --release-bundle`. The app needs no
Rust or UI change unless the component introduces a new `host` generator or `applies_when` check,
which must be added to both `make-guest-tools-disc.py` and `guest_tools.rs`. Development builds
pick up `SheepShaver/build/guest-tools/bundle` automatically (`NS_GUEST_TOOLS_BUNDLE` overrides).

### Supported media

The fresh-install NewWorld picker accepts `.dmg`, `.iso`, `.toast`, and `.cdr` with valid CD/APM
content and non-empty 2,048-byte sectors; the import picker accepts only the writable ATA/APM
system-disk layout above; OldWorld accepts ordinary disk images. Guided 9.2.2 installs use native
read-only ATAPI plus a separate system disk (4 GiB default, 2–32 GiB), while legacy media-only and
combined-disk VMs keep their existing compatibility behavior. See
[`BOOT-MEDIA-FORMATS.md`](../docs/newworld-boot/BOOT-MEDIA-FORMATS.md) for the exact format model
and `sheep media inspect`, `wrap`, and `create` CLI equivalents.

| Action | What it accepts | Where writes go |
|---|---|---|
| **Import** in the Library | A SheepShaver preferences file | Imports configuration; it is not a disk-image importer |
| NewWorld guided **Mac OS 9.2.2 installer** | A compatible CD/APM ISO | ISO stays read-only; guest writes go to the VM-owned 4 GiB `system.dsk` |
| NewWorld guided **Import Existing System Disk** | A writable bootable ATA/APM disk | A verified clone/copy becomes VM-owned `system.dsk`; the selected source is never attached or changed |
| **Mac Settings → Shared Folders** (`Choose Shared Folder…`) | One explicit host directory | Appears in the guest as `Unix`; guest writes and deletes immediately affect only that selected folder (including symlink targets) |
| Existing legacy NewWorld media VM | Its previously recorded HFS/APM/ISO source | Compatibility wrapper/copy behavior is preserved |
| OldWorld **Use Existing** / Add Disk | A directly attached disk image | The selected file itself is writable and must not be shared by running VMs |

### Automatic NewWorld ROM selection

Without an explicit override, ordinary NewWorld launches read the `tbxi`/`chrp` ROM from the
selected boot volume's blessed System Folder (re-discovered on Restart, restore, or source change;
caches/global assets never substitute for missing media):

| Startup role | Automatic ROM source |
|---|---|
| Native installer or recovery | Installer ISO |
| Native installed system | System disk, even with a data CD inserted |
| Legacy media or combined disk | First disk source, using its recorded boot partition when present |

The supported path is **Mac OS 9.2.2** with the exact `v02.28` ROM from its boot media. Exact
`v02.24`/`v02.27` selection is less tested with incomplete install/graphics/restore/lifecycle
acceptance, and a natural matched-media `v02.27` pairing remains unestablished. For 9.2.1 media,
expand **Advanced: using Mac OS 9.2.1 media? (less tested)** on **Select a Mac Name** and pick
9.2.1 (the guest must report that version and reach Finder before the disk is accepted). Validated
manual overrides remain available; the runtime verifies the decoded ROM and complete patch plan
before launch and refuses unsupported, missing, or ambiguous ROMs. See the
[supported NewWorld ROM table](../docs/newworld-boot/SUPPORTED-ROMS.md) for exact identities and
OS/guest-VM pairing limits.

**Discovery rules and limits:** reads System Folder blessing/Finder metadata (not English filenames),
caches extracted/selected ROMs in an atomic content-addressed cache, and records provenance in the
manifest and per-launch `rom-source.json` (describing the read snapshot, not a full-disk digest).
Classic HFS supports fragmented forks and overflow extents; HFS+ supports bare/wrapped volumes
within a 64 MiB catalog limit and 16 MiB extents-overflow tree limit (complete primary extents
required in the volume header). Malformed layouts or multiple `Apple_HFS` partitions without an
explicit boot-partition choice or manual override refuse before launch; read-only discovery does not
establish general filesystem consistency or qualify new ROM families.

Existing NewWorld manifests without a nonempty `rom_override` adopt automatic mode (historical
`rom_path` is generated metadata, not a manual override); explicit overrides stay intact. Imported
NewWorld prefs keep literal ROM paths as overrides and treat profile placeholders as automatic.
OldWorld keeps its supplied ROM and prefs.

### Choose a NewWorld ROM override

Expand **Advanced: use a different ROM (optional)** on **Choose Your Mac OS Installer** / **Choose
an Existing System Disk**, or for a stopped existing Mac use **Mac Settings → ROM & Compatibility
→ Choose ROM…** (**Use Boot Media ROM** restores automatic mode). Both validate before saving.

Standalone `sheep boot --profile …` and diagnostic profiles keep pinned ROMs configurable via
`~/.config/sheep/assets.toml` or `NS_SHEEP_ROM_*` (not implicit overrides for ordinary SheepStation
boots). Trampoline payloads come from the validated ROM container without a separate ELF dependency;
no Apple ROM bytes are included in the app or repository.

### Files, settings, and recovery

#### Library, windows, and Console

- **Bundles and manifest (`vms.json`):** VM bundles live in
  `~/Library/Application Support/SheepStation/VMs/`. Use **Show VM Files** instead of editing
  `vms.json` by hand. If `vms.json` is damaged, SheepStation refuses writes rather than showing an
  empty library, keeps your Macs on disk, and offers **Try Again** and **Show Library in Finder**
  until you repair or move it aside.
- **Library and Console lifecycle:** **Mac List** (inspired by Connectix Virtual PC 6; 560 × 440
  pt, min 520 × 320) lists Macs on the left beside **New Mac**, **Mac Settings**, and **Start Up**
  (replaced by **Open Mac** while running; **Shut Down** and **Force Stop** stay in **Actions**;
  install guidance shows here only while unfinished or needing recovery). It stays open while
  other windows are active. Closing the Library while Macs run prompts to stop or stay (quitting
  does not stop supervised Macs). Use guest **Special → Shut Down** for the only clean power path.
  Starting a Mac launches the Option B helper (`SheepStation Machine.app`) running SheepShaver's
  Native SDL3 Console (`#3816`, `#3815`; `@novnc/novnc` and the runtime Console WebView are retired).
  **Open Mac** in the Library or **View > Show/Hide Emulator Window** brings the guest display forward
  without stopping the guest.
- **Console geometry and zoom:** Each Console saves its normal frame and fullscreen choice by VM
  ID. If its display vanishes, the normal frame centers/fits on the primary display; if only the work
  area shrinks, it clamps on its original display. Fullscreen restores the normal frame first, then
  asks macOS to enter fullscreen rather than saving Space-specific coordinates; pre-mixed-DPI-safe
  states reset once to the centered default. **Scale to Fit** toggles display scaling (off uses
  Actual Size with scrolling; remembered per Mac without altering Follow Window Size); **Fit
  Window** restores normal zoom and resizes the host window around the guest.
- **New Mac & Mac Settings windows:** **New Mac** opens a 600 × 660 Setup Assistant (min 560 × 540:
  Setup Method, installer/existing disk, Mac Name/memory/PRAM, Review Your Mac; Old World adds the
  ROM page; Cancel/Close confirm before discarding and refuse to interrupt creation). **Mac
  Settings…** opens an independent 780 × 740 per-Mac window (min 700 × 460; 40-pt inventory rows,
  scrolling independently on smaller windows) without moving or covering its display. Left-hand
  Setting/Value rows mirror device menus and keep a stable inventory while running (locked controls
  explain why shutdown is required; **?** buttons open contextual help; Display and Advanced use
  flat aligned groups, with disclosures only for actual optional controls): **Mac Name**, **Mac
  Memory**, **Drive 1 · System Disk** (startup image + disk details), **Drive 2 · Work Disk** (work
  and removable disks), **CD/DVD** (inserted discs), **Shared Folders**, **Mouse & Keyboard**,
  **Networking**, **Sound**, **Display**, **PRAM**, **Storage & Recovery** (backup/restore/repair;
  Old World combined disk controls), **ROM & Compatibility**, **Advanced**, and expert-only
  **Diagnostics**. Closing waits for in-flight saves without stopping the guest.
- **Auto-save & media topology:** Settings save automatically (no Save button; the supported
  refresh-rate control applies live). Each VM keeps prefs, logs, screenshots, and bug-report bundles
  together. NewWorld boot sources stay outside the bundle as immutable input; current NewWorld
  installer VMs own a writable `system.dsk` separate from the read-only optical ISO, legacy
  combined-disk VMs keep `combined.dsk` as ATA device 0 (plus runtime optical device 1), and
  OldWorld CD-ROM selection stays stopped-only. **Import** in Library imports SheepShaver prefs
  (import system disks via **New Mac**). On first launch, legacy combined-disk VMs also check for an
  exact known pre-[#526](https://github.com/khawkins98/NewSheep/issues/526) NewSheep-generated ATA driver and atomically stage the current driver via a
  verified copy-on-write clone (retiring the generated-driver StartLib timeout without modifying
  arbitrary or Apple media).
- **System architecture (`Mac Settings → Advanced`):** Choose **Coherent Memory** (default,
  recommended) or **New Classic** (experimental; offered only for installed 9.2.2 system disks
  with VM off; writes the real disk after taking an instant APFS snapshot that **Revert to before
  last New Classic session** restores). Takes effect next start; see
  [System architecture](../SheepShaver/docs/USER-HANDBOOK.md#system-architecture).
- **Hidden developer tools & naming:** **Expert mode** in App Settings (shared across VMs, stored
  beside the library so isolated acceptance libraries never touch the real one) reveals Diagnostics,
  JIT cache/expert settings, **Inspector**, and **Host Runs…** (live emulators + recent slot runs
  with `DSErrCode [$AF0]`, matching `sheep runs --json`, [#2207](https://github.com/khawkins98/NewSheep/issues/2207)). These cannot fix an unbootable Mac.
  *Old World / New World* appear only with context (in the Advanced fold and **Mac Settings → Mac
  Name**); Macs that have reported an OS version show that instead. The host UI uses system
  typography, light/dark appearance, line icons, and native title bars.

#### Sound and Startup Chime

`Mac Settings → Sound` configures a per-Mac **Startup Chime** (new Macs get SheepStation's 3-second
chime from `tools/generate_default_startup_chime.py`; existing manifests keep their prior choice).
Reversible choices: restore SheepStation chime, no chime, or copy a WAV/AIFF/AIFC file (verified by
file signature and macOS decoder, up to 32 MiB, copied into the bundle so Duplicate/Delete match).
Plays once per supervised boot generation and stops on shutdown, Force Stop, Restart, or process
exit.

Labelled **host-timed** because SheepStation direct-boots the Mac OS ROM without running the hardware
BootROM. No Apple chime is bundled, working-directory `startup.wav` is unused, and disabling guest
Sound disables the chime. The pane links to an
[independent historical sound archive](https://galaxy4productions.com/resources/?dir=audio/The%20Ultimate%20OS%20Sound%20Collection/Mac%20OS)
(users must hold rights to selected files; SheepStation neither supplies nor licenses them) plus
historical context ([startup-chime history video](https://www.youtube.com/watch?v=eMe9C4W8fVM) and
[Jim Reekes's account](https://reekes.net/sosumi-story-mac-startup-sound/), neither a download or
licensing source). There is no shutdown sound: SheepShaver mutes host audio while dismissing Mac OS
9's ADB Power confirmation beep without altering guest prefs (`NS_QUIET_SHUTDOWN=0` keeps the beep;
[#2560](https://github.com/khawkins98/NewSheep/issues/2560), [#2561](https://github.com/khawkins98/NewSheep/issues/2561)).

#### Networking and AppleTalk

New Coherent Mac OS 9.2.2 Macs default to **Apple GMAC** and **Internet (NAT)**. Start the Mac
with its guest TCP/IP set to DHCP and it gets its IP address, router, and DNS server automatically.
If you're using an imported disk, check **Apple menu → Control Panels → TCP/IP** in Mac OS 9.
Choose **Ethernet** under **Connect via** and **Using DHCP Server** under **Configure**.

To change adapters, shut down the guest and open **Mac Settings → Networking → Ethernet adapter**.
**SheepStation host-call Ethernet (experimental)** is available on Coherent 9.2.2 Macs with
separate storage and automatic ROM v02.28. Switching adapters preserves the connection choice,
including **None** or **VDE Bridge**. Existing Macs without a saved connection receive NAT on launch.
See the [Ethernet setup and troubleshooting steps](../SheepShaver/docs/USER-HANDBOOK.md#connect-mac-os-922-to-the-internet)
or the [host-call driver test results](../docs/dev/ETHERNET-NDRV-SPIKE.md).

In `Mac Settings → Networking`, new NewWorld VMs default **AppleTalk startup** to **Fast
(Internet/NAT)** (shortening each of the 5 router-discovery waits from 500 ms to 50 ms, saving ~2.7 s
while keeping Open Transport and TCP/IP active). Choose **Compatible (AppleTalk/VDE)** for VDE or
physical networks needing router discovery; older/imported VMs keep compatible when unset, and
explicit choices persist across migration.

**SheepSSL secure web (experimental)** in `Mac Settings → Networking` lets classic browsers open
`https://` pages (port 443 only) through a host bridge in Internet (NAT); macOS checks each site's
certificate. It is per Mac: **Automatic (default)**, **On** or **Off**. Automatic stores no
`sheepssl` key, so the engine's default applies (`Automatic: currently on` in release builds since
`#3757`, reaching both new and existing Macs unless **Off** was saved), and the text under the
setting reports it. On and Off store `sheepssl on` /
`sheepssl off`. A change takes effect at the next start. Each classic browser needs the SheepStation
certificate installed once: start the Mac and use **Insert Guest Tools** (see
[Guest Tools](#guest-tools)), or open `http://10.0.2.2:4430/` (or
`http://10.0.2.2:4430/sheepssl-ca.crt`) inside the Mac. With **None** or **VDE Bridge** the
setting is disabled and its saved choice kept; with an engine built without `--with-sheepssl` it
reads as unavailable (release builds via `pnpm build:release` ship an engine built with it).
App-launched e2e lanes pin it with
`silicon-sheep --acceptance set-sheepssl --library L --id ID --choice off`, or with
`"sheepssl": "off"` in a create request, because app launches drop `NS_SHEEPSSL`
([#3725](https://github.com/khawkins98/NewSheep/issues/3725),
[#3757](https://github.com/khawkins98/NewSheep/issues/3757)). How to install the certificate in
Navigator and IE5, what a refused site looks like, the limits (including bridged CSS compatibility
`#3774` and refused underscore hostnames `#3775`), and troubleshooting are in the handbook's
[Secure websites (SheepSSL)](../SheepShaver/docs/USER-HANDBOOK.md#secure-websites-sheepssl).

#### Graphics adapters and input

- **NewWorld Display adapters (`Mac Settings → Display`):** Three mutually exclusive options:
  - **ATI Rage 128 Pro Ps** (`ati_graphics`, default for 9.2.2; sole 3D-capable option): exposes
    `1002:5046 / ATY,Rage128Ps` using stock Mac OS 9.2.2 ATI drivers (no separate NDRV needed).
    Existing NewWorld VMs migrate once to this default unless R100 was already selected; an explicit
    choice afterward persists. Exposes persisted **Host 3D Renderer**: **Automatic** (uses Metal
    when available, combining compatible draws with per-draw CPU fallback) or **CPU only** (Linux
    and non-Metal hosts stay on CPU). Experimental Metal handles a bounded
    nearest-texture/depth/blend/perspective subset seen in Deus Ex, measuring 37.5% higher
    authenticated viewport presentation cadence under comparable host contention (not engine FPS,
    quiet-host benefit, or general acceleration; see
    [issue #681](https://github.com/khawkins98/NewSheep/issues/681)).
  - **Standard Display** (Default Display): 2D compatibility fallback for customized systems lacking
    stock ATI software. Arbitrary custom modes and the independent **Available Resolutions**
    setting (whether Mac OS Monitors sees the full host-fitting catalogue or the startup-size-capped
    list) belong to Default Display.
  - **ATI Radeon R100 / Radeon 7200** (`r100_graphics`, experimental, 2D only): models Apple OEM
    `1002:5144 / ATY,Rage6ag`, requires a user-supplied extracted `ATY,Rage6ag` NDRV, stays fixed at
    `640x480`, and can still leave incomplete repaints or enter a driver wait after unsupported work.
- **Follow Window Size & SDL3 sizing:** With **Follow Window Size** enabled (default on new managed
  9.2.2 Rage128Ps VMs; existing stored choices survive migration, absent pref remains Off; supported
  by Rage128Ps and Default Display, disabled/fixed `640x480` on R100), a settled SDL3 window resize
  asks Classic Mac OS for the nearest mode (Rage128Ps selects the largest valid mode from its live
  catalogue, lowering colour depth if required). Turning Follow off keeps the guest mode fixed and
  preserves aspect-ratio scaling inside the resizable native SDL3 guest window.
- **Input & Mouse speed:** **Mac Settings → Mouse & Keyboard** sets captured pointer speed
  (`mousegrabscale`, 25–400%, default 150%; applies only while captured, takes effect next start).
  With the software cursor, the first click inside a released guest window captures relative input
  without forwarding that click; losing focus or pressing `Ctrl+F5` (or configured hotkey) releases
  it, and hardware-cursor input remains absolute without auto-capture. Basic `a`/Shift ADB delivery,
  Finder `Command-A`, localized Select All, and blank-desktop click clearing without disk mutation are
  packaged-test verified (scope/limits in
  [`../SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md)).

### Historical NewWorld baseline and acceptance gates

The first verified SheepStation NewWorld envelope was narrow: Apple Silicon macOS, profile
`newworld-e2e`, pinned `v02.27` Mac OS ROM 9.0.1, and pinned Mac OS 9.2.1 media in
[`newworld-921.toml`](../SheepShaver/tools/baselines/newworld-921.toml). It passed five
Finder/input/clock/shutdown lifecycles, a writable persistence/reboot test, and a 34m50.077s
physical interaction soak (`#381` hashes/evidence:
[#381 release record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-07-27-381-release-evidence.md)).
This diagnostic arm remains pinned (ordinary boots use
[automatic selection](#automatic-newworld-rom-selection)) and does not qualify other pairings, host
architectures, or broad software. It boots through a disposable locked ATA wrapper (PR [#386](https://github.com/khawkins98/NewSheep/issues/386)'s
sibling-volume scenario proves bounded durable writes); `#397` /
[PR #400](https://github.com/khawkins98/NewSheep/pull/400) corrected memory presentation (`255.9 MB`
built-in, `29.4 MB` used, `226.4 MB` unused under 256 MiB). **Force Stop** is host termination;
**Special → Shut Down** is the verified power path.

Packaged gates: `make e2e-siliconsheep-install` (alias `e2e-siliconsheep-native-install`) and
legacy `make e2e-siliconsheep-combined-compat` (fresh 9.2.2 installer + blank target → **Finish
Installation…** / legacy Mark as Installed → two consecutive same-PID Restarts `#3360` → Power
Down with System-folder discriminator; `#460` exit-75 relaunch and `NS_NEWWORLD_RESTART` are
retired, `#3505`/`#3507`).

The current independent-window workspace (Mac List, Setup Assistant, Mac Settings, lower strip)
revises [#1781](https://github.com/khawkins98/NewSheep/issues/1781) and the
[workspace design review](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-09-20-silicon-sheep-workspace.md), superseding the
historical settings drawer, striped headings, and bevelled controls.

### Common remedies

| Message or symptom | What to do |
|---|---|
| **SheepShaver binary not found** | Run `cd SheepShaver && make build-ss`, or use **Choose SheepShaver…** to select an existing executable |
| **Not a recognisable SheepStation build** | The engine lacks the SheepStation engine marker. Rebuild it (`make build-ss`), choose a current build, or use **Use Built-in Engine** in a release app |
| **NewWorld setup is incomplete** | Check the emulator/launcher remedy. Check the selected boot media or explicit ROM override; see [ROM selection](#automatic-newworld-rom-selection). |
| Media is rejected | Choose bootable HFS/APM/ISO media, not an empty image; use `SheepShaver/tools/sheep media inspect IMAGE` for details |
| VM was created but did not start | Use **Retry Start**, or **Review Media** if preflight identifies the source image |
| Gatekeeper quarantine warning | Use SheepStation's **Clear Quarantine** button for the detected SheepShaver binary |
| A launch still fails | Open the VM's Inspector/Log or use **Show VM Files** and inspect `last_run.log`; create a bug-report bundle from the VM actions |

## Architecture

SheepStation is a **Tauri v2** app (Rust backend + HTML/CSS/TypeScript frontend) managing VM
profiles and supervising SheepShaver child processes inside the Option B helper bundle
(`SheepStation Machine.app`) using the Native SDL3 Console (`#3815`, `#3816`). The Rust supervisor
communicates with the engine over the Unix-domain RPC socket and POSIX shared-memory frame snapshots
(`ConsoleFrameHeader`); `@novnc/novnc` and the runtime Console WebView are retired.

```
SheepStation/
├── src-tauri/          # Rust backend (Tauri commands, VM management, IPC)
│   ├── src/
│   │   ├── main.rs     # Tauri entry + commands (launch, stop, settings, backup)
│   │   ├── vm.rs       # VM profile CRUD, duplicate (clonefile), disk backup
│   │   └── prefs.rs    # SheepShaver prefs parser (round-trip, K/M/G, comments)
│   ├── Cargo.toml
│   ├── capabilities/   # Tauri v2 permission grants (shell, dialog)
│   ├── tauri.conf.json
│   └── build.rs
├── src/                # Web frontend (TypeScript + CSS)
│   ├── main.ts         # Library + wizard + Console window, and the shared render/action loop
│   ├── inspector/
│   │   └── window.ts   # The Inspector window (own Tauri window, own module state)
│   ├── settings/
│   │   ├── sections.ts       # The eight Console settings sections (pure; takes a context object)
│   │   ├── prefs-cache.ts    # The loaded VM's prefs, and read access to them
│   │   ├── pref-policy.ts    # What an ABSENT pref means (pure; the answer differs per key)
│   │   └── pref-policy.test.ts  # vitest — the behavioural half of that gate
│   ├── shared/         # escape · format · toast · pick-file · vm-state · ipc-types
│   └── styles.css      # Classic-informed pane grammar inside a modern host utility
├── index.html          # Vite entry
├── package.json        # pnpm deps (Tauri CLI, Vite, TypeScript)
├── vite.config.ts
└── README.md           # this file
```

**Frontend module boundary.** `index.html` loads in *every* Tauri window, and `init()` branches on
URL params (`?console=`, `?settings=`, `?assistant=1`, `?inspector=`, else Mac List). Each window
holds isolated module state; cross-window state belongs in the Rust supervisor. `inspector/` and
`settings/` follow the same seam, and `shared/` must not import back into any window.

**Boundary rule:** SheepStation never `#include`s emulator headers or reimplements NewSheep's
asset/media logic; it talks to the runtime only via plain-text prefs, process lifecycle, the
Unix-domain RPC socket, and `SheepShaver/tools/sheep`.

### Target-aware launch architecture

OldWorld and NewWorld are distinct machine contracts, not OS version presets:

| Target | Wizard choices | Launch owner | Media ownership |
|---|---|---|---|
| **OldWorld** | User ROM; new or existing writable disk; optional install CD; System 7.5–Mac OS 9.0.4 presets | SheepStation launches `SheepShaver <vm-dir>` directly | Persistent paths in the VM's prefs; ordinary SheepShaver disk semantics |
| **NewWorld** | Verified 9.2.2 installer ISO or imported system disk; optional ROM override | SheepStation selects an exact native/legacy product profile and supervises `sheep boot`; native installation uses `--optical ISO --target DISK`, installed boots use `--system DISK` | ISO is immutable; `system.dsk` persists; explicit manifest roles retain **Use Installer Next Time…** repair |

- **NewWorld slot templates & migration:** `.sheepvm/prefs` stores user settings (RAM, display,
  networking, persistent NVRAM home) with no `disk` line. ROM discovery selects
  `newworld-native-product-v02xx` or `newworld-legacy-product-v02xx`; `sheep` validates/extracts ROM
  and optical/target paths (preserving spaces) without enabling term-dump watchdog, guest-clock/PM4
  tracing, ROM leniency, or forced JIT diag logs on ordinary runs. Legacy/imported NewWorld prefs
  migrate on first load (keeping one manifest media source, dropping `disk`/`cdrom`, and backing up
  `prefs.pre-newworld-migration`).
- **Managed prefs & graphics policy:** Release `newworld-e2e*` profiles keep pinned ROM/System
  arms (using the asset registry for ROM/optional Trampoline overrides without altering product
  selection). Managed prefs materialize required ROM, machine, boot-driver, 32-bit-display,
  headless-host-GUI, and CD-driver settings while keeping user prefs (RAM, display size, networking,
  AppleTalk startup, sound, idle wait, NVRAM, `mousegrabscale`) and seeding missing defaults
  (`Full Available Resolutions`, `Follow Window Size` on for new Rage128Ps / preserved on
  migration / forced off for R100). Rage128Ps applies device, aperture, AGP, and execution gates
  together; Default Display clears them together so partial overrides cannot leak. Read-only PM4
  tracing stays off unless requested by test profiles or Diagnostics.
- **Bundling, wrapper hints, and shutdown:** Production `.app` bundles embed `sheep`, profiles,
  asset manifest, and media adapter (never Apple ROM/media). Release builds (`pnpm build:release`)
  bundle the `--without-vnc` `SheepShaver` engine inside `SheepStation Machine.app` + its GPLv2-clean
  dylib closure (`SDL3`, `libvdeplug`); dev builds (`pnpm build`) resolve `SheepShaver` via
  [Using SheepStation](#using-sheepstation) and pass it via `NS_SLOT_BINARY`. Wrapper hints link
  `.sheepvm/last_run.log` to `boot.log` and stream logs to Inspector. **Force Stop** sends `SIGTERM`
  to the wrapper and holds VM registration until dump-aware teardown exits; use guest **Special →
  Shut Down** for clean NewWorld power down. OldWorld sends `SIGUSR1` directly. Active runtime
  noVNC/VNC port reservation is retired with the Native SDL3 Console cutover (`#3815`).

## Prerequisites

- Rust 1.88+ (`rustup`, stable): locked dependencies such as `time` and `plist` declare
  `rust-version = 1.88`
- Node.js 26 (CI uses 26; WebDriver session transport verified on Node 26) and pnpm via corepack
  (`npm install -g corepack` or `brew install corepack`, then `corepack enable` in `SheepStation/`,
  using the version in `package.json`); see
  [`docs/GETTING-STARTED.md`](../docs/GETTING-STARTED.md#toolchain)
- Python 3.11+ for `sheep` (release apps bundle their own)
- `SheepShaver` binary at `../SheepShaver/src/Unix/SheepShaver`, on `PATH`, `/opt/homebrew/bin`, or
  `/usr/local/bin` (release builds via `pnpm build:release` bundle their own)

## Development

```bash
cd SheepStation
pnpm install
pnpm dev           # starts Vite dev server + Tauri window with hot reload
```

For host UI design/review, consult [apple-hig](https://github.com/justinwetch/HIGAgentSkills) and
its linked Apple HIG; apply to SheepStation's Tauri UI and verify in the running app while keeping
intentional classic-Mac guest conventions.

## Build

```bash
pnpm build         # production → src-tauri/target/release/bundle/macos/SheepStation.app
NS_RELEASE_TAG=v0.1.0-alpha.N pnpm build:release # built-in engine → bundle/release-app/
# Before cutover, also set NS_SOURCE_OFFER_URL=https://github.com/khawkins98/NewSheep (see
# "Release app with a built-in engine"); after cutover no override is needed.
```

## Test

```bash
pnpm check         # lease/packaging tests + typecheck + Vite build + source/spec lints + frontend units + Rust tests
pnpm test:unit     # frontend units only (vitest, src/**/*.test.ts)
pnpm test          # Rust tests only
pnpm typecheck     # TypeScript only
```

**What belongs in `pnpm test:unit`.** Vitest runs in Node with no DOM or Tauri host, keeping
decision logic out of renderers — e.g. `src/settings/pref-policy.ts`, which owns what an *absent*
pref means (while the emulator retains final authority). Previously, inline ternaries guarded by a
source-text assertion broke when the renderer moved ([#814](https://github.com/khawkins98/NewSheep/issues/814)) and let regression [#855](https://github.com/khawkins98/NewSheep/issues/855) ship (Follow
Window Size shown On where the emulator ignored it). The gate is therefore two-sided:

| Gate | Runs | Catches |
|---|---|---|
| `pnpm test:unit` | needs `pnpm install` | the rule itself being wrong |
| `SheepShaver/tools/test_video_mode_policy.py` (`make test-sheep`, stdlib-only) | anywhere | a renderer re-deriving the rule for itself, and the vitest suite going missing |

The Python check enforces two rules: every read goes straight to a policy function, **and** each
policy call stands alone (one pref key, no `||`/`&&`/ternary, preventing [#855](https://github.com/khawkins98/NewSheep/issues/855)-style combined bugs).

**Rust `TransitionLease` tests run isolated.** `pnpm test` runs one test thread, whereas under
multi-threaded Linux CI a parallel fork can hold a close-only lease's FD open until `exec`, causing
`EAGAIN` ([#2739](https://github.com/khawkins98/NewSheep/issues/2739)). Put test bodies in an
`#[ignore]`d `*_isolated_worker` invoked by `manifest_store::test_run_isolated_fork_control`.
`pnpm check:lease-isolation` (in `pnpm check` and Linux units) runs
[`tools/check_rust_lease_isolation.py`](../tools/check_rust_lease_isolation.py), failing bare lease
tests; reviewed exceptions (with reasons) live in
[`tools/rust-lease-isolation-allowlist.tsv`](../tools/rust-lease-isolation-allowlist.tsv) (source-based,
so indirect helper calls still require review).

Offline runner: `make -C SheepShaver test-siliconsheep-unit`. `make test-all-offline` runs it when
`node_modules` exists and prints a loud `SKIPPED` banner otherwise (never a false pass on a fresh
clone).

### Look at it

```bash
pnpm build:ui-test                                  # once
./test/webview/run-tour.sh                          # first-run surfaces (empty library)
./test/webview/run-tour.sh --all-states             # assets-free smoke fixtures + Console
./test/webview/run-tour.sh --seed-from <library>    # populated surfaces (APFS clone)
```

The **surface tour** exercises every screen (empty library, wizard, Mac Library, actions menu,
Help, all 8 Console settings sections) in the packaged WKWebView and writes screenshots +
`INDEX.md`. It never creates or deletes VMs (`--seed-from` works on a clone of a real library),
asserts every screen before capturing (blank captures fail), and records text facts alongside images
(Help reachability, **Next** unlock state, damaged-library actions). Use it to review visual diffs
with before/after pairs.

The short pre-commit gate `make -C SheepShaver e2e-smoke` runs `pnpm check`, rebuilds the UI-test
app, and tests generated empty, populated (ROM/media-free, exercising Console/stopped-Console
assertions without booting a guest), and unreadable libraries. Missing dependencies fail `e2e-smoke`
hard (unlike `test-all-offline`'s optional skip). Each WebDriver invocation selects only its phase
spec (rejecting unknown phases before startup), verifies fixture identity before navigating, waits
on the literal canonical launched executable between states, and uses a bounded Tauri-service patch
skipping dead-session mock restoration after WebdriverIO clears the session id.

#### Physical display and Space acceptance

Unit gates cover pure restore policy (display removal, work-area shrink, Retina min sizing,
monitor choice, no-monitor race), but native display/Space ownership requires this macOS check when
changing window-restoration code (headless WebDriver focus is not sufficient):

1. Open two VM Consoles: put A on a secondary display, B on primary, close A, disconnect the
   secondary display, and reopen A. A must center on primary; B stays put; both
   `siliconsheep.console-window.<vmId>` records stay distinct.
2. With A near an edge, shrink that display's resolution/work area and reopen A; its entire frame
   must fit the new work area.
3. Fullscreen A, close/reopen, and exit fullscreen; A must remain usable on macOS's chosen Space and
   restore its last valid normal frame, leaving B's frame/fullscreen state unchanged.

Record macOS version, display resolutions, VM IDs, and pass/fail in the PR.

Live packaged acceptance is indexed in [`../SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md):
start with `make -C SheepShaver e2e-golden-path`, or pick a narrower `e2e-siliconsheep-*` target
for its specific storage, import, WebView, or compatibility boundary (isolated libraries only).

## Managed NewWorld recovery

For a stopped NewWorld Mac with a SheepStation-owned writable disk, **Mac Settings → Storage &
Recovery → Back Up Now…** reports logical size, filesystem allocation, host free space, worst-case
full-copy size, and the 256 MiB safety reserve before writing. It prefers copy-on-write clones (same
dialog authorizes full copies when unavailable; disks ≥20 GiB add a warning), atomically publishes a
verified disk + topology/startup-role descriptor in the bundle's `backups/` directory, and retains
the newest five. **Restore** saves a `pre-restore` rollback backup, verifies size, SHA-256,
identity, and (when installed) ATA/APM bootability, then atomically switches the manifest path and
startup role (leaving the current disk active on prior failure; the read-only installer ISO is never
modified).

## Current Features

- **Setup Assistant, Mac List & Per-Mac Settings** — independent windows (described under
  [Library, windows, and Console](#library-windows-and-console)) with auto-save, live/locked
  hardware controls, `noclipboard` bidirectional Clipboard Sharing in Shared Folders (requires
  shutdown; Mac Roman text verified, images/styled text not), `mousegrabscale` (25–400%), and
  host-timed per-Mac **Sound** chimes.
- **Inspector window** (🔬) — separate DevTools-style window with 6 panels: Overview (guest state +
  JIT gauges), Timeline (events + session replay sparklines), Log (emulator stderr), Registers
  (GPR/SPR snapshot + change highlighting), Memory (hex+ASCII dump), and Debug (RPC controls for
  input lockout, frameskip).
- **Session recording & C2.0 RPC** — captures events/stats/snapshots to `.sheepshaver-profile`
  over a bidirectional Unix domain socket IPC (<16 ms latency) for live register dumps, memory reads,
  stats queries, and instant control toggles.
- **Prefs bridge & VM lifecycle** — round-trip parser (preserves comments, `K`/`M`/`G` suffixes),
  multi-VM supervision, target-correct `SIGUSR1`/`SIGTERM` shutdown, running polling.
- **Work Disk and writable Software Library titles:**
  - A **Work Disk** is a persistent user-sized second drive usable alongside a mounted disc (unlike
    the older Exchange Disk). Software Library titles copy out of the content-addressed download
    cache and mount **writable by default** so installers/saves persist. Fetch/preparation tracks
    producer-measured phases/bytes (indeterminate if total missing); **Cancel** reaps only that
    process group, cleans partials, preserves completed cache entries, and disappears once the
    non-cancellable copy/insert phase starts.
  - **Two host transfer modes:** **drop files** onto a disk, or hand the whole disk to macOS
    (*Open on This Mac…* / *Put Back*, mutually exclusive like a USB stick — no background sync).
    Product disks are case-insensitive, non-journaled HFS+, mounted privately during handover;
    previews/Put Back ignore dotfiles (including nested `.DS_Store`; guest dotfiles stay untouched),
    refuse symlinks/special objects, preserve resource forks + type/creator, and refuse calmly if
    Mac OS holds an open file.
  - **HFS+ naming & recovery:** Preserves host names through 63 chars (Mac OS 9 Finder may display
    ≤31 bytes, which does not shorten stored HFS+ names), checks MacRoman representability per path
    component (quoting unsupported characters; shortening cannot fix unrepresentable characters), and
    offers explicit conflict-free rename for colons (Cancel leaves host files unchanged). Late
    unsupported names return the unchanged disk and hold edits as **saved host changes** with
    **Retry Saved Changes** (verifies baseline match; requires fixing both reserved and unsupported
    names) or destructive **Discard Saved Changes**; Add Files, Remove, and VM deletion stay blocked
    during recovery or handover. Verified 2026-10-09 (`f7a432875` + HFS+ repair): all 6 packaged
    dialog cases passed (long-name roundtrip, colon-rename cancel, late refusal leaving image intact,
    stale-disk refusal, retained retry); host-only test does not establish Finder display names or
    app launch.
  - **Detach & shape validation:** Unconfirmed native detach keeps the disk quarantined across
    restart (Quick Drop, Hand Over, Put Back prioritize cleanup safety over concurrent faults and
    never send guest window-close requests; launch requires explicit reconnect verification). Every
    materialized copy and launch/attach validates full HFS+ product shape (refusing malformed, HFS
    Standard, HFSX, journaled, locked, multi-partition, overlapping, or out-of-bounds images).
- **Disk management, shared folders & bug reports** — APFS `clonefile` backup/duplicate/resize/add/remove;
  stopped-only single host directory exposed as `Unix` (off by default); bug-report zip (🐛) with UI
  + guest screenshots, logs, stats, prefs, and `graphics-route.txt` (separating resolved host-3D
  policy from completed-draw evidence).
- **Styling & Accessibility** — restrained host-utility styling, labelled primary actions, 40 px
  controls, keyboard/menu navigation, ARIA roles, focus-visible styles, and responsive containment to
  `640×560` minimum.

## Relation to SheepShaver

SheepStation is a sibling GUI wrapper, not a replacement: standalone `SheepShaver` + text prefs
remain intact, and emulator-side patches (IPC socket, EmulOps) go into `SheepShaver/` and the main
`CHANGELOG.md`.

**Naming and components:** **SheepStation** is the public name for both the macOS app and its
SheepShaver-derived engine (`NewSheep` is the internal codename kept in `NS_*`/`ns-*` names and
history); see [the project glossary](../docs/GLOSSARY.md#the-project-and-its-tools).

**Licence:** SheepStation is licensed under the GNU GPL, version 2 or (at your option) any later
version (`GPL-2.0-or-later`), the same terms as the emulator. [`COPYING`](COPYING) here is a copy of
the root [`../COPYING`](../COPYING); copyright and attribution are in [`../COPYRIGHT`](../COPYRIGHT).

### Inspiration for the Software Library

The **Insert Software** flow (`.sit`/`.hqx`/`.zip`/folder → mountable media; seeded catalogue) was
inspired by Mihai Parparita's [infinite-mac](https://github.com/mihaip/infinite-mac) "Outside World"
ergonomics, with no code reused — SheepStation builds an independent `unar` + native macOS HFS+ +
content-addressed cache pipeline. See [`docs/FORK-ECOSYSTEM.md`](../docs/FORK-ECOSYSTEM.md) for the
macemu fork landscape (including `mihaip/macemu`) and
[`docs/dev/HFSUTILS-INVENTORY.md`](../docs/dev/HFSUTILS-INVENTORY.md) for remaining diagnostic/legacy
`hfsutils` callers.

## Feature Plan

See [`docs/planning/DESKTOP_INTEGRATION_PLAN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/DESKTOP_INTEGRATION_PLAN.md)
(Tier 1: wizard + VM library, Tier 2: hot-reload + multi-folder, Tier 3: coherence-lite).
