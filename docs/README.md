# Documentation map

This page says which document owns which fact. Start with the [root README](../README.md) for
what SheepStation is and where each topic lives. SheepStation's product focus is thin, fast 9.2.2 emulation, guest
execution optimizations and ATI graphics. Other Classic Mac OS releases are
[softly deprecated, best effort](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy).

Every document linked above the last section ships in the public tree. Campaign histories, design
records and evidence ledgers live in the private development archive, which is summarised in
[the last section](#private-development-archive); access is available on request.

> **Where to go first**
>
> - **"How do I run Mac OS 9.2.2?"** → the [setup guide](https://khawkins98.github.io/SheepStation/setup.html) and
>   [SheepStation README](../SheepStation/README.md), then the
>   [user handbook](../SheepShaver/docs/USER-HANDBOOK.md).
> - **"What do I need to install?"** → [`GETTING-STARTED.md`](GETTING-STARTED.md); the 9.2.2
>   installer itself is on [`INSTALLER-MEDIA.md`](INSTALLER-MEDIA.md).
> - **"What is in the current release / known issues?"** → [`RELEASE-NOTES.md`](RELEASE-NOTES.md) and [`FAQ.md`](FAQ.md).
> - **"What does NewSheep / v02.28 / NewWorld / golden / UNMEASURED mean?"** → [`GLOSSARY.md`](GLOSSARY.md).
> - **"Why is it built this way?"** → [`ARCHITECTURE.md`](ARCHITECTURE.md).
> - **"How do I contribute?"** → [`../CONTRIBUTING.md`](../CONTRIBUTING.md); agents also read
>   [`../AGENTS.md`](../AGENTS.md). Building or packaging the app: [`../SheepStation/DEVELOPMENT.md`](../SheepStation/DEVELOPMENT.md).
> - **"What is the project working on right now?"** → the
>   [open issues](https://github.com/khawkins98/SheepStation/issues) (by priority label) and recent commits on `main`.
> - **"Which of these numbers can I actually quote?"** →
>   [`dev/HOW-WE-WORK.md`](dev/HOW-WE-WORK.md#measuring) and the
>   [falsification ledger](dev/FALSIFICATION-LEDGER.md). **Read them before citing a figure from any
>   document here.**

## Directory layout

| Directory | Contents |
|---|---|
| `docs/` root | **Public and architectural docs**: getting started, media, FAQ, alpha notes, positioning, architecture, testing, benchmarks, glossary, fork ecosystem, upstream lineage and JIT lessons. |
| `docs/dev/` | **Contributor and agent docs**: machine context, process rules, falsification ledger, test and media runbooks, release receipts. |
| `docs/newworld-boot/` | **NewWorld ROM and boot reference**: address codex, supported ROMs, boot-pairing matrix, current NVRAM contracts, Finder boot recipes, memory and execution maps. |
| `docs/planning/` | **Standing design contracts and decisions**: machine layer, Epicycle decision, CPU dispatch and contract work, oracle strategy, assets and tooling, poke ledger, gate policy, and the [SheepStation OS roadmap](planning/sheep-os/README.md). |
| `docs/assets/` | **Documentation media**: screenshots and figures (for example the Speedometer charts in [`BENCHMARKS.md`](BENCHMARKS.md)). New media goes on the [media host](../CONTRIBUTING.md#media-host-for-images-and-clips) instead of being committed. |

## Public and architectural docs (`docs/` root)

| Document | What it is |
|---|---|
| [`GETTING-STARTED.md`](GETTING-STARTED.md) | What each tier needs (build/offline, supported 9.2.2, `make e2e`/golden, advanced/maintainer) and the commands; the toolchain and [`../Brewfile`](../Brewfile). |
| [`INSTALLER-MEDIA.md`](INSTALLER-MEDIA.md) | The accepted universal Mac OS 9.2.2 installer: identity, how `sheep doctor` and SheepStation verify it, where it is commonly found, imaging your own CD. |
| [`RELEASE-NOTES.md`](RELEASE-NOTES.md) | Release notes for `v1.0.0-rc.4`: what works, what's new, SheepSSL, opening the ad-hoc-signed app, known issues, and a details-for-developers appendix with alpha history. |
| [`FAQ.md`](FAQ.md) | User-facing questions about running SheepStation. |
| [`GLOSSARY.md`](GLOSSARY.md) | Plain-language meanings of the project's shorthand; deeper internals terms are in [`newworld-boot/glossary-and-sources.md`](newworld-boot/glossary-and-sources.md). |
| [`POSITIONING.md`](POSITIONING.md) | Where this project sits relative to other Classic Mac emulators, and what it is deliberately not trying to be. |
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | Shared substrate, OldWorld/NewWorld paths, thin MMU layer, guest Virtual Memory policy, and relationship to upstream. |
| [`TESTING.md`](TESTING.md) | Test tiers, the e2e harness, the verification oracle, coverage gaps and workload shortlist. |
| [`BENCHMARKS.md`](BENCHMARKS.md) | Performance data, JIT vs interpreter. |
| [`PPC-ARM64-JIT-LESSONS.md`](PPC-ARM64-JIT-LESSONS.md) | What the PPC→ARM64 port taught us, written for someone attempting something similar. |
| [`../CREDITS.md`](../CREDITS.md) | Everyone we have to thank: whose code we adapted, and whose ideas, tests and research helped. The only such list. |
| [`FORK-ECOSYSTEM.md`](FORK-ECOSYSTEM.md) | Survey of the macemu fork landscape and what each fork is for. |
| [Issue 205 roadmap](dev/ISSUE-205-ROADMAP.md) | Start here for the 32Silicon and Ptolemy comparison, current decisions and next experiments. |
| [Emulator research and coverage](dev/EMULATOR-RESEARCH-2026-12-26.md) | [Repository index](dev/emulator-inventory-2026-12-26.tsv), [issue 205 prototypes](dev/ISSUE-205-WAVES.md), native bridges, graphics and CPU tests, plus the [previous review](dev/EMULATOR-RESEARCH-2026-12-25.md). |
| [`UPSTREAM-LINEAGE-SYNC.md`](UPSTREAM-LINEAGE-SYNC.md) | Fork and related-project provenance registry, upstream content diff, and pickup queue. |

## Contributor and agent docs (`docs/dev/`)

Several of these are **binding**. Read them before a change of any size, not after review.
[`../CONTRIBUTING.md`](../CONTRIBUTING.md) is the canonical PR protocol and gate table.

| Document | What it is |
|---|---|
| [`dev/AGENT-CONTEXT.md`](dev/AGENT-CONTEXT.md) | Standing machine-layer facts: boot safety, execution and address caveats, tool routing, oracle limits. |
| [`dev/HOW-WE-WORK.md`](dev/HOW-WE-WORK.md) | **Measurement, claiming, and verdict-boundary rules** (binding), including [Working with agents](dev/HOW-WE-WORK.md#working-with-agents). |
| [`dev/MAINTAINER-RUNBOOK.md`](dev/MAINTAINER-RUNBOOK.md) | **Internal maintainer and swarm runbook**: host specifics, lock internals, merge trains, stacked-PR recovery, and swarm prompt templates. |
| [`dev/FALSIFICATION-LEDGER.md`](dev/FALSIFICATION-LEDGER.md) | Binding rule for closing hypotheses so investigations converge (backed by [`dev/ledger-cause.json`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/dev/ledger-cause.json)). |
| [`dev/NESTED-EMULOP-AUDIT.md`](dev/NESTED-EMULOP-AUDIT.md) | Nested guest calls under interrupt deferral ([#3752](https://github.com/khawkins98/NewSheep/issues/3752)), measured workloads and open coverage. |
| [`dev/PRODUCER-SIDE-DEFECTS.md`](dev/PRODUCER-SIDE-DEFECTS.md) | The most expensive recurring bug class: the defect is in what *we* publish to a faithful guest and ROM, and the differential to run first. |
| [`dev/DOCS-REVIEW-METHODOLOGY.md`](dev/DOCS-REVIEW-METHODOLOGY.md) | Repeatable method for bounded documentation tightening. |
| [`dev/OPTIMIZATION-STATUS.md`](dev/OPTIMIZATION-STATUS.md) | Performance switches, evidence, default decisions and pre-tag review. |
| [`dev/DOOM-CPU-JIT-OPTIMIZATIONS.md`](dev/DOOM-CPU-JIT-OPTIMIZATIONS.md) | Instruction-count-driven AArch64 JIT optimization campaign inspired by Tony Samaritano's Doom CPU video: microbenchmark `ri_instructions` deltas, Mac OS 9.2.2 VM-on and Speedometer 4.02 ABBA evidence, and remaining audit backlog. |
| [`dev/RELEASE-CLEAN-MAC-TEST.md`](dev/RELEASE-CLEAN-MAC-TEST.md) | Manual test of the SheepStation release `.app` on a clean second Mac. |
| [`dev/OS93-GUEST-INSTALLER.md`](dev/OS93-GUEST-INSTALLER.md) | Two-disc proof of concept for installing SheepStation OS 9.3 inside Mac OS 9.2.2 before the first restart. |
| [`dev/VIRTUAL-MAC.md`](dev/VIRTUAL-MAC.md) | How to run a test in a throwaway virtual Mac: when it helps, one command, and how to build the clean image. |
| [`dev/SHEEPRAZOR-OPENGL-SPIKE.md`](dev/SHEEPRAZOR-OPENGL-SPIKE.md) | OpenGL guest library bridge prototype and estimate for a per-VM option. |
| [`dev/NATIVE-SERVICES-ARCHITECTURE.md`](dev/NATIVE-SERVICES-ARCHITECTURE.md) | SheepStation Native Services contract companion (Issue #205 Section 9): verified source inventory, 6-axis host-guest boundary rules, three anchor specs (Hosted GL, clipped padded QuickDraw `srcCopy`, Mixed-Mode callback), and website visibility review notes. |
| [`dev/SHEEPSTATION-DISPLAY-PLAN.md`](dev/SHEEPSTATION-DISPLAY-PLAN.md) | New-Mac default native display adapter (SheepStation Display): design, Waves 1-4 receipts, new-Mac default cutover, and deprecated manual adapter options. |
| [`dev/SHEEPSTATION-DISPLAY-W1-DISPATCH.md`](dev/SHEEPSTATION-DISPLAY-W1-DISPATCH.md) | Wave 1 device identity, `NQDMisc(6)` dispatch proof, and NameRegistry probe receipts. |
| [`dev/SHEEPSTATION-DISPLAY-W1-BASELINE.md`](dev/SHEEPSTATION-DISPLAY-W1-BASELINE.md) | Wave 1 matched Standard vs. Rage 128 work-count baseline and prior-build snapshot check. |
| [`dev/SHEEPSTATION-DISPLAY-W2-MODES.md`](dev/SHEEPSTATION-DISPLAY-W2-MODES.md) | Wave 2 BAR0/14-bit pitch mode filtering, transactional SDL3 reopen recovery, and 11-boot mode matrix. |
| [`dev/SHEEPSTATION-DISPLAY-W2-2D.md`](dev/SHEEPSTATION-DISPLAY-W2-2D.md) | Wave 2 bounded 2D QuickDraw acceleration, equivalence suite, and work-count benchmarks. |
| [`dev/QD-PATTERN-FILL-MEASUREMENT.md`](dev/QD-PATTERN-FILL-MEASUREMENT.md) | Issue #205 Section 4 QuickDraw patterned-fill startup-vs-interaction breakdown, host reject vs. guest fallback cost, and `RECORD_AND_DEFER` evidence. |
| [`dev/RC4-279-TRIAGE-AND-CHECKLIST.md`](dev/RC4-279-TRIAGE-AND-CHECKLIST.md) | RC4 `#279` physical-mouse test checklist (`#272`), static `#272` settings verification, and Section 4 read-only triage packet (4.1-4.4) with reopening conditions. |
| [`dev/SHEEPSTATION-DISPLAY-W2-OPENGL.md`](dev/SHEEPSTATION-DISPLAY-W2-OPENGL.md) | Wave 2 Hosted OpenGL on SheepStation Display, Guest Tools v13 setup, and title matrix. |
| [`dev/SHEEPSTATION-DISPLAY-W3-QUALIFICATION.md`](dev/SHEEPSTATION-DISPLAY-W3-QUALIFICATION.md) | Wave 3 integrated end-to-end qualification (install, reopen recovery, Restart/Shutdown, snapshots, rollback) and Wave 4 post-RAM-restore re-arming receipts. |
| [`dev/EXPLORATORY-APP-TESTING.md`](dev/EXPLORATORY-APP-TESTING.md) | Repeatable free-form app testing playbook with phase separation, isolation, preflight and participant prompt. |
| [`dev/POINTER-INPUT-TRACE.md`](dev/POINTER-INPUT-TRACE.md) | Default-off `NS_NATIVE_POINTER_TRACE` observer linking SDL absolute input, USB DMA and cursor samples. |
| [`dev/SHARED-FOLDER-SINGLE-OWNER.md`](dev/SHARED-FOLDER-SINGLE-OWNER.md) | `NS_EXTFS_SINGLE_DISK_OWNER` single-driver Shared Folder mode (free-unit owner since #38, app default on, classic fallback) and receipts. |
| [`dev/EXTFS-DELETE-OPEN-GUARD.md`](dev/EXTFS-DELETE-OPEN-GUARD.md) | ExtFS `fBsyErr` (-47) open-file deletion guard using `UTLocateFCB` before host removal. |
| [`dev/EXTFS-CNID-PRESERVATION.md`](dev/EXTFS-CNID-PRESERVATION.md) | Live shared-folder CNID-preservation invariant for live root add/remove (`NewSheep#3735`). |
| [`dev/EXTFS-SAVE-TRACE.md`](dev/EXTFS-SAVE-TRACE.md) | Default-off `NS_EXTFS_SAVE_TRACE` bounded RPC observer for ExtFS save arrival and host operations. |
| [`dev/GUESTPROBE-FORK-DELETE.md`](dev/GUESTPROBE-FORK-DELETE.md) | `NS_M18_DISK_VOLUME_PROBE_DIR` fork-hold and `PBHDelete` oracle verbs and contracts. |
| [`dev/MACOS9-STRESS-WORKLOADS.md`](dev/MACOS9-STRESS-WORKLOADS.md) | Catalogue of demanding period software for stress testing, with measured workloads. |
| [`dev/HOST-SIDE-MAC-SOFTWARE-INSTALL.md`](dev/HOST-SIDE-MAC-SOFTWARE-INSTALL.md) | Getting period Mac software onto a disk image from the host with resource forks intact. |
| [`dev/SHEEPSSL-BRIDGE-SPIKE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/dev/SHEEPSSL-BRIDGE-SPIKE.md) | SheepSSL ([#3719](https://github.com/khawkins98/NewSheep/issues/3719)) host-only spike: legacy-TLS server library choice, bridge prototype measurements, slirp integration point, go-with-conditions verdict. |
| [`dev/PUBLIC-EXPORT.md`](dev/PUBLIC-EXPORT.md) | How the curated public tree is built ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)): exclusion manifest, pinned archive links, checks. |
| [`dev/GUEST-FILES-AND-SCRIPTS-DESIGN.md`](dev/GUEST-FILES-AND-SCRIPTS-DESIGN.md) | Design for reading files and running AppleScript in Mac OS 9 through MCP and the Guest Agent, built in stages ([#353](https://github.com/khawkins98/SheepStation/issues/353)). |
| [`dev/PERSISTENT-FORMATS.md`](dev/PERSISTENT-FORMATS.md) | Inventory of all persisted host-side formats, stamps/versions, sidecar rules, and `#50`/`#74` snapshot restore compatibility. |
| [`dev/PTOLEMY-BETA6-MACOS9-NOTES.md`](dev/PTOLEMY-BETA6-MACOS9-NOTES.md) | Mac OS 9.2.2 device review notes from Ptolemy `v1.0-beta6` and `v1.0-gold` (`0f2112f4`), plus verification receipts for the Snow ADB and DingusPPC `VX`/`FEX` roundup checks. |
| [`dev/ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md`](dev/ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md) | Cross-emulator `#2524` (`Big System Morsels`) root-cause diagnosis across QEMU `mac99`, SheepStation, and Ptolemy `v1.0-gold`. |
| RC4 automation receipts | [Read-API qualification](dev/W1-READ-QUAL-922-RECEIPT.md), [VNC retirement](dev/W4-VNC-RETIRE-RECEIPT.md), [Guest Agent](dev/W4-GUEST-AGENT-C2-RECEIPT.md) and [MCP live run](dev/W5-MCP-LIVE-RECEIPT.md). |
| [`dev/GOLDEN-PATH-LAST-PASS.json`](dev/GOLDEN-PATH-LAST-PASS.json) | Machine-readable receipt from the last passing golden-path product run. |

## Deep reference

| Area | Start at |
|---|---|
| **NewWorld boot** | [`newworld-boot/ADDRESS-CODEX.md`](newworld-boot/ADDRESS-CODEX.md) is the boot-time special-address index; [`SUPPORTED-ROMS.md`](newworld-boot/SUPPORTED-ROMS.md) is the admitted-ROM table; [`BOOT-PAIRING-MATRIX.md`](newworld-boot/BOOT-PAIRING-MATRIX.md) says which ROM, OS and medium pairings boot. Concept maps: [memory map](newworld-boot/memory-map.md), [execution layers](newworld-boot/execution-layers.md), [NanoKernel](newworld-boot/nanokernel.md), [CFM/MixedMode contracts](newworld-boot/CFM-MIXEDMODE-REFERENCE.md). |
| **Booting to Finder** | Supported path: `sheep boot --profile newworld-native-product-v0228` (see [`dev/AGENT-CONTEXT.md`](dev/AGENT-CONTEXT.md#freshness-and-profiles)). Historical `v02.27` / 9.2.1 recipes that tools still parse: [`FINDER-BASELINE-RECIPE.md`](newworld-boot/FINDER-BASELINE-RECIPE.md) (VM off) and [`FINDER-VM-ON-RECIPE.md`](newworld-boot/FINDER-VM-ON-RECIPE.md) (VM on; its Routed §1.3 command no longer boots). |
| **Guest low memory** | [`LOWMEM-ADDRESSING-GRAVEYARD.md`](newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md), binding before any change to how guest `[0, 0x4000)` is mapped. |
| **NewWorld NVRAM** | [`newworld-boot/NVRAM.md`](newworld-boot/NVRAM.md) — **start here**: layers, lifecycle, switches, product states, and the status of every NVRAM doc. [`NVRAM-NATIVE-WIRE.md`](newworld-boot/NVRAM-NATIVE-WIRE.md) owns the exact-v02.28 legacy OF/quiesce/checkpoint wiring; [`CORE99-NVRAM-CONTRACT.md`](newworld-boot/CORE99-NVRAM-CONTRACT.md) owns the exact-ROM client contract. Users: [PRAM and NVRAM settings](../SheepShaver/docs/USER-HANDBOOK.md#pram-and-nvram-settings). |
| **USB** | [`newworld-boot/USB-OHCI.md`](newworld-boot/USB-OHCI.md), the verified OHCI product contract. |
| **Guest Virtual Memory policy** | [ARCHITECTURE, Guest Virtual Memory policy](ARCHITECTURE.md#system-architecture-coherent-memory-default-and-new-classic-experimental) ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)); receipts and lane pinning in [TESTING](TESTING.md#virtual-memory-arms-in-live-newworld-tests); the `NS_M18_GUEST_VM_OFF` switch in [DIAGNOSTIC-INDEX](../SheepShaver/docs/DIAGNOSTIC-INDEX.md). |
| **Machine layer** | [`planning/MACHINE-LAYER-PLAN.md`](planning/MACHINE-LAYER-PLAN.md) (device models, MMIO bus, machine profiles) and [`planning/machine/CORE99-MACHINE-DESCRIPTION.md`](planning/machine/CORE99-MACHINE-DESCRIPTION.md); host↔guest channels and limits in [ARCHITECTURE](ARCHITECTURE.md#hostguest-boundary). |
| **SheepStation OS roadmap** | [`planning/sheep-os/README.md`](planning/sheep-os/README.md): proposed 9.3, 9.5, 9.6, and Core99 SMP roadmap; unified forward-only Upgrade Disc (`SheepPkg` v2); setup wizard / clone-and-upgrade model; pre-commitment spikes. |
| **JIT and CPU design** | [`AARCH64_JIT_RUNTIME_CONTRACT.md`](../SheepShaver/docs/AARCH64_JIT_RUNTIME_CONTRACT.md) (design rules and generated-code ABI), the [thin-layer principle](ARCHITECTURE.md#design-principle-as-thin-as-necessary) (programme: [#2927](https://github.com/khawkins98/NewSheep/issues/2927)), and [`planning/EPICYCLE-DECISION.md`](planning/EPICYCLE-DECISION.md) (why the hypervisor-backed CPU was closed on 2026-11-12). |
| **Live CPU work ([#2927](https://github.com/khawkins98/NewSheep/issues/2927))** | [WP3 CPU contract unification](planning/2026-11-13-CPU-CONTRACT-UNIFICATION.md) (interrupt, exception and kernel-page unification), [WP5 dispatch thinning](planning/2026-11-12-CPU-DISPATCH-THINNING.md) (dispatch design, results and rollback), and the [WP4 handoff](planning/2026-11-23-WP4-HANDOFF.md) (pickup record for [#3256](https://github.com/khawkins98/NewSheep/issues/3256)). The linked issues say which is active. |
| **Coherent Memory VM-on** | [`planning/2026-11-27-COHERENT-VM-ON-DESIGN.md`](planning/2026-11-27-COHERENT-VM-ON-DESIGN.md): retroactive design note ([#2871](https://github.com/khawkins98/NewSheep/issues/2871)/[#3386](https://github.com/khawkins98/NewSheep/issues/3386)) for the default guest VM-on regime; the `ptch 420` listing is prose, with a pinned archive link. |
| **Native SDL3 Console** | [ARCHITECTURE, App and display processes](ARCHITECTURE.md#app-and-display-processes): Tauri supervisor plus SDL3 display window, and why. |
| **Host Services & Hybrid Apps** | [planning/HOST-SERVICE-ARCHITECTURE.md](planning/HOST-SERVICE-ARCHITECTURE.md) (shared `0xfe67` registry and two-lane trust boundary: Lane A Hybrid Applications vs. Lane B Host Capabilities); Hybrid contracts: [v1.0 package](hybrid/contracts/v1.0/package-format.md), [v1.0 guest protocol](hybrid/contracts/v1.0/guest-protocol.md), [v1.0 module ABI](hybrid/contracts/v1.0/module-abi.md), and [v1.1 additive surface/diagnostics](hybrid/contracts/v1.1/README.md). |
| **Same-process Restart** | [`newworld-boot/I3347-SAME-PID-RESTART.md`](newworld-boot/I3347-SAME-PID-RESTART.md): the StartInit stack, contracts and receipts. |
| **Bounded experiments** | [512 MiB RAM qualification](../tools/experimental/newworld-ram512/README.md). |
| **Oracles and divergence** | [`planning/newsheep/ORACLE-STRATEGY.md`](planning/newsheep/ORACLE-STRATEGY.md) (which oracle for which boot altitude) and [`newworld-boot/BOOTSTATE-DIVERGENCE-PLAYBOOK.md`](newworld-boot/BOOTSTATE-DIVERGENCE-PLAYBOOK.md). |
| **Gated interventions** | [`planning/newsheep/POKE-LEDGER.md`](planning/newsheep/POKE-LEDGER.md): each poke, what it stands in for, and its retire plan. |
| **Assets and gate policy** | [`planning/newsheep/ASSETS-AND-TOOLING.md`](planning/newsheep/ASSETS-AND-TOOLING.md); what local gate tiers leave to CI is [`planning/2026-11-07-GATE-POLICY.md`](planning/2026-11-07-GATE-POLICY.md). |
| **Optical driver** | [`planning/RUNTIME-OPTICAL-DRIVER-LOAD.md`](planning/RUNTIME-OPTICAL-DRIVER-LOAD.md): the ROM loads it once, at boot, from the medium. |
| **Tooling** | [`../SheepShaver/tools/README.md`](../SheepShaver/tools/README.md), grouped by symptom. Check here before writing a new probe. |
| **Diagnostics** | [`../SheepShaver/docs/DIAGNOSTICS.md`](../SheepShaver/docs/DIAGNOSTICS.md): log formats, env vars (including the developer quick reference), anomaly matrix, RPC guest memory inspection, research observers. |
| **UI introspection** | [`../SheepShaver/docs/UI-INTROSPECTION.md`](../SheepShaver/docs/UI-INTROSPECTION.md): `RPC_METHOD_UI_SNAPSHOT` and Mac OS 9 UI inspection contracts. |
| **E2E harness** | [`../SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md): what each gate proves and how to run it. |
| **L8 external guest corpus** | [TESTING, L8 corpus](TESTING.md#l8-modern-and-preservation-guest-workload-corpus) and [`../SheepShaver/e2e/l8_workloads.py`](../SheepShaver/e2e/l8_workloads.py): external-only modern & preservation guest test targets, compatibility preflight, and fail-closed `UNMEASURED` rules. |

## Where each kind of fact belongs

If a fact appears in multiple files, one copy will drift. This table gives each fact one owner.

| Fact | Single source of truth | Enforced by |
|---|---|---|
| What the project is working on now | Open issues, by priority label; what landed is in `git log origin/main` | convention |
| `NS_*` environment variables (coverage) | [`../SheepShaver/docs/DIAGNOSTIC-INDEX.md`](../SheepShaver/docs/DIAGNOSTIC-INDEX.md) | `tools/env_inventory.py check` |
| Diagnostic instruments (blindspots, workflow) | [`../SheepShaver/docs/DIAGNOSTICS.md`](../SheepShaver/docs/DIAGNOSTICS.md) | convention |
| Tool scripts — which tool answers which question | [`../SheepShaver/tools/README.md`](../SheepShaver/tools/README.md) | convention |
| Boot-time "special addresses" | [`newworld-boot/addresses.tsv`](newworld-boot/addresses.tsv) (rendered view: [`ADDRESS-CODEX.md`](newworld-boot/ADDRESS-CODEX.md)) | `SheepShaver/tools/core/check-addresses-tsv.sh` (via repo-root `make -C SheepShaver check-addresses-tsv`; the docs tier refuses this active input and names this command) |
| What each tier needs to install and supply | [`GETTING-STARTED.md`](GETTING-STARTED.md) (asset identities: `SheepShaver/tools/assets.toml`) | convention |
| Which ROMs are admitted | [`newworld-boot/SUPPORTED-ROMS.md`](newworld-boot/SUPPORTED-ROMS.md) | convention |
| How to boot 9.2.2 to a settled Finder, VM on or off | [`TESTING.md`](TESTING.md#virtual-memory-arms-in-live-newworld-tests) (supported profiles); the `v02.27` [VM-on](newworld-boot/FINDER-VM-ON-RECIPE.md) and [VM-off](newworld-boot/FINDER-BASELINE-RECIPE.md) recipes are historical | convention |
| Issue/PR conventions, gates, commit rules | [`../CONTRIBUTING.md`](../CONTRIBUTING.md) | convention |
| What each e2e gate proves | [`../SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md) | convention |
| Measured performance / workload campaign results | The owning issue or PR; standing numbers and method in [`BENCHMARKS.md`](BENCHMARKS.md); campaigns before the public import in the [private archive](#private-development-archive) | convention |
| What shipped, and when | [`../CHANGELOG.md`](../CHANGELOG.md) | convention |
| User-facing known issues in the current release | [`RELEASE-NOTES.md`](RELEASE-NOTES.md) | convention |
| SheepStation's runtime architecture and relationship to upstream SheepShaver | [`ARCHITECTURE.md`](ARCHITECTURE.md) | convention |
| SheepStation Native Services definition, implemented vs. prospective inventory, and 6-axis boundary contracts | [`ARCHITECTURE.md#sheepstation-native-services`](ARCHITECTURE.md#sheepstation-native-services) and [`dev/NATIVE-SERVICES-ARCHITECTURE.md`](dev/NATIVE-SERVICES-ARCHITECTURE.md) | convention |
| Host Services two-lane architecture (Lane A Hybrid Applications vs. Lane B Host Capabilities) and `0xfe67` shared registry | [`planning/HOST-SERVICE-ARCHITECTURE.md`](planning/HOST-SERVICE-ARCHITECTURE.md) (Lane A Hybrid contracts: [v1.0 package](hybrid/contracts/v1.0/package-format.md), [v1.0 guest protocol](hybrid/contracts/v1.0/guest-protocol.md), [v1.0 module ABI](hybrid/contracts/v1.0/module-abi.md), [v1.1](hybrid/contracts/v1.1/README.md)) | convention |
| The thin-layer design principle and which CPU contracts are SheepShaver's design versus removal candidates | [`ARCHITECTURE.md`](ARCHITECTURE.md#design-principle-as-thin-as-necessary) | convention |
| Guest Virtual Memory policy (who decides VM on or off) | [`ARCHITECTURE.md`](ARCHITECTURE.md#system-architecture-coherent-memory-default-and-new-classic-experimental) | convention |
| Why the Epicycle hypervisor CPU was closed, and when it would be reconsidered | [`planning/EPICYCLE-DECISION.md`](planning/EPICYCLE-DECISION.md) | convention |
| How performance and efficiency claims are measured (work counts, not host time) | [`dev/HOW-WE-WORK.md`](dev/HOW-WE-WORK.md#accepting-performance-work) | convention |
| UnClassic optional Debian 13 ARM64 Linux apps in Mac OS 9.2.2 windows | [`dev/UNCLASSIC.md`](dev/UNCLASSIC.md) ([wire contract](dev/UNCLASSIC-FE67-V3-CONTRACT.md), [user setup](../SheepStation/README.md#unclassic-debian-13-linux-apps)) | `SheepShaver/tools/unclassic/check.sh`, `check_unclassic_disc` |
| How to run sub-agents (roles, team makeups, rules, and reusable swarm gate/merge prompt block) | [`dev/HOW-WE-WORK.md`](dev/HOW-WE-WORK.md#working-with-agents) ([swarm gate/merge discipline](dev/HOW-WE-WORK.md#gate-rebase-and-merge-discipline-for-swarms-and-orchestrators)) | convention |
| Native NVRAM layer: components, lifecycle, switches, measured scope, and which NVRAM doc is current | [`newworld-boot/NVRAM.md`](newworld-boot/NVRAM.md) (byte formats and contracts stay in the `NVRAM-*.md` docs it maps) | convention |
| Persistent format versions, magics, sidecars, and snapshot restore compatibility | [`dev/PERSISTENT-FORMATS.md`](dev/PERSISTENT-FORMATS.md) | `SheepShaver/tools/core/check_format_versions.py` (`test-tools-ci`) |
| What a user sees from PRAM/NVRAM (per-Mac setting, Duplicate, damaged store, reset) | [`../SheepShaver/docs/USER-HANDBOOK.md`](../SheepShaver/docs/USER-HANDBOOK.md#pram-and-nvram-settings) | convention |
| Prefs keys, user-facing per-run `NS_*` overrides, and runtime behavior users see (display, networking, SheepSSL, Guest Tools, shutdown) | [`../SheepShaver/docs/USER-HANDBOOK.md`](../SheepShaver/docs/USER-HANDBOOK.md) | convention |
| Exact `configure` command, compile cache, video backend (SDL3/SDL2) and VDE build notes | [`GETTING-STARTED.md`](GETTING-STARTED.md#configure-and-build) (`sheeplib/readiness.py` `CONFIGURE_REMEDY` mirrors the flags) | convention |
| Developer `NS_*` quick reference, RPC guest memory inspection, physical write observer usage | [`../SheepShaver/docs/DIAGNOSTICS.md`](../SheepShaver/docs/DIAGNOSTICS.md#developer-environment-variables-quick-reference) | convention |
| Benchmark quick commands and the Speedometer baseline | [`BENCHMARKS.md`](BENCHMARKS.md#quick-commands) | convention |

**"Convention" means no checker binds the row.** `tools/gates.sh docs` runs `check_doc_links.py`,
`check_no_conflict_markers.py`, `check_claim_references.py` and `check_recipes.py`; none of them checks ownership. The ownership checkers of the 2026-09 process
were archived and do not run ([#1394](https://github.com/khawkins98/NewSheep/issues/1394) restored only the address checker). If you want a row bound,
bind it to something that runs and change the entry; do not restore a name. The `NS_*` row shows
why: a hand-maintained index covered only part of the implementation and the facts scattered, so
it is now generated and checked.

## Reading a document's freshness

Many documents carry a `**Status:**` / `**Updated:**` header. These are maintained by hand and can
drift behind the document's real history.

**`git log -1 -- <path>` is authoritative for when a document last changed.** Read the header for
the author's *intent* — whether the document is meant to be current guidance, a stable reference,
or a historical record — and read git for the date. If you touch a document and the header claims
something no longer true, fix the header; that is cheaper than the next reader trusting it.

## Three conventions worth knowing

**Commit hashes before 2026-08-04 no longer resolve.** History was rewritten on that date to
strip AI-attribution trailers ([#491](https://github.com/khawkins98/NewSheep/issues/491)).
Content is byte-identical — verified tree-by-tree — but every SHA changed. Exactly **34 hash
citations across 9 documents** were broken; each affected document says so where it cites them.
Prefer `#NNN` issue and PR references, which remain valid.

**Not every hex string is a commit.** Most backticked hex in these documents is a guest address,
a register value, or a checksum — of 594 such tokens in the active docs, only 126 were ever
commit hashes. Do not bulk-edit them.

**Branch names in historical entries are labels, not live refs.** Documents and CHANGELOG entries
often name the branch a piece of work happened on. Stale branches are pruned periodically, so
roughly 14 such names in the active docs no longer resolve. They record *where* something was
done, not somewhere you can still check out; the issue and PR numbers beside them are the durable
pointer.

Website source, local preview, artwork credits, and manual Pages deployment: [website README](../website/README.md).

## Private development archive

**Maintainer access on request.** These links point into the private repository
`khawkins98/NewSheep`, which keeps campaign histories, design records and evidence ledgers that
are not in the public tree.

- **Archive (`docs/archive/`).** [`archive/2026-11/`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/README.md) indexes the
  November 2026 archival; [`archive/`](https://github.com/khawkins98/NewSheep/tree/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive) also holds the 2026-09 process freeze, whose
  surviving rules are in [`dev/HOW-WE-WORK.md`](dev/HOW-WE-WORK.md). Archived documents are
  **historical evidence, not current guidance**: when a finding still applies, move it into a
  live reference. A document is archived, kept rather than deleted so a refuted theory is not
  re-chased, once its owning issue closes and nothing active links to it.
- **Epicycle evidence.** [Reports](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/README.md) behind
  [the decision](planning/EPICYCLE-DECISION.md), including the
  [host-panic recovery record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-04-panic-recovery.md) that
  [`dev/AGENT-CONTEXT.md`](dev/AGENT-CONTEXT.md)'s Hypervisor.framework rule cites.
- **Design records.** [NewWorld RAM layout](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-16-RAM-LAYOUT.md) and the
  [Operation NewSheep charter](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/README.md) (decisions and research log).
- **Guest VM and lifecycle records.** The [guest VM state table](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1897-VM-OFF-VMOFFERR.md)
  ([#1897](https://github.com/khawkins98/NewSheep/issues/1897)) and the [VM-on shutdown abort](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2337-SHUTDOWN-ABORT.md) ([#2337](https://github.com/khawkins98/NewSheep/issues/2337)).
- **ATI display series ([#2825](https://github.com/khawkins98/NewSheep/issues/2825)–[#2845](https://github.com/khawkins98/NewSheep/issues/2845)).** [Host mode switch](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2825-ATI-HOST-MODE-SWITCH.md),
  [console resize confirmation](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2833-CONSOLE-RESIZE-CONFIRMATION.md),
  [resize query cost](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2835-ATI-RESIZE-QUERY-COST.md),
  [end-IRQ differential](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2835-ATI-END-IRQ-DIAGNOSTIC.md),
  [display choices](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2836-DISPLAY-CHOICES.md),
  [resolution chooser](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2836-RESOLUTION-CHOOSER.md),
  [PAINT stride alias](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2837-ATI-PAINT-STRIDE.md) and
  [completion defer](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/DISPLAY-COMPLETION-DEFER.md).
- **AltiVec.** [Semantics audit](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/ALTIVEC-SEMANTICS-AUDIT.md) ([#3088](https://github.com/khawkins98/NewSheep/issues/3088)) and
  [nativisation receipts](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I3239-ALTIVEC-NATIVISATION.md) ([#3239](https://github.com/khawkins98/NewSheep/issues/3239)).
- **Evidence ledgers and parked proposals.** [Performance campaigns before the public
  import](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md), [installer performance and golden status](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/INSTALLER-PERFORMANCE-AND-GOLDEN-STATUS-20261008.md)
  (2026-10-08), [68k acceleration findings](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/2026-11-15-68k-cost-findings.md)
  and [translated JIT reuse findings](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/2026-11-18-translated-reuse-findings.md)
  ([#3083](https://github.com/khawkins98/NewSheep/issues/3083)), each with its conditions for reconsideration.
