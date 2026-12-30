# Upstream Lineage and Pickup Ledger

> Looking for who to thank? See [`CREDITS.md`](../CREDITS.md). This page is the maintainers' research log.

[December 26 fork and compatibility review](dev/EMULATOR-RESEARCH-2026-12-26.md) · [December 26 wider review](dev/EMULATOR-RESEARCH-2026-12-25.md#wider-review-26-december) · [December 25 ecosystem inventory](#ecosystem-inventory-2026-12-25) · **2026-12-21** (landings synced through [RC3](https://github.com/khawkins98/SheepStation/tree/v1.0.0-rc.3)) · [RC3 landings](#landed-in-rc3-2026-12-18-to-2026-12-21) · [RC2 feature scan](#rc2-feature-scan-2026-12-18) · [Upstream changes](#upstream-changes-since-the-scan-2026-12-18) · [Branch audit](#branch-and-pull-request-audit-2026-12-18) · [Future investigations](#future-investigations)

**Previous survey status:** 2026-12-15 (vertical lineage, watchlist rows, related-project registry, fork networks, and Mac OS 9 renaissance projects re-checked 2026-12-13; December 2026 landing log synced through `#115` on 2026-12-15)\
**Previous survey base:** `c80270e2` (`origin/main`, post-Waves 1–5, Tier A–C `#99`–`#107`, live Seamless `#108`, `.AppleSoundInput` `#109`, opt-in webcam `'vdig'` `#110`, and Post-Wave-3 Phases 1–4 `#112`–`#115`)\
**Comparison boundary:** 2026-12-10/11 (previous sweep; 2026-08-11 sections below remain historical)

> Outcomes from the 2026-12-10 sweep and the 2026-12-13 delta & Mac OS 9 renaissance refresh are
> in [December 2026 findings](#december-2026-findings) and
> [2026-12-13 Delta & Mac OS 9 Renaissance Refresh](#2026-12-13-delta--mac-os-9-renaissance-refresh)
> below. This ledger keeps the tips, verdicts and procedure. The August 2026 sections below are
> historical; all four August trackers are closed.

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
| `cebix` | [cebix/macemu](https://github.com/cebix/macemu) | Original macemu lineage; slow-moving historical upstream (`cebix/macemu#297` open). | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `0fc600a0ea` (2026-12-04) | 2026-12-13 |
| `kanjitalk755` | [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu) | De-facto community upstream; first check for portable SheepShaver, SDL and Linux fixes (`kanjitalk755/macemu#332` closed unmerged 2026-12-11; 0 open PRs). | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `78c5a920df` (2026-12-08) | 2026-12-13 |
| `upstream` | [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit) | Direct parent of the original fork; now an independently developed ARM64 JIT line and semantic reference (`rcarmo/macemu-jit#1` and `rcarmo/macemu-jit#2` open). | GPL-2.0-or-later (source headers; GPLv2 `SheepShaver/COPYING`) | `ba4a541f7a` (2026-09-06) | 2026-12-13 |
| `origin` | [khawkins98/SheepStation](https://github.com/khawkins98/SheepStation) | This project (internal archive `khawkins98/NewSheep`): macOS arm64, NewWorld machine work and SheepStation. | GPL-2.0-or-later (`COPYING`, `COPYRIGHT`, source headers) | `98613baf` (2026-12-21) | 2026-12-21 |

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
The named refs resolved on December 13, 2026. See the [December 25 inventory](#ecosystem-inventory-2026-12-25)
for LoetLuemmel’s additional PocketShaver branches and SheepRazor’s retired `newworld` ref.
The [fork survey](FORK-ECOSYSTEM.md) retains older findings and low-yield mirrors.

All listed macemu-derived source is presumed GPL-2.0-or-later from inherited source headers and
`COPYING`, but file-level headers and newly added dependencies must be verified before every port.
`Technique` means study the design even when the implementation is BasiliskII-only, obsolete-host,
or too divergent to copy.

| Repository | Relevant refs | Flavor and why it remains watched | Tier | License | Last-seen ref tip(s) | Checked |
|---|---|---|---|---|---|---:|
| [carbjo/PocketShaver](https://github.com/carbjo/PocketShaver) (+ [sierra760/PocketShaver](https://github.com/sierra760/PocketShaver)) | `master`, `jit-ios`, `merge-upstream`, `os-x`, `carbjo/PocketShaver#30` (historical) | iOS/Mac Catalyst SheepShaver with Metal NQD/RAVE/OpenGL/DSp HLE and a dyngen-style ARM64 JIT. `master` advanced with iPhone Duo software keyboard and gamepad overlay updates; new `os-x` branch ("PocketShaverX") adds Mac Catalyst / OS X 10.0–10.4 + OpenGL + Bonjour UI. Pull request 30 was closed unmerged; that desktop work continues in RandoOnSteam's fork. Three earlier leads (`'cmfa'` in `#89`, JIT W^X launch self-test and `allow-jit`-only entitlement narrowing in `#87`) landed here. Sibling `sierra760/PocketShaver` (`master` `b2482f2fca`, `jit-ios` `a634fa0b98`) unchanged. | Technique | GPL-2.0-or-later; PR-file caveat*; `UdpChecksum.mm` is GPL-2.0-only (QEMU) and the Bonjour files have no headers | `3f0543e649` (`master`, 2026-12-13); `8f01b4f830` (`jit-ios`); `b7d401581f` (`merge-upstream`); `de70894727` (`os-x`); PR 30 closed at `4afe3947b4` (2026-09-14) | 2026-12-13 |
| [Cronocide/macemu](https://github.com/Cronocide/macemu) | `master` | Parallel Linux AArch64 dyngen JIT; new monolithic RAVE/GL HLE, diagnostics and JIT follow-up needs provenance and behavioral review. | Technique | GPL-2.0-or-later* | `27e892cc3b` (2026-11-16) | 2026-12-13 |
| [sgtbilge/macemu](https://github.com/sgtbilge/macemu) | `master` | SheepShaver on Apple Silicon/macOS 26/Xcode 26/SDL3; build-shim reconnaissance, not the same JIT. | Direct | GPL-2.0-or-later* | `e3faca1ade` | 2026-12-13 |
| [zydeco/macemu](https://github.com/zydeco/macemu) | `rootless`, `master`, `ios` | Native/rootless macOS UI, Xcode and static-dependency ideas; BasiliskII-only and divergent (`VIDEO_CHROMAKEY` scaffolding already in SheepStation). | Technique | GPL-2.0-or-later* | `841a7cc048` (`rootless`); `806d097e14` (`master`); `c4dc239eab` (`ios`) | 2026-12-13 |
| [sirmick/macemu](https://github.com/sirmick/macemu) | `master`, `phoenix-mac-planning`, `sirmick/macemu#1` | Apple-Silicon headless/IPC streaming plus Unicorn/UAE planning; product and backend-separation ideas. | Technique | GPL-2.0-or-later* | `7a3235113c`; `390b9ffbc5`; `sirmick/macemu#1` (`ea0380413f`) | 2026-12-13 |
| [audiocontrol-org/macemu](https://github.com/audiocontrol-org/macemu) | `feature/scsi-network-bridge`, `os9-minimal`, `master` | Network SCSI, OldWorld diagnostics and host-driven guest automation; useful harness techniques, different boot target. | Technique | GPL-2.0-or-later* | `8f67ef4e8b`; `be74c92243`; `23ea263e01` | 2026-12-13 |
| [mihaip/macemu](https://github.com/mihaip/macemu) | `infinite-mac-kanjitalk755`, `resedit-mode` | Browser/Emscripten delivery, removable media, input and JS metrics; product and host/guest API patterns. | Technique | GPL-2.0-or-later* | `678e5ca152`; `21d0ae3135` | 2026-12-13 |
| [mstevenson/macemu](https://github.com/mstevenson/macemu) | `standardize-fullscreen-shortcut`, `close-button-exit`, `default-disk-images` | Primarily BasiliskII/macOS window and media UX; techniques can inform SheepStation. | Technique | GPL-2.0-or-later* | `bf366644b2`; `5b2d8aceee`; `4cf1022e6f` | 2026-12-13 |
| [robxnano/macemu](https://github.com/robxnano/macemu) | `qt6`, `meson`, `prefs-dir`, `keyboard-grab` | Build-system, prefs-location and desktop input modernization; one input change already integrated. | Direct + technique | GPL-2.0-or-later* | `92737114ee`; `cf68e729c9`; `d2c414da08`; `e2a210ef3d` | 2026-12-13 |
| [SegHaxx/macemu-flatpak](https://github.com/SegHaxx/macemu-flatpak) | `flatpak`, `master` | XDG/Flatpak, 64-bit cleanup and legacy-backend removal; large BasiliskII-heavy idea mine. | Technique | GPL-2.0-or-later* | `2d82db4c16`; `b46e370308` | 2026-12-13 |
| [siddhartha77/macemu](https://github.com/siddhartha77/macemu) | `master` | Guest/host clock decoupling, currently BasiliskII-focused but relevant to determinism. | Technique | GPL-2.0-or-later* | `ea2057210c` | 2026-12-13 |
| [seanmadawala/macemu](https://github.com/seanmadawala/macemu) | `master` | SheepShaver GTK4 and PulseAudio modernization; Linux-only host integration. | Technique | GPL-2.0-or-later* | `67ce9a297e` | 2026-12-13 |
| [vasi/macemu](https://github.com/vasi/macemu), [jrepp/macemu](https://github.com/jrepp/macemu) | `archpower`, `master` | Small modern-host, signal-handler and Linux/FreeBSD portability fixes that often reach community upstream. | Direct | GPL-2.0-or-later* | `aff612c41b`; `ef1d8163e4` | 2026-12-13 |
| [uyjulian/macemu](https://github.com/uyjulian/macemu) | `core_cleanup`, `kanjitalk755_aranym_wip` | BasiliskII/macOS simplification and ARAnyM 68K-JIT archaeology; no direct SheepShaver path. | Technique | GPL-2.0-or-later* | `3ebf793799`; `1fa7698b36` | 2026-12-13 |
| [DMJC/macemu](https://github.com/DMJC/macemu) | `codex/update-basilisk-2-for-adb-joystick-support` | BasiliskII SDL joystick-to-ADB work; input technique if controller support becomes relevant. | Technique | GPL-2.0-or-later* | `5cedcccfe1` | 2026-12-13 |
| [asvitkine/macemu](https://github.com/asvitkine/macemu) | `master`, `extfs-macos9-fixes` (`cebix/macemu#297`), `fix/sdl3-recenter-on-resize`, `feat/rave-metal`, `feat/gfxaccel-gl-sdl2` (`asvitkine/macemu#15`) | Active upstream contributor ([branch audit](#branch-and-pull-request-audit-2026-12-18)): `.sheepvm`, ExtFS macOS FinderInfo/APFS fixes (`01c0f9ba3e`), `ether_unix` error/exit fixes (`0ee8105d81`), `slirp` bounds (`7a41dca8c3`), compiler warning/UB cleanups (`05e530d4db`, `202f4b49be`), ImGui prefs UI, OpenGL/RAVE `gfxaccel` (`kanjitalk755/macemu#332` closed unmerged 2026-12-11 and continues in `asvitkine/macemu#15`), and topic-only `udptunnel` AppleTalk mode. | Direct | GPL-2.0-or-later* | `e3a4cd706c` (`master`, 2026-12-13); `b5205563aa`; `4ca9d4bf35`; `a2a4a7da80`; `754a5117c9` (`asvitkine/macemu#15`) | 2026-12-13 |
| [invariablyafk/macemu](https://github.com/invariablyafk/macemu) | `fix-mach-timer-lost-wakeup`, `fix-slirp-syn-template` | Small, well-analysed macOS fixes on topic branches: both landed in `#89`. | Direct | GPL-2.0-or-later* | `c338b1edab`; `143db2951b` | 2026-12-13 |
| [LoetLuemmel/macemu](https://github.com/LoetLuemmel/macemu) | `sdl-clipboard`, `fix/etherhelper-deadlock`, `fb-export` | Topic-branch macOS fixes: the etherhelper deadlock, and a per-run `styl` clamp (our offset guard already prevents the crash). | Direct + technique | GPL-2.0-or-later* | `78df321cef`; `fbbb0c8af5`; `58a90ba35d` | 2026-12-13 |
| [zenwheel/macemu](https://github.com/zenwheel/macemu) | `sheepshaver-udptunnel` (`zenwheel/macemu#1`), `appletalk-bridge` (`zenwheel/macemu#2`) | Scott Jann: a native arm64 macOS SheepShaver build, a udptunnel, and an AMQP AppleTalk bridge. | Technique | GPL-2.0-or-later* | `4207d527dd`; `529b95b151` | 2026-12-13 |
| [e-z-g/macemu](https://github.com/e-z-g/macemu) | `master` (`carmen-android` branch deleted) | arm64 `testandset`/unlock (`#51`), scripted macOS runs; 2026-12-13 commit `a2e42893ee` adds 16:9 display mode IDs (already covered in SheepStation `display_modes.cpp`). | Direct + technique | GPL-2.0-or-later* | `0fa1e5d165` (`master`, 2026-12-13) | 2026-12-13 |
| [RandoOnSteam/PocketShaver](https://github.com/RandoOnSteam/PocketShaver) | `master`, `osxguestnewglenginehack`, `RandoOnSteam/PocketShaver#1`–`#3` | Continuation of `carbjo/PocketShaver#30` (desktop OpenGL/Glide HLE) and donor of `kanjitalk755/macemu#332`. Scenario inventory only. | Technique | GPL-2.0-or-later for its own files; Sierra files vary* | `5e993413ce`; `9a57ba3847`; PRs `#1`–`#3` (`4ca9d4bf35`, `82309e2106`, `129567546d`) | 2026-12-13 |
| [metalsnake-classic-mac-ports/ouro-macemu](https://github.com/metalsnake-classic-mac-ports/ouro-macemu) | `ouro`, `master` | Fix collector plus headless runs, scripting monitor and resource-load trace. | Technique | GPL-2.0-or-later* | `d6865db922`; `f532be3d3d` | 2026-12-13 |
| [billcavalieri/macemu](https://github.com/billcavalieri/macemu) | `sheepforce`, `newworld-boot`, `arm64-jit` | Independent NewWorld 9.2.1 effort with its own ARM64 JIT, per-VM control socket, MCP server and guest agent. Its `stwcx.` reservation-on-slow-path and `#59` SMC stress leads landed in `#87`, and audio pause-bleed, `guest_ready` RPC, and Guest Tools host-presence guard landed in `#89`. Re-check 2026-12-13: `cursor/cloud-agent-...` (`aeb0fcd5a6`) is an older 2026-09-26 snapshot, and idle display-IRQ clearing (`c82542a1ea`) is not applicable here (`pownap_wait` leaves OpenPIC `IACK`/`EOI` to the guest). | Technique | Mixed: audio, device and core JIT files are GPL-2.0-or-later; 52 files say "(C) Bill Cavalieri / Part of SheepShaver" with no grant and many have no header, so MCP, Shears, SheepBench, verify mode and the 68k JIT are reference-only | `6e90d26cde` (unchanged) | 2026-12-13 |
| [cat7/macemu-cat7](https://github.com/cat7/macemu-cat7) (not a GitHub fork) (+ [cat7/classicvirtio](https://github.com/cat7/classicvirtio)) | `usb-passthrough`, `scsi`, `vmnet`; `classicvirtio` `main` | 9.1/9.2 on stock SheepShaver via host-side NanoKernel 2 services, plus sound input, host printer and USB pass-through. SheepStation shipped microphone input in RC2 (see #109 and #112 below). | Technique | GPL-2.0-or-later per-file grants, but headers credit original SheepShaver authors, all 76 `cat7` commits carry AI co-author trailers, and claimed `virtio-print.c` source is unpublished. Confirm provenance before any port. No repo licence metadata | `66e7f4867f`; `a07b9ecc93`; `73836a50f1`; `53d9d6ce96` (`classicvirtio`) | 2026-12-13 |
| [ibraud/SheepRazor](https://github.com/ibraud/SheepRazor) (not a GitHub fork) | `main`, `newworld` (`ibraud/SheepRazor#7`), `timer-task-fixes`, `altivec-interp-speed` (`ibraud/SheepRazor#32`) | Isaac Braud (`created_at 2026-12-10T23:15:55Z`): SDL3 SheepShaver fork adding host-only Layer-1 seamless Mac OS 9 windows (`0x0A90`/`0x0B5C` per-window retained pixels + overlay), `CVPixelBufferRef`/IOSurface frame textures, 32x32 indexed-colour cursors, SDL3 GPU RAVE/OpenGL, InputSprocket gamepad bridge, AltiVec/FP ISA fixes and pure-fraction Python ISA verifiers, `Time Manager` `RmvTime` UAF analysis, and Mac OS 9.1–9.2.2 host PseudoKernel in `ibraud/SheepRazor#7`. The OpenGL renderer from `v0.2.2` is ported as the optional Hosted OpenGL Preview (`#151`). | Technique + direct (for verified GPL-2.0-or-later files) | `GPL-2.0-or-later` (`327/327` GPL-marked author-touched files carry explicit `GPL-2.0-or-later` headers; `0/585` commits carry AI co-author trailers) | `2179056a49` (`main`, 2026-12-19); `1aff9884d0` (`newworld`); `df1152d2ad` (`timer-task-fixes`); `e1be2b5579` (`altivec-interp-speed`) | 2026-12-21 (`main`, `newworld`); others 2026-12-13 |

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
> (closed unmerged 2026-12-11; the work continues in draft `asvitkine/macemu#15`). 35 of the Sierra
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
| [DingusPPC](https://github.com/dingusdev/dingusppc) | `master` [`82aa59be4a`](https://github.com/dingusdev/dingusppc/commit/82aa59be4a51fd1c891925433d8afe2f6477fb49) (2026-12-06) | Full-system PPC Mac emulator and machine-device behavior oracle (`#210`, `#216`, `#218`, `#249` open). Project policy is reference-not-port. | **GPL-3.0** | 2026-12-13 |
| [Snow](https://github.com/twvd/snow) | `master` [`85608d80e9`](https://github.com/twvd/snow/commit/85608d80e9cdb5ce2d684daaf2a5b059a7c5cf91) (2026-12-07) | Independent Rust classic-Mac emulator; useful for interaction, device-behavior, NAT and AFP comparisons (11 open PRs). | MIT | 2026-12-13 |
| [Infinite Mac](https://github.com/mihaip/infinite-mac) | `main` [`47890b9139`](https://github.com/mihaip/infinite-mac/commit/47890b9139803070ab01ef0813a833b20f054948) (2026-12-07) | Browser delivery/product reference incorporating multiple emulator cores. | Apache-2.0 | 2026-12-13 |
| [UTM](https://github.com/utmapp/UTM) | `main` [`3d4b8d8cb1`](https://github.com/utmapp/UTM/commit/3d4b8d8cb1ce93a8b1a9610695c12487685f0c15) (2026-11-18) | Mature QEMU frontend; VM-manager workflow and diagnostics reference (open PRs include `utmapp/UTM#8280`, `utmapp/UTM#8258`, `utmapp/UTM#8237`, `utmapp/UTM#8236`, `utmapp/UTM#8234`). | Apache-2.0 | 2026-12-13 |
| [VirtualBuddy](https://github.com/insidegui/VirtualBuddy) | `main` [`17bf207090`](https://github.com/insidegui/VirtualBuddy/commit/17bf2070906734308e38175020b4693f230bac10) (2026-12-08) | Native SwiftUI VM manager; SheepStation information-architecture and lifecycle reference. | BSD-2-Clause | 2026-12-13 |
| [Ptolemy](https://github.com/dadanobel/ptolemy) | `v1.0-gold` [`0f2112f468`](https://github.com/dadanobel/ptolemy/commit/0f2112f4686204bd01d5a381d0adaee706b013ab) (2026-12-16); earlier [`v1.0-beta6`](https://github.com/dadanobel/ptolemy/releases/tag/v1.0-beta6) | PowerPC Mac emulator for Apple silicon (`dadanobel`); behavioral oracle and clean-room Mac OS 9.2.2 device, audio/HID/ATAPI, and RAVE/OpenGL witness reference (`dadanobel/ptolemy#21`–`#24`, `#28`–`#32`, `#53`, `#57`, and Waves 1–3 below; zero Ptolemy source imported). | **GPL-2.0-or-later** (verify per file on earlier betas) | 2026-12-17 |
| [SheepRazor](https://github.com/ibraud/SheepRazor) | `v0.2.2` [`781c360681`](https://github.com/ibraud/SheepRazor/tree/781c3606810c3a98819b356e72b8605e73cb8994) (2026-12-13) | Tier 3 port by Isaac Braud for optional Hosted OpenGL Preview on Standard Display and SheepStation Display (host renderer in `SheepShaver/src/opengl_spike/` and guest CFM shim `SheepRazor OpenGL.bin` in Guest Tools v13 / Hosted OpenGL Setup disc). Upstream `main` has [newer OpenGL work](#sheeprazor-changes-after-the-ported-version). | **GPL-2.0-or-later** | 2026-12-21 |
| [QEMU](https://gitlab.com/qemu-project/qemu) | `master` [`20c0565dea`](https://github.com/qemu/qemu/commit/20c0565dea3cafee2ac9f1e9e28b4ee2b1df7746) (2026-12-10); the trajectory oracle is pinned at 11.0.2 `e545d8bb9d` | `mac99` trajectory and device oracle (`ss-trajdiff`). Zero commits in `hw/ppc`, `hw/intc/openpic.c`, `hw/misc/macio`, or `target/ppc` since 2026-12-09. Known deltas after 11.0.2: OpenPIC CTPR edge handling (`2c87618bcc`), DEC zero write (`901bb23ef4`), macio IDE DMA callback (`defe8cc7d4`). | GPL-2.0 (some files MIT-style) | 2026-12-13 |

### Mac OS 9 renaissance & ecosystem reference registry

These independent Mac OS 9 emulators, host integrations, and native OS 9 guest projects were audited on 2026-12-13 with `gh api` author attribution and per-file licence boundaries. Entries marked **Tier 1 / 2** are behavioural/spec oracles, UX references, or guest test targets only — never copy source into `SheepShaver` or shipped dylibs.

| Repository | Author(s) | Relevant ref and tip | Relationship and scope | License & boundary | Checked |
|---|---|---|---|---|---:|
| [alollini/ShapeShiftShaver](https://github.com/alollini/ShapeShiftShaver) | `alollini` | `main` [`fa0870f04f`](https://github.com/alollini/ShapeShiftShaver/commit/fa0870f04f) (2026-12-13) | Cross-platform SheepShaver/BasiliskII fork (`ShapeShift Probe 1.3` G4 7447A & G5 hardware differentials, hardened legacy `slirp`, native File Manager cache walks). | Inherited `GPL-2.0` (`147` headerless files; `28/30` recent AI trailers) — **Tier 1 / 2** oracle | 2026-12-13 |
| [chromasystemprofessional/Zac-OS-9](https://github.com/chromasystemprofessional/Zac-OS-9) | `Adam Lawson` (`adamjlawson-ctrl`) | `main` [`63dc4b3a84`](https://github.com/chromasystemprofessional/Zac-OS-9/commit/63dc4b3a84) (2026-12-13) | Debian Platinum desktop with in-guest Retro68 `Startup Items` agent + native PPC `InterfaceLib` transition-vector hooks replaying Mac OS 9.0.4 windows into per-window offscreen `GWorld`s (`0x09D6` `LMGetWindowList()`, ExtFS + `OP_CLASSIC_BRIDGE` selector 53 export to Qt/Wayland). | **`GPL-3.0`** repo (`0/30` AI trailers; `sheepshaver-classic-bridge.patch` is `GPL-2.0-or-later`) — **Tier 1 / 2** reference only | 2026-12-13 |
| [mcbridet/Blue](https://github.com/mcbridet/Blue) | `Tim McBride` (`mcbridet`) | `main` [`8b3616fe8c`](https://github.com/mcbridet/Blue/commit/8b3616fe8c) (2026-12-12); seamless [`80bb5a81fc`](https://github.com/mcbridet/Blue/commit/80bb5a81fc) (2026-12-07) | Mac OS 8.5–9.2.2 & Pippin runtime hosting NK2 without MMU; implements zero-guest-patch single-overlay seamless windows (`0x0A90` `CurLayer`, `0x0B5C` `MBSaveLoc`, `0x0BAA` `MBarHeight`, `512`-rect `YX` hit-testing, `NSWindow`+`CAMetalLayer`/`XShape`/Wayland `wl_surface`, verified on 9.2.2 up to `5120x1440`). | **`AGPL-3.0`** (`0/30` AI trailers) — **Tier 1 / 2** reference only | 2026-12-13 |
| [jpep-in/okapia](https://github.com/jpep-in/okapia) | `jpep-in` | `main` [`a485eabe13`](https://github.com/jpep-in/okapia/commit/a485eabe13) (2026-12-13) | Clean-room Mac OS 9.0–9.2.2 emulator running Apple's NanoKernel 2 without a full hardware MMU on Apple silicon & Raspberry Pi. | **`GPL-3.0`** (`0/30` AI trailers) — **Tier 1 / 2** reference only | 2026-12-13 |
| [benletchford/systemless](https://github.com/benletchford/systemless) | `Ben Letchford`, `rlanday` | `master` [`4e51db820e`](https://github.com/benletchford/systemless/commit/4e51db820e) (2026-12-13) | Rust Toolbox + CFM HLE runtime running classic 68k/PPC apps in host `winit`/`wgpu` windows without Apple ROM or System Folder. | **`GPL-3.0-or-later`** + OFL-1.1 + CLA (`622/630` headerless; `0/30` recent AI trailers) — **Tier 1 / 2** reference only | 2026-12-13 |
| [codingncaffeine/OpenPowerMac](https://github.com/codingncaffeine/OpenPowerMac) | `codingncaffeine` | `main` [`4cb55335d9`](https://github.com/codingncaffeine/OpenPowerMac/commit/4cb55335d9) (2026-11-15) | Sawtooth Power Mac G4 + ATI Rage 128 Pro 3D emulator on Linux (`r128_3d.cpp` 3D register/pipeline reference). | `MIT` (`164/174` headerless; `30/30` recent AI trailers) — **Tier 1 / 2** register spec reference only | 2026-12-13 |
| [md0-code/Livadix](https://github.com/md0-code/Livadix) | `md0-code` | `main` [`2a6b1d5b59`](https://github.com/md0-code/Livadix/commit/2a6b1d5b59) (2026-12-12) | Chip-accurate 68k/OldWorld G3/Pippin emulator with zero-asset "Built-in machine" onboarding. | **`GPL-3.0`** (`0/30` AI trailers) — **Tier 1 / 2** reference only | 2026-12-13 |
| [rickgcn/rustyppc](https://github.com/rickgcn/rustyppc) | `rickgcn` | `main` [`d068fec384`](https://github.com/rickgcn/rustyppc/commit/d068fec384) (2026-12-13) | Rust Beige G3 (`apple.gossamer-rev-bc`) emulator with Cranelift JIT, Rage Pro, BMAC + `.pcap` export, GDB RSP, and `RPS1` snapshots. | **`BSD-3-Clause`** (`0/30` AI trailers) — **Tier 3** Rust design/protocol peer | 2026-12-13 |
| [jhonnaker1/bmmacintosh](https://github.com/jhonnaker1/bmmacintosh) | `jhonnaker1` | `main` [`3f84a50917`](https://github.com/jhonnaker1/bmmacintosh/commit/3f84a50917) (2026-11-20) | Bare-metal Raspberry Pi 4/5 appliance switching between `umac`, `BasiliskII`, and interpreted `SheepShaver`. | **`GPL-3.0`** (`30/30` recent AI trailers) — **Tier 1 / 2** appliance peer | 2026-12-13 |
| [amcchord/RetroBoot](https://github.com/amcchord/RetroBoot), [amcchord/ClassicMac](https://github.com/amcchord/ClassicMac) | `amcchord`, `jm2` | `RetroBoot` `main` [`6ab2c1eb71`](https://github.com/amcchord/RetroBoot/commit/6ab2c1eb71) (2026-12-13); `ClassicMac` `main` [`53166edb3c`](https://github.com/amcchord/ClassicMac/commit/53166edb3c) (2026-12-12) | Turnkey Debian/QEMU 9.2.2 appliance (`rbwebproxy`, Wi-Fi, CUPS+LPD) and cross-platform QEMU Mac app (`ppcvid` dynamic resize/EDID, ATI R100/R350 `ALPHA_MASK_ENABLE` / deferred FBO readback, physical optical passthrough). | Mixed QEMU `GPL-2.0`/`3.0` + `MIT` UI (`2/30` & `4/30` AI trailers) — **Tier 1 / 2** UX & ATI R100/R350 peers | 2026-12-13 |
| [matjam/os9-enforcer](https://github.com/matjam/os9-enforcer) | `matjam` | `main` [`f6874980ae`](https://github.com/matjam/os9-enforcer/commit/f6874980ae) (2026-11-16) | Mac OS 9.2.2 NanoKernel `v02.28` VSID memory-protection, preemption, and sparse-heap patch. | `MIT` (`65/67` headerless; `26/30` recent AI trailers) — **Tier 1 / 2** in-guest real-NK2 MMU stress target | 2026-12-13 |
| [SimoSbara/airport-extreme-macos9](https://github.com/SimoSbara/airport-extreme-macos9) | `SimoSbara`, `evan-luther` (`SimoSbara/airport-extreme-macos9#1`) | `main` [`94158bf83e`](https://github.com/SimoSbara/airport-extreme-macos9/commit/94158bf83e) (2026-11-15) | Experimental AirPort Extreme (`b43`/`ssb`) WPA2 driver for Mac OS 9.2.2. | **`GPL-2.0`** (`125` `GPL-2.0-only` files; `6/6` AI trailers) — **Tier 1 / 2** ecosystem peer | 2026-12-13 |
| [ptrickyy/macsurf](https://github.com/ptrickyy/macsurf), [matjam/aura](https://github.com/matjam/aura) | `MacSurf Homepage Publisher` (`ptrickyy/macsurf`), `matjam` (`aura`) | `macsurf` `master` [`a67cda7956`](https://github.com/ptrickyy/macsurf/commit/a67cda7956) (2026-10-22); `aura` `main` [`5c7cf764cd`](https://github.com/matjam/aura/commit/5c7cf764cd) (2026-11-23) | Native Mac OS 9 web browsers (`macsurf` formerly `mplsllc/macsurf`, CodeWarrior Carbon + BearSSL; `aura` portable C + QuickJS-ng + MbedTLS). | `NOASSERTION`/`MIT` (`aura` `11/30` recent AI trailers) — **Guest compatibility & HTTPS/SheepSSL test targets** | 2026-12-13 |
| [smithwicks-red/classic-media-center](https://github.com/smithwicks-red/classic-media-center), [smithwicks-red/h264-classic](https://github.com/smithwicks-red/h264-classic) | `smithwicks-red` | `classic-media-center` `main` [`6a6aafc4c5`](https://github.com/smithwicks-red/classic-media-center/commit/6a6aafc4c5) (2026-12-11); `h264-classic` `main` [`08afec8279`](https://github.com/smithwicks-red/h264-classic/commit/08afec8279) (2026-12-11) | Native Mac OS 9 QuickTime 6 streaming proxy (BearSSL `127.0.0.1:8080`) and QuickTime 6 H.264/AAC AltiVec decoder (`h264bsd`/FFmpeg). | `NOASSERTION`/`MIT` (`h264-classic` includes `LGPL`/`Apache-2.0`/`BSD`; `6/11` & `10/18` AI trailers) — **Guest AltiVec & QT6 media targets** | 2026-12-13 |
| [georgebohnisch/sprout](https://github.com/georgebohnisch/sprout) | George Böhnisch (`georgebohnisch`) | `main` [`38063041fd`](https://github.com/georgebohnisch/sprout/commit/38063041fd2735612a2c358583b0f1c710563fbf) (`0.5.6`, 2026-12-30) | Native MCP server that runs inside Mac OS 9 on PowerPC: 57 tools for windows, menus, input, files and AppleScript. Design reference for our MCP server and Guest Agent ([#343](https://github.com/khawkins98/SheepStation/issues/343)). | `MIT` since [`4a3ebc4a`](https://github.com/georgebohnisch/sprout/commit/4a3ebc4a) (2026-12-30); keep the notice with any copied code and check each file first | 2026-12-30 |

QEMU, Dolphin and the other projects we learned from are credited in
[`CREDITS.md`](../CREDITS.md#ideas-tests-and-research). Elliot Nunn's NanoKernel/OldKern/tbxi work and
the published specifications are catalogued in
[`newworld-boot/glossary-and-sources.md`](newworld-boot/glossary-and-sources.md#published-sources).

License compatibility is not the same as permission to preserve SheepStation's current license choice.
Snow's MIT and VirtualBuddy's BSD-2-Clause code can be incorporated with notices. Ptolemy's README licenses it GPL-2.0-or-later, but a port must still check each file: GPL-2.0-only code would narrow the
engine to GPL-2.0-only. The default is reimplementation with credit. DingusPPC's
GPL-3.0 and Apache-2.0 code from Infinite Mac or UTM must remain reference-only unless the project
deliberately gives up its GPLv2 distribution option. File-level provenance still controls.

- **Ptolemy `v1.0-gold` (`0f2112f4`, `2026-12-16`) provenance boundary:** Registered as a behavioral and contract reference (`GPL-2.0-or-later`; compatible with SheepStation's `GPL-2.0-or-later` engine closure, with zero Ptolemy source imported). Dated `v1.0-beta6` and `v1.0-gold` notes live in [`dev/PTOLEMY-BETA6-MACOS9-NOTES.md`](dev/PTOLEMY-BETA6-MACOS9-NOTES.md) and [`BENCHMARKS.md`](BENCHMARKS.md#ptolemy-10-v10-gold-and-quiet-cinebench-2003-re-verification-2026-12-17).
- **SheepRazor `v0.2.2` (`781c3606810c3a98819b356e72b8605e73cb8994`, Isaac Braud) Tier 3 port inventory:** Consistent with [`dev/SHEEPRAZOR-OPENGL-SPIKE.md`](dev/SHEEPRAZOR-OPENGL-SPIKE.md#renderer-provenance) and [`SheepShaver/tools/guest-tools-launcher/NOTICE.txt`](../SheepShaver/tools/guest-tools-launcher/NOTICE.txt), optional Hosted OpenGL Preview carries `GPL-2.0-or-later` components modified under GPLv2 section 2(a): host renderer files in `SheepShaver/src/opengl_spike/` (`SheepRazor/src/opengl/gl_context.{cpp,h}`, generated `gl_functions.inc`, `SheepRazor/src/rave/rave_gpu.{cpp,h}`, generated `rave_shaders.h`, and shader sources from `tools/rave/shaders/`), plus the guest PowerPC CFM shim `SheepRazor OpenGL.bin` (from `tools/gl/mkgllib.py` and `tools/gl/functions.txt`, `sha256: b2feb15c5984ec4b29678de4f122bec3e92d0dde4841fd58fb0b1d8c35c925cf`) embedded in `OpenGLSetupInstall.bin` / `OpenGLSetupRestore.bin` for Guest Tools v13 and the standalone `Hosted OpenGL Setup.iso` disc. The local `quickdraw_target.cpp` also follows the CGrafPort/PixMap field layout used in `SheepRazor/src/opengl/opengl.cpp`; its memory reads and clipping are SheepStation's own. Zero Apple binaries, headers, or ROM bytes are bundled; `make-guest-tools-disc.py` and `package-release.py` reject any `shlb` or `OpenGLLibrary` entry.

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
    `#3813` `--without-vnc` + `#3815` Console cutover, followed by engine-side VNC removal) drops
    `libvncserver` and OpenSSL from the engine and shipped release bundles
    ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)), enforced at staging
    (`stage_licences`) and `--verify` (`gplv2_licence_problems` in `package-release.py`).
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

**Landed (2026-12-12 to 2026-12-15, closing [`#78`](https://github.com/khawkins98/SheepStation/issues/78) + [`#15`](https://github.com/khawkins98/SheepStation/issues/15) + `Part of #11`).** Four aggregate waves (`#86`, `#87`, `#89`, `#91`), Wave 5 (`#94`), Renaissance Waves 0–4 + Milestone B (`#99`–`#110`), and Post-Wave-3 Phases 1–4 (`#112`–`#115`) landed the accepted items from the December sweep and deep dives, with exact credits verified in code comments and PR bodies:

- [#86](https://github.com/khawkins98/SheepStation/pull/86) (`9680c673`, Wave 1; fixes `#85`): persistent-format inventory (`docs/dev/PERSISTENT-FORMATS.md`), 1.0 `Compatibility` and upgrade-test notes, `check_format_versions.py` (`cebix`/Frodo 4.5, `dadanobel`/Ptolemy), handbook VDE printing & `AGENTS.md` `$AF0` caveats, and the `#85` slot-boot admission fix.
- [#87](https://github.com/khawkins98/SheepStation/pull/87) (`edff5bf2`, Wave 2): `stwcx.` XLATE slow-exit fix and `#59` `10^5`-cycle SMC stress (`billcavalieri` leads), public G4 `ppc-testresults.dat.bz2` oracle revival (`test-powerpc`, MD5 `3e29432abb6e21e625a2eef8cf2f0840`, 0/2,240,022 errors Stage A & B), `fmadds` single rounding (`dolphin-emu/dolphin#13868`, `dolphin-emu/dolphin#13900`), guest FP rounding isolation (`billcavalieri`), interpreter `isync` SMC (`mihaip` `f44bedce69`), `!PPC_ENABLE_FPU_EXCEPTIONS=0` scope comments, `#51` CAS-retry telemetry + `CONCURRENCY-MODEL.md` re-derivation (`#717`), `[JIT-WX-SELFTEST]` + `allow-jit`-only entitlement narrowing (`sierra760` `b4290ecad7`, `carbjo` `6a6ca9e75d`), `#15` CPU exit/profile census (`dadanobel`/Ptolemy), and `bench-vmx-fft`.
- [#89](https://github.com/khawkins98/SheepStation/pull/89) (`a5c60658`, Wave 3; fixes `#80`): audio pause-bleed clear (ours) and queue cap (`<=3 ms`, technique from `billcavalieri` `c65c6ecb`/`cb4fa437`) + `'cmfa'` `AudioGetInfo` (`sierra760` `89e8932167`), `[SHEEPSTATION-TESTBENCH]` (`cebix`/Frodo 4.5) + Guest Tools host-presence guard (`billcavalieri` `2df196c6c3`) + `guest_ready` RPC + CST MP atomics & 133-selector Gestalt census (`SamwiseMerriadoc`/Copland-Revamped), Mach timer condvar/join (`invariablyafk` `c338b1edab`, `asvitkine` `92f6dd6a75`), serialized ExtFS fixes (`Write`/`SetEOF` >2 GiB & >4 GiB rsrc growth by `Photosounder`/`asvitkine`; deferred Mac OS 9 FSM selectors, Tier 3 ports from Alexei Svitkine's `kanjitalk755/macemu#330` / `cebix/macemu#298`; unique <=31-byte names & 10k lookup by `ozbenh`/Snow; macOS guest-set dates `cat7/macemu-cat7` `e4af3fa079` as Tier 3 `GPL-2.0-or-later`; `cebix/macemu#297` journeys, Tier 3 port and techniques also from Alexei Svitkine; CNID preservation invariant), full port-443/loopback SheepSSL policy (`ozbenh`/Snow) + `#80` UTF-8 URL encoding, slirp `tcp_template()` in `TCPS_LISTEN` (`invariablyafk` `143db2951b`) & rate-limited DNS refresh (`ozbenh`/Snow `acb229d380`), and Rage 128 per-vertex fog (`TEX_CNTL` bit 7; `sierra760`, `Cronocide`, `RandoOnSteam` scenario leads).
- [#91](https://github.com/khawkins98/SheepStation/pull/91) (`8b56e11b`, Wave 4; fixes `#69`, `#82`, `#84`): `.sheepstation`/`.sheepvm`/disk-image file associations, `RunEvent::Opened`, `--open PATH`, and `prefs.rs` header fix (`cebix`/Frodo 4.5, `adespoton` `dadanobel/ptolemy#14`), `#84` `.storage.lock` fd-64 isolation across all 3 launch routes, E2E `#69`/`#82`/icon-search `BOMB` fixes (`SamwiseMerriadoc`/Copland-Revamped), ASan libFuzzer harnesses (`SavantEnvs` `274123c42c` reference; caught & fixed two `slirp` OOB bugs), `pef_traceback_scan.py` (`SamwiseMerriadoc`/Copland-Revamped), Ptolemy beta 6 notes, and August roundup checks.
- [#94](https://github.com/khawkins98/SheepStation/pull/94) (`aebcc451`, Wave 5; `Part of #15`): `SelfLoopPlan` bounded diamond (`NS_JIT_SELF_LOOP_DIAMOND=1`), inline `isync` fast-skip, native `mftb`/`mftbu`, and Rage 128 PM4 scan/GART/raster fast-paths.
- [#99](https://github.com/khawkins98/SheepStation/pull/99) (`f8893e81`, 2026-12-14, Tier A Pre-1.0 Hardening Wave): `chmod(0600)` + accept-time EUID + central `rpc_dispatch()` `NS_CONSOLE_OWNER_PID` auth (matches our own `console_frame.rs`; the `insidegui/VirtualBuddy` `ServiceTunnelSecurity.swift` reference recorded here at first was withdrawn in the December 2026 credit review because that file covers tunnel approval, not peer credentials); clean-room legacy `slirp` `ip_reass`/`m_cat`/`m_inc` bounds (`CVE-2019-14378` / `CVE-2020-1983` / `libslirp` `BSD-3-Clause`; `alollini/ShapeShiftShaver` `fa0870f04f` lead); `FE_TONEAREST` / `FPCR.RMode=0` enforcement across the 10 AltiVec FP ops in interpreter & AArch64 JIT (`ibraud/SheepRazor` `c663492868`/`0d9adb6795` Tier 2 `GPL-2.0-or-later`, `alollini/ShapeShiftShaver` `tools/probe/gen_cases.py` `vec_round` oracle confirmation; `test-powerpc` 0/2,240,066 errors Stage A & B); and `shared/timer.cpp` `TimerInterruptDepthGuard` deferred `TMDesc` sweep against sibling `RmvTime()` UAF (`ibraud/SheepRazor` `df1152d2ad` `PLAN.md`, Tier 2/3 `GPL-2.0-or-later`).
- [#100](https://github.com/khawkins98/SheepStation/pull/100) (`8e88bdb1`, 2026-12-14, Wave 1A APFS & Teardown Hygiene): `extfs_macosx.cpp` APFS `extendedFinderInfo`/folder `kHasBeenInited`/`<sys/xattr.h>`/`'?'` UTF-8 fallback, `extfs.cpp` `O_EXCL` create / `lstat` rename guard / `kFSMCreateFileIDRef` zeroing, and `ether_unix.cpp` pipe fd leak & idempotent `EtherExit()`/`ether_exit()` (`asvitkine/macemu` `01c0f9ba3e` / `asvitkine/macemu#16`, `0ee8105d81` / `asvitkine/macemu#11`, Tier 3 `GPL-2.0-or-later`, Alexei Svitkine; plus compiler-warning / Linux `%ms` / `add_emu()` UB cleanup `05e530d4db`, `202f4b49be`, `7a41dca8c3` and `#99` `test_sdl3_managed_controls.py` framing fix).
- [#101](https://github.com/khawkins98/SheepStation/pull/101) (`55b0c72c`, 2026-12-14, Wave 1B Input, A11y, Library UX & Dock Emblem): physical JIS/ISO SDL3 scancodes + hiding broken `Use Raw Keycodes` (SDL3 headers / `kanjitalk755/macemu` `78c5a920df` / Edward Mendelson `MacOS9` notes), Inspector WAI-ARIA `tablist`, Help external `aria-live="polite"`, `@media (prefers-contrast: more)` cascade, `View` zoom commands (`CmdOrCtrl+Shift+=`/`-`/`0`), VoiceOver/`outSPOKEN 9.0` FAQ/README docs, non-mutating Library filter/sort + metadata-only `media_health.rs` + error-banner `Create Bug Report...`, and booted-OS Dock badge (`dock_emblem.rs`) (`utmapp/UTM` Apache-2.0, `insidegui/VirtualBuddy` BSD-2-Clause, `OpenEmu/OpenEmu` `LibraryController.swift` BSD-3-Clause, and `dadanobel/ptolemy#29` Em Adespoton GPL-2.0 design references).
- [#102](https://github.com/khawkins98/SheepStation/pull/102) (`3eec3b68`, 2026-12-14, Wave 2 Pure-Fraction ISA Verifiers & Rage 128 Pro 3D Parity): independent pure-`Fraction` AltiVec/scalar FP verifiers across `interp`/`jit`/`jit-spec0` + G4 7447A `vlogefp`/`vexptefp` notes (`ibraud/SheepRazor` `tests/isa/altivec_fp.py` `310e219e91` & `fp_estimate.py` `e0509299ed` Tier 3 `GPL-2.0-or-later`, Isaac Braud; `alollini/ShapeShiftShaver` ShapeShift Probe 1.3 clean-room reference), plus clean-room ATI Rage 128 Pro 3D register parity for scissor-sized offscreen `DST_PITCH_OFFSET` & Z bounds (eliminating `21,586,802` live `Graphing Calculator` `dst-surface` drops), `TEX_CNTL_C` bit 13 (`0x2000`) ARGB1555 cutout, `ALPHA_TEST_EN` (`0x0400`), expanded blend factors `0..10`, and 256-entry `FOG_TABLE` LUT with `"R128"` state `v2`/`v1` compatibility (`codingncaffeine/OpenPowerMac` `886809a1c5`, `amcchord/ClassicMac` `d5ca30c534` Tier 1/2 clean-room leads only).
- [#103](https://github.com/khawkins98/SheepStation/pull/103) (`85c4dcae`, 2026-12-14, Wave 2B Rage 128 Linear/24/32-bit Z & 32x32/Color Cursors): clean-room Rage 128 Pro linear/tiled 16/24/32-bit Z surfaces (`Z_STEN_CNTL` bits `2:1`) and generalized `op=9a` mixed depth clears (eliminating `7,878,502` live `Graphing Calculator` `z-state` drops; `760,278` Metal triangle draws and `233` `op=9a` clears with `dst-surface=0 z-state=0`, `openbsd/xenocara` `r128_reg.h` / `ArcticaProject/nx-libs` `r128_state.c` Tier 1/2 specs), plus 32x32 & 1–8-bit indexed-color `cscSetHardwareCursor` / `cscDrawHardwareCursor`, SDL3 color cursors, 32x32 ATI cursor overlays, `"VIDE"`/`"VIDC"` v3 snapshot compat, and TSan/ASan mutex synchronization (`ibraud/SheepRazor` `fc296c63c6`, Isaac Braud, Tier 3 `GPL-2.0-or-later`).
- [#104](https://github.com/khawkins98/SheepStation/pull/104) (`890a92fb`, 2026-12-14, Wave 2B CUPS, Guest Tools Handshake, Compat/VDE/AWACS & L8 Corpus): direct `/usr/bin/lp` + `lpstat -e` host printing and `SheepStation Architectural` PPD (Edward Mendelson `macos9osx.html` Tier 2 UX ref), bounded `[SHEEPSTATION-SETTINGS]guest-tools-installed` handshake across C launcher/bridge/Rust/UI (`utmapp/UTM` Apache-2.0, `insidegui/VirtualBuddy` BSD-2-Clause, `mihaip/infinite-mac` Tier 2 refs; Guest Tools ISO rebuilt to v8 in `#110`), 5-tier `.github/ISSUE_TEMPLATE/compatibility_report.md` (`dolphin-emu/dolphin`, `wiki.rpcs3.net`), `USER-HANDBOOK.md` `vde_switch` + `lampmerchant/tashrouter` (`GPL-3.0`) guide, AWACS Register 1 real-hardware mute bits (`0x080`/`0x200`, correcting `mamedev/mame` `awacs_macrisc.cpp` `55d4cd5fd1` `BSD-3-Clause` R. Belmont `0x100`) & status/readback constants (`audio_awacs_dispatch.h`), and external-only `L8` guest workload corpus (`SheepShaver/e2e/l8_workloads.py`).
- [#105](https://github.com/khawkins98/SheepStation/pull/105) (`e46b9a7c`, 2026-12-14, Wave 3B SDL3 USB HID Gamepad + Opt-In Seamless Spike): virtual USB OHCI Port 2 HID gamepad (`0x1209:0x5353`, `usb_hid_gamepad.h`, `gamepad` pref, `"GPAD"`/`"NWMC"` v2 state with v1 compat, mapping informed by Isaac Braud's `ibraud/SheepRazor` `gamepad.cpp` (`a7bcfd80fb`, `GPL-2.0-or-later`) and reimplemented; live 9.2.2 boot `[OHCI-GAMEPAD] configured=1 address=40 reports=1`) plus strictly opt-in (`NS_SEAMLESS=1` / `seamless` pref) single-overlay transparent cutout prototype (`seamless_regions.h/.cpp` adapting `ibraud/SheepRazor` `Isaac Braud` `GPL-2.0-or-later` `0x0A90`/`0x0B5C`/`0x0BAA` walks through VM-on `ns_xlate_hle_scope` with inline provenance; `mcbridet/Blue` `AGPL-3.0` single-overlay architectural reference; live 9.2.2 `[SEAMLESS-PROBE] layers=4 windows=9 drawn=2 mask_pixels=267091 refused=0`).
- [#106](https://github.com/khawkins98/SheepStation/pull/106) (`d64b459b`, 2026-12-14, Wave 3C Snapshot-Safe Ed25519 Updater Guard & Linux Packaging Recipes): fail-closed pure-Rust RFC 8032 Ed25519 manifest verifier (`app_updater.rs`, RFC 8032 §7.1 vectors + downgrade/URL guards) and pre-update `assess_snapshot_update_risk()` library scanner (`insidegui/VirtualBuddy` `BSD-2-Clause`, `dolphin-emu/dolphin` `UpdaterCommon.cpp`, keeping automatic network fetch off pending `M3-4`), arm64 macOS Homebrew Cask template (`packaging/homebrew/sheepstation.rb`), reproducible Linux Flatpak/AppImage recipes targeting `silicon-sheep` (`packaging/linux/`, `SegHaxx/macemu-flatpak` `GPL-2.0-or-later` & `dolphin-emu/dolphin` design refs; live Linux builds `UNMEASURED` on macOS host), and `docs/dev/LIBSLIRP-PASST-MIGRATION.md` (`libslirp` `BSD-3-Clause`, `passt` `GPL-2.0-or-later` / `BSD-3-Clause`).
- [#107](https://github.com/khawkins98/SheepStation/pull/107) (`7efe61e2`, 2026-12-14, Wave 3 L5 Opt-In `IOSurface` Metal Frame Upload): double-buffered `kCVPixelFormatType_32BGRA` `CVPixelBufferRef` / `IOSurface` wrapper for SDL3 Metal (`NS_SDL3_IOSURFACE_FRAME=1` default OFF, `NS_L5_FRAME_METRICS=1`, `ibraud/SheepRazor` `Isaac Braud` `GPL-2.0-or-later` Tier 3 inline provenance). Pre-registered quiet-host interleaved `n=2` benchmark (`newworld-native-product-v0228`, `load5` `2.01-3.72`) verified **GO**: `3.13x`/`2.72x` faster per frame (`44.70`/`48.85` vs `140.13`/`132.69 us/frame`), `4.27x`/`3.89x` faster per dirty pixel (`0.252`/`0.277` vs `1.074`/`1.077 ns/px`), equal `cow_faults` (`3`), and lower `page_faults` (`10912`/`10916` vs `11530`/`11799`).
- [#108](https://github.com/khawkins98/SheepStation/pull/108) (`71be5b8f`, 2026-12-14, Live Seamless / Coherence Mode & Status Bar Indicator): converts `#105`'s startup-only Seamless mode into a live runtime toggle (`SDLVideoSetSeamless`/`SDLVideoGetSeamless`, RPC methods `67`/`68`, View -> `Seamless Mode`, toolbar button, Display Settings `Start in Seamless Mode`, and SheepStation running controls; default OFF), paired with a Parallels Coherence-style `NSStatusItem` with an active indicator dot (`Exit Seamless Mode`, `Bring Classic Windows to Front`, `Mac Settings...`, `Shut Down...`), `CALayer.opaque` content toggling, and safe `L5` `IOSurface` <-> `SDL_BLENDMODE_BLEND` frame swapping (`zydeco/macemu` `tree/rootless` + `ibraud/SheepRazor` `GPL-2.0-or-later` Tier 3 provenance).
- [#109](https://github.com/khawkins98/SheepStation/pull/109) (`952865c2`, 2026-12-15, Opt-In `.AppleSoundInput` Microphone, Per-Mac Media Config & macOS TCC): ports opt-in (`soundin` / `NS_SOUND_INPUT=1`, default OFF) `.AppleSoundInput` Sound Input Manager driver & `'inav'`/`'inpt'` selectors (`cat7/macemu-cat7` `fba7fde7e2`, `ac37c7685e`, `2e99ca59a2`, `f180f531`, author `cat7`, AI co-author `Claude Opus 5.5`, Tier 3 `GPL-2.0-or-later` inline provenance) hardened with Mac OS 9.2.2 `DRVR id=4` name matching, VM-on `hle_guest_span_access` pointer validation (`paramErr`/`noHardwareErr`), `INTFLAG_SOUNDIN` `OP_IRQ`/`OP_IRQ_NW` wiring, SDL3 capture + `NS_SOUNDIN_TEST_TONE=1`, RPC 69/70, per-Mac `AVCaptureDevice` Microphone/Camera TCC discovery & config, and strict outer-vs-helper TCC entitlement isolation ahead of QuickTime `vdig` webcam support ([`#11`](https://github.com/khawkins98/SheepStation/issues/11)).
- [#110](https://github.com/khawkins98/SheepStation/pull/110) (`4a7c4283`, 2026-12-15, Opt-In Host Webcam, Retro68 QuickTime `vdig` Extension & Guest Tools v8): adds opt-in (`camera` / `NS_WEBCAM=1`, default OFF) AVFoundation + deterministic color-bars test-pattern (`__test_pattern__` / `NS_WEBCAM_TEST_PATTERN=1`) host webcam capture bridged over VM-on-safe `0xFE7F` (`'NSCM'`) F-line HLE spans (`NS_HLE_SITE_WEBCAM_PARAM` / `WEBCAM_BUF`, 4 KiB page chunking and atomic preflight), Retro68 68k INIT + PowerPC CFM `'vdig'` extension (`WebcamExtension.bin`), `SetupWebcam.bin`, Guest Tools disc v8, `WebcamProbe.bin`, `camera_active` RPC 69/70 field, `camera`/`cameradevice` prefs round-trip, and running-Mac `Disconnect Camera` control (`Part of #78`, `Part of #11`).
- [#112](https://github.com/khawkins98/SheepStation/pull/112) (`641ce3cf`, 2026-12-15, Phase 1 9.2.2 Sound-In, Webcam `'vdig'` & Doc Audit): adds depth-1 `SPBSignInDevice` stub + Time Manager `SoundInTmPoll` (`OP_SOUNDIN_PRIME` `'SITM'`) for NewWorld `.AppleSoundInput`, Finder `_DrawMenuBar` post-boot `'vdig'` verification + `MoveHHi`/`HLock` + `NewPtrClear`/`touch_dst_pages()` VM-on safety for `WebcamExtension.bin`, `SoundInProbe` + `test_sound_input.py` (`timeout=60`), inline provenance & doc refresh (`Part of #11`; clean shipping `WebcamProbe` & `SoundInProbe` `PASS`, while real-Mac interactive Camera/Mic TCC stays open on `#11` and pre-existing iMovie 2 `'Project Choices'` `AF0=0001` hang is recorded `UNMEASURED` with `--no-media` control).
- [#113](https://github.com/khawkins98/SheepStation/pull/113) (`fe1d56e9`, 2026-12-15, KeyLargo Screamer/AWACS Codec & DBDMA Compressed Audio): clean-room hardware reimplementation of KeyLargo Screamer/AWACS (`0xF3014000+0x1000`) and TX/RX DBDMA (`0xF3008000`/`0xF3008100`, `LOAD_WORD`/`STORE_WORD` `KEY_SYSTEM` + full 8-bit `S7..S0`), OpenPIC IRQs (`0x18`/`0x09`/`0x0a`), `/pci@f2000000/mac-io@c/davbus@14000/sound` OF node, signed-deficit real-time DAC pacing, `"AWAC"` v1 / `"NWMC"` v3 save-restore, SDL3/SDL2 AWACS mixing, and `NS_M18_DEV_AWACS` graduated NewWorld default-on so `Apple Audio Extension` / `Apple Mixer` runs natively (compressed QuickTime `'QDM2'` audio still remains silent; references Linux `sound/ppc/awacs.{h,c}`, MAME `awacs_macrisc.cpp`, `mcayland/openbios`, and QEMU `hw/misc/macio/mac_dbdma.c`; a December 2026 review reclassified the MAME and QEMU parts as adapted (see [`CREDITS.md`](../CREDITS.md#code-we-adapted)) and replaced the OpenBIOS sound description with our own; `Refs khawkins98/NewSheep#3630`).
- [#114](https://github.com/khawkins98/SheepStation/pull/114) (`0c9ed411`, 2026-12-15, Multi-Root Live ExtFS Mounts): adds repeatable `extfs_root [ro:][label=]/abs/path` shared-folder roots + Virtual Container Mode (`extfs false`), recursive `g_extfs_mutex` + `g_open_fcb_mount` open-handle custody (covering host-unlinked open files), read-only & mount-root enforcement, atomic v1/v2 CNID snapshot persistence, console-peer-authorized C2.0 RPC methods `71`/`72`/`73`, running-VM storage-lease borrowing (`with_vm_storage_lease`), and `"partly-live"` SheepStation Settings UI (`insidegui/VirtualBuddy` `ff855c2808` `BSD-2-Clause` UX/live-CNID reference; `asvitkine` `kanjitalk755/macemu#330` `GPL-2.0-or-later` `retire_fsitem` provenance; `Refs khawkins98/NewSheep#3735`).
- [#115](https://github.com/khawkins98/SheepStation/pull/115) (`c80270e2`, 2026-12-15, Phase 4 TimeBase, `mftb` Pairing & Direct-RAM PM4 2D Fast-Paths; fixes `#15`): adds exact 25 MHz `ns_to_tb` fast-path (`ns / 40u`), AArch64 JIT `NS_JIT_MFTB_PAIR` contiguous `mftb`/`mftbu` snapshot coalescing (+ `#1925` 32-bit `MOV` `0x2A0003E0u` fix), and direct-RAM PM4 indirect/GART pointer hoisting (`page_off <= 0xffcu` bounds guard), `0x9a`/`0x91` 2D fast-paths with inline 8-bpp `PATCOPY` span fill, cached `ati_display_bar0_host_base`, and refreshed `docs/BENCHMARKS.md` (Speedometer 8-bit QD `100.582` vs BASE `92.704` [`+8.50%`] and QEMU `86.112`; MacBench 5.0 Graphics `32,015` vs QEMU `15,529` [`2.06x`]).
- Ptolemy 1.0 gap Wave 1 & Wave 2 (`74173eca`, 2026-12-17): clean-room implementation of USB closed-loop pointer convergence, SDL3 presentation gamma LUT / aspect lock / fullscreen sync, storage flush durability & bounds preflight, 4 ms duty-cycle CPU pacer & 10 s DEC hang watchdog, Rage 128 Pro 2D/3D caps (`RaveGlWitness` 17/17 live OS 9 RAVE/GL pixel witnesses), and quiet CINEBENCH 2003 + `v1.0-gold` re-verification (zero Ptolemy source imported).
- [`#125`](https://github.com/khawkins98/SheepStation/pull/125) (`3f0f223e`, 2026-12-17, Ptolemy 1.0 gap Wave 3) and [`#131`](https://github.com/khawkins98/SheepStation/pull/131) (`4cc4167d`, 2026-12-17, closes `#2`): Direct Pointer convergence, SheepStation Dock, 768 MB / 1 GB Mac Memory parity, localized non-English Mac OS 9 installer CD support (zero Ptolemy source imported), and the in-app Third-Party Acknowledgements viewer under `Help`.

#### Landed in RC3 (2026-12-18 to 2026-12-21)

These changes on `main` after RC2 used or were prompted by outside work. All are in
[RC3](https://github.com/khawkins98/SheepStation/tree/v1.0.0-rc.3).

| Change | Credit | What was used |
|---|---|---|
| [#151](https://github.com/khawkins98/SheepStation/pull/151) (`74e3d857`): optional Hosted OpenGL Preview, off by default | Isaac Braud, [SheepRazor v0.2.2](https://github.com/ibraud/SheepRazor/tree/781c3606810c3a98819b356e72b8605e73cb8994) | **Tier 3 port**, GPL-2.0-or-later, modified. File inventory is under [Related-project registry](#related-project-registry). SheepStation Display itself is local work. |
| [#150](https://github.com/khawkins98/SheepStation/pull/150) (`cad959d0`): keep registers live across segments of a loop (`NS_JIT_SELF_LOOP_SEGMENTED`, off by default) | dadanobel, [Ptolemy](https://github.com/dadanobel/ptolemy)'s Epicycle core | Idea only. The implementation extends SheepStation's loop planner. |
| [#152](https://github.com/khawkins98/SheepStation/pull/152) (`9e12cfb6`): adapt scalar floating-point blocks when the guest changes mode | dadanobel, Ptolemy's `fp_owe` for the existing scalar shortcut | Idea only, already in the tree. The mode adaptation follows SheepStation's AltiVec check in [#49](https://github.com/khawkins98/SheepStation/pull/49). |
| [#142](https://github.com/khawkins98/SheepStation/pull/142) (`c3998eeb`): MacJapanese shared-folder names | Nikolai Vavilov (seishun), [macemu #1](https://github.com/mihaip/macemu/pull/1) and [Infinite Mac #179](https://github.com/mihaip/infinite-mac/pull/179); Mihai Parparita, [`b7b5cb4a10`](https://github.com/mihaip/macemu/commit/b7b5cb4a102c3cd9054f2667a6e4e71194a569d3) | Test idea. Independent implementation. |
| [#143](https://github.com/khawkins98/SheepStation/pull/143) (`228965c2`): check both forks before publishing an Exchange Disk import | pappadf, [Granny Smith #416](https://github.com/pappadf/granny-smith/issues/416) and [draft #511](https://github.com/pappadf/granny-smith/pull/511) | Test idea. Independent implementation. |

The PRs for [#141](https://github.com/khawkins98/SheepStation/pull/141) (small windows) and [#153](https://github.com/khawkins98/SheepStation/pull/153) (returning to compiled code
at high addresses) record no outside source.

#### SheepRazor changes after the ported version

SheepRazor `main` moved 81 commits from `v0.2.2` to
[`2179056a49`](https://github.com/ibraud/SheepRazor/compare/781c3606810c3a98819b356e72b8605e73cb8994...2179056a4914adf65a91f732840884a49f20a4b4)
(2026-12-19). It changes `gl_context.cpp`, `rave_gpu.{cpp,h}` and the shaders that SheepStation
carries. We read the commit list and changed files, not the patches. Nothing here has been tested.
SheepStation's [copy](../SheepShaver/src/opengl_spike/opengl/gl_context.cpp) has its own lighting for
directional and positional lights. It lacks the other OpenGL features listed here.

- **OpenGL features:** texture coordinate generation, fog, user clip planes, stencil, `glDrawPixels`,
  display lists, lighting and two texture units (`ibraud/SheepRazor#48` to `ibraud/SheepRazor#55`).
- **Speed:** NEON and SSE2 paths for pixel swaps, the RAVE CPU present and several AltiVec
  interpreter operations (`ibraud/SheepRazor#36` to `ibraud/SheepRazor#47`).

Before updating the port, check each new call that takes a guest pointer. The SheepStation bridge
must copy that data page by page through the guest's translation. Compare upstream lighting with
SheepStation's version instead of overwriting it, and keep credit to Isaac Braud.

#### Deferred and remaining items

**Measured and deferred (Wave 0 & `#15` census):**

- **OpenPIC CTPR** (`qemu` `2c87618bcc`): Wave 0 measured `iacks_bad=0` and `lp_ctpr_gated=0` across loaded 9.2.2 and 3D game boots; kept as a known delta from the pinned QEMU 11.0.2 oracle.
- **Null audio sink** (`carbjo` `99b4523714`, `ozbenh`/Snow `7ef3ab81bf`): Wave 0 measured `nosound` and forced open-failure boots cleanly rejecting via `noHardwareErr` without hanging.
- **App Nap opt-out** (`billcavalieri`): Wave 0 measured `59.97 ticks/s` across 121.3s hidden `--gui`; no throttling observed.
- **Census-0 FP/AltiVec forms** (`dadanobel`/Ptolemy `fres`/`frsqrte`/`vrfip`/`vrfim`/`vcmpbfp`/FP `Rc=1`/tiny denormals): 0 hits across `23.27M` exits in `#87`; moved to Later on `#78`. (`--deterministic` flag in `sheep` was skipped in favor of `SheepShaver/tools/diagnostics/ns-load-ab`.)
- **Finder `>8191`-byte `rowBytes` drag mask** (`L11` tail): left unpatched because the host display clamped below `2560x1440` (`32bpp`), leaving no reproduction. (`L5` `CVPixelBufferRef` / `IOSurface` was initially deferred `UNMEASURED` at `load5=5.78`, then passed Measure-First **GO** on quiet host `load5=2.01-3.72` and landed opt-in in [`#107`](https://github.com/khawkins98/SheepStation/pull/107).)

**Remaining candidates.** Tracker [#78](https://github.com/khawkins98/SheepStation/issues/78) is now **CLOSED**.

- **Sound input & camera media:** `cat7`'s opt-in `.AppleSoundInput` driver (`cat7/macemu-cat7`), VM-on HLE span hardening, SDL3 capture, macOS Microphone/Camera TCC entitlements & UI, and per-Mac media configuration landed in [`#109`](https://github.com/khawkins98/SheepStation/pull/109) (`952865c2`); opt-in host AVFoundation / test-pattern webcam passthrough, Retro68 QuickTime `vdig` extension (`WebcamExtension.bin`), `SetupWebcam.bin`, Guest Tools v8, and `Disconnect Camera` landed in [`#110`](https://github.com/khawkins98/SheepStation/pull/110) (`4a7c4283`); NewWorld `.AppleSoundInput` depth-1 sign-in / `TMTask` polling, `WebcamExtension` post-boot/VM-on hardening, `SoundInProbe`, and clean shipping 9.2.2 probe passes landed in [`#112`](https://github.com/khawkins98/SheepStation/pull/112) (`641ce3cf`), leaving real-Mac interactive Camera/Mic TCC confirmation open in [`#11`](https://github.com/khawkins98/SheepStation/issues/11).
- **Other Later items:** 47 lower-priority or trigger-gated items remain archived in `#78`'s collapsed "Later" list (only pull in when a concrete trigger fires).
- **Not adopted:** `kanjitalk755/macemu#332` and the other HLE `gfxaccel` engines (synthetic capability and licence gaps). SheepRazor's separate OpenGL renderer was later ported as an opt-in in [#151](https://github.com/khawkins98/SheepStation/pull/151).

**Already present here:** `stfiwx`, the audio_sdl3 shutdown fix, the slirp `%256s` fix, the subfe/adde
carry fix (rcarmo PR #1 is redundant) and the AltiVec aliasing fix.

### 2026-12-13 Delta & Mac OS 9 Renaissance Refresh

A follow-up delta sweep on `2026-12-13` (against `origin/main` `614b377d`, post-Waves 1–5 and `#93`) re-checked all 3 vertical lineage repositories, all 24 watchlist rows, all 7 related-project registry entries, 376 enumerated forks across depth 0–2 (8 active since `2026-12-09`; `Shaah/SheepStation` remains the sole mirror fork of `khawkins98/SheepStation`), and non-fork Mac OS 9 / PowerPC emulator projects.

- **Track A lineage & watchlist movements:**
  - `kanjitalk755/macemu#332` (OpenGL/RAVE HLE) closed unmerged on `2026-12-11` (`kanjitalk755/macemu` now has 0 open PRs); that work continues in `asvitkine/macemu#15` (`754a5117c9`).
  - `asvitkine/macemu` advanced from `9c7eba74d0` to `e3a4cd706c`, with work on `.sheepvm`, ExtFS macOS FinderInfo/APFS fixes, `ether_unix` error/exit fixes, `slirp` bounds, compiler-warning/UB cleanups, Dear ImGui prefs and OpenGL `gfxaccel`. See the [branch audit](#branch-and-pull-request-audit-2026-12-18) for the separate AppleTalk work.
  - `carbjo/PocketShaver` moved `master` to `3f0543e649` and added `os-x` (`de70894727`, PocketShaverX Mac OS X 10.0–10.4). `e-z-g/macemu` moved `master` to `0fa1e5d165` (16:9 mode IDs already covered by `display_modes.cpp` here) and deleted `carmen-android`. `dadanobel/ptolemy` moved `main` to `5ea4546e0e` (splitting `dadanobel/ptolemy#14` into `dadanobel/ptolemy#28`–`#32` and merging `PowerMac3,1` / Classic 3D docs `#21`–`#24`). `qemu/qemu` had 0 commits in `hw/ppc`, `hw/intc/openpic.c`, `hw/misc/macio`, or `target/ppc` since `2026-12-09`.
  - Non-fork GitHub queries surfaced `ibraud/SheepRazor` (`GPL-2.0`), `chromasystemprofessional/Zac-OS-9` (`GPL-3.0`), `mcbridet/Blue` (`AGPL-3.0`), `amcchord/ClassicMac` (`MIT`), `cat7/openbios` (`G4-openbios` `cd4061b7b3`, `screamer` `4f24b0b0f8`), `Korkman/macemu-appimage-builder` (`0a68fe27f6`, `GPL-3.0`), `pkgforge-dev/SheepShaver-AppImage` (`5fd2ab945f`, `MIT`), `pappadf/granny-smith` (`e1570d4804`, `MIT`), and standalone `emendelson/macemu-rootless` (`936aa93bab`, BasiliskII-only), while `mabam/macemu` now returns HTTP 404.

- **Three Mac OS 9 seamless/coherent-style architectures compared with `zydeco/macemu` `rootless`:**
  - `zydeco/macemu` (`rootless` `841a7cc048`) and its descendants (`PegLeg-Computer/macemu-rootless`, `emendelson/macemu-rootless`) remain **68k BasiliskII-only** (`LayerList` / 68k trap patches + `#8789fe` `VIDEO_CHROMAKEY`, whose Cocoa helpers already sit in `utils_macosx.mm` under `#ifdef VIDEO_CHROMAKEY`).
  - `ibraud/SheepRazor` (`GPL-2.0-or-later`, Isaac Braud, **Tier 3**) implements zero-guest-patch Layer-1 seamless windows for Mac OS 9 (`0x0A90` `CurLayer` + `0x0B5C` `MBSaveLoc` walk, per-window transparent `NSWindow`/`HWND` with retained pixels plus single overlay in `screen seamless`, and single cutout overlay in `screen seamless/overlay`). Adaptation to SheepStation's real-NK2 `newworld` requires MMU-translated guest walks (`ns_xlate_hle_scope`, already used for `0x09D6` read-only introspection in `ui_introspect.cpp`) and 9.2.2 offset verification.
  - `mcbridet/Blue` (`AGPL-3.0`, Tim McBride, `80bb5a8`, **Tier 1 / 2 reference only**) implements zero-guest-patch **single-overlay** seamless windows across **Mac OS 8.5–9.2.2** and Pippin (`0x0A90`/`0x0B5C`/`0x0BAA` + `512`-rect `YX` hit-testing + Finder **Go** menu, verified on 9.2.2 up to `5120x1440`), rejecting per-window host surfaces because of Wayland positioning limits and shared-VRAM occlusion.
  - `chromasystemprofessional/Zac-OS-9` (`GPL-3.0` repo with `GPL-2.0-or-later` `sheepshaver-classic-bridge.patch`, Adam Lawson, **Tier 1 / 2 reference only**) implements an **in-guest Retro68 `Startup Items` agent** with native PPC `InterfaceLib` transition-vector hooks replaying QuickDraw calls into per-window offscreen `GWorld`s (`0x09D6` `LMGetWindowList()`), avoiding occlusion gaps when exporting to Qt/Wayland over ExtFS + `OP_CLASSIC_BRIDGE`.

- **Verified public-safe technical & oracle leads surfaced on 2026-12-13 (Tier A landed in [`#99`](https://github.com/khawkins98/SheepStation/pull/99), Wave 1A in [`#100`](https://github.com/khawkins98/SheepStation/pull/100), Wave 1B in [`#101`](https://github.com/khawkins98/SheepStation/pull/101), Wave 2 in [`#102`](https://github.com/khawkins98/SheepStation/pull/102), Wave 2B in [`#103`](https://github.com/khawkins98/SheepStation/pull/103)–[`#104`](https://github.com/khawkins98/SheepStation/pull/104)):**
  - **AltiVec FP rounding ignoring `FPSCR[RN]` (landed in `#99`, `f8893e81`):** (`ibraud/SheepRazor` Tier 3; `alollini/ShapeShiftShaver` `vec_round` Tier 1/2 oracle) AltiVec PEM Rev. 3 requires round-to-nearest-even regardless of scalar `FPSCR[RN]`; fixed across interpreter (`ScopedAltiVecRoundingGuard`) and AArch64 JIT (`emit_vfp_rne_enter`/`leave`, `s_vfp_nj0_spec` bailout) for the 10 affected ops (`vaddfp`, `vsubfp`, `vmaddfp`, `vnmsubfp`, `vrefp`, `vrsqrtefp`, `vlogefp`, `vexptefp`, `vcfsx`, `vcfux`), leaving scalar `FPSCR[RN]` and rounding-invariant vector ops (`vrfin`/`vrfiz`/`vrfip`/`vrfim`/`vmaxfp`/`vminfp`/`vcmp*fp`) unaffected (`test-powerpc` 0/2,240,066 Stage A+B).
  - **Legacy `slirp` `ip_reass` & `m_cat` heap overflow (landed in `#99`, `f8893e81`):** (`alollini/ShapeShiftShaver` `fa0870f04f` Tier 1/2 lead -> clean-room fix from `libslirp`) Fixed `delta` tracking before `m_cat()`, `IP_MAXPACKET` checks, `m_cat()` growth bounds, and `m_inc()` null-safety (`CVE-2019-14378` / `CVE-2020-1983`) with ASan verification (`test_slirp_reass_asan.py`).
  - **Pure-fraction PowerPC & AltiVec ISA verifiers + G4 7447A notes (landed in `#102`, `3eec3b68`):** (`ibraud/SheepRazor` `tests/isa/altivec_fp.py`, `fp_estimate.py` Tier 3; `alollini/ShapeShiftShaver` `ShapeShift Probe 1.3` 32-segment `vlogefp`/`vexptefp` hardware oracle Tier 1/2): `isa_fp_oracle.py`, `test_isa_fp_oracles.py` (`test-tools-ci`), and `run-isa-fp-oracles.py` (`0` failures across `interp`/`jit`/`jit-spec0`) complement `test-powerpc.cpp`.
  - **`extfs_macosx.cpp` APFS & xattr hygiene (landed in `#100`, `8e88bdb1`):** (`asvitkine/macemu` `01c0f9ba3e`, `asvitkine/macemu#16`, Alexei Svitkine, Tier 3): avoids clobbering APFS `extendedFinderInfo`, fixes folder `kHasBeenInited`, replaces deprecated `syscall(SYS_*xattr)` + startup probe with `<sys/xattr.h>`, and adds `'?'`-substituted UTF-8 fallback paired with `O_EXCL`/`lstat` guards (`extfs.cpp`).
  - **`TimerInterrupt` `RmvTime` UAF hazard (landed in `#99`, `f8893e81`):** (`ibraud/SheepRazor` `df1152d2ad` design note, Isaac Braud, Tier 2/3) Fixed `shared/timer.cpp` with `TimerInterruptDepthGuard` + deferred `TMDesc::removed` sweep across nested interrupts and `TMTask` reuse with ASan verification (`test_timer_rmvtime_uaf.py`).
  - **`ether_unix.cpp` fd leak & `EtherExit()` teardown safety (landed in `#100`, `8e88bdb1`):** (`asvitkine/macemu` `0ee8105d81`, `asvitkine/macemu#11`, Alexei Svitkine, Tier 3) plus compiler-warning / latent-UB hygiene (`05e530d4db`, `202f4b49be`, `7a41dca8c3`: `macos_util.cpp` tautological function checks, Linux `sys_unix.cpp` `%ms`, dead `slirp/misc.c` `add_emu`, `ether_unix.cpp` `snprintf`).
  - **ATI Rage 128 Pro PM4 vs `ibraud/SheepRazor` SDL3 GPU HLE & 3D parity (PM4 3D parity landed in `#102`, `3eec3b68`):** (`ibraud/SheepRazor` Tier 3; `codingncaffeine/OpenPowerMac` + `amcchord/ClassicMac` `R100`, Tier 1/2 hardware register references):
    - *Architecture boundary (`#888`, as recorded 2026-12-13; superseded below):* `ibraud/SheepRazor`'s RAVE/OpenGL 1.1 HLE (`NATIVE_RAVE`, `NATIVE_OPENGL` using `rave_gpu.cpp` `SDL_CreateGPUDevice` graphics shaders and `Mac2HostAddr` guest-pointer marshaling) is incompatible with Mac OS 9.2.2 VM-on Coherent Memory (`ns_xlate_hle_scope` fails on unpaged guest buffers and bare `width=0` discontiguous `Mac2HostAddr` reads), and requires replacing Apple's `OpenGLLibrary`. SheepStation keeps default Mac OS 9.2.2 graphics on authentic Rage 128 Pro NDRV -> GART -> PM4 -> Metal/CPU (`AtiPM4HostBackend`), reserving HLE RAVE/GL strictly for a future explicit opt-in or flat V=P mode; `SheepRazor`'s `tests/opengl/test_pixels.cpp` and `SDL_GPUComputePipeline` (`mkshaders.py`) compute-pipeline scaffolding (rather than `rave_gpu.cpp`'s vertex/fragment rasterizer) fit future cross-platform Linux Vulkan `AtiPM4HostBackend` work preserving `ati_pm4_metal.mm` CPU-oracle bit parity.
    - *Update 2026-12-21:* [#151](https://github.com/khawkins98/SheepStation/pull/151) shipped the explicit opt-in. Its bridge avoids the raw `Mac2HostAddr` reads by copying textures, client arrays and matrices [page by page](../SheepShaver/src/opengl_spike/guest_buffers.h) through the guest's translation, so it runs with guest VM on. Donor handlers that still take raw guest pointers stay [outside the call set](dev/SHEEPRAZOR-OPENGL-SPIKE.md#renderer-provenance). It still replaces Apple's `OpenGLLibrary`, with a backup and restore. New Macs now default to SheepStation Display. ATI Rage 128 Pro remains a [deprecated manual choice](dev/SHEEPSTATION-DISPLAY-PLAN.md).
    - *Rage 128 Pro 3D register parity (`#102` `3eec3b68`, `#103` `85c4dcae`):* Clean-room parity landed for scissor-bounded offscreen `DST_PITCH_OFFSET` & Z validation (eliminating `21,586,802` `dst-surface` drops), `TEX_CNTL_C` bit 13 (`0x2000` ARGB1555 cutout), `ALPHA_TEST_EN` (`0x0400`), expanded blend factors (`0..10`), 256-entry `FOG_TABLE` LUT (`0x4000` + `0x1a14`/`0x1a18`), and linear/tiled 16/24/32-bit Z surfaces + generalized `op=9a` mixed depth clears (eliminating `7,878,502` `z-state` drops on live `Graphing Calculator`).
  - **Guest stress, modern-app & preservation targets (verified seams + `614b377d` observations):**
    - `matjam/os9-enforcer`: matches `614b377d` real-NK2 `newworld` MMU/DSI contracts (`PP=11` read-only for `Ks`/`Kp`, `DSISR=0x0A000000`, segment-scoped `mtsr`/`tlbie`, `icbi` reverse PA->EA aliasing, `#94` `SelfLoopPlan` bailouts), while `TrampolineLoaderActiveRomIsExactV0228()` enforces exact stock `v02.28` ROM identity (`64`/`128`/`512 MiB` exit `78` on patched ROMs; `256 MiB` requires explicit `NS_M18_GUEST_VM_OFF=0`).
    - `smithwicks-red/classic-media-center` & `smithwicks-red/h264-classic`: `127.0.0.1:8080` stays inside guest Open Transport loopback, outbound port-443 BearSSL (`macTLS`) TLS 1.2 hits `[SHEEPSSL]` `serve_plain_relay("modern-tls")` (subject to the 5 s / 16 KiB single-record `ClientHello` peek and legacy `slirp` IP-fragment limits), and `h264-classic` exercises AAC `'mp4a'` -> QuickTime 6 `'twos'` PCM (whereas `'QDM2'` remains silent); `AVCDecLib`'s integer AltiVec kernels are unaffected by scalar `FPSCR[RN]` rounding leaks, unlike floating-point AltiVec consumers.
    - `ptrickyy/macsurf` & `matjam/aura`: live `614b377d` runs confirmed `MacSurf` v1.3.1 (shipped `SIZE` min `164` / pref `194` MB; `256`/`512 MiB` guests) passes 6 BearSSL TLS 1.3 (`0x0304`, SNI) sockets unread through `[SHEEPSSL]` (`outcome=plain-relay why=modern-tls`) before hitting a guest Duktape `dsAddressErr` Type 2 (`duk_bi_date_prototype_set_time`) with clean Finder recovery and guest `POWERDOWN`, while pre-`macTLS` builds (`SIZE` min `37` / pref `64` MB) spin in OT after a TCP RST on port `8765`. `matjam/aura` pairs a `64 MiB` heap with async OT/`HoldMemory` deferred-task `sync` barriers and `QuickJS-ng`/MbedTLS.
    - Troy Innocent's `IDEA_ON>!` (`1990s-cdrom-art.au`, AusEaaSI `MacOS9.0.4` target): highlights Mac OS 9 8-bit QuickDraw CLUT palette switching, QuickTime 2.0 Cinepak, and SheepStation's missing Red Book CD-DA audio support (`BINCUE` is unset and `SysCDPlay` returns `false` on macOS).

### RC2 feature scan (2026-12-18)

The [updated emulator roundup](https://www.allaboutken.com/posts/20261211-digesting-sheeprazor-mac-os-9-emulation/)
and [PowerPC development experiments](https://www.allaboutken.com/posts/20261215-compiling-powerpc-apps-mac-os-9-retro68/)
led to these comparisons against SheepStation [RC2](https://github.com/khawkins98/SheepStation/tree/v1.0.0-rc.2).
The following tests used private copies of the installed `macos922-import-source.dsk`,
Mac OS 9.2.2, v02.28, 256 MiB and guest-controlled VM on the RC2 baseline `b641d31e`.
The guest probes and display patch are separate experiments. No third-party emulator code
was imported. Use these projects as behavioral references only.

**Integer scaling can hide the Finder menu bar.** The [SDL3 presentation path](../SheepShaver/src/SDL/video_sdl3.cpp)
reproduced the software probe’s clipping on Metal with the RC2 engine and a UI-test launcher.
With Standard Display fixed at 1152 × 900 and integer scaling enabled, a 320 × 240 point
Retina window gave 640 × 480 output pixels. The image began at (−256, −210). The guest still
reported a 20-pixel menu bar. The fallback to letterboxing whenever either output
dimension was smaller than the guest kept the full desktop visible at (13, 0), 614 × 480.
Four boots passed six geometry checks each, including a return to 2× at 2304 × 1800.
Guest-coordinate input opened File at small and large sizes. A separate SDL3 Metal fixture
for [#141](https://github.com/khawkins98/SheepStation/pull/141) mapped all 30 synthetic
AppKit move, press and release sequences within two guest pixels across six window sizes.
The fix landed on main after RC2 in [`62dd1b5c`](https://github.com/khawkins98/SheepStation/commit/62dd1b5c).
Physical clicks through the full app and moving between displays still need testing.

**Which build did Finder launch?** Mathieu Tozer’s [Beige Link protocol](https://github.com/mathieutozer/classic-sdk/blob/96da8abfb813b0a7795904da242f70b2dea5b753/Link/PROTOCOL.md)
checks data and resource forks separately. Four synthetic host copies through
[staging](../SheepStation/core/src/volumes.rs) and `ditto` preserved both forks and FinderInfo.
For the live test, two Retro68 builds of a PowerPC test app had identical 48,657-byte data
forks (CRC32 `f09f0a71`) and different 457-byte resource forks (`24636d0f`, `3b2e0238`).
Launch from the shared Unix volume, quit, replace at the same path and reopen. The running
app read `STR ` 128 and displayed P041 then P042. This verifies build identity on that path.

A follow-up Retro68 driver waited for the shared folder to mount before opening the app.
Finder could appear before the folder was available. Across two boots, all four launches
returned to Finder and the guest CRC32 of each complete fork matched the host MacBinary.
For example, TEST0001 and TEST0002 shared data CRC32 `2fc61453` but the resource CRC32
changed from `a2e20803` to `bdaf6734`. The driver assumes an English Finder desktop and a
trusted sample. A Work Disk round trip and release app integration remain open.

The existing Retro68 [LaunchAPPL](https://github.com/autc04/Retro68/tree/195f854709fe44307f64953c79a9d30bebcdc0ac/LaunchAPPL)
server already supports quick rebuilds over a shared folder on a development Mac.
We tested two isolated copies of installed Mac OS 9.2.2 with ROM v02.28, 256 MiB,
guest-controlled VM and networking off on the same source tree as `62dd1b5c`.
In the first boot, two PowerPC probes returned their own unique tokens. In the second,
replacing only the resources changed the running app’s marker from EXIST001 to EXIST002.
The 48,351-byte data fork kept CRC32 `2fc61453`. The two 461-byte resource forks
returned `65d70189` and `7a9a6ebe`. After each shutdown, both fork hashes (SHA-256)
matched the final build on that disk. Reuse this workflow for development.
The [Guest Tools build](../SheepStation/DEVELOPMENT.md#add-a-guest-tools-component)
has separate [packaging targets](../SheepShaver/mk/host-tools.mk).

**Measure pointer timing inside the guest.** [Pit’s Illustrator 8 experiment](https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/)
and [AppleBridge](https://github.com/LoetLuemmel/AppleBridge/tree/f3d0840c59e5186d6d51b5ecd2a03ac7bd3f9985)
suggested testing short holds. The app subtracted mouse-down from mouse-up event ticks.
[RpcConsole](../SheepShaver/e2e/sse2e/console_frame.py) used 350 ms settling time and
`hold` of 3/60, 12/60 and 20/60 seconds. Each cell below gives one trial per setting in order.

| Guest configuration | Stationary click at (240, 130) | Drag from (160, 130) to (260, 130) |
|---|---|---|
| Before installing Direct Pointer | 4, 12, 20 ticks | 30, 36, 51 ticks |
| After Guest Tools 12 Setup Pointer and reboot | 3, 11, 18 ticks | 19, 36, 53 ticks |

All twelve trials released at the requested endpoint. The drag helper holds twice and
sleeps between moves. Compare observed durations before changing the driver. This small
sample neither measures the poll rate nor reproduces Illustrator.

**LaserWriter 8 printed to PDF on a private network.** [Granny Smith’s LaserWriter workflow](https://github.com/pappadf/granny-smith/blob/e1570d4804613fc8acea85ff3747095f884cdd5c/docs/reference/protocols/laserwriter-session.md)
separates name lookup from print sessions. Ordinary RC2 startup already emitted seven DDP
type 2 frames on slirp without opening Chooser. Require an actual `=:LaserWriter@*` query.
Two standalone VDE trials showed address probes but no printer query. A UI-test launcher
with native NVRAM and compatible AppleTalk startup produced the query on an isolated VDE
switch without an uplink. The configuration differences prevent attributing this to NVRAM.

With replies paused, LaserWriter 8 showed an empty list. Enabling an experimental external
NBP responder produced exactly one **SheepStation PDF** entry. AppleShare showed none.
Returning to LaserWriter 8 showed one again.

In Chooser, select **SheepStation PDF**, then **Create** and **Generic**. With the external
prototype running, SimpleText sent two jobs over AppleTalk’s Printer Access Protocol (PAP).
Ghostscript converted each PostScript stream into one PDF. The first (121,892 bytes of
PostScript) produced one Letter page with both expected lines. The second (128,456 bytes)
produced two Letter pages. Extracted text contained lines 001 through 080 exactly once in
order, with the page break after 042.

This test used one client and trusted input. Before integrating with the existing
[LPR printer](../SheepStation/README.md#guest-tools), isolate PostScript conversion from
the host and test cancellation and retries. Default NAT discovery remains unverified.

**Display and compatibility comparisons**

- **Two kinds of Retina support.** Lee JunHaeng’s [macos9.sh QEMU patch](https://github.com/rainygirl/macos9-sh/blob/c732134d61a24c36d708084fcbed2af9b8e515db/patches/qemu-11.1.3-macos9.patch)
  puts a 2× image into the notch row. RC2 has [SDL3 integer scaling](../SheepShaver/src/SDL/video_sdl3.cpp).
  Test menu visibility and pointer alignment at both top corners, across displays and after
  leaving fullscreen. Keep the menu accessible even when it runs under the camera housing.
  [MacPhoenix’s Executor](https://github.com/sirmick/mac-phoenix/blob/77de42c2e93a703845e2dcc784f4d252ec45c722/docs/executor/HiDPI.md)
  instead owns QuickDraw and can redraw text at higher resolution. A framebuffer filter
  cannot provide that result for Apple’s ROM.
- **Game compatibility.** Carl Björkman’s PocketShaver adds [xBR](https://github.com/carbjo/PocketShaver/commit/e65777fc8e)
  and a [CD speed control](https://github.com/carbjo/PocketShaver/commit/ffed6682fb).
  Compare xBR with Sharp on sprites and small type. For a title with a repeatable disc timing
  problem, compare default reads with [opt-in ATAPI pacing](../SheepShaver/src/include/dev_atapi.h)
  before proposing a user setting. CD playback and DMA read pacing are distinct.
- **Comparison targets.** [BeigeBox](https://github.com/AgentiLoop/BeigeBox/tree/9689fe3d10f32f685614451837fbaad376f17b44)
  shows MacSurf on 9.2.1. [SheepRazor PR 7](https://github.com/ibraud/SheepRazor/pull/7)
  reports Finder on 9.2.2 using a host pseudo-kernel (open at `1aff9884d0`).
  Record OS version and boot architecture alongside any comparison. Neither result validates
  SheepStation’s native NanoKernel path.

### Upstream changes since the scan (2026-12-18)

This targeted check used SheepStation [`62dd1b5c`](https://github.com/khawkins98/SheepStation/commit/62dd1b5c)
and the December 13 pins above, plus the later RC2 references where available.
For the next comparison, use the newer tips below wherever they supersede a dated row.
We inspected public source and metadata without running external code.

**Forks.** The five networks in the [refresh procedure](#refresh-procedure) returned 329
direct fork entries. Branch listings for the three lineage repositories and 28 lateral
repositories showed four advances on tracked branches. The [follow-up audit](#branch-and-pull-request-audit-2026-12-18)
expanded this to forks of forks and resolved the initial `cat7/classicvirtio` REST 404.

| Branch and comparison | Finding | SheepStation decision |
|---|---|---|
| [kanjitalk755/macemu master](https://github.com/kanjitalk755/macemu/compare/78c5a920df...734d56f7a9) | [#341](https://github.com/kanjitalk755/macemu/pull/341) merged ekoeppen’s Unix serial cancellation fix. | [Serial workers](../SheepShaver/src/Unix/serial_unix.cpp) already poll cancellation pipes. Check blocked reads and writes on close if a hang recurs. |
| [asvitkine/macemu master](https://github.com/asvitkine/macemu/compare/e3a4cd706c...fa159d5610) | 18 commits including launcher, sandbox, ExtFS and cache work. | [ExtFS](../SheepShaver/src/Unix/extfs_unix.cpp) already guards unchanged dates across daylight saving transitions. Evaluate print conversion isolation separately from emulator sandboxing. |
| [cat7/macemu-cat7 usb-passthrough](https://github.com/cat7/macemu-cat7/compare/66e7f4867f...6d6924169d) | A cache invalidation could miss overlapping blocks or wrap over 128 KiB. | Our [block cache](../SheepShaver/src/kpx_cpu/src/cpu/block-cache.hpp) already checks earlier starts and scans active blocks for large ranges. |
| [PocketShaver os-x](https://github.com/carbjo/PocketShaver/compare/de70894727...7fed435f90) | [Startup Disk persistence](https://github.com/carbjo/PocketShaver/commit/617dea8aec) and [OpenGL lighting](https://github.com/carbjo/PocketShaver/commit/7fed435f90) changed on this branch only. | Compare restart and cold boot after choosing the second of two private bootable volumes. The G5 firmware and lighting changes have different hardware assumptions. |

Of three new kanjitalk755 forks since December 10, ekoeppen’s change landed above and
taquitos’ `bpi-cm4` changes concern BasiliskII. The third, spc6486, has
[Linux AArch64 regression tests](https://github.com/spc6486/macemu/tree/769ecb34193bcb54b6381529a05d33e07894c0db/SheepShaver/tests/bookmac)
on `bookmac` and `stability-755` at `769ecb3419`. Its default branch alone hides this work.

**Emulators.** Across 70 branch heads, the six default tips still match their individual
pins. Granny Smith `e1570d4804`, BeigeBox `9689fe3d10`, classic-sdk `96da8abfb8`,
PocketShaver `3f0543e649`, DingusPPC `82aa59be4a` and SheepRazor `5dfe32ade4` are the
comparison points. [SheepRazor #7](https://github.com/ibraud/SheepRazor/pull/7) remains
open at `1aff9884d0`. BeigeBox’s existing snapshot includes a [9.2.1 timing fix](https://github.com/AgentiLoop/BeigeBox/commit/2e5d14e1c7b6c2fe462bafbf2819b1448179e7f4).
If a boot stalls reproducibly, compare guest ticks against device service intervals before
changing JIT scheduling. A 9.2.2 preset alone tells us nothing about boot completion.

**Related projects.** [AppleBridge #431](https://github.com/LoetLuemmel/AppleBridge/pull/431)
and [#432](https://github.com/LoetLuemmel/AppleBridge/pull/432) added a wired Ethernet tunnel
and daemon after our pointer scan (`f3d0840c59` to `55d2409022`). Their Chooser result used
a custom PocketShaver build and privileged LAN access. Keep printer trials isolated.
[ShapeShiftShaver](https://github.com/alollini/ShapeShiftShaver/commit/230fbe6871) splits
large relative moves, as [our ADB code](../SheepShaver/src/adb.cpp) already does. Its
[capture restoration](https://github.com/alollini/ShapeShiftShaver/commit/f0433fe6cf)
suggests testing a captured drag across a fullscreen toggle and focus loss.

Default tips that advanced in the 17-project [Mac OS 9 registry](#mac-os-9-renaissance--ecosystem-reference-registry)
were ShapeShiftShaver `120c11eb52`, Zac-OS-9 `af5ce9c748`, okapia `43d620807a`,
systemless `ad8997f442`, RetroBoot `a25b6a2ba0`, ClassicMac `8572400b66`,
classic-media-center `7af7a55ee2` and h264-classic `9a6ca9e416`. This was a tip comparison
with selected changes reviewed. The December 13 rows preserve the earlier evidence.

### Branch and pull request audit (2026-12-18)

**Scope.** We followed GitHub’s visible fork relationships from the five lineage and fork
roots above and the six comparison projects, deduplicating overlapping networks. The deepest
chain had four fork edges. We compared each descendant branch with its own default and
with its immediate parent’s default, including dormant branches. The 451 descendants comprise
386 under cebix, 64 under DingusPPC and one under SheepStation. SheepStation itself was the
comparison baseline, excluded from the upstream totals.

| Inventory | Result |
|---|---|
| 451 descendants plus 25 additional repositories | 1,992 branch names at 1,123 distinct commits across 476 repositories |
| Open PRs | 57, including 17 drafts |
| Closed without a GitHub merge | 182, including 14 marked draft |
| Separate contributor search | Screened the names and descriptions of 449 non-fork projects owned by 15 contributors |

The 25 additional repositories were the eight watchlist and comparison projects outside
those networks (cebix, cat7’s two projects and the five comparison projects other than
PocketShaver) plus 17 adjacent projects. The latter were emaculation/macemu, Code Beige,
AppleBridge, mac-phoenix, Ptolemy, ShapeShiftShaver, macos9-sh, Zac-OS-9, OpenPowerMac,
okapia, Blue, Livadix, rustyppc, ClassicMac, RetroBoot, powerpc-test and Infinite Mac.

These are metadata counts. We inspected selected patches, tests and discussions. Seven heads
in the six comparison projects had unrelated history, covering screenshots and benchmarks.
The watchlist and lineage PR pass recovered changed-file records for nine PRs even though
GitHub returned no head repository. GraphQL also resolved `cat7/classicvirtio` with zero
visible open or closed-unmerged PRs.

**Check the destination of a merge.** In a closer look at 32 macemu repositories, 129 of
180 nondefault branches had commits absent from their own default and all available parent
branches. For 34 of those 129, a PR with the same head had a merge result reachable from a
surveyed default. Treat the remaining branches as leads until the actual code is compared.

- [asvitkine #6](https://github.com/asvitkine/macemu/pull/6) merged into
  `fix/ether-unix-error-paths`. Its source `fd79f959de` and result `b2c6b74164` share tree
  `c7fb5ab4bc`. The hybrid AppleTalk setting is absent from `master` at `fa159d5610`.
  [#25](https://github.com/asvitkine/macemu/pull/25) landed the SDL2 compositor and RAVE
  subset. The broader [#15](https://github.com/asvitkine/macemu/pull/15) remains a draft.
- Conversely, [DingusPPC #215](https://github.com/dingusdev/dingusppc/pull/215#issuecomment-5310792937)
  closed without a merge, but the maintainer confirmed taking the last two commits.

**A filename boundary we could reproduce.** `seishun`’s closed
[macemu #1](https://github.com/mihaip/macemu/pull/1) and [Infinite Mac #179](https://github.com/mihaip/infinite-mac/pull/179#issuecomment-2780231443)
led to a [Script Manager solution](https://github.com/mihaip/macemu/commit/b7b5cb4a102c3cd9054f2667a6e4e71194a569d3).
Before considering automatic encoding selection, we tested SheepStation’s own
[macOS conversion](../SheepShaver/src/MacOSX/extfs_macosx.cpp) and [guest naming](../SheepShaver/src/extfs.cpp)
functions extracted from `62dd1b5c` in a host C++ fixture. With empty sibling indexes and
`name_encoding` simulated as MacJapanese, thirteen copies of 日 followed by `.txt` decoded
at 30 bytes. Fourteen copies produced a 32-byte candidate. Keeping 21 stem bytes before
the six-byte hash tag and extension split a character, leaving byte `0x93` before `#`.
Core Foundation could not decode the 31-byte result. ASCII controls of 30–36 bytes decoded
under MacRoman. Separately, ア (`8341`) and ヂ (`8361`) folded to the same lookup key.
A temporary extension of the [ExtFS harness](../SheepShaver/tools/tests/test_extfs_security.py)
used the macOS backend and two real temporary files. With MacJapanese selected, looking up
ア then ヂ through `find_fsitem_guest` returned the item for ア twice. Reversing the order
returned ヂ twice. The cached key matched before the second host lookup. After indexing
both files, the second file’s generated alias resolved correctly. MacRoman controls
(`Alpha` and `Beta`) resolved separately in either order. The test read catalog entries.
It did not exercise a live Japanese Finder or demonstrate data loss.

**What changes the next experiments**

- **Build and run.** The path `cebix → zydeco → mathieutozer` exposed
  [two commits beyond ios](https://github.com/mathieutozer/macemu/compare/3fed161f08...4642f2f51f)
  on `chicago-shared-screen`. [Code Beige](https://github.com/mathieutozer/codebeige/blob/8b138276e2a14fe9ac8a7d652f5912532729da0e/Package/BeigeKit/Sources/BeigeKit/DeviceManager/EmulatorProcess.swift)
  can start a hidden BasiliskII instance with a shared screen. For PowerPC the existing
  LaunchAPPL server handled repeated builds in a running guest, as measured above.
- **Exchange Disk.** pappadf’s [resource-only file report](https://github.com/pappadf/granny-smith/issues/416)
  and [draft #511](https://github.com/pappadf/granny-smith/pull/511) suggested a test.
  At `62dd1b5c`, [import](../SheepStation/core/src/vm.rs) counted both forks for capacity
  but hashed only ordinary data on read-back. Two empty data forks with eight-byte resources
  (`CODE1234` and `CODE5678`) had identical ordinary SHA-256 values and distinct resource hashes.
  No production corruption was observed.
- **Printing.** [Granny Smith draft #387](https://github.com/pappadf/granny-smith/blob/b1881486dd/docs/internals/core/network/appletalk_router.md)
  separates host service visibility from routing. Borrow the test idea alongside #6 above.
  Require the guest to keep IP connectivity. A second isolated peer should neither discover
  the printer nor submit a job unless sharing is enabled.
- **Input and sound.** [asvitkine #43](https://github.com/asvitkine/macemu/pull/43) changes
  BasiliskII’s input and display ordering. Measure time to the first visibly changed frame
  separately from guest event duration. For [Speakable Items](https://github.com/billcavalieri/macemu/commit/45ba6fdc06f6eb285ecf355f472ebc82d1d17bdc),
  the [current probe](../SheepShaver/tools/guest-testbench/soundin_probe.c) exercises a
  synchronous caller buffer. Trace the guest driver with synthetic audio and asynchronous
  interrupt-only recording. Require repeated nonempty callbacks until stop and none after close.
- **Graphics and PCI.** [RandoOnSteam #3](https://github.com/RandoOnSteam/PocketShaver/pull/3)
  suggests checking the cursor and first repaint after Escape in Myth II at two resolutions.
  Record whether RAVE or software rendering ran. [jarz’s draft PCI tests](https://github.com/jarz/dingusppc/blob/a9a39e26ab/tests/test_pci_cfg.cpp)
  suggest crossing a configuration register with a word at byte 3 or a dword at byte 1.
  [UniNorth](../SheepShaver/src/machine/dev_pci_config.cpp) rejects those accesses. Compare
  against the matching QEMU machine and verify writes leave both neighboring words intact.

**Follow-up fixes** (both merged, and included in RC3)

- [#142](https://github.com/khawkins98/SheepStation/pull/142) keeps explicitly selected
  MacJapanese names distinct during lookup and avoids splitting characters in shortened
  names on macOS. The host fixtures cover both lookup orders and the 31-byte boundary.
- [#143](https://github.com/khawkins98/SheepStation/pull/143) verifies both forks and Finder
  type and creator before publishing a managed Exchange Disk import. On a synthetic disk,
  the old check accepted a one-byte resource change. The new check rejected it and preserved
  the previous disk. An intact resource-only file survived import and export.

### Fork and compatibility review (2026-12-26)

[Review and decisions](dev/EMULATOR-RESEARCH-2026-12-26.md) · [Default tips and review depth](dev/emulator-inventory-2026-12-26.tsv)

The nine-root scan added apikun/macemu. SheepStation already checks the relevant ExtFS
component lengths. The review also traced the hot-insert and dynamic refresh proposals
to their successor PRs and identified Hosted OpenGL frame checks and callback fixtures.
The [33 additions](dev/EMULATOR-RESEARCH-2026-12-26.md#repository-list-for-the-next-sweep)
include independent projects and source dependencies. No changes were imported.

### Ecosystem inventory (2026-12-25)

At SheepStation `3665ef0c2`, we followed visible GitHub forks recursively from the five
[standard roots](#refresh-procedure) plus `dingusdev/dingusppc`, `dadanobel/ptolemy`,
`ibraud/SheepRazor` and `cat7/macemu-cat7`.
We counted each repository once and excluded SheepStation itself. The December 18 audit
included a different set of comparison projects, so the difference in totals cannot tell us
how much the ecosystem grew.

| GitHub metadata | Count |
|---|---:|
| Repositories including eight of nine roots (SheepStation excluded) | 484 |
| Branch names across repositories | 1,745 |
| Distinct branch tip commits | 799 |
| Open PRs including 11 drafts | 46 |
| Closed without a GitHub merge, including 9 marked draft | 104 |

We checked collection totals and inspected selected changes and discussions. This inventory
does not refresh every licence, compare every branch or establish defects in SheepStation.
The December 13 registry dates still describe the earlier source reviews.

- **Direct lineage.** cebix and rcarmo defaults still matched the December 13 pins.
  [kanjitalk755 advanced](https://github.com/kanjitalk755/macemu/compare/78c5a920df...f86d477a7610291a1f6ecbb24faa581f32e9c4f5)
  through Unix serial, Linux networking and UAE CPU changes. Its two open PRs
  [#349](https://github.com/kanjitalk755/macemu/pull/349) and
  [#350](https://github.com/kanjitalk755/macemu/pull/350) target x86-64.
- **Branches outside the saved list.** In LoetLuemmel/macemu, each of two heads was one
  commit ahead of `pocketshaver/master`, itself at PocketShaver's `3f0543e649`.
  [PR #4](https://github.com/LoetLuemmel/macemu/pull/4) from
  [`pocketshaver/fpu-fpscr`](https://github.com/LoetLuemmel/macemu/commit/d44141a4ba89fb0268f5763c71879cf8f46e69f3)
  targets that branch and reports G4 floating-point rounding results. Compare directed
  rounding and FPSCR flags with local hardware vectors. The separate [`pocketshaver/ether-reset` branch](https://github.com/LoetLuemmel/macemu/commit/6674442ee9fef49cc7fdf302351f540303c56128)
  suggests testing inbound traffic across Special → Restart. SheepStation already resets
  host transport in `machine_restart.cpp`. Check guest callbacks across restart before
  proposing any change.
- **Replacement PRs.** The closing comments on asvitkine/macemu
  [#61](https://github.com/asvitkine/macemu/pull/61) and
  [#64](https://github.com/asvitkine/macemu/pull/64) point to
  [#66](https://github.com/asvitkine/macemu/pull/66). Its combined JIT work reached
  [master](https://github.com/asvitkine/macemu/compare/0939d7a3c07f...662c64470716).
  Count this as one implementation to study.
- **Retired ref.** SheepRazor's `newworld` branch was absent after
  [#7 merged into main](https://github.com/ibraud/SheepRazor/pull/7) on December 22.
  Follow [main at bf28810709](https://github.com/ibraud/SheepRazor/tree/bf28810709dd9e82bd9f2af9c9bc0f727dd8a72f)
  for boot comparisons. The OpenGL donor pin remains unchanged.
- **Outside the totals.** Sampling the five non-fork searches in step 3 also surfaced
  [Ouro Tools](https://github.com/metalsnake-classic-mac-ports/ouro-tools) for shared emulator
  setup and [Emulator Manager](https://github.com/spc6486/emulator-manager) for touchscreen
  launch and display recovery. These are host integration references.

### Future investigations

These are proposed experiments in priority order. The [RC2 results](#rc2-feature-scan-2026-12-18)
describe what already worked. Keep third-party implementations as behavioral references.

| Priority | Investigation and evidence | Next experiment and pass condition |
|---|---|---|
| High | **Virtual LaserWriter.** [Granny Smith](https://github.com/pappadf/granny-smith/blob/e1570d4804613fc8acea85ff3747095f884cdd5c/docs/reference/protocols/laserwriter-session.md) separates discovery from delivery. Two private VDE jobs printed. | On default NAT, check whether a local endpoint sees the Chooser query. Require one printer entry. With conversion isolated, cancel one job and retry another. Expect no cancelled output and one complete PDF. Check isolation with a second peer. |
| Medium | **Sound input.** [Interrupt-only recording](#branch-and-pull-request-audit-2026-12-18) goes beyond the existing synchronous probe. | Compare both modes with the same synthetic source. Count callbacks during recording and after closing. |
| Medium | **Game compatibility.** [PocketShaver](https://github.com/carbjo/PocketShaver) exposes xBR and CD speed controls. | Compare Sharp and xBR on the same sprite edges and small text. Separately, reproduce a disc stall at default speed before testing ATAPI pacing. Require repeatable improvement with unchanged read data. |
| Medium | **ATI fidelity.** [DingusPPC](https://github.com/dingusdev/dingusppc/commit/1e4014739c4c5f1083ab38bf2c9d154f348609e8) offers fill operations to study. | Select a fill observed in a SheepStation guest trace. Replay a synthetic clipped rectangle at the same pitch and depth. Compare pixels against a software reference and verify untouched borders. |
| Lower | **Localized filenames.** The [host fixture](#branch-and-pull-request-audit-2026-12-18) reproduced a split character and a wrong sibling lookup before directory enumeration. | With a Japanese guest, list, rename and reopen both boundary names and the two colliding siblings. Require valid distinct names within 31 bytes and unchanged contents. Repeat with MacRoman controls. |
| Lower | **Work Disk build identity.** The existing shared-folder workflow passed. | Deploy two builds to the same Work Disk path through the app. Launch each from Finder and verify both fork checksums and the new resource marker after replacement. |
| Lower | **Timer reset.** [spc6486](https://github.com/spc6486/macemu/blob/769ecb34193bcb54b6381529a05d33e07894c0db/SheepShaver/tests/bookmac/timer_regression.cpp) exercises postponed deadlines. A temporary [Mach timer fixture](../SheepShaver/tools/tests/test_mach_timer.py) at `62dd1b5c` passed 20 paced-clock cycles. | Retain as a regression case. Postpone 5 ms to 30 ms, reset at 6 ms and clear simulated guest memory. Arm a new 50 ms timer. Manual interrupt delivery produced zero stale callbacks and one fresh callback per cycle. |
| Lower | **Boot architecture.** [BeigeBox](https://github.com/AgentiLoop/BeigeBox/tree/9689fe3d10f32f685614451837fbaad376f17b44) and [SheepRazor #7](https://github.com/ibraud/SheepRazor/pull/7) report different guest and kernel paths. | Compare startup milestones only for matched OS and ROM pairs. Record kernel path, Finder interaction and clean shutdown. Mark unmatched cases incomparable. |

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

For a single feature, use [Finding forks and prior work](FORK-ECOSYSTEM.md#finding-forks-and-prior-work).
For an **ecosystem review**, cover the whole known set, even when only a few projects
produce ideas. Start with the [latest repository list](dev/EMULATOR-RESEARCH-2026-12-26.md#repository-list-for-the-next-sweep).
This extracts the starting names from the dated reports, survey, ledger and credits.

```bash
{
  grep -hE '^[[:alnum:]_.-]+/[[:alnum:]_.-]+$' docs/dev/EMULATOR-RESEARCH-*.md
  grep -hEo 'https://github.com/[[:alnum:]_.-]+/[[:alnum:]_.-]+' \
    CREDITS.md docs/{FORK-ECOSYSTEM,UPSTREAM-LINEAGE-SYNC}.md docs/dev/EMULATOR-RESEARCH-*.md |
    cut -d/ -f4,5
} | grep -Eiv '^khawkins98/(NewSheep|SheepStation)$' | LC_ALL=C sort -fu
```

- **Expand the list.** Repeat the [nine-root inventory](#ecosystem-inventory-2026-12-25),
  including SheepStation as a discovery root. Add new independent projects, plain-text
  names, PR head repositories and contributors’ related work. Check non-GitHub sources
  separately, including QEMU Patchwork. Resolve redirects before counting. For each
  cited PR, compare GitHub’s `headRepository.nameWithOwner` with the final list, even
  when the commit link points at the target. Flag deleted forks and refresh PR states
  before publishing.
- **Screen every entry.** Use the last check for that project. Page branch and PR lists,
  include drafts, and follow closed work to replacements. Keep older active topics in
  view even when the default branch is quiet. Start deeper reading with the previous
  follow-ups and projects touching current SheepStation work.
- **Account for every name.** Keep one dated report with source links, exact revisions,
  authors, licensing evidence and a local comparison for each lead. Group the names by
  outcome as in the [coverage record](dev/EMULATOR-RESEARCH-2026-12-26.md#coverage-record).
  Distinguish no relevant change after review from metadata only, pending and inaccessible.
  Reconcile the list against the previous one, explain omissions and update the latest
  report links here, in the survey and in the docs index. Keep credits for adopted work
  separate from the research list.

| Projects by topic | Question to guide the review |
|---|---|
| QEMU mac99, OpenBIOS, DingusPPC, OpenPowerMac, PearPC | Which device, firmware or CPU behavior can we independently reproduce? |
| SheepRazor, Ptolemy, Ptolemy-Ports, PocketShaver, BeigeBox, mac-phoenix | Which boot, graphics or integration paths work on a comparable guest? |
| Snow, Granny Smith, Infinite Mac, AppleBridge, AfterTalk, PocketBasilisk, UTM, VirtualBuddy | Which peripheral, file exchange, input or lifecycle tests transfer? |
| Dolphin, Darling’s PPC core, Centris, POM68K, Cemu, RPCS3, Xenia, MAME, FEX, Box64 | Which compiler or test techniques fit a current engine question? |

The [December tracker](https://github.com/khawkins98/SheepStation/issues/78) illustrates the
wider search. When reporting coverage, distinguish projects sampled from networks followed
recursively and flag anything inaccessible.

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
   because new forks are the main discovery channel. Follow child lists until exhausted,
   deduplicate overlapping roots and check page totals. Include dormant branches. Compare each
   tip with its own default and its actual parent’s default, then exclude shared parent topics. In December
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
5. Page through open, draft and closed-unmerged PRs. Record head SHA, target branch, state
   and draft flag. Fetch the PR file list even for deleted forks. Follow review discussions
   and check whether replacement patches landed. For merged PRs, check where the merge result
   is reachable and compare final trees before counting a feature twice. Inspect related
   non-fork projects by active contributors. Report metadata totals separately from patch review.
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
