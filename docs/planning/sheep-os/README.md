# SheepStation OS Roadmap: Continuing Classic Mac OS Beyond 9.2.2

> **Status** Proposed roadmap with initial Wave-0/foundation primitives landed on `main` (`#328` capability profile, `#330` signed `SheepPkg v2` install/recovery, `#331` cold-boot Spare Mac, `#323` experimental 7400 thermal polling). [Live guest spikes](RISKS-AND-RED-TEAM-LEDGER.md#7-second-independent-review-and-live-guest-spikes) back the language, containment and CPU-contract decisions. Remaining guest integration and release qualification are UNMEASURED.
> **Publication scope** This branch contains the six planning documents. The [ledger](RISKS-AND-RED-TEAM-LEDGER.md#7-second-independent-review-and-live-guest-spikes) summarizes the experiments. The research fixtures, patches and raw evidence remain local.
> **Created:** 2026-12-29 (Synced with locked product direction 2026-12-30)
> **Working Name:** **SheepStation OS** (informal shorthand: **Sheep OS**)
> **Public releases** SheepStation OS 9.3, 9.5 and 9.6
> **Baseline:** Stock universal Mac OS 9.2.2 (`v02.28` ROM, Coherent Memory, Apple Silicon) on `origin/main` (`37770baba`; initial roadmap baseline `d7321a484`)

[Master roadmap #332](https://github.com/khawkins98/SheepStation/issues/332) ·
[9.3 #333](https://github.com/khawkins98/SheepStation/issues/333) ·
[9.5 #335](https://github.com/khawkins98/SheepStation/issues/335) ·
[9.6 #336](https://github.com/khawkins98/SheepStation/issues/336) ·
[Multiprocessing #334](https://github.com/khawkins98/SheepStation/issues/334) ·
[Unified SheepStation CD #434](https://github.com/khawkins98/SheepStation/issues/434)

The releases build on an existing installation. Dotted arrows show where
qualified multiprocessing features could join a release. Each release keeps
a one-CPU path.

```mermaid
flowchart TD
    Base["Your existing Mac OS 9.2.2"] --> R93["9.3 · Upgrade in place<br/>Native apps and reversible installs"]
    R93 --> R94["9.4 · Update apps and the OS<br/>Small features left from 9.3"]
    R94 --> R95["9.5 · Recover from failed work<br/>Keep the document open"]
    R95 --> R96["9.6 · Separate Classic desktops<br/>Keep other apps working"]
    Base --> Lab["PowerPC engineering<br/>One G4 with the stock driver"]
    Lab --> Turns["Two guest CPUs<br/>taking turns"]
    Turns --> Preview["Two guest CPUs<br/>running concurrently"]
    Preview --> Support["Qualify real applications<br/>and machine lifecycle"]
    classDef release fill:#def5ec,stroke:#16735b,color:#123d32,stroke-width:2px
    classDef cpu fill:#e4edff,stroke:#4167a8,color:#1e355e
    class R93,R94,R95,R96 release
    class Lab,Turns,Preview,Support cpu
```

## 1. The Alternate-History Premise

Mac OS 9.2.2 (December 2001) was not a technical dead end; it was a strategic handoff to Mac OS X. Underneath its 1984-era cooperative Toolbox sat **NanoKernel 2 (`v02.28`)**, a genuine preemptive microkernel with `Multiprocessing Services 2.1` and PowerPC hardware MMU support. Apple froze Classic Mac OS in maintenance mode to focus on Darwin/Mach, leaving every desktop application inside one flat, cooperative "Blue Task."

**SheepStation OS** asks a concrete engineering question: *what if Classic Mac OS software and PowerPC-class platform evolution had continued past 9.2.2 instead of stopping for OS X?*

**SheepStation OS 9.3** is the first release, designed as a spiritual successor to Mac OS 9.2.2.
New Macs created via the SheepStation Setup Wizard default to **SheepStation OS 9.3 (`enhanced`)**
on step 0 (`Select a Setup Method`), alongside **Classic Mac OS 9.2.2 (`faithful`)** and
**Older Classic Mac OS 8.6 / 9.0 (Legacy / OldWorld, `faithful`)**. For existing Mac OS 9.2.2
installations, a **"Clone & Upgrade to OS 9.3..."** action lets users keep their original Mac
untouched as a backup while upgrading a new `enhanced` clone, preserving applications,
documents and settings without a fresh reinstall. In-place OS downgrades are not supported;
users copy or clone before upgrading.

One unified, host-signed **SheepStation Upgrade Disc** (`SheepPkg v2`) detects the guest's
current OS or SheepStation OS version (`9.2.2`, `9.3`, and schema-ready for `9.5` and `9.6`),
offers forward-only upgrades from any earlier supported version to a newer upgrade version
(refusing OS downgrades and pointing users to Clone/Duplicate instead), and provides clean
catalog hooks for Guest Tools installation alongside OS upgrade payloads and native Rust apps.
**OS 9.3 Beta 1** ships on this unified Upgrade Disc carrying **`SheepBatchImage`**, with Guest
Tools 17 staged as a separate disc. Post-Beta-2 consolidation of Guest Tools, SheepStation Apps,
and versioned OS installers (`9.3` to `9.6`) onto one unified **SheepStation** CD is tracked in
[#434](https://github.com/khawkins98/SheepStation/issues/434) and detailed in
[`UNIFIED-PACKAGE-AND-ECOSYSTEM.md`](UNIFIED-PACKAGE-AND-ECOSYSTEM.md). Hybrid, WebView, UnClassic,
MCP, and folder sharing remain opt-in and default-off.

> **Governance note ([`MACHINE-LAYER-PLAN.md §8`](../MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked)):** This roadmap is a structured design reference, not an open-ended mega-epic. Every implementation stage must be filed as an individual bounded outcome issue, and core OS stages are gated behind **7 mandatory pre-commitment spikes** documented in [`RISKS-AND-RED-TEAM-LEDGER.md`](RISKS-AND-RED-TEAM-LEDGER.md#5-mandatory-pre-commitment-spikes).

## 2. Naming, Trademark, and Legal Hygiene

- **Release identity.** Use **SheepStation OS 9.3** with the subtitle *System Upgrade for Mac OS 9.2.2*. The number signals continuity with Classic Mac OS. Use the full SheepStation name to distinguish this independent project from an Apple release. Keep all icons, controls, sounds and installer copy original.
- **Zero Apple bytes shipped:** Every SheepStation OS release disc contains 100% clean-room open-source code, artwork, and documentation built from public specifications (*Inside Macintosh*, *Mac OS Runtime Architectures*, *Designing PCI Cards and Drivers*, *Carbon Specification*) via Retro68, LLVM, Rust, and Python. Users supply their own universal Mac OS 9.2.2 media per [`INSTALLER-MEDIA.md`](../../INSTALLER-MEDIA.md).
- **No redistributed modified ROMs and strict clean-room discipline:** Per [`MACHINE-LAYER-PLAN.md §8`](../MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked), rebuilding a ROM via `powermac-rom`/`tbxi` produces derivative Apple IP and must never be redistributed; `powermac-rom` is reference/oracle only, and never commit ROM bytes or disassembly listings ([`AGENTS.md`](../../../AGENTS.md) §3). Exhaust machine-layer paravirtual devices and public Apple APIs first. Any future load-time kernel hook requires a clean-room behavioral spec, zero copied Apple instructions, and explicit maintainer legal sign-off.
- **License hygiene for the Apps SDK and guest software:** Decide and document an explicit license for the SDK and guest extensions before publishing code (respecting `package-release.py`'s GPLv2 dylib checks and preventing contamination from GPL/LGPL or non-public Apple sources).
- **Faithful baseline stays pristine and defaults fail closed:** Every change required in SheepStation's engine lives behind the `faithful` vs. `enhanced` profile boundary ([`MACHINE-LAYER-PLAN.md §8`](../MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked)). While new Macs created through the Setup Wizard default to **SheepStation OS 9.3 (`enhanced`)**, existing Macs omitting `machine_capability`, CLI `sheep boot`, `make e2e`, direct `./SheepShaver`, `oldworld`, `newclassic`, missing or malformed prefs or env, and legacy v1 snapshots continue defaulting and failing closed to `faithful`. Stock Mac OS 9.2.2 on `faithful` remains byte-identical, unmodified, and oracle-verifiable against QEMU. Enabling `enhanced` **never** auto-enables Lane A (Hybrid), Lane B (WebView), UnClassic, MCP automation, or folder sharing; each keeps its independent host opt-in policy store. Settings exposes a stopped-only `machine_capability` toggle (toggling back to `faithful` disables enhanced host options without deleting guest files, and refuses incompatible snapshots).

## 3. Release decisions

**Recommendation.** Lead with new software. Build one useful app with a modern
toolchain, let someone install, use and remove it safely, and start the engine
work that dual G4 depends on. The first two need no change to the CPU, guest
scheduler, Memory Manager or snapshot format.

### First milestone and issue ownership

[SheepStation-Apps](https://github.com/khawkins98/SheepStation-Apps) owns the
guest SDK and applications. SheepStation owns the emulator, host integration and
acceptance runs. Start all three tracks in parallel. The app and installer
meet at release qualification. Neither waits for Core99.

**A. Native app.** [SheepStation #324](https://github.com/khawkins98/SheepStation/issues/324)
tracks [Apps #47, native builds](https://github.com/khawkins98/SheepStation-Apps/issues/47),
[Apps #48, SheepKit bindings](https://github.com/khawkins98/SheepStation-Apps/issues/48)
and [Apps #49, batch conversion (`SheepBatchImage`)](https://github.com/khawkins98/SheepStation-Apps/issues/49).
Rebuild on the maintainer's Mac and on a GitHub-hosted runner of the same declared host platform, and
qualify the [pinned build](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#5-guest-sdk-ownership-and-handoff)
on a single stock guest CPU for **OS 9.3 Beta 1**.

**B. Machine support.** [Physical vector reads #322](https://github.com/khawkins98/SheepStation/issues/322) (landed),
[7400 thermal registers #323](https://github.com/khawkins98/SheepStation/issues/323) (landed behind a lab switch),
and [per-Mac enhancement #328](https://github.com/khawkins98/SheepStation/issues/328) (landed)
unblock [one-CPU Core99 integration #329](https://github.com/khawkins98/SheepStation/issues/329).
Keep the [scratch result](RISKS-AND-RED-TEAM-LEDGER.md#follow-up-boot-stalls-resolved-and-modules-cancelled)
behind a separate lab opt-in. Preserve both ordinary profiles. Stop if the
stock-driver path requires a guest patch or forged result. **Spike 1 (`G93-3`, guard
diagnostics) is deferred behind `#329`** so it does not compete for `kpx_cpu/` or
MMU hot paths. **Spike 2 (`G93-4`)** and **Spike 3 (`G93-5`)** have passed, and their features are
proposed for [9.4](RELEASE-9.4-UPGRADES-AND-SMALL-FEATURES.md).

**C. Installation, Clone & Upgrade, and isolation.** [Signed install and recovery #330](https://github.com/khawkins98/SheepStation/issues/330)
(`SheepPkg v2` with `#328` capability admission) landed on `main` using SheepCount as its trial payload,
and [cold-boot Spare Mac #331](https://github.com/khawkins98/SheepStation/issues/331) landed independently.
Next, wire the Setup Wizard 3-tier selector (defaulting new wizard Macs to OS 9.3 `enhanced`),
stopped-only Settings capability toggle, **"Clone & Upgrade to OS 9.3..."** flow, and the
unified OS-detecting forward-only **SheepStation Upgrade Disc** (`9.2.2`, `9.3`, schema-ready
for `9.5` and `9.6`; no in-place OS downgrades). Repeat
[G93-2](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#4-verification--acceptance-criteria-host-observed-witnesses)
with **`SheepBatchImage`** after G93-7 for **OS 9.3 Beta 1**, with Guest Tools 17 staged as a separate disc.

| Horizon | Next useful outcome | Conditions for expanding scope |
|---|---|---|
| 9.3 | New apps from a modern SDK, installs that survive interruption, better hang reporting and a Spare Mac preview. | Ship on one CPU. Run CPU step 1 independently. |
| 9.4 | Move from Beta 1 to later releases, update installed apps, and restore a Mac at any point of an install. Small features left from 9.3. | Repairs must land. Each feature ships only when its own check passes. |
| 9.5 | Recover from tested module traps and cancel runaway work, shown in NativePhoto. | Containment ships on one CPU. Dual G4 has its own schedule. |
| 9.6 | Offer separate Classic desktops for independent legacy apps. | Require storage, lifecycle and workload evidence. |
| Dual G4, no release number | Two CPUs taking turns, then a preview, then supported configurations with a qualified app list. | The concurrent preview is not scheduled until a named period program uses both CPUs. Defer more CPUs until two are reliable. |

### When applications can use a second processor

**VERIFIED in [Spike B](RISKS-AND-RED-TEAM-LEDGER.md#spike-b-what-the-stock-dual-g4-driver-asks-for).**
Stock 9.2.2 boots and shuts down with its own dual-G4 driver active on one CPU
in a scratch engine. The driver attempted to reset an advertised second CPU, then
carried on with one. Some Photoshop 7
filters, QuickTime components and ColorSync import MP services. CPU 1 execution
and speedups for any application remain **UNMEASURED**. Follow the
[four steps](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#42-guest-smp-milestones):
one CPU with the real driver, two CPUs taking turns, two running at once, then
support. The concurrent preview is not scheduled until a named period program uses both CPUs.
Every release ships on one CPU until support is qualified. Ordinary single-threaded code stays
serial.

<details>
<summary>Detailed implementation dependencies across both repositories</summary>

```mermaid
flowchart LR
    Stock["Stock 9.2.2"] --> Build["Apps 47: native Rust build"]
    Build --> Kit["Apps 48: SheepKit bindings"]
    Kit --> App["Apps 49: batch converter"]
    App --> SDK["SheepStation 324: guest acceptance"]
    Stock --> Count["330: SheepCount install trial"]
    Stock --> Flag["328: enhanced capability"]
    Count --> Admit["330: signed install and recovery"]
    Flag --> Admit
    Admit --> Disc["9.3 converter install qualification"]
    SDK --> Disc
    SDK --> Mod["9.5 contained modules"]
    Stock --> Spare["331: Spare Mac preview"]
    Spare --> Workers["9.6 fast Classic workers"]
    Stock --> Vec["SheepStation 322: vector reads"]
    Stock --> Tau["SheepStation 323: thermal model"]
    Vec --> C1["329: one CPU, real driver"]
    Flag --> C1
    Tau --> C1
    C1 --> Layout["Preserve register layout"]
    Layout --> C2["Two CPUs taking turns"]
    C2 -.->|"Spike 5"| SMP["Dual G4 preview, not scheduled"]
    SMP -.-> Support["Dual G4 support"]
    Mod -.->|"Spike 4, only if needed"| Native["Native page-table isolation"]
```

</details>

## 4. Document Index

Each document in `docs/planning/sheep-os/` owns one layer of the roadmap:

| Document | Scope |
|---|---|
| [`README.md`](README.md) | This file: vision, trademark/IP rules, milestones, and navigation. |
| [`UNIFIED-PACKAGE-AND-ECOSYSTEM.md`](UNIFIED-PACKAGE-AND-ECOSYSTEM.md) | Consolidating Guest Tools, Sheep Apps, and versioned OS installers onto one unified `SheepStation` CD ([#434](https://github.com/khawkins98/SheepStation/issues/434)); host-signed `SheepPkg` v2; optional Classic Finder layout and mosaic artwork polish; UnClassic, Hybrid `1.0`/`1.1`, and `SHEEP-WEBVIEW`; temporary read-only depot experiment; trust-lane separation; snapshot quiesce/rehydrate with persisted `BootEpoch`. |
| [`RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md`](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md) | Detailed engineering plan for **9.3**: `faithful`/`enhanced` profile split, `VMGB_ACCESS_WRITE` edge audit, host liveness and cancellation, guest app SDK, Spare Mac preview, developer memory diagnostics, `SheepMonitor` Memory Advisor and host-observed verification gates. |
| [`RELEASE-9.4-UPGRADES-AND-SMALL-FEATURES.md`](RELEASE-9.4-UPGRADES-AND-SMALL-FEATURES.md) | **9.4**: upgrade paths, app updates, restoring during an install, and small features left from 9.3. |
| [`RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md`](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md) | Detailed engineering plan for **9.5** & **SMP Parallel Track**: contained modules, the stock CPU driver's contract, four SMP steps, and demoted research on native isolation, the native API and the hypercall. |
| [`RELEASE-9.6-MODERN-CLASSIC-CONTINUATION.md`](RELEASE-9.6-MODERN-CLASSIC-CONTINUATION.md) | Detailed engineering plan for **9.6**: private Blue workers and restore qualification, seamless host/guest windowing, out-of-process sandboxed networking/media/GPU stack, and long-term clean-room horizon. |
| [`RISKS-AND-RED-TEAM-LEDGER.md`](RISKS-AND-RED-TEAM-LEDGER.md) | Adversarial red-team findings (`F1`–`F9`), Carbon second-opinion findings & workarounds (`C1`–`C7`), security & legal guardrails, honest buildability triage, summaries of live guest experiments, and the **7 Mandatory Pre-Commitment Spikes** with explicit pass/kill/pivot criteria. |

## 5. Standing Grounding Documents in This Repository

- Machine layer & `enhanced` guardrails: [`docs/planning/MACHINE-LAYER-PLAN.md`](../MACHINE-LAYER-PLAN.md)
- `HostServiceRegistry` (`0xfe67`) & two trust lanes: [`docs/planning/HOST-SERVICE-ARCHITECTURE.md`](../HOST-SERVICE-ARCHITECTURE.md)
- Native Services 6-axis boundary rules: [`docs/dev/NATIVE-SERVICES-ARCHITECTURE.md`](../../dev/NATIVE-SERVICES-ARCHITECTURE.md)
- Measurement & gate-verdict trust boundaries: [`docs/dev/HOW-WE-WORK.md`](../../dev/HOW-WE-WORK.md)
- Hybrid contracts (`1.0` & `1.1`): [`docs/hybrid/contracts/v1.0/package-format.md`](../../hybrid/contracts/v1.0/package-format.md), [`docs/hybrid/contracts/v1.1/README.md`](../../hybrid/contracts/v1.1/README.md)
- UnClassic (`FE67` v3): [`docs/dev/UNCLASSIC.md`](../../dev/UNCLASSIC.md)
- Software Update & Station Disk: [`docs/dev/SOFTWARE-UPDATE.md`](../../dev/SOFTWARE-UPDATE.md), [`docs/dev/STATION-DISK.md`](../../dev/STATION-DISK.md)
- Coherent VM-on & LowMem invariants: [`docs/planning/2026-11-27-COHERENT-VM-ON-DESIGN.md`](../2026-11-27-COHERENT-VM-ON-DESIGN.md), [`docs/newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md`](../../newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md), [`docs/newworld-boot/nanokernel.md`](../../newworld-boot/nanokernel.md)
