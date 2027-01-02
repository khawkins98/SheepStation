# SheepShaver ARM64 JIT — Functional & Conformance Testing

This document covers **correctness** testing — does the JIT compute the right
answer? For **performance** testing (Speedometer/MacBench, regression tracking) see
[BENCHMARKS.md](BENCHMARKS.md). For diagnostic environment knobs
(`NS_JIT_DIAG_LOG`, watchpoints, ring buffer, etc.) see the
"Diagnostic environment variables" section of `SheepShaver/docs/DIAGNOSTICS.md`.

Both goals need separate tools: benchmarks measure speed; the tools below measure
*emulation faithfulness*.

Performance acceptance also covers repeated work eliminated, reuse and capacity recovery;
see [the acceptance method](dev/HOW-WE-WORK.md#accepting-performance-work). These measurements
complement the unchanged correctness and lifecycle checks. A valid frozen diagnostic window
does not turn a later failed shutdown into a passing lifecycle.

---

## Offline tool-suite execution

`make -C SheepShaver test-tools-ci` runs the tool-unit aggregate serially in one
interpreter; generated-configure direct-addressing probes live separately under
`make -C SheepShaver test-configure-addressing` (wired to `configure-addressing.yml` on
`contabo`). In `tool-tests.yml`, both PR CI and `push` to `main` use bounded
four-worker fanout with stateless sharding of the slowest I/O-bound modules from
`tools/unittest_fanout.py`, while the nightly `schedule` (`17 3 * * *`) and manual
`tool-workers=1` preserve full shared-interpreter serial coverage (`2` and `4` are also
selectable on dispatch). Fast source-contract, catalogue, and VDE checks run on
`contabo-short` in `source-contracts.yml`, the 253-mutant SheepSSL C++ suite runs on
`contabo` in `sheepssl-units.yml`, and `tool-tests.yml` excludes those standalone
host-C++ leaves on `pull_request` while retaining them on `push` to `main`. The inventory and
test assertions are unchanged; Linux skips remain unmeasured, and fanout does not establish
macOS-only behavior or shared-interpreter order safety.

See [the CI worker policy](../.github/workflows/README.md#tool-test-worker-policy) for
commands, the live-checkout serial exclusion, measurement guidance and rollback.

### ExtFS metadata on APFS

Run `cd SheepShaver/tools && python3 -m unittest -v test_extfs_metadata_apfs` on macOS
with an APFS temporary directory. The tool suite also runs this fixture. It compiles
the shipped macOS backend with a bounded byte array in place of guest memory and
an injected ExtFS preference. Every host metadata operation runs on synthetic
files and directories created by the test. Other platforms and filesystems are
unmeasured.

- Native `com.apple.FinderInfo` supplies file type, creator, and flags, directory
  flags, and bytes 8–9 of each extended record. The selected emulated store
  supplies the remaining bytes. Finder-info writes update that store and merge
  the same selected fields into native Finder info. A basic-only write preserves
  existing extended records.
- The startup probe selects the emulated store once. With xattrs active, a
  missing Basilisk record leaves defaults for its fields even when a `.finf` file
  exists. A valid basic Basilisk record still contributes when the extended
  record is missing. The fixture selects helper mode by withholding the ExtFS
  preference at initialization, then verifies `.finf` creation and updates with
  preexisting Basilisk xattrs intact.
- Native `com.apple.ResourceFork` bytes are visible through ExtFS's named-fork
  path. Writable opens create missing forks, and writing an existing fork
  preserves its unwritten suffix, Finder info, and the data fork.

This is a backend contract. Guest File Manager behavior, VM-on acceptance,
and future Finder-info precedence and write-failure policy remain open in
[#3735](https://github.com/khawkins98/NewSheep/issues/3735).

### ExtFS parameter blocks and large host files

Run `cd SheepShaver/tools && python3 -m unittest -v test_extfs_pb_safety` on macOS with an
APFS temporary directory. `make -C SheepShaver test-tools-ci` includes it, but it skips as
UNMEASURED off macOS, including on the Linux CI runner, so only a macOS run measures it. It cuts the shipped File Manager
handlers out of `SheepShaver/src/extfs.cpp`, links the real macOS Finder-info backend, and runs them
against a flat byte array standing in for guest memory, with canary bytes after short
parameter blocks. It checks that `PBHSetFInfo` leaves the host's extended Finder info alone,
that `PBHGetFInfo` stays inside its 80-byte block, that `ioNamePtr` is written only for indexed
calls, that a non-HFS `PBGetVol` stays inside its 50-byte block, and that `GetVolParms` copies
exactly `ioReqCount` bytes and refuses a NULL buffer. Sparse 2.5 GiB and 5 GiB files check the
clamped size, the read-only opens, the refused `SetEOF` and `Write`, and EOF-relative positioning.
Path resolution and the File Manager utility calls are test doubles. Guest-visible behavior on
a booted 9.2.2 machine is not measured by this fixture.

## Test tiers

Start with one named tier. The targets below are narrow variations on the product route,
not equal starting points.

| Tier | Command | Needs / typical time | Proves | Does not prove |
|---|---|---|---|---|
| **Product smoke** | `cd SheepShaver && make e2e-smoke` (gated as `tools/gates.sh product-smoke`, also inside `full`) | No ROM, ISO, disk, or guest; under one minute after `pnpm install` (one-time Rust release build) | TypeScript, production frontend build, frontend + Rust units, packaged surface tour in empty/populated/unreadable states. The populated fixture includes Console settings and stopped Console. | No emulator launches and no guest boots. Missing toolchain prereqs fail the target. |
| **Golden path** | `tools/gates.sh golden` (runs `sheep doctor --require golden`, then `make e2e-golden-path`) | Verified universal Mac OS 9.2.2 ISO containing its supported ROM, configured fresh emulator, frontend dependencies, logged-in GUI session; several guest lifecycles | The first-user SheepStation route: create, install, return, Console interaction, authentic Restart/relaunch, and close. | OldWorld, experimental ATI, unusual media, multi-VM routing, and app workloads. Missing readiness or proprietary assets is UNMEASURED. |
| **Supported lifecycle** | `cd SheepShaver && make e2e` | Universal Mac OS 9.2.2 ISO (`iso-922`) and its v02.28 ROM (`rom-newworld-922`), fresh build, logged-in GUI session; well under a minute | Mac OS 9.2.2 on the read-only installer boots to two settled Finder frames, round-trips RPC mouse capture, and shuts down through authentic Cuda POWERDOWN. | The wizard/install/Console journey (golden path), installed disks, and every advanced pairing. |
| **Variations** (advanced) | Run a named `e2e-*` target below, for example `make e2e-oldworld` for the softly deprecated OldWorld 8.6 lifecycle | Depends on variation; `sheep doctor` reports local readiness | Contract for that target: ROM choice, storage topology, application, peripheral, or treatment change. | A variation is not the default product route and cannot replace the golden path or `make e2e`. |
| **Complete offline drift** | `cd SheepShaver && make test-all-offline` | No proprietary assets or GUI; longer than product smoke | JIT equivalence plus tooling, policy, and harness gates; SheepStation units run when dependencies are installed. | No live guest; missing SheepStation install is incomplete and never an all-gates pass. |

Installed-disk Mac OS 9.2.2 suites use a two-image layout pinned in
[`SheepShaver/tools/assets.toml`](../SheepShaver/tools/assets.toml): `disk-ref-922`
(`macos922-ref-20261229.dsk`) holds apps, benchmarks, OpenGL, Quake 3 Demo, and `p8..p11` games
partitions, while `disk-bench-clean` (`macos922-import-source.dsk`) stays separate for `startup`,
`finder-copy`, clean-install, and single-HFS `sheep boot --system` lanes (`e2e-hilite-persistence`,
`e2e-nvram`). See
[Mac OS 9.2.2 reference test images](../SheepShaver/e2e/README.md#mac-os-922-reference-test-images-two-image-layout)
and run `SheepShaver/tools/sheep doctor` to verify which image each lane resolves.

The `e2e-offline`, `task*`, and `full*` gates and `make test-all-offline`
include both offline harness stages on macOS. Linux runs one full collection
with platform skips. The standalone `make e2e-test` is the fast macOS
development target. [Harness commands and receipts](../SheepShaver/e2e/README.md#quick-start)

For standalone host C++/tooling changes (SheepSSL tests and fixtures, VDE reconnect test and peer,
Guest Tools launcher/disc, and [`SheepShaver/mk/host-tools.mk`](../SheepShaver/mk/host-tools.mk)) plus
non-gate docs, `tools/gates.sh host-cpp` runs the doc checks (including
`check_test_references.py`), `gate-poke-lint`, `test_env_catalogue_parity`,
`sheepssl-unit-test`, and `vde-reconnect-policy-test` lock-free (no `/tmp/ns-gates-lock`)
with no emulator build or boot. SheepSSL production sources, headers, dependency builds
and `vde_reconnect.h` affect the emulator and require the `task` tier. Non-policy Make targets included by
`SheepShaver/Makefile` live in [`SheepShaver/mk/host-tools.mk`](../SheepShaver/mk/host-tools.mk) and
[`SheepShaver/mk/e2e.mk`](../SheepShaver/mk/e2e.mk).

The [2026-11-16 validation record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md#local-validation-and-boot-work-2026-11-16)
illustrates the receipt boundaries: retain an aggregate's original verdict when
later stages pass separately. A pre-launch refusal is a harness outcome; a retry
that fails before the original assertion cannot clear that assertion. Passing a
separate Console Restart/shutdown stage does not make the whole golden journey
pass. Keep original and retry receipts, including UNMEASURED stages.

`machine-tests.yml` runs `make -C SheepShaver/src/machine check-portable` on PR commits whose
changed paths match its `pull_request.paths` filter. Since 2026-11-07 that CI run is the merge
evidence for it when it will run ([gate policy](planning/2026-11-07-GATE-POLICY.md)):
`tools/gates.sh task` (and `full`) then names it `CI-certified` in the verdict instead of running
it. When no changed path matches the filter (for example a change confined to
`SheepShaver/src/Unix/nvram_*.cpp` or `SheepShaver/src/disk.cpp`, which the portable set compiles but the
filter omits), or with `NS_GATES_RUN_CI_STEPS=1`, it runs locally.
When it runs locally it is the same target as `machine-tests.yml`. The machine Makefile owns the portable set; the gate
neither copies its names nor hardcodes its count. The shorter legacy machine `test` recipe in
`inner` is not equivalent. A PASS requires exit zero, a complete nonempty N/N receipt and N
distinct passing rows. Build/link or stale/missing-binary failures and incomplete receipts are
`UNMEASURED`, never passing test evidence; actual failed tests are `FAIL`. Both stop the tier
with nonzero exit and retain the command log. Other existing inner/task gates still apply:
portable success alone is not a whole-task pass, and a missing configured Unix Makefile stops
build-ss as `UNMEASURED` before a compiler runs. For an asset-free standalone check, run the
`check-portable` command above directly; it needs no configured emulator or guest.

`tools/gates.sh task` also runs `make -C SheepShaver gate-poke-lint`;
`make -C SheepShaver test-rom-compat-plan` follows the same rule (`machine-tests.yml`). Both are asset-free: the first checks active
poke-ledger default annotations (retired rows are historical), and the second checks
ROM planning and atomic private apply against synthetic images. They also run automatically
on relevant PRs in `source-contracts.yml` / `tool-tests.yml` and `machine-tests.yml`, respectively. The poke ledger
is deliberately a Markdown exception to the tool workflow filter. Neither proves a guest boot.

`tools/gates.sh task` also runs `make -C SheepShaver build-rom-harness` after `build-ss`. It
is a link check: `ppc-jit.cpp` is compiled a second time for the standalone harness with its
own object list, and no CI workflow builds it, so a new symbol referenced from the JIT (as
the EDP redirect in [#1642](https://github.com/khawkins98/NewSheep/issues/1642) was) can break `make build` while `build-ss` stays green.

### Install from the ISO, then boot the installed disk

The supported recipe for "install 9.2.2 onto a target disk, then boot that disk on its own" is
two targets. Do not improvise it with a rig copied from an evidence folder: those boot the disk
on `heavy-ata-aim-addbus`, which `ss-slot-boot.sh` now refuses on 9.2.2 media ([#2642](https://github.com/khawkins98/NewSheep/issues/2642),
[README-slots](../SheepShaver/tools/README-slots.md#921-era-profiles-refuse-mac-os-922-media-2642)).

1. **Install:** `make -C SheepShaver e2e-newworld-native-install` (unpackaged; installer
   profile `newworld-native-atapi-922[-v0228]`). The install phase alone is several minutes.
   For 9.2.2 its own ISO-free target boot (label `e2e-native-atapi-target-boot`) now uses the
   same product path as step 2 and FAILS if its `[VM-STATE]` receipts disagree with the published
   policy (guest-controlled with VM started, or hybrid with a decline; [#3451](https://github.com/khawkins98/NewSheep/issues/3451)) or the UIDUMP
   front window is the failed-VM alert ([#1897](https://github.com/khawkins98/NewSheep/issues/1897)); before, it ran the installer profile, which
   skips the product VM policy, so its boot-time numbers were void. The 9.2.1 journey keeps the
   installer profile.
2. **Boot the installed disk:** `make -C SheepShaver e2e-installed-target SYSTEM=<disk>`
   (`e2e/run_installed_target_check.py`). It boots a private APFS clone through
   `sheep boot --system` with no `--gui`, which selects the product profile
   (`newworld-native-product-v0228`) and the default VM policy ([#3451](https://github.com/khawkins98/NewSheep/issues/3451): guest-controlled on that
   256 MiB exact-v02.28 Coherent profile). PASS requires `[SYSV] osVersion=0x0922`,
   `[READY] desktop settled`, `[VM-STATE]` receipts that agree with the published
   `[VM-STATE] policy=` (guest-controlled: `state=guest-controlled` and a VM-shadow
   publication; hybrid: `state=hybrid` with `decision=declined`; add
   `E2E_INSTALLED_TARGET_ARGS=--vm-off-disk` for a disk saved with VM off), a clean `$AF0` from a complete `[UI-AUTH]` exit block after an authentic guest
   shutdown, and no modal alert in the UIDUMP front window. The requested Shut Down is scored
   too ([#2957](https://github.com/khawkins98/NewSheep/issues/2957)): a timeout, a non-zero exit, or a launcher that exited on its own before the
   request is FAIL; a load-confounded timeout or a request that could not be sent is
   UNMEASURED. Whenever the boot was judged, the verdict line carries `shutdown=... dserr=...`
   (before `adb_tail=`), so quote that whole line; early refusals print no phase tokens. Exit 0 PASS, 1 FAIL,
   3 UNMEASURED; evidence is copied to the printed artifacts directory. It does not prove the
   install, Restart, or an application workload.
   The system-alert check (`--system-alert enforce`, default) reads the Notification Manager
   queue at the shutdown request (`--nm-reader queue`, `NS_NM_QUEUE`), so the boot runs on the
   product's JIT dispatcher (`[JIT-FASTPATH] state=LIVE`). `--nm-reader trace` arms the older
   `NS_NM_TRACE`, which turns the fast path off for the whole boot; such a run is not a timing
   baseline ([#3175](https://github.com/khawkins98/NewSheep/issues/3175)). `installed-target-check.json` records the boot's `[JIT-FASTPATH]` line
   (`bootLogReceipts`, shared with `make e2e` and the install runner: `sse2e/fast_path.py`).
   It boots with a fresh private native NVRAM device by default and then also needs the
   native witnesses; `NATIVE_NVRAM=off` keeps the wire-off launch
   ([native NVRAM on the ordinary lanes](#native-nvram-on-the-ordinary-922-lanes)).

### Native NVRAM regression

`make e2e-nvram` checks that a 9.2.2 Mac's PRAM really persists, recovers and refuses safely.
Its stages cover first-boot factory settings, Restart, a fresh process, a crash, damaged
stores and Reset PRAM. It is the "native NVRAM product regression" gate in
[CONTRIBUTING](../CONTRIBUTING.md#build-and-gate-selection). Run:

```sh
NVRAM_SYSTEM=<installed universal 9.2.2 disk> tools/gates.sh nvram
```

`NVRAM_SYSTEM` must be a single-HFS 9.2.2 disk such as `macos922-import-source.dsk`
(`disk-bench-clean`), because `sheep boot --system` automatic ROM discovery refuses multi-HFS
`macos922-ref-20261229.dsk` (`disk-ref-922`).

Add `NVRAM_ARGS="--backend app"` to create and launch through the production app. Use
`NVRAM_ARGS="--stages health green"` for a quick subset. Details follow.

`make -C SheepShaver e2e-nvram SYSTEM=<installed universal 9.2.2 disk>` builds
the shared Rust creation transport and runs the native route through `sheep boot
--system`, on private disk clones and bundle namespaces. The live gate is
`NVRAM_SYSTEM=<disk> tools/gates.sh nvram`; `NVRAM_ARGS` forwards runner options,
including `--artifacts DIR` and `--stages health green`. The three CLI refusal stages require
`health` earlier in the same invocation so they can copy its stopped, guest-authored
test Store. There is no dependency on a retained evidence directory or creator binary.

The sequential stages cover first-boot lavender and a live native service; Green
and intentional Black across an authentic same-PID Restart and a fresh process;
an independent selected-bank colour witness; exact-lease SIGKILL and old-or-new
recovery; one-bad-bank fallback; both-bank, missing-current and host-corruption
refusals without rewriting state; legacy XPRAM no-import; and wire-OFF coverage; and the explicit app Reset PRAM remedy.
Each boot has a 360-second cap and the existing shared boot admission.
UNMEASURED stages retain their result while later independent stages run;
positive guest AF0/fatal errors stop the lane. A later PASS cannot replace a
failed or unmeasured earlier stage.
The health and colour judges are the maintained installed-target and hilite-persistence
judges. The new monitor binds the actual slot lease and guards VNC operations.
No guest memory or disk preference is edited by the test.

The Store reader's cross-language tests compile the production C++ envelope and
bank codecs and compare their decisions with the independent Python witness.
These and the transport/guard/refusal tests run in ordinary `make e2e-test`;
Rust creator/admission/FIFO tests remain in SheepStation CI.
The same target accepts `NVRAM_ARGS="--backend app"` for production app creation,
launch, Restart and the Remember PRAM settings transition. The default-on golden
lifecycle requires service snapshots on both sides of Restart plus a stopped
Store/creation receipt; `GOLDEN_ARGS="--all --native-nvram off"` retains the
legacy variant. Missing native service/ownership evidence is UNMEASURED.
App-backend runs select exclusive boot admission because retained app prefs can
reuse another library's active VNC port. Selecting `reset` also makes admission exclusive;
sheep-only runs without reset remain shared. The
runner's admission query parses the same options before any guest state exists.
Proprietary guest boots run in the explicit `nvram` tier, with absent inputs or identity
evidence UNMEASURED. UI readback plus a stored native field does not identify
the winning startup reader while disk preferences coexist. The lane does not
establish physical Core99 mapping, VM-on support, other ROMs, or which startup reader wins when disk preferences coexist.


The `reset` stage is **app-path only by design**, even when other requested stages
use the sheep backend. It creates real managed profiles through PackagedAcceptance,
then uses the same reset command as Configure. No raw-bundle reset authority or
handwritten profile is introduced. It checks persisted Green across Restart/fresh
process, exact archived bytes/inodes, fresh identity/intent, and the new engine's
genesis receipt plus a healthy selected bank. The Green disk's appearance may
reapply after reset; a separate clean-preferences import owns the strict lavender
assertion. That clean Mac is also corrupted while stopped, must refuse before
OF/READY without rewriting state, then resets and boots healthy/lavender. Reset
archives remain present through the later boots. Use `NVRAM_ARGS="--stages reset"`
for the focused lane, with the same private installed 9.2.2 master and per-guest cap.
Each independent reset arm runs in a fresh Python worker process with its own
artifact folder and log.
Observed GuestFailure contradictions stay FAIL; missing authenticated evidence
stays UNMEASURED, even when a later substep succeeds.

Reset-owner tests use self-exec workers so unrelated test forks cannot retain a
close-only lease. They cover every reset effect seam with an error return and a
process crash, plus the nested manifest protocol's exact-resume/preserved-refusal
boundary. These are synthetic host-state controls, not guest or power-loss tests.
The packaged assets-free confirms phase checks the actual Reset PRAM dialog,
its appearance caveat, safe Cancel focus and unchanged library on cancel.

### Native NVRAM on the ordinary 9.2.2 lanes

Since [#2759](https://github.com/khawkins98/NewSheep/issues/2759) a new SheepStation 9.2.2 Mac has native NVRAM on by default, so the `sheep boot`
lanes that stand in for that product boot run with it on too. Each run gets a **fresh private
device**: [`sse2e/native_nvram.py`](../SheepShaver/e2e/sse2e/native_nvram.py) re-runs the
runner under the app's shared creator (`silicon-sheep --nvram-exec --create`, the same
transport `make e2e-nvram` uses), keeps the bundle in the run's artifacts, and forwards the
typed `--nvram-*` handoff and its lock FD through `sheep boot`. Nothing seeds PRAM: the engine
formats genesis and the guest writes its own defaults.

| Target | Default | Switch |
|---|---|---|
| `make e2e` | on (read-only installer boot; the same arm the app's install path uses) | `NATIVE_NVRAM=off` |
| `make e2e-newworld` | `auto`: on only for a functional run of a `*-v0228` profile; off for other ROMs and for A/B, timing, observer and host-exclusive runs | `NATIVE_NVRAM=off`, or `--native-nvram` in `E2E_NEWWORLD_ARGS` |
| `make e2e-installed-target` | on | `NATIVE_NVRAM=off` |
| `make e2e-hilite-persistence` | on (private device across Appearance, same-PID Restart and fresh relaunch, with `OWNER admitted` / restart-retention and stopped-Store witnesses; caller-owned `-- --nvram-*` handoffs kept for `e2e-nvram`; wire-off without `--negative-control` refuses `UNMEASURED`) | `NATIVE_NVRAM=off E2E_HILITE_ARGS="--negative-control"` |
| `make e2e-net-fetch-922` | on (token-bound local HTTP on a private installed disk; OWNER and stopped-bank witnesses) | `NATIVE_NVRAM=off` |
| `make e2e-audio-922` | on (`run_audio_922.py` forwards it to `run_newworld.py`, which owns the device and witnesses; a scored run with a different arm is FATAL-HARNESS) | `NATIVE_NVRAM=off` |
| `make e2e-sound-panel-922`, `make e2e-simpletext-922`, `make e2e-clipboard-922` | on (`run_apps_922.py` on a private clone of `disk-apps-922`, which prefers `disk-ref-922`; the device reaches `SlotRunner` as `native=`) | `NATIVE_NVRAM=off` |
| `make e2e-ati-video` | `auto`: on for the default `newworld-ati-cursor-v0228` profile, off for `--profile newworld-ati-cursor` (v02.27) | `NATIVE_NVRAM=off` |
| `make e2e-newworld-native-install` | `auto`: a 9.2.2 run resolves to the v02.28 ROM with one device shared by the installer boot and the installed-target boot (the app's install path); 9.2.1, an explicit `--rom v02.27`, or `NATIVE_NVRAM=off` keep the earlier v02.27 wire-off journey; `--packaged` runs take the app's own device | `NATIVE_NVRAM=off` |
| `make e2e-newworld-coherent-vmon` | on (Coherent VM-on lifecycle, `run_newworld_virtual_memory.py --coherent-vmon-lifecycle`; one device covers legs 1–3 across same-PID Restart and leg 4's fresh persistence launch, with OWNER and restart-retention witnesses) | `NATIVE_NVRAM=off` |
| `make e2e-newworld-photoshop` | on (v02.28 Coherent VM-on lifecycle, `run_photoshop_smoke.py --coherent-vmon`), with native admission and stopped-Store witnesses. The creator is built by Make | `NATIVE_NVRAM=off` (`--native-nvram off` for the direct runner) |

`NATIVE_NVRAM=on` (the default) makes these targets build the creator first
(`make nvram-creator`: `pnpm vite:build` plus a release `cargo build` of SheepStation). That
step is lenient on purpose: when the build fails it prints a `NATIVE-NVRAM: creator build
FAILED` banner naming the likeliest cause (pnpm or cargo not on `PATH`, `SheepStation/node_modules`
missing, or a build error), exits 0, and the lane then reports UNMEASURED (`make e2e`:
INCONCLUSIVE, exit 4; installed target: exit 3) with the remedy. A creator binary older than
its Rust sources is refused the same way. `NATIVE_NVRAM=off` keeps the earlier wire-off launch
byte-for-byte, for regressions of the legacy path.

To learn this before a boot rather than after one, `sheep doctor` has an `[e2e] nvram-creator`
check ([#3422](https://github.com/khawkins98/NewSheep/issues/3422)). It uses the lanes' own freshness rule (`creator_state()` in
`sse2e/native_nvram.py`) and reports the creator as missing, stale (older than a named Rust
source) or OK. The doctor's `e2e` test tier lists it as a requirement, so a fresh worktree reads
`[FAIL] [boot] e2e — needs nvram-creator`. On a fresh worktree run `make -C SheepShaver
e2e-setup`: with pnpm and cargo on `PATH` it runs `pnpm install --frozen-lockfile` and
`make nvram-creator` before the doctor. Without them it prints which lanes will report UNMEASURED,
and the doctor's `nvram-creator` FAIL makes `e2e-setup` exit 1. `make e2e-setup NATIVE_NVRAM=off`
skips the build and turns the check into a warning. `sheep doctor --fix` offers the same build
interactively. The check reads only whether the binary exists and its mtime; it does not show
that the creator builds or that a lane will pass.

**Shared driver library.** The harness finds menu rows with the app's own Rust code
([#343](https://github.com/khawkins98/SheepStation/issues/343)). Every target that uses the e2e venv
first runs `make driver-lib`, which needs `cargo` and stops the target if the build fails. A run
started by hand without the library, or with one older than its Rust sources, stops before pressing
a button and names that command.

**Creator cache.** `make nvram-creator` goes through
[`SheepShaver/tools/core/ns_nvram_creator_cache.py`](../SheepShaver/tools/core/ns_nvram_creator_cache.py),
which every checkout of one user shares. Its key is a hash of the creator's tracked inputs:
the whole `SheepStation/` tree (Rust, `Cargo.lock`, the frontend `vite build` embeds,
`pnpm-lock.yaml`), the C++ NVRAM owners that `build.rs` compiles, and the toolchain (`rustc`,
`cargo`, node, pnpm, C++ compiler, SDK). On a hit it copies the cached binary to this checkout's
`SheepStation/src-tauri/target/release/silicon-sheep` and skips vite, cargo and `pnpm install`.
The line `NATIVE-NVRAM: creator cache HIT <key>` or `MISS <key>, building` says which happened.
A tree with uncommitted or untracked creator inputs builds as before and stores nothing (`BYPASS`).
The placed copy gets the current time as its mtime, so the freshness refusal above accepts a hit,
which vouches for these sources, and still refuses the binary once a source is edited.
The cache lives in `~/Library/Caches/NewSheep/nvram-creator` (`NS_NVRAM_CREATOR_CACHE=<dir>`;
`=off` disables it). It keeps the 6 most recently used entries, about 15 MB each
(`NS_NVRAM_CREATOR_CACHE_KEEP`). Deleting the directory is always safe.

An ON run scores PASS only with two extra witnesses: the engine's own
`[NVRAM-NATIVE-WIRE] OWNER admitted generation=N` line in that run's boot log (otherwise
UNMEASURED/INCONCLUSIVE), and a valid selected bank in the stopped Store, read by the
independent `nvram_storage` decoder (readable but invalid is FAIL). An OFF run must print no
`[NVRAM-NATIVE-WIRE]` line. Both are recorded under `native_nvram` in the run's result JSON. The app-driven import-family lanes (import, optical, software-stage, shared-folder, exchange/removable disk) do not create devices themselves; they check the app's own default instead: the Mac they create must carry an enabled `native_nvram_device` and boot with `OWNER admitted`.
They prove the device was admitted and written; they do not prove which persistence source
the guest reads at startup, and they cover no Restart, crash or corruption case
(`make e2e-nvram` owns those). Lanes that stay off on purpose (OldWorld, non-v02.28 ROMs including
`e2e-newworld-restart`, timing lanes, `e2e-pram-roundtrip`'s legacy XPRAM file, and the
v02.27/VM-off Photoshop arms) are listed with their reasons in the
[e2e README](../SheepShaver/e2e/README.md#native-nvram-on-the-ordinary-922-lanes).

### Virtual Memory arms in live NewWorld tests

There are **five distinct VM routes** on a Mac OS 9 System with a VM engine (the [glossary](GLOSSARY.md) explains guest Virtual Memory). Check the
boot medium's saved choice before comparing boot times or interpreting warnings:

| State | Guest preference record | Emulator StartVM route | Use in a VM speed comparison? |
|---|---|---|---|
| Guest VM on | `vm-pref-record.py` says `VM ON`, or `NO RECORD` on a System confirmed to contain `ptch` 420 | `NS_M18_GUEST_VM_OFF=0`, or unset inside the [#3451](https://github.com/khawkins98/NewSheep/issues/3451) scope (exact v02.28, Coherent, 128/256/512 MiB) | Yes, with a matched medium and other settings. Confirm the live VM publication receipt. |
| Guest VM off | `vm-pref-record.py` says `VM OFF` (`flags=0x0002`) | Guest takes its own off route; `NS_M18_GUEST_VM_OFF=0` (or unset in scope) | Yes, paired with the guest-authored on record on an otherwise matching medium. |
| Forced StartVM stub | The guest record still says on/default on | `NS_M18_VM_FORCED_ZERO=1` stub returns success without starting VM | **No.** The guest's configuration and the reported post-state disagree; startup warnings and timing are not a normal VM-off control. |
| Hybrid | Any | Default outside the [#3451](https://github.com/khawkins98/NewSheep/issues/3451) scope (64 MiB, v02.27, v02.13/v02.21, OldWorld, New Classic), or any `NS_M18_GUEST_VM_OFF` other than `0`: StartVM reads the record as authored; an ON request is declined to its own vmOffErr exit | It is the VM-off arm; timing, A/B, benchmark and observer lanes pin it with `NS_M18_GUEST_VM_OFF=1`. Name it by the `[VM-STATE] decision=declined` receipt (present = the disk asked for VM). |
| Switched off (forced) | Any | `NS_M18_VM_OFF_VMOFFERR=1`: StartVM takes its own vmOffErr exit whatever the disk says | Yes, as a forced VM-off control. |

Each boot prints the resolved policy once as `[VM-STATE] policy=guest-controlled|hybrid source=...`
(`default(scope=...)`, `default(out-of-scope: <why>)` or the explicit value; [#3451](https://github.com/khawkins98/NewSheep/issues/3451)) and names its route as `[VM-STATE] state=`: the first two rows print `guest-controlled`, the stub (`NS_M18_VM_FORCED_ZERO=1`) prints `forced-zero` plus a WARNING, the hybrid prints `hybrid`, the forced route prints `switched-off`. Functional lanes accept either policy through `e2e/sse2e/vm_policy.py`, which requires the witness each one implies. See `docs/newworld-boot/I1897-VM-OFF-VMOFFERR.md`.

Read the medium without mounting or changing it:

```sh
python3 SheepShaver/tools/core/vm-pref-record.py /path/to/boot.dsk --json
SheepShaver/tools/core/ss-slot-boot.sh --print-resolved --profile heavy-finder-v0227-vmon
```

`NO RECORD` means **default**, not an unconditional VM-on verdict: first establish that
the installed System has `ptch` 420. The committed `heavy-finder-v0227-vmon` profile
sets `NS_M18_GUEST_VM_OFF=0` and uses the Photoshop 9.2.x medium; its parent
`heavy-finder-v0227` uses a different medium and the default StartVM stub. Those
profiles are not a matched VM on/off performance pair. The guest-authored 9.2.1
pair and its measured limits are in
[I1151-VM-MEDIUM-SEPARATION.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-VM-MEDIUM-SEPARATION.md).
Name ROM, actual guest VM state, medium, resolved profile, and diagnostic flags
with every live result. For host timing claims, follow the load admission and
same-binary rules in [HOW-WE-WORK.md](dev/HOW-WE-WORK.md); a shortened boot that never
reaches Finder does not measure Finder time.
The current VM cost investigation and its censored cache on/off probe are in
[2026-09-27-vm-performance-triage.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-09-27-vm-performance-triage.md).

### Variations currently expected to fail

| Target | Expected outcome | Tracker |
|---|---|---|
| `make -C SheepShaver e2e-newworld-photoshop-vmoff` | Expected-failure registration retained; **same-arm qualification open**. The old unmerged [#1882](https://github.com/khawkins98/NewSheep/issues/1882)/[#1897](https://github.com/khawkins98/NewSheep/issues/1897) framing is superseded; product hybrid/split acceptance does not qualify this legacy v02.28 VM-off profile/medium | [#1898](https://github.com/khawkins98/NewSheep/issues/1898) |

`make -C SheepShaver e2e-newworld-appleworks` left this table when
[#2058](https://github.com/khawkins98/NewSheep/issues/2058) and
[#2435](https://github.com/khawkins98/NewSheep/issues/2435) closed. Its earlier FAILs (160 and 4096
replacements, the 439-of-440 seed) fit the harness typing faster than the guest's 64-slot ADB key
ring drains (VERIFIED for the 4096 run: `overflow=330`; SUSPECTED for the older runs, whose
summaries were not printed). The runner now types at 80 ms/character and fails closed on any
`[ADB-KEY] summary` overflow. ROM 9.2.2 Universal/NK v02.28 × canonical productivity private
clone × hybrid declined (source has no saved VM record, guest defaults to ON): 40,960
replacements, Save, Quit and authentic shutdown pass. That run predates [#3451](https://github.com/khawkins98/NewSheep/issues/3451); the lane now follows
the default VM policy and passed once guest-controlled with VM started
([#3459](https://github.com/khawkins98/NewSheep/pull/3459), n=1).
The legacy Photoshop target is distinct from the genuine VM-on lifecycle: startup/Open remains
[#2404](https://github.com/khawkins98/NewSheep/issues/2404), authentic Shut Down
[#2082](https://github.com/khawkins98/NewSheep/issues/2082).

An expected failure is announced, never rescored. Each runner holds one registry constant
(`EXPECTED_FAILURE` in `run_photoshop_smoke.py` and `run_appleworks_smoke.py`, sharing
`sse2e/expected_failure.py`); while it is set, the run prints a banner before
and after, and `result.json` carries `expected_failure` with an `outcome` of `xfail`, `xpass`,
`inconclusive`, or `no-verdict`. Those words follow the jit-test QUARANTINE lane. The measured
`verdict` and exit code are unchanged, so a FAIL still exits nonzero. Remove the entry in the PR
that meets the tracker's exit criteria. One unexpected PASS does not meet them.

### Standalone observer concurrency checks

`make -C SheepShaver/src/machine test_nk_integrity_observer` builds the focused
integrity test (`SheepShaver/src/machine/tests/test_nk_integrity_observer.cpp`); run
`SheepShaver/src/machine/test_nk_integrity_observer` from the repository root. It also runs
automatically through `check-portable`.

The held-reader case checks causal order: the timeout returns while the reader
is blocked, reporting stays unsafe, and releasing the reader cannot publish a
late snapshot. It deliberately delays the controller by 200 ms ([#1406](https://github.com/khawkins98/NewSheep/issues/1406)), releases
and joins workers before assertions, and prints the individual observed states.
Its two-second watchdog protects test liveness; it is not an observer latency
limit or a performance measurement. Scheduler time around thread creation,
polling and joining cannot certify the observer's timeout behavior.

### Phase-local qualification attempts

Use `e2e/run_phase_attempt.py` to wrap a focused live phase that implements the version-1 child
result contract. Each attempt gets a fresh UUID root with private disk clones, directory-tree
clones, socket root, a bound listener inherited without a release/rebind gap, XDG/TMP app-data
roots, and artifact root. The runner appends
and fsyncs `phase-receipt.jsonl` at every boundary. Cleanup is limited to the recorded process group;
it never searches or reaps by emulator/application name.

The child writes `NS_PHASE_RESULT` with its exact `NS_PHASE_ATTEMPT_ID`, `schema: 1`, a
`failure_class` of `product`, `infrastructure`, or `inconclusive`, and the boolean
`changed_phase_started`. A successful product assertion is exit 0 plus `product`. At most one retry
is possible, and only when a nonzero child reports `infrastructure` before the changed phase began
and includes an observed, named `infrastructure_control` that also confirms the changed phase was
absent. Missing, malformed, uncontrolled, late, timed-out, or identity-mismatched evidence is
`INCONCLUSIVE` and never retryable. `attempt-index.json` indexes attempts but deliberately has no
composite verdict; evidence from different attempts must never be combined.

Cleanup is exact only for the receipt-declared process group. POSIX permits a child to detach with
`setsid()`, and this portable runner has no jail that can rediscover that process honestly. Every
cleanup receipt therefore reports the measured process-group result separately, marks detached
descendant ownership `UNMEASURED`, and never claims complete descendant cleanup. Commands that may
daemonize need a platform containment adapter before their cleanup can be called complete.

Deterministic contract proof (unit controls plus `make test-phase-attempt-e2e`) is sufficient for
the runner's isolation, receipt, classification, retry-ceiling, and measured process-group cleanup.
The assets-free packaged `ati-settings` WebView variation is the representative orchestrator: it
consumes the inherited listener and private app-data/artifact roots, publishes real phase evidence,
and runs under the same receipts and no-evidence-donation rule. This is not broader product
readiness. Any behavior that crosses the emulator, guest, private media, device, timing, or
lifecycle boundary still requires the affected issue's fresh live qualification inside one
selected attempt. A retry PASS cannot donate controls to its failed predecessor, and an offline
PASS cannot replace residual live acceptance.

`make e2e` is the supported-product guest lifecycle: the universal Mac OS 9.2.2 ISO with its own
v02.28 ROM (profile `newworld-e2e-v0228`) boots to two settled Finder frames, round-trips RPC mouse
capture and shuts down through authentic Cuda POWERDOWN, in well under a minute. It proves boot and
shutdown on the read-only installer medium only; the wizard/install/Console journey is the golden
path. Its system-alert check reads the guest's Notification Manager queue at the
shutdown request (`NS_NM_QUEUE`; `run_newworld.py --nm-reader auto`, the default, picks it on the
`*-v0228` profiles), so the boot runs on the product's JIT dispatcher (`[JIT-FASTPATH]
state=LIVE`). `--nm-reader trace` (and the 9.2.1 `newworld-e2e` profile) arms the older
`NS_NM_TRACE`, which turns the fast path off for the whole boot ([#3175](https://github.com/khawkins98/NewSheep/issues/3175)). `timing.json` records the
boot's `[JIT-FASTPATH]` line under `bootLogReceipts`, and an OFF run says so on stderr. The historical OldWorld 8.6 lifecycle `make e2e` ran before 2026-10-17 is now
`make e2e-oldworld` (softly deprecated OldWorld path; `tools/gates.sh full` runs both). Both require
assets and a GUI; `e2e-smoke` no longer aliases either, because a command called assets-free smoke must not unexpectedly
start an emulator. Run `SheepShaver/tools/sheep doctor` to see which tiers this checkout can run.
The golden workflow is dispatch-only; scheduled execution is deferred under
[#2092's maintainer policy](https://github.com/khawkins98/NewSheep/issues/2092#issuecomment-5941429591),
not an active runner-provisioning task. Run `tools/gates.sh golden` manually for local asset-backed
evidence. `sheep doctor` prints the tracked last-PASS receipt and main-commit drift after a real
full PASS. The receipt names its source: the scheduled workflow (which has no macOS runner
yet) or a manual local run recorded with `tools/golden_path_receipt.py record --source
manual-local`, which refuses a commit that is not on `origin/main`. Ordinary PR CI does not require this proprietary-media
journey. [#2107](https://github.com/khawkins98/NewSheep/issues/2107) owned the complete chain
and closed on 2026-10-22 after an 8/8 golden soak on `f1667d92a` was accepted for the alpha.
Later golden results belong in the tracked receipt and the release PR.
Separate stage receipts cannot populate an all-six PASS.

Run the same journey with the PowerBook profile using
`NS_GOLDEN_ARGS="--all --machine-type laptop" tools/gates.sh golden`. The create stage
sets Laptop (PowerBook) through Mac Settings regardless of the host's power source.
The shared-folder stage verifies the guest booted with a PMU and checks that the
single-owner driver mounts the folder before and after Finder Restart.
If the known guest sleep refusal from [#37](https://github.com/khawkins98/SheepStation/pull/37)
appears before Restart, the stage records the alert and acknowledges its qualified OK
button. Restart requires a fresh Finder snapshot and selects the Restart
row from the opened Special menu.

To watch the golden guest in an SDL3 window, run
`NS_SILICONSHEEP_SHOW_SDL=1 tools/gates.sh golden` from the repository root. This opt-in makes
Console-owned emulator windows visible; the installer and Console assertions keep using the native console
transport (engine-side VNC was removed in #173). The golden journey streams stage output and retains the same full gate log and receipt.
The install stage can spend over 30 minutes copying files. Leave its window and guest input to the
harness while it runs; manual input changes the test arm. A standalone optical profile requires an
explicit ISO, for example `sheep boot --profile newworld-native-atapi-922 --optical /path/to/iso
--gui`; that boot is a visual diagnostic, not the golden journey.

**Unattended runs: keep the screen unlocked.** A locked desktop hides the SheepStation window,
WebKit stops the Console's frame clock, and nothing about the guest can be measured. The driver
re-reads the lock flag (`python3 -m sheeplib.golden_path desktop-lock` from `SheepShaver/tools`)
before each WebView stage, and the Console spec reads it again when its window stays hidden. A
lock measured either way stops the journey as `UNMEASURED: host desktop locked (current-user
console) -- unlock and rerun from stage <X>`, prints a resume command and the final verdict line
`GOLDEN-PATH: UNMEASURED host-desktop-locked stage=<X>`, and the gate reports
`GATE e2e-golden-path ...: UNMEASURED` ([#2501](https://github.com/khawkins98/NewSheep/issues/2501)). The journey's last `GOLDEN-PATH:` line is its
verdict: `PASS`, `FAIL stage=<X>`, `UNMEASURED host-desktop-locked stage=<X>`, or
`UNMEASURED load-confounded-shutdown stage=install` (the shutdown wait below). The gate scores
only those two UNMEASURED forms as UNMEASURED; every other failure is a FAIL. A hidden Console whose lock state is unknown, or
is reported unlocked, stays a FAIL. `caffeinate -di` prevents idle display and system sleep; it
does not stop a manual lock or a screen-saver lock policy.

For a diagnostic install, add `NS_E2E_INSTALL_UI_AUTH=1` to forward `NS_UI_AUTH=1` to every
packaged emulator launch (it no longer needs `NS_VM_SELECTOR_CENSUS`, which is not added: it
would also arm a JIT chain break, [#2249](https://github.com/khawkins98/NewSheep/issues/2249); without it UI-AUTH sees fewer DR-arena callbacks, so
check the samples are there). Verify
`[UI-AUTH] ARMED` and readable `candidate_AF0` samples in the boot log before using
the callback transition trace. Every requested guest UI snapshot also reports a
point-in-time `dserrCode` in its JSON; use that sample alongside the matching
screen when the callback trace has no samples. A single `$AF0` value cannot name
the writer or prove the cause of an alert.

The installer launch always carries `NS_TERM_DUMP=1` and
`NS_EXIT_RAMDUMP=<install artifacts>/installer-ram-exit.bin` ([#2558](https://github.com/khawkins98/NewSheep/issues/2558), for [#2524](https://github.com/khawkins98/NewSheep/issues/2524)), so a failed or killed
copy keeps its ATA/ATAPI exit counters (`[TERM-DUMP]` ... `[DUMP-DONE]`) and a guest RAM image
(RAMSize, 256 MiB on the packaged 9.2.2 profile) beside the other stage artifacts. When the copy
and the installer's authentic Shut Down both pass, the runner deletes the image and records its
`[EXIT-RAMDUMP]` line in `installer-exit-ram-image.json`; every other outcome keeps it. The image
is the state at process exit. Since [#2524](https://github.com/khawkins98/NewSheep/issues/2524)'s retention fix, a journey that leaves the installer
before its shutdown boundary (copy-error alert, copy timeout, harness error) first SIGTERMs the
installer emulator by its exact slot-lease PID and waits for the drain, so the image and counters
describe the guest at the failure rather than after cleanup's Power key. On every outcome,
including PASS, the installer's slot rundir records are copied into the install artifacts as
`installer-boot.log`, `installer-launch`, `installer-lease.snapshot` (or `installer-slot-lease`
while the snapshot is not yet published), `installer-verdict`, `installer-host-conditions` and
`installer-prefs`. `installer-run-evidence.json` records what was kept or missing, whether the
stop ran and why not, and whether the copied log has `[DUMP-DONE]`. A log without it has
UNPRINTED counters, not zeros. Since [#2502](https://github.com/khawkins98/NewSheep/issues/2502) the three packaged target shutdown boundaries (`post-restart-target`,
`mutated-target`, and `restored-target`) carry the same pair with a per-boundary image
(`post-restart-target-ram-exit.bin`, `mutated-target-ram-exit.bin`,
`restored-target-ram-exit.bin`): a passing boundary deletes its image, a failing one keeps it and
names it under `exitRamImage` in `<boundary>-shutdown.json`. Guest Restart now resets in-process
on the same target PID ([#3360](https://github.com/khawkins98/NewSheep/issues/3360) Stage 3) rather than exiting and relaunching a second process, so
`post-restart-target-ram-exit.bin` belongs to the `post-restart-target` shutdown boundary
afterward. `NS_E2E_INSTALL_FAILURE_EVIDENCE=0` disarms all of them.
The ring records every taskfile access with its exact issuing guest instruction PC
(`pc_source=access`, [#3161](https://github.com/khawkins98/NewSheep/issues/3161)) directly from the active MMIO access path without arming any
dispatch observer bit, so the installer runs on the product's dispatcher (`[JIT-FASTPATH]
state=LIVE`; [how to read it](../SheepShaver/docs/DIAGNOSTICS.md#jit-fast-path-is-this-run-slowed-by-a-diagnostic)).
`installer-run-evidence.json` records the boot's `jitFastPathLine`.

A failed copy stage also gets a named verdict in that file and on the FAIL line ([#3245](https://github.com/khawkins98/NewSheep/issues/3245)):
`DRIVER-UPDATE-STALL`, `COPY-TIMEOUT` or `UNCLASSIFIED`
([rules](../SheepShaver/e2e/README.md#native-newworld-iso-install-gate)). A single
`DRIVER-UPDATE-STALL` is a known guest race tracked in
[#3245](https://github.com/khawkins98/NewSheep/issues/3245), not evidence about the change under
test; `COPY-TIMEOUT` and `UNCLASSIFIED` are. The verdict never changes PASS/FAIL or the exit code.
An otherwise passing universal 9.2.2 install whose installer boot lacks an applied
`[INSTALL-PSN-FIX]` receipt does FAIL (exit 3, `installer patch did not apply`; opt-out
`NS_E2E_INSTALL_PSN_FIX_CHECK=0`; [rules](../SheepShaver/e2e/README.md#native-newworld-iso-install-gate)).

For a late Finder/UI snapshot gap, add `NS_E2E_INSTALL_IDLE_STAT=1` to forward the
default-off `NS_IDLE_STAT=1` to each packaged emulator launch. The 30-second
`[IDLE-STAT] checkpoint` proves completed guest idle/UI service during its window;
pair it with a separate guest heartbeat. A missing checkpoint alone cannot locate
the instruction or establish that the guest stopped executing.

For the [#2524](https://github.com/khawkins98/NewSheep/issues/2524) packet-DMA A/B, set `NS_E2E_INSTALL_ATAPI_DMA=0` (or `1`) to force the PIO-only arm
(or DMA) by forwarding `NS_M18_ATAPI_DMA` to each packaged launch; packet DMA is default on, and
each boot's log prints `[ATAPI-DMA] on source=...`.
Design and predictions: [`2026-10-24-atapi-dma.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/2026-10-24-atapi-dma.md).

For [#2601](https://github.com/khawkins98/NewSheep/issues/2601) content-validated JIT reuse (default on since 2026-10-25), set `NS_E2E_INSTALL_JIT_CONTENT_REUSE=1` (or
`shadow`, or `0`) to forward `NS_JIT_CONTENT_REUSE` to the packaged installer and target launches.
It does not reach the golden path's WebView stages. Each armed boot prints
`[JIT-CONTENT-REUSE] requested=... effective=...`. Design:
[`2026-10-24-jit-content-validated-reuse.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/2026-10-24-jit-content-validated-reuse.md).

For the [#2502](https://github.com/khawkins98/NewSheep/issues/2502) Shut Down stall (a held Command key turns the harness Power press into the ROM
MicroBug interrupt), add `NS_E2E_INSTALL_KEY_TRACE=1`, which forwards `NS_VNC_INPUT_TRACE=1`
and `NS_ADB_KEY_TRACE=1` to each packaged launch. `[input] VNC key down/up ... mac=0x37` lines
show whether the host sent Command's key-up; `[KEYPATH] pre-press/at-key-up KeyMap=...` shows
what the guest's KeyMap held at the press (Command is byte 6, `0x80`). The 9.2.2 golden arm
routes keys through the NewWorld bridge's hardware ring once `[ADB-BRIDGE] HLE input enabled`
is logged; keys pressed before that wait in the same ring. The legacy ring is used on Macs
without the bridge (OldWorld, New Classic). Both rings hold
63 events, and since [#2502](https://github.com/khawkins98/NewSheep/issues/2502) neither drops a key-up: one that finds the ring full is owed and
queued as soon as the guest takes a slot, and only key-downs are refused (`overflow=N`). The
exit lines `[ADB-KEY] summary` (hardware) and `[ADB-HLE-KEY] summary` (legacy) report
`deferred_up`, `flushed_up`, `coalesced_up` and `owed_up`. The hardware line also reports
`reset_lost_up`, the key-ups discarded by a Restart or a restored session. Both print at exit whenever
their ring was used, with or without these flags. A zero there does not show that the guest's
driver processed every delivered key.

For Rage128 PM4 indirect-buffer diagnostics, add `NS_E2E_INSTALL_ATI_PM4_OVERRUN_MAP=1`, which
forwards the default-off `NS_ATI_PM4_OVERRUN_MAP=1` ([#2509](https://github.com/khawkins98/NewSheep/issues/2509)) to each packaged launch of the install
stage. (The historical [#2513](https://github.com/khawkins98/NewSheep/issues/2513) `[GAP1-DEVCOH]` / `NS_M18_GAP1_DEVICE_COHERENT` NK-window split
sub-switch was retired with `NS_M18_NK_WINDOW_SPLIT` in [#3509](https://github.com/khawkins98/NewSheep/issues/3509) once Coherent Memory superseded
the split.) In each boot log check `[ATI-PM4-OVERRUN] armed`: an `[ATI-PM4-OVERRUN] NOT armed`
receipt, or no exit line, means the map is UNMEASURED for that boot. Whether the webview stages'
Console boots inherit an ambient `NS_ATI_PM4_OVERRUN_MAP=1` is UNMEASURED.

The install stage requests an authentic Shut Down at four boundaries: the installer, the
post-Restart target, and the mutated and restored targets. Each writes
`<boundary>-shutdown.json` (`installer-shutdown.json` for the first) under the install
artifacts, and a failing boundary also keeps its boot log there, because slot rundirs are
recycled. The installer boundary keeps its log on every outcome (see above). A post-install timeout names its boundary in the error ([#2502](https://github.com/khawkins98/NewSheep/issues/2502)). `powerSequence.signature`
records where the emulator's idle-driven Power-key machine stopped: `power-key-held` (no key up,
so the guest made fewer than four idle calls after the press), `no-dialog-after-key-up`,
`dialog-not-ready`, `confirmed-no-ack` or `acknowledged`. It reads the boot log, not the screen,
and cannot tell a Shut Down dialog from a system-error alert. One exception reads guest memory:
the emulator prints an unconditional `[POWER-RECEIPT]` line at each request and, from the JIT
heartbeat, at +20/+40/+60/+80 s while no dialog has appeared. It carries KeyMap, the held
modifiers, `$BFF`, `$C2C`, `$AF0`, MacJmp, the SysError save PC/SR and a sampled 68k PC. When a
receipt reads `verdict=microbug-nmi` (NMI latch and SysError flag set, no debugger installed),
the signature is `microbug-nmi` and the failure text names it: the Power press became a
Command-Power programmer's interrupt and the guest is at the ROM MicroBug `>` prompt ([#2502](https://github.com/khawkins98/NewSheep/issues/2502)).
MicroBug clears `$AF0` on entry, so `dsErrLiveAfterRequest: 0000` does not rule this out. The
heartbeat half is unprinted under `NS_JIT_NO_HEARTBEAT` or without the JIT, and a missing
receipt is not evidence against MicroBug. The verdict's ROM addresses were decoded on v02.27
and v02.28 only. Since [#2502](https://github.com/khawkins98/NewSheep/issues/2502) the receipt also ends with `fw=` (FrontWindow `$9D6`) and `app=`
(CurApName `$910`, the current process, not necessarily the dialog owner), prints
`when=confirmed+20s` and then every 30 s (at most eight) while the guest has been sent the
action key but has not powered down, and prints once more at process exit
(`when=exit-quit` or `when=exit-atexit`, the latter on the `NS_TERM_DUMP` SIGTERM drain) when a
request was never acknowledged. A passing shutdown prints none of these.

**Shutdown wait ([#2502](https://github.com/khawkins98/NewSheep/issues/2502)).** Every authentic Shut Down wait in the harness (`stop_authentically`
for packaged launches, `stop()` for direct slot boots in the native install runner,
`run_newworld.py`, `run_newworld_persistence.py`, and the `sse2e/scenario.py` lifecycle,
benchmark and workload scenarios) keeps its base bound (90 s, 120 s or the runner's
`shutdown_timeout`) and then extends in 30 s steps, to a 300 s cap from the request, only while
the boot log shows in-band progress within the last 60 s: a shutdown-machine phase marker seen for
the first time, a `[JIT ...] first compile in 64KB region` line (a code region the guest never ran
before in this process), or a new `[APP]` front-application tuple. `[GCLK]`, `[HB]`, ordinary
compiles and repeated lines do not count, because they keep printing during a stall. A final
timeout is `UNMEASURED: load-confounded shutdown` only when progress was still occurring at the
cap AND load5 was above 4 (ns-loadgate's QUIET ceiling); everything else is a FAIL that names its
class (`shutdown stalled` or `slow shutdown`). The record (`shutdownWait` in the boundary
receipts, `shutdown_wait` in the run_newworld results) carries the extensions, load1/load5 at the
request, the confirm and the timeout, and the last heartbeat `cpu=`. The native install runner
exits 5 on UNMEASURED and the golden driver prints `GOLDEN-PATH: UNMEASURED
load-confounded-shutdown stage=install`; run_newworld and persistence report INCONCLUSIVE; the
sse2e scenarios still score FAIL with the classification in the reason. On a packaged boundary
timeout the runner SIGTERMs the exact lease-owned emulator and waits up to 120 s for its exit drain
before writing the receipt, so the RAM image and exit counters describe the stalled guest. The
progress printers are the JIT's, so without the JIT, or on lanes whose code does not pass that
compile path, the wait is the old fixed bound. `NS_E2E_SHUTDOWN_PROGRESS_CAP_S=<seconds>`
changes the cap; a value at or below the base disables extension.

Before the Power key goes down, the emulator also sends a key-up for every
modifier except Caps Lock that the guest KeyMap shows held, and logs it as
`[POWER-RECEIPT] modifier-release keys=...` ([#2564](https://github.com/khawkins98/NewSheep/issues/2564), in [#2562](https://github.com/khawkins98/NewSheep/issues/2562)). That line means a key-up had been
lost earlier; the mitigation does not fix the loss. Automated Shut Down and Restart are quiet by
default ([#2561](https://github.com/khawkins98/NewSheep/issues/2561)): host audio is silenced from the Power press until the dialog clears, and
`NS_QUIET_SHUTDOWN=0` keeps the alert sound. Receipt formats are in
[DIAGNOSTICS](../SheepShaver/docs/DIAGNOSTICS.md#machine-layer--mmio--devices).

**Audio on 9.2.2 ([#2087](https://github.com/khawkins98/NewSheep/issues/2087)).** `make e2e` runs with `nosound true`, so it says nothing about sound.
`make e2e-audio-922` (`e2e/run_audio_922.py`) boots the same lifecycle with sound on, SDL's
`disk` audio driver writing the host PCM to a file (the speakers stay silent), the default-off
`NS_AUDIO_OUT_RECEIPT=1` receipt armed, and `NS_QUIET_SHUTDOWN=0`. Its stimulus is the guest's
own Shut Down alert sound, played through the native AWACS sound component after the Power key.
PASS needs an audible native `[AUDIO-OUT]` burst after `[BOOT] host shutdown requested` **and** a
PCM file holding at least as many non-zero frames as the receipt counted. A missing receipt,
closed device, missing capture or missing stimulus is UNMEASURED (exit 4), never PASS. It does
not cover a startup chime: none exists in the emulator or the guest on this arm. SheepStation's
optional chime is a host-side `afplay` of a bundled WAV that never passes through SheepShaver.
It also does not cover CoreAudio itself or application sound. `make e2e-sound-panel-922`
(`e2e/run_apps_922.py`) adds one control-panel sound (the Sound panel's Main Volume feedback)
with the same two instruments; `make e2e-simpletext-922` is a second app lifecycle (launch,
type, save, Quit, Shut Down, default VM policy; `vm=` on the verdict line names which ran).
`make e2e-clipboard-922` is the one app lane with host clipboard sharing on
([#3741](https://github.com/khawkins98/NewSheep/issues/3741)): it boots the emulator with
`NS_CLIPBOARD_PASTEBOARD_NAME` naming a fresh private pasteboard and pastes, in one SimpleText
session, a 29,000-character plain-text copy, a short token, a second long copy, the token as RTF
plus plain text, a 64x48 PNG and the token again (`--clipboard-steps` picks a subset; repeats are
allowed). Each paste needs the emulator's `[CLIPBOARD] host import` receipt for its change count
with that flavour's sizes and an unchanged host change count, so a guest frozen inside `GetScrap`
fails within 30 s (the lane arms the observation-only `NS_NESTED_STUCK_MS=4000` witness). The final
token is copied back guest -> host, must not be re-imported, and is read back from the saved file
on the stopped clone. Each receipt must also show the staged replay (`depth=stub`, `put=` equal to
`staged=`), so a build without the `GetScrap` stub fails; `--clipboard-base-arm` drops only that
requirement for before/after runs on such a build. The final Quit-to-Finder check reads
foreground-v1 snapshots (`NS_UI_FOREGROUND_SNAPSHOT=1`), because a plain snapshot reports whichever
process the guest idles in, and background-only processes such as the Control Strip Extension idle
there for most of each half-second at some boots. `--clipboard-vm-off` boots the VM-off arm. It never touches the host's general pasteboard, which every lane and the person at the Mac
share: it requires the emulator's `pasteboard=named:<name>` witness and releases the private
pasteboard on exit. It is opt-in and not part of `make e2e`. Every other test boot has host clipboard sharing
off by default: every e2e runner passes `ss-slot-boot.sh --test-boot` (`sse2e/harness_boot.py`), which
writes `noclipboard true` into run-local prefs that omit the key, and the direct-launch templates under
`SheepShaver/e2e/config/` pin it ([#3741](https://github.com/khawkins98/NewSheep/issues/3741), maintainer decisions 2026-12-04; the pasteboard is shared with
the person at the Mac and other lanes, [#561](https://github.com/khawkins98/NewSheep/issues/561)). The app lanes also keep their `--noclipboard true` argv
pins. Hands-on `sheep boot` / `make boot` keep sharing on, and so do SheepStation-launched lanes: the app
writes `noclipboard false` (the product default) and the harness default leaves its launches alone. The app Make targets take shared admission with automatic slot selection. Set
`NS_E2E_SLOT` to request a specific slot. Like `make e2e`, all three open the emulator window and need a logged-in GUI session. The two `run_apps_922.py`
lanes resolve `disk-apps-922` through the shared sheep asset resolver and boot only a private
clone. The existing `NS_E2E_APPS922_DISK` override wins over `NS_SHEEP_DISK_APPS_922` and the
ordinary staging/configuration/legacy routes. Missing media, including a nonexistent explicit
override, retains `result.json` with a clear missing-asset reason and returns UNMEASURED
(exit 4), without falling back from an explicit override. Resolution alone does not qualify the
installed disk's contents; see the [runner contract](../SheepShaver/e2e/README.md).

**Guest Software Update and authentic Shut Down ([#3011](https://github.com/khawkins98/NewSheep/issues/3011)).** All ten installed 9.2.2 disks checked on the
maintainer host have Mac OS 9's weekly Software Update check switched on, created at first boot;
the supported install journey's own output is no exception. On its scheduled evening the
background "Software Update Engine" starts 20-40 s after the Finder (SUSPECTED to be waiting on
Apple's retired update server), and while it runs the guest clears a confirmed Shut Down dialog
and never powers off. Lanes that end in an authentic Shut Down handle it in two layers
([runner table](../SheepShaver/e2e/README.md)):
- **Recognition, every lane listed there, through one predicate** (`stall_excuse`). Only a Shut
  Down timeout with no crash signature, `$AF0` clear in every reading, and the Engine sampled
  after the request (dialog cleared, no panel sighting before it) is
  `UNMEASURED(guest-software-update-running)`, never PASS; any exit, error or crash stays FAIL.
- **A declared step.** `e2e-simpletext-922`, `e2e-sound-panel-922`, `e2e-installed-target` and the
  `e2e-webview-*` guest phases default to `--guest-su-schedule off`:
  the two-byte weekday mask is cleared in the run's private clone (never the source), and the
  verdict line says `su_schedule=disabled-on-clone(sha=...)`. The guest keeps the real date.
  Installed-target is a product gate run constantly, and a gate that is UNMEASURED one evening a
  week gets worked around; the schedule itself is tracked as a product issue ([#3013](https://github.com/khawkins98/NewSheep/issues/3013)).

When it fires, and how sure we are: the weekday mask is `1 << dayOfWeek` of the first boot.
VERIFIED with one pinned-clock boot per cell: the Thursday-first-boot productivity disk fires Sat
18:30 and 20:00, not Thu 20:00, Sat 18:00 or Sun 20:00 (Friday not probed); the Friday-first-boot
`journey-g1` disk fires Sun 20:00. INFERRED from those cells, not separately verified: two
weekdays after the first-boot weekday, from the first-boot time of day (a Saturday disk would
fire on Mondays). `make e2e-nvram` / `tools/gates.sh nvram` keeps every stage `as-installed`
(it compares NVRAM across boots of one disk) and says `su_schedule=as-installed`.

What the step hides, by design: Mac OS 9's own scheduled Software Update. That behaviour is a
product question measured separately ([#3011](https://github.com/khawkins98/NewSheep/issues/3011)); run a lane with `--guest-su-schedule as-installed`
to see it. A guest-clock pin (`NS_RTC_EPOCH`) was rejected as the lane mitigation: it changes the
date every file and application sees, and a fixed date still fires on any disk whose schedule
falls before it (a Friday-11:01 disk exists). It stays a diagnostic for reproducing a firing day.

*Incident, 2026-11-14 (Saturday).* From about 18:07 local, `make e2e-simpletext-922` and the
import-source WebView lanes stalled at Shut Down on every binary, including one built before that
day's merges; the health check measured 0/3 SimpleText passes on main and 2/2 with the guest clock
pinned to noon. The productivity and import-source disks fire on Saturdays from 18:07 and the
`journey-g1` installed-target disk on Sundays from 18:41 (measured stalling at Sunday 20:00); with
`E2E_INSTALLED_TARGET_ARGS=--guest-su-schedule=as-installed` that lane reports
`shutdown=UNMEASURED(guest-software-update-running)` on Sunday evenings. Recognise it in
one grep: `grep -a "Software Update Engine" boot.log` (an `[APP] frontApp=` or `[POWER-RECEIPT]
app=` line; the product profile prints few `[APP]` lines), with `[BOOT] dialog cleared` and no
`POWERDOWN`. Evidence: `lead-20261114-main-health/` and `lead-20261114-su-shutdown/` under the
[#2886](https://github.com/khawkins98/NewSheep/issues/2886) dumps folder.

`make -C SheepShaver e2e-net-fetch-922 SYSTEM=/path/to/installed-922.dsk`
checks a local HTTP transfer through default GMAC/slirp, on the product v02.28 x
default VM policy arm ([#3451](https://github.com/khawkins98/NewSheep/issues/3451): guest-controlled with VM started, or hybrid with a decline;
`--coherent-vmon` pins explicit `NS_M18_GUEST_VM_OFF=0`), with native NVRAM ON by default. The shared creator owns
a fresh private device; PASS also requires its in-band OWNER and stopped-bank
witnesses. `NATIVE_NVRAM=off` (direct runner: `--native-nvram off`) keeps the
legacy launch. The fixture must record the exact nonce GET and a completed
response with the expected token, size and digest. VNC input echo and fresh
UIDUMP address/title observations are retained; screenshots and bounded TCP
traces are advisory, and OCR does not gate. `E2E_NET_FETCH_ARGS=--gmac-off`
requires a current UIDUMP IE connection error naming the token and no request;
unreadable error text is UNMEASURED. The target owns shared boot admission and
private media, records load, and caps each headless guest at 360 seconds. See the
[e2e runner contract](../SheepShaver/e2e/README.md#local-http-fetch-922)
for configurable Finder paths, prerequisites, artifacts and limitations.

`make -C SheepShaver e2e-sheepssl-922` (opt-in, not part of `make e2e`) qualifies the
SheepSSL HTTPS bridge for the default-on tracker ([#3757](https://github.com/khawkins98/NewSheep/issues/3757)). It needs an emulator configured
`--with-sheepssl`; on any other build the bridge arms are UNMEASURED. Each run boots once:
one browser (`E2E_SHEEPSSL_ARGS="--browser ie5"`; Navigator by default) and one bridge
setting (`--bridge off`), pinned on the command line as `--sheepssl on|off`, on a private
`disk-apps-922` clone with native NVRAM off. The bridge state lives in a fresh per-run
`NS_SHEEPSSL_DIR` that is deleted afterwards. The run FAILs if the account's real
`~/Library/Application Support/SheepStation/sheepssl` changes. The verdict does not depend
on the public internet. The lane passes its throwaway CA as `NS_SHEEPSSL_TEST_ANCHORS`, which
the engine trusts for `*.localhost` upstreams only, and requires the
`[SHEEPSSL] test_anchors=loaded scope=.localhost` witness naming that CA's SHA-256. It then
scores local fixture arms on host port 443: a fresh-token render, plus expired, wrong-host and
self-signed sites. Each failing site must show the bridge error page with
`upstream_bytes_to_guest=0`. The bridge logs only the method, site and first path segment, so
every URL carries the run token as its first segment (`/tok-<8 digits>/`). The lane keeps that
default logging rather than setting `NS_SHEEPSSL_LOG_URLS`. Optional public extras run against
example.com and badssl.com (`--public off` skips them). They are marked `(info)` in the verdict
line and fail the lane only on a security finding, never on network flakiness. A plain-HTTP
control runs in every mode. With the bridge on, a `simplify-state` arm requires the
`[SHEEPSSL] html_simplify=` witness to match the pin (`off source=default` unless
`--simplify on`). `--simplify on` ([#47](https://github.com/khawkins98/SheepStation/issues/47), bridge on only) sets `NS_SHEEPSSL_SIMPLIFY=1` and adds two local
arms on a synthetic UTF-8 page (`/tok-<n>/simple`): `simplified` (a new connection logs
`html_simplify=rewritten ... link=1` and the title matches) and `view-original` (the lane
clicks the banner's link, found as the blue text on the banner's grey bar, or types
its URL when it cannot find it, recorded as `method`, which scores the arm UNMEASURED because it
proves the marker but not the link; the bridge must log
`html_simplify=original`, must not rewrite that page, and the fixture must never see the
`sheepstation-original=1` marker). Each also saves a `<arm>-window.png` crop of the page
window. The lane prints `SHEEPSSL-922-VERDICT:` and writes `result.json`.
Never set the macOS pasteboard, keychains or trust settings for it: the lane needs none of
them.

For the [#2107](https://github.com/khawkins98/NewSheep/issues/2107) VM-off wild-fetch diagnostic, add
`NS_E2E_INSTALL_JIT_GAP_TARGET_ONCE=1` to the visible golden command. The packaged
runner then forwards `NS_JIT_GAP_TARGET_ONCE=1` to each emulator launch; setting
only the ambient emulator flag does not arm the packaged guest. Check for
`[JIT-GAP-TARGET] ARMED` and at most one `OBSERVED` branch receipt in its boot log.
This locates the immediate taken indirect transfer into the bounded gap, not
the writer of LR or the reason it held that value.

Its tour runs one allowlisted, phase-owned packaged session at a time and rejects unknown phases
before a service can launch. It waits for the literal canonical executable identity between states
without reaping unrelated processes, then asserts the generated fixture identity before navigation;
a wrong empty/populated/unreadable surface is a gate failure, not a skipped branch. The fast
WebView-spec check includes deterministic bogus-phase and dual-process ownership controls.
It also enforces the fresh-element rule ([#2567](https://github.com/khawkins98/NewSheep/issues/2567), part of [#2559](https://github.com/khawkins98/NewSheep/issues/2559)): `render()` replaces `#app` on
every state change, so in the smoke, confirms and tour specs a raw `el.click()` or non-reverse
`$(sel).waitForDisplayed()` fails `pnpm check:webview-specs` (part of `pnpm check`, and so of
`make e2e-smoke`). Use the helpers in `SheepStation/test/webview/fresh-element.ts`
(`freshClick`, `waitForFreshDisplayed`, `freshText` and the others), which re-query the selector
on every try. The lint is a line scan; reads such as `getText` follow the convention by review
only ([rule text](../SheepStation/test/check-webview-specs.py)).
The two Rust disk-graft integrations require the private 9.2.2 ISO and run as the named variation
`make test-siliconsheep-private-storage`; they are never auto-enabled merely because that file exists.
The packaged-WebView phases that are intentionally outside the golden path are listed by
`make -C SheepShaver e2e-webview-variations`; each has its own `e2e-webview-*` target. Two retained
debug aliases do not duplicate gates: golden-path `return` supersedes `console-close`, and
`console-interaction` supersedes `console-live`.

The completion action has a focused packaged check:
`make -C SheepShaver e2e-webview-install-completion`. It uses a private copy of
`NS_E2E_NEWWORLD_IMPORT` (default `macos922-import-source.dsk`) and the `iso-922` installer.
It selects the installer through the production media command, checks dialog cancellation,
graphics cancellation and startup-error recovery, then confirms **Eject CD & Start Mac** and
requires automatic startup from that Mac's disk, a settled 9.2.2 Finder and authentic shutdown.
It qualifies the completion action on an already installed disk; the golden path owns the real
installation. The source disk and installer are never written.

---

## The core idea: you already have the oracle

The single most powerful correctness tool is built into the CPU core:

**`NS_JIT_VERIFY=1`** (gated in `ppc-cpu.cpp`) re-runs **every JIT block through
the interpreter** and compares register state after each block. It reports the first
divergences with the block PC and opcodes. It is a *differential oracle*: it turns
**any program you run** into a JIT correctness test against the trusted interpreter.

This reframes the whole question. You don't need a self-grading test app — you
need **workloads that drive broad code coverage**, run once under VERIFY. "What's
the best functional test app?" becomes "what exercises the most code paths?"

Two caveats:
- **VERIFY is extremely slow** (every block runs twice + a comparison). Workflow:
  run a demanding workload *once* under `NS_JIT_VERIFY=1` to shake out
  divergences, then run it normally for speed/behaviour.
- It only catches **JIT ≠ interpreter**. If both are wrong identically it won't
  flag it (rare — the interpreter is decades-proven). It is a faithfulness check
  of the JIT against the interpreter, not against real silicon.

---

## Automated tests (fast, run these on every change)

This section explains CPU/JIT correctness strategy. The authoritative target-to-prerequisite-to-
proof index for product and live guest gates is
[`../SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md); do not copy its acceptance contracts
or campaign results here. Use `make -C SheepShaver help` for the executable target list.

| Test | Command | Gate |
|------|---------|------|
| **JIT↔interp equivalence — THE codegen gate** | `cd SheepShaver && make test-jit` | score=100 — count: `make harness-count` |
| JIT content-validated reuse ([#2601](https://github.com/khawkins98/NewSheep/issues/2601)) | `cd SheepShaver && make test-jit-content-reuse` | Native fixture passes with `NS_JIT_CONTENT_REUSE` at `0`, `1` and `shadow`; also included by `test-jit`. The opt-in `make test-jit-content-reuse-mutations JIT_CONTENT_REUSE_MUTATION_ARTIFACTS=<fresh dir>` kills four key-element mutants and is not in CI |
| JIT guest-generated code | `cd SheepShaver && make test-jit-guest-codegen` | Guest `icbi`/`isync` reach the JIT through `execute()`; variants a–h (no XLATE; defined in `jit-test/run-jit-guest-codegen.py`) match pre-registered values, with native-buffer and survivor witnesses; b, c and d's second buffer pin the emulator's current stale choice (architecturally undefined), not hardware behaviour; also included by `test-jit` |
| Host alias-tail accesses under a foreign SDR1 | `cd SheepShaver && make test-jit-host-tail-foreign` | 10 arms (interpreter and JIT dispatch): an IR=0 fetch of low physical code runs without any alias-tail host access; a `ReadMacInt32` on a host pthread resolves a Mac logical address through the NanoKernel identity's page list; inside a DR=1 HLE scope the same lookup keeps the live (refusing) behaviour; a CPU-thread no-scope access keeps the live map and fail-stops; a non-resident host-thread read fail-stops (`jit-test/run-host-tail-foreign.sh`, fixture `NS_TEST_FOREIGN_LOWFETCH`). No boot, no Virtual PC; also included by `test-jit` |
| Foreign-realm physical vectors | `cd SheepShaver && make test-jit-guest-vectors` | `test_guest_vec_route` (realm table, gate spelling, stub/slot check incl. every load-bearing word) then 31 checks (15 arms on interpreter and JIT, plus interpreter/JIT REGDUMP parity): DEC, EXT, taken trap, FP and AltiVec unavailable enter their planted physical stubs and reach the foreign handler with the stub's r1/LR and the interrupted r1/LR in SPRG1/SPRG2; foreign `sc` runs the 0xC00 stub and refuses a damaged stub or empty slot; kernel realm and `NS_EXC_GUEST_VECTORS=0` keep today's routes (`routed=0`); a wrong stub word or empty slot fail-stops with a receipt; ISI/DSI under a foreign SDR1 + SPRG0/SPRG3 enter 0x400/0x300 and retry through the foreign HTAB (`jit-test/run-guest-vectors.sh`, fixtures `NS_TEST_GUEST_VECTORS`, `NS_TEST_MMU_FOREIGN_VECTORS`). No boot, no Virtual PC; also included by `test-jit` |
| NanoKernel KDP identity vs a foreign SDR1 | `cd SheepShaver && make test-jit-nk-kdp-identity` | 24 arms on interpreter and JIT: SDR1-write classification (established, foreign, kernel-return, relocated, relocated-late, ambiguous-follow) through the shared `execute_mtspr` seam asserting what `ns_nk_live_kdp_base` returned (`live_kdp=`), a published Stage 6 EDP frame (foreign does not stop; ambiguous-follow, late relocation and the escape do), `NS_NK_KDP_FROM_SDR1=1` escape and refusal, and foreign-HTAB DSI/ISI fault round trips with the escape as negative control (`jit-test/run-nk-kdp-identity.sh`); the state machine, late reconciliation, Restart across 128/256/512 MiB (only 256 MiB is a traced SDR1) and snapshot seeding are unit-tested in `SheepShaver/src/machine/tests/test_nk_kdp_identity.cpp`; `tools/test_nk_kdp_identity_wiring.py` pins the Restart, snapshot, HLE and WP3-seal wiring. No boot, no Virtual PC; also included by `test-jit` |
| Past-RAM unassigned access ([#2620](https://github.com/khawkins98/NewSheep/issues/2620)) | `cd SheepShaver && make past-ram-unassigned-test test-past-ram-unassigned-live` | Decoder/policy unit test and the production SIGSEGV-handler fixture pass; both also included by `test-jit` |
| JIT invalidation observer semantics | `cd SheepShaver && make test-jit-invalidation-profile` | Callable range/RAM/arena/page/report cases pass; also included by `test-jit` |
| JIT indirect-branch observer | `cd SheepShaver && make test-jit-indirect-profile-native` | Default-off silence, native `blr`, armed-zero reporting, and bridged `bcctr` target capture pass; also included by `test-jit` |
| JIT ABI-vs-chain profiler accounting | `cd SheepShaver && make test-jit-dispatch-profile-native` | Same native chain workload is silent when off; armed generated entries conserve ABI + chained entries; also included by `test-jit` |
| Interpreter determinism (default) | `cd SheepShaver && make test-opcodes` | score=100 — *but see note* |
| Single opcode vector (JIT path) | `NS_TEST_HEX=<hex> NS_TEST_JIT=1 make test-opcodes` | — |
| **Differential op-sweep + auto-referee** (AltiVec/FP, interp-vs-JIT via the real emulator) | `cd SheepShaver && python3 tools/diagnostics/jit-diff-sweep.py` | FAIL=0 (run-stamped JSONL + repros under `$NS_RUN_DIR`) |
| ROM harness (headless JIT exerciser) | `cd SheepShaver && make test-rom [ROM=<raw 4 MiB OldWorld ROM>]` | `[test-rom] VERDICT=PASS` (exit 0). Default ROM is asset `rom-copland-tnt`, else the old Linux CI path. Scope is every scanner block over the whole ROM ([#1948](https://github.com/khawkins98/NewSheep/issues/1948): `68912/68912` on `96CD923D`, well under 1 s; it was the first 10K blocks). `FAIL` (1) = the harness reported failures; `REFUSED` (2) = missing, unreadable, wrong-size or compressed `<CHRP-BOOT>` ROM, nothing run; `UNMEASURED` (3) = no score line, 120 s watchdog, or a clean score whose scan printed `STOPPED SHORT`. Only exit 0 is a pass ([#1893](https://github.com/khawkins98/NewSheep/issues/1893)) |
| Heartbeat warning/format regression | `cd SheepShaver && make test-heartbeat` | all synthetic rule checks pass |
| VDE endpoint replacement | `cd SheepShaver && make test-vde-reconnect` | Real libvdeplug initial send, two classified switch losses, bounded retries, explicit host-generation reset/reopen, exact four-open/four-close ownership, and bounded probe exit. This is host transport evidence, not guest traffic; URL plugins require restart after loss because their open has no bounded contract. |

For live guest, packaged-product, storage, application, presentation, and timing gates, use the
[E2E target index](../SheepShaver/e2e/README.md#the-toolkit-at-a-glance). It owns prerequisites,
positive controls, verdict boundaries, artifact retention, and limitations. This strategy document
intentionally does not repeat them.

---

## Testing AltiVec instructions (read this before adding vector vectors)

AltiVec is the most trap-laden corner of the harness — four rounds of vacuous or
wrong AltiVec vectors shipped in 2026-06 before this was written down. The rules:

**1. Use the generator, not hand-encoded hex.** `jit-test/gen-altivec-vectors.py`
encodes correctly and documents the traps. Run it, splice the output into
`run.sh`, gate with `make test-jit`. To add an op: add one `p(...)` line and
re-run. Hand-encoding repeatedly produced illegal/no-op instructions.

**2. VX-form XO is UNSHIFTED.** Unlike X/A-form (XO at bits 21-30, emitted `xo<<1`),
VX-form AltiVec ops put an 11-bit XO at bits 21-31 with no shift. Shifting it
yields an illegal no-op that leaves `vD` untouched — a silent vacuous pass.

**3. The result must reach a GPR, with op-dependent, non-uniform operands.**
REGDUMP captures GPRs only (not VRs/FPRs), so every vector must
`op -> stvx v2 -> lwz result into r5/r6`. Multi-lane semantics must expose every
relevant result word; reading only lane 0 can hide a lane permutation. The operands
must actually exercise the op:
   - **Vacuous** = result never reaches a GPR (→ r5=0 in both modes → trivial pass).
   - **Masking** = result reaches a GPR but operands are *symmetric* so the op's
     defining property isn't tested (e.g. `vmuleub` with byte-uniform inputs:
     even/odd selection gives the same product). Use **distinct per-lane** operands
     (`lvx` a `00 01 02 … 0F` pattern), not `vspltisb` uniform splats, for any op
     whose semantics depend on element *position*.

**4. The ev_mixed byte-order trap (the deep one).** The VR is stored in the
interpreter's `ev_mixed` order (`ppc-operands.hpp`): bytes are reversed *within*
each 32-bit word, word order preserved. The JIT's `emit_load_vr` loads that raw,
so NEON lane `i` holds PPC element `byte_element(i)`, not `i`. **Any op whose
semantics depend on sub-word byte position is suspect.** Status (2026-06-04):
   - **Correct/fixed:** `vspltw`, `vsldoi`, `vspltb`/`vsplth` (remapped), the full
     `vmrgh*`/`vmrgl*` merge family (byte/halfword via the per-op `REV32.16B`
     normalize in `emit_vmrg`; words are plain `ZIP.4S`), `vpkuhum` (same normalize
     + `UZP2.16B`), the even/odd unsigned byte multiplies `vmulo/eub` (`emit_vmul_byte`:
     UZP1/UZP2 select + `UMULL.8H` widen + `REV32.8H`), and all element-symmetric ops.
   - **✅ FIXED + vectored 2026-06-07:** halfword multiplies `vmul{o,e}{u,s}h`
     (`emit_vmul_hword`), all 7 packs (saturating `vpk{sh,uh,sw,uw}{ss,us}` via
     `emit_vpk_h2b`/`emit_vpk_w2h` + modulo `vpkuwum`), and the **1-5-5-5 pixel family**
     `vpkpx`/`vupkhpx`/`vupklpx` (`emit_vpkpx`/`emit_vupkpx`), with every packed or
     expanded result lane exposed through r5-r8. Signed byte multiplies
     `vmulosb`/`vmulesb` have separate sign-crossing, full-result scored vectors. The
     sum-across `vsum*` family also exposes all four result words, including the word-3
     `vsumsws` result. 🔜 **New derivations remain:** scaled converts `vcfsx`/`vcfux`
     (UIMM scale, at their real XOs 842/778).
   See the `case 12` / `emit_vmrg` note in ppc-jit.cpp; the global load/store REV32
   approach is ruled out (per-op is the path).

**5. Differential gate is the oracle, but it can't catch masking.** `make test-jit`
diffs JIT vs interpreter — a real divergence fails, a correct op passes. But a
*masking* vector passes while testing nothing, and a *vacuous* one passes too.
The harness preflight catches malformed/duplicate vectors, **not** vacuousness —
that defense is the generator's distinct-operand construction. When in doubt, run
the vector with `NS_TEST_HEX=... NS_TEST_DUMP=1 NS_TEST_JIT=0` and confirm r5 holds
the value the comment claims.

**6. Validate against real AltiVec software** (the gold standard). The harness
covers individual ops; a real app exercises them in combination and at scale.
Best target: an AltiVec LAME-based **MP3 encoder** (DSP-heavy, deterministic).
   - **Differential boot:** add `--env NS_JIT_VERIFY=1` to `tools/sheep boot --profile
     <workload-profile>`; it re-runs every JIT block through the interpreter and prints the exact
     block/opcode that diverges. The explicit workload profile must own a private copy of the app
     disk; never run this diagnostic through user preferences.
   - **A/B output:** encode the same WAV/AIFF with NEON JIT (default `v02.28` G4/AltiVec on) vs
     `--skip-opc4` (`NS_JIT_SKIP_OPC=4` — forces only AltiVec opcode-4 to the C++ interpreter) or
     full interpreter (`NS_USE_JIT=0` paired with `NS_M18_GUEST_VM_OFF=1`, since `NS_USE_JIT=0`
     aborts on VM-on after publish); deterministic encoders should produce matching decoded output.
   - **Shipped Audion workload (`#3536` / `#3574`):** `SheepShaver/e2e/run_audion_workload.py`
     drives Panic Audion 3.0.2 (`--encoder pmlame`) on `newworld-e2e-v0228`, extracts the saved
     MP3 via read-only HFS+ inspection, verifies decoded WAV frames (`afinfo`/`afconvert`), and
     records `[ALTIVEC-CENSUS]` receipts (and optional `--verify-playback` `[AUDIO-OUT]` receipts).
     Note that the merges, packs, and halfword multiplies listed above were fixed and vectored in
     2026-06.
   - Other exercisers: QuickTime AltiVec codecs, Photoshop AltiVec filters,
     GraphicConverter.

---

## Guest workload coverage

The differential harness is the primary code-generation gate, but it cannot cover every floating-
point mode, application interaction, device seam, or timing pattern. Add a guest workload when the
changed path needs system-level evidence:

- **Floating point:** Kahan's Paranoia is self-grading and covers rounding, guard digits, overflow,
  and underflow beyond the boot-free FP vectors. Compare JIT and interpreter runs; any difference is
  a JIT defect even when both complete.
- **Broad CPU and I/O:** a deterministic CodeWarrior, MPW, or Retro68 build exercises integer, FP,
  memory, and filesystem paths and produces a byte-comparable output.
- **Timing and full stack:** a reproducible game timedemo exercises CPU, QuickDraw, sound, VBL, and
  interrupt behavior. Royal Flush, The Dig, and A-Train are historically useful concurrency/timing
  stressors, but an upstream-x86 failure is context, not proof of an ARM64 defect.
- **AltiVec:** use an application whose vector path is positively observed with `NS_JIT_PROFILE`;
  CPU advertising alone does not prove vector execution. AltiVec is enabled by default (`altivec
  true` in `prefs_items.cpp`) and retains the context-save and VSCR limitations documented in the
  User Handbook.
- **Device diagnostics:** MacBench, TechTool, Snooper, and Norton primarily exercise modeled devices
  and host integration. They complement rather than replace JIT equivalence.

Run correctness-sensitive workloads once with `NS_JIT_VERIFY=1`, then separately without observer
overhead for behavior or performance. The maintained title catalog, acquisition notes, and current
capability caveats live in [`MACOS9-STRESS-WORKLOADS.md`](dev/MACOS9-STRESS-WORKLOADS.md); measured
performance belongs in its owning issue or PR, reported as [BENCHMARKS.md](BENCHMARKS.md#work-reuse-and-capacity)
describes.

### L8 modern and preservation guest workload corpus

[`SheepShaver/e2e/l8_workloads.py`](../SheepShaver/e2e/l8_workloads.py) registers the six L8
external guest test targets (offline unit gate:
[`SheepShaver/e2e/tests/test_l8_workloads.py`](../SheepShaver/e2e/tests/test_l8_workloads.py)).
Every entry is an **external guest binary or preservation image only**: strictly zero source code
from any target is imported into the host emulator, and any target without a local media path on
disk fails closed as `UNMEASURED` (CLI exit `3`).

| ID | Target | Kind | Profile constraints & verification scope |
|---|---|---|---|
| `os9-enforcer` | `matjam/os9-enforcer` | External guest binary | Requires exact `v02.28` ROM (`newworld-native-product-v0228`), Coherent Memory, `256 MiB` RAM, and guest-controlled VM (`NS_M18_GUEST_VM_OFF=0` or unset inside `#3451` scope; `NS_M18_GUEST_VM_OFF=1` is refused). Local media absent → `UNMEASURED`. |
| `classic-media-center` | `smithwicks-red/classic-media-center` | External guest binary | Mac OS 9.2.2 (`v02.28`), `256 MiB` RAM, audio enabled. Local media absent → `UNMEASURED`. |
| `h264-classic` | `smithwicks-red/h264-classic` | External guest binary | Mac OS 9.2.2 (`v02.28`), `256 MiB` RAM, audio enabled. Local media absent → `UNMEASURED`. |
| `idea-on` | Troy Innocent `IDEA_ON>!` | External preservation media | Missing `BINCUE` CD-DA caveat: SheepStation has no BIN/CUE parser (`--with-bincue` was retired with BasiliskII); native ATAPI mounts 2,048-byte ISOs only, refuses `.bin`/`.cue`, and leaves CD-DA tracks `UNMEASURED`. Local media absent → `UNMEASURED`. |
| `macsurf` | `ptrickyy/macsurf` (`v1.3.1`) | External guest binary | Requires `256/512 MiB` guest RAM against its `164/194 MB` `SIZE` memory partition (`64/128 MiB` is refused). **Verification separation:** `MacSurf` v1.3.1 performs TLS 1.3 in-guest and is verified to traverse SheepSSL's `outcome=plain-relay why=modern-tls` path (`sheepssl_bridge.cpp`), distinct from `UNMEASURED` corpus targets lacking local media on disk; without `--media`, local preflight still fails closed as `UNMEASURED`. |
| `aura` | `matjam/aura` | External guest binary | Mac OS 9.2.2 (`v02.28`), `256 MiB` RAM, audio enabled. Local media absent → `UNMEASURED`. |

To measure observer overhead itself, use the distinct [#911](https://github.com/khawkins98/NewSheep/issues/911) protocol rather than
weakening the observer-free timing gate. Build the emulator first, then run
`make -C SheepShaver e2e-newworld-jit-profile`; the target intentionally does not
compile before acquiring the machine-wide lease and fails if the binary is stale.
One lease and binary own a drift-balanced 4+4 A/A followed by 4+4 A/B. Ordinary
host activity is allowed, while foreign emulators remain excluded.
`NS_JIT_PROFILE` is composite: generated-body,
dispatcher timing/map, interpreter-fallback, and compile-time classification
work are all named in the result. OFF liveness must be absent, ON liveness must
be present, and slot saturation is rejected. The observable is launch-to-Finder-
READY duration, not direct profiler CPU time and never a performance-treatment claim.
The campaign launches A/B only when A/A's maximum adjacent absolute variation
is at most the predeclared 5% Finder floor; otherwise it stops `INCONCLUSIVE`.
For each lifecycle it also measures median unrelated CPU during the actual
launch-to-READY window. A/B qualifies only when every pair's CPU-point imbalance
is no worse than the worst A/A pair under the same lease; this admits stable busy
hosts but rejects changing load that can masquerade as observer cost.
Foreign-emulator contamination aborts the remaining schedule immediately; the
completed raw children and outer census remain available for audit.
Failure before the first lifecycle child still records the campaign identity
and an explicit false observer-perturbation claim in `timing.json`.

---

### Fullscreen toolbar round trip (manual)

Run after changing the SheepStation Machine window's toolbar or fullscreen handling. macOS 27
once left toolbar buttons blank after leaving fullscreen while the CPU text kept updating; the fix
leaves toolbar visibility to AppKit (`setFullscreenHidden:` in
`SheepShaver/src/MacOSX/utils_macosx.mm`). Only the operator who owns the GUI should do this, with
no other guest or probe driving input, and take no fullscreen screenshots.

1. Capture the windowed toolbar and note the guest content size and window frame.
2. Enter and exit fullscreen twice.
3. After each exit, check button images and titles, the Power and Devices menus and the CPU label,
   and compare the restored content size and window frame.
4. Repeat on the real bundled app even if a standalone probe passes; compiling a probe does not show
   the toolbar pixels are right. Permanent toolbar absence in fullscreen is not promised, and older
   supported macOS versions are visually UNMEASURED.

## Run-to-run determinism runs: the input pin set ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) Stage 0)

A determinism run boots the **same binary on the same medium twice** and compares what the
guest saw ([#1938](https://github.com/khawkins98/NewSheep/issues/1938)). Several guest-visible
inputs come from the host and differ on every boot. Pin all of them, or the comparison reports
an input difference first and says nothing about timing. Both arms of a pair must use the same
pin set; record it in the pre-registration.

| Input | Pin | Why it differs unpinned |
|---|---|---|
| Guest RTC seed | `NS_RTC_EPOCH=<Mac seconds>` (decimal or `0x` hex; the same value on both arms). A malformed value exits with `[RTC-EPOCH] FATAL`. | `TimerConfigureGuestClock` (`SheepShaver/src/Unix/timer_unix.cpp`) otherwise seeds from host `time(NULL)`, which feeds the Cuda RTC and low-mem Time (`0x20c`). The pin fixes the seed only. Keep `NS_RTC_CLOCK` unset or `vm`: `NS_VIRT_TICK`/`NS_VIRT_TB` default it to `vm`, and `host` advances the RTC on host time ([#2016](https://github.com/khawkins98/NewSheep/issues/2016)). |
| XPRAM / NVRAM | **Nothing to add.** Launch through `ss-slot-boot.sh` and do **not** pass `--env HOME=...` or a vmdir argument. | The emulator reads `$HOME/.sheepshaver_nvram` (`LoadXPRAM`, `SheepShaver/src/Unix/xpram_unix.cpp`, non-Linux branch). The wrapper creates a fresh `RUNDIR=$SLOTDIR/runs/<date>.<pid>` and appends `HOME=$RUNDIR`, so the file is absent at start. `XPRAMInit` then zero-fills and `InitAll` (`SheepShaver/src/main.cpp`) writes the `NuMc` defaults. `SaveXPRAM` still writes into that run's rundir, but no later run reads it. On v02.28 this legacy file is not the guest's NVRAM; with `NS_NVRAM_NATIVE_WIRE=1` the persistent device is the `--nvram-store-dir` Store instead ([native NVRAM](newworld-boot/NVRAM.md)), so pin that Store's identity per arm. |
| Sound | prefs `nosound true` | The audio thread raises `INTFLAG_AUDIO` on a host schedule. The default is `nosound false`, and the wrapper's built-in headless prefs do not set it. |
| Network | no `ether` line (or `nonet true`) | `ether_init` returns early when `ether` is unset. A configured interface delivers `INTFLAG_ETHER` from a receive thread. |
| Serial | no `seriala`/`serialb` lines of your own | Serial threads raise `INTFLAG_SERIAL`. SUSPECTED, not checked: on macOS the defaults come from `DarwinAddSerialPrefs`, which enumerates host modem devices, so the default can differ between hosts. |
| Host input | no RPC/VNC client or GUI input during the run | RPC, VNC, or SDL input reaches the guest (`ADBKeyDown` and similar). |
| Disk First Aid auto-confirm | prefs `autorepair false`, and `NS_AUTO_CONFIRM_REPAIR` unset | `disk_repair_enabled()` defaults **on** (`autorepair` defaults to `true` in `SheepShaver/src/Unix/prefs_unix.cpp`), and the service may press Return on a host-tick schedule. |
| Medium | a fresh private copy per run (the wrapper's `disk` copy or `--clone-ata`), never a shared writable image | A guest write persists into the next run. |

The pin set removes host-seeded **inputs**. It does not make two runs agree by itself. To put
the timing sources on guest work as well, run both arms with **`NS_TIME_MODE=deterministic`**
([#2036](https://github.com/khawkins98/NewSheep/issues/2036)). It sets `NS_VIRT_TICK/TB/CLOCK=icount`, `NS_VIRT_EVENTS=cpu` and `NS_RTC_CLOCK=vm`, and the
boot log confirms it with a `[TIME-MODE] preset=deterministic` line and each subsystem's `ARMED`
receipt (details: ARCHITECTURE "Guest time"). Without the preset, every timing source
is still paced by host time: TB/DEC, the 60 Hz tick, scheduled device timers, the HLE Time
Manager, and the asynchronous `0x16a`/`0x20c`/`0x3f00` writes from host threads. Measuring where
the runs split is the job of [#1938](https://github.com/khawkins98/NewSheep/issues/1938) Stage A. Fixing it is Stage B. Also not covered here: `extfs`
(host file dates) and any `NS_SEED_MEM @SEC` or other wall-clock-gated diagnostic. Leave them
unset on determinism arms.

---

## CI runner queue

Three self-hosted runners serve pull requests: two labelled `contabo` and one labelled
`contabo-short`. The tool tests (`tool-tests.yml`, 4-worker sharded fanout on PRs and
`main` pushes, plus a nightly serial `schedule`), the 253-mutant SheepSSL C++ suite
(`sheepssl-units.yml`), generated-configure addressing probes (`configure-addressing.yml`),
machine unit tests (`machine-tests.yml`), and offline e2e harness units
(`e2e-harness.yml`) run on `contabo`. The fast source-contract and VDE checks
(`source-contracts.yml`), docs audit, PR lints and queue helpers below run
on `contabo-short`. Since 2026-11-20:

- **A closed or merged PR's runs are cancelled** by `cancel-closed-pr-runs.yml`. It does not
  touch the push-to-main runs a merge produces.
- **Superseded runs are cancelled** in every heavy workflow, including the e2e harness units,
  which had no concurrency group before.
- **A push to main skips a suite whose exact source tree already passed it on a PR**
  (`tree-dedupe.yml`, called by `tool-tests.yml`, `source-contracts.yml`,
  `sheepssl-units.yml`, `configure-addressing.yml`, `machine-tests.yml`, `e2e-harness.yml`
  and `siliconsheep-units.yml`). The
  comparison is on the git tree, so a PR merged after main moved has a different tree and runs in
  full. A skipped suite shows as skipped on the main commit and links the PR run that covered it.
  The check fails open: on any error the suite runs.

What this does not give: a verdict for a PR whose checks never ran. Merging while a check is
still queued leaves that check UNMEASURED; run its command locally and say so on the PR
(`make -C SheepShaver test-tools-ci`, `make -C SheepShaver test-configure-addressing`,
`make -C SheepShaver sheepssl-unit-test`, `make -C SheepShaver/src/machine check-portable`,
`make -C SheepShaver driver-lib && cd SheepShaver/e2e && .venv/bin/python -m pytest -q`).
`tools/gates.sh task-observer` in FAST
mode does not run `test-tools-ci`.

## Frontier/contract acceptance gates (TDD-for-the-fix)

The recon workflow is `recon -> root cause -> fix design -> implementation -> documentation`.
A step is missing between implementation and documentation: **an acceptance test that asserts
the fix actually achieves its goal.** Skipping it means a PR "implements the fix" but no
automated signal says the frontier moved. Add TEST between implementation and documentation:

```
recon -> root cause -> fix design -> [RED: write acceptance gate] -> implementation -> [GREEN: gate passes] -> documentation
```

### The poke-immune rule

The acceptance gate must assert the **faithful outcome** and must be **poke-immune** — it
cannot be satisfied by a diagnostic forge/poke that bypasses the real producer.

Concrete example (the [#101](https://github.com/khawkins98/NewSheep/issues/101) CFM/NameRegistryLib fix): `NS_M18_CFM_CONNECT` is a poke that
forges the `$ABE9` RoutineDescriptor to return `noErr` for every NameRegistry selector.
It unblocks the boot, but it makes NameRegistry lie — and NameRegistry is load-bearing on
NewWorld (hardware enumeration, driver matching, display, disk). A gate that ran
`NS_M18_CFM_CONNECT=1` and asserted "boot advances" would institutionalize the forge and
green-light progress built on a lie.

The faithful fix for [#101](https://github.com/khawkins98/NewSheep/issues/101) is the CFM continuation running and publishing NameRegistryLib in
the producer's CFM store S. The acceptance gate therefore checks for a NameRegistryLib
entry in CFM store S (`make cfm-contract-gate`, `SheepShaver/tools/core/cfm-contract-gate.sh`,
[archived contract](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-07/planning/newsheep/2026-07-01-cfm-publish-contract.md)). The poke forges downstream
and never writes a store-S entry — it cannot green this gate.

**General rule: choose an acceptance signal the faithful fix produces directly and a
poke or forge cannot satisfy.** Signs a proposed gate is NOT poke-immune:
- It asserts a boot-progress marker that the poke also advances.
- It reads a value the poke fabricates before the real producer runs.
- It passes when the poke is on AND when the fix is on — indistinguishable.

Signs a gate IS poke-immune:
- It asserts a side-effect produced only by the faithful producer (e.g. a CFM store entry
  that the forge path never writes).
- It can be written red (fails) before the fix lands, with the poke applied, confirming
  the poke cannot satisfy it.
- It reads a value whose producer is the exact code under fix.

### Red-first authoring

Write the acceptance gate **before** the fix lands, so it:
1. Documents the acceptance bar in a runnable form.
2. Turns green only when the faithful fix lands (not when a poke gets there first).
3. Becomes the merge gate AND the regression guard — one artifact, two jobs.

Workflow in practice:

```bash
# Step 1: write the gate script (SheepShaver/tools/core/cfm-contract-gate.sh or similar)
# Step 2: confirm it's RED on the current tree (no fix yet, or with the poke on)
make cfm-contract-gate   # -> FAIL (expected)
# Step 3: implement the faithful fix
# Step 4: confirm it turns GREEN
make cfm-contract-gate   # -> PASS (acceptance)
# Step 5: gate stays in the Makefile as the per-PR regression guard
```

The gate is cheap to keep — it runs without booting (static or probe-based signal) and
is faster than `make test-jit`. Once green, it blocks regressions forever.

### Per-change checklist addition for frontier fixes

For any fix that advances the NewWorld/HEAVY boot frontier or resolves a root-cause:

- [ ] **Write the acceptance gate RED-first** (before the fix, independently of the
  fix branch if working on a team).
- [ ] **Confirm the gate is poke-immune** (run it with the poke on; it must still fail).
- [ ] **Confirm the gate turns green** on the fix branch.
- [ ] **Wire the gate into the Makefile** so it is part of the per-PR regression suite.

Gate name convention: `make <topic>-contract-gate` (e.g. `make cfm-contract-gate`).
Script lives in `tools/` or `SheepShaver/tools/`; contract doc lives alongside the
plan in `docs/planning/newsheep/`. Both must be committed — a gate that lives only in
`/tmp` is not a gate.

---

## When VERIFY reports a divergence

1. Note the block PC and opcodes from the divergence report.
2. Reproduce in isolation: pull the opcode(s) into an `NS_TEST_HEX` vector and
   diff JIT vs interpreter (`NS_TEST_JIT=1` vs `0`).
3. If it reproduces, add it as a permanent harness vector in
   `SheepShaver/jit-test/run.sh` (regression lock-in), then fix.
4. Disassemble the actual guest instructions before theorising — see the lldb /
   address-arithmetic workflow in `SheepShaver/docs/DIAGNOSTICS.md` (never infer behaviour from
   register state alone).

This is the loop that turns a real-world divergence into a permanent, fast
regression test.

---

## Keeping this current (maintenance contract)

This project has a documented history of test/doc rot — claims that were true
once and silently went stale:
- "235/235" was cited as a JIT correctness gate for months; it was
  interpreter-determinism (`NS_HARNESS_MODE=interp`) the whole time and never
  exercised the JIT.
- A `the register allocator is disabled` source comment outlived the re-enable.
- Plan items marked "will do X" outlived X being done.

**Principle: prefer enforcement over prose.** A check that fails is worth ten
sentences that ask a human to remember. Where a fact can be machine-verified,
verify it; where it can't, *date* it so staleness is visible.

### Enforcement already in place (keep it; extend its ethos)
- `jit-test/run.sh` self-validates its own vector table before running (no
  duplicate names, every vector has bytecode + sentinel, strict token format).
  New test infrastructure should self-check the same way.
- `make test` runs **both** harness modes + the ROM harness, so the JIT gate
  can't be silently skipped. `test-rom` without a usable ROM exits nonzero with a
  named `REFUSED` verdict; before [#1893](https://github.com/khawkins98/NewSheep/issues/1893) it printed nothing (only make's bare `Error 1`),
  and a harness run that reported failures exited 0.

### Per-change checklist (changing `ppc-jit.cpp` codegen)
1. Run **`make test-jit`** (the JIT gate) — not just `test-opcodes`.
2. New/changed opcode codegen → add a **`test-jit` vector** that exercises it
   (and a **bench kernel** if it's perf-relevant). A change with no vector that
   would catch its failure mode is undertested.
3. Optimized a hot pattern → add/refresh the matching **bench kernel** and
   **re-baseline** (`jit-bench` writes a dated baseline; a stale baseline is a
   stale comparison).
4. Update the relevant `OPTIMIZATION-PLAN.md` item's status **with a date**, and
   delete any now-false "will do" wording. Don't leave a finished item phrased as
   pending.

### Freshness rules (so staleness is visible, not silent)
- **Date every claim** in the plan ("DONE (YYYY-MM-DD)") and every benchmark
  number. An undated number is presumed stale.
- **One source of truth per number.** Performance numbers live in
  `BENCHMARKS.md`; other docs *link*, never copy (the "235/235" bug was one wrong
  number duplicated across files).
- **`jit-bench` self-checks baseline freshness**: it warns if its baseline file
  is older than `ppc-jit.cpp`, so you never compare against a baseline that
  predates the code you're measuring.
- When you cite a harness score anywhere, **state the mode** (`test-jit` vs
  `test-opcodes`). A bare "236/236" is ambiguous and has burned us before.

### Where each artifact lives (so this doc stays the index)
| Artifact | File | Kept current by |
|---|---|---|
| JIT correctness gate | `jit-test/run.sh` + `make test-jit` | per-change checklist #1–2 |
| Microbench + kernels | `rom-harness/` (`jit-bench`) | checklist #3 + baseline self-check |
| Perf numbers | `docs/BENCHMARKS.md` | re-baseline on perf changes |
| Optimization status | `docs/dev/OPTIMIZATION-STATUS.md` | checklist #4 + dated items |
| This strategy | `docs/TESTING.md` | review when a tier is added/changed |

### Opt-in independent PPC differential

The [bounded PPC differential](../SheepShaver/jit-test/PPC-DIFFERENTIAL.md) runs
the real legacy compiler/handlers against a pinned Unicorn reference. Portable
integrity controls run automatically in `test-tools-ci`; native corpus and
loaded-image controls require explicit opt-in macOS arm64 setup and fresh build
provenance. This is not canonical IJIT, runtime, boot or FP/VMX acceptance.
