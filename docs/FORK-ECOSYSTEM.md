# macemu Fork Ecosystem Survey

> Looking for who to thank? See [`CREDITS.md`](../CREDITS.md). This page is a survey of related projects.

## Finding forks and prior work

**Doing an ecosystem review?** Start with the [last coverage record](dev/EMULATOR-RESEARCH-2026-12-25.md#coverage-record)
and follow the [full review procedure](UPSTREAM-LINEAGE-SYNC.md#refresh-procedure).
The repository list includes quiet forks, unresolved names and projects still awaiting
a closer look. For a single feature, use the shortcuts below.

- **Have we looked at it?** Search this survey and the [ledger](UPSTREAM-LINEAGE-SYNC.md)
  by owner, project name or feature. Try `git grep -in -e LoetLuemmel -e FPSCR -- docs/FORK-ECOSYSTEM.md docs/UPSTREAM-LINEAGE-SYNC.md docs/dev/EMULATOR-RESEARCH-*.md CREDITS.md`.
  Check the newest dated finding for the branch or commit you found. A watchlist entry
  can predate a new branch. The [public tracker](https://github.com/khawkins98/SheepStation/issues/78)
  shows how earlier leads were evaluated. Older NewSheep links require private archive access.
- **Looking for a fork?** Start with the [fork watchlist](UPSTREAM-LINEAGE-SYNC.md#lateral-macemu-fork-watchlist)
  or browse [macemu forks](https://github.com/kanjitalk755/macemu/forks). Follow forks of
  forks, then check **Branches** and **Pull requests**. Include drafts and closed PRs.
  A closing comment may point to a replacement in another repository.
- **Looking for an independent variant?** Check the [related projects](UPSTREAM-LINEAGE-SYNC.md#related-project-registry),
  then search GitHub for [SheepShaver in READMEs](https://github.com/search?q=SheepShaver+in%3Areadme+fork%3Afalse&type=repositories)
  or [PowerPC Mac emulators](https://github.com/search?q=powerpc+mac+emulator&type=repositories).
  Check contributors’ other repositories too. Projects like SheepRazor have their own history.

## Previous surveys

The June 9, 2026 survey was refreshed on August 11, December 10 and
[December 13](UPSTREAM-LINEAGE-SYNC.md#2026-12-13-delta--mac-os-9-renaissance-refresh).
See [Survey method and refresh](#survey-method--refresh) for coverage and search examples.

For the [RC2 feature scan](UPSTREAM-LINEAGE-SYNC.md#rc2-feature-scan-2026-12-18), see the
results for guest builds, pointer timing, Chooser printing and Retina displays.
The [December 18 upstream check](UPSTREAM-LINEAGE-SYNC.md#upstream-changes-since-the-scan-2026-12-18)
updates selected branch tips. The [recursive branch audit](UPSTREAM-LINEAGE-SYNC.md#branch-and-pull-request-audit-2026-12-18)
covers older branches, draft PRs and closed work. [Future investigations](UPSTREAM-LINEAGE-SYNC.md#future-investigations)
lists priorities and pass conditions. The [December 25 inventory](UPSTREAM-LINEAGE-SYNC.md#ecosystem-inventory-2026-12-25)
records the newer branch and PR counts and selected leads.

**Baseline:** “N commits ahead” is against `kanjitalk755/macemu` `master` at 2026-06-06 unless noted.
**Related docs:**
- [`UPSTREAM-LINEAGE-SYNC.md`](UPSTREAM-LINEAGE-SYNC.md) is the live source for vertical lineage,
  fork watch status, exact tips, and in-tree work. This document retains June survey evidence and
  the low-yield catalogue.
- [`planning/sheepshaver-research/EMULATOR-RESEARCH-LEADS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/sheepshaver-research/EMULATOR-RESEARCH-LEADS.md)
  — non-macemu PPC JITs (Dolphin et al.); the natural neighbor for JIT-architecture leads.
- [`planning/sheepshaver-research/research/IMPLEMENTATION-BACKLOG.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/sheepshaver-research/research/IMPLEMENTATION-BACKLOG.md)
  — where *code* tasks surfaced here get tracked (a fork survey is not a code tracker).

---

## Survey outcome snapshot

This preserves survey outcomes without becoming a second live queue. Current status, gates, and
tips are in [`UPSTREAM-LINEAGE-SYNC.md`](UPSTREAM-LINEAGE-SYNC.md).

| Outcome | Source | Status |
|---|---|---|
| FPSCR/CR1 semantic family | [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit) | ✅ [#889](https://github.com/khawkins98/NewSheep/issues/889) via [#896](https://github.com/khawkins98/NewSheep/issues/896)/[#897](https://github.com/khawkins98/NewSheep/issues/897); whole harness plus bounded exact-QEMU assertions pass. |
| Host-accelerated graphics study | PocketShaver/Cronocide | ✅ [#888](https://github.com/khawkins98/NewSheep/issues/888) closed 2026-08-14 (authentic Rage128 PM4 to Metal route; see `CHANGELOG.md`). December 2026: kanjitalk755 PR #332 closed unmerged on 2026-12-11. The HLE line continues in draft `asvitkine/macemu#15`, and a RAVE subset merged in `asvitkine/macemu#25`. SheepStation does not adopt it. |
| Small red-first pickups, beginning with input edges | Snow and other audited sources | ✅ [#890](https://github.com/khawkins98/NewSheep/issues/890) closed (all six checklist items). |
| VDE reconnect lifecycle | VirtualBuddy design reference; local libvdeplug contract | ✅ [#891](https://github.com/khawkins98/NewSheep/issues/891) closed after [#898](https://github.com/khawkins98/NewSheep/issues/898) proved host transport; whether guest-authored traffic recovery was separately measured is unverified (see the ledger). |
| `spcflags` memory-ordering audit | Cronocide cross-check | ✅ [#717](https://github.com/khawkins98/NewSheep/issues/717) for `spcflags`. Its premise that `InterruptFlags` was locked was false on arm64 until [#51](https://github.com/khawkins98/SheepStation/pull/51) made the atomics real (2026-12-11), and [#87](https://github.com/khawkins98/SheepStation/pull/87) added the CAS-retry counter telemetry and re-derived the relaxed-reader proof (2026-12-12; see the #717 entry below). |
| Contiguous-allocation and bulk-memory content comparison | eyeonpower / AndrewNile | Watch; reopen only if a current local seam or failing gate appears. |

> **Already integrated:** baseline VDE and the SDL3 `UnlockTexture` blit removal; see
> [Integrated so far](#integrated-so-far). [#891](https://github.com/khawkins98/NewSheep/issues/891)'s guest-authored reconnect journey remains open.
> All four low-level items reached kanjitalk755. VDE and SDL3 are integrated; an older local
> mechanism provides contiguous-allocation capability; AndrewNile bulk memory is unconfirmed.

---

## Attribution policy

This policy governs copied or adapted fork code. A product may also inspire a UX or design idea
without creating a fork relationship; credit that in the feature's docs/UI. For example,
SheepStation's Software Library/“Insert Software” flow credits
[infinite-mac](https://github.com/mihaip/infinite-mac)'s “Outside World” ergonomics in the app and
`SheepStation/DEVELOPMENT.md`; no code was used. Its separate `mihaip/macemu` code lineage appears below.

When we integrate code from a fork, the commit message must include:
1. A plain-text credit line: `Source: user/repo branch-or-description`
2. The **full GitHub URL** to the originating commit or branch
3. If the change was also merged upstream into kanjitalk755/macemu, a second line:
   `Upstream merge: kanjitalk755/macemu@<sha>` with the full URL

Example (from `b3d61f1d`):
```
Source: robxnano/macemu keyboard-grab branch
  https://github.com/robxnano/macemu/tree/keyboard-grab
Upstream merge: kanjitalk755/macemu@e2a210ef
  https://github.com/kanjitalk755/macemu/commit/e2a210ef3d7e6bf8d78323570f8c3b3ba4f8c037
```

### Integrated so far

| Our commit | Source | Upstream |
|------------|--------|----------|
| [`7c6abd69`](https://github.com/khawkins98/NewSheep/commit/7c6abd69001279bb0db194db1e265fae744c26dc) — keyboard grab tracks mouse grab state | [robxnano keyboard-grab branch](https://github.com/robxnano/macemu/tree/keyboard-grab) | [kanjitalk755@e2a210ef](https://github.com/kanjitalk755/macemu/commit/e2a210ef3d7e6bf8d78323570f8c3b3ba4f8c037) |
| [`5ac6396c`](https://github.com/khawkins98/NewSheep/commit/5ac6396c11d70efaf5dc85ea4c16da9a95dc29e9) — VDE bridge networking exposed as UI option | [quentinmit VDE work](https://github.com/quentinmit/macemu/commit/06d8bc02631b14a023ca29b1bd85bb1c129755db) | [kanjitalk755@06d8bc02 (PR #298, merged 2026-04-19)](https://github.com/kanjitalk755/macemu/commit/06d8bc02631b14a023ca29b1bd85bb1c129755db) |
| [`396a7d36`](https://github.com/khawkins98/NewSheep/commit/396a7d36d363084439457e4189ffff39af2491dd) — SDL3 default backend + `UnlockTexture` blit-removal | [kanjitalk755's SDL3 fix, first seen in amcchord's fork](https://github.com/amcchord/macemu/commit/e596e21583e488d8997f71e3b8509eb51792977e) | [kanjitalk755@e596e215](https://github.com/kanjitalk755/macemu/commit/e596e21583e488d8997f71e3b8509eb51792977e) |

*For the December 2026 landings (`#48`, `#51`, `#52`, `#86`, `#87`, `#89`, `#91`, `#94`, `#99`, `#100`, `#101`, `#102`, `#103`, `#104`, `#105`, `#106`, `#107`, `#108`, `#109`, `#110`), exact credits, and the 2026-12-13 delta refresh, see [December 2026 findings](UPSTREAM-LINEAGE-SYNC.md#december-2026-findings) and [2026-12-13 Delta & Mac OS 9 Renaissance Refresh](UPSTREAM-LINEAGE-SYNC.md#2026-12-13-delta--mac-os-9-renaissance-refresh).*

---

## Fork lineage

```text
cebix/macemu
├─ kanjitalk755/macemu
│  ├─ rcarmo/macemu-jit
│  │  └─ khawkins98/sheepstation (internal codename NewSheep, formerly macemu-jit)  ← this repo
│  ├─ MatthiasWM/kanjitalk_macemu
│  ├─ AndrewNile/macemu
│  ├─ amcchord/macemu
│  ├─ eyeonpower/macemu
│  ├─ quentinmit/macemu
│  ├─ sirmick/macemu (= realhidden/macemu)
│  ├─ mihaip/macemu
│  ├─ vaccinemedia/macemu
│  ├─ Cronocide/macemu
│  ├─ siddhartha77/macemu
│  ├─ audiocontrol-org/macemu
│  ├─ mstevenson/macemu
│  ├─ asvitkine/macemu
│  ├─ e-z-g/macemu
│  ├─ DMJC/macemu
│  └─ many plain mirrors / catch-up forks
├─ tjpadula/macemu
│  └─ carbjo/PocketShaver
│     └─ RandoOnSteam/PocketShaver (continued desktop OpenGL line after carbjo PR 30 closed)
├─ zydeco/macemu
├─ jsdf/macemu
├─ DavidLudwig/macemu
├─ uyjulian/macemu
├─ ucosty/macemu
├─ seanmadawala/macemu
├─ kwhr0/macemu
└─ vasi/macemu
```

Most relevant work is in the **kanjitalk755** network. **cebix-direct** forks span older
macOS/iOS/browser experiments, Linux portability branches, and a few useful idea sources.

---

## How to read this

Priorities reflect relevance to macOS arm64, JIT, SDL3, networking, launcher/UI integration, and
portable work. The table is the quick answer; later sections give commit-level detail.

### Status legend

| Symbol | Meaning |
|--------|---------|
| ❓ | **Pending** — spotted, not yet investigated or decided |
| ✅ | **Integrated** — cherry-picked into this repo (see [Integrated so far](#integrated-so-far)) |
| ⬆ | **Upstreamed** — merged into `kanjitalk755/macemu` master; reach it via the vertical sync line ([UPSTREAM-LINEAGE-SYNC](UPSTREAM-LINEAGE-SYNC.md)), not a lateral cherry-pick |
| ❌ | **Rejected** — reviewed and decided not to integrate (reason noted inline) |

### At-a-glance: what each fork is trying to do

| Fork | Primary goal / theme | What it's really trying to do | Status |
|------|----------------------|-------------------------------|--------|
| [carbjo/PocketShaver](https://github.com/carbjo/PocketShaver) / `carbjo/PocketShaver#30` | iOS/Mac Catalyst SheepShaver + accelerated graphics | Metal NQD/RAVE/OpenGL/DSp HLE and dyngen ARM64 JIT (`master` `3f0543e649`, `jit-ios` `8f01b4f830`, new `os-x` `de70894727` PocketShaverX branch). `carbjo/PocketShaver#30` closed unmerged and continues in `RandoOnSteam/PocketShaver`; not a [#681](https://github.com/khawkins98/NewSheep/issues/681) Rage128 implementation. | 🟡 C6 / [#888](https://github.com/khawkins98/NewSheep/issues/888) |
| [asvitkine/macemu](https://github.com/asvitkine/macemu) | late-2026 upstream & SDL3/ExtFS/OpenGL PRs | Active upstream contributor (`master` `e3a4cd706c`, December 13 snapshot); ExtFS APFS/FinderInfo, `ether_unix` error/exit, compiler-warning hygiene, `.sheepvm`, ImGui prefs, and the `#25` RAVE subset. Broader `#15` remains a draft. | ✅ partial (`#100`) / ❓ active (2026-12-13) |
| [e-z-g/macemu](https://github.com/e-z-g/macemu) | arm64 atomics & display modes | `master` `0fa1e5d165` (`#51` ported arm64 `testandset`/unlock; Dec 13 16:9 mode IDs already in `display_modes.cpp`; `carmen-android` deleted). | ✅ (`#51`) |
| [ibraud/SheepRazor](https://github.com/ibraud/SheepRazor) *(non-fork copy)* | SDL3 seamless OS 9, RAVE/GL, ISA tests & 9.2 PK | `GPL-2.0-or-later` (`0/585` AI trailers, Isaac Braud): Layer-1 `0x0A90` seamless windows, `CVPixelBufferRef` texture, 32x32 colour cursors, AltiVec FP rounding fix, pure-fraction ISA verifiers, `Time Manager` UAF note, and `ibraud/SheepRazor#7` 9.1–9.2.2 PK. | ✅ partial (`#99`, `#102`, `#103`, `#105`, `#107`, `#108`, `#151` OpenGL) / ❓ active (2026-12-21) |
| [chromasystemprofessional/Zac-OS-9](https://github.com/chromasystemprofessional/Zac-OS-9) *(non-fork Linux desktop)* | in-guest PPC `InterfaceLib` seamless window bridge | `GPL-3.0` repo (`GPL-2.0-or-later` `sheepshaver-classic-bridge.patch`, Adam Lawson): Retro68 agent + PPC TVector hooks into offscreen `GWorld`s exported via ExtFS/`OP_CLASSIC_BRIDGE` to Qt/Wayland. **Tier 1 / 2 reference only.** | 🔬 study-only (`GPL-3.0`) |
| [sgtbilge/macemu](https://github.com/sgtbilge/macemu) | SheepShaver macOS 26 / Xcode 26 / SDL3 Apple Silicon build | Get SheepShaver building on macOS 26 (Tahoe) + Xcode 26 with SDL3 via an `overrides/` shim layer (interpreter/kpx_cpu path, not JIT). | ❓ new |
| [MatthiasWM/kanjitalk_macemu](https://github.com/MatthiasWM/kanjitalk_macemu) | macOS linker fix | Keep kanjitalk's Unix build working on Darwin by avoiding `--export-dynamic` on macOS. | ⬆ |
| [eyeonpower/macemu](https://github.com/eyeonpower/macemu) / [amcchord/macemu](https://github.com/amcchord/macemu) | memory layout + SDL3 fixes | Stabilize BasiliskII/SDL paths on newer hosts with contiguous allocation and SDL3 fixes. | ⬆ alloc / ✅ SDL3 |
| [AndrewNile/macemu](https://github.com/AndrewNile/macemu) | larger VM allocation refactor | Rework memory acquisition more broadly than eyeonpower's BasiliskII-only patch. | ⬆ |
| [Cronocide/macemu](https://github.com/Cronocide/macemu) | parallel SheepShaver ARM64 JIT bring-up | Add an AArch64 JIT backend and patch resulting freezes/crashes in upstream SheepShaver. | ❓ |
| [zydeco/macemu](https://github.com/zydeco/macemu) | macOS-native rootless/Xcode build | Make **BasiliskII** feel like a native macOS app: 68k rootless desktop windows (`VIDEO_CHROMAKEY` already in SheepStation), Xcode/Homebrew fixes, static deps. For Mac OS 9 window extraction, see `ibraud/SheepRazor`, `mcbridet/Blue`, and `chromasystemprofessional/Zac-OS-9` in `UPSTREAM-LINEAGE-SYNC.md`. | ❓ |
| [quentinmit/macemu](https://github.com/quentinmit/macemu) | VDE networking | Make SheepShaver networking usable with VDE and persistent pref-driven configuration. | ✅ (also ⬆ upstream [pull request 298](https://github.com/kanjitalk755/macemu/pull/298)) |
| [audiocontrol-org/macemu](https://github.com/audiocontrol-org/macemu) | networked SCSI bridge lab | Drive external hardware / OS 9 workflows via a `scsi2pi` backend, Docker automation, and deep device-manager tracing. | ❓ |
| [sirmick/macemu](https://github.com/sirmick/macemu) | Apple Silicon headless/browser streaming | Replace SDL-centric UI assumptions with IPC video and built-in web streaming. | ❓ |
| [mihaip/macemu](https://github.com/mihaip/macemu) | browser/Emscripten port (Infinite Mac) | Turn BasiliskII/SheepShaver into browser-delivered emulators and polish web-specific UX/media paths. | ❓ |
| [mstevenson/macemu](https://github.com/mstevenson/macemu) | macOS window/fullscreen polish | Improve the macOS window model around fullscreen, resizing, magnification, and default disk discovery. | ❓ |
| [robxnano/macemu](https://github.com/robxnano/macemu) | build-system + prefs-dir modernization | Prototype Meson/macOS builds, a Qt 6 SheepShaver prefs dialog, and more native config-file locations (XDG/Application Support/AppData). | ✅ (keyboard-grab) |
| [SegHaxx/macemu-flatpak](https://github.com/SegHaxx/macemu-flatpak) | Flatpak/distribution modernization | Package macemu for Flatpak and strip away legacy desktop assumptions with XDG support, 64-bit cleanup, and old-backend removals. | ❓ |
| [andyvand/macemu](https://github.com/andyvand/macemu) | Android host port | Carry BasiliskII toward Android/guisan while also testing a few macOS/SDL3 display tweaks. | ❓ |
| [timothy-fuchs/macemu](https://github.com/timothy-fuchs/macemu) | DPI LCD rotation tweak | Add a small-screen/Waveshare rotation pref in BasiliskII's SDL2 video path. | ❓ |
| [vaccinemedia/macemu](https://github.com/vaccinemedia/macemu) | GTK/SDL UX polish | Improve Linux prefs UX with scaling controls and better drag-and-drop CD-ROM behavior. | ❓ |
| [seanmadawala/macemu](https://github.com/seanmadawala/macemu) | GTK4 + PulseAudio modernization | Update the old Linux desktop stack to current GUI/audio APIs. | ❓ |
| [jrepp/macemu](https://github.com/jrepp/macemu) / [vasi/macemu](https://github.com/vasi/macemu) | portability hygiene | Carry small but valuable build, linker, Wayland, and signal-handler fixes across modern hosts. | ❓ |
| [siddhartha77/macemu](https://github.com/siddhartha77/macemu) | guest/host clock decoupling | Reduce host-time coupling after startup, mainly for deterministic runtime behavior. | ❓ |
| [jsdf/macemu](https://github.com/jsdf/macemu) | original browser BasiliskII port | Early Emscripten proof that later fed into the Infinite Mac line of work. | ❓ |
| [DavidLudwig/macemu](https://github.com/DavidLudwig/macemu) | macOS SDL2 performance tuning | Tune pixel formats, rendering, and VOSF behavior for OSX-era SDL2 builds. | ❓ |
| [kwhr0/macemu](https://github.com/kwhr0/macemu) | alternative interpreter cores | Experiment with TinyPPC/Tiny68020 and maintain Xcode-native macOS builds. | ❓ |
| [uyjulian/macemu](https://github.com/uyjulian/macemu) | macOS-only BasiliskII simplification | Strip BasiliskII down to a macOS-only/CMake target and try an ARAnyM-derived 68K JIT path. | ❓ |
| [ucosty/macemu](https://github.com/ucosty/macemu) | guest-side debug hooks | Add tiny debug conveniences like an emulated `putchar` instruction. | ❓ |
| [DMJC/macemu](https://github.com/DMJC/macemu) | joystick → ADB input | Add gamepad support for BasiliskII by mapping SDL joystick input onto ADB. | ❓ |

---

## 🔴 High Priority — macOS arm64 / build / memory / JIT

### [sgtbilge/macemu](https://github.com/sgtbilge/macemu) — SheepShaver on macOS 26 (Tahoe) + Xcode 26 + SDL3, Apple Silicon
- **Status**: ❓ watch (found in the 2026-06-10 completeness sweep; last source activity
  2026-01-17, so it is no longer characterized as a live effort)
- **Branch**: `master` — 1 ahead / 19 behind kanjitalk755 (single squashed, AI-assisted commit [`e3faca1ad`](https://github.com/sgtbilge/macemu/commit/e3faca1ad))
- The **closest sibling to this repo's core goal**: SheepShaver on Apple Silicon with SDL3. Adds a
  `SheepShaver_Xcode26.2.xcodeproj`, an `overrides/macos_util.h` shim (+379), and edits across
  `kpx_cpu` (ppc-cpu, sheepshaver_glue, nvmemfun), `sysdeps.h` (+58), `video_sdl3.cpp`,
  `main_unix.cpp` (+256). Ships an `AGENTS.md` declaring the focus: *"Apple Silicon, modern
  macOS/Xcode, SDL3."*
- **Important distinction**: this is the **interpreter / kpx_cpu path + build plumbing**, *not* a
  PPC→ARM64 JIT, and it targets **macOS 26 Tahoe / Xcode 26** — possibly ahead of our current build
  target. The value is **reconnaissance** (build shims, SDL3 wiring, the `overrides/` approach to
  modern-macOS portability), not a merge. The single commit bundles a generated `build_log.txt`
  and deletes old `.pbxproj`s, so any future reconnaissance must filter generated churn.

### [MatthiasWM/kanjitalk_macemu](https://github.com/MatthiasWM/kanjitalk_macemu) — `--export-dynamic` macOS linker fix
- **Status**: ⬆ Upstreamed ([pull request 296](https://github.com/kanjitalk755/macemu/pull/296)) — reach via the vertical sync line; verify present in our `configure.ac`
- **Commit**: [`964e8127d6c1`](https://github.com/MatthiasWM/kanjitalk_macemu/commit/964e8127d6c1d584edf4d19fa4ad248b6ebe6d7d) (2026-03-25)
- **Merged**: into kanjitalk755 as [pull request 296](https://github.com/kanjitalk755/macemu/pull/296) on 2026-03-26
- Fix: conditionally adds `--export-dynamic` only on non-Darwin hosts (macOS linker rejects it)
- Applies to both `BasiliskII/src/Unix/configure.ac` and `SheepShaver/src/Unix/configure.ac`

### [eyeonpower/macemu](https://github.com/eyeonpower/macemu) / [amcchord/macemu](https://github.com/amcchord/macemu) — contiguous RAM/ROM/scratch allocation (BasiliskII)
- **Status**: ⬆ Upstreamed (`2d388f76` merged into kanjitalk755; eyeonpower master now 0-ahead). **Caveat (verified 2026-06-10):** our tree already does contiguous RAM+ROM alloc via `ram_rom_areas_contiguous` in `main_unix.cpp`, but that path traces to an *older* Michael Schmitt patch (`b3b5db54`), **not** this 2025 work. The outcome snapshot retains a content-comparison watch; verify the newer approach before assuming parity.
- **Commit**: [`2d388f768246`](https://github.com/eyeonpower/macemu/commit/2d388f768246180aa4263c5c50d511fa13488f55) (2025-12-27)
  - Also present in [amcchord @ `2d388f768246`](https://github.com/amcchord/macemu/commit/2d388f768246180aa4263c5c50d511fa13488f55)
- Allocates RAM, ROM, and scratch memory as one contiguous block in `BasiliskII/src/Unix/main_unix.cpp`
- Relevant to NATMEM / DIRECT_ADDRESSING on arm64 where virtual address layout matters
- Small, surgical patch; easy to audit

### [AndrewNile/macemu](https://github.com/AndrewNile/macemu) — bulk memory acquisition (SheepShaver + `vm_alloc`)
- **Status**: ⬆ Upstreamed (`94a9f6cc` is now an ancestor of kanjitalk755 master). **Not** confirmed present in our tree by content (no `vm_alloc.cpp`/`vm.hpp` bulk-acquire signal as of 2026-06-10) — retained in the outcome snapshot as the same content-comparison watch.
- **Commit**: [`94a9f6cc229f`](https://github.com/AndrewNile/macemu/commit/94a9f6cc229f6436b60850484e681f770c0f0080) (2025-07-19)
- "Acquire memory in bulk" — touches `BasiliskII/src/CrossPlatform/vm_alloc.cpp`,
  `SheepShaver/src/Unix/main_unix.cpp`, `SheepShaver/src/Unix/sysdeps.h`, Windows glue,
  and kpx_cpu `vm.hpp`
- Broader refactor than eyeonpower's BasiliskII-only version; worth comparing for memory ownership and fallback behavior
- AndrewNile is actively rebasing/merging from kanjitalk755, so this fork is a decent "maintained delta" reference

### [Cronocide/macemu](https://github.com/Cronocide/macemu) — parallel SheepShaver AArch64 JIT bring-up
- **Status**: 🔬 study-only; refreshed 2026-08-11
- **Commits**:
  - [`e110c93db22b`](https://github.com/Cronocide/macemu/commit/e110c93db22b7e8b06a469a15376bc4d78adeee5) (2026-03-16) — add AArch64 JIT backend support to SheepShaver
  - [`ad80ac805bf0`](https://github.com/Cronocide/macemu/commit/ad80ac805bf0935e156684f69ed123a85af44ea2) (2026-03-19) — fix freezes and crashes
  - [`35ca6d61b298`](https://github.com/Cronocide/macemu/commit/35ca6d61b29801a5bcd853a7f64ded8c08d00bc1) (2026-06-28) — monolithic RAVE/GL HLE, NQD diagnostics and AArch64 follow-up
- This is the most directly relevant "someone else also tried ARM64 SheepShaver JIT" fork in the kanjitalk tree
- Files touched include `ppc-jit.cpp`, `ppc-cpu.cpp`, `vm.hpp`, AArch64 dyngen headers, `jit-cache.*`, and `configure.ac`
- **Deep-dive verdict (2026-06-10): study-only — opposite architecture.** Cronocide *retargets
  the legacy kpx_cpu/dyngen micro-op generator* to AArch64 (the `dyngen.c +571`, `jit/aarch64/`
  dyngen headers, `ppc-jit.cpp` only `+53/-1` — the hand-written core is untouched). This repo
  deliberately **disables dyngen** (`ENABLE_DYNGEN=0`) and writes ARM64 directly. Their effort is
  ~3 commits, **aarch64-Linux** (no MAP_JIT/W^X/NATMEM), block-chaining disabled, no confirmed
  boot. Nothing in their codegen is borrowable (different machine, behind us).
- **One narrow cross-check fell out and is now settled** in [#717](https://github.com/khawkins98/NewSheep/issues/717). Cronocide's
  combined "fix freezes and crashes" commit (`ad80ac80`) changed a volatile/spinlock-backed mask
  to ACQUIRE readers while also fixing AArch64 test-and-set, unlock, and nested-interrupt behavior.
  This tree's `std::atomic` mask is only a control/wake word: profiler requests acquire their own
  epoch mailbox; interrupt payloads use atomic/locked source contracts. Relaxed readers are
  therefore correct here. Falsifier: any future flag that solely publishes associated payload
  must acquire at its consumer or give that payload an independent mailbox.
  **⚠ Premise falsified 2026-12-10, fixed 2026-12-11 by [#51](https://github.com/khawkins98/SheepStation/pull/51) and re-verified 2026-12-12 by [#87](https://github.com/khawkins98/SheepStation/pull/87)** (`#87` added the CAS-retry counter telemetry and re-derived the relaxed-reader argument in `SheepShaver/docs/CONCURRENCY-MODEL.md` now that `InterruptFlags` is atomic):
  "interrupt payloads use
  atomic/locked source contracts" is not true on arm64. `Unix/sysdeps.h` has no `__aarch64__`
  `testandset`, so `spin_lock` compiles to nothing, and `atomic_or`/`atomic_and` on `InterruptFlags`
  are plain read-modify-writes. The same `ad80ac80` commit fixed exactly this in Cronocide's tree,
  and e-z-g fixed it again (`2abc99f02e`). Fixed here by
  [#51](https://github.com/khawkins98/SheepStation/pull/51).
- **August delta:** the 56-file, 28k-line `35ca6d61` commit is not a Rage128 implementation; its
  synthetic host RAVE/OpenGL engine would bypass SheepStation's authentic NDRV/PM4 producer. Its JIT
  additions are behind SheepStation's native vector work, and its NQD path retains a documented
  geometry error. Its stated PocketShaver donor is now resolved to Sierra Burkhart's earlier
  GPL-2.0-or-later Metal/HLE work, which Cronocide translated to GLES. [PocketShaver pull request 30](https://github.com/carbjo/PocketShaver/pull/30) is a
  separate desktop OpenGL translation; many new PR files still need an explicit file-level grant
  before direct reuse. Both HLE designs remain study-only here; do not copy them into [#681](https://github.com/khawkins98/NewSheep/issues/681).
  [#888](https://github.com/khawkins98/NewSheep/issues/888)'s final decision keeps CPU PM4 as the oracle, automatic Metal PM4 as the Apple product
  route, and bounded explicit macOS OpenGL PM4 as an expert route. Synthetic API HLE is deferred
  to a distinct future product mode; wholesale [pull request 30](https://github.com/carbjo/PocketShaver/pull/30) import is no-go. The conditional OpenGL-only
  game arm is therefore deferred too: without HLE it cannot exercise the authenticated PM4 route.
  **Update 2026-12-21:** that separate opt-in mode now exists as Hosted OpenGL Preview
  ([#151](https://github.com/khawkins98/SheepStation/pull/151)). It is ported from Isaac Braud's SheepRazor, not from the Cronocide or PocketShaver work above.

### [amcchord/macemu](https://github.com/amcchord/macemu) — SDL3 `UnlockTexture` fix
- **Status**: ✅ Integrated as [`396a7d36`](https://github.com/khawkins98/NewSheep/commit/396a7d36d363084439457e4189ffff39af2491dd) (cited in `SheepShaver/src/SDL/video_sdl3.cpp:945`); also ⬆ upstream.
- **Commit**: [`e596e21583e4`](https://github.com/amcchord/macemu/commit/e596e21583e488d8997f71e3b8509eb51792977e) (2026-01-31), written by kanjitalk755 and also present in this fork
- "SDL3: Fixed so that blit is not required in `SDL_UnlockTexture()`"
- We use SDL3 by default for SheepShaver — backported with the SDL3-default switch.

### [zydeco/macemu](https://github.com/zydeco/macemu) — macOS aarch64 static link + Xcode build
- **Status**: ❓
- **Branch**: [`rootless`](https://github.com/zydeco/macemu/tree/rootless) (last notable macOS activity 2024-03; **BasiliskII-only** — SheepShaver excluded at `15cb9068b7`)
- Notable commits:
  - [`841a7cc04820`](https://github.com/zydeco/macemu/commit/841a7cc048203d52ee84b63eaeb15b59e73f1d68) — rootless: only redraw mask once on show-desktop
  - [`7024200a4970`](https://github.com/zydeco/macemu/commit/7024200a49707090f8e21ba842ab0347de9b28c3) — **macOS/aarch64: statically link gmp and mpfr**
  - [`dbf51450817b`](https://github.com/zydeco/macemu/commit/dbf51450817b88c1d1a31a7bd8ca751637eca263) — xcode: add Homebrew library and header search paths
- Strongest older macOS-native fork outside the kanjitalk tree: rootless 68k desktop windows, Xcode project work, and macOS packaging instincts.
- Checked `2026-12-13`: live branches are `master` (`806d097e14`), `rootless` (`841a7cc048`), and `ios` (`c4dc239eab`; no separate `sheepshaver_ios` branch exists). SheepStation already carries the `VIDEO_CHROMAKEY` Cocoa helpers under `#ifdef VIDEO_CHROMAKEY` in `utils_macosx.mm`. For **Mac OS 9 / PPC** seamless window architectures (`ibraud/SheepRazor`, `mcbridet/Blue`, and `chromasystemprofessional/Zac-OS-9`), see [2026-12-13 Delta & Mac OS 9 Renaissance Refresh](UPSTREAM-LINEAGE-SYNC.md#2026-12-13-delta--mac-os-9-renaissance-refresh).

### [asvitkine/macemu](https://github.com/asvitkine/macemu) — late-2026 upstream fixes, ExtFS/ether hygiene, and OpenGL `gfxaccel`
- **Status**: ❓ active (`master` [`e3a4cd706c`](https://github.com/asvitkine/macemu/commit/e3a4cd706c7214b993b936818e1635bd2a0fa7ad), 2026-12-13)
- The December 13 survey covered `.sheepvm`/`.b2vm` bundles, ExtFS macOS FinderInfo/APFS fixes (`01c0f9ba3e`, `` `asvitkine/macemu#16` ``), `ether_unix` error/exit fixes (`0ee8105d81`, `` `asvitkine/macemu#11` ``), `slirp` bounds (`7a41dca8c3`), macOS/Clang/Linux warning & UB cleanups (`05e530d4db`, `202f4b49be`), Dear ImGui prefs UI (`ecb0ffa02e`), topic-only `udptunnel` AppleTalk mode (`fd79f959de`), and OpenGL/RAVE `gfxaccel` (`a8dc55ca43`, with SDL2 work open in `` `asvitkine/macemu#15` `` at `754a5117c9` after `` `kanjitalk755/macemu#332` `` closed unmerged on 2026-12-11).
- The [December 18 audit](UPSTREAM-LINEAGE-SYNC.md#branch-and-pull-request-audit-2026-12-18) found that #6 merged into a topic branch, #15 remains a draft and [#18](https://github.com/asvitkine/macemu/pull/18) closed unmerged.

### [e-z-g/macemu](https://github.com/e-z-g/macemu) — arm64 `testandset`/unlock & display modes
- **Status**: ✅ arm64 atomics integrated via [#51](https://github.com/khawkins98/SheepStation/pull/51) (`master` [`0fa1e5d165`](https://github.com/e-z-g/macemu/commit/0fa1e5d165adf19012e0ea792c0db75f1791bd70), 2026-12-13; `carmen-android` branch deleted)
- 2026-12-13 commit `a2e42893ee` adds 16:9 display mode IDs (`960x540`..`1920x1080`) that are already covered in SheepStation's `display_modes.cpp`.

### [ibraud/SheepRazor](https://github.com/ibraud/SheepRazor) & [chromasystemprofessional/Zac-OS-9](https://github.com/chromasystemprofessional/Zac-OS-9) — non-fork Mac OS 9 seamless & SheepShaver peers
- **`ibraud/SheepRazor`** (`main` [`5dfe32ade4`](https://github.com/ibraud/SheepRazor/commit/5dfe32ade4), 2026-12-13; Isaac Braud; `GPL-2.0-or-later`, 0/585 AI trailers): copied SDL3 SheepShaver repo (`created_at 2026-12-10T23:15:55Z`) implementing Layer-1 `0x0A90`/`0x0B5C` seamless OS 9 windows (per-window retained pixels + overlay), `CVPixelBufferRef`/IOSurface textures, 32x32 colour cursors, SDL3 GPU RAVE/OpenGL HLE (`NATIVE_RAVE`/`NATIVE_OPENGL`), InputSprocket gamepad bridge, AltiVec FP rounding fix (landed in [#99](https://github.com/khawkins98/SheepStation/pull/99)) + pure-fraction Python ISA verifiers, `Time Manager` `RmvTime` UAF note (`df1152d2ad`, landed in [#99](https://github.com/khawkins98/SheepStation/pull/99)), and Mac OS 9.1–9.2.2 host PseudoKernel in `` `ibraud/SheepRazor#7` `` (`1aff9884d0`). **Tier 3** source for verified `GPL-2.0-or-later` files. Because its RAVE/OpenGL HLE bypasses hardware registers via guest pointer marshaling (`Mac2HostAddr`), the unmodified engine cannot run safely under Mac OS 9.2.2 VM-on Coherent Memory (`ns_xlate_hle_scope` cannot split bare `width=0` pointers across 4 KiB pages or raise guest DSI faults on paged-out textures/buffers); SheepStation ported the OpenGL renderer from `v0.2.2` as the opt-in Hosted OpenGL Preview ([#151](https://github.com/khawkins98/SheepStation/pull/151)), with its own page-by-page guest copies ([credits and newer upstream work](UPSTREAM-LINEAGE-SYNC.md#landed-in-rc3-2026-12-18-to-2026-12-21)). Meanwhile `tests/opengl/test_pixels.cpp` and `SDL_GPUComputePipeline` (`mkshaders.py`) compute-pipeline scaffolding inform future cross-platform (Linux Vulkan) `AtiPM4HostBackend` work.
- **`chromasystemprofessional/Zac-OS-9`** (`main` [`63dc4b3a84`](https://github.com/chromasystemprofessional/Zac-OS-9/commit/63dc4b3a84), 2026-12-13; Adam Lawson; **`GPL-3.0`** repo with `GPL-2.0-or-later` `emulation/patches/sheepshaver-classic-bridge.patch`, 0/30 AI trailers): Debian Platinum desktop carrying an in-guest Retro68 `Startup Items` agent + native PPC `InterfaceLib` transition-vector hooks replaying QuickDraw calls into per-window offscreen `GWorld`s (`0x09D6` `LMGetWindowList()`), exported via ExtFS + `OP_CLASSIC_BRIDGE` (`selector 53`) to Qt/Wayland. **Tier 1 / 2 reference only** (`GPL-3.0` repo).
- **Note on `mcbridet/Blue` (`AGPL-3.0`):** `mcbridet/Blue` (`8b3616fe8c`; Tim McBride; seamless `80bb5a8`, 2026-12-07) is a separate non-`macemu` runtime that also implements zero-guest-patch single-overlay seamless windows on Mac OS 8.5–9.2.2 (`0x0A90`/`0x0B5C`/`0x0BAA`); tracked in [UPSTREAM-LINEAGE-SYNC](UPSTREAM-LINEAGE-SYNC.md#mac-os-9-renaissance--ecosystem-reference-registry) (**Tier 1 / 2 reference only**).

---

## 🟠 Medium-High Priority — networking / alternative host-guest plumbing

### [quentinmit/macemu](https://github.com/quentinmit/macemu) — VDE support for SheepShaver
- **Status**: ✅ Integrated as [`5ac6396c`](https://github.com/khawkins98/NewSheep/commit/5ac6396c11d70efaf5dc85ea4c16da9a95dc29e9); also ⬆ merged upstream ([pull request 298](https://github.com/kanjitalk755/macemu/pull/298), 2026-04-19 — `ss-vde` now 0-ahead). Any further VDE polish should come from current kanjitalk755 master, not this fork.
- **Commit**: [`06d8bc02631b`](https://github.com/quentinmit/macemu/commit/06d8bc02631b14a023ca29b1bd85bb1c129755db) (2026-05-06)
- Fixes and extends VDE support in SheepShaver:
  - packets now have correct length (no trailing garbage)
  - adds VDE to SheepShaver's `configure.ac`
  - VDE destination link configurable as a pref (survives saves)
  - example: `sheepshaver --ether 'vde:cmd://ssh root@server vde_plug tap://tap0'`
- We already ship VDE networking — this is directly relevant polish
- [#891](https://github.com/khawkins98/NewSheep/issues/891) independently adds bounded local-switch recovery and exact lifecycle diagnostics; the
  VirtualBuddy bridge reattachment was a design reference only, and no source was adapted.
- Also has an [`ss-vde` branch](https://github.com/quentinmit/macemu/tree/ss-vde) with further VDE work
- **[sirmick/macemu](https://github.com/sirmick/macemu/tree/ss-vde)** also has an `ss-vde` branch — likely related or derived

### [audiocontrol-org/macemu](https://github.com/audiocontrol-org/macemu) — network SCSI bridge + automated OS 9 lab
- **Status**: 🔬 investigated (2026-06-13) — one relevant diagnostic finding harvested (see below); rest orthogonal
- **Branches checked**:
  - [`feature/scsi-network-bridge`](https://github.com/audiocontrol-org/macemu/tree/feature/scsi-network-bridge) — 7 commits ahead of `master`
  - [`os9-minimal`](https://github.com/audiocontrol-org/macemu/tree/os9-minimal) — 68 commits ahead of `master`
- Key commits on `feature/scsi-network-bridge`:
  - [`8161a6b6ce9b`](https://github.com/audiocontrol-org/macemu/commit/8161a6b6ce9b6f47e9d4c38fd0b4203bb06a7b47) — `scsi2pi` network SCSI backend for SheepShaver
  - [`b42d0fe2b3a8`](https://github.com/audiocontrol-org/macemu/commit/b42d0fe2b3a850fd76b5e3303ade797a838ef50b) — add `--enable-scsi-s2p`
  - [`441b6e103d63`](https://github.com/audiocontrol-org/macemu/commit/441b6e103d63746ee79f4fcc7fbd41c01f12cb79) / [`a87648371cef`](https://github.com/audiocontrol-org/macemu/commit/a87648371ceff45fae29663b7b7290c8e5d806a7) — Docker automation for booting/testing OS 9 with the bridge
- `os9-minimal` goes much further: Device Manager / Mixed Mode / ROM patch investigation, MESA II probing, and documentation-heavy tracing
- **New since survey (2026-06-10):** `feature/scsi-network-bridge` active to 2026-04-03 — added a native
  `script_hook.cpp` automation layer (xdotool-style KEY/CLICK/TYPE/SCREENSHOT, auto-dismiss Disk
  First Aid). It remains a technique reference for **our E2E/VNC harness** automation; no live
  pickup is inferred without a current local gap.
- Not directly VDE-related, but very interesting as an **alternative host↔guest I/O strategy** and as an example of emulator-assisted automation work
- **🔬 Deep-dive verdict (2026-06-13): partially useful — one real diagnostic, no reusable code.** The
  project is a SCSI/MIDI bridge for an Akai S3000XL sampler (booted **OldWorld** OS 9.0b9 under x86
  Docker); ~60 of the 68 commits are SCSI/Docker/MESA-RE — orthogonal to our NewWorld machine layer.
  **But** their root-level `DEBUGGING.md` independently characterizes the SheepShaver nanokernel
  exception-table patches (`m68k_excp_tbl` / `ppc_excp_tbl` / `virt2phys`) that sit near our M13 A-trap
  wall, and proves a non-obvious mechanism: **A-line opcodes (0xA000–0xAFFF) in the ROM-68k-emulator
  context are intercepted by a dedicated "A-line fast path" that routes through the 68k *exception*
  table — NOT the per-opcode dispatch table** (they patched the opcode-table entry at the verified RAM
  address `0x50450448` → never reached). Plus a 38-row "do-not-repeat" disproof table (their theories
  A–AL). **Critical caveat:** their case is OldWorld where the `m68k_excp_tbl` patch is *active*; in our
  tree that patch is **SKIPPED for NewWorld** (`rom_patches.cpp:2506–2516`, pattern absent in 9.0.1
  parcels) — so the finding tells us *which table to interrogate*, not a transplantable fix. Captured
  into the M13 record (now `docs/archive/2026-06/planning/M13-FINDINGS-interrupt-delivery.md`; the original plan with
  the "External prior art" section is archived at `docs/archive/2026-06/planning/2026-06-13-m13-atrap-bootstrap.md`). Read-once value;
  do not track or merge this fork.

---

## 🟡 Medium Priority — display / input / UI / browser-facing work

### [sirmick/macemu](https://github.com/sirmick/macemu) (= [realhidden/macemu](https://github.com/realhidden/macemu)) — IPC video + web streaming for Apple Silicon
- **Status**: ❓ watch-only — **flagged branch moved (2026-06-10):** `tutorial-m1-mac` is gone, replaced by [`phoenix-mac-planning`](https://github.com/sirmick/macemu/tree/phoenix-mac-planning) (307 ahead / 20 behind), a larger rework adding Unicorn/UAE backend selection + cruft removal. `master` inactive since 2026-01-08.
- **Branches**: [`master`](https://github.com/sirmick/macemu/tree/master) / `phoenix-mac-planning` (was `tutorial-m1-mac`, now removed)
- Adds a full **web-streaming video backend** for SheepShaver:
  - IPC-based video capture piped to a built-in HTTP server
  - codecs: AV1 (SVT-AV1), WebP, unreliable DataChannel/WebRTC-style low-latency path
  - JSON config, ROM/disk management UI, mouse mode persistence
- Key commits:
  - [`30e7e01e6017`](https://github.com/sirmick/macemu/commit/30e7e01e60172a58f9e15e6e3c8c898a22f42b46) — fix IPC video crash on macOS with `DIRECT_ADDRESSING`
  - [`d9317e12a933`](https://github.com/sirmick/macemu/commit/d9317e12a933dee7e10b9148a5f6e3d7f5ff2bf6) — fix duplicate keystrokes
  - [`b237a2f3b686`](https://github.com/sirmick/macemu/commit/b237a2f3b6862702c7fd5eb184b83dda727d8280) — fix mouse input + codec reload
- Most relevant fork if we ever want a browser-accessible/headless display path for SheepStation

### [mihaip/macemu](https://github.com/mihaip/macemu) — Infinite Mac / Emscripten line, plus UX/media work
- **Status**: ❓
- **Default branch**: [`infinite-mac-kanjitalk755`](https://github.com/mihaip/macemu/tree/infinite-mac-kanjitalk755)
- **Older branches checked**: `bas-emscripten-release`, `bas-emscripten-mainthread`, `bas-singlethread-release`, `infinite-mac-jsdf`, `master`
- This is the most important **browser-delivery** fork in the kanjitalk tree
- Notable commits on the modern line:
  - [`7aabc9801a04`](https://github.com/mihaip/macemu/commit/7aabc9801a0483c10cc6976858250c1feda1d783) — relative mouse delta input
  - [`260cab139958`](https://github.com/mihaip/macemu/commit/260cab139958b79b403f112bd1ae0e8b53572396) — removable non-CD media
  - [`1736f17f141e`](https://github.com/mihaip/macemu/commit/1736f17f141eaef339b3791055eb110c197204a7) / [`b7b5cb4a102c`](https://github.com/mihaip/macemu/commit/b7b5cb4a102c3cd9054f2667a6e4e71194a569d3) — MacJapanese clipboard / Script Manager-aware ExtFS conversions
  - [`683bc641a20e`](https://github.com/mihaip/macemu/commit/683bc641a20ece452e2dd45900a43655925cbb11) — report emulated instruction count to JS side
- The older `bas-emscripten-*` branches are clearly descended from the earlier jsdf browser work, but the current branch is the one to care about

### [mstevenson/macemu](https://github.com/mstevenson/macemu) — macOS window/fullscreen UX polish
- **Status**: ❓
- **Branches**:
  - [`standardize-fullscreen-shortcut`](https://github.com/mstevenson/macemu/tree/standardize-fullscreen-shortcut) — 8 commits ahead
  - [`close-button-exit`](https://github.com/mstevenson/macemu/tree/close-button-exit) — 1 commit ahead
  - [`default-disk-images`](https://github.com/mstevenson/macemu/tree/default-disk-images) — 1 commit ahead
- Key commits:
  - [`0f76097fece6`](https://github.com/mstevenson/macemu/commit/0f76097fece6cd52eb675cf3177dba5ae1ca9d84) — Fn+F fullscreen shortcut on macOS
  - [`fb0ad3e99ad8`](https://github.com/mstevenson/macemu/commit/fb0ad3e99ad8852b1bdb7eca45582d058942a29d) — enable fullscreen button + resize
  - [`f5feff34c362`](https://github.com/mstevenson/macemu/commit/f5feff34c362a34c5bcf25be48acc67ac0663d88) — magnification menu options
  - [`4cf1022e6f0b`](https://github.com/mstevenson/macemu/commit/4cf1022e6f0b0e59577d34b83629d01a1709c543) — search current directory for disk images
- Touches mostly `BasiliskII/src/MacOSX/utils_macosx.*` and SDL video backends
- Relevant if we want more native-feeling window behavior on macOS, even though this is BasiliskII-focused

### [vaccinemedia/macemu](https://github.com/vaccinemedia/macemu) — GTK UI scaling + placeholder CD-ROM
- **Status**: ❓
- **Branches checked**: only `master` exists as of 2026-06-09
- Commits:
  - [`666797fdee43`](https://github.com/vaccinemedia/macemu/commit/666797fdee43eb681131959685af3e64a2a30a49) — GTK3 SDL scaling settings
  - [`678fffa5f51c`](https://github.com/vaccinemedia/macemu/commit/678fffa5f51c688ac27fa9eb76a38cb678b28b6f) — GTK2 SDL scaling settings
  - [`aa77d0269fa6`](https://github.com/vaccinemedia/macemu/commit/aa77d0269fa6b55f8d36ded48fe26564d0cda398) — placeholder CD-ROM for drag-and-drop
  - [`3f46296a36af`](https://github.com/vaccinemedia/macemu/commit/3f46296a36af20ed4083bfd846e4fb4d3639e5c9) — port BasiliskII GTK2 scaling work into SheepShaver
- Linux/GTK focused, but still useful UI polish reference

### [seanmadawala/macemu](https://github.com/seanmadawala/macemu) — GTK4 + PulseAudio port
- **Status**: ❓
- **Commit**: [`67ce9a297e5a`](https://github.com/seanmadawala/macemu/commit/67ce9a297e5aec805ec6e5103542a8f3a5b7d934) (2026-03-05)
- Ports SheepShaver prefs editor to GTK4 and adds a PulseAudio Simple API backend
- Modernizes Linux desktop integration rather than macOS, but the prefs-editor cleanup is conceptually useful

### [DavidLudwig/macemu](https://github.com/DavidLudwig/macemu) (cebix fork) — macOS SDL2 performance + render knobs
- **Status**: ❓
- Notable commits:
  - [`50986dcf467f`](https://github.com/DavidLudwig/macemu/commit/50986dcf467f793aec7e3ec2005d1f0c7b64758e) — use ARGB8888 texture to avoid pixel-format conversion on OSX GPUs/drivers
  - [`ef26204e6d6b`](https://github.com/DavidLudwig/macemu/commit/ef26204e6d6b19378d27ef0baf91adeac729d671) — reduce pixel updates in SDL2 backend
  - [`449936e461ac`](https://github.com/DavidLudwig/macemu/commit/449936e461ac15325453cf09c892d41c8e0fec24) — add `--sdlrender` option in SheepShaver Unix prefs path
  - [`4e5e3377f1cf`](https://github.com/DavidLudwig/macemu/commit/4e5e3377f1cfead70e31170a644f1158fe7d35ce) — re-enable VOSF on Xcode-made OSX builds
- Old (2017), but still one of the clearest macOS/SDL-specific optimization forks in the cebix tree

### [jsdf/macemu](https://github.com/jsdf/macemu) (cebix fork) — original browser BasiliskII port
- **Status**: ❓
- **Default branch**: [`bas-emscripten-release`](https://github.com/jsdf/macemu/tree/bas-emscripten-release)
- Key branch set: `bas-emscripten-release`, `bas-emscripten-mainthread`, `bas-singlethread-release`
- Foundational commit: [`1730d17db9e8`](https://github.com/jsdf/macemu/commit/1730d17db9e8f3832397e91ce2a43a43aaccfeae) — Emscripten port of BasiliskII
- This is mostly historical now, but it is the clearest **ancestor branch** for the later Infinite Mac line

---

## 🔵 Build / portability / runtime behavior

### [jrepp/macemu](https://github.com/jrepp/macemu) (merged from [vasi/archpower](https://github.com/vasi/macemu/tree/archpower))
- **Status**: ❓
- **Merged via**: [kanjitalk755 pull request 302](https://github.com/kanjitalk755/macemu/pull/302) (2026-05)
- Commits:
  - [`aff612c41b5f`](https://github.com/jrepp/macemu/commit/aff612c41b5f17faad3391ad045f6cb17666e135) — fix incorrect `printf` / `snprintf` use
  - [`7d8a9fe19f77`](https://github.com/jrepp/macemu/commit/7d8a9fe19f779dcef096888d9d42849feb0adf92) — disable stack protection for PPC signal handlers
  - [`26fffb6a0eaf`](https://github.com/jrepp/macemu/commit/26fffb6a0eafd621b4b056218d8efcfd7b75d292) — only use `SDL_VERSION_ATLEAST` if building with SDL
  - [`533cf6faa3eb`](https://github.com/jrepp/macemu/commit/533cf6faa3eb71596f1748d4cec03ce3dd154020) — adjust reads to be kernel-relative
  - [`f95dc6559337`](https://github.com/jrepp/macemu/commit/f95dc6559337f97fc2798c633317e3c192df6cc2) — fix `loff_t` detection
  - [`6787dce83205`](https://github.com/jrepp/macemu/commit/6787dce832056b39c1d52f4754d4709ca834c744) — add `linux/sched.h` for `CLONE_VM`
  - [`b4c6e9139599`](https://github.com/jrepp/macemu/commit/b4c6e9139599d3973be24f475082886783db472c) — fix linker script check (BII)
- Good source of small modern-host hygiene fixes; `vasi/archpower` remains the broader branch family behind these

### [siddhartha77/macemu](https://github.com/siddhartha77/macemu) — decouple clock from host after startup
- **Status**: ❓
- Diverges from kanjitalk by only two commits, but both are conceptually interesting:
  - [`7f367cf8eb62`](https://github.com/siddhartha77/macemu/commit/7f367cf8eb62a3d981bc03012e58eb08531656f8) — decouple clock from host after startup
  - [`ea2057210ccd`](https://github.com/siddhartha77/macemu/commit/ea2057210ccd90dd8867134a74636a7daae3c47a) — decouple clock from host for BII
- Touches `rom_patches.cpp`, `emul_op.cpp`, and Windows main paths
- Not macOS-specific, but worth remembering if guest-time coupling becomes a problem

### [robxnano/macemu](https://github.com/robxnano/macemu) — Meson/Qt6/prefs-dir modernization
- **Status**: ✅ `keyboard-grab` branch integrated as [`7c6abd69`](https://github.com/khawkins98/NewSheep/commit/7c6abd69001279bb0db194db1e265fae744c26dc); remaining branches (`meson`, `qt6`, `prefs-dir`) still ❓
- **Interesting branches**:
  - [`qt6`](https://github.com/robxnano/macemu/tree/qt6) — 8 commits ahead of kanjitalk `master`
  - [`meson`](https://github.com/robxnano/macemu/tree/meson) — 6 commits ahead
  - [`prefs-dir`](https://github.com/robxnano/macemu/tree/prefs-dir) — 10 commits ahead
  - [`keyboard-grab`](https://github.com/robxnano/macemu/tree/keyboard-grab) — 1 commit ahead
  - [`x11-no-threads`](https://github.com/robxnano/macemu/tree/x11-no-threads) exists, but is now fully upstreamed / empty relative to current kanjitalk `master`
- Key commits:
  - [`bd54ccd8`](https://github.com/robxnano/macemu/commit/bd54ccd8) — initial Meson build support
  - [`3564d7a6`](https://github.com/robxnano/macemu/commit/3564d7a6) — add macOS support to the Meson line
  - [`92737114`](https://github.com/robxnano/macemu/commit/92737114) — add a Qt 6 SheepShaver prefs dialog
  - [`27616fd3`](https://github.com/robxnano/macemu/commit/27616fd3) / [`d2c414da`](https://github.com/robxnano/macemu/commit/d2c414da) / [`658a93fb`](https://github.com/robxnano/macemu/commit/658a93fb) — move prefs/XPRAM locations toward XDG, macOS Application Support, and Windows AppData
  - [`e2a210ef`](https://github.com/robxnano/macemu/commit/e2a210ef) — suppress host keyboard shortcuts while mouse grab is active
- Best fork in this batch for **desktop-plumbing modernization**: alternative build-system work, more native per-OS config locations, and a non-GTK prefs UI path

### [SegHaxx/macemu-flatpak](https://github.com/SegHaxx/macemu-flatpak) (cebix fork) — Flatpak packaging + de-legacy-ing the desktop stack
- **Status**: ❓
- **Branches checked**: [`master`](https://github.com/SegHaxx/macemu-flatpak/tree/master), [`flatpak`](https://github.com/SegHaxx/macemu-flatpak/tree/flatpak)
- Key commits:
  - [`617c4041`](https://github.com/SegHaxx/macemu-flatpak/commit/617c4041) — implement XDG Base Directory Specification
  - [`4a7cb4b3`](https://github.com/SegHaxx/macemu-flatpak/commit/4a7cb4b3) — consolidate m68k memory map allocation
  - [`b46e3703`](https://github.com/SegHaxx/macemu-flatpak/commit/b46e3703) — make Basilisk II mostly 64-bit clean
  - [`655e8664`](https://github.com/SegHaxx/macemu-flatpak/commit/655e8664) / [`fcea98c9`](https://github.com/SegHaxx/macemu-flatpak/commit/fcea98c9) / [`e3c1bbb4`](https://github.com/SegHaxx/macemu-flatpak/commit/e3c1bbb4) — remove SDL1, GTK1, and other legacy APIs
  - [`7a6f82f7`](https://github.com/SegHaxx/macemu-flatpak/commit/7a6f82f7) — derive version info from git tags
- This branch family is **huge** (hundreds of commits ahead of cebix), so it is better treated as an idea mine than a merge target
- Most relevant themes here are packaging/distribution, config-path cleanup, and aggressively dropping old host-backend assumptions

---

## 🟢 Niche / specific-interest forks

### [timothy-fuchs/macemu](https://github.com/timothy-fuchs/macemu) — Waveshare / small-LCD rotation parameter
- **Status**: ❓
- **Branches**: [`master`](https://github.com/timothy-fuchs/macemu/tree/master), [`screen_rotation_param_for_waveshare_dpi_lcd_support`](https://github.com/timothy-fuchs/macemu/tree/screen_rotation_param_for_waveshare_dpi_lcd_support), [`waveshare_2.8_inch_dpi_lcd_support`](https://github.com/timothy-fuchs/macemu/tree/waveshare_2.8_inch_dpi_lcd_support)
- Unique commit on top of kanjitalk `master`:
  - [`254ef18c`](https://github.com/timothy-fuchs/macemu/commit/254ef18c) — add a rotation parameter for Waveshare DPI LCD panels
- Touches only `BasiliskII/src/SDL/video_sdl2.cpp` and `BasiliskII/src/prefs_items.cpp`
- Very hardware-specific, but worth noting if handheld / tiny-display BasiliskII deployments ever matter

### [andyvand/macemu](https://github.com/andyvand/macemu) — Android + guisan host port experiment
- **Status**: ❓
- Diverges from kanjitalk by five commits, but they are substantial:
  - [`9c4802ce`](https://github.com/andyvand/macemu/commit/9c4802ce) — add support for guisan
  - [`4dfb7bdd`](https://github.com/andyvand/macemu/commit/4dfb7bdd) — add Android support
  - [`07a0c446`](https://github.com/andyvand/macemu/commit/07a0c446) — fix Android build
  - [`33cacbc1`](https://github.com/andyvand/macemu/commit/33cacbc1) — update Android project
  - plus upstream-derived SDL3/macOS display work such as [`bc5544e5`](https://github.com/andyvand/macemu/commit/bc5544e5) (`VIDEO_CHROMAKEY`)
- The diff is noisy because it checks in an Android project and bundled app/framework artifacts, but it is the clearest **Android-oriented** fork in this batch
- Relevant mainly as a host-port/reference curiosity rather than a direct input to this macOS arm64 fork

### [kwhr0/macemu](https://github.com/kwhr0/macemu) — TinyPPC + Tiny68020 alternative interpreters (macOS native)
- **Status**: ❓
- Commits:
  - [`bfb142928ea6`](https://github.com/kwhr0/macemu/commit/bfb142928ea65a05497fd2a58c007169a72514d5) — Sonoma compatibility fixes
  - [`98682169c6f5`](https://github.com/kwhr0/macemu/commit/98682169c6f5b2d8135cf407ec23b5ad65426bfc) — Xcode10 build fix
  - [`a8f99a75414e`](https://github.com/kwhr0/macemu/commit/a8f99a75414eb357291ba875edd3df1f9e78bd30) — refactor flags
- Also carries TinyPPC / Tiny68020 alternative CPU backends
- Best viewed as an **alternative interpreter/reference-core** fork, not a JIT fork

### [uyjulian/macemu](https://github.com/uyjulian/macemu) (cebix fork) — macOS-only BasiliskII + ARAnyM JIT experiment
- **Status**: ❓
- Interesting branches:
  - [`core_cleanup`](https://github.com/uyjulian/macemu/tree/core_cleanup) — remove non-macOS targets, convert BasiliskII to CMake, drop SheepShaver/cxmon from focus
  - [`kanjitalk755_aranym_wip`](https://github.com/uyjulian/macemu/tree/kanjitalk755_aranym_wip) — very large experimental line with ARAnyM-derived JIT/compiler work
- Key commits:
  - [`76d285a6f2e0`](https://github.com/uyjulian/macemu/commit/76d285a6f2e0080082c09d4c670c6d85401d71e4) — convert buildsystem to CMake
  - [`77e20bda2abe`](https://github.com/uyjulian/macemu/commit/77e20bda2abeebc62646c0674daddaa8192eeb50) — back to BasiliskII `uae_cpu` but with ARAnyM JIT
- Very experimental and stale, but potentially interesting for future BasiliskII JIT archaeology on macOS

### [ucosty/macemu](https://github.com/ucosty/macemu) (cebix fork) — debug `putchar` instruction
- **Status**: ❓
- Compare view: [cebix master vs ucosty master](https://github.com/cebix/macemu/compare/master...ucosty:macemu:master)
- Unique commits:
  - [`d4ab5504ba62`](https://github.com/ucosty/macemu/commit/d4ab5504ba62723239cc569bc0017dd8dc28959a) — add `putchar` emulated instruction for debugging
  - [`4ec8d1022f58`](https://github.com/ucosty/macemu/commit/4ec8d1022f58c6c5c733955c1fae7eb4c166421e) — include `stdlib.h`
- Minimal delta, but the debug op is genuinely handy

### [DMJC/macemu](https://github.com/DMJC/macemu) — SDL joystick mapped to ADB (BasiliskII)
- **Status**: ❓
- **Branch**: [`codex/update-basilisk-2-for-adb-joystick-support`](https://github.com/DMJC/macemu/tree/codex/update-basilisk-2-for-adb-joystick-support)
- Key commits:
  - [`5d0f131edbd5`](https://github.com/DMJC/macemu/commit/5d0f131edbd5693b8f14ef56de41300107b9b612) — add SDL2 joystick support mapped to ADB
  - [`5cedcccfe1e7`](https://github.com/DMJC/macemu/commit/5cedcccfe1e71824fbc310bdab3db3daddf140c6) — GTK3 prefs controls for ADB joystick prefs
- Niche, but useful if game-controller support ever matters

### [markymark5127/macemu](https://github.com/markymark5127/macemu) — host battery status → guest (BasiliskII)
- **Status**: ❓ new (2026-06-10 sweep) — **low relevance**
- ~3 unique commits ([`1dc1dddf8`](https://github.com/markymark5127/macemu/commit/1dc1dddf8), [`2a1532993`](https://github.com/markymark5127/macemu/commit/2a1532993)) on top of the shared `rickyzhang82` AARCH64 lineage; pipes host battery status into the guest (`prefs_items.cpp`, `main_unix.cpp` "Update battery status from host")
- BasiliskII-only host-integration feature; no macOS-arm64 / JIT / SheepShaver / SDL3 angle. Noted for completeness only.

---

## Forks checked and found low-relevance / mostly mirror-like

| Fork / branch | Result | Why it stayed out of the main sections |
|---------------|--------|----------------------------------------|
| [thetrung/macemu](https://github.com/thetrung/macemu) | plain kanjitalk catch-up fork | No unique commits ahead of kanjitalk `master` |
| [ToTsRETRO/macemu](https://github.com/ToTsRETRO/macemu) | plain kanjitalk catch-up fork | No unique commits ahead of kanjitalk `master` |
| [zCubed3/macemu](https://github.com/zCubed3/macemu) | plain kanjitalk catch-up fork | No unique commits ahead of kanjitalk `master` |
| [Link4Electronics/macemu](https://github.com/Link4Electronics/macemu) | plain kanjitalk catch-up fork | No unique commits ahead of kanjitalk `master`; just tracks the 2025–2026 kanjitalk line |
| [ldgarcia/macemu](https://github.com/ldgarcia/macemu) | plain kanjitalk catch-up fork | No unique commits ahead of kanjitalk `master`; same recent commit set as Link4Electronics |
| [xp5-org/macemu_xp5 `freebsd-timer-thread-fix`](https://github.com/xp5-org/macemu_xp5/tree/freebsd-timer-thread-fix) | upstreamed staging branch | The FreeBSD timer-thread fix was merged into kanjitalk; no remaining delta against current `master` |
| [clementgallet/macemu](https://github.com/clementgallet/macemu) | behind-only kanjitalk tracker | Interesting owner, but no unique commits ahead of kanjitalk `master`; `always-update` is just a catch-up branch |
| [PegLeg-Computer/macemu-rootless](https://github.com/PegLeg-Computer/macemu-rootless) | rootless maintenance copy (`eb425b6640`, 2024-01-04) | Carries the older zydeco/emendelson **BasiliskII-only** rootless line (alongside standalone [emendelson/macemu-rootless](https://github.com/emendelson/macemu-rootless) at `936aa93bab`, 2026-06-21); zero SheepShaver rootless code |
| [pfhore-github/macemu](https://github.com/pfhore-github/macemu) | historical branch archive | Has old `DavidLudwig_fix`, `address_translation`, `mmu`, and `newcpu` branches, but `master` itself only adds merge commits |
| [WarlockD/macemu](https://github.com/WarlockD/macemu) | compile experiment fork | Only three unique commits on `master` (`ok giving up...` / revert / `Ok we compile!`) plus a few test branches |
| [MatthewCroughan/macemu](https://github.com/MatthewCroughan/macemu) | upstreamed staging fork | Their `module_init` kernel-module fix landed in kanjitalk; no remaining independent delta |
| [gbraad-apple/macemu-fork](https://github.com/gbraad-apple/macemu-fork) | historical Apple Silicon staging fork | Unique AArch64/Mach-exception work is mostly 2020–2022-era cebix/kanjitalk history, not a fresh 2025–2026 lead |
| [NearlyTRex/MacEmu](https://github.com/NearlyTRex/MacEmu) | plain kanjitalk catch-up fork | No unique commits ahead of kanjitalk `master` |
| [emendelson/macemu](https://github.com/emendelson/macemu) | small Windows-only prefs tweak | Only one unique commit ahead: [`6c8d58d5`](https://github.com/emendelson/macemu/commit/6c8d58d5) adds a `.txt` extension to Windows prefs files |
| [jonassvatos/macemu `AI Assistant/sheepshaver-sdl-wayland-*`](https://github.com/jonassvatos/macemu/tree/AI Assistant/sheepshaver-sdl-wayland-01VvdLXPFwQEmLQGd6XPWVPB) | Wayland diagnostics branch | Unique and recent, but narrowly focused on SDL logging / software-renderer fallbacks / `BUILD_WAYLAND.md` for Linux waypipe debugging |
| [Tevo45/macemu](https://github.com/Tevo45/macemu) | upstreamed portability staging fork | POSIX shell-function syntax fix was merged into kanjitalk; no remaining independent delta |
| [whimbrels/macemu](https://github.com/whimbrels/macemu) | mirror of jrepp | Same portability-PR line, no independent work |
| [lubert/macemu](https://github.com/lubert/macemu) | historical branch collection | Has old `ios`, `DavidLudwig_fix`, and `address_translation` branches, but no clearly new 2025–2026 direction beyond merged upstream work |
| `mabam/macemu` | **dead (`HTTP 404` on 2026-12-13)** | Formerly a stale updater for zydeco rootless; deleted or privatized |
| [uliwitness/macemu](https://github.com/uliwitness/macemu) | historical staging fork | Mostly carries old `zydeco_rootless`, `DavidLudwig_fix`, and `address_translation` branches; only unique modern branch is a one-line Xcode SDK bump |
| [vaccinemedia/macemu branches](https://github.com/vaccinemedia/macemu/branches) | no extra branches | `master` is the whole story as of this survey |
| [agranlund/macemu](https://github.com/agranlund/macemu) | unrelated platform fork | Atari ST work, not a Mac emulator improvement line |
| [tjpadula/macemu](https://github.com/tjpadula/macemu) | older Linux arm64 notes | Historically interesting, but lower current value than the newer ARM64/macOS forks above |
| [jvernet/macemu](https://github.com/jvernet/macemu) | identical cebix mirror | No unique commits ahead of cebix `master` |
| [MRPROGRAMMA/DeiroMACemu](https://github.com/MRPROGRAMMA/DeiroMACemu) | translated README fork | Only one unique commit ahead of cebix `master`: a Russian README addition |
| [RobotRoom/macemu](https://github.com/RobotRoom/macemu) | identical cebix mirror | No unique commits ahead of cebix `master`; `patch-1` does not open a new line of work |
| [boingball/macemu](https://github.com/boingball/macemu) | AmigaOS maintenance fork | Two unique 2025 commits, but they are narrowly about GTLayout / asm-support / header fixes on the AmigaOS host path |
| [erique/macemu `amiga-gcc-650`](https://github.com/erique/macemu/tree/amiga-gcc-650) | Amiga GCC/VASM compatibility branch | One unique 2025 commit for building with GCC 6.5.0 + VASM; useful only for that host niche |
| [polluks/macemu](https://github.com/polluks/macemu) | older cebix Apple Silicon snapshot | Behind-only fork with no unique commits beyond already-covered 2022 Apple Silicon work |
| [zydeco/macemu `ios`](https://github.com/zydeco/macemu/tree/ios) | stale branch | Old iOS-specific Xcode project, superseded by other macOS-native work |
| [hghpublic/kanjitalk755-macemu](https://github.com/hghpublic/kanjitalk755-macemu) | automated mirror | Exact mirror of kanjitalk755 master; no unique commits |
| [Lockl00p/macemu-WiiU](https://github.com/Lockl00p/macemu-WiiU) | named-only fork | Despite the "WiiU" in the name, no unique commits; identical to cebix master |
| [coderjimbo/macemu-pi](https://github.com/coderjimbo/macemu-pi) | plain cebix mirror | Despite the "pi" in the name, no unique commits ahead of cebix master |
| [cartheur-forks/macemu755](https://github.com/cartheur-forks/macemu755) | kanjitalk catch-up mirror | No unique commits; just tracks kanjitalk755 upstream |
| [seanpm2001/Cebix_MacEmu](https://github.com/seanpm2001/Cebix_MacEmu) | mass-fork archive | seanpm2001 auto-forks; only commit is a README update, no code changes |

---

## Quick-reference: best second-look forks

> For current priorities and dispositions, see the canonical
> [pickup queue](UPSTREAM-LINEAGE-SYNC.md#pickup-queue). The table below is the broader watchlist.

| Fork | Why re-open it |
|------|-----------------|
| [carbjo/PocketShaver](https://github.com/carbjo/PocketShaver) | Major active sibling: accelerated graphics API/HLE contracts and game scenarios (`master` `3f0543e649`, `jit-ios` `8f01b4f830`, `os-x` `de70894727` PocketShaverX). Its desktop OpenGL `carbjo/PocketShaver#30` closed unmerged and continues in `RandoOnSteam/PocketShaver`; study-only, must not replace [#681](https://github.com/khawkins98/NewSheep/issues/681)'s authentic Rage128 path. |
| [sgtbilge/macemu](https://github.com/sgtbilge/macemu) | **Closest sibling to our goal** — SheepShaver on macOS 26/Xcode 26/SDL3, Apple Silicon (build-plumbing recon) |
| [Cronocide/macemu](https://github.com/Cronocide/macemu) | Parallel AArch64 SheepShaver JIT — but *dyngen-retarget*, Linux-only, behind us: **study-only** (spcflags cross-check aside) |
| [zydeco/macemu](https://github.com/zydeco/macemu) | Best macOS-native/rootless/Xcode branch family outside the kanjitalk tree |
| [quentinmit/macemu](https://github.com/quentinmit/macemu) | Directly relevant VDE quality-of-life fixes |
| [audiocontrol-org/macemu](https://github.com/audiocontrol-org/macemu) | Most interesting alternative host↔guest I/O / automation direction |
| [sirmick/macemu](https://github.com/sirmick/macemu) | Headless/browser-display architecture for Apple Silicon |
| [mihaip/macemu](https://github.com/mihaip/macemu) | Browser delivery / Infinite Mac / removable media / JS-side metrics |
| [mstevenson/macemu](https://github.com/mstevenson/macemu) | macOS window/fullscreen UX ideas worth stealing selectively |
| [robxnano/macemu](https://github.com/robxnano/macemu) | Best newly-checked fork for build-system, prefs-location, and non-GTK desktop-plumbing ideas |
| [AndrewNile/macemu](https://github.com/AndrewNile/macemu) | Broader memory-allocation refactor than the small BasiliskII-only patch |
| [SegHaxx/macemu-flatpak](https://github.com/SegHaxx/macemu-flatpak) | Best packaging/distribution idea mine in the cebix tree: XDG, Flatpak, 64-bit cleanup, legacy-backend removal |
| [jsdf/macemu](https://github.com/jsdf/macemu) | Historical root of the browser/Emscripten line |
| [uyjulian/macemu](https://github.com/uyjulian/macemu) | Experimental BasiliskII/macOS simplification + ARAnyM JIT archaeology |

---

## Survey method & refresh

So this survey can be **re-run and falsified** rather than trusted as a frozen snapshot.

**Baseline.** Counts are vs `kanjitalk755/macemu` `master`. Pin the exact ref tip when refreshing;
repository `pushed_at` is only a discovery hint and can move without source activity:
```bash
gh api repos/kanjitalk755/macemu/git/ref/heads/master --jq '.object.sha'
```

**Historical June commands.** These examples cover two roots and use an old date filter.
For current coverage follow the [recursive procedure](UPSTREAM-LINEAGE-SYNC.md#refresh-procedure)
before classifying any repository as a mirror.
```bash
# All forks of both parents (forks-of-forks do NOT appear here):
gh api --paginate repos/kanjitalk755/macemu/forks --jq '.[]|"\(.full_name)\t\(.pushed_at)\t\(.size)"'
gh api --paginate repos/cebix/macemu/forks       --jq '.[]|"\(.full_name)\t\(.pushed_at)\t\(.size)"'
# For each uncovered, 2024+, non-mirror candidate, measure real divergence:
gh api repos/kanjitalk755/macemu/compare/master...OWNER:macemu:BRANCH --jq '{ahead:.ahead_by,behind:.behind_by}'
# Inspect intent without cloning:
gh api 'repos/OWNER/macemu/commits?sha=BRANCH' --jq '.[].commit.message'
gh api repos/OWNER/macemu/commits/SHA --jq '.files[]|{filename,additions,deletions,status}'
# Include drafts, closed experiments and merges into topic branches.
gh api --paginate 'repos/OWNER/REPO/pulls?state=all&per_page=100' --jq '.[]|[.number,.state,.draft,.head.sha,.base.ref,.merged_at]|@tsv'
```
Triage bar: ignore 0-ahead mirrors, README/translation-only deltas, committed binaries, and
anything already covered. The 2026-06-09 baseline covered ~62 owners; the 2026-06-10 sweep over
~80 kanjitalk + ~120 cebix forks surfaced exactly one on-target miss (sgtbilge) and one footnote
(markymark5127).

**Historical coverage through December 13.** Forks-of-forks of the *other* active children
(zydeco, sirmick, audiocontrol-org, robxnano) were not deep-swept — only `rcarmo/macemu-jit` and
`mihaip/macemu` children were spot-checked (low yield: one was our own repo, one a literal mirror).
The 2026-12-13 refresh re-enumerated 376 forks across depth 0–2 (`kanjitalk755/macemu`,
`cebix/macemu`, `rcarmo/macemu-jit`, `carbjo/PocketShaver`, `khawkins98/SheepStation`, and active
sub-trees; 8 forks active since 2026-12-09; `Shaah/SheepStation` remains the sole mirror of
`khawkins98/SheepStation`) plus non-fork GitHub searches (`sheepshaver`, `mac os 9 emulator`,
`powerpc mac emulator`, `mac99`, `macemu`, and targeted `rootless`/`seamless`/`coherence` queries),
surfacing `ibraud/SheepRazor`, `chromasystemprofessional/Zac-OS-9`, `mcbridet/Blue`,
`amcchord/ClassicMac`, `emendelson/macemu-rootless`, `Korkman/macemu-appimage-builder`,
`pkgforge-dev/SheepShaver-AppImage`, `cat7/openbios` (`G4-openbios`/`screamer`), and
`pappadf/granny-smith`. The [December 18 follow-up](UPSTREAM-LINEAGE-SYNC.md#branch-and-pull-request-audit-2026-12-18) followed
the fork networks recursively. Use the [refresh procedure](UPSTREAM-LINEAGE-SYNC.md#refresh-procedure)
for historical branches, contributors, drafts and closed PRs.

**When to refresh.** Follow a lead whenever it matters to a feature. A broader look every
month or two can help when the [pickup queue](UPSTREAM-LINEAGE-SYNC.md#pickup-queue) runs low.
For a useful finding, add the date, source link and decision to the existing ledger entry
so the next person can pick up where you left off.

**Provenance note.** Several active forks are AI-assisted (sgtbilge, markymark5127, Cronocide's
fix commit, jonassvatos's `AI Assistant/*` branches). Per the [attribution policy](#attribution-policy),
cherry-picks must cite source; additionally, **read imported diffs before integrating** — AI-authored
fork commits often bundle generated artifacts (build logs, `.pbxproj` churn) and need filtering.
