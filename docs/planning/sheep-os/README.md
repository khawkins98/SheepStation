# SheepStation OS Roadmap: Continuing Classic Mac OS Beyond 9.2.2

> **Status** Proposed roadmap, not implemented. [Live guest spikes](RISKS-AND-RED-TEAM-LEDGER.md#7-second-independent-review-and-live-guest-spikes) back the language, containment and CPU-contract decisions. Other guest outcomes are UNMEASURED.
> **Publication scope** This branch contains the six planning documents. The [ledger](RISKS-AND-RED-TEAM-LEDGER.md#7-second-independent-review-and-live-guest-spikes) summarizes the experiments. The research fixtures, patches and raw evidence remain local.
> **Created:** 2026-12-29
> **Working Name:** **SheepStation OS** (informal shorthand: **Sheep OS**)
> **Public releases** SheepStation OS 9.3, 9.5 and 9.6
> **Baseline:** Stock universal Mac OS 9.2.2 (`v02.28` ROM, Coherent Memory, Apple Silicon) on `origin/main` (`d7321a484`)

[Master roadmap #332](https://github.com/khawkins98/SheepStation/issues/332) ·
[9.3 #333](https://github.com/khawkins98/SheepStation/issues/333) ·
[9.5 #335](https://github.com/khawkins98/SheepStation/issues/335) ·
[9.6 #336](https://github.com/khawkins98/SheepStation/issues/336) ·
[Multiprocessing #334](https://github.com/khawkins98/SheepStation/issues/334)

The releases build on an existing installation. Dotted arrows show where
qualified multiprocessing features could join a release. Each release keeps
a one-CPU path.

```mermaid
flowchart TD
    Base["Your existing Mac OS 9.2.2"] --> R93["9.3 · Upgrade in place<br/>Native apps and reversible installs"]
    R93 --> R95["9.5 · Recover from failed work<br/>Keep the document open"]
    R95 --> R96["9.6 · Separate Classic desktops<br/>Keep other apps working"]
    Base --> Lab["PowerPC engineering<br/>One G4 with the stock driver"]
    Lab --> Turns["Two guest CPUs<br/>taking turns"]
    Turns --> Preview["Two guest CPUs<br/>running concurrently"]
    Preview --> Support["Qualify real applications<br/>and machine lifecycle"]
    Preview -.->|Optional preview| R95
    Support -.->|Support target| R96
    classDef release fill:#def5ec,stroke:#16735b,color:#123d32,stroke-width:2px
    classDef cpu fill:#e4edff,stroke:#4167a8,color:#1e355e
    class R93,R95,R96 release
    class Lab,Turns,Preview,Support cpu
```

## 1. The Alternate-History Premise

Mac OS 9.2.2 (December 2001) was not a technical dead end; it was a strategic handoff to Mac OS X. Underneath its 1984-era cooperative Toolbox sat **NanoKernel 2 (`v02.28`)**, a genuine preemptive microkernel with `Multiprocessing Services 2.1` and PowerPC hardware MMU support. Apple froze Classic Mac OS in maintenance mode to focus on Darwin/Mach, leaving every desktop application inside one flat, cooperative "Blue Task."

**SheepStation OS** asks a concrete engineering question: *what if Classic Mac OS software and PowerPC-class platform evolution had continued past 9.2.2 instead of stopping for OS X?*

**SheepStation OS 9.3** is the first release, designed as a spiritual successor to Mac OS 9.2.2.
You start with your existing Mac OS 9.2.2 installation, enable the enhanced profile
in SheepStation, and run the Upgrade Disc. The goal is to keep your applications,
documents and settings in place across the upgrade. No fresh installation is required.

The Upgrade Disc brings together guest extensions, Sheep Apps, Hybrid Wasm,
WebView and UnClassic onboarding. You supply the original system and ROM.

> **Governance note ([`MACHINE-LAYER-PLAN.md §8`](../MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked)):** This roadmap is a structured design reference, not an open-ended mega-epic. Every implementation stage must be filed as an individual bounded outcome issue, and core OS stages are gated behind **7 mandatory pre-commitment spikes** documented in [`RISKS-AND-RED-TEAM-LEDGER.md`](RISKS-AND-RED-TEAM-LEDGER.md#5-mandatory-pre-commitment-spikes).

## 2. Naming, Trademark, and Legal Hygiene

- **Release identity.** Use **SheepStation OS 9.3** with the subtitle *System Upgrade for Mac OS 9.2.2*. The number signals continuity with Classic Mac OS. Use the full SheepStation name to distinguish this independent project from an Apple release. Keep all icons, controls, sounds and installer copy original.
- **Zero Apple bytes shipped:** Every SheepStation OS release disc contains 100% clean-room open-source code, artwork, and documentation built from public specifications (*Inside Macintosh*, *Mac OS Runtime Architectures*, *Designing PCI Cards and Drivers*, *Carbon Specification*) via Retro68, LLVM, Rust, and Python. Users supply their own universal Mac OS 9.2.2 media per [`INSTALLER-MEDIA.md`](../../INSTALLER-MEDIA.md).
- **No redistributed modified ROMs and strict clean-room discipline:** Per [`MACHINE-LAYER-PLAN.md §8`](../MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked), rebuilding a ROM via `powermac-rom`/`tbxi` produces derivative Apple IP and must never be redistributed; `powermac-rom` is reference/oracle only, and never commit ROM bytes or disassembly listings ([`AGENTS.md`](../../../AGENTS.md) §3). Exhaust machine-layer paravirtual devices and public Apple APIs first. Any future load-time kernel hook requires a clean-room behavioral spec, zero copied Apple instructions, and explicit maintainer legal sign-off.
- **License hygiene for the Apps SDK and guest software:** Decide and document an explicit license for the SDK and guest extensions before publishing code (respecting `package-release.py`'s GPLv2 dylib checks and preventing contamination from GPL/LGPL or non-public Apple sources).
- **Faithful baseline stays pristine:** Every change required in SheepStation's engine lives behind the `faithful` vs. `enhanced` profile boundary ([`MACHINE-LAYER-PLAN.md §8`](../MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked)). Stock Mac OS 9.2.2 on `faithful` remains byte-identical, unmodified, and oracle-verifiable against QEMU. Enabling `enhanced` **never** auto-enables Lane A (Hybrid), Lane B (WebView), UnClassic, or MCP automation; each keeps its independent host opt-in policy store.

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
and [Apps #49, batch conversion](https://github.com/khawkins98/SheepStation-Apps/issues/49).
Rebuild on two independent machines with the same declared host platform and
qualify the [pinned build](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#5-guest-sdk-ownership-and-handoff)
on a single stock guest CPU.

**B. Machine support.** Start [physical vector reads #322](https://github.com/khawkins98/SheepStation/issues/322),
[7400 thermal registers #323](https://github.com/khawkins98/SheepStation/issues/323)
and [per-Mac enhancement #328](https://github.com/khawkins98/SheepStation/issues/328)
independently. All three feed [one-CPU Core99 integration #329](https://github.com/khawkins98/SheepStation/issues/329).
Keep the [scratch result](RISKS-AND-RED-TEAM-LEDGER.md#follow-up-boot-stalls-resolved-and-modules-cancelled)
behind a separate lab opt-in. Preserve both ordinary profiles. Stop if the
stock-driver path requires a guest patch or forged result.

**C. Installation and isolation.** Start [signed install and recovery #330](https://github.com/khawkins98/SheepStation/issues/330)
with SheepCount. Use #328 for final package admission. Repeat
[G93-2](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#4-verification--acceptance-criteria-host-observed-witnesses)
with the converter after G93-7. Keep Guest Tools v14 unchanged.
[Spare Mac #331](https://github.com/khawkins98/SheepStation/issues/331) can
start independently with a cold boot from a private clone.

| Horizon | Next useful outcome | Conditions for expanding scope |
|---|---|---|
| 9.3 | New apps from a modern SDK, reversible installs, better hang reporting and a Spare Mac preview. | Ship on one CPU. Run CPU step 1 independently. |
| 9.5 | Recover from tested module traps and cancel runaway work. Opt-in dual G4 preview. | Containment ships without SMP. The preview needs real concurrent guest execution. |
| 9.6 | Target supported two-CPU configurations and a qualified app list. Offer separate Classic desktops for independent legacy apps. | Require device, storage, lifecycle and workload evidence. Defer more CPUs until two are reliable. |

### When applications can use a second processor

**VERIFIED in [Spike B](RISKS-AND-RED-TEAM-LEDGER.md#spike-b-what-the-stock-dual-g4-driver-asks-for).**
Stock 9.2.2 boots and shuts down with its own dual-G4 driver active on one CPU
in a scratch engine. The driver attempted to reset an advertised second CPU, then
carried on with one. Some Photoshop 7
filters, QuickTime components and ColorSync import MP services. CPU 1 execution
and speedups for any application remain **UNMEASURED**. Follow the
[four steps](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#42-guest-smp-milestones):
one CPU with the real driver, two CPUs taking turns, two running at once, then
support. Target the first two steps before 9.5, the preview in 9.5 and support
in 9.6. If a step slips, ship on one CPU. Ordinary single-threaded code stays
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
    C2 -.->|"Spike 5"| SMP["9.5 dual G4 preview"]
    SMP -.-> Support["9.6 dual G4 support"]
    Mod -.->|"Spike 4, only if needed"| Native["Native page-table isolation"]
```

</details>

## 4. Document Index

Each document in `docs/planning/sheep-os/` owns one layer of the roadmap:

| Document | Scope |
|---|---|
| [`README.md`](README.md) | This file: vision, trademark/IP rules, milestones, and navigation. |
| [`UNIFIED-PACKAGE-AND-ECOSYSTEM.md`](UNIFIED-PACKAGE-AND-ECOSYSTEM.md) | Consolidating Guest Tools, Sheep Apps, host-signed `SheepPkg` v2, UnClassic, Hybrid `1.0`/`1.1`, and `SHEEP-WEBVIEW`; temporary read-only depot experiment; trust-lane separation; snapshot quiesce/rehydrate with persisted `BootEpoch`. |
| [`RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md`](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md) | Detailed engineering plan for **9.3**: `faithful`/`enhanced` profile split, `VMGB_ACCESS_WRITE` edge audit, host liveness and cancellation, guest app SDK, Spare Mac preview, developer memory diagnostics, `SheepMonitor` Memory Advisor and host-observed verification gates. |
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
