# Upstream Lineage and Pickup Ledger

**Last checked:** 2026-12-13 (watchlist tips below were fetched 2026-12-10/11; December pickups closed 2026-12-13)\
**SheepStation base:** `aebcc451c2` (`origin/main`)\
**Comparison boundary:** 2026-08-11 (the previous sweep)

> The 2026-12-10 sweep's outcome, credits and remaining candidates are in the
> [December 2026 findings](#december-2026-findings) below. This ledger keeps the tips, verdicts and
> procedure. The August 2026 sections below are historical; all four August trackers are closed.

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
| `cebix` | [cebix/macemu](https://github.com/cebix/macemu) | Original macemu lineage; slow-moving historical upstream. | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `0fc600a0ea` (2026-12-04) | 2026-12-10 |
| `kanjitalk755` | [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu) | De-facto community upstream; first check for portable SheepShaver, SDL and Linux fixes. | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `78c5a920df` (2026-12-08) | 2026-12-10 |
| `upstream` | [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit) | Direct parent of the original fork; now an independently developed ARM64 JIT line and semantic reference. | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `ba4a541f7a` (2026-09-06) | 2026-12-10 |
| `origin` | [khawkins98/SheepStation](https://github.com/khawkins98/SheepStation) | This project (internal archive `khawkins98/NewSheep`): macOS arm64, NewWorld machine work and SheepStation. | GPL-2.0-or-later (`COPYING`, `COPYRIGHT`, source headers) | `07c6343a39` (2026-12-10) | 2026-12-10 |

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
All rows were re-checked on 2026-12-10; every named ref still resolves. Detailed historical findings and low-yield mirrors remain in
[`FORK-ECOSYSTEM.md`](FORK-ECOSYSTEM.md); that larger survey is evidence, while this table controls
future recurring checks.

All listed macemu-derived source is presumed GPL-2.0-or-later from inherited source headers and
`COPYING`, but file-level headers and newly added dependencies must be verified before every port.
`Technique` means study the design even when the implementation is BasiliskII-only, obsolete-host,
or too divergent to copy.

| Repository | Relevant refs | Flavor and why it remains watched | Tier | License | Last-seen ref tip(s) | Checked |
|---|---|---|---|---|---|---:|
| [carbjo/PocketShaver](https://github.com/carbjo/PocketShaver) | `master`, [pull request 30](https://github.com/carbjo/PocketShaver/pull/30) | iOS/Mac Catalyst SheepShaver with Metal NQD/RAVE/OpenGL/DSp HLE and a dyngen-style ARM64 JIT. Pull request 30 (desktop OpenGL/SDL, WIP Glide, CMake, Cinepak and media) was closed unmerged; that work continues in RandoOnSteam's fork. Gap-checked 2026-12-11. Three leads from that check (`'cmfa'` in `#89`, JIT W^X launch self-test and `allow-jit`-only entitlement narrowing in `#87`) have since landed. | Technique | GPL-2.0-or-later; PR-file caveat*; `UdpChecksum.mm` is GPL-2.0-only (QEMU) and the Bonjour files have no headers | `394a5a1952`; PR 30 closed unmerged at `4afe3947b4` (2026-09-14) | 2026-12-11 |
| [Cronocide/macemu](https://github.com/Cronocide/macemu) | `master` | Parallel Linux AArch64 dyngen JIT; new monolithic RAVE/GL HLE, diagnostics and JIT follow-up needs provenance and behavioral review. | Technique | GPL-2.0-or-later* | `27e892cc3b` (the 2026-08-11 row recorded headline `35ca6d61b2`; 18 later June commits were missed) | 2026-12-10 |
| [sgtbilge/macemu](https://github.com/sgtbilge/macemu) | `master` | SheepShaver on Apple Silicon/macOS 26/Xcode 26/SDL3; build-shim reconnaissance, not the same JIT. | Direct | GPL-2.0-or-later* | `e3faca1ade` | 2026-12-10 |
| [zydeco/macemu](https://github.com/zydeco/macemu) | `rootless` | Native/rootless macOS UI, Xcode and static-dependency ideas; largely BasiliskII and divergent. | Technique | GPL-2.0-or-later* | `841a7cc048` | 2026-12-10 |
| [sirmick/macemu](https://github.com/sirmick/macemu) | `master`, `phoenix-mac-planning` | Apple-Silicon headless/IPC streaming plus Unicorn/UAE planning; product and backend-separation ideas. | Technique | GPL-2.0-or-later* | `7a3235113c`; `390b9ffbc5` | 2026-12-10 |
| [audiocontrol-org/macemu](https://github.com/audiocontrol-org/macemu) | `feature/scsi-network-bridge`, `os9-minimal` | Network SCSI, OldWorld diagnostics and host-driven guest automation; useful harness techniques, different boot target. | Technique | GPL-2.0-or-later* | `8f67ef4e8b`; `be74c92243` | 2026-12-10 |
| [mihaip/macemu](https://github.com/mihaip/macemu) | `infinite-mac-kanjitalk755`, `resedit-mode` (new) | Browser/Emscripten delivery, removable media, input and JS metrics; product and host/guest API patterns. | Technique | GPL-2.0-or-later* | `678e5ca152`; `21d0ae3135` | 2026-12-10 |
| [mstevenson/macemu](https://github.com/mstevenson/macemu) | `standardize-fullscreen-shortcut`, `close-button-exit`, `default-disk-images` | Primarily BasiliskII/macOS window and media UX; techniques can inform SheepStation. | Technique | GPL-2.0-or-later* | `bf366644b2`; `5b2d8aceee`; `4cf1022e6f` | 2026-12-10 |
| [robxnano/macemu](https://github.com/robxnano/macemu) | `qt6`, `meson`, `prefs-dir`, `keyboard-grab` | Build-system, prefs-location and desktop input modernization; one input change already integrated. | Direct + technique | GPL-2.0-or-later* | `92737114ee`; `cf68e729c9`; `d2c414da08`; `e2a210ef3d` | 2026-12-10 |
| [SegHaxx/macemu-flatpak](https://github.com/SegHaxx/macemu-flatpak) | `flatpak` | XDG/Flatpak, 64-bit cleanup and legacy-backend removal; large BasiliskII-heavy idea mine. | Technique | GPL-2.0-or-later* | `2d82db4c16` (metadata only) | 2026-12-10 |
| [siddhartha77/macemu](https://github.com/siddhartha77/macemu) | `master` | Guest/host clock decoupling, currently BasiliskII-focused but relevant to determinism. | Technique | GPL-2.0-or-later* | `ea2057210c` | 2026-12-10 |
| [seanmadawala/macemu](https://github.com/seanmadawala/macemu) | `master` | SheepShaver GTK4 and PulseAudio modernization; Linux-only host integration. | Technique | GPL-2.0-or-later* | `67ce9a297e` | 2026-12-10 |
| [vasi/macemu](https://github.com/vasi/macemu), [jrepp/macemu](https://github.com/jrepp/macemu) | `archpower`, `master` | Small modern-host, signal-handler and Linux/FreeBSD portability fixes that often reach community upstream. | Direct | GPL-2.0-or-later* | `aff612c41b`; `ef1d8163e4` | 2026-12-10 |
| [uyjulian/macemu](https://github.com/uyjulian/macemu) | `core_cleanup`, `kanjitalk755_aranym_wip` | BasiliskII/macOS simplification and ARAnyM 68K-JIT archaeology; no direct SheepShaver path. | Technique | GPL-2.0-or-later* | `3ebf793799`; `1fa7698b36` | 2026-12-10 |
| [DMJC/macemu](https://github.com/DMJC/macemu) | `codex/update-basilisk-2-for-adb-joystick-support` | BasiliskII SDL joystick-to-ADB work; input technique if controller support becomes relevant. | Technique | GPL-2.0-or-later* | `5cedcccfe1` | 2026-12-10 |
| [asvitkine/macemu](https://github.com/asvitkine/macemu) | `master`, `extfs-macos9-fixes`, `fix/sdl3-recenter-on-resize`, `feat/rave-metal` | Source of most upstream SheepShaver fixes in late 2026 (ExtFS, SDL3, Mach timer, `stfiwx`); kanjitalk PR #332's gfxaccel port; likely to become a separate fork. | Direct | GPL-2.0-or-later* | `9c7eba74d0`; `b5205563aa` (cebix PR #297); `4ca9d4bf35`; `a2a4a7da80` | 2026-12-10 |
| [invariablyafk/macemu](https://github.com/invariablyafk/macemu) | `fix-mach-timer-lost-wakeup`, `fix-slirp-syn-template` | Small, well-analysed macOS fixes on topic branches: the Mach timer lost wake-up (since cherry-picked to kanjitalk755) and the slirp SYN template (unmerged anywhere). | Direct | GPL-2.0-or-later* | `c338b1edab`; `143db2951b` | 2026-12-10 |
| [LoetLuemmel/macemu](https://github.com/LoetLuemmel/macemu) | `sdl-clipboard`, `fix/etherhelper-deadlock`, `fb-export` | Topic-branch macOS fixes: the etherhelper deadlock, and a per-run `styl` clamp (our offset guard already prevents the crash). | Direct + technique | GPL-2.0-or-later* | `78df321cef`; `fbbb0c8af5`; `58a90ba35d` | 2026-12-10 |
| [zenwheel/macemu](https://github.com/zenwheel/macemu) | `sheepshaver-udptunnel`, `appletalk-bridge` | Scott Jann: a native arm64 macOS SheepShaver build, a udptunnel, and an AMQP AppleTalk bridge (relevant to #3580). Missed by the first pass of this sweep, which recorded it as a mirror. | Technique | GPL-2.0-or-later* | `4207d527dd`; `529b95b151` | 2026-12-10 |
| [e-z-g/macemu](https://github.com/e-z-g/macemu) | `master`, `carmen-android` | arm64 `testandset`/unlock (our `spin_lock` is a no-op on arm64), scripted macOS runs, Android. | Direct + technique | GPL-2.0-or-later* | `16620f9bfb`; `9e1f479423` | 2026-12-10 |
| [RandoOnSteam/PocketShaver](https://github.com/RandoOnSteam/PocketShaver) | `master`, `osxguestnewglenginehack` | Continuation of PocketShaver PR 30 (desktop OpenGL/Glide HLE) and donor of kanjitalk PR #332. Scenario inventory only. | Technique | GPL-2.0-or-later for its own files; Sierra files vary* | `5e993413ce`; `9a57ba3847` | 2026-12-10 |
| [metalsnake-classic-mac-ports/ouro-macemu](https://github.com/metalsnake-classic-mac-ports/ouro-macemu) | `ouro` | Fix collector plus headless runs, scripting monitor and resource-load trace. | Technique | GPL-2.0-or-later* | `d6865db922` | 2026-12-10 |
| [billcavalieri/macemu](https://github.com/billcavalieri/macemu) | `sheepforce` | Independent NewWorld 9.2.1 effort with its own ARM64 JIT, per-VM control socket, MCP server and guest agent. Reviewed 2026-12-11. Its `stwcx.` reservation-on-slow-path and `#59` SMC stress leads landed in `#87`, and audio pause-bleed, `guest_ready` RPC, and Guest Tools host-presence guard landed in `#89`. | Technique | Mixed: audio, device and core JIT files are GPL-2.0-or-later; 52 files say "(C) Bill Cavalieri / Part of SheepShaver" with no grant and many have no header, so MCP, Shears, SheepBench, verify mode and the 68k JIT are reference-only | `6e90d26cde` (unchanged) | 2026-12-11 |
| [cat7/macemu-cat7](https://github.com/cat7/macemu-cat7) (not a GitHub fork) | `usb-passthrough`, `scsi`, `vmnet` | 9.1/9.2 on stock SheepShaver via host-side NanoKernel 2 services (overlaps our New Classic profile), plus sound input, host printer and USB pass-through. Invisible to fork enumeration. Reviewed 2026-12-11. Its best lead is sound input, which needs VM-on-safe guest addressing. | Technique | GPL-2.0-or-later per-file grants, but the headers credit the original SheepShaver authors, all 76 cat7 commits carry AI co-author trailers, and the claimed virtio-print source is unpublished. Confirm provenance before any port. No repo licence metadata | `66e7f4867f` (`scsi` and `vmnet` merged into it) | 2026-12-11 |

`*` means the repository inherits GPL-2.0-or-later headers and `COPYING`, but the row has not
granted a blanket conclusion for every newly added file or dependency. Re-check both before reuse.

**Cadence:** the four robxnano refs (dormant since late 2024) and uyjulian `core_cleanup` (dormant
since 2025-09) may be checked every other sweep. `khawkins98/SheepStation` forks are recorded in the
sweep's findings; the first, `Shaah/SheepStation` (2026-12-10), is a mirror.

### Fork-network delta since the August audit

- **Coverage (2026-12-10):** about 340 forks across the kanjitalk755, cebix, rcarmo, PocketShaver
  and SheepStation networks plus forks of forks. **Every branch** of each fork created or pushed since
  2026-08-11 was compared with its parent, and a GitHub search for non-fork projects returned 112
  hits. New rows above: asvitkine, invariablyafk, LoetLuemmel, zenwheel, e-z-g, RandoOnSteam,
  ouro-macemu, billcavalieri and cat7. An independent red-team pass found that zenwheel had been
  recorded as a mirror. Other forks had only out-of-scope work (BasiliskII-only, Windows, other
  hosts or packaging) and are not tracked.
- **Three confirmed SheepStation bugs** came from this sweep: the arm64 no-op `spin_lock`, the Mach
  timer lost wake-up, and the ExtFS parameter-block overruns. A fourth, a styled-clipboard crash,
  was withdrawn after review, because our code already guards it. Outcomes and credits are in the
  [December 2026 findings](#december-2026-findings).
- **Process gaps the sweep exposed**, now in the [refresh procedure](#refresh-procedure):
  - One of the three bug fixes existed only on an unmerged fork (e-z-g's `master`), and the timer fix
    first appeared on an invariablyafk topic branch. Two other P2 fixes (the slirp SYN template and
    the etherhelper deadlock) are still only on topic branches.
  - The first draft of the findings called the clipboard item VERIFIED after reading the call site
    but not the guard five lines above it.
  - cat7's 9.2 work is a copied repository, not a GitHub fork.
  - The Cronocide row had recorded a headline commit rather than the branch tip.
  - The June #717 cross-check saw Cronocide's AArch64 test-and-set fix (`ad80ac80`) but assumed our
    interrupt payloads were already locked, without compiling the lock for arm64.

### Fork-network delta since the June survey (historical, 2026-08-11)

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

> **Update 2026-12-10:** RandoOnSteam closed PR 30 unmerged on 2026-09-14 and continued on their own
> `master`. asvitkine then opened [kanjitalk755 PR #332](https://github.com/kanjitalk755/macemu/pull/332)
> based on that branch. The kanjitalk755 maintainer wrote "I don't think this PR will be merged"
> (the PR is still open). 35 of the Sierra
> Burkhart files in it have no GPL grant line, and 6 files have no header. SheepStation does not
> adopt it; see the [December 2026 findings](#december-2026-findings). The table below is the August assessment.

PocketShaver is a major active fork that the June catalog and the initial August filter understated.
Its original Metal acceleration work predates both lateral OpenGL ports: Sierra Burkhart's
[`3fe2e329`](https://github.com/carbjo/PocketShaver/commit/3fe2e329999aaeaa1503edf6e838c8d7697c142f)
consolidated NQD, RAVE, OpenGL and DrawSprocket HLE on 2026-06-09. Cronocide `35ca6d61` later
translated that design to GLES. [Pull request 30](https://github.com/carbjo/PocketShaver/pull/30), opened by
RandoOnSteam, independently translates the same Metal architecture to desktop OpenGL/SDL.

**VERIFIED PR state as of 2026-08-11** (closed unmerged since): open; 41 commits, 137 files, +29,282/-15,757; exact head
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
| [DingusPPC](https://github.com/dingusdev/dingusppc) | `master` [`82aa59be4a`](https://github.com/dingusdev/dingusppc/commit/82aa59be4a51fd1c891925433d8afe2f6477fb49) (2026-12-06) | Full-system PPC Mac emulator and machine-device behavior oracle. Project policy is reference-not-port. | **GPL-3.0** | 2026-12-10 |
| [Snow](https://github.com/twvd/snow) | `master` [`85608d80e9`](https://github.com/twvd/snow/commit/85608d80e9cdb5ce2d684daaf2a5b059a7c5cf91) (2026-12-07) | Independent Rust classic-Mac emulator; useful for interaction, device-behavior, NAT and AFP comparisons. | MIT | 2026-12-10 |
| [Infinite Mac](https://github.com/mihaip/infinite-mac) | `main` [`47890b9139`](https://github.com/mihaip/infinite-mac/commit/47890b9139803070ab01ef0813a833b20f054948) (2026-12-07) | Browser delivery/product reference incorporating multiple emulator cores. | Apache-2.0 | 2026-12-10 |
| [UTM](https://github.com/utmapp/UTM) | `main` [`3d4b8d8cb1`](https://github.com/utmapp/UTM/commit/3d4b8d8cb1ce93a8b1a9610695c12487685f0c15) (2026-11-18) | Mature QEMU frontend; VM-manager workflow and diagnostics reference. | Apache-2.0 | 2026-12-10 |
| [VirtualBuddy](https://github.com/insidegui/VirtualBuddy) | `main` [`17bf207090`](https://github.com/insidegui/VirtualBuddy/commit/17bf2070906734308e38175020b4693f230bac10) (2026-12-08) | Native SwiftUI VM manager; SheepStation information-architecture and lifecycle reference. | BSD-2-Clause | 2026-12-10 |
| [Ptolemy](https://github.com/dadanobel/ptolemy) | `main` [`13a6af6958`](https://github.com/dadanobel/ptolemy/commit/13a6af6958f3d11840e9a0647cee4d5181a6aa74) (2026-12-10); release [`v1.0-beta6`](https://github.com/dadanobel/ptolemy/releases/tag/v1.0-beta6) | PowerPC Mac emulator for Apple silicon (dadanobel). Its Epicycle CPU core was evaluated and closed as a donor ([EPICYCLE-DECISION](planning/EPICYCLE-DECISION.md)). Since 1.0b6 it installs and boots Mac OS 9.2.2 natively, so it is now a direct product and benchmark comparison ([#53](https://github.com/khawkins98/SheepStation/pull/53), [BENCHMARKS](BENCHMARKS.md)). It is also a technique source: #57 credits its quiet-USB batching. | GPL-2.0 (some files GPL-2.0-or-later) | 2026-12-10 |
| [QEMU](https://gitlab.com/qemu-project/qemu) | `master` [`20c0565dea`](https://github.com/qemu/qemu/commit/20c0565dea3cafee2ac9f1e9e28b4ee2b1df7746) (2026-12-10); the trajectory oracle is pinned at 11.0.2 `e545d8bb9d` | `mac99` trajectory and device oracle (`ss-trajdiff`). Known deltas after 11.0.2: OpenPIC CTPR edge handling (`2c87618bcc`), DEC zero write (`901bb23ef4`), macio IDE DMA callback (`defe8cc7d4`). | GPL-2.0 (some files MIT-style) | 2026-12-10 |

QEMU, Dolphin, Elliot Nunn's NanoKernel/OldKern/tbxi work and the other specification sources are
catalogued at finer granularity in
[`newworld-boot/glossary-and-sources.md`](newworld-boot/glossary-and-sources.md). Do not duplicate
their per-finding source boundaries here.

License compatibility is not the same as permission to preserve SheepStation's current license choice.
Snow's MIT and VirtualBuddy's BSD-2-Clause code can be incorporated with notices. Ptolemy's code is GPL-compatible, but its GPL-2.0-only files would narrow the
engine to GPL-2.0-only, so a port must check each file's grant. The default is reimplementation with credit. DingusPPC's
GPL-3.0 and Apache-2.0 code from Infinite Mac or UTM must remain reference-only unless the project
deliberately gives up its GPLv2 distribution option. File-level provenance still controls.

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

## December 2026 delta

### Lineage activity since 2026-08-11

| Ref | Commits in window | Content finding | Verdict |
|---|---:|---|---|
| `cebix/master` | 10 (5 non-merge) | All five are the same changes as kanjitalk755 commits (`stfiwx`, ExtFS, K&R cleanup). | Covered under kanjitalk755. |
| `kanjitalk755/master` | 63 (49 non-merge) | Mach timer lost wake-up (`2d6e326e9e`, `92f6dd6a75`), ExtFS Mac OS 9 fixes (`9107beb254`), >2 GiB file clamp (`6ee810156b`, `e6d6dd5187`), SDL3 init and renderer checks (`052ed9c02f`). `stfiwx` and the audio_sdl3 shutdown fix were already present. The rest is BasiliskII, Windows or packaging. | All relevant items landed (`#48`/`#52`, then timer and remaining ExtFS/>2 GiB work in `#89`). Minor items (`ZapPRAM` `vmdir`, only reachable from the GTK editor; slirp `-std=gnu99`, already handled by our gnu89 probe) need no action. |
| `rcarmo/master` | 1 | BasiliskII checksum and constant-fold fixes; no SheepShaver path. Open PR #1 (our own carry fix) is redundant now that both trees use CMP+ADCS. | No port. |

### December 2026 findings

**Landed (2026-12-11).** Each PR's body and code comments record exact provenance: which parts are
small GPL-2.0-or-later ports and which are independent reimplementations.

- [#48](https://github.com/khawkins98/SheepStation/pull/48), a hardening roundup:
  - SDL3 init check and renderer fallback (asvitkine, `052ed9c02f`);
  - trackpad scroll accumulation (carbjo, PocketShaver `761d66fcb1`);
  - serial parity in `c_cflag` (nerdistmonk, `f33c6a9b99`);
  - masked `rotl`/`rotr` (Photosounder, `3d20150d57`);
  - `.mp3` as `MPEG` (Mihai Parparita, `8a0941a1c7`);
  - the `PrefsRemoveItem` head fix and the resource-fork `open` mode (asvitkine).
- [#51](https://github.com/khawkins98/SheepStation/pull/51): the arm64 `InterruptFlags` atomics. The
  `sysdeps.h` `testandset` is ported from e-z-g `2abc99f02e`. Cronocide `ad80ac80` fixed the same
  class earlier.
- [#52](https://github.com/khawkins98/SheepStation/pull/52): ExtFS parameter-block safety (asvitkine:
  kanjitalk755 `9107beb254`, cebix `32b0e8757a`) and safe handling of host files over 2 GiB
  (Photosounder `6ee810156b`, asvitkine `e6d6dd5187`, plus local read-only guarding).

**Landed (2026-12-12 to 2026-12-13, closing [#78](https://github.com/khawkins98/SheepStation/issues/78) + `Part of #15`).** Four aggregate waves (`#86`, `#87`, `#89`, `#91`) plus Wave 5 (`#94`) landed every accepted item from the December sweep and deep dives, with exact credits verified in code comments and PR bodies:

- [#86](https://github.com/khawkins98/SheepStation/pull/86) (`9680c673`, Wave 1; fixes `#85`): persistent-format inventory (`docs/dev/PERSISTENT-FORMATS.md`), 1.0 `Compatibility` and upgrade-test notes, `check_format_versions.py` (`cebix`/Frodo 4.5, `dadanobel`/Ptolemy), handbook VDE printing & `AGENTS.md` `$AF0` caveats, and the `#85` slot-boot admission fix.
- [#87](https://github.com/khawkins98/SheepStation/pull/87) (`edff5bf2`, Wave 2): `stwcx.` XLATE slow-exit fix and `#59` `10^5`-cycle SMC stress (`billcavalieri` leads), public G4 `ppc-testresults.dat.bz2` oracle revival (`test-powerpc`, MD5 `3e29432abb6e21e625a2eef8cf2f0840`, 0/2,240,022 errors Stage A & B), `fmadds` single rounding (`dolphin-emu/dolphin#13868`, `dolphin-emu/dolphin#13900`), guest FP rounding isolation (`billcavalieri`), interpreter `isync` SMC (`mihaip` `f44bedce69`), `!PPC_ENABLE_FPU_EXCEPTIONS=0` scope comments, `#51` CAS-retry telemetry + `CONCURRENCY-MODEL.md` re-derivation (`#717`), `[JIT-WX-SELFTEST]` + `allow-jit`-only entitlement narrowing (`sierra760` `b4290ecad7`, `carbjo` `6a6ca9e75d`), `#15` CPU exit/profile census (`dadanobel`/Ptolemy), and `bench-vmx-fft`.
- [#89](https://github.com/khawkins98/SheepStation/pull/89) (`a5c60658`, Wave 3; fixes `#80`): audio pause-bleed clear/cap (`<=3 ms`, `billcavalieri` `c65c6ecb`/`cb4fa437`) + `'cmfa'` `AudioGetInfo` (`sierra760` `89e8932167`), `[SHEEPSTATION-TESTBENCH]` (`cebix`/Frodo 4.5) + Guest Tools host-presence guard (`billcavalieri` `2df196c6c3`) + `guest_ready` RPC + CST MP atomics & 133-selector Gestalt census (`SamwiseMerriadoc`/Copland-Revamped), Mach timer condvar/join (`invariablyafk` `c338b1edab`, `asvitkine` `92f6dd6a75`), serialized ExtFS fixes (`Write`/`SetEOF` >2 GiB & >4 GiB rsrc growth by `Photosounder`/`asvitkine`; deferred Mac OS 9 FSM selectors `kanjitalk755/macemu#330` / `cebix/macemu#298`; unique <=31-byte names & 10k lookup by `ozbenh`/Snow; macOS guest-set dates `cat7/macemu-cat7` `e4af3fa079` as Tier 3 `GPL-2.0-or-later`; `cebix/macemu#297` journeys; CNID preservation invariant), full port-443/loopback SheepSSL policy (`ozbenh`/Snow) + `#80` UTF-8 URL encoding, slirp `tcp_template()` in `TCPS_LISTEN` (`invariablyafk` `143db2951b`) & rate-limited DNS refresh (`ozbenh`/Snow `acb229d380`), and Rage 128 per-vertex fog (`TEX_CNTL` bit 7; `sierra760`, `Cronocide`, `RandoOnSteam` scenario leads).
- [#91](https://github.com/khawkins98/SheepStation/pull/91) (`8b56e11b`, Wave 4; fixes `#69`, `#82`, `#84`): `.sheepstation`/`.sheepvm`/disk-image file associations, `RunEvent::Opened`, `--open PATH`, and `prefs.rs` header fix (`cebix`/Frodo 4.5, `adespoton` `dadanobel/ptolemy#14`), `#84` `.storage.lock` fd-64 isolation across all 3 launch routes, E2E `#69`/`#82`/icon-search `BOMB` fixes (`SamwiseMerriadoc`/Copland-Revamped), ASan libFuzzer harnesses (`SavantEnvs` `274123c42c` reference; caught & fixed two `slirp` OOB bugs), `pef_traceback_scan.py` (`SamwiseMerriadoc`/Copland-Revamped), Ptolemy beta 6 notes, and August roundup checks.
- [#94](https://github.com/khawkins98/SheepStation/pull/94) (`aebcc451`, Wave 5; `Part of #15`): `SelfLoopPlan` bounded diamond (`NS_JIT_SELF_LOOP_DIAMOND=1`), inline `isync` fast-skip, native `mftb`/`mftbu`, and Rage 128 PM4 scan/GART/raster fast-paths.

**Measured and deferred (Wave 0 & `#15` census):**

- **OpenPIC CTPR** (`qemu` `2c87618bcc`): Wave 0 measured `iacks_bad=0` and `lp_ctpr_gated=0` across loaded 9.2.2 and 3D game boots; kept as a known delta from the pinned QEMU 11.0.2 oracle.
- **Null audio sink** (`carbjo` `99b4523714`, `ozbenh`/Snow `7ef3ab81bf`): Wave 0 measured `nosound` and forced open-failure boots cleanly rejecting via `noHardwareErr` without hanging.
- **App Nap opt-out** (`billcavalieri`): Wave 0 measured `59.97 ticks/s` across 121.3s hidden `--gui`; no throttling observed.
- **Census-0 FP/AltiVec forms** (`dadanobel`/Ptolemy `fres`/`frsqrte`/`vrfip`/`vrfim`/`vcmpbfp`/FP `Rc=1`/tiny denormals): 0 hits across `23.27M` exits in `#87`; moved to Later on `#78`. (`--deterministic` flag in `sheep` was skipped in favor of `SheepShaver/tools/ns-load-ab`.)

**Remaining candidates.** Tracker [#78](https://github.com/khawkins98/SheepStation/issues/78) is now **CLOSED**.

- **Sound input:** `cat7`'s `.AppleSoundInput` (`cat7/macemu-cat7`, `usb-passthrough`) remains in Later pending the maintainer's microphone permission/entitlement decision.
- **Other Later items:** 48 lower-priority or trigger-gated items remain archived in `#78`'s collapsed "Later" list (only pull in when a concrete trigger fires).
- **Not adopted:** `kanjitalk755/macemu#332` and the other HLE `gfxaccel` engines (synthetic capability and licence gaps).

**Already present here:** `stfiwx`, the audio_sdl3 shutdown fix, the slirp `%256s` fix, the subfe/adde
carry fix (rcarmo PR #1 is redundant) and the AltiVec aliasing fix.

## August 2026 delta (historical)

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

This is the August 2026 roundup, kept as history. Its #681, #890 and #891 leads are closed; for
current related-project leads, see the [December 2026 findings](#december-2026-findings).

| Priority | Project anchors | Why it matters and boundary |
|---|---|---|
| **Historical: [#681](https://github.com/khawkins98/NewSheep/issues/681) closed 2026-08-25** | DingusPPC ATI [fills](https://github.com/dingusdev/dingusppc/commit/1e4014739c4c5f1083ab38bf2c9d154f348609e8), [pattern blits](https://github.com/dingusdev/dingusppc/commit/5c5faa626e72f5676bfff7f206b00440af87761c), [SGRAM color](https://github.com/dingusdev/dingusppc/commit/e2a28ec2873f707dea0392060760d025331ac2bb) | Timely behavioral checklist for the ATI frontier. **Oracle only:** DingusPPC is GPL-3.0; importing its code would remove SheepStation's GPLv2 option. Do not widen the local model without authentic guest traces and a guest-visible A/B. |
| **P1 correctness cross-check** | DingusPPC [VX/FEX update](https://github.com/dingusdev/dingusppc/commit/c916954187e94586a77a2c78108802ad1d205404) | Independently strengthens the rcarmo FPSCR question. Use PPC architecture behavior as the contract, not DingusPPC code. |
| **P1 input test** | Snow separate ADB [button reports](https://github.com/twvd/snow/commit/f23dda7d781b317460cc4611fca4a65522bb4b98) | **SUSPECTED code-shape gap:** SheepStation USB HID and HLE ADB mouse paths retain only current and last-reported button masks, so a down+up burst before a poll may collapse. Add a red-first edge-burst test. Snow's relative-capture change is no longer a live lead: [#570](https://github.com/khawkins98/NewSheep/issues/570) is closed and the Release/focus/no-duplicate gate is present. |
| **P2 machine layer** | DingusPPC DBDMA [LOAD/STORE_QUAD](https://github.com/dingusdev/dingusppc/commit/834006d3119528977f2a32a2a6fa02777c18ade7) and ATAPI [boot-read](https://github.com/dingusdev/dingusppc/commit/4055dd07c4d7f82d6ef3b07f2327da8e0875a4b1) fixes | Useful oracle cases when the corresponding SheepStation consumer is active. No evidence currently makes them a priority port. |
| **P2 networking — partial** | VirtualBuddy bridge [reattachment](https://github.com/insidegui/VirtualBuddy/commit/638fa72ec01fd5a1f61a6f98b1db662b5324c24d) | [#898](https://github.com/khawkins98/NewSheep/pull/898) independently added bounded local/default VDE reconnect ownership and proved repeated real-switch replacement at the host transport boundary. VirtualBuddy's BSD-2-Clause change was a design reference; no source was adapted. [#891](https://github.com/khawkins98/NewSheep/issues/891) remains open because bidirectional guest-authored traffic recovery is still unmeasured. |
| **Covered product behavior** | Infinite Mac [worker error surfacing](https://github.com/mihaip/infinite-mac/commit/921b7614617cc67ecd102eb2aabf3d94f4c5bcb3); VirtualBuddy [Configure](https://github.com/insidegui/VirtualBuddy/commit/17b449b3ddca9881d0b7a4118ae56247bbb49382) and [disk resize](https://github.com/insidegui/VirtualBuddy/commit/8012945102adf9da1d1778d722f856d82dbaa5f4) | SheepStation already surfaces persistent launch/RFB failures and has a deduplicated modeless Configuration window. Its stopped-only grow operation intentionally does not resize guest partitions. Add an injected-error regression gate if useful; treat full HFS/APM growth as a separate transactional project. No port. |
| **Watch** | UTM recent scripting, VLAN and graphics diagnostics | Mature-VM-manager patterns, but no current SheepStation seam is as direct as the items above. |

## Pickup queue

This is the August 2026 queue; all four trackers are closed. December candidates are in the
[December 2026 delta](#december-2026-delta).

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

1. Record each default-branch tip and date in the registry. Resolve tips with
   `gh api repos/<r>/commits/<ref>`; never record a commit picked from a log or PR as the tip. The
   2026-08-11 Cronocide row recorded a headline commit and missed 18 later ones.
2. Enumerate the GitHub fork networks of `kanjitalk755/macemu`, `cebix/macemu`, `rcarmo/macemu-jit`,
   `carbjo/PocketShaver` and `khawkins98/SheepStation`, **plus forks of forks**. Do not rely on the existing watchlist,
   because new forks are the main discovery channel. For each fork created or pushed since the last
   sweep, compare **every branch** with its actual parent, not just the default branch. In December
   2026, the timer fix first appeared on a topic branch, and the slirp SYN-template and etherhelper
   fixes still exist only on topic branches. Before calling a fork a mirror, confirm that no branch is
   ahead of its parent. Add non-mirror branches to the table.
3. Search GitHub for non-fork repositories as well (`sheepshaver`, `mac os 9 emulator`,
   `powerpc mac emulator`, `mac99`, `macemu`, sorted by update). Copied repositories such as
   `cat7/macemu-cat7` are invisible to fork enumeration.
4. For every watchlist row, query all named refs, record their exact tips even when unchanged, and
   inspect commits between the prior and current tips. A changed repository `pushed_at` with an
   unchanged ref is not source activity. Mark removed or renamed refs explicitly. Also list the
   branches and open PRs of the people who author most upstream fixes in the window (in late 2026,
   asvitkine).
5. Query open pull requests for every watch repository, plus recently active forks-of-forks. Record
   relevant PR head SHAs separately from default branches; an unmerged PR can hold the largest
   active delta, as [PocketShaver pull request 30](https://github.com/carbjo/PocketShaver/pull/30) demonstrated.
6. Classify findings as direct, technique-only, already-upstream, no relevant change, or
   unresolved provenance. BasiliskII-only does not mean irrelevant: inspect portable algorithms,
   host integration and test techniques, but state that the code path does not directly apply.
7. For kanjitalk755, reduce by exact subject and patch identity, then inspect every survivor in
   full context.
8. For rcarmo, group changes by semantic family; compare the local producer, consumer, tests and
   runtime contract. Do not interpret its raw commit count as a gap.
9. Query the related projects' default branches and license metadata. Inspect only commits matching
   a live SheepStation seam, and reject any pickup that would link OpenSSL (`Apache-2.0`) or another
   GPLv2-incompatible library into `SheepShaver` or release dylib bundles
   ([Engine and release-bundle licence policy](#engine-and-release-bundle-licence-policy-3740)).
   For QEMU, list `hw/ppc`, `hw/intc/openpic.c`, `hw/misc/macio` and `target/ppc` changes since the
   pinned oracle version and record each behaviour change as a known oracle delta.
10. **Look for an existing guard before calling a bug present.** For every "bug present" claim,
    read the call site with at least 15 lines of context and grep the function for a check on the
    same variables. Label it VERIFIED only after that, or after a red test. (The December 2026 draft
    missed a guard five lines above a clipboard call.) Have a second reviewer who did not write the
    claims re-check the P1s.
11. **Re-test "already safe" verdicts against the compiled product.** When a finding touches a
    primitive that an earlier verdict relied on (a lock, an atomic, a bounds check), confirm the
    primitive's compiled form on macOS arm64, for example with `clang++ -E` against the product
    `config.h`, before marking it covered. The June #717 cross-check relied on a `spin_lock` that
    compiles to nothing on arm64.
12. **Licence and credit evidence per file.** Count files that carry a copyright line but no
    licence grant, and headerless files. Record who wrote each idea (person and login, exact
    commit), and note when donor commits carry AI co-author trailers.
13. Update verdicts, exact last-seen tips and the checked date even when the result is “no relevant
    change.” Record the sweep's outcome here as a dated "findings" section: what landed with exact
    credits, the remaining candidates and the decisions. Keep longer working notes (scoring,
    per-idea evidence, open questions) out of the published docs, in a working branch or the
    tracking issue. Open one issue/quest per accepted candidate; never turn the periodic
    sweep into a bulk merge.

**Splitting the sweep.** The work divides cleanly into six independent slices that can be reviewed
in parallel, each writing one section of the sweep's working notes:

1. vertical lineage (cebix, kanjitalk755 and its main contributors);
2. other ARM64 JIT lines;
3. the graphics/HLE line (PocketShaver and descendants);
4. existing watchlist rows;
5. new forks and non-fork search;
6. related projects and the QEMU oracle.

Assign the overlaps explicitly (in December 2026 the timer fix and mihaip's cache fix were each
found by two slices).

For pure upstream backports, follow [`CONTRIBUTING.md`](../CONTRIBUTING.md): cite the upstream SHA
in the code comment and CHANGELOG, explain the technique and safety invariant, and mark untestable
platform code as prospective rather than verified.
