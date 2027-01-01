# SheepStation developer guide

> **Status:** Active · **Created:** 2026-12-09
> **Why this doc exists:** How to build, package, test and change the SheepStation macOS app; the user guide is [`README.md`](README.md).

SheepStation is built from the SheepStation source tree. Using the app (creating Macs, media, ROM
selection, settings, networking) is covered in the [user guide](README.md).

## Prerequisites

- Rust 1.88+ (`rustup`, stable): locked dependencies such as `time` and `plist` declare
  `rust-version = 1.88`
- Node.js 26 (CI uses 26; WebDriver session transport verified on Node 26) and pnpm via corepack
  (`npm install -g corepack` or `brew install corepack`, then `corepack enable` in `SheepStation/`,
  using the version in `package.json`); see
  [`docs/GETTING-STARTED.md`](../docs/GETTING-STARTED.md#toolchain)
- Python 3.11+ for developer CLI / test-harness scripts (`sheep` imports `tomllib`; Command Line
  Tools' `/usr/bin/python3` 3.9 is too old; packaged `SheepStation.app` bundles no Python since
  RC4)
- `SheepShaver` binary at `../SheepShaver/src/Unix/SheepShaver`, on `PATH`, `/opt/homebrew/bin`, or
  `/usr/local/bin` (release builds via `pnpm build:release` bundle their own)

## Rust workspace

Run `cargo test --locked --workspace -- --test-threads=4` from `src-tauri` after building the frontend
(`pnpm test` runs the same workspace suite with `NS_CARGO_TEST_THREADS`, default `4`).
The workspace keeps its lockfile and target directory there. To test the core alone without
building the frontend, run `cargo test --locked -p sheepstation-core`.
Build the standalone tools with `cargo build --locked -p sheepstation-core --bins`.
Core owns the native storage, display and power helpers. The shell supplies launch
policy and UI callbacks. Its dev-dependency enables core's `test-support` feature
so both crates use the same library override during tests. Release builds reject that feature.

| Package | Licence | Scope |
| --- | --- | --- |
| `sheepstation-core` | GPL-2.0-or-later | VM model, storage, native helpers, guest services, RPC and both MCP binaries |
| `silicon-sheep` | GPL-2.0-or-later | Tauri shell, window management, commands and VM orchestration |

Prefer GPLv2-compatible dependencies. Review the existing `zip` and `zopfli` notices when
changing archive dependencies.

## Build the engine and development app

From the repository root:

```bash
# After running the configure block in ../docs/GETTING-STARTED.md#configure-and-build (a fresh clone has no generated Makefile)
cd SheepShaver
make build-ss

cd ../SheepStation
pnpm install
pnpm build         # production → src-tauri/target/release/bundle/macos/SheepStation.app
open src-tauri/target/release/bundle/macos/SheepStation.app
```

`pnpm build` produces a development app using the checkout's emulator (expected by e2e runners).
Since RC4 (`#98 1A-1B`), `SheepStation.app` uses its native Rust launcher and disk helpers directly
rather than bundling CPython or shell wrapper scripts, and never ships Apple ROMs or Mac OS media.

For hot reload:

```bash
cd SheepStation
pnpm install
pnpm dev           # starts Vite dev server + Tauri window with hot reload
```

For host UI design/review, consult [apple-hig](https://github.com/justinwetch/HIGAgentSkills) and
its linked Apple HIG; apply to SheepStation's Tauri UI and verify in the running app while keeping
intentional classic-Mac guest conventions.

### Engine selection and the engine marker

**Engine selection order**, first match wins (`core/src/emulator_locator.rs`):

1. `$NS_SLOT_BINARY` (developer and test-harness override)
2. **Choose SheepShaver…** selection (`~/Library/Application Support/SheepStation/emulator-path`)
3. Built-in engine inside a release app (`Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver`)
4. Enclosing SheepStation checkout, then `PATH`, `/opt/homebrew/bin`, and `/usr/local/bin`

**SheepStation → Settings… → Emulator engine** shows the active path and source
([user guide](README.md#emulator-engine)).

**Engine marker check (`engine_identity.rs`).** SheepStation inspects binary bytes (without executing
the file) for `NewSheep-Engine-Marker/1` (`ns_newsheep_engine_marker` in
`SheepShaver/src/Unix/user_strings_unix.cpp`). If missing (upstream SheepShaver, older builds,
or other binaries), the app still uses it while showing an **Unverified** badge and
warnings in the library banner, Settings, and picker. The marker confirms SheepStation provenance,
not freshness (`binary_build_id` checks exact build identity). For a quarantined `SheepShaver`
binary, SheepStation offers **Clear Quarantine** before launch.

## Release app with a built-in engine

Before tagging a release, review the [optimization defaults and open candidates](../docs/dev/OPTIMIZATION-STATUS.md#release-review).

`pnpm build:release` builds a standalone release app carrying its own engine, libraries, `unar`,
`mcp-stdio-bridge`, and Guest Tools disc (with zero bundled Python runtime):

```bash
# Start at the clean, tagged repository root. Stop on any failure.
(
  set -eu
  tag=$(git describe --tags --exact-match --match 'v[0-9]*' HEAD)
  status=$(git status --porcelain)
  test -z "$status"
  cd SheepStation
  pnpm install --frozen-lockfile
  env -u NS_SOURCE_OFFER_URL NS_RELEASE_TAG="$tag" pnpm build:release
)
# -> src-tauri/target/release/bundle/release-app/SheepStation.app
# To name another source location (for example a private mirror), add:
#   NS_SOURCE_OFFER_URL=https://github.com/<owner>/<repo>
```

For the in-tree two-disc setup on the unified **SheepStation** CD, the bundled bundle under
`Contents/Resources/sheepstation-disc/` carries Guest Tools, `SheepBatchImage`, and
`:OS Upgrades:Install SheepStation OS` (built with `SHEEPSTATION-OS-RECEIPT/1` in `'SS93'`
resource 128). The older downloadable RC5 bundle predates this unified disc.

Build the unified disc bundle from the repository root before packaging when preparing or
replacing its artifacts. `make-guest-tools-disc.py --release-bundle --with-os93` builds
`SheepShaver/build/sheepstation-disc/` and invokes `SheepShaver/tools/os93-installer/build.sh`
automatically unless `--guest-installer` supplies an already built MacBinary application
(`build-upgrade-disc.py` was retired into `make-guest-tools-disc.py` under `#434`).
The build needs Docker with the pinned Retro68 image available locally, hfsutils and Pillow,
plus the pinned `SheepStation-Apps` bundle (`sheepstation-apps-disc.lock.json`). The Docker
compiler runs with networking disabled. Keep custom output outside the checkout on APFS with no
whitespace in its path.

```sh
make -C SheepShaver guest-tools-launcher
python3 SheepShaver/tools/core/make-guest-tools-disc.py --release-bundle --with-os93
```

Pass `--sheepstation-disc-bundle /path/to/bundle` to `package-release.py` when packaging a custom
bundle. For an explicit guest application build and a disposable-disk test recipe, see
[the guest installer notes](../docs/dev/OS93-GUEST-INSTALLER.md#reproduce-the-experiment).
Building media alone does not verify the setup journey. Run the required release checks on the
final packaged app and record unrun checks as UNMEASURED.

Verify the public tag points at the reviewed commit using the
[release checklist](../docs/dev/RELEASE-CLEAN-MAC-TEST.md#1-release-operator--prepare-the-candidate-and-record-its-identity).
The preflight checks public availability. It cannot establish that the checkout matches the tag.

A release build must name its tag (`NS_RELEASE_TAG` or `--release-tag`, the same string as
the release zip). Its GPL source offer must resolve, and is checked before the engine build. The
default is the public repository ([`khawkins98/SheepStation`](https://github.com/khawkins98/SheepStation)), checked
anonymously for both the repository and the release tag, so the tag must already be published
there. `NS_SOURCE_OFFER_URL` (or `--source-offer-url`) names another source location instead, such
as a private mirror for invited testers; a GitHub override is checked with your `gh`
credentials.

A downloaded release app needs the one-time Gatekeeper steps in the
[user guide](README.md#opening-a-downloaded-release-app-gatekeeper). To test a downloaded copy on a
second, clean Mac, follow [RELEASE-CLEAN-MAC-TEST.md](../docs/dev/RELEASE-CLEAN-MAC-TEST.md).

### Packaging, licences, and limits

`pnpm build:release` runs [`tools/build-release.sh`](tools/build-release.sh) then
[`tools/package-release.py`](tools/package-release.py) (re-verify an existing bundle with
`python3 tools/package-release.py --verify PATH/TO/SheepStation.app`):

- **Engine, `unar`, & dylibs:** `build-release.sh` pins `MACOSX_DEPLOYMENT_TARGET=26.2`, configures with
  the canonical shared-cache flags, cleans/rebuilds `SheepShaver`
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
  rejects any bundled Mach-O (including `unar` and `mcp-stdio-bridge`) with unknown or `>26.2` `minos`,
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
- **SheepSSL:** release engines are built `--with-sheepssl` (the per-Mac setting defaults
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
  without `NewSheep-Engine-Capability/sheepssl/2` and `NewSheep-Engine-SheepSSL-Auto/on|off`, or
  without the HTML simplifier pair `NewSheep-Engine-Capability/sheepssl-simplify/1` and
  `NewSheep-Engine-SheepSSL-Simplify-Auto/on|off` (#47), or one whose Simplify-Auto marker is
  `off` (release builds ship the simplifier on by default), and
  `--verify` also fails if the engine links any GnuTLS/nettle/gmp/libtasn1 dylib, links
  `libssl`/`libcrypto` itself, defines an OpenSSL symbol, or defines no `gnutls_*` symbol. Release
  engines have no VNC server, so neither `libvncserver` nor OpenSSL enters the bundle;
  SheepSSL adds none.
- **Unified SheepStation Disc (Guest Tools + OS 9.3 + Apps):** `build-release.sh` first needs
  the pinned `SheepStation-Apps` bundle (see [Guest Tools disc internals](#guest-tools-disc-internals)).
  It then builds the PowerPC helper and wizard programs
  ([`guest-tools-launcher`](../SheepShaver/tools/guest-tools-launcher/)) and
  [`os93-installer`](../SheepShaver/tools/os93-installer/) in the pinned Retro68 image
  (`make -C SheepShaver guest-tools-launcher`; **Docker must be running**), or takes a cached
  artifact directory from `NS_GUEST_TOOLS_LAUNCHER_DIR` (single-file `NS_GUEST_TOOLS_LAUNCHER` is
  rejected because a release bundle needs all helper artifacts). Then
  `SheepShaver/tools/core/make-guest-tools-disc.py --release-bundle --with-os93 --artifact-dir ...`
  (hfsutils) writes the 16 MiB immutable disc bundle (`SheepShaver/build/sheepstation-disc/`), and
  packaging ships it as `Contents/Resources/sheepstation-disc/` (`guest-tools.json`,
  `guest-tools-bundle.json`, `upgrade-disc.json`, `upgrade-disc-pin.json`, and
  `sheepstation-disc.img`). `--verify` checks `Guest Tools Index`, `SheepStation Setup`,
  `:OS Upgrades:Install SheepStation OS` (`'SS93'` #128 `SHEEPSTATION-OS-RECEIPT/1`),
  `:Applications:SheepBatchImage`, zero boot-block AutoStart `106..122`, `MDB drFndrInfo[2] = 2`,
  and zero `shlb`/`OpenGLLibrary`/legacy `Start Setup`, and refuses any legacy
  `Resources/guest-tools/` or `Resources/upgrade-disc/` directories. The programs' shared runtime
  and `SheepStation-Apps` notices ship in `Licenses/sheepstation-disc/NOTICE.txt` and
  `Licenses/sheepstation-disc/guest-apps-NOTICE.txt` (Retro68 libretrocrt and libgcc:
  GPL-3.0-or-later with the GCC Runtime Library Exception 3.1; newlib: BSD-style); the licence
  index names the `SheepStation-Apps` repository and commit. Users need neither Docker nor
  hfsutils. See [Guest Tools disc internals](#guest-tools-disc-internals).
- **Licence notices (`Contents/Resources/Licenses/`):** `package-release.py` copies each bundled
  library's and `unar`'s Homebrew keg notices (`LICENSE*`/`COPYING*`/`NOTICE*`) into
  `Licenses/<formula>-<version>/`, [`../COPYING`](../COPYING), [`../COPYRIGHT`](../COPYRIGHT)
  and [`../CREDITS.md`](../CREDITS.md), plus slirp's notice, into `Licenses/NewSheep/`, and writes `Licenses/README.txt` (package, Homebrew SBOM licence,
  upstream source URL). The closure comes from the bundled binaries and fails on any missing keg or
  licence file; users can read the bundled notices offline inside the app via **Help → Third-Party
  Acknowledgements…** (or inspect **Show Package Contents → Contents → Resources → Licenses**).
  SheepStation and SheepShaver are GPL-2.0-or-later; bundled Homebrew
  packages are unmodified upstream builds whose matching source lives at each upstream URL (with
  SheepStation's source in this repo). The engine VNC server was removed in
  #173, so `libvncserver` and `openssl@4` (`Apache-2.0`) are not in the engine closure (`#3740`), and
  both `stage_licences` and `--verify` fail closed if any bundled Homebrew package carries a
  GPLv2-incompatible or unknown SPDX expression or if any bundled Mach-O carries or links
  `libvncserver`, `libssl`, or `libcrypto`.
  SheepSSL's static libraries have no keg, so their notices come from the pinned tarballs (each
  re-hashed against `build-gnutls.sh`): the top-level `COPYING*`/`LICENSE*` files go into
  `Licenses/gnutls-3.8.14/`, `libtasn1-4.21.0/`, `nettle-4.0/` and `gmp-6.3.0/`, and
  `Licenses/sheepssl/` holds our `gnutls-sslv2-hello-resume.patch` and `build-gnutls.sh`. The
  licences taken: **LGPL-2.1-or-later** for GnuTLS and libtasn1; the
  **GPL-2.0-or-later** option for gmp, nettle and GnuTLS's included libunistring, so the engine stays
  GPL-2.0-or-later. `Licenses/README.txt` gives each one's licence, upstream URL and SHA-256.
  **Source offer:** the README names the four tarballs, the patch and the build script (also under
  `SheepShaver/src/sheepssl/` at the release tag), and packaging writes
  `release-app/SheepStation-<tag>-sheepssl-sources.tar` (tarballs, their `.sig` files, patch,
  script, `SHA256SUMS`). **Attach that tar to the GitHub release** beside the app zip: the shipped
  README says the release carries it.
- **App dependencies:** `Licenses/rust/<crate>-<version>/` covers normal `cargo metadata`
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
  crates.io (`@novnc/novnc` is retired). See
  [Bundled component licence closure](#bundled-component-licence-closure)
  for the GPLv2-compatibility analysis across processes and crates.
- **Native launcher (bundled Python retired):** Since RC4 (`#98 1A-1B`), release bundles carry no
  CPython runtime and no shell/Python launcher scripts. `SheepStation.app` spawns
  `SheepStation Machine.app` directly in Rust (`core/src/`) with native HFS+/APM/ATA helpers and
  bundles `Contents/MacOS/mcp-stdio-bridge` for opt-in local MCP clients (`mcp-headless` and
  dev-only MCP tools are excluded). `--verify` actively rejects any `Contents/Resources/python/`
  directory or retired wrapper scripts.

<a id="bundled-component-licence-closure-3740"></a>
#### Bundled component licence closure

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
| **unar** (`unar`) | `Contents/MacOS/unar` (separate executable, links only macOS system frameworks) | `LGPL-2.1-or-later` (`LICENSE`) | **GPLv2-compatible**, and invoked across a process boundary by SheepStation's native staging helpers. |
| **MCP stdio bridge** (`mcp-stdio-bridge`) | `Contents/MacOS/mcp-stdio-bridge` (separate Rust executable) | `GPL-2.0-or-later` (first-party Rust binary in `SheepStation/core`) | **Separate process (aggregation).** Connects paired local desktop MCP clients to SheepStation's `0600` Unix domain socket only when Automation (MCP) is enabled. |
| **Unified SheepStation Disc** (`#3757`, `#434`) | `Contents/Resources/sheepstation-disc/` (PowerPC Mac OS 9 helper apps, OS 9.3 installer, `SheepBatchImage`) | `GPL-2.0-or-later` (SheepStation C and Apps sources) + Retro68 `libretrocrt` / GCC `libgcc` (`GPL-3.0-or-later` with GCC Runtime Library Exception 3.1) + `newlib` (BSD-style) | **GPLv2-compatible.** The GCC Runtime Library Exception 3.1 permits distributing the compiled guest helpers under `GPL-2.0-or-later`, and they execute inside the Mac OS 9 guest, separate from the host engine. |
| **First-party guest Ethernet NDRV & assets** | `Contents/Resources/ether-ndrv/ethernet-pci.pef`, `Contents/Resources/docs/FAQ.md`, `icon.icns`, embedded `newsheep-startup-chime.wav` | `GPL-2.0-or-later` (first-party repo sources and synthesized chime; no Apple or third-party media) | **GPLv2-compatible.** |
| **SheepStation Tauri app & frontend** (`#2549`) | `Contents/MacOS/SheepStation` (separate executable + bundled web assets) | `GPL-2.0-or-later` (`Cargo.toml`, `package.json`) with Rust crates + bundled npm packages (`Licenses/third-party.json`) | **Separate process from `SheepShaver` (aggregation); see Rust/npm note below.** |

**Summary — engine vs. Tauri app boundary (aggregation vs. combined work):**

- **Engine (`SheepShaver`) GPLv2 compatibility:** The engine VNC server was
  removed in #173, so `libvncserver`, `libjpeg-turbo`, `libpng`, and `openssl@4` (`Apache-2.0`)
  are absent from `SheepStation.app`. Every library linked into the shipped `SheepShaver` engine
  (`SDL3`, `libvdeplug`, and the statically linked SheepSSL GnuTLS/libtasn1/Nettle/GMP/libunistring
  stack) is GPLv2-compatible, keeping `SheepShaver` in the same `GPL-2.0-or-later` position as
  upstream (`cebix/macemu`, `kanjitalk755/macemu`). `package-release.py` (`stage_licences` and
  `--verify`) enforces this fail-closed by checking every bundled Mach-O and `otool -L` reference for
  zero `libvncserver`/`libssl`/`libcrypto` and auditing every bundled Homebrew package's SPDX
  expression against `is_gplv2_compatible_spdx`. `configure` no longer has a
  VNC option.
- **Tauri `SheepStation` executable (`#2549`) — process boundary and crate/npm audit:**
  `SheepStation` is a separate macOS executable that launches `SheepShaver` and `unar` as child
  processes and communicates across OS/IPC boundaries
  (command-line arguments, preferences files, stdout/stderr logs, local RPC/sockets, and read-only
  `ConsoleFrameHeader` POSIX shared-memory snapshots via `SCM_RIGHTS`) without linking into the
  `SheepShaver` engine or sharing live emulator/guest memory. The only C/C++ sources compiled into
  `SheepStation` from `SheepShaver/src/` (`core/build.rs`) are SheepStation's own first-party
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
  GPLv2-compatible (`#3740`). Per-release notices and SPDX declarations for
  all Rust and npm dependencies are enforced and indexed in
  `Contents/Resources/Licenses/third-party.json` (`#2549`).

### Other release-app limits

- **arm64 only; minimum macOS set by bundled `minos`** (`26.2` on the build host,
  from `SheepShaver` and `SheepStation` SDK defaults; Homebrew dylibs were `minos 26.0`). Supporting older
  macOS requires rebuilding all binaries with a lower deployment target.
- **Native launcher footprint:** Retiring bundled CPython in RC4 (`#98 1B`) saved ~39 MB from the
  packaged app bundle; `package-release.py --verify` fails closed if a Python runtime reappears.
- **VDE client library only** (see [Networking](README.md#networking-and-appletalk) in the user guide).
- **Optional on-demand PDF converter (AGPL-3.0, not bundled):** Ghostscript is intentionally
  excluded from `SheepStation.app` to keep the app bundle small and free of AGPL-3.0 code.
  One-click on-demand installation into
  `~/Library/Application Support/SheepStation/tools/ghostscript/` is pinned in
  `SheepStation/src-tauri/pdf-converter.json` (currently `pdf-converter-gs-10.08.0`). To update it,
  rebuild the standalone minimal `pdfwrite`-only arm64 tarball with
  `SheepShaver/src/printer/build-ghostscript.sh`, publish it with the companion upstream source
  tarball to a pre-release GitHub Release, and update its URL/SHA-256 in `pdf-converter.json`.
- **Optional on-demand UnClassic Linux Runtime (`GPL-2.0-or-later`, not bundled):** Kept out of
  `SheepStation.app` and installed on demand into
  `~/Library/Application Support/SheepStation/tools/unclassic/` from
  `SheepStation/src-tauri/unclassic-runtime.json`. Development workspace discovery via
  `NS_UNCLASSIC_KIT` is compiled out unless the Cargo feature `unclassic-dev` is enabled, enforced
  by `SheepStation/tools/package-release.py` (which also refuses any `com.apple.security.hypervisor`
  entitlement on the `.app` bundle). Per-VM `UnClassic.dsk` staging verifies HFS integrity via
  `guest_tools::check_unclassic_disc` (`SheepShaver/tools/unclassic/check.sh` tests host C++/Go/Rust
  and Retro68 shared helpers, while `SheepShaver/e2e/run_golden_path.py --stage unclassic` exercises
  the live WebView UnClassic lane).
- **Not yet tested on a clean second Mac:** see [RELEASE-CLEAN-MAC-TEST.md](../docs/dev/RELEASE-CLEAN-MAC-TEST.md).
- **Engine `binary_build_id` differs** from the checkout binary because rewritten dylib references are
  part of what dyld loads.

## Architecture

SheepStation is a **Tauri v2** app (Rust backend + HTML/CSS/TypeScript frontend) managing VM
profiles and supervising SheepShaver child processes inside the Option B helper bundle
(`SheepStation Machine.app`) using the native SDL3 display window. The Rust supervisor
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
│   ├── main.ts         # Library + wizard + Mac Settings windows, and the shared render/action loop
│   ├── inspector/
│   │   └── window.ts   # The Inspector window (own Tauri window, own module state)
│   ├── settings/
│   │   ├── sections.ts       # The Mac Settings sections (pure; takes a context object)
│   │   ├── prefs-cache.ts    # The loaded VM's prefs, and read access to them
│   │   ├── pref-policy.ts    # What an ABSENT pref means (pure; the answer differs per key)
│   │   └── pref-policy.test.ts  # vitest — the behavioural half of that gate
│   ├── shared/         # escape · format · toast · pick-file · vm-state · ipc-types
│   └── styles.css      # Classic-informed pane grammar inside a modern host utility
├── index.html          # Vite entry
├── package.json        # pnpm deps (Tauri CLI, Vite, TypeScript)
├── vite.config.ts
├── README.md           # user guide
└── DEVELOPMENT.md      # this file
```

**Frontend module boundary.** `index.html` loads in *every* Tauri window, and `init()` branches on
URL params (`?settings=`, `?assistant=1`, `?appsettings=1`, `?inspector=`, `?help=1`, else Mac
List). Each window holds isolated module state; cross-window state belongs in the Rust supervisor.
`inspector/`, `help/`, and `settings/` follow the same seam, and `shared/` must not import back into
any window.

**Boundary rule:** SheepStation never `#include`s emulator execution internals; `sheepstation-core`
owns native prefs/profile resolution, kernel `flock` lease custody, HFS+/APM/ATA disk helpers,
process lifecycle, and the Unix-domain RPC socket (while the CLI `SheepShaver/tools/sheep` remains
for developer and CI workflows).

### Target-aware launch architecture

OldWorld and NewWorld are distinct machine contracts, not OS version presets:

| Target | Wizard choices | Launch owner | Media ownership |
|---|---|---|---|
| **OldWorld** | User ROM; new or existing writable disk; optional install CD; System 7.5–Mac OS 9.0.4 presets | SheepStation launches `SheepShaver <vm-dir>` directly | Persistent paths in the VM's prefs; ordinary SheepShaver disk semantics |
| **NewWorld** | Verified 9.2.2 installer ISO or imported system disk; optional ROM override | SheepStation selects an exact native/legacy product profile and launches `SheepStation Machine.app` directly in Rust (`sheepstation-core`) with kernel `flock` custody | ISO is immutable; `system.dsk` persists; explicit manifest roles retain **Use Installer Next Time…** repair |

- **NewWorld slot templates & migration:** `.sheepvm/prefs` stores user settings (RAM, display,
  networking, persistent NVRAM home) with no `disk` line. ROM discovery selects
  `newworld-native-product-v02xx` or `newworld-legacy-product-v02xx`; `sheepstation-core` validates
  and extracts ROM and optical/target paths (preserving spaces) without enabling term-dump watchdog,
  guest-clock/PM4 tracing, ROM leniency, or forced JIT diag logs on ordinary runs. Legacy/imported
  NewWorld prefs migrate on first load (keeping one manifest media source, dropping `disk`/`cdrom`,
  and backing up `prefs.pre-newworld-migration`).
- **Managed prefs & graphics policy:** Release `newworld-e2e*` profiles keep pinned ROM/System
  arms (using the asset registry for ROM/optional Trampoline overrides without altering product
  selection). Managed prefs materialize required ROM, machine, boot-driver, 32-bit-display,
  headless-host-GUI, and CD-driver settings while keeping user prefs (RAM, display size, networking,
  AppleTalk startup, sound, idle wait, NVRAM, `mousegrabscale`) and seeding missing defaults
  (`Full Available Resolutions`, `Follow Window Size` on for new SheepStation Display Macs /
  preserved on migration / forced off for R100). SheepStation Display, ATI Rage 128 Pro, and
  Standard Display apply or clear their device/aperture/AGP/execution gates together so partial
  overrides cannot leak. Read-only PM4 tracing stays off unless requested by test profiles or
  Diagnostics.
- **Bundling, native launch, and shutdown:** Since RC4 (`#98 1A-1B`), production `.app` bundles
  launch `SheepStation Machine.app` directly from Rust (`sheepstation-core`) with zero bundled
  Python or wrapper scripts (never Apple ROM/media). Release builds (`pnpm build:release`)
  bundle `SheepShaver` inside `SheepStation Machine.app` + its GPLv2-clean dylib closure (`SDL3`,
  `libvdeplug`) alongside `Contents/MacOS/unar` and `Contents/MacOS/mcp-stdio-bridge`; dev builds
  (`pnpm build`) resolve `SheepShaver` via [Engine selection](#engine-selection-and-the-engine-marker).
  Logs stream to `.sheepvm/last_run.log` and Inspector. **Force Stop** sends `SIGTERM` to the owned
  process group, then `SIGKILL` if the same run is still alive after 15 seconds, and holds VM
  registration until the process exits; use guest **Special →
  Shut Down** for clean NewWorld power down. OldWorld sends `SIGUSR1` directly. Active runtime
  noVNC/VNC port reservation is retired with the Native SDL3 Console cutover (`#3815`).

### Feature internals

- **Inspector window** (🔬, Expert mode) — per-Mac DevTools-style window (`inspector-<slug>-<hash>`)
  with 6 panels: Overview (guest state + JIT gauges), Timeline (events + session replay sparklines),
  Log (emulator stderr), Registers (GPR/SPR snapshot + change highlighting), Memory (hex+ASCII
  dump), and Debug (RPC controls for input lockout, frameskip).
- **Acknowledgements & quit guard** — `Help → Third-Party Acknowledgements…`
  (`src-tauri/src/acknowledgements.rs`, `src/shared/acknowledgements.ts`) renders bundled licence
  notices offline; `Cmd+Q` (`app.quit` → `confirmAndQuitWithRunningMacs`) prompts before quitting
  while Macs are running while closing the Library window keeps active Macs alive in the Dock.
- **Session recording & C2.0 RPC** — captures events/stats/snapshots to `.sheepshaver-profile`
  over a bidirectional Unix domain socket IPC (<16 ms latency) for live register dumps, memory reads,
  stats queries, and instant control toggles.
- **Prefs bridge & VM lifecycle** — round-trip parser (preserves comments, `K`/`M`/`G` suffixes),
  multi-VM supervision, target-correct `SIGUSR1`/`SIGTERM` shutdown, running polling.
- **Styling & Accessibility** — restrained host-utility styling, labelled primary actions, 40 px
  controls, keyboard/menu navigation, ARIA roles, focus-visible styles, and responsive containment to
  `640×560` minimum.
- **App-to-engine settings.** **Mac Memory**: Follow Mac OS writes no variable, **On** writes
  `NS_M18_GUEST_VM_OFF=0`, **Off** writes `NS_M18_GUEST_VM_OFF=1`. **SheepSSL**: Automatic stores
  no `sheepssl` key, so the engine default applies (on in release builds since `#3757`); On and Off
  store `sheepssl on` / `sheepssl off`. An engine built without `--with-sheepssl` shows the setting
  as unavailable (`pnpm build:release` builds with it). **PDF Printer**: stores `printer on` /
  `printer off` and optional `printer_dir <path>` in prefs, plus `printer_open_preview` in
  `profile.json`; gated on `NewSheep-Engine-Capability/printer/1` and `ether slirp`, with an
  output-folder `kqueue` watcher while the Mac runs. Quiet shutdown mutes host audio while the
  Power beep is dismissed (`NS_QUIET_SHUTDOWN=0` keeps the beep; `#2560`, `#2561`).
- **Windows and devices.** The Mac window is the `SheepStation Machine.app` helper running the
  native SDL3 display window (`@novnc/novnc` and the Console WebView are retired). Setup
  Assistant 600 × 660 (min 560 × 540); Mac Settings 780 × 740 (min 700 × 460, 40-pt inventory rows).
  ATI Rage 128 Pro is PCI `1002:5046 / ATY,Rage128Ps`; Radeon R100 models `1002:5144 /
  ATY,Rage6ag`. Legacy combined-disk Macs replace an exact known legacy generated ATA driver via
  a verified copy-on-write clone, retiring its StartLib timeout. Host-call Ethernet measurements are
  in the [spike report](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/ETHERNET-NDRV-SPIKE.md).
- **Work Disk HFS+ naming verification:** Verified 2026-10-09 (`f7a432875` + HFS+ repair): all 6
  packaged dialog cases passed (long-name roundtrip, colon-rename cancel, late refusal leaving image
  intact, stale-disk refusal, retained retry); host-only test does not establish Finder display
  names or app launch ([behaviour](README.md#work-disks-and-software-library-titles)).

## Guest Tools disc internals

What users see is in the [user guide](README.md#guest-tools); release packaging of the disc is
under [Packaging, licences, and limits](#packaging-licences-and-limits).

**Unified 16 MiB immutable disc (`guest_tools.rs`, `sheepstation-disc/`).** Release bundles ship
one immutable 16 MiB (`8,192 x 2,048`-byte optical sectors) APM+HFS CD bundle under
`Contents/Resources/sheepstation-disc/` (falling back to `SheepShaver/build/sheepstation-disc/` in
checkout dev builds) containing `guest-tools.json`, `guest-tools-bundle.json`, `upgrade-disc.json`,
`upgrade-disc-pin.json`, and `sheepstation-disc.img`. The shipped manifest declares zero `"host"`
placeholder files, so there is zero host-side file patching of CA bytes, fingerprints, or time-zone
files on the release disc:

- **SheepSSL CA and fingerprints:** `Install Certificate` and the browser HTML launchers
  (`install-in-netscape.html`, `install-in-internet-explorer.html`) fetch directly from
  `http://10.0.2.2:4430/sheepssl-ca.crt` (the dead local `SheepStation%20CA.crt` link is removed).
  `SheepStation Setup` checks live SheepSSL readiness via `0xfe67` `[SHEEPSTATION-SETTINGS]status`
  (`NS_GS_FLAG_SHEEPSSL_EFFECTIVE`), and `SheepShaver/src/sheepssl/sheepssl_guide.h` renders live
  SHA-1 (`TBSCertificate`) and MD5 (DER) fingerprints on `http://10.0.2.2:4430/`.
- **Live host queries (`0xfe67`):** `guest_settings_bridge.cpp` serves register-only,
  zero-guest-RAM-write queries for `[SHEEPSTATION-SETTINGS]capability` (`NS_GS_CAP_FLAG_ENHANCED`),
  `timezone` (`NS_GS_TZ_HEADER`), and `tzname:<0..2>` (`NS_GS_TZNAME_HEADER`) from live engine
  state and `tzset()`/`localtime_r()`.

The app stages content-addressed copies into `~/Library/Application Support/SheepStation/guest-tools/`
from the verified template (`current.json` stamp recording `disc_version`, component versions, and
`template_sha256`), keeping any older disc still held by a running Mac until ejected. Nothing is
mounted on the host, and users need no hfsutils. (`guest_tools.rs` retains `fill_template` only for
synthetic/test manifests with `"host"` placeholders.)

**Per-Mac update tracking (`guest_tools_seen`) and dual-driver insertion.** Each Mac profile stores
`guest_tools_seen` (`disc_version` and the per-component `version` map last inserted for that Mac).
When a newer app bundle ships a higher `disc_version` or any new/upgraded non-opt-in component
compared to `guest_tools_seen` (unseen Macs never show an update banner), `guest_tools::status` sets
`update_available = true`, listing `updated_components` and setting `holding_older_disc` if the
Mac's drive still holds an older disc image. The UI surfaces this as **Insert SheepStation Disc**
(**Insert SheepStation Disc (Update Available)** when newer) in the Optical Drive menu and an
**Update available:** cue in **Mac Settings -> CD/DVD**. On Coherent NewWorld Macs (excluding New
Classic), `commands/optical.rs` inserts ATAPI-first (`atapi0`) when slot 1 is free and falls back
to a transient read-only `.Disk` companion when slot 1 is occupied (blocking Snapshot/Suspend while
attached, including `hle_disk_0`, while content-addressed `atapi0` retention under
`<mac_dir>/snapshot-optical/<sha256>.img` preserves Hibernate/Resume across app updates).

**Manifest, wizard metadata, and `Guest Tools Index`.**
[`SheepShaver/tools/guest-tools/guest-tools.json`](../SheepShaver/tools/guest-tools/guest-tools.json)
(schema `sheepstation-guest-tools/1`, volume name `"SheepStation"`) defines the Guest Tools side of
the disc:

- Top-level `wizard` (`SheepStation Setup` / `setup-guest-tools` / `APPL` / `NSGT`) places the
  context-aware setup launcher at the disc root alongside `Read Me`, `Applications/`,
  `OS Upgrades/`, and the 17 flat Guest Tools component folders (grouping under `Guest Tools/` is
  deferred to Stage 4 polish).
- Each component defines `id`, `name`, `version`, `description`, `folder` (31-character HFS limit),
  optional `instructions` and `guide_url`, optional `applies_when` (`sheepssl-on`, `printer-on`,
  `hosted-opengl-display`) with `not_applicable_note`, and `files` (each with `name`, `type`,
  `creator`, and `source` or `artifact`, with `"host"` + `reserve_bytes` reserved for synthetic
  tests).
- Components participating in the wizard set all four wizard fields: `wizard_order` (integer
  `>= 1`, sorted by `(wizard_order, id)`), `wizard_default` (`bool`), `wizard_entry` (file name in
  that component's folder), and `wizard_mode` (`"run"` to wait cooperatively until the launched
  tool quits, or `"interactive"` to launch the tool and prompt the user with **Next** / **Stop
  Wizard** before continuing).
- From those fields, `make-guest-tools-disc.py` generates the root-level `Guest Tools Index`
  (`TEXT`/`ttxt`, hidden from Finder with `hattrib +i`, schema `SHEEPSTATION-WIZARD/1`,
  `DISC_VERSION=<n>`, `TOOLS_DIGEST=<sha256>`, followed by
  `ITEM|<order>|<default>|<mode>|<id>|<name>|<folder>|<entry>|<applies_when_or_->|<summary>` lines).
  `setup_guest_tools.c` dynamically allocates up to `kMaxWizardItemsCap = 256` entries with a
  scrollable Appearance list box and enforces `gt_boot_volume_is_writable()` on locked CD boots.
  Disc 10+ allows 120 printable characters per summary. Optional icon mappings in the launcher
  CMake file generate both the lookup table and the small Finder resources.

**Zero AutoStart and cooperative restart.** The unified disc keeps HFS boot-block bytes `106..122`
strictly zeroed (no QuickTime CD AutoStart request and no duplicate hidden `Start Setup` binary,
which would collide with Apple's `Mac OS Install` during two-disc setup) and sets HFS MDB
`drFndrInfo[2] = 2` so Classic Finder natively opens the CD root window on mount.

In `SheepStation Setup`, the wizard waits for each restart-capable child to quit. After a successful
change the child sends an `NSGT/rReq` Apple event to its launcher. The wizard verifies the sender
against the process it is waiting for and acknowledges the request. The summary combines requests
and sends Finder a restart event only on an explicit click. Standalone tools retain local
instructions.

**Multi-artifact Retro68 builds.** `make -C SheepShaver guest-tools-launcher` builds all PowerPC
CFM targets in [`guest-tools-launcher/CMakeLists.txt`](../SheepShaver/tools/guest-tools-launcher/CMakeLists.txt)
inside the pinned Retro68 Docker image (`SheepShaver/build/guest-tools/launcher/*.bin`, never
committed). `make-guest-tools-disc.py --release-bundle --with-os93` (accepting `--artifact-dir DIR`
and `--guest-installer`, or building `os93-installer` automatically) maps every manifest
`artifact` ID across `components` and `wizard`, resolves pinned `SheepStation-Apps` binaries
(including `SheepBatchImage`), checks each MacBinary header, builds the unified 16 MiB
`sheepstation-disc.img`, writes `guest-tools-bundle.json`, `upgrade-disc.json`,
`upgrade-disc-pin.json`, `guest-apps-bundle.json`, `NOTICE.txt`, and `guest-apps-NOTICE.txt` into
`SheepShaver/build/sheepstation-disc/`. `build-release.sh` runs `make guest-tools-launcher` followed
by `make-guest-tools-disc.py --release-bundle --with-os93 --artifact-dir "$PWD/build/guest-tools/launcher"`
(or accepts `NS_GUEST_TOOLS_LAUNCHER_DIR`; single-file `NS_GUEST_TOOLS_LAUNCHER` is rejected), and
`package-release.py` verifies every artifact's resource fork, `Guest Tools Index`, `SheepStation
Setup`, `:OS Upgrades:Install SheepStation OS`, `:Applications:SheepBatchImage`, zero AutoStart,
`drFndrInfo[2] = 2`, and zero `shlb`/`OpenGLLibrary` before staging
`Contents/Resources/sheepstation-disc/` and `Contents/Resources/Licenses/sheepstation-disc/`.

**Programs from SheepStation-Apps.** Some programs on the disc (including Guest Tools apps and
pinned `disc_apps` such as `SheepBatchImage`) are built in
[SheepStation-Apps](https://github.com/khawkins98/SheepStation-Apps) and arrive as one verified
bundle. [`sheepstation-apps-disc.lock.json`](../SheepShaver/tools/guest-tools/sheepstation-apps-disc.lock.json)
pins its content hash and `disc_apps` metadata, and [`guest_apps.py`](../SheepShaver/tools/core/guest_apps.py)
resolves the programs. They are built with that repository's compiler, not the one pinned here.
`make guest-tools-launcher` uses the bundle at the absolute path in `NS_GUEST_APPS_BUNDLE`, or else
the cache in `~/Library/Caches/SheepStation/guest-apps/`. If neither has it, the error prints the
commands that build and cache it. Nothing is downloaded. The launcher directory keeps a copy of the
bundle, so a cached `NS_GUEST_TOOLS_LAUNCHER_DIR` older than the lock is refused.

To take a new bundle, build it in SheepStation-Apps, copy `version`, `content_sha256`,
`shared_headers`, any updated `disc_apps` entries, and the source `commit` from its `bundle.json`
to `sheepstation-apps-disc.lock.json`, run `make -C SheepShaver guest-tools-launcher`, then review
`forks.json` as below. The commit must be one that others can fetch.

[`shared-headers.json`](../SheepShaver/tools/guest-tools-launcher/shared-headers.json) pins the
headers SheepStation-Apps copies from here. After editing any of them, update its hash, raise
`version`, run `guest_contract.py --sync` in SheepStation-Apps, and pin a bundle rebuilt there.

**Optional runtime unified disc channel and artwork.** Optional private or downloaded 16 MiB
unified `SheepStation` discs are validated by `guest_tools::check_updates_disc` (`update_cache.rs`
enforces `MAX_UNIFIED_DISC_BYTES = 16 MiB`; see
[`../docs/dev/STATION-DISK.md#private-full-disc-channel`](../docs/dev/STATION-DISK.md#private-full-disc-channel)),
keeping emulator-only and dev builds independent of any Apps checkout. `SheepStation` builds never
require a `SheepStation-Assets` checkout.

### Add a Guest Tools component

To add a component, add its manifest entry and files, bump its `version` (and `disc_version` when
the disc layout changes), and rebuild with `make -C SheepShaver guest-tools-launcher` (if it adds
or changes a Retro68 binary, also registering the artifact in `ARTIFACT_FILENAMES` and `NOTICE.txt`)
followed by `python3 SheepShaver/tools/core/make-guest-tools-disc.py --release-bundle --with-os93`.
The app needs no Rust or UI change unless the component introduces a new `host` generator or
`applies_when` check, which must be added to both `make-guest-tools-disc.py` and `guest_tools.rs`.
Development builds pick up `SheepShaver/build/sheepstation-disc` automatically
(`NS_GUEST_TOOLS_BUNDLE` overrides).

### Review Guest Tools payload changes

Many helpers share the Finder codes APPL/NSGT. The release builder and packager use
[reviewed fork hashes](../SheepShaver/tools/guest-tools-launcher/forks.json) to distinguish
them. The builder checks inputs before creating the template and reads both forks back from
HFS. Packaging checks the template against this checkout’s manifest and fork hashes, even
when a cached bundle has a matching receipt. It also regenerates the wizard index from
the release manifest and artifact hashes to check which program each choice launches.
Standalone development discs (`--out`) can use
experimental binaries. Custom manifest templates are also available for tests.

Release packaging checks the original forks, then fixes the MacBinary creation and
modification dates in memory before staging and hashing. The fixed build epochs match
the published RC2 helpers so an unchanged rebuild keeps the installed update digest.
The bundle records SHA-256 values of these normalized MacBinary inputs. Cached files
stay untouched. Keep the epochs fixed when reviewing new payloads.

When changing a launcher or icon, build twice from clean sources in the pinned Retro68 image.
From the repository root, run these commands for each build.

```bash
make -C SheepShaver guest-tools-launcher
python3 SheepShaver/tools/core/make-guest-tools-disc.py --print-fork-pins > candidate.json
diff -u SheepShaver/tools/guest-tools-launcher/forks.json candidate.json
```

Compare the two candidate files. MacBinary timestamps and header CRC can change, while both
fork hashes should repeat. Review every changed entry against the intended source edits.
A small icon can also change the setup wizard. Copy the reviewed candidate over `forks.json`,
remove the temporary candidate and rebuild the release bundle. Commit the pins alongside the
source change. Never generate pins from a cache or as part of release packaging.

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
source-text assertion broke when the renderer moved and let a Follow Window Size regression ship
(shown On where the emulator ignored it). The gate is therefore two-sided:

| Gate | Runs | Catches |
|---|---|---|
| `pnpm test:unit` | needs `pnpm install` | the rule itself being wrong |
| `SheepShaver/tools/tests/test_video_mode_policy.py` (`make test-sheep`, stdlib-only) | anywhere | a renderer re-deriving the rule for itself, and the vitest suite going missing |

The Python check enforces two rules: every read goes straight to a policy function, **and** each
policy call stands alone (one pref key, no `||`/`&&`/ternary, preventing combined-condition bugs).

**Rust `TransitionLease` tests run isolated.** Both `pnpm test` (`--test-threads=4` by default) and
multi-threaded Linux CI run parallel test workers where a concurrent fork can hold a close-only
lease's FD open until `exec`, causing `EAGAIN`. Put test bodies in an
`#[ignore]`d `*_isolated_worker` invoked by `manifest_store::test_run_isolated_fork_control`.
`pnpm check:lease-isolation` (in `pnpm check` and Linux units) runs
[`tools/check_rust_lease_isolation.py`](../tools/check_rust_lease_isolation.py), failing bare lease
tests; reviewed exceptions (with reasons) live in
[`tools/rust-lease-isolation-allowlist.tsv`](../tools/rust-lease-isolation-allowlist.tsv) (source-based,
so indirect helper calls still require review).

Offline runner: `make -C SheepShaver test-siliconsheep-unit`. `make test-all-offline` runs it when
`node_modules` exists and prints a loud `SKIPPED` banner otherwise (never a false pass on a fresh
clone).

**SheepSSL in app-launched e2e lanes.** App launches drop `NS_SHEEPSSL`, so app-launched e2e lanes
pin the per-Mac SheepSSL setting with
`SheepStation --acceptance set-sheepssl --library L --id ID --choice off`, or with
`"sheepssl": "off"` in a create request.

### Look at it

```bash
pnpm build:ui-test                                  # once
./test/webview/run-tour.sh                          # first-run surfaces (empty library)
./test/webview/run-tour.sh --all-states             # assets-free smoke fixtures + running Mac states
./test/webview/run-tour.sh --seed-from <library>    # populated surfaces (APFS clone)
```

The **surface tour** exercises every screen (empty library, wizard, Mac Library, actions menu,
Help, all 16 user Mac Settings sections plus App Settings including UnClassic Linux Runtime) in the
packaged WKWebView and writes screenshots +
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

1. Open two running Mac windows: put A on a secondary display, B on primary, close A, disconnect the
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

### Historical NewWorld baseline and acceptance gates

The first verified SheepStation NewWorld envelope was narrow: Apple Silicon macOS, profile
`newworld-e2e`, pinned `v02.27` Mac OS ROM 9.0.1, and pinned Mac OS 9.2.1 media in
[`newworld-921.toml`](../SheepShaver/tools/baselines/newworld-921.toml). It passed five
Finder/input/clock/shutdown lifecycles, a writable persistence/reboot test, and a 34m50.077s
physical interaction soak.
This diagnostic arm remains pinned (ordinary boots use
[automatic selection](README.md#automatic-newworld-rom-selection)) and does not qualify other pairings, host
architectures, or broad software. It boots through a disposable locked ATA wrapper (proving bounded
durable writes) and corrected memory presentation (`255.9 MB` built-in, `29.4 MB` used, `226.4 MB`
unused under 256 MiB). **Force Stop** is host termination; **Special → Shut Down** is the verified
power path.

Packaged gates: `make e2e-siliconsheep-install` (alias `e2e-siliconsheep-native-install`) and
legacy `make e2e-siliconsheep-combined-compat` (fresh 9.2.2 installer + blank target → **Finish
Installation…** → two consecutive same-PID Restarts → Power Down with System-folder discriminator;
legacy exit-75 relaunch and `NS_NEWWORLD_RESTART` are retired).

The current independent-window workspace (Mac List, Setup Assistant, Mac Settings, lower strip)
supersedes the historical settings drawer, striped headings, and bevelled controls.

## Relation to SheepShaver

SheepStation is a sibling GUI wrapper, not a replacement: standalone `SheepShaver` + text prefs
remain intact, and emulator-side patches (IPC socket, EmulOps) go into `SheepShaver/` and the main
`CHANGELOG.md`.

**Naming and components:** **SheepStation** is the public name for both the macOS app and its
SheepShaver-derived engine (`NewSheep` is the internal codename kept in `NS_*`/`ns-*` names and
history); see [the project glossary](../docs/GLOSSARY.md#the-project-and-its-tools).

### Licence

SheepStation is licensed under the GNU GPL, version 2 or (at your option) any later
version (`GPL-2.0-or-later`), the same terms as the emulator. [`COPYING`](COPYING) here is a copy of
the root [`../COPYING`](../COPYING); copyright notices are in [`../COPYRIGHT`](../COPYRIGHT)
and the people to thank are in [`../CREDITS.md`](../CREDITS.md).

### Inspiration for the Software Library

The **Insert Software** flow (`.sit`/`.hqx`/`.zip`/folder → mountable media; seeded catalogue) was
inspired by Mihai Parparita's [infinite-mac](https://github.com/mihaip/infinite-mac) "Outside World"
ergonomics, with no code reused — SheepStation builds an independent `unar` + native macOS HFS+ +
content-addressed cache pipeline. See [`docs/FORK-ECOSYSTEM.md`](../docs/FORK-ECOSYSTEM.md) for the
macemu fork landscape (including `mihaip/macemu`).

`hfsutils` is not globally retired: Work Disks, Exchange Disks, and Library copies in
`SheepStation.app` use native Rust HFS+ helpers (`sheepstation-core`), while CLI `sheep stage` uses
`SheepShaver/tools/native-hfsplus.py`, and diagnostic/oracle media preparation (`qemu-rig.sh`,
`ss-rage128ps-game-census.py`, `run_newworld_workload.py`, `run_modifier_fidelity.py`), e2e/test
fixtures, and the legacy HFS-only `install-hfs-tree.py` (with
[`HOST-SIDE-MAC-SOFTWARE-INSTALL.md`](../docs/dev/HOST-SIDE-MAC-SOFTWARE-INSTALL.md)) still use HFS
Standard via hfsutils.
