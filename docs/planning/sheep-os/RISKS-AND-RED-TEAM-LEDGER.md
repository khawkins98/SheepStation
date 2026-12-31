# SheepStation OS Risks, Adversarial Red-Team Ledger, & Mandatory Spikes

> **Status** Original reviews at `d7321a484`. [Independent review and offline receipts](#6-independent-review-and-offline-receipts) at `fd850131f`. [Second independent review with live guest spikes](#7-second-independent-review-and-live-guest-spikes) at `2b2e523ce`, with [follow-up experiments](#follow-up-boot-stalls-resolved-and-modules-cancelled) at `a08014a96`. [Third review](#8-third-review-spike-wave-of-31-december-2026) at `f91d700cb`.
> **Publication scope** Short revision IDs identify the original research checkouts. Local research commits, fixture sources, experimental patches and receipt files are outside this branch. Sections 6 to 8 report the observations and their limits.
> **Parent:** [`README.md`](README.md)

Sections 1 and 1b preserve the earlier proposals as history (SUSPECTED unless independently verified below). Sections 2 through 7 and the release pages govern new work, and the later section wins where they differ. Section 8's verdicts are recommendations unless a row says the maintainer decided it. They do not override the release pages. Spikes 2 and 3 have passed. No other mandatory spike has.

---

## 1. Critical Technical Findings Ledger (F1–F9)

| ID | Affected Tier | Earlier finding | Current disposition |
|---|---|---|---|
| **F1** | `9.5` | `0xfe67` depends on the Blue 68k bridge. | See 9.5 §2.3 for native dispatch and the faithful trap contract. |
| **F2** | `9.5` | **`MPCreateTask` cannot bind `AddressSpaceID`; `FlatPageList` & `guest_tlb` lack VSID:** Public `<Multiprocessing.h>` `MPCreateTask` always runs in `kCurrentAddressSpaceID` (Blue). Both `ptch 420` and `guest_tlb_flat_page_resolve_and_dirty()` (`guest_tlb.h:250-322`) assume one flat `FlatPageList` (`KDP+0x6b0`) with zero `VSID` dimension, and downstream JIT caches (`ns_xlate_jit_tlb`, `s_xl_fc`, block chaining) have no VSID bits (`C5`). | Separate NK2 and host-domain trials. Neither is a fallback for the other. |
| **F3** | `9.3` | Blue low memory has live vectors and Toolbox globals. Guest page permissions must survive paging. | Keep page zero mapped. Reopen guards only after the alignment and access-path tests in Spike 1. |
| **F4** | `9.3` | **`SheepDynamicMem` breaks `[Heap↑ ... ↓Stack \| A5]` layout & `VMLogicalPages`:** Classic Mac OS puts live Stack (`A7`) and `A5` World at the TOP of every app partition, so heaps cannot grow upward past them. Inserting 64–128 MiB sparse apertures also breaks fixed-size `FlatPageList` (`VMLogicalPages`) and contiguous `ProcessMgrZone` / `TempMem`. | Keep the Advisor read-only. See C4 for the limited SDK experiment. |
| **F5** | `9.3` | **In-guest `MPCreateTask` watchdog cannot draw Force Quit UI, catch `MSR[EE]=0`, or unwind mid-Toolbox:** MP tasks cannot call Toolbox/QuickDraw/EventManager, never run on `CpuCount=1` if Blue hangs with `MSR[EE]=0`, and cannot safely inject `ExitToShell` inside Toolbox locks or non-zero IPL. | Monitor first. See Spike 2 for the limits of cooperative cancellation. |
| **F6** | Parallel | Singleton CPU state, JIT tables, inline and interpreter reservations, OpenPIC and cache invalidation all need review. | Keep SMP independent. See Spike 5. The register-layout blocker is fixed in a draft, [#399](https://github.com/khawkins98/SheepStation/pull/399). |
| **F7** | `9.5` | Period Carbon imports exceed the original API estimate. Static counts alone cannot determine runtime coverage. | Keep period apps in Blue. The fixed budget is retired. Use [Spike 6](#period-app-imports-spike-6-static-half) for context and grow the [native API](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#22-candidate-sheepos-native-api-backlog) from observed needs. |
| **F8** | `9.6` | **Shared-HFS+ / in-process Multi-Blue corrupts B-trees & violates `AGENTS.md` §3:** Two live Mac OS 9 kernels cannot share a writable HFS+ startup disk; block-level CoW overlays isolate saved files; in-process multi-instancing collides with `NATMEM_OFFSET` / globals. | Use private worker disks. See the 9.6 storage and timing review. |
| **F9** | `9.3` | **Codebase drift errors (`VMGB_ACCESS_WRITE` & "ATA device 2"):** `VMGB_ACCESS_WRITE` -> `guest_tlb_flat_page_resolve_and_dirty()` is already wired (`vm_guest_buffer.cpp:504-525`, `ppc-execute.cpp:8888-8935`); ATA-3/IDE (`ata-3@20000`) supports only Master (`@0`) and Slave (`@1`), not device 2. | Keep the write audit. Spike 3 separates live media from restore. |

---

## 1b. Second-Opinion (Carbon) Audit Findings & Workarounds (C1–C7)

An independent **Gemini Carbon** architectural review audited the post-red-team drafts against live C++/JIT/USB/snapshot code, uncovering 7 subtle traps in the first red-team's fixes and 6 concrete engineering workarounds:

| ID | Issue Caught / Workaround Found | Current disposition |
|---|---|---|
| **C1** | **`usb_mass_storage.cpp` does not mount or eject on Mac OS 9 today** (`USB-OHCI.md:62-67` measured `configured=0, cbw=0`; stalls `GET_DESCRIPTOR(STRING)` and `CLEAR_FEATURE(ENDPOINT_HALT)`; returns `SENSE_ILLEGAL` on `0x1b`/`0x1e` eject). | The live multi-drive path and one-drive restore have different contracts. See §6. |
| **C2** | **Path A `SheepEnforcer` Coherent VM-on traps:** `emit_xlate_fast_hit()` bypasses C++ `guest_xlate`; `ptch 420` demand-paging `.text` writes via DMA/`MSR[PR]=0`; relocatable handle code moves; stale partition watchpoints across app exit; 68k DR PCs (`0x6806xxxx`). | The original proposal missed misalignment, C TLB refill and straddles. See 9.3 §3.2. |
| **C3** | **`SheepWatchdog` & `G93-3` hazards:** 68k DR tight loops omit `spcflags` poll and self-chain; safe-point check missed `TheZone == ApplZone` & stack backchains; manual `CloseWindow` before `_ExitToShell` re-hangs in `WDEF`; `G93-3` `[$AF0]` conflicts with `ss-screen-verdict.py` `BOMB` veto. | A link policy does not prove a safe unwind. Defer forced termination. |
| **C4** | Proposed secondary heap zones as an overflow allocator. | Study only explicit ownership of a locked temporary subzone. No general allocation hooks or unreserved high EA. |
| **C5** | VSID-less downstream caches, MMIO lock rank and proposed task-keyed protection. | Protect all translation paths, including cached grants. The native opcode is transport only. |
| **C6** | Fresh processes start the local epoch at 1. Repeated restores can reuse identities. | Persist the chosen reservation itself. The original post-increment formula can repeat an epoch. |
| **C7** | RSTATE-relative tables, per-vCPU code caches and private Classic workers. | Encoding verified offline only. See §6 and the 9.6 restore evidence. |

---

## 2. Non-Negotiable Security & Trust-Boundary Invariants

1. **`enhanced` never auto-enables host capability lanes:** Turning on `enhanced` (including the Setup Wizard default for new Macs) must keep `hybrid.enabled`, `webview.enabled`, `allow_mcp_automation`, `unclassic`, and folder sharing **default OFF** in their independent host JSON stores (`HOST-SERVICE-ARCHITECTURE.md`). Existing Macs omitting `machine_capability`, CLI `sheep boot`, `make e2e`, direct `./SheepShaver`, `oldworld`, `newclassic`, missing or malformed prefs or env, and legacy v1 snapshots fail closed to `faithful`.
2. **Zero user-callable supervisor backdoors:** Never expose an arbitrary page-table or `FlatPageList` write trap to user-mode guest code (it would destroy 9.5 process isolation).
3. **Out-of-process Seatbelt sandbox for untrusted media decode:** Any 9.6 QuickTime codec bridge (`VideoToolbox` / `FFmpeg`) **must** run in a Seatbelt-sandboxed helper with no user-file or network access (Lane A's spawn path; `HostUnixHelperSession` applies no sandbox) (never in-process inside `SheepShaver`).
4. **Out-of-process egress firewall for `SheepNet` TLS 1.3:** Must block loopback, RFC1918, link-local and metadata endpoints, and the IPv6 forms that wrap them (NAT64, 6to4, Teredo), which the `UnClassic` list allows today because its guest is IPv4 only. DNS tunneling is not blocked by either.
5. **SheepPkg v2.** Verify the [detached P-256 manifest](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#23-unified-package-format-sheeppkg-v2--host-verified-trust) on the host before staging or insertion. Keep package trust independent of Hybrid, app updates and guest receipts. Enforce forward-only OS upgrades on the unified Upgrade Disc (`9.2.2`, `9.3`, schema-ready for `9.5`/`9.6`); refuse in-place OS downgrades and point users to Clone/Duplicate (or "Clone & Upgrade to OS 9.3...") instead.
6. **Snapshot replay.** Follow the [service lifecycle contract](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#4-solving-the-snapshot--hibernate-blocking-gap-honest-boundaries). Reserve epochs durably, reject prior sessions and retain existing blockers until each service is qualified.
7. **Strict `faithful` isolation & host-observed gate verdicts:** Every `enhanced` PR must pass `faithful` non-regression (`[READY-WORK]`, `ri_instructions`, `ss-fastpath.py`, 3-part boot verdict). Cooperative Guest Agent replies are **never** gate verdicts (`HOW-WE-WORK.md`).

---

## 3. Legal, Trademark, & Clean-Room Guardrails

- **Release identity.** Use **SheepStation OS 9.3** (*System Upgrade for Mac OS 9.2.2*), followed by **SheepStation OS 9.5** and **SheepStation OS 9.6**. Identify SheepStation as the project behind the upgrade. All UI assets, icons and copy must be original.
- **Zero Apple bytes & no redistributed modified ROMs:** Never commit or ship Apple ROMs, `tbxi`-rebuilt ROMs, Apple `CarbonLib`, or `Universal Interfaces` headers verbatim.
- **Clean-room & license discipline for the Apps SDK:** Declare the explicit open-source license upfront (consistent with `package-release.py`'s GPLv2 dylib checks), ban references to leaked/non-public Apple source, and cite public Apple specs (*Inside Macintosh*, *Mac OS Runtime Architectures*, *Carbon Specification*) for ABI definitions.

---

## 4. Honest Buildability Triage

| Priority Bucket | Scope | Estimate / Guidance |
|---|---|---|
| **Build first** | Native app, engine prerequisites, SheepCount installation and Spare Mac preview in parallel | [Issue ownership and dependencies](README.md#first-milestone-and-issue-ownership) |
| **Next** | [Contained modules](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#20-contained-modules-first), one-CPU Core99 integration, host liveness with two heartbeats, read-only memory advice | Build on behaviour already observed on 9.2.2 |
| **Research only** | Two guest CPUs, then concurrent guest CPUs. Service replay, temporary depot, seamless windows, sandboxed helpers | No automatic fallbacks or launch-time promise |
| **Demoted** | Page-table isolation for native PPC apps (Spike 4), the native hypercall, the compositing window server | Reopen when an app needs raw PPC code that contained modules cannot run |
| **Developer diagnostic only (deferred behind `#329`)** | Guard pages (Spike 1, deferred behind `#329` so it does not compete for `kpx_cpu/` or MMU hot paths), explicit temporary zones, cooperative cancellation | Never a user-facing safety promise |
| **Cut / Deferred Indefinitely** | Period-app `SheepCarbon` outside Blue, `SheepDynamicMem` sparse apertures, NULL page-0 unmapping in Blue, shared-HFS+ in-process Multi-Blue, zero-Apple-media boot | Do not schedule |

---

## 5. Mandatory Pre-Commitment Spikes

No production code for the corresponding subsystem may start until its pre-commitment spike lands with measured receipts:

| Spike | Target | Method (2–5 Days Max) | Explicit Pass / Kill Criterion |
|---|---|---|---|
| **Spike 1** | Guard diagnostics (`G93-3`, **deferred behind `#329`**) | Verify an empty aligned page, arm after warming C and JIT translations, exercise aliases, straddles, HLE, DMA, page-in, exit and reuse. | **Deferred behind `#329`** so it does not compete for `kpx_cpu/` or MMU hot paths while `#329` is unblocked. Kill on stale grants, partial writes, false pager faults or ownership ambiguity. Require faithful parity and trustworthy PC attribution. |
| **Spike 2** | Liveness and cancellation (`G93-4`, **PASS**, `#365`) | Compare PPC and DR spins with EE off, mid-Toolbox, healthy compute and modal controls. Test 10 consecutive voluntary cancellations per supported lane. | **PASS** on `newworld-native-product-v0228` (`enhanced` and `faithful`, Coherent VM-on, 1 CPU): `10/10` clean voluntary returns (`Esc` / `Cmd-.`) per lane (`Serial`, `MPCreateTask`), clean Finder shutdowns (`powerdown=True`, `dserr=clean`, `[JIT-FASTPATH] state=LIVE`), `0` false-positive hang classifications across `AltiVec Fractal Carbon`, missing-WNE compute, modal alerts, menus, and `Delay`, `[CLASSIC-WATCH]` `HangState` trigger/recovery on 13s `MSR[EE]=0`, PowerOpen stack symbolization (`pef_traceback_scan.py`), and `68k_dr_arena` blind-spot isolation (`force_quit_recommended=False`). Forced guest-process termination remains rejected (`F5`, `C3`). |
| **Spike 3** | Concurrent depot (`G93-5`, **PASS with notes**, `#366`) | With ATA master and slave occupied, Work mounted and ExtFS on/off, attach immutable depot, read known forks, refuse write and busy detach, verify suspend refusal, detach and repeat across Restart. | Require VCB and readback, intact Work and ATA, successful Work-only save/restore after detach. Otherwise keep optical delivery. Simultaneous two-volume save remains deferred. **PASS** on 30 December 2026 (`v02.28`, `enhanced`, ExtFS on and off, clean and unexpected Restart, Work-only restore). Two hangs need a guard before product use: a disc inserted before Work has mounted hung in 2 of 2 tries, and a detach sent straight after an app launch hung once. Waiting avoided both. |
| **Spike 4** | Isolation | Run [two independent trials](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#21-two-independent-isolation-hypotheses-spike-4) for NK2 spaces and host domains. | Require unique lifetime, denied cross-domain reads, writes and fetches, correct guest faults and intact siblings across every transition. **Demoted.** Contained modules now carry the 9.5 goal, so this spike blocks only native PPC protection. |
| **Spike 5** | SMP JIT TLB Cost (`SMP`) | Prototype fixed 4 KiB-aligned `RSTATE`-relative `ns_xlate_jit_tlb` + `s_xl_fc` (`ADD X13, X20, #off, LSL #12`) and `RSTATE`-based `fetch_epoch` on 1 vCPU; run interleaved `C,T,C,T` `[READY-WORK]` + `ri_instructions` on `faithful` 9.2.2. | Require unchanged guest work and no host work regression beyond a predeclared control spread. Any changed register offset or stale translation blocks the prototype. |
| **Spike 6** | Carbon import census (`9.5`) | **Partial static sample** in [§7](#period-app-imports-spike-6-static-half). Record build IDs, separate weak imports and trace the first new app. | Static imports omit dynamic calls and plug-ins. Size any new API from the first app's conformance trace, never from a total. |
| **Spike 7** | Core99 CPU contract (`SMP`) | Publish the [firmware contract](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#41-what-the-stock-cpu-driver-needs) with **one** CPU behind a separate default-off lab switch under `enhanced` and boot stock 9.2.2 to Finder with Apple's own driver active. | Pass on a clean Finder boot and shutdown with the driver registered and an unchanged faithful arm. Kill the stock-driver route if any stall needs a patched guest binary or a forged result. **Boot and shutdown met by the scratch engine** in [§7](#spike-b-what-the-stock-dual-g4-driver-asks-for). `#322`, `#323`, and `#328` have landed on `main`, unblocking [#329](https://github.com/khawkins98/SheepStation/issues/329), which still needs installed VM-started evidence, both ordinary tree comparisons and suspend and restore refusal. |

## 6. Independent review and offline receipts

**VERIFIED scope, 2026-12-29.** Branch `fd850131f`, merge base `d7321a484`.
Fetched `origin/main` at `76ffd2a69`. No diff against that tip under
`SheepShaver/src`, `SheepStation/core`, `SheepStation/src-tauri`,
`SheepShaver/tools/guest-tools` or `tools`. Searches used tracked paths
(`git grep`, no symlink traversal). Darwin arm64, Apple clang 21.0.0.
Fresh offline fixtures only. No configured emulator in this checkout, no boot,
media access by fixtures, guest state edits or performance verdict.

| Earlier assumption | Disposition |
|---|---|
| F2/C5 task pointer and PC segment authenticate a caller | **Reject.** The TCB and context are distinct, grants can outlive a pointer and a warm C TLB can bypass a new fill check. [Transition and privilege audit](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#21-two-independent-isolation-hypotheses-spike-4). |
| F3–F5/C2–C4 guard, cancellation and elastic memory | **Defer.** Limit subtraction preserves misalignment. A dispatch poll proves no safe unwind. An explicit locked temporary subzone is plausible, transparent allocation and a reserved high EA are UNMEASURED. [9.3 research](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#3-guest--host-assisted-system-deliverables). |
| F9/C1 live drives imply resumable drives | **Kill the save-only change.** Test transient delivery independently. See Spike 3 below. |
| C6 post-increment and package personalization | **Revise.** Reserve the next epoch before publication. Keep personalization outside the immutable image. [Package design](UNIFIED-PACKAGE-AND-ECOSYSTEM.md). |
| F6/F8/C7 cheap SMP and 100 ms workers | **Separate.** The layout encodes, the register ABI shifts, and [restore includes full integrity and device work](RELEASE-9.6-MODERN-CLASSIC-CONTINUATION.md#21-multi-process-blue-sandboxes-safe-legacy-isolation). |

### Spike 3 offline subset

**VERIFIED fixture.** Compile the unchanged bodies of `CheckClassicDiskForSave`
and `DiskRestoreBindDriver` in isolation from `Unix/vm_snapshot_runtime.cpp`
and `disk.cpp`, with the source drive structs, queue bounds helper and
`include/macos_util.h` offsets. Substitute a 64 KiB big-endian byte array for
guest reads and fixed 16-block media for host geometry. No VCB. Queue head at
0x30a points to DrvSts 0x4000 plus dsQLink, optional second at 0x4100 plus
dsQLink. Refnum -60, drives 8 and 9, installed, in-place 8, RW then RO.
These are synthetic inputs, not guest witnesses. Save uses host present and
in-place true, RW role zero and RO role one. Bind runs independently of save.

```sh
# From SheepShaver/src with the scratch fixture directory in t
clang++ -std=c++17 "$t/d.cpp" -o "$t/d" && "$t/d"
```

| Case | Observed output |
|---|---|
| Save role zero | `hle_disk_0 save=1` |
| Save role one | `hle_disk_1 save=0 Cannot save disk 'hle_disk_1'. Detach extra disks and restart with only the Work Disk attached.` |
| One host, one drive | `case=0 bind=1` |
| Two hosts, two drives | `case=1 bind=0 expected exactly one unregistered host volume, have 2` |
| One host, two occupied drives | `case=2 bind=0 2 occupied drive queue element(s) carry refnum -60, need exactly 1` |
| One host, second marked with ExtFS FSID | `case=3 bind=1` |
| One host, second empty | `case=4 bind=1` |

**VERIFIED additional control.** The repository's offline Restart test retained
two handles and re-registered both drives through two resets. This uses stubs
for guest registration. The mixed RW/RO pair was only tested in the bind
fixture above. The default pytest options required unavailable parallel plugins,
so this one test ran serially from the repository root.

```sh
PYTHONDONTWRITEBYTECODE=1 python3 -m pytest -o addopts= -q -p no:cacheprovider SheepShaver/e2e/tests/test_disk_restart_startup.py
```

Output `1 passed in 1.74s`. For a live control, extend
`SheepShaver/e2e/run_work_disk_restore.py` (UNRUN). It exercises startup
and hot attach separately, checks Work provenance and guest writes across
two restores each, and has no simultaneous depot case.

**Verdict.** Three positive bind controls and two independent bind refusals.
Changing the save predicate alone can admit an unrestorable session. The
[real preattach and launch paths](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#22-solving-ata-slot-1-contention-correctly)
are additional constraints. Mount, read, busy removal, Restart and live restore
remain UNMEASURED.

### Spike 5 offline subset

**VERIFIED fixture.** Include `<atomic>` before the PPC headers to avoid
math macro conflicts. Use `guest_xlate.h`, `ns_xlate_fetch_memo.h` and
`cpu/ppc/ppc-registers.hpp` with fixed-width aliases. Candidate structure in
order: `powerpc_registers`, 64-bit epoch, `alignas(4096) ns_xlate_jit_tlb_tables_t`,
`ns_xl_fc_entry[NS_XL_FC_SLOTS]`, `ns_xlate_jit_tlb_meta_t`. Print sizeof
and offsetof. Assemble an unexecuted four-instruction probe with compiler
immediate operands derived from those offsets. Only the layout reporter runs.

```sh
# Same source directory and scratch directory
for n in 1 2; do
 clang++ -std=c++17 -Iinclude -Ikpx_cpu/src -DKPX_MAX_CPUS=$n "$t/s.cpp" -o "$t/s$n" && "$t/s$n"
done
otool -tvV "$t/s1" | grep -A5 '^_probe:'
otool -tvV "$t/s2" | grep -A5 '^_probe:'
```

```text
KPX=1 regs=3360 sprg=1068 msr=1224 epoch=3360 ld=4096 st=36864 memo=45056 meta=5376 size=86016
KPX=2 regs=3352 sprg=1060 msr=1216 epoch=3352 ld=4096 st=36864 memo=45056 meta=5376 size=86016
```

**Verdict.** Pass encoding only. Both probes emitted three shifted adds
(X20 + 1 page, X13 + 8 pages, X20 + 11 pages) and a single epoch load
at 0xd20 or 0xd18. Kill a macro-only CPU count change. Preserve the register
prefix first. Neither runtime pointer validity nor throughput follows from
this result. Integrated C,T,C,T work parity and SMP remain UNMEASURED.

### Live acceptance for all pages

The section 7 spikes did not attempt this full contract. Use private installed 9.2.2 clones, `newworld-native-product-v0228`, 256 MiB,
final Coherent v02.28 receipt, SYSV 0x0922 and guest-controlled VM **started**
confirmed in band. Record medium identity, prefs, binary, exact lease and
load. Label a pinned VM-off control separately. Use the
[measurement contract](../../dev/HOW-WE-WORK.md) for admission, interleaved
controls, matched guest work to the same marker, all jump-cache hit classes,
host retired instructions and `ss-fastpath.py`. Use deterministic host
observations and quote the full verdict including shutdown and transient
DSErrCode. Guest Agent and MCP cannot score a run. Absent controls or
unobserved paths remain UNMEASURED.

## 7. Second independent review and live guest spikes

**Scope, 2026-12-29.** Engine and docs at `2b2e523ce`, built fresh. Two bounded
spikes, both on the maintainer host. Unless a row says otherwise the arm is
`newworld-native-product-v0228`, ROM v02.28, Coherent, JIT, guest-controlled VM
policy (started state not read back), and a private clone of an installed 9.2.2
disk with Photoshop 7 and AppleWorks 6. Successful probe boots reported
`osVersion=0x0922` and an authenticated `[TESTBENCH] rc=`. Pre-Finder stalls
have no successful app receipt. Timing on the shared host is indicative only.
Actual VM state and clean shutdown are **UNMEASURED**.

**Evidence boundary.** The local fixtures hold source, pinned
toolchains, the scratch engine patch, commands, hashes, controls and trimmed
host receipts for spike A, the cancellation run and the Core99 arms. The static
scans of the driver and period apps are **not** reproducible from them. All runs
are by one observer on one Mac. A second machine is **UNMEASURED**. Follow
[the live acceptance rules](#live-acceptance-for-all-pages) before promoting a
result to a gate.

### Verdicts

Rows marked † come from the [follow-up](#follow-up-boot-stalls-resolved-and-modules-cancelled) at `a08014a96`.

| Question | Evidence | Decision |
|---|---|---|
| Can modern Rust run inside 9.2.2? | **VERIFIED**, spike A | **Pass. Accelerate** to the first milestone. |
| Can one checked store trap while preserving guards? | **VERIFIED** in A2 | Advance to G95-3 and G95-3b. General recovery is **UNMEASURED**. |
| Can modules be stopped and restarted? † | **VERIFIED** on one CPU, 2,000 mixed cycles per engine | Prefer loop checks. Keep forced stops experimental. |
| Does the stock driver attempt CPU 1 reset? | **VERIFIED** in B | Continue the stock-driver experiment. Reset handoff remains **UNMEASURED**. |
| Is publishing that firmware contract enough? | **VERIFIED** no. Even one CPU stalls. | **Pivot** to a one-CPU gate before any second CPU. |
| Can stock 9.2.2 boot and shut down with that driver active on one CPU? † | **VERIFIED** in a scratch engine | DEC plus thermal reached Finder. Both EXT reads also matter for interrupt delivery. |
| Has a second guest CPU executed code? | No. **UNMEASURED** | No SMP claim. |

### Spike A: modern languages and containment in the guest

**A1, native Rust.** Nightly rustc `543beefeb` built `core` and `alloc` for a
custom `powerpc-ibm-aix` target. A Retro68 C shell linked it into a 183 KB PEF
that imports InterfaceLib and MPLibrary directly. Results from one boot, `rc=0`:

| Check | Observed |
|---|---|
| Scalars, 64-bit integers, floats, stack arguments, nonvolatile registers, C to Rust to C callbacks | 0 failures |
| `alloc` on `NewPtr`, `format!`, `Vec`, `Rc`, `Arc` | Correct |
| Toolbox call with a `Point`, passed as one `u32` | Correct inside and outside the rectangle |
| Image filter as four Rust MP tasks | Bytes equal a separate C reference and the serial run. Tiles split 8/4/2/0. |
| Application events while tasks ran | 8 event turns, longest gap 2 ticks |
| `async`/`await` over `WaitNextEvent` | Three timers finished in deadline order, twice |
| Controls | Bad stride refused. One changed source pixel changed the digest. |

Four control boots of the scratch engine in spike B repeated these results. With
several guests running at once, the longest gap rose to between 4 and 23 ticks.

**ABI mismatch, VERIFIED for two cases.** The probe reported indirect
passing where the callee expected register words for a 16-byte struct and
`Point`. Packing `Point` into one integer worked. Other layouts, returns and
callbacks remain **UNMEASURED**. Follow the [SDK rules](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#51-rust-inside-the-guest).

**A2, contained module.** The same filter in Rust, compiled to Wasm, translated
to C by [w2c2](https://github.com/turbolent/w2c2) (`b0df88f5f`, MIT, lists Mac
OS 9 and big-endian PowerPC) with `W2C2_RUNTIME_CHECKS=1`, then compiled by
Retro68. Each run was a preemptive MP task. One boot, `rc=0`, no engine change:

| Check | Observed |
|---|---|
| Filter output | Equals the C reference. 62 event turns in 62 ticks, longest gap 1 tick. |
| Store 4 KiB past the module's memory | Trapped as out of bounds. Task ended with its own status. 0 guard bytes changed. |
| Control, same store from native code | 4 guard bytes changed, so the witness works |
| Endless loop | 90,605,933 iterations while the application took 70 event turns, longest gap 1 tick |
| Termination request after 60 ticks | `MPTerminateTask` returned 0, the counter stopped, guards intact |
| New module after both faults | Correct output |

The first build scored `rc=1` on both of its boots because the compiler removed
the loop's store, so the witness read zero. Counting through a host import
fixed the witness. The checked module took 62 ticks and the serial native Rust
filter 14, in separate boots.

**Limits.** This run did not show worker cleanup. The [cancellation run](#follow-up-boot-stalls-resolved-and-modules-cancelled)
covers it. General trap handling remains **UNMEASURED**. See [9.5 §2.0](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#20-contained-modules-first).

**Build notes.** The local `build.sh` contains the complete recipe. Build the static library with the target below, `-Zbuild-std=core,alloc`,
`-Zbuild-std-features=compiler-builtins-mem`, `panic=abort` and LTO off. Unpack
the archive, rebuild it with Retro68 `ar`, and supply `___memmove`, `___memset`,
`___memcpy`, `___memcmp` and `___bzero`. Link with `MPLibrary` and
`InterfaceLib` in the image pinned by [`host-tools.mk`](../../../SheepShaver/mk/host-tools.mk).
Boot with a runner derived from [`run_isa_conformance.py`](../../../SheepShaver/e2e/run_isa_conformance.py).
That runner's own CPU receipts do not apply, so the local `run_probe.py` drops them.

```json
{"arch":"powerpc","llvm-target":"powerpc-ibm-aix","binary-format":"xcoff","archive-format":"gnu",
 "cpu":"604","data-layout":"E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64","max-atomic-width":32,
 "os":"none","is-like-aix":true,"panic-strategy":"abort","target-endian":"big",
 "target-pointer-width":32,"target-c-int-width":32,"has-thread-local":false,
 "relocation-model":"pic","linker-flavor":"gnu-cc"}
```

### Spike B: what the stock dual-G4 driver asks for

**VERIFIED offline.** The installed `Apple CPU Plugins` file holds a Core99
driver that imports `MPCreateProcessor`, `MPRegisterCpuPlugin` and
`MPStartScheduling`. The
[contract table](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#41-what-the-stock-cpu-driver-needs)
records only the names, registers and order it uses, cross-checked against
Linux. No listing is reproduced.

**VERIFIED live, scratch engine.** A throwaway worktree published the contract
behind an environment switch. Nothing was patched in the guest.

| Arm | Result | Disk sectors read at the last heartbeat |
|---|---|---|
| Control, no contract | Finder, probe `rc=0`, 1 CPU | 132,137 |
| One CPU, contract published | Driver registers, then stalls before Finder | 35,914 |
| Two CPUs advertised, contract published | Driver reads the CPU number, touches CPU 1's OpenPIC bank, enables GPIO 0x74 and pulses CPU 1's reset line 0x5c, then stalls | 35,914 |
| Control, vector fix | Finder, probe `rc=0` | 132,269 |
| One or two CPUs advertised, vector fix | Passes the first stall, starts Ethernet, then stalls before Finder | 98,302 |

**First stall, VERIFIED in the reported arm.** The driver's idle table
selected via SPRG3 had a zero logical decrementer slot and a physical handler.
Reading it physically moved boot past the stall. The NanoKernel low-vector
stub consults the table with translation off. This is a guest convention.

**VERIFIED source at `2b2e523ce`.** In
[`sheepshaver_glue.cpp:5107`](../../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)
DEC uses `nk_kdp_read32` (5602), which calls `ReadMacInt32`. EXT uses it for
diagnostics (7338), the precheck (7377) and actual injection (7491).
[`ExcInjectExternal` (line 35)](../../../SheepShaver/src/machine/exc_inject.cpp)
resolves the slot again through the reader its caller passes. Changing just the
precheck leaves delivery unchanged, which the DEC plus precheck arm confirms.

**Second stall, VERIFIED cause.** It is not an interrupt lookup. The driver loops
with external interrupts disabled (`MSR[EE]` clear), stepping the CPU's thermal
threshold down from 127 and waiting for the sensor to report a valid reading. The
engine drops writes to the 7400 thermal registers (SPR 1020 to 1022) and reads
zero, so the loop never ends. In every sample of the stall the decrementer and the
interrupt controller were pending and stayed pending. No vector change can deliver
an interrupt the guest has masked. The arms below separate the two causes.

**Two hypotheses killed.** The driver's repeated reads of 0xF2800000 looked
like the first stall. They are a bus timing loop that finishes after 2.4
million reads. Making that register read back its last write changed nothing.
It may still be a separate fidelity gap (**SUSPECTED**), because
[Linux](https://raw.githubusercontent.com/torvalds/linux/v6.1/arch/powerpc/platforms/powermac/pci.c)
polls UniNorth's configuration address register until it reads back.
`qemu-system-ppc -M mac99 -smp 2` (11.0.2) refuses to start, so stock QEMU
cannot act as the SMP reference.

### Follow-up: boot stalls resolved and modules cancelled

**Scope, 2026-12-29.** Engine at `a08014a96` plus the local experiment patch.
ROM v02.28, Coherent, JIT, 256 MiB, guest-controlled VM policy, one vCPU. The probe
medium is a private clone of the installed disk used above. Its guest reports VM
present (Gestalt `vm` 0x3f). The shutdown medium is the locked 9.2.2 installer, where
actual VM state is **UNMEASURED**. Neither medium has a retained host
`[VM-STATE] state=` receipt. Keep the VM-started gate open.

**Audit of the earlier arms.** The "vector fix" arms did change both external lookups:
the precheck in the glue and the second lookup inside `ExcInjectExternal`. The earlier
result that EXT did not move the second stall stands, for the reason above.

**One-CPU arms, VERIFIED.** Contract published in every row except the controls. All
arms ran at least twice with the same outcome. The local receipts hold
the later runs. The first runs used earlier builds of the patch. Counts below
are the last diagnostic samples for the `-2` runs. The scratch control also
instruments both memory views. It is not a pristine engine differential.

| Vector reads made physical | Thermal model | Boot ends at | Driver-table entry attempts | Refused EXT lookups |
|---|---|---|---|---|
| Control, no contract | off | Finder, `rc=0` | not used | 0 |
| None | off | First stall, 35,914 sectors | none | not counted, slot reads zero |
| None | 45 °C | First stall, 35,914 | none | not counted, slot reads zero |
| DEC | off | Second stall, 98,302 | DEC 415 | 376 |
| DEC and EXT precheck | off | Second stall, 98,302 | DEC 418 | 379 |
| DEC, EXT precheck and injection | off | Second stall, 98,302 | DEC 415, EXT 196 | 0 |
| DEC | 45 °C | Finder, `rc=0` | DEC 1,819 | 2,622 |
| All three | 45 °C | Finder, `rc=0` | DEC 2,226, EXT 1,722 | 0 |
| All three, two CPUs advertised | 45 °C | Finder, `rc=0`, reports one CPU | DEC 2,297, EXT 1,715 | 0 |

- **Interrupt evidence, VERIFIED source.** The local patch
  counts calls after applying the entry plan, including PC mismatches. It compares
  the PC only for the first entry per table and handler. The trims omit that
  comparison. Only the arms using both physical EXT reads recorded EXT entries
  through the split table. Handler instruction execution is **UNMEASURED**.
- **Pending evidence.** Every counted refusal saw either the host latch or
  the interrupt controller pending at the check. Attempts can retry one source.
  Distinct interrupts, eventual delivery and losslessness are **UNMEASURED**.
- **Separating the causes.** Thermal alone leaves the first stall. Vector changes
  alone leave the second. At 60 °C the reported crossing moved from threshold
  44 to 59, supporting a threshold-dependent response in the synthetic model.
- **A stall is the lucky case.** On the installer the logical slot held unrelated
  nonzero words. A logical read there would probably jump to them (**SUSPECTED**, not run
  live). The local offline test shows a wrong handler being accepted.

**Clean boot and shutdown, VERIFIED** in separate boots that no test program ended.
Four one-CPU runs, one run advertising two CPUs and four controls all returned
`BOOT-VERDICT: PASS` with authentic guest `POWERDOWN` and clean exit. `DSErrCode` was
sampled in two one-CPU runs and two controls and held only `0000` and `ffff`.

**What this does not show.** The temperature is invented. The model omits sampling
delay and the thermal interrupt. [QEMU 10.0.0](https://gitlab.com/qemu-project/qemu/-/blob/v10.0.0/target/ppc/misc_helper.c)
models the same registers at a fixed 24 °C, but appears to compare in the opposite
direction to [Linux](https://raw.githubusercontent.com/torvalds/linux/v6.12/arch/powerpc/kernel/tau_6xx.c)
(**SUSPECTED** QEMU defect). The model follows Linux and the driver. CPU 1 execution,
suspend refusal, a byte comparison of the faithful device tree and stock hardware
behaviour are **UNMEASURED**.

**Module cancellation, VERIFIED on the stock engine** and repeated on the patched one
with the driver active, both `rc=0`.
The Wasm module imports a service. Its counting and empty loops make no
service calls (C2/C3). C7 mixes four cases in each 1,000-cycle series per
mode and engine. It waits for worker entry on 250 counting, 250 empty and
250 service jobs. It requests immediate cancellation on 250 more counting
jobs. The entry flag precedes dispatch into the module.

| Check | Forced, `MPTerminateTask` | Cooperative, stop word at each loop head |
|---|---|---|
| Counting loop and empty loop | Stopped. One matching termination message, status -77 | Stopped within one tick, status -2000 |
| Progress after the message | Counter unchanged, no further message | Same |
| 1,000 mixed cycles | 0 bad, 0 stray completions, 0 guard changes | Same, slowest notices 5 and 8 ticks |
| Application `FreeMem`, tasks and queues | Same before and after | Same |
| Good filter runs between cycles | 10 of 10 correct | 10 of 10 correct |

- **Reclamation.** Each series requested 1,125 MiB in cumulative task stack
  space. The separate capacity check fit one large stack at a time. A deliberate
  leak of three jobs changed all three measured counts and cleared when freed.
  `TempFreeMem` rose in the forced runs. Total memory balance is **UNMEASURED**.
- **Requests.** C5 served 50 requests and drained one deliberately late reply.
  Sending to the deleted queue returned -29299. C6 dropped a stale reply by ID
  and accepted the wrong value with that check off.
- **Before using this as a gate, VERIFIED source.** In
  the local `cancel_probe.c`, C5 ignores the return
  from the next `take_request`. A timeout leaves the previous ID intact. Require
  request 51 with the current ID and value 50 before stopping, check each send
  and add a missing-request control. C7 counts stray completions but silently
  drains service requests. Count both queues separately. An outstanding request
  at termination remains **UNMEASURED**. Quarantine on missing or mismatched
  completion in every helper, including `good_run`, C5, C9 and C11.
- **Controls.** The build without stop checks ignored the stop word. A second
  termination of the same task was refused.
- **Killed lock owner.** C8 logged -29297 on two immediate attempts to reenter
  the critical region after termination. Later recovery is **UNMEASURED**.
  Keep shared locks out of cancellable modules.
- **Cost.** With and without loop checks the filter took 190 against 195 ticks, and 168
  against 185. That is noise on a busy host. Overhead is **UNMEASURED**.

**Earlier failures.** The first five runs of this probe did not pass. The first used a
bad CPU-share criterion and had no window. The next four failed only the leak control,
whose expected counts were wrong. Every cancellation check passed in those four.

**Still UNMEASURED.** Runaway recursion, stack exhaustion, long service calls, traps
other than the wild store, floating point, AltiVec, visible Finder responsiveness and
any second CPU. This is recovery from mistakes, not a security boundary.

### Who would use a second CPU

**VERIFIED static scan** of 2,115 PEF containers on that disk. These link
`MPCreateTask` and a processor count: 17 Photoshop 7 filters, its MultiProcessor
Support plug-in, Adobe's color engine, QuickTime Essentials and Authoring,
ColorSync and QuickDraw 3D IR. Linking proves intent only. Whether a given
operation runs in parallel is **UNMEASURED**.

### Period-app imports (Spike 6, static half)

| Application, Carbon build | Linked libraries | Distinct imports | From CarbonLib |
|---|---|---|---|
| Photoshop 7 | 10 | 1,343 | 1,113 |
| AppleWorks 6 | 3 | 1,449 | 1,270 |
| ImageReady 7 | 7 | 774 | 716 |

**VERIFIED static counts** for the sampled binaries. The Classic builds
import 1,119, 1,251 and 667 symbols respectively. These totals exceed the
proposed API budget, but include unresolved questions about weak imports,
symbol kinds and dynamic calls. Required runtime coverage is **UNMEASURED**.
Keep period apps in Blue.

### Challenged conclusions

| Earlier position | Decision |
|---|---|
| First ship a per-Mac `enhanced` flag, then an installer, then an app | **Reorder.** A flag needs a consumer and an installer needs something worth installing. Lead with the app. The upgrade enables package installation. CPU testing has a separate switch. |
| Protected apps need new address spaces or host domains | **Pivot.** Test checked modules first. Keep native isolation independent. |
| The second stall is an undelivered external interrupt | **Reject.** The guest had masked it while polling a missing thermal sensor. |
| Discover how a dual G4 exposes CPU 1 | **Partial.** Discovery and reset signaling observed. Startup remains open. |
| Two CPUs and host parallelism arrive together | **Split.** Give the guest two CPUs on one host thread first. That tests firmware, interrupts and scheduling before adding simultaneous vCPU execution. |
| A fixed 200 to 400 function API | **Reject.** Grow the API from shipped apps. |
| Private Blue workers wait for 9.6 | **Accelerate a preview.** The app already tracks several running Macs (`SheepStation/src-tauri/src/supervisor.rs:1339`). Restore speed is a later optimization. |
| A missed application heartbeat describes a hang | **Extend.** Add a second heartbeat from a preemptive task. See [9.3 §3.1](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#31-sheepwatchdog-liveness-and-cooperative-cancellation). |

### Added risks

| Risk | Guard |
|---|---|
| Publishing the UniNorth node on `faithful` breaks boot | Require a separate lab opt-in under `enhanced`. Check both ordinary profiles against their own baselines. |
| The SDK diverges between repositories or a Hybrid result is credited to the guest | Build in Apps and pin the [artifact and execution target](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#5-guest-sdk-ownership-and-handoff) in SheepStation. Repeat the native run with host services disabled. |
| ABI differences corrupt arguments, records or returns | Check layouts, mixed scalar calls and return conventions in [Apps #48](https://github.com/khawkins98/SheepStation-Apps/issues/48). Use opaque pointers and C shims where layouts differ. |
| Users read "contained" as "secure" | Describe only tested recovery cases. Treat compiled modules as trusted native code. |
| A killed task leaves a queue, lock or buffer behind | **Queues and buffers: tested.** Wait for the termination message, then drain. **Locks: two failed retries.** Keep them out of modules. |
| An invented temperature is mistaken for a real one | Give it a named constant inside the lab switch. Describe it as synthetic. Keep faithful unchanged until compared with hardware. |
| Nightly Rust, the AIX code path and w2c2 drift | Pin all three by hash. Rerun both probes on every bump. |
| Driver observations leak into replacement code | Keep observations at the hardware interface. Apply §3 and the clean-room rules in [the roadmap](README.md#2-naming-trademark-and-legal-hygiene) to any replacement. |

## 8. Third review: spike wave of 31 December 2026

Ten bounded reviews and prototypes at `f91d700cb`, each with its own evidence folder.
Raw evidence stays local. Prototype PRs are drafts until the maintainer reviews them.

### Verdicts

| Question | Verdict |
|---|---|
| Does 9.3 Beta 1 contain a choice we cannot undo later? | **No format blocks a later release.** One bug was fixed before the tag: copies of an upgraded Mac refused to start ([#403](https://github.com/khawkins98/SheepStation/pull/403)). |
| Can a 9.3 Mac move to 9.5? | **Not today.** Three host checks refuse it, and an installed app cannot be updated. All of it is app code, so a later app release can fix it. |
| Do contained modules survive every listed mistake? | **Yes, with our added stack check.** Without it, runaway recursion loses the worker silently. |
| Is 9.5 one release? | **Split it.** Decided by the maintainer on 31 December 2026. See the scope in [9.5 §1](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#1-confronting-the-copland-paradox-and-the-carbon-reality-check). |
| Which app should show contained modules? | **NativePhoto, Add Layer.** Decided by the maintainer on 31 December 2026. SheepEdit Replace All is limited to 24 KB and takes under 1 ms on the host. |
| Can media decoding run in a sandboxed helper? | **Yes, with named exceptions.** The guest side is the harder half. |
| Is the dual-G4 track worth continuing? | **Yes, reordered.** Turn-taking is smaller than planned. Real concurrency waits for a program that benefits. |
| Does one Mac keep working while another hangs? | **Yes, in one complete run.** Repeat it through the app before claiming it. |
| Is `SheepNet` needed for 9.6? | **Defer until an app needs it.** Decided by the maintainer on 31 December 2026. It has no caller yet, and its address filter protects only its own callers while ordinary NAT is open. Try MIT-licensed macTLS in SheepKit first. |
| Does the rebuild gate need a second Mac? | **No.** Decided by the maintainer on 31 December 2026: a GitHub-hosted Mac counts. One compiled the Rust half of `SheepBatchImage`, a hosted Linux runner linked it, and both recorded hashes matched (**VERIFIED**). |

### Upgrade and copies

- **Fixed in [#403](https://github.com/khawkins98/SheepStation/pull/403), VERIFIED on synthetic disks.** A Duplicate or
  Spare Mac of a Mac upgraded to 9.3 refused to start, and so did the Mac itself after a disk-backup restore. The start
  check compared the owner of the install journal before asking whether the journal was finished. No guest was booted.
- **VERIFIED, source.** Beta 1 cannot install 9.3 final, because an equal version is refused. An
  edited or labelled Read Me stops a whole upgrade. A restored disk backup shows as 9.2.2 and a restored snapshot can show as 9.3, whatever is on the disk.
- The OS upgrade can be undone only while an install is interrupted. Optional apps can be removed later.
  Say so before an upgrade starts.
- `faithful` and `enhanced` are stored values. Do not add a third value or give `enhanced` a new
  meaning without a schema change that an older app refuses cleanly.

### Contained modules in the guest

**VERIFIED** on `v02.28`, the 9.2.2 reference disk with added apps, one CPU, virtual memory running (Gestalt, last boot of each build).
C modules only. Source is a draft in [Apps #61](https://github.com/khawkins98/SheepStation-Apps/pull/61).

| Case | Build with our stack check, six boots | Stock w2c2 (recursion: three boots; other rows: one boot) |
|---|---|---|
| Invalid loads, stores, copies, indirect calls, division, conversions and `unreachable` | Every case trapped, guards intact | Same |
| Valid boundary accesses, growth to and past the limit | Correct | Same |
| Runaway recursion | Trapped at 49 KB of a 64 KB stack | **The worker never reported back** |
| 1,000 mixed cycles: 600 cooperative stops, 200 of them with a request unanswered, and 400 traps | No failures, free memory unchanged | Not reached |

- The app kept receiving events during an endless loop. Visible drawing is **UNMEASURED**.
- By instruction count, an image-filter loop costs 35% less than stock and a short loop 10% less, because the bounds
  checks were also narrowed. Code made of tiny calls costs about three times as much. Check only functions that can recurse, then recount.
- `memory.grow` must not allocate inside a worker. Reserve the memory before the job starts.
- 1,000 *forced* terminations with requests outstanding, Rust modules and AltiVec are **UNMEASURED**.

### Media helper

- **VERIFIED on macOS 27.0, one Mac.** H.264, HEVC and AAC decode inside a Seatbelt helper with no
  user-file or network access. The existing Hybrid (Lane A) worker profile refuses them, so media
  needs its own profile with a few named service exceptions. 1,200 damaged files produced no crash
  and no hang. That is a smoke test, not a security campaign.
- Apple's service decodes H.264 picture data. Our helper still splits the stream and parses its parameter
  sets, so either can fail, and our profile does not contain a bug in Apple's service. Force software decoding, which keeps the data away from the hardware driver.
- **SUSPECTED.** An `'imdc'` component alone mishandles ordinary H.264 files, because separate decode
  and display order arrived with QuickTime 7. macOS 26.2 is **UNMEASURED**.
- Prior art already in the [lineage ledger](../../UPSTREAM-LINEAGE-SYNC.md) plays H.264 inside
  Mac OS 9 with no host helper. Try it before building one.

### Several Macs and documents

- **VERIFIED once at engine level, after five runs that did not pass.** Mac A hung for 114 seconds while Mac B
  typed, saved and shut down cleanly. A's disk did not change in that time, B's file has the right text and
  forks, and both disks started again. At least one earlier failure came from the harness's own
  checks. The app, native NVRAM, repeatability and hangs with interrupts on are **UNMEASURED**, so G96-1 stays open.
- **VERIFIED.** A Mac hung with interrupts off uses one full core at 100% CPU speed, and 0.30 of one at the 25% setting, until
  someone stops it. The guest tick count keeps
  rising in a hung Mac, so it is not proof of life.
- **VERIFIED, source.** The engine opens a hard-disk image without a lock (`dev_ata.cpp`). Only the app's
  storage lease stops two Macs from writing to one disk. A lock in the engine is a draft in [#402](https://github.com/khawkins98/SheepStation/pull/402).
- **VERIFIED, source.** A Spare Mac refuses every host file path found except inserting a disc.
  Nothing brings a file back out. The 9.6 document exchange therefore needs a new, narrow
  way in and out before a Spare Mac can be the starting point.
- **VERIFIED, source.** Macs with clipboard sharing on share one host clipboard, and `BootEpoch` restarts at 1 in each process.
- **VERIFIED, source.** `configure.ac` picks the shared-folder code by testing for Carbon. A future
  SDK without Carbon would silently switch how resource forks are stored. Make that a build error.

### Dual G4

- **VERIFIED in seven two-CPU boots, absent in four controls.** Before it releases CPU 1, the stock driver
  fills the mailbox at 0x80 and 0x84, sets two interprocessor interrupt vectors and CPU 1's interrupt priority,
  and installs its own code at 0x100. Our OpenPIC drops those three interrupt writes.
- **VERIFIED.** CPU 0 then waits with interrupts off for 0.16 to 1.08 guest seconds, polling 0xF2800000, and
  restores low memory. That CPU 1 cannot answer there is **SUSPECTED**: Linux documents this address as the
  second CPU's start-address register on older dual Macs. If CPU 1 must run inside that window, a turn switch
  that needs an interrupt is too late. What counts as success stays unknown until CPU 1 runs.
- **Spike 5, first part, VERIFIED offline in a scratch build.** The load/store tables and fetch memo moved behind the
  register pointer. The fetch epoch and the slow-path cache did not. The move adds no instructions to the 12 affected golden entries, and the opcode suite still scores 1520 of 1520.
  Two other `test-jit` targets fail until they are updated: the golden code file and `ea-wrap`. Speed and a guest boot are **UNMEASURED**, so the spike has not passed.
- **VERIFIED offline.** A two-CPU build must not boot yet. Compiled `lwarx` never writes the value that the
  interpreter's `stwcx.` compares, so a mixed pair fails even with one CPU running.
- Four public kernels start a second G4 at physical address 0x100. Linux's
  [chipset notes](https://github.com/torvalds/linux/blob/v6.1/arch/powerpc/include/asm/uninorth.h#L125-L145) say the boot ROM parks that CPU
  with its exception prefix at 0, and call this a guess from experiments. The rest of its state is not documented,
  so any invented value must be labelled.
- A [listing from a real dual G4](https://lists.gnu.org/archive/html/qemu-ppc/2025-02/msg00354.html) has `state`, `soft-reset`, `timebase-enable` and
  `cpu-interrupt-enable` on its CPU nodes. Its reset lines are 0x71 and 0x72, not 0x5B and 0x5C, so read the line from the device tree.
- **Clean room.** The maintainer approved one reader for Apple's published `AppleMacRISC2PE` source, which belongs to
  Mac OS X. The reader wrote a plain description with public sources for most facts. Nobody who writes code has seen the source.
  It does not say what Mac OS 9 accepts as proof that CPU 1 is alive.
- **Public reports, not reproduced here.** In 2025 qemu-ppc list posts ([1](https://lists.nongnu.org/archive/html/qemu-ppc/2025-02/msg00456.html),
  [2](https://lists.nongnu.org/archive/html/qemu-ppc/2025-03/msg00370.html), [3](https://lists.nongnu.org/archive/html/qemu-ppc/2025-03/msg00695.html)), patched QEMU finished a DV
  encode in 31 s on two CPUs against 57 s on one, but other programs froze. Agree in advance how much effort a freeze gets.
- **VERIFIED, source.** `sync` and `eieio` emit no host instruction. That is correct on one host
  thread and wrong on two. Idle sleeps would stop both guest CPUs.
- **VERIFIED, source.** A Hybrid app can already use up to four host workers. Dual G4 is for unmodified
  period software.

### Added risks

| Risk | Guard |
|---|---|
| A worker that never replies leaves `SheepBatchImage` busy until relaunch. A reply counted twice reports a finished picture too early (**VERIFIED** in the job engine on the host) | Settle each job on two recorded messages, its result and its termination. Never use a shared countdown. |
| A Rust panic inside a worker calls `ExitToShell` (**SUSPECTED**) | End the task with an error instead. |
| One hosted copy of the Retro68 image, and nightly Rust pinned by version only | Archive both with SHA-256 sums and prove an offline rebuild. |
| `sandbox-exec` profiles are unsupported for third parties | Recheck Lane A and media on every macOS release. |
| "OS 9.3" without "SheepStation" reads as an Apple version | Use the full name in public text. |
| Test combinations grow with every OS version and capability | Name the supported pairs and refuse the rest. |
