# SheepStation OS 9.3: Resilience, Unification, & Host-Assisted Safety

> **Status:** Proposed milestone specification (docs-only; `UNMEASURED`; post-red-team revision; synced with locked product direction 2026-12-30)
> **Created:** 2026-12-29
> **Parent:** [`README.md`](README.md) · **Feature-specific spikes** Spike 1 (`G93-3`, deferred behind `#329`), Spike 2 (`G93-4`, passed), and Spike 3 (`G93-5`, active) in [`RISKS-AND-RED-TEAM-LEDGER.md`](RISKS-AND-RED-TEAM-LEDGER.md#5-mandatory-pre-commitment-spikes)

## 1. Release Objective

SheepStation OS 9.3 upgrades an existing Mac OS 9.2.2 system or provisions a new
Mac through the Setup Wizard's 3-tier experience selector. For existing 9.2.2
users, **"Clone & Upgrade to OS 9.3..."** keeps the original Mac untouched as a
backup while upgrading a new `enhanced` clone, preserving applications, settings
and documents without reinstalling Mac OS. In-place OS downgrades are not
supported; users copy or clone before upgrading.

**OS 9.3 Beta 1** ships on one unified, OS-detecting forward-only **SheepStation
Upgrade Disc** (`SheepPkg v2`) carrying **`SheepBatchImage`**, with Guest Tools
17 staged as a separate disc. Start with the
[first milestone](README.md#first-milestone-and-issue-ownership). The
compatibility goal is unchanged. Only measured applications and arms can qualify.
`#329` (Core99 single-G4 boot) is unblocked; **Spike 1 (`G93-3`) is deferred
behind `#329`** so it does not compete for `kpx_cpu/` or MMU hot paths.
**Spike 2 (`G93-4`)** has passed. **Spike 3 (`G93-5`)** remains an active research track
that gates its own experiments rather than offline installation.

[9.3 tracker #333](https://github.com/khawkins98/SheepStation/issues/333).
The installer can use SheepCount while the converter is in development.
Numbers refer to SheepStation issues unless marked Apps.

```mermaid
flowchart TD
    Build["Apps 47<br/>PowerPC Rust build"] --> Kit["Apps 48<br/>SheepKit bindings"]
    Kit --> App["Apps 49<br/>Batch converter"]
    App --> Native["324 · Verify on one guest CPU"]
    Count["SheepCount<br/>Existing C app"] --> Trial["330 · Signed install trial"]
    Flag["328 · Enhanced setting"] --> Admit["Verify package admission<br/>and recovery"]
    Trial --> Admit
    Native --> Ship["Install the qualified converter<br/>Restart, use and remove it"]
    Admit --> Ship
    Clone["331 · Cold-boot a private copy"] --> Spare["Spare Mac preview"]
    classDef goal fill:#def5ec,stroke:#16735b,color:#123d32,stroke-width:2px
    class Ship,Spare goal
```

## 2. Engine Prerequisites (SheepStation `enhanced` Profile)

Source paths below are relative to `SheepShaver/src` unless otherwise indicated.

### 2.1 Stage S1: `faithful` vs. `enhanced` Profile Selector, Wizard & Clone & Upgrade
- [#328](https://github.com/khawkins98/SheepStation/issues/328) (landed on `main`) resolves the per-Mac `machine_capability` once through `MachineConfigResolve` and `MachineConfigInit`, defaulting absent or malformed settings to `faithful` and refusing enhancement on `oldworld` and `newclassic` profiles.
- Implement and preserve the profile split specified in [`MACHINE-LAYER-PLAN.md §8`](../MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked):
  - `faithful`: pristine `v02.28` ROM, untouched timing complex, byte-identical boot signatures (used for stock Classic Mac OS 9.2.2 and all QEMU differential/oracle runs).
  - `enhanced`: per-Mac capability for SheepStation OS that admits upgrade packages while **leaving Lane A (Hybrid), Lane B (WebView), UnClassic, MCP automation, and folder sharing strictly opt-in and default-OFF**.
- **New-Mac Setup Wizard 3-Tier Experience Selector:** New Macs created via the Setup Wizard default to **SheepStation OS 9.3 (`enhanced`)** on step 0 (`Select a Setup Method`), alongside **Classic Mac OS 9.2.2 (`faithful`)** and **Older Classic Mac OS 8.6 / 9.0 (Legacy / OldWorld, `faithful`)**. Hybrid, WebView, MCP, and folder sharing remain opt-in and off regardless of tier.
- **Fail-closed defaults for non-wizard and legacy paths:** Existing Macs omitting `machine_capability`, CLI `sheep boot`, `make e2e`, direct `./SheepShaver`, `oldworld`, `newclassic`, missing or malformed prefs or env (`NS_MACHINE_CAPABILITY`), and legacy v1 snapshots continue defaulting and failing closed to `faithful`.
- **Settings toggle and "Clone & Upgrade to OS 9.3...":** Settings exposes a stopped-only `machine_capability` toggle (toggling back to `faithful` disables enhanced host options without deleting guest files, and refuses incompatible snapshots). A **"Clone & Upgrade to OS 9.3..."** action lets existing 9.2.2 users keep their original Mac untouched as a backup while upgrading a new `enhanced` clone. Do not support in-place OS downgrades (users copy or clone before upgrading).
- **Keep the CPU experiment independent.** Neither installing the upgrade nor selecting `enhanced` publishes the Core99 contract. Require a separate lab opt-in, default off. Until topology compatibility is proven, refuse suspend and restore for that experiment before touching storage. Test normal enhanced and faithful boots as separate controls.
- **VERIFIED source.** `include/machine_profile.h` distinguishes paravirtual, NewWorld and New Classic with an orthogonal `machine_capability` on NewWorld. Preserve the existing snapshot machine name, check upgrade compatibility separately before preparing overlays, and treat old saves as `faithful` for this capability. Selecting `faithful` cannot uninstall guest files.
- **ROM identity policy (`ns_guest_vm.h`):** Keep `TrampolineLoaderActiveRomIsExactV0228()` strict on `faithful`. Require an authentic user-supplied `v02.28` ROM as the base on `enhanced` too; never redistribute modified ROM binaries.

### 2.2 Guest Write-Boundary & MMU-Permission Edge Audit
- **VERIFIED source.** `vm_guest_buffer_host_access_ex(..., VMGB_ACCESS_WRITE)` is **already wired** to `vmgb_hle_span_precheck_access` -> `guest_xlate_hle_resolve_flat(..., true, ...)` -> `guest_tlb_flat_page_resolve_and_dirty()` (`SheepShaver/src/machine/vm_guest_buffer.cpp:504-525, 616-625`, `ppc-execute.cpp:8888-8935`).
- **Required before guard experiments.** Audit and close the pass-through edges when `!ns_xlate_hle_scope` / off-thread (`ppc-execute.cpp:8890-8893`), `translate_span()` fallback (`vm_guest_buffer.cpp:556`), and non-`vmgb` host writers (`OpenGLSpike`, `NQD`, `UnClassic`) so no host service can silently write through a read-only or guard-protected guest page.

### 2.3 Media and suspension

Use [the existing optical path and recovery contract](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#22-solving-ata-slot-1-contention-correctly).
Spike 3 tests transient depot media separately. Keep service snapshot refusals until
[replay and loss handling](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#4-solving-the-snapshot--hibernate-blocking-gap-honest-boundaries) pass.

## 3. Guest & Host-Assisted System Deliverables

All guest extensions use the proven clean-room Retro68 dual-arch `INIT` + embedded PPC PEF pattern (`hibernate-init`, `pointer-init`, `webcam-vdig`), gated by `'SHST'`/`'Baah'`.

### 3.1 SheepWatchdog liveness and cooperative cancellation

Red-team analysis (`RISKS-AND-RED-TEAM-LEDGER.md` F5) proved why a pure in-guest `MPCreateTask` cannot implement a safe Force Quit dialog on Mac OS 9.2.2: MP tasks cannot call Toolbox/QuickDraw/EventManager, cannot run at all when Blue hangs with `MSR[EE]=0` on 1 vCPU, and cannot safely hijack Blue's PC mid-Toolbox trap.

**Recommendation.** Show the host's last observed progress, foreground process and
age of each sample. A missed WaitNextEvent heartbeat also describes healthy filtering,
modal work and I/O. Use host monotonic time and distinguish missing evidence from a
stopped guest. Offer a cooperative quit, wait or recovery from a known checkpoint.
Label destructive VM stop explicitly. Never promise a clean Restart from a wedged CPU.

**Proposed second heartbeat, UNMEASURED.** Have a preemptive task wake
periodically, count once and block again. Measure idle cost. Score only fresh
samples from both registered producers in the same boot, outside pause and
restore. Missing or stale telemetry means unknown.

| Application | Task | What the samples tell us | What to offer |
|---|---|---|---|
| Moving | Moving | Both made progress | No intervention |
| Stopped | Moving | The app may be busy or stuck | Wait or request cancellation |
| Moving | Stopped | The task or its reporting path needs investigation | Keep working |
| Stopped | Stopped | Neither advanced. The cause is unknown. | Check host and guest progress before offering recovery |

[Spike A](RISKS-AND-RED-TEAM-LEDGER.md#spike-a-modern-languages-and-containment-in-the-guest)
saw events during computation. Test the other cases in Spike 2.

**VERIFIED source.** `kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp:1271-1324` describes
a default-off link policy covering backward and unknown-owner edges as well as self
loops. It does not asynchronously unwind already chained execution. Returning to the
PPC dispatcher does not establish a safe 68k boundary. `r24` is a fetch pointer
([observation limits](../../dev/AGENT-CONTEXT.md#address-and-execution-facts)).

**SUSPECTED.** Matching IPL, EE, A5, zone and visible frames cannot rule out every
held lock or callback. Defer forced termination. Only investigate opt-in guest code
that explicitly reaches an application-owned cancellation point. No host PC rewrite
or nested Toolbox invocation. Spike 2 must distinguish detection from recovery.

### 3.2 SheepEnforcer diagnostics (Spike 1, deferred behind `#329`)

**Deferred behind `#329`; developer tool only.** Spike 1 (`G93-3`) is deferred behind
[one-CPU Core99 integration #329](https://github.com/khawkins98/SheepStation/issues/329)
so it does not compete for `kpx_cpu/` or MMU hot paths while `#329` is unblocked
(Spike 2 has passed; Spike 3 remains an active research track). New apps get containment from
[modules](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#20-contained-modules-first).

- **VERIFIED arithmetic.** Subtracting 4096 preserves misalignment. A 256 KiB map
  covers two bits per 4 KiB EA page, excluding ownership metadata. Neither calculation
  establishes an empty page. Read back the limit, require a whole aligned unused
  page above the exclusive heap end and below a verified stack floor, and invalidate
  on growth, ownership change, relaunch and restore. Test a stack jump over the guard.
- **VERIFIED source.** The Tier 1 leaf can refill from the C TLB and return a
  contiguous straddle without JIT insertion (`ns_xlate_jit_leaf.c:134-155,187-213`
  in the directory above). Suppressing one JIT entry misses this path. Begin with
  enhanced-only checked accesses, then prove both pages, fetch, aliases, HLE and
  DMA provenance before caching permissions. Supervisor mode alone does not identify
  a pager write. Preserve legitimate page-in and dirty bits. Leave Blue low memory intact.
- **UNMEASURED.** File-backed code ownership, false positives and cost. Start with
  host diagnostics only. Never suppress genuine transient DSErrCode transitions or
  treat an observer receipt as proof of containment.

### 3.3 SheepMonitor and secondary zones

**Recommendation.** Start with read-only advice on the next launch. Report observed
pressure and the actual SIZE resources. Do not silently edit a resource fork or
assume every binary uses ID -1. Keep automatic allocation redirection out of 9.3.

**VERIFIED specification and source.** [Inside Macintosh, Memory, multiple zones](https://www.vintageapple.org/inside_r/pdf/Memory_1992.pdf#page=116)
describes subzones in locked temporary memory. CompactMem and PurgeMem operate on the
current heap. `emul_op.cpp:3015-3053` explicitly saves, selects, purges and restores
a zone. Owning-zone lookup does not imply a failed allocation retries in another
zone. A child zone can compete for the same scarce temporary memory.

**UNMEASURED on 9.2.2.** For an SDK-only trial, lock a nonpurgeable parent for
the entire child lifetime, account for headers, trailer and master pointers,
restore TheZone on every exit and leave ApplZone unchanged. Check zone linkage
before and after disposal, HandleZone/PtrZone, cross-zone resize and free, grow
callbacks, compaction, purgeable and locked sentinels in both zones, parent
exhaustion, exit and relaunch. Release all children before the parent. Reject
stale links, moved parent, sibling damage or dependence on implicit cleanup.

**Defer the high EA.** [The map](../../newworld-boot/memory-map.md) and
`include/dev_pci_config.h:176-229` place the static ROM, arena/KDP and display BAR
bases elsewhere (including ATI at 0x80000000). They do not reserve 0x70000000.
Live BAT, HTAB, FlatPageList and device overlap for a whole requested span is
UNMEASURED. An eager aperture can precede guest translation and the straddle
check (`kpx_cpu/guest_data_mmu_live.cpp:3215-3236`). A fallback can lose to a
later guest mapping. Neither a host mapping nor adding a VMGB region
(`machine/vm_guest_buffer.cpp:496-561`) proves guest ownership, paging,
dirty tracking, HLE access or snapshot coverage.

### 3.4 Upgrade Disc

[#330](https://github.com/khawkins98/SheepStation/issues/330) landed signed `SheepPkg v2`
manifest verification, install, removal, and write-ahead journal recovery using the existing
SheepCount app as a trial payload. Pin the Apps revision and verify both forks.
Use the [SheepMonitor trial](../../dev/SOFTWARE-UPDATE.md) as a rollback
reference. Keep its results separate from signed-disc acceptance.
Classify the Guest Tools manifest by install, run and interactive actions. Keep certificate trust, Hosted OpenGL and service activation separate.

For release delivery, assemble one unified **SheepStation Upgrade Disc** (`SheepPkg v2`) that:

- **Defaults to release-pinned SHA-256 for OS 9.3 Beta 1** (`verify_and_pin_pinned_upgrade_disc`, zero private keys required), keeping ECDSA P-256 detached signing and the persistent trust store optional for future standalone out-of-band discs.
- **Detects the guest's current OS or SheepStation OS version** (`9.2.2`, `9.3`, and schema-ready for `9.5` and `9.6`).
- **Offers forward-only upgrades** from any earlier supported version to a newer upgrade version, refusing in-place OS downgrades and pointing users to Clone/Duplicate instead.
- **Provides clean hooks and catalog structure** for Guest Tools installation alongside OS upgrade payloads and native Rust apps.
- **Ships OS 9.3 Beta 1 carrying `SheepBatchImage`**, with Guest Tools 17 staged as a separate disc.

### 3.5 Guest development on one G4

[SheepStation #324](https://github.com/khawkins98/SheepStation/issues/324)
qualifies the [Apps SDK and converter](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#5-guest-sdk-ownership-and-handoff)
on a single emulated G4. **VERIFIED in [Spike A](RISKS-AND-RED-TEAM-LEDGER.md#spike-a-modern-languages-and-containment-in-the-guest).**
A Rust filter ran on 9.2.2 while the app processed events. A reproducible Apps
build and the full converter workflow remain **UNMEASURED**.

- **First app.** Choose one input and output format. Select pictures and a
  destination, watch progress, cancel and retry. Follow the [Apps utility
  conventions](https://github.com/khawkins98/SheepStation-Apps/blob/main/docs/development.md#boundaries).
  Isolate the filter in a local `#![no_std]` crate with caller-owned slices
  and explicit dimensions, stride and byte order. Evaluate SheepPhoto reuse.
  Keep UI, allocation and worker control outside the filter.
- **Structure.** The app thread owns Toolbox UI, Handles, files and drawing.
  Workers get owned buffers that outlive the job, and return results by message.
  Cancel native jobs cooperatively between tiles. Keep the event loop running
  until each worker's termination notification arrives. Only then reclaim its
  buffers or quit. Write a new temporary file and publish it only on success.
  Cancellation must preserve both inputs and existing outputs.
- **Edit and run.** Measure a ten-second target for an optional development
  cycle using a private scratch share. For acceptance, disable host folder
  sharing, Hybrid, WebView and networking. Launch the Apps build from Finder.
- **One CPU.** Compare UI progress with workers enabled and disabled. Measure
  responsiveness separately from parallel throughput.

Begin [dual G4 step 1](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#42-guest-smp-milestones)
during 9.3 without making it a prerequisite for the Upgrade Disc. Both boot stalls now have
[known causes](RISKS-AND-RED-TEAM-LEDGER.md#follow-up-boot-stalls-resolved-and-modules-cancelled).

### 3.6 Spare Mac preview

[#331](https://github.com/khawkins98/SheepStation/issues/331) starts with
a cold boot of a stopped, clean source cloned under an exclusive lease.
Refuse suspended or shared writable storage. Give the copy a new identity,
private disks, directory, prefs, NVRAM, leases and RPC discovery. Disable
networking, automation and inherited host integrations. Use a document already
on the copy. Postpone file handoff and warm restore.

**UNMEASURED.** Test interrupted cloning, independent simultaneous edits,
a controlled failure of the copy, original guest progress and endpoint cleanup.
Verify the original document remains unchanged. This preview isolates writes,
with no sandbox claim.
Follow the [9.6 storage rules](RELEASE-9.6-MODERN-CLASSIC-CONTINUATION.md#21-multi-process-blue-sandboxes-safe-legacy-isolation).
Never share a writable disk. Ask before discarding a changed copy.

## 4. Verification & Acceptance Criteria (Host-Observed Witnesses)

Per [`docs/dev/HOW-WE-WORK.md`](../../dev/HOW-WE-WORK.md), **cooperative guest replies are never gate verdicts**. Every gate below requires deterministic host-observed witnesses (`UI_SNAPSHOT`, `CONSOLE_FRAME`, `DSErrCode [$AF0]`, `ss-screen-verdict.py`, `ss-fastpath.py`, full 3-part boot verdict, or explicit `NS_TESTBENCH=1` exit codes `200+N`):

| Gate | Test Harness & Controls | Host-Observed Pass Criterion |
|---|---|---|
| **G93-1: Faithful Non-Regression** | Standard `make e2e` + `tools/gates.sh` + `[READY-WORK]` / `ri_instructions` on `faithful` profile | 0 regressions; `ss-fastpath.py` unchanged; byte-identical boot signature; `dserr=0000/ffff`; clean `POWERDOWN` |
| **G93-2 Signed install and recovery** | SheepCount on a private clone, restart without media, remove and interrupt each commit step. Repeat with the qualified converter for release. | Refuse malformed media before insertion. Inspect both forks and Finder metadata offline without mounting. Observe an installed SheepCount increment or a fresh converter output, preserved user edits and original, and a clean three-part verdict. |
| **G93-7a SDK fixture** | Reject by-value aggregate bindings at build time. Check pointer layouts, mixed scalar arguments and return conventions. Boot a dedicated ABI and filter test with serial, task, C reference and intentionally wrong output controls. | Match the nonce, report and process exit (`200+N`). Require `rc=0` and equal output on positives. Detect the wrong output. Record engine and fixture hashes, actual VM state and fast-path evidence. |
| **G93-7b App lifecycle** | Separate normal boot, tasks enabled and disabled on separate runs. Exercise low memory, 100 cancellations, quit during work, relaunch, conversion and guest shutdown. | Observe progress and completed work on the host. Check output against the reference offline, inputs and cancelled destinations unchanged, and no outstanding jobs or owned buffers after draining. Require the clean three-part verdict. |
| **G93-3 Guard research (deferred behind `#329`)** | Aligned and misaligned limits, warm C/JIT hits, second-page-only watch, HLE and pager cases | Reject unsafe arming. Observe each fault before modification, valid page-in, accurate attribution or explicit unknown, no forged recovery. |
| **G93-4 Watchdog research** | PPC and DR spins, disabled interrupts, mid-Toolbox and healthy busy controls | Host UI stays responsive. Unknown or unsafe state never forces an exit. Score cooperative cancellations separately. |
| **G93-5 Deferred replay** | Repeat and race restores, fail save, revoke consent | Ordered distinct reservations, fresh instances and enabled agent nonces, old tokens refused, no orphan resources, blocked services still refused. |
| **G93-6: Period App Compatibility Soak** | [`MACOS9-STRESS-WORKLOADS.md`](../../dev/MACOS9-STRESS-WORKLOADS.md) (Photoshop 7, Speedometer 4.02, CINEBENCH 2003, AppleWorks 6, Netscape/IE5 + SheepSSL, Hosted OpenGL) on `enhanced` + 9.3 | Zero new crashes, zero visual corruption, clean 3-part boot/shutdown verdicts |

## 5. Qualification order

For G93-7, require matching executable hashes from the maintainer's Mac and from a clean clone on a
machine the maintainer does not control. **Proposed, awaiting a maintainer decision:** a GitHub-hosted
runner of the declared host platform counts as that machine. Link with the Retro68 image pinned by digest. A match shows that this source and these tools
give the recorded file. It does not vouch for the shared compilers. Report cross-platform
parity separately. Compare both forks with the Apps record and reject altered or stale
inputs. Link both revisions and the separate G93-7a and G93-7b results from
[the tracker](https://github.com/khawkins98/SheepStation/issues/324).

Run G93-7 and the SheepCount trial of G93-2 independently (`#328` and the `#330`
SheepCount install/recovery foundation have landed on `main`). Require G93-1 and tested enhanced admission
for integration. Repeat G93-2 with the accepted **`SheepBatchImage`** converter on the unified Upgrade Disc and run G93-6 before
broad release. Qualify replacement packages separately. G93-3 (deferred behind `#329`), G93-4, and G93-5
are separate, conditional research gates. Follow the [ledger](RISKS-AND-RED-TEAM-LEDGER.md#5-mandatory-pre-commitment-spikes)
for the arm and evidence requirements.

**Why G93-7 needs separate boots, VERIFIED source.** An accepted report calls
`RequestHostForceQuit()` in [emul_op.cpp:4025-4031](../../../SheepShaver/src/emul_op.cpp).
It ends the fixture run. Only the normal app run can establish clean guest shutdown.
