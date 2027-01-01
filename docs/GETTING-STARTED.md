# Getting started, by tier

> **Status:** Active · **Created:** 2026-10-19
> **Why this doc exists:** a newcomer should be able to tell, before installing anything, what
> each kind of work needs. Each tier lists exactly what to have and which commands to run.

SheepStation never ships Apple ROMs or Mac OS media. The tiers below differ in what **you** supply:

| Tier | You supply | Who it is for |
|---|---|---|
| [1. Build and offline tests](#1-build-and-offline-tests) | Nothing proprietary | Every contributor |
| [2. Run Mac OS 9.2.2](#2-run-mac-os-922) | A universal Mac OS 9.2.2 installer image | Users of SheepStation or `sheep boot` |
| [3. `make e2e` and the golden journey](#3-make-e2e-and-the-golden-journey) | The same installer, a logged-in GUI session, ~4.3 GiB free | Contributors touching boot, install, lifecycle or the app |
| [4. Advanced and maintainer tiers](#4-advanced-and-maintainer-tiers-optional) | Older ROMs, other installers, maintainer test disks | Optional. Not needed to contribute |

**`sheep doctor` is the readiness check for every tier.** From `SheepShaver/`, run `make doctor`
(the same as `tools/sheep doctor`). It reports configure state, build freshness, linked
libraries, each declared asset, and which test tiers this machine can run. Every failure prints
its remedy. Run it first on a fresh clone or worktree, and again whenever something refuses.

## Toolchain

The [`Brewfile`](../Brewfile) at the repository root lists the Homebrew packages. Some tools come
from elsewhere:

| Need | How | Used by |
|---|---|---|
| Xcode Command Line Tools | `xcode-select --install` | Compiler, `make`, `git`: every tier |
| Homebrew packages | `brew bundle --file=Brewfile` from the repository root | Build, tests, tooling (each line says why) |
| Node 26 and pnpm | `node@26` from the Brewfile (CI uses 26), or your own Node manager; install corepack (`npm install -g corepack` or `brew install corepack`, since Node 26 no longer bundles it) and run `corepack enable` in `SheepStation/`, which uses the pnpm version pinned in `package.json` | SheepStation, `make e2e-smoke`, golden journey |
| Rust (stable) | [rustup](https://rustup.rs) | SheepStation's Tauri backend, and the native NVRAM creator the 9.2.2 `make e2e*` lanes need |
| Python 3.11+ | `python3` on `PATH` (CI uses 3.12), for example `brew install python`. The Command Line Tools' `/usr/bin/python3` is 3.9 and too old: `sheep` stops with `sheep: needs Python 3.11 or newer, found 3.9.x ...` and prints the fix | `sheep`, gates, the e2e venv that `make` creates |
| capstone Python bindings | `python3 -m pip install capstone` (optional) | Disassembly and diagnostic tools only |

To see what is missing without installing anything, run
`HOMEBREW_NO_AUTO_UPDATE=1 brew bundle check --file=Brewfile --verbose --no-upgrade`. Without
`--no-upgrade`, `check` also fails on formulae that are installed but merely outdated, and names
them as if they were missing. Without `HOMEBREW_NO_AUTO_UPDATE=1`, Homebrew may auto-update
first and, after an update, start reinstalling formulae: on 2026-10-20 a plain `check` began
reinstalling `pkgconf`, so it was not read-only.
It reports `node@26` as missing even when a Node 26 from nvm or fnm is already on `PATH`; that
line is safe to ignore in that case. `tesseract` is only for maintainer test runners; skip it if
you like.

New to the project's vocabulary (v02.28, NewWorld, `iso-922`, golden path, UNMEASURED)? The
[glossary](GLOSSARY.md) explains each term in a line.

## 1. Build and offline tests

**Needs:** the toolchain above. No ROM, no Mac OS media, no guest boot.

<a id="configure-and-build"></a>
This block owns the exact `configure` flags and the shared-ccache setup (the root README links
here rather than repeating them). Install Xcode Command Line Tools (`xcode-select --install`), then
from the repository root:

```sh
brew bundle --file=Brewfile
cd SheepShaver/src/Unix
NO_CONFIGURE=1 ./autogen.sh
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
  --without-gtk --without-x --without-esd --with-vdeplug \
  CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib \
  CC="$PWD/../../tools/ns-ccache gcc" CXX="$PWD/../../tools/ns-ccache g++"
cd ../..                  # SheepShaver/
make build
make doctor
```

On macOS, `./configure` enables the SheepSSL HTTPS bridge (`--with-sheepssl`) by default, reusing
or building the pinned static GnuTLS stack under `~/Library/Caches/SheepStation/sheepssl-deps/`.
Pass `--without-sheepssl` to omit it; see
[`SheepShaver/src/sheepssl/README.md`](../SheepShaver/src/sheepssl/README.md).

**Configure and compile-cache details:**

- `autogen.sh` requires the `SheepShaver/src/Unix` working directory. A failed generator stops setup
  with a nonzero status (including with `NO_CONFIGURE=1`); fix the reported failure before running
  `configure` or building.
- **Re-run `autogen.sh` and `configure` whenever `configure.ac` or a `Makefile.in` changes** (common
  after `git pull`). The build refuses rather than producing a stale binary
  (`FATAL: Makefile.in/configure.ac is newer than the configured Makefile`); remove
  `SheepShaver/src/Unix/obj` and re-run from the repository root.
- **Shared compile cache (`ns-ccache`).** Passing `CC="$PWD/../../tools/ns-ccache gcc"` and
  `CXX="$PWD/../../tools/ns-ccache g++"` routes compiles through
  [`SheepShaver/tools/ns-ccache`](../SheepShaver/tools/ns-ccache) (`brew install ccache`; falls back
  to the compiler directly if `ccache` is absent). Unlike plain `CC="ccache gcc"`, `ns-ccache` sets
  `CCACHE_BASEDIR` to the checkout root and disables directory hashing so worktrees share one cache
  even with `-g` debug info (note that cached debug info can name the worktree that first compiled
  an object). `sheep doctor` reports `compile-cache`, and `ccache -s` shows the hit rate. The native
  NVRAM creator (`make -C SheepShaver nvram-creator`) uses a separate content-keyed cache rather
  than a shared `CARGO_TARGET_DIR` (see [TESTING.md](TESTING.md#native-nvram-on-the-ordinary-922-lanes)).
- **Rust compile cache (`sccache`).** `brew bundle --file=Brewfile` also installs `sccache`
  (optional; `brew install sccache`). `SheepStation` Cargo scripts
  ([`SheepStation/tools/with-sccache.sh`](../SheepStation/tools/with-sccache.sh)) enable
  `RUSTC_WRAPPER=sccache` automatically when `sccache` is on `PATH`, falling back to uncached
  builds when absent. `sheep doctor` reports `rust-compile-cache`, and `sccache --show-stats` shows
  the hit rate.
- **Video backend (SDL3 only).** `configure` uses **SDL 3.x** (`sdl3`
  pkg-config module; `brew install sdl3`, tested with `3.4.10`). SDL3 is boot-verified: it links
  `libSDL3.0.dylib`, and Mac OS 8.6 boots to Finder (verified 2026-06-04). There is no
  SDL2 fallback: `configure.ac` offers only `--with-sdl3`. Report display issues.
- **VDE.** `--with-vdeplug` (default yes) needs `vdeplug` (`brew install vde`). If `configure`
  reports `VDE support ...... : no`, pass `CPPFLAGS=-I/opt/homebrew/include
  LDFLAGS=-L/opt/homebrew/lib` (already in the block above). VDE use is in the
  [User Handbook](../SheepShaver/docs/USER-HANDBOOK.md#vde-virtual-distributed-ethernet).
- **Emulator-only rebuilds.** After configuring, `make -C SheepShaver build-ss` rebuilds only the
  emulator; `make -C SheepShaver build` also builds the ROM harness. The recommended standalone
  `--without-gtk` build has no in-app preferences UI — use SheepStation, `sheep boot`, or edit
  `~/.sheepshaver_prefs`.
- **Companion repositories (`SheepStation-Apps`, `SheepStation-Assets`).** Emulator-only and
  offline dev builds need neither checkout. Only Guest Tools disc and release packaging
  (`make -C SheepShaver guest-tools-launcher`, `SheepStation/tools/build-release.sh`) requires the
  offline `SheepStation-Apps` bundle pinned in
  [`SheepShaver/tools/guest-tools/sheepstation-apps-disc.lock.json`](../SheepShaver/tools/guest-tools/sheepstation-apps-disc.lock.json)
  via `NS_GUEST_APPS_BUNDLE` or `~/Library/Caches/SheepStation/guest-apps/` (see
  [`SheepStation/DEVELOPMENT.md#guest-tools-disc-internals`](../SheepStation/DEVELOPMENT.md#guest-tools-disc-internals)).

Then the offline tests, from `SheepShaver/`:

```sh
make test-jit             # differential JIT gate; expect score=100
make test-all-offline     # JIT plus tooling, policy and harness gates

npm install -g corepack   # once on Node 26 (or: brew install corepack)
cd ../SheepStation && corepack enable && pnpm install && cd ../SheepShaver
make e2e-smoke            # typecheck, units, Rust suite, packaged surface tour
```

`test-all-offline` runs the SheepStation units only when `pnpm install` has been done, and says
so when it has not. `e2e-smoke` needs a logged-in GUI session for the surface tour, and briefly
opens SheepStation windows on your desktop. Its first run compiles the Rust backend twice (test
and release profiles), which took about five minutes on the maintainer's Apple Silicon host; later runs reuse that.

Rough times measured on a busy Apple Silicon host (2026-10-19), for planning: configure under a
minute, `make test-jit` about three minutes, `make test-all-offline` about twelve. A first
`make build` without a warm compile cache was not timed. Early in `make test-jit` (and so in
`test-all-offline`), the icount stage prints `score=99` and `fail=5` just before
`ICOUNT-GATE PASS`: those five are declared exclusions, not failures. Trust the stage's verdict
line. The `score=100` that counts is the last one, under `JIT<->Interpreter Equivalence
Harness`, and `make` exits 0.

Which of these your change must pass is set by
[CONTRIBUTING.md, "Build and gate selection"](../CONTRIBUTING.md#build-and-gate-selection).
[`TESTING.md`](TESTING.md#test-tiers) says what each tier proves.

## 2. Run Mac OS 9.2.2

**Needs:** a universal Mac OS 9.2.2 installer image (logical asset `iso-922`). You do **not**
need a ROM file: the v02.28 Mac OS ROM is read from the installer. Where to find the installer,
and how it is verified, is on [INSTALLER-MEDIA.md](INSTALLER-MEDIA.md).

**SheepStation (the app).** Build it as its [developer guide](../SheepStation/DEVELOPMENT.md#build-the-engine-and-development-app)
describes (`make build-ss`, then `pnpm install && pnpm build` in `SheepStation/`), open the app,
choose **New Mac → Mac OS 9.2.2**, and select the installer. The app checks the
ROM inside it before creating anything.

**SheepStation with a built-in engine.** `pnpm build:release` instead of `pnpm build` makes an
arm64-only (Apple silicon; no Intel or universal build) app carrying its own SheepShaver,
libraries and native launcher (no Python runtime), so it opens to **No Macs yet** and runs
without a checkout, Homebrew, or Python. Its minimum macOS comes from the newest
`minos` among bundled binaries (macOS Tahoe 26.2 as of release packaging), and license notices live
in `Contents/Resources/Licenses/`. Because pre-release builds are ad-hoc signed rather than
notarized with a Developer ID, macOS quarantines downloaded copies and blocks the first double-click
with **"SheepStation.app" Not Opened** — follow the [Gatekeeper steps](../SheepStation/README.md#opening-a-downloaded-release-app-gatekeeper)
(packaging details: [Release app with a built-in engine](../SheepStation/DEVELOPMENT.md#release-app-with-a-built-in-engine)).
A release build needs a release tag, given as `NS_RELEASE_TAG` (for example `v1.0.0-rc.4`), and a
GPL source offer that resolves (checked before the engine build so a missing tag or offer fails in
seconds). To test a downloaded copy on a second, clean Mac, follow
[dev/RELEASE-CLEAN-MAC-TEST.md](dev/RELEASE-CLEAN-MAC-TEST.md).

**Standalone `sheep boot`.** Put the installer where the launcher finds it: either copy or symlink
it to `assets/macos-922-universal.iso` at the repository root, or set `NS_SHEEP_ISO_922=/path/to/it`.
Then, from `SheepShaver/`:

```sh
make doctor               # iso-922 should resolve
make boot                 # = tools/sheep boot; boots the installer read-only with its own ROM
```

Adding `--env`, `--target` or other custom inputs to `sheep boot` requires an explicit `--profile`
(for this path: `--profile newworld-native-product-v0228 --optical <installer.iso>`); without one the
launcher refuses rather than silently choosing the 9.2.1 diagnostic rig.

With only the 9.2.2 installer, `make doctor` ends `READY`. The advanced and maintainer-only
assets in the manifest (other ROMs, 9.0.4/9.1/9.2.1 media, research disks) are optional and
appear as one grouped warning, not as failures. Every warning names its remedy. One exception
looks like a failure but is not: under **Test tiers**, `[FAIL] [boot] variations — needs
rom-oldworld` means only that the advanced variations cannot run; it does not change `READY` or
the exit status. Likewise `[FAIL] [boot] e2e — needs nvram-creator` does not change
`READY`: it means the native NVRAM creator is not built yet, which only the tier 3 lanes need
(see [tier 3](#3-make-e2e-and-the-golden-journey)).

**`make boot` opens a native SDL3 window by default unless hidden by `NS_SDL_HIDE_WINDOW=1`.**
It runs until the profile's timeout (240 s), then exits with status 124 and `TIMED_OUT=1`: that is
the normal end of a timed boot, not a failure. Its verdict file says `verdict=NONE` because a bare
boot registers no expectations. To watch the installer boot interactively (closing the window ends
the session):

```sh
make boot SHEEP_ARGS="--gui"                    # or: tools/sheep boot --gui
make boot SHEEP_ARGS="--gui --timeout 900"      # a longer session
```

To check that a boot reached the Finder without watching, run `make e2e` (tier 3).

`tools/sheep boot --optical /path/to/installer.iso` boots a specific image without staging it.
To boot supported media without modifying the source:

```sh
cd SheepShaver
tools/sheep boot --media /path/to/prepared-ata6.dsk
```

Automatic `--media` accepts bootable physical CDs or prepared ATA disks whose selected HFS partition
is physical APM index 6 (ATA6 copies preserve geometry and guest writability; CDs use the locked
compatibility wrapper; bare volumes are refused). With `--profile` omitted, `sheep boot` extracts
the admitted ROM from the selected boot volume (use `--rom FILE` for a validated manual override).
Run `tools/sheep profiles` to list named recipes (supported 9.2.2 first, advanced/legacy labeled).
[`assets/README.md`](../assets/README.md) gives the full lookup order (environment variable,
`assets/`, `~/.config/sheep/assets.toml`), and [`SheepShaver/tools/README.md`](../SheepShaver/tools/README.md)
documents source roles and partition limits.

**Direct executable vs. developer diagnostics:**

- The direct `./SheepShaver` binary in `SheepShaver/src/Unix/` reads `~/.sheepshaver_prefs` (written
  by `make setup` for the legacy OldWorld 8.6 path). Use it only for your own interactive,
  single-instance personal VM (`./SheepShaver` for JIT, or `NS_USE_JIT=0 ./SheepShaver` for the
  interpreter).
- For repository diagnostics, never kill SheepShaver by process name or reuse another run's writable
  disk — use `sheep boot --profile <name>` or `ss-slot-boot.sh` with an explicit `--profile` or
  `--prefs` (for example, the advanced 9.2.1 `heavy-baseline` diagnostic control:
  `SheepShaver/tools/sheep boot --profile heavy-baseline` or
  `SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --env 'NS_USE_JIT=0'`). See
  [`SheepShaver/tools/README-slots.md`](../SheepShaver/tools/README-slots.md).

## 3. `make e2e` and the golden journey

**Needs:** the same installer, a fresh build, a logged-in and unlocked macOS desktop (GUI
session), and for the golden journey the SheepStation frontend dependencies (`pnpm install`) and
free space for a new VM: a 4 GiB system disk plus 256 MiB headroom. `sheep doctor --require
golden` measures that space on the real destination.

```sh
cd SheepShaver
make e2e                  # 9.2.2 installer -> settled Finder -> authentic shutdown
tools/sheep doctor --require golden
cd .. && tools/gates.sh golden   # SheepStation create, install, Console, restart, close
```

⚠ **`make e2e` needs a clean checkout.** Its release baseline runs `git status` and treats any
modified or untracked file as dirty, so on a branch with uncommitted work it stops at once with
`INCONCLUSIVE: ... release baseline requires a clean source worktree` (exit 4). Commit your
change first (or move stray files out of the checkout), then run it. This is deliberate: the
result has to name the exact source that was built.

`make e2e` is the supported-path lifecycle on the read-only installer, well under a minute
(22 s on 2026-10-19 with the build already fresh).
`tools/gates.sh golden` runs the readiness check and then `make e2e-golden-path`, the full
first-user journey, which takes 10-20 minutes. Missing readiness is reported as UNMEASURED, not
as a pass.

`make e2e` also uses the v02.28 ROM as a file (`rom-newworld-922`). You do not stage it: when
no copy is staged, the tools take it from SheepStation's ROM cache or extract it from your
installer, and `sheep doctor` says which (`[from ROM cache]` or `[derived from iso-922]`).

**Native NVRAM creator.** `make e2e` and the other 9.2.2 lanes boot with native NVRAM on, the
product default. They need SheepStation's release binary
(`SheepStation/src-tauri/target/release/silicon-sheep`), which needs pnpm and Rust to build.
Without it a lane reports UNMEASURED and never PASS. `sheep doctor` reports it as
`[e2e] nvram-creator`: missing, stale (older than its Rust sources), or OK. The `e2e` line under
**Test tiers** lists it as a requirement. To build it on a fresh worktree, run
`make -C SheepShaver e2e-setup`, or by hand
`(cd SheepStation && pnpm install --frozen-lockfile) && make -C SheepShaver nvram-creator`.
[`TESTING.md`](TESTING.md#native-nvram-on-the-ordinary-922-lanes) lists the lanes.

**`make e2e-setup` is not needed for `make e2e`**, which creates its own Python venv and tries
to build the creator itself. `e2e-setup` (`sheep doctor --fix --require e2e`) builds the creator
first when pnpm and cargo are on `PATH`. Without them it names the lanes that will report
UNMEASURED and exits 1 on the `nvram-creator` check (`NATIVE_NVRAM=off` skips the creator).
Otherwise it needs only the 9.2.2 inputs; the OldWorld ROM 1.1, Mac OS 8.6 CD and benchmark
disk slots in `SheepShaver/e2e/assets/` are optional warnings that serve the advanced
`make e2e-oldworld` and benchmark runners.

### Which gates need the screen

Anything that opens an emulator or SheepStation window needs a logged-in, unlocked macOS desktop,
and a covered or locked window can void the run. That covers `make e2e-smoke`
(`tools/gates.sh product-smoke`), `make e2e`, every other `make e2e-*` boot or app lane
(including `e2e-audio-922`, `e2e-sound-panel-922` and `e2e-simpletext-922`), `tools/gates.sh
golden`, and `tools/gates.sh full` (which runs `make e2e`). These run without a GUI:
`tools/gates.sh docs`, `tools/gates.sh tools`, `make test-jit`, `make test-all-offline`,
`make e2e-test` and the machine-layer tests. A gate that could not run is reported UNMEASURED,
not passing. [`TESTING.md`](TESTING.md#test-tiers) owns the details.

## 4. Advanced and maintainer tiers (optional)

**None of this is needed to build, test, or contribute to the supported path.** These tiers
follow the [soft-deprecation policy](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy):
they still work on a best-effort basis and are what some maintainer research runs on.

| Tier | Extra assets (`assets.toml` names) | Entry point |
|---|---|---|
| OldWorld Mac OS 8.6 | `rom-oldworld` (Mac OS ROM 1.1), `disk-macos86` or an 8.6 CD | `make e2e-oldworld`; `make setup` for a direct `./SheepShaver` launch |
| 9.0.1 ROM research and diagnostic profiles | `rom-newworld` (v02.27), `iso-921`, `disk-ata-921` | `tools/sheep profiles`, then `tools/sheep boot --profile NAME` |
| Other Mac OS 9 pairings | `iso-904`, `iso-91` and their ROMs | named `newworld-e2e-v02xx` profiles |
| Maintainer workload media | Photoshop and AppleWorks disks, the games disk and game CDs, benchmark disks | `make e2e-newworld-photoshop`, `e2e-newworld-appleworks`, `e2e-bench`, the ATI game census |

The maintainer workload media live on one maintainer's machine and are not distributed (recipes are
archived in the private development archive). The [asset inventory](planning/newsheep/ASSETS-AND-TOOLING.md)
records what exists.

Gate tiers that need these assets (for example `make e2e-oldworld` inside `tools/gates.sh full`)
are a maintainer concern. A missing asset is reported as UNMEASURED, never as passing:
without the OldWorld assets, `tools/gates.sh full` records `e2e-oldworld` as UNMEASURED and
continues. Public contributors need only the 9.2.2 installer for merge gates.

## 5. Picking up an issue

1. Run `git fetch && git log --oneline -20 origin/main` to see what just landed, then pick from the
   [open issues](https://github.com/khawkins98/SheepStation/issues). Priority labels rank them.
2. Read the issue **body**, not only its thread: `gh issue view <n>` prints the body, where
   pre-registered witnesses, acceptance criteria and resume pointers live;
   `gh issue view <n> --comments` adds the thread.
3. Paths under `/Users/Shared/macemu/dumps/...` in issues and docs are raw evidence on the
   maintainer's machine. Outside contributors cannot open them; the issue text carries the
   summaries. Your own runs write to your
   [dumps root](planning/newsheep/ASSETS-AND-TOOLING.md#developer-dumps-root); `sheep doctor`
   prints where it is.
4. Before opening a PR, read [`HOW-WE-WORK.md`](dev/HOW-WE-WORK.md) and the
   [required PR protocol](../CONTRIBUTING.md#required-pr-protocol).
