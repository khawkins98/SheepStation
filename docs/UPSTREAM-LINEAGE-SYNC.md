# Upstream Lineage and Pickup Ledger

**Last checked:** 2026-08-11  
**NewSheep base:** `86a144831fa926fda4d829eefd42a5932b8b35bb` (`origin/main`)  
**Comparison boundary:** 2026-06-04

> ⚠ **Stale relative to `origin/main`:** 161 commits landed since `86a144831` as of
> 2026-09-05. Pickup-queue statuses are historical; all four trackers are closed.
> See `CHANGELOG.md` from 2026-08-12 for current state.

This registry records:

1. Where did SheepStation come from?
2. Which repositories are relevant, under what licenses, and when were they last checked?
3. What changed upstream after the hard fork?
4. Which ideas should be re-ported, studied, or skipped?

The 2026-08-11 narrative sweep is in Git history. Lateral context is in
[`FORK-ECOSYSTEM.md`](FORK-ECOSYSTEM.md).

Include only direct pickup sources or durable oracles. Include BasiliskII-only entries
only when techniques transfer to SheepShaver, and identify retired or absent paths.

## Lineage

```text
cebix/macemu -> kanjitalk755/macemu -> rcarmo/macemu-jit -> SheepStation
   original       community upstream      ARM64 JIT         this project
```

“License” describes the target repository's source terms. It does not override file-level headers
or imported dependencies. “Checked” means the default branch, license evidence and recent history
were inspected on that date. Fetched tip makes each row reproducible.

| Remote | Repository | Relationship and relevance | License | Fetched default-branch tip | Checked |
|---|---|---|---|---|---:|
| `cebix` | [cebix/macemu](https://github.com/cebix/macemu) | Original macemu lineage; slow-moving historical upstream. | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `96e512bd6` (2025-01-06) | 2026-08-11 |
| `kanjitalk755` | [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu) | De-facto community upstream; first check for portable SheepShaver, SDL and Linux fixes. | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `efefb991e` (2026-08-09) | 2026-08-11 |
| `upstream` | [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit) | Direct parent of the original fork; now an independently developed ARM64 JIT line and semantic reference. | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `3e799295e` (2026-08-03) | 2026-08-11 |
| `origin` | [khawkins98/sheepstation](https://github.com/khawkins98/sheepstation) | This project (internal archive `khawkins98/NewSheep`): macOS arm64, NewWorld machine work and SheepStation. | GPL-2.0-or-later (`COPYING`, `COPYRIGHT`, source headers) | `86a144831` (2026-08-11) | 2026-08-11 |

### History shape

- **VERIFIED:** cebix and kanjitalk755 share ordinary Git ancestry and cross-pollinate.
- **VERIFIED:** SheepStation and rcarmo now have no merge base. The June 2026 “zero commits behind” claim is no longer true.
- Ahead/behind counts are not a backport inventory. macemu changes are often reapplied with new
  SHAs, while rcarmo and SheepStation now contain large independent implementations.
- Use subject and patch comparison to reduce the kanjitalk755 set, then inspect surviving hunks.
  Review rcarmo by semantic family plus a local red-first gate. Never merge its branch wholesale.

## Lateral macemu fork watchlist

This is the compact, repeatable watch manifest. `Last-seen ref tip` is the exact commit observed on
each relevant ref, not GitHub's repository `pushed_at` value (which can move for non-code reasons).
All rows were checked on 2026-08-11. Detailed historical findings and low-yield mirrors remain in
[`FORK-ECOSYSTEM.md`](FORK-ECOSYSTEM.md); that larger survey is evidence, while this table controls
future recurring checks.

All listed macemu-derived source is presumed GPL-2.0-or-later from inherited source headers and
`COPYING`, but file-level headers and newly added dependencies must be verified before every port.
`Technique` means study the design even when the implementation is BasiliskII-only, obsolete-host,
or too divergent to copy.

| Repository | Relevant refs | Flavor and why it remains watched | Tier | License | Last-seen ref tip(s) | Checked |
|---|---|---|---|---|---|---:|
| [carbjo/PocketShaver](https://github.com/carbjo/PocketShaver) | `master`, [pull request 30](https://github.com/carbjo/PocketShaver/pull/30) | iOS/Mac Catalyst SheepShaver with Metal NQD/RAVE/OpenGL/DSp HLE and a dyngen-style ARM64 JIT; pull request 30 adds desktop OpenGL/SDL, WIP Glide, CMake, Cinepak and media work. | Technique | GPL-2.0-or-later; PR-file caveat* | `a77461f994`; PR `b6151cb9d6` | 2026-08-11 |
| [Cronocide/macemu](https://github.com/Cronocide/macemu) | `master` | Parallel Linux AArch64 dyngen JIT; new monolithic RAVE/GL HLE, diagnostics and JIT follow-up needs provenance and behavioral review. | Technique | GPL-2.0-or-later* | `35ca6d61b2` | 2026-08-11 |
| [sgtbilge/macemu](https://github.com/sgtbilge/macemu) | `master` | SheepShaver on Apple Silicon/macOS 26/Xcode 26/SDL3; build-shim reconnaissance, not the same JIT. | Direct | GPL-2.0-or-later* | `e3faca1ade` | 2026-08-11 |
| [zydeco/macemu](https://github.com/zydeco/macemu) | `rootless` | Native/rootless macOS UI, Xcode and static-dependency ideas; largely BasiliskII and divergent. | Technique | GPL-2.0-or-later* | `841a7cc048` | 2026-08-11 |
| [sirmick/macemu](https://github.com/sirmick/macemu) | `master`, `phoenix-mac-planning` | Apple-Silicon headless/IPC streaming plus Unicorn/UAE planning; product and backend-separation ideas. | Technique | GPL-2.0-or-later* | `7a3235113c`; `390b9ffbc5` | 2026-08-11 |
| [audiocontrol-org/macemu](https://github.com/audiocontrol-org/macemu) | `feature/scsi-network-bridge`, `os9-minimal` | Network SCSI, OldWorld diagnostics and host-driven guest automation; useful harness techniques, different boot target. | Technique | GPL-2.0-or-later* | `8f67ef4e8b`; `be74c92243` | 2026-08-11 |
| [mihaip/macemu](https://github.com/mihaip/macemu) | `infinite-mac-kanjitalk755` | Browser/Emscripten delivery, removable media, input and JS metrics; product and host/guest API patterns. | Technique | GPL-2.0-or-later* | `b8f4eb889d` | 2026-08-11 |
| [mstevenson/macemu](https://github.com/mstevenson/macemu) | `standardize-fullscreen-shortcut`, `close-button-exit`, `default-disk-images` | Primarily BasiliskII/macOS window and media UX; techniques can inform SheepStation. | Technique | GPL-2.0-or-later* | `bf366644b2`; `5b2d8aceee`; `4cf1022e6f` | 2026-08-11 |
| [robxnano/macemu](https://github.com/robxnano/macemu) | `qt6`, `meson`, `prefs-dir`, `keyboard-grab` | Build-system, prefs-location and desktop input modernization; one input change already integrated. | Direct + technique | GPL-2.0-or-later* | `92737114ee`; `cf68e729c9`; `d2c414da08`; `e2a210ef3d` | 2026-08-11 |
| [SegHaxx/macemu-flatpak](https://github.com/SegHaxx/macemu-flatpak) | `flatpak` | XDG/Flatpak, 64-bit cleanup and legacy-backend removal; large BasiliskII-heavy idea mine. | Technique | GPL-2.0-or-later* | `f3295d824e` | 2026-08-11 |
| [siddhartha77/macemu](https://github.com/siddhartha77/macemu) | `master` | Guest/host clock decoupling, currently BasiliskII-focused but relevant to determinism. | Technique | GPL-2.0-or-later* | `ea2057210c` | 2026-08-11 |
| [seanmadawala/macemu](https://github.com/seanmadawala/macemu) | `master` | SheepShaver GTK4 and PulseAudio modernization; Linux-only host integration. | Technique | GPL-2.0-or-later* | `67ce9a297e` | 2026-08-11 |
| [vasi/macemu](https://github.com/vasi/macemu), [jrepp/macemu](https://github.com/jrepp/macemu) | `archpower`, `master` | Small modern-host, signal-handler and Linux/FreeBSD portability fixes that often reach community upstream. | Direct | GPL-2.0-or-later* | `aff612c41b`; `ef1d8163e4` | 2026-08-11 |
| [uyjulian/macemu](https://github.com/uyjulian/macemu) | `core_cleanup`, `kanjitalk755_aranym_wip` | BasiliskII/macOS simplification and ARAnyM 68K-JIT archaeology; no direct SheepShaver path. | Technique | GPL-2.0-or-later* | `3ebf793799`; `1fa7698b36` | 2026-08-11 |
| [DMJC/macemu](https://github.com/DMJC/macemu) | `codex/update-basilisk-2-for-adb-joystick-support` | BasiliskII SDL joystick-to-ADB work; input technique if controller support becomes relevant. | Technique | GPL-2.0-or-later* | `5cedcccfe1` | 2026-08-11 |

`*` means the repository inherits GPL-2.0-or-later headers and `COPYING`, but the row has not
granted a blanket conclusion for every newly added file or dependency. Re-check both before reuse.

### Fork-network delta since the June survey

- **VERIFIED coverage:** 95 kanjitalk forks and 207 cebix forks were enumerated (302 unique
  repositories); 20 reported pushes after 2026-06-10. Relevant branch tips, rather than repository
  timestamps, were compared for survivors. This pass failed to inspect open pull-request heads;
  user-supplied [PocketShaver pull request 30](https://github.com/carbjo/PocketShaver/pull/30) exposed that gap, and the refresh procedure now requires it.
- **VERIFIED:** one newly discovered on-target default-branch delta is
  [Cronocide `35ca6d61b`](https://github.com/Cronocide/macemu/commit/35ca6d61b29801a5bcd853a7f64ded8c08d00bc1),
  a 56-file, +28,628/-72 commit combining RAVE/GL acceleration, diagnostics and AArch64 JIT work.
  Its parity note and retained headers establish that it ports Sierra Burkhart's earlier
  PocketShaver Metal/HLE design to GLES; it is not an independently originated hardware-Rage
  implementation. The source is GPL-2.0-or-later, but the HLE architecture remains study-only.
- **VERIFIED:** `schinkelg/macemu` has one default-branch comment commit (`8e424d844`) plus
  BasiliskII-only `slirp-library` (`ce408796`) and `gtk3-alloc` (`ff88bd7`) branch deltas; none
  touches a live SheepStation path. `ysh86`, `LoetLuemmel`, `eyeonpower`, `ExtraordinaryBen`,
  `emendelson/macemu-liquidglass`, `whimbrels`, `MatthewCroughan`, `rubin55` and `fpiesche` had no
  independent commits ahead of current `kanjitalk755/master` when checked.
- **VERIFIED:** BlastBlaster17's CMake delta (`9f0c6774`) and ysh86's Windows timing delta
  (`61e8c192`) are BasiliskII-only technique leads with no current SheepStation seam.
- **VERIFIED:** `zydeco/macemu` default still resolves to the 2019 commit `806d097e14`; its recent
  push activity is an iOS-branch Xcode 27 change (`c4dc239`), not work on the watched `rootless`
  branch. Query named refs rather than treating repository `pushed_at` as target-relevant evidence.

### PocketShaver and pull request 30

PocketShaver is a major active fork that the June catalog and the initial August filter understated.
Its original Metal acceleration work predates both lateral OpenGL ports: Sierra Burkhart's
[`3fe2e329`](https://github.com/carbjo/PocketShaver/commit/3fe2e329999aaeaa1503edf6e838c8d7697c142f)
consolidated NQD, RAVE, OpenGL and DrawSprocket HLE on 2026-06-09. Cronocide `35ca6d61` later
translated that design to GLES. [Pull request 30](https://github.com/carbjo/PocketShaver/pull/30), opened by
RandoOnSteam, independently translates the same Metal architecture to desktop OpenGL/SDL.

**VERIFIED PR state:** open and unmerged; 41 commits, 137 files, +29,282/-15,757; exact head
[`b6151cb9`](https://github.com/RandoOnSteam/PocketShaver/commit/b6151cb9d6b151c0a25c95bdd6219d0c0a707f9c).
It has no reported automated checks. Its discussion records Apple build/symlink/black-screen fixes,
while Glide remains incomplete and some titles still fail or render incorrectly.

| Area | SheepStation relevance and disposition |
|---|---|
| RAVE/OpenGL/DSp/Glide HLE | **Technique and end-to-end scenario inventory only.** Context lifetime, texture/cache behavior, blend/depth/fog/alpha/mipmap cases and compositor ownership are useful questions. Importing the engine would bypass [#681](https://github.com/khawkins98/NewSheep/issues/681)'s authentic guest Rage128 NDRV/GART/PM4 producer and create a synthetic capability. |
| NQD | SheepStation already has bounded CPU NQD fill/invert/blit hooks. PocketShaver's negative-source-coordinate and overlap cases are useful red-first geometry tests; Metal/OpenGL renderer code is not a drop-in. |
| ARM64 JIT | Superseded architecturally: PocketShaver retargets the legacy dyngen/threaded backend, while SheepStation owns a direct AArch64 compiler, cache discipline and score-100 gates. `PPC_REENTRANT_JIT=0` from PR commit `6c52ea08` is unsafe to transplant without a local trajectory falsifier. |
| BIN/CUE | The PR identifies half-open track-boundary and shared-file-cursor races. SheepStation retired its `bincue.cpp` implementation with BasiliskII; [#890](https://github.com/khawkins98/NewSheep/issues/890) removes the stale configure/Xcode surfaces that still selected missing BIN/CUE sources. This remains a future media-backend test checklist, not an active patch. |
| CMake, Windows, Cinepak | Off the current product/build path. Native Cinepak interception also replaces a guest consumer rather than emulating a missing hardware contract. |

PocketShaver's repository `LICENSE`, `SheepShaver/COPYING`, and Sierra's engine files are
GPL-2.0-or-later, resolving the principal donor identity and license behind Cronocide. Many new
[pull request 30](https://github.com/carbjo/PocketShaver/pull/30) GL/Glide files carry RandoOnSteam copyright but no per-file grant. Repository placement
suggests the project license, but direct reuse requires explicit GPL-2.0-or-later confirmation and
exact file/commit attribution. The current recommendation requires no copying.

## Related-project registry

These are not ancestry remotes. They are registered because the README names them as behavioral or
product references. Commit links below are review anchors, not permission to copy.

| Repository | Relevant ref and last-seen tip | Relationship and relevance | License | Checked |
|---|---|---|---|---:|
| [DingusPPC](https://github.com/dingusdev/dingusppc) | `master` [`b3eb501277`](https://github.com/dingusdev/dingusppc/commit/b3eb501277cce7ae3998d4d9b5dfc754e1affe23) (2026-08-11) | Full-system PPC Mac emulator and machine-device behavior oracle. Project policy is reference-not-port. | **GPL-3.0** | 2026-08-11 |
| [Snow](https://github.com/twvd/snow) | `master` [`337d81036f`](https://github.com/twvd/snow/commit/337d81036f277336ff0e918d7aba9a54ad49fd34) (2026-08-06) | Independent Rust classic-Mac emulator; useful for interaction and device-behavior comparisons. | MIT | 2026-08-11 |
| [Infinite Mac](https://github.com/mihaip/infinite-mac) | `main` [`196672e571`](https://github.com/mihaip/infinite-mac/commit/196672e5712eea15885a51ab97849af43d51f133) (2026-08-08) | Browser delivery/product reference incorporating multiple emulator cores. | Apache-2.0 | 2026-08-11 |
| [UTM](https://github.com/utmapp/UTM) | `main` [`8e4de50817`](https://github.com/utmapp/UTM/commit/8e4de50817e76a83d6840212311627a78dd4f8b2) (2026-08-05) | Mature QEMU frontend; VM-manager workflow and diagnostics reference. | Apache-2.0 | 2026-08-11 |
| [VirtualBuddy](https://github.com/insidegui/VirtualBuddy) | `main` [`01a2f1f422`](https://github.com/insidegui/VirtualBuddy/commit/01a2f1f422f7f0cdf977ff38a5b3ee56d1b187c4) (2026-08-10) | Native SwiftUI VM manager; SheepStation information-architecture and lifecycle reference. | BSD-2-Clause | 2026-08-11 |
| [Ptolemy](https://github.com/dadanobel/ptolemy) | `v1.0-gold` [`0f2112f468`](https://github.com/dadanobel/ptolemy/commit/0f2112f4686204bd01d5a381d0adaee706b013ab) (2026-12-14) | Behavioral oracle and clean-room Mac OS 9.2.2 device, audio/HID/ATAPI, and RAVE/OpenGL witness reference (`GPL-2.0-or-later`; zero code imported). | **GPL-2.0-or-later** | 2026-12-17 |
| [SheepRazor](https://github.com/ibraud/SheepRazor) | `v0.2.2` [`781c360681`](https://github.com/ibraud/SheepRazor/tree/781c3606810c3a98819b356e72b8605e73cb8994) (2026) | Tier 3 port by Isaac Braud for optional Hosted OpenGL Preview on Standard Display and SheepStation Display (host renderer in `SheepShaver/src/opengl_spike/` and guest CFM shim `SheepRazor OpenGL.bin` in Guest Tools v13 / Hosted OpenGL Setup disc). | **GPL-2.0-or-later** | 2026-12-20 |

QEMU, Dolphin, Elliot Nunn's NanoKernel/OldKern/tbxi work and the other specification sources are
catalogued at finer granularity in
[`newworld-boot/glossary-and-sources.md`](newworld-boot/glossary-and-sources.md). Do not duplicate
their per-finding source boundaries here.

License compatibility is not the same as permission to preserve SheepStation's current license choice.
Snow's MIT and VirtualBuddy's BSD-2-Clause code can be incorporated with notices. DingusPPC's
GPL-3.0 and Apache-2.0 code from Infinite Mac or UTM must remain reference-only unless the project
deliberately gives up its GPLv2 distribution option. File-level provenance still controls.

- **Ptolemy `v1.0-gold` (`0f2112f4`, `2026-12-14`) provenance boundary:** Registered as a behavioral and contract reference (`GPL-2.0-or-later`; compatible with SheepStation's `GPL-2.0-or-later` engine closure, with zero Ptolemy source imported). Dated `v1.0-beta6` and `v1.0-gold` notes live in [`dev/PTOLEMY-BETA6-MACOS9-NOTES.md`](dev/PTOLEMY-BETA6-MACOS9-NOTES.md) and [`BENCHMARKS.md`](BENCHMARKS.md#ptolemy-10-v10-gold-and-quiet-cinebench-2003-re-verification-2026-12-17).
- **SheepRazor `v0.2.2` (`781c3606810c3a98819b356e72b8605e73cb8994`, Isaac Braud) Tier 3 port inventory:** Consistent with [`dev/SHEEPRAZOR-OPENGL-SPIKE.md`](dev/SHEEPRAZOR-OPENGL-SPIKE.md#renderer-provenance) and [`SheepShaver/tools/guest-tools-launcher/NOTICE.txt`](../SheepShaver/tools/guest-tools-launcher/NOTICE.txt), optional Hosted OpenGL Preview carries `GPL-2.0-or-later` components modified under GPLv2 section 2(a): host renderer files in `SheepShaver/src/opengl_spike/` (`SheepRazor/src/opengl/gl_context.{cpp,h}`, generated `gl_functions.inc`, `SheepRazor/src/rave/rave_gpu.{cpp,h}`, generated `rave_shaders.h`, and shader sources from `tools/rave/shaders/`), plus the guest PowerPC CFM shim `SheepRazor OpenGL.bin` (from `tools/gl/mkgllib.py` and `tools/gl/functions.txt`, `sha256: b2feb15c5984ec4b29678de4f122bec3e92d0dde4841fd58fb0b1d8c35c925cf`) embedded in `OpenGLSetupInstall.bin` / `OpenGLSetupRestore.bin` for Guest Tools v13 and the standalone `Hosted OpenGL Setup.iso` disc. Zero Apple binaries, headers, or ROM bytes are bundled; `make-guest-tools-disc.py` and `package-release.py` reject any `shlb` or `OpenGLLibrary` entry.

## Engine and release-bundle licence policy ([#3740](https://github.com/khawkins98/NewSheep/issues/3740))

The `SheepShaver` engine and its shipped release dylib closure (`Contents/Frameworks/`) must stay
**GPL-2.0-or-later compatible** ([#3740](https://github.com/khawkins98/NewSheep/issues/3740)),
matching upstream `cebix/macemu` and `kanjitalk755/macemu`. This is an engineering policy based on
primary licence texts, not legal advice.

- **No OpenSSL or Apache-2.0-only linkage in `SheepShaver` or shipped release dylibs.** OpenSSL 3/4
  is licensed under `Apache-2.0`, which is generally read as GPLv3-compatible but not
  GPLv2-compatible. Future upstream syncs, fork pickups, or packaging changes must not introduce
  OpenSSL (`libssl`/`libcrypto`) or any other GPLv2-incompatible library into `SheepShaver` or into
  `SheepStation.app/Contents/Frameworks/`.
- **Why this rule exists (VNC history and `--without-vnc` cutover):** Neither `cebix/master` nor
  `kanjitalk755/master` contains VNC server code or OpenSSL linkage. VNC (`libvncserver`) entered
  our tree via `rcarmo/macemu-jit`, and Homebrew's `libvncserver` bottle dynamically links
  `openssl@4` (`libssl.4.dylib`, `libcrypto.4.dylib`), which caused early alpha release bundles to
  carry OpenSSL. SheepStation resolved this along two tracks:
  - **SheepSSL** ([#3725](https://github.com/khawkins98/NewSheep/issues/3725),
    [#3758](https://github.com/khawkins98/NewSheep/pull/3758),
    [#3788](https://github.com/khawkins98/NewSheep/pull/3788)) statically links a SHA-256-pinned
    GnuTLS stack (`GnuTLS` and `libtasn1` under `LGPL-2.1-or-later`; `GMP`, `Nettle`, and included
    `libunistring` under their `GPL-2.0-or-later` options) rather than OpenSSL.
  - **Native SDL3 Console** ([#3816](https://github.com/khawkins98/NewSheep/issues/3816):
    `#3813` `--without-vnc` + `#3815` Console cutover) drops `libvncserver` and OpenSSL from
    shipped release bundles ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)), enforced
    at staging (`stage_licences`) and `--verify` (`gplv2_licence_problems` in `package-release.py`).
    Local development builds that opt into `--with-vnc` are not distributed and remain
    licence-neutral.
- **Canonical inventory:** See
  [Bundled component licence closure](../SheepStation/DEVELOPMENT.md#bundled-component-licence-closure-3740)
  for the per-component licence table and the separate-process (aggregation) boundary between
  `SheepShaver` and the Tauri `SheepStation` executable.

## August 2026 delta

### Lineage activity since 2026-06-04

| Ref | Commits in window | Content finding | Verdict |
|---|---:|---|---|
| `cebix/master` | 0 | No change. | No action. |
| `kanjitalk755/master` | 14 total, 9 non-merge | All nine content commits inspected. They target retired BasiliskII paths, legacy Cocoa/Xcode packaging, native-PPC hosts, spelling, or a Linux kernel module not built by SheepStation. | One Linux fix to track; otherwise skip. |
| `upstream/master` | 510 | Separate JIT line: BasiliskII AArch64 work, older SheepShaver direct-JIT evolution, audits and harnesses. 509/510 post-sweep non-merge commits differ from SheepStation by both subject and patch identity. | Re-port only bounded semantic families with local gates. |

### kanjitalk755 triage

| Commit | Change | SheepStation decision |
|---|---|---|
| [`4ccfe1631`](https://github.com/kanjitalk755/macemu/commit/4ccfe16313ab4059287a0183f0821157e2749bfb) | Avoid assigning `skb->sk` on modern kernels in `sheep_net.c`. | **Integrated** ([#907](https://github.com/khawkins98/NewSheep/pull/907)). The assignment now shares the pre-2.6.31 accounting guard, so no transmitted packet points at a socket the driver `sk_free()`s without waiting for it. `tools/test-sheep-net-module.sh` builds, loads, transmits, captures, and unloads on the running kernel, and asserts the compiled shape against a forced-open positive control; RED/GREEN measured on Ubuntu 24.04 AArch64, Linux 6.8.0-136-generic. No pre-fix runtime fault was reproduced on that stock kernel, so the port is an ownership correction rather than a proven crash fix. |
| [`ae3e86674`](https://github.com/kanjitalk755/macemu/commit/ae3e86674e4500b671db38bac3a9ee3e68defea9) | Build Cocoa `etherhelpertool` for every app architecture. | **Skip:** legacy Xcode app path; the engine ships Unix/SDL inside the app and uses VDE/slirp. |
| `3ed8aee35`, `409f9eff6` | BasiliskII SDL lifecycle and Caps Lock fixes. | **Skip:** BasiliskII was retired; neither commit touches SheepShaver's SDL backend. |
| `7e07a5749`, `0e15923e3` | Tahoe icon and Xcode-project changes. | **Skip:** legacy Cocoa assets/build, not SheepStation's Tauri path. |
| `9a3f687fc` | Native-PPC-host and legacy Cocoa build fixes. | **Skip:** wrong execution/host path. |
| `76971954f`, `efefb991e` | Broad typo sweep and BasiliskII cleanup. | **Skip:** no missing SheepStation capability. |

### rcarmo semantic candidates

| Priority | Upstream anchor | Evidence and action |
|---|---|---|
| **Integrated — [#889](https://github.com/khawkins98/NewSheep/issues/889)** | rcarmo's bounded fallback family: [`f4c218443`](https://github.com/rcarmo/macemu-jit/commit/f4c2184432920ee3def8f0ee5f09cbc94a11c90b), [`c76712abb`](https://github.com/rcarmo/macemu-jit/commit/c76712abb9ae866871668738a233c4a249334831), [`2912bb378`](https://github.com/rcarmo/macemu-jit/commit/2912bb3782f29560e897605d9efd726abd86e359) | [#896](https://github.com/khawkins98/NewSheep/pull/896) adapted terminating interpreter delegation with SheepStation's FP-register-allocation ownership intact; [#897](https://github.com/khawkins98/NewSheep/pull/897) closed the review-found exponent-adjustment operand-order gap. The whole harness passes 413/413 in the default build and 435/435 in the exception-enabled build, including exact QEMU 11.0.2/750 assertions for 14 default and 22 conditional FPSCR vectors. DingusPPC remained a GPL-3.0 audit lead only; no expression was copied. |
| **P2 tooling** | [`527bb535d`](https://github.com/rcarmo/macemu-jit/commit/527bb535d2d4762b04f6f2ba0746d3b2740a0546) bounded JIT benchmark | **Overlap, not a missing capability.** SheepStation already has opcode equivalence, Speedometer E2E, phase profiling and quiet-host evidence. Study only if an asset-free lane answers a decision those gates cannot; never present it as boot/application performance. |
| **Closed** | [`f02fc7655`](https://github.com/rcarmo/macemu-jit/commit/f02fc7655904dc3f969a204a5349e1c2a92675d6) Gate3 successor preservation | **Already satisfied by a newer design.** SheepStation's Gate3 is log-only, preserves the JIT-produced successor and allows normal fast-dispatch/interpreter fallback without rewinding or evicting the source block. No port. |
| **Closed** | `c1f2ebcb0`, `a9081e587` slow-store byte order and reentrant-direct graduation | Repairs rcarmo's older helper/reentrant control surface. SheepStation has different arena, MMIO, PML and fast-dispatch contracts. Do not transplant; reopen only from a local failing vector or trajectory divergence. |

## Related-project roundup

| Priority | Project anchors | Why it matters and boundary |
|---|---|---|
| **P1 while [#681](https://github.com/khawkins98/NewSheep/issues/681) is live** | DingusPPC ATI [fills](https://github.com/dingusdev/dingusppc/commit/1e4014739c4c5f1083ab38bf2c9d154f348609e8), [pattern blits](https://github.com/dingusdev/dingusppc/commit/5c5faa626e72f5676bfff7f206b00440af87761c), [SGRAM color](https://github.com/dingusdev/dingusppc/commit/e2a28ec2873f707dea0392060760d025331ac2bb) | Timely behavioral checklist for the ATI frontier. **Oracle only:** DingusPPC is GPL-3.0; importing its code would remove SheepStation's GPLv2 option. Do not widen the local model without authentic guest traces and a guest-visible A/B. |
| **P1 correctness cross-check** | DingusPPC [VX/FEX update](https://github.com/dingusdev/dingusppc/commit/c916954187e94586a77a2c78108802ad1d205404) | Independently strengthens the rcarmo FPSCR question. Use PPC architecture behavior as the contract, not DingusPPC code. |
| **P1 input test** | Snow separate ADB [button reports](https://github.com/twvd/snow/commit/f23dda7d781b317460cc4611fca4a65522bb4b98) | **SUSPECTED code-shape gap:** SheepStation USB HID and HLE ADB mouse paths retain only current and last-reported button masks, so a down+up burst before a poll may collapse. Add a red-first edge-burst test. Snow's relative-capture change is no longer a live lead: [#570](https://github.com/khawkins98/NewSheep/issues/570) is closed and the Release/focus/no-duplicate gate is present. |
| **P2 machine layer** | DingusPPC DBDMA [LOAD/STORE_QUAD](https://github.com/dingusdev/dingusppc/commit/834006d3119528977f2a32a2a6fa02777c18ade7) and ATAPI [boot-read](https://github.com/dingusdev/dingusppc/commit/4055dd07c4d7f82d6ef3b07f2327da8e0875a4b1) fixes | Useful oracle cases when the corresponding SheepStation consumer is active. No evidence currently makes them a priority port. |
| **P2 networking — partial** | VirtualBuddy bridge [reattachment](https://github.com/insidegui/VirtualBuddy/commit/638fa72ec01fd5a1f61a6f98b1db662b5324c24d) | [#898](https://github.com/khawkins98/NewSheep/pull/898) independently added bounded local/default VDE reconnect ownership and proved repeated real-switch replacement at the host transport boundary. VirtualBuddy's BSD-2-Clause change was a design reference; no source was adapted. [#891](https://github.com/khawkins98/NewSheep/issues/891) remains open because bidirectional guest-authored traffic recovery is still unmeasured. |
| **Covered product behavior** | Infinite Mac [worker error surfacing](https://github.com/mihaip/infinite-mac/commit/921b7614617cc67ecd102eb2aabf3d94f4c5bcb3); VirtualBuddy [Configure](https://github.com/insidegui/VirtualBuddy/commit/17b449b3ddca9881d0b7a4118ae56247bbb49382) and [disk resize](https://github.com/insidegui/VirtualBuddy/commit/8012945102adf9da1d1778d722f856d82dbaa5f4) | SheepStation already surfaces persistent launch/RFB failures and has a deduplicated modeless Configuration window. Its stopped-only grow operation intentionally does not resize guest partitions. Add an injected-error regression gate if useful; treat full HFS/APM growth as a separate transactional project. No port. |
| **Watch** | UTM recent scripting, VLAN and graphics diagnostics | Mature-VM-manager patterns, but no current SheepStation seam is as direct as the items above. |

## Pickup queue

Execution is intentionally consolidated into four trackers:

| Issue | Scope | Status at this check |
|---|---|---|
| [#888](https://github.com/khawkins98/NewSheep/issues/888) | Large graphics decision: authentic PM4-to-host acceleration versus separately identified synthetic HLE. | **CLOSED** since this check. Was: active draft [#894](https://github.com/khawkins98/NewSheep/pull/894); authentic Metal-handled draw remained open. See `CHANGELOG.md` 2026-08-12 onward (Rage128Ps Metal submission queue, lifecycle/teardown, route reporting) for what shipped. |
| [#889](https://github.com/khawkins98/NewSheep/issues/889) | FPSCR/FPRF and Rc/CR1 semantic-family correctness. | **CLOSED.** [#896](https://github.com/khawkins98/NewSheep/pull/896) and review hardening [#897](https://github.com/khawkins98/NewSheep/pull/897) merged 2026-08-11. |
| [#890](https://github.com/khawkins98/NewSheep/issues/890) | Small red-first pickups: mouse-button edges, Linux `sheep_net`, NQD geometry, ATAPI/error gates, and the inactive BIN/CUE decision. | **CLOSED** (all six checklist items). [#900](https://github.com/khawkins98/NewSheep/pull/900) landed the ATAPI gate and removed stale BIN/CUE build surfaces; [#901](https://github.com/khawkins98/NewSheep/pull/901) landed the bounded NQD geometry fix and gate; [#903](https://github.com/khawkins98/NewSheep/pull/903) landed bounded mouse-button edge preservation for USB HID and the NewWorld Cuda/ADB bridge; [#904](https://github.com/khawkins98/NewSheep/pull/904) landed the injected asynchronous-error presentation gate; [#907](https://github.com/khawkins98/NewSheep/pull/907) landed the live-kernel `sheep_net` gate and the guarded `skb->sk` port. BIN/CUE stays unsupported; restoring it is separately scoped and unapproved. |
| [#891](https://github.com/khawkins98/NewSheep/issues/891) | VDE endpoint restart/reconnect lifecycle. | **CLOSED.** Host transport lifecycle merged in [#898](https://github.com/khawkins98/NewSheep/pull/898); whether guest-authored traffic recovery was separately resolved before closure is not verified in this pass — see `open_questions`. |

1. **FPSCR differential quest ([#889](https://github.com/khawkins98/NewSheep/issues/889)) — complete:**
   [#896](https://github.com/khawkins98/NewSheep/pull/896) and
   [#897](https://github.com/khawkins98/NewSheep/pull/897) landed the red-first vectors,
   bounded GPL-2.0-or-later adaptation, exact QEMU assertions and review hardening. Future native
   recovery is an optimization question and must preserve those gates.
2. **ATI oracle refresh ([#888](https://github.com/khawkins98/NewSheep/issues/888)):** add the new
   DingusPPC operations to [#681](https://github.com/khawkins98/NewSheep/issues/681)'s study checklist, but only for
   registers/commands observed in authentic SheepStation traces. Use PocketShaver only to enumerate
   visual/API scenarios; it is not a Rage128 hardware oracle. Reference behavior; never copy code.
3. **ADB/HID button-edge quest ([#890](https://github.com/khawkins98/NewSheep/issues/890)) —
   complete:** [#903](https://github.com/khawkins98/NewSheep/pull/903) proved the collapse with
   red-first down+up-before-poll gates and landed one bounded transition queue shared by USB HID
   and the NewWorld Cuda/ADB bridge. User-visible missed-click frequency stays SUSPECTED: no live
   journey injected both edges inside a single guest poll.
4. **Linux bridged-network maintenance ([#890](https://github.com/khawkins98/NewSheep/issues/890)) —
   complete:** [#907](https://github.com/khawkins98/NewSheep/pull/907) built the real `sheep_net`
   build/load/transmit gate first, measured its ownership assertion RED against the unguarded
   transmit path on a live Linux 6.8 kernel, and only then ported `4ccfe1631`. The gate proves the
   compiled shape and a working transmit; it does not claim a reproduced pre-fix crash.
5. **VDE restart/reconnect quest ([#891](https://github.com/khawkins98/NewSheep/issues/891)) —
   closed since this check:** [#898](https://github.com/khawkins98/NewSheep/pull/898) proved bounded
   host-transport recovery, reset and exact handle ownership through repeated real-switch
   replacement. Whether the stronger bidirectional guest-authored traffic journey was separately
   resolved before [#891](https://github.com/khawkins98/NewSheep/issues/891) closed is unverified here; do not relabel host frames as guest connectivity
   evidence without checking the closing PR.

There is deliberately no “merge upstream” task. After the hard fork, every pickup needs a local
producer/consumer contract, a falsifiable gate and exact provenance.

## Integrated and deferred decisions retained from the June sweep

- **Integrated:** VDE networking (`06d8bc02`), bounded local/default VDE reconnect ownership
  ([#898](https://github.com/khawkins98/NewSheep/pull/898)), SDL3 default plus the unlock-texture
  fix (`e596e215`), the Wayland detection fix (`91d58b12`), and the rcarmo-derived FPSCR/CR1
  delegation family ([#896](https://github.com/khawkins98/NewSheep/pull/896),
  [#897](https://github.com/khawkins98/NewSheep/pull/897)).
- **Already present by capability:** macOS AArch64 Mach exceptions and the case-insensitive
  `slirp/VERSION_` rename.
- **Deferred Linux set:** `db897d0d` (etherhelper allocation failure). `750d3a82` (`module_init`)
  and `6787dce8` (`linux/sched.h`) were confirmed already present in the extracted
  `shared/Unix/Linux/NetDriver/sheep_net.c`, and `4ccfe1631` (modern-kernel `skb->sk`) was
  integrated by [#907](https://github.com/khawkins98/NewSheep/pull/907). Validate on the
  actual target; 64-bit Ubuntu ARM64 direct addressing does not exercise every
  `REAL_ADDRESSING`-gated path.
- **Not applicable:** native-PPC-host handlers, retired BasiliskII-only fixes, GTK-only Darwin
  linker changes, and legacy Cocoa/Xcode packaging.

## Refresh procedure

Use `cebix`, `kanjitalk755` and `rcarmo` for lineage remotes. The historical tables above use
`upstream` for the `rcarmo/macemu-jit` remote. See the
[remote setup](../CONTRIBUTING.md#repository-identity-and-remotes) for older checkouts.
Ordinary tags belong to `origin`. Each lineage remote uses its own tag namespace.

```bash
git fetch origin --prune --force \
  '+refs/heads/*:refs/remotes/origin/*' '+refs/tags/*:refs/tags/*'

for remote_name in cebix kanjitalk755 rcarmo; do
  git fetch "$remote_name" --prune --no-tags
  git fetch "$remote_name" --force --no-tags \
    "+refs/tags/*:refs/remotes/$remote_name/tags/*"
done
```

Then:

1. Record each default-branch tip and date in the registry.
2. Enumerate the GitHub fork networks of both `kanjitalk755/macemu` and `cebix/macemu`; do not rely
   on the existing watchlist, because new forks are the main discovery channel. Compare every
   recently active candidate against its actual parent, then add non-mirror branches to the table.
3. For every watchlist row, query all named refs, record their exact tips even when unchanged, and
   inspect commits between the prior and current tips. A changed repository `pushed_at` with an
   unchanged ref is not source activity. Mark removed or renamed refs explicitly.
4. Query open pull requests for every watch repository, plus recently active forks-of-forks. Record
   relevant PR head SHAs separately from default branches; an unmerged PR can hold the largest
   active delta, as [PocketShaver pull request 30](https://github.com/carbjo/PocketShaver/pull/30) demonstrated.
5. Classify findings as direct, technique-only, already-upstream, no relevant change, or
   unresolved provenance. BasiliskII-only does not mean irrelevant: inspect portable algorithms,
   host integration and test techniques, but state that the code path does not directly apply.
6. For kanjitalk755, reduce by exact subject and patch identity, then inspect every survivor in
   full context.
7. For rcarmo, group changes by semantic family; compare the local producer, consumer, tests and
   runtime contract. Do not interpret its raw commit count as a gap.
8. Query the related projects' default branches and license metadata. Inspect only commits matching
   a live SheepStation seam, and reject any pickup that would link OpenSSL (`Apache-2.0`) or another
   GPLv2-incompatible library into `SheepShaver` or release dylib bundles
   ([Engine and release-bundle licence policy](#engine-and-release-bundle-licence-policy-3740)).
9. Update verdicts, exact last-seen tips and the checked date even when the result is “no relevant
   change.” Open one issue/quest per accepted candidate; never turn the periodic sweep into a bulk
   merge.

For pure upstream backports, follow [`CONTRIBUTING.md`](../CONTRIBUTING.md): cite the upstream SHA
in the code comment and CHANGELOG, explain the technique and safety invariant, and mark untestable
platform code as prospective rather than verified.
