# SheepStation OS 9.5 & Parallel SMP Track: Guest Modules and Dual G4

> **Status:** Proposed specification. Contained modules and the CPU contract have [first live evidence](RISKS-AND-RED-TEAM-LEDGER.md#7-second-independent-review-and-live-guest-spikes). Everything else is UNMEASURED.
> **Created:** 2026-12-29
> **Parent:** [`README.md`](README.md) · **Depends on:** [`RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md`](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md)
> **Research gates** Spikes 5 and 7 for SMP, 4 for native page-table isolation in [`RISKS-AND-RED-TEAM-LEDGER.md`](RISKS-AND-RED-TEAM-LEDGER.md#5-mandatory-pre-commitment-spikes)

## 1. Confronting the Copland Paradox and the Carbon Reality Check

Classic apps can share low-memory state and raw Toolbox pointers. The earlier
Carbon export estimate and API budget remain UNMEASURED here. A static PEF
census cannot establish runtime coverage for callbacks or plug-ins.

**Recommendation.** Keep period apps in Blue. Photoshop 7 alone imports
[1,113 CarbonLib symbols](RISKS-AND-RED-TEAM-LEDGER.md#period-app-imports-spike-6-static-half).
Build new apps as a small Classic UI plus contained modules (§2.0). Test recovery
on a single CPU. SMP and native page isolation are independent research tracks.

**Scope decided by the maintainer on 31 December 2026**, following [the third review](RISKS-AND-RED-TEAM-LEDGER.md#8-third-review-spike-wave-of-31-december-2026). Three
separate pieces: [9.4](RELEASE-9.4-UPGRADES-AND-SMALL-FEATURES.md), which makes upgrading, app updates and going back work and adds small features; 9.5 as
NativePhoto with contained modules on one CPU (gates G95-3 and G95-3b); and dual G4 on its own
schedule. The native API, authenticated calls and page isolation below leave 9.5.

## 2. Core pillars

### 2.0 Contained modules first

**Goal.** Keep the document open and offer a retry after a tested module
trap or cancellation. The app owns the UI, files and Toolbox calls. It passes
bytes to a preemptive MP task and publishes results only after success.

[9.5 tracker #335](https://github.com/khawkins98/SheepStation/issues/335).
The proposed recovery path keeps the original document intact until the
worker has finished and the app has verified its result.

```mermaid
flowchart TD
    UI["Classic app owns the document"] --> Job["Start a checked PowerPC task"]
    Job --> Outcome{"How did the job end?"}
    Outcome -->|Success| Verify["Validate the result"]
    Outcome -->|Cancel or tested trap| Drop["Discard partial output"]
    Verify --> Finish{"Completion matched<br/>and requests drained?"}
    Drop --> Finish
    Finish -->|Yes| Release["Reclaim worker resources"]
    Finish -->|Unknown| Hold["Quarantine the job<br/>Block buffer reuse"]
    Release --> Commit["Success only<br/>Publish a complete result"]
    Release --> Retry["Cancel or trap<br/>Keep the original and allow retry"]
    classDef good fill:#def5ec,stroke:#16735b,color:#123d32,stroke-width:2px
    classDef warn fill:#fff1d2,stroke:#a56107,color:#643804
    class Commit,Retry good
    class Hold warn
```

**VERIFIED in [Spike A2](RISKS-AND-RED-TEAM-LEDGER.md#spike-a-modern-languages-and-containment-in-the-guest).**
One checked store 4 KiB past the end trapped with intact guards. A loop
counting through an import ran during 70 event turns. After a termination
request the counter stopped and another module produced correct output.

**VERIFIED in the [follow-up](RISKS-AND-RED-TEAM-LEDGER.md#follow-up-boot-stalls-resolved-and-modules-cancelled), one CPU.**
The counting and empty loops stopped both ways. Each engine completed
1,000 mixed cycles per method, including service calls and immediate stops.
App free memory, task counts and queue counts returned to baseline. Later
filters still matched. One late reply was drained. Outstanding work at the
instant of termination and general crash recovery remain **UNMEASURED**.

**Build and trust.** Translate Wasm to C ahead of time and compile with checks
for PowerPC. Treat the shipped binary, translator, runtime, imports and app as
trusted native code. This experiment provides no sandbox for downloaded code.
Native plug-ins and period apps remain outside its scope.

**Requirements before release.** UNMEASURED unless marked.

- Preserve [Wasm trap semantics](https://www.w3.org/TR/wasm-core/#memory-instructions).
  Check the full access width and offset without overflow. Address masking
  can turn an invalid write into a valid one. Bound growth and stack use.
  Stock w2c2 has no check for runaway recursion, so a function-entry check
  is required (**VERIFIED**, [third review](RISKS-AND-RED-TEAM-LEDGER.md#contained-modules-in-the-guest)).
- Prefer cooperative cancellation. The two dedicated loop tests reported
  completion within one tick (**VERIFIED**). Mixed runs took up to eight ticks. Add a check at function entry for
  recursion and bound service calls separately. Discard late replies by job ID.
- Keep Toolbox calls and shared locks out of workers. Two immediate attempts to
  reacquire a killed worker’s lock failed (**VERIFIED**).
- [Apple documents asynchronous termination](https://developer.apple.com/documentation/coreservices/1585769-mpterminatetask).
  Keep forced termination experimental until service calls and shared resources
  are accounted for. Wait for the matching termination
  queue message and drain outstanding service requests before freeing state.
  If completion is unknown, quarantine the job and block reuse.
- Compare checked and native builds on identical inputs, task counts and
  output digests on a quiet host. The separate spike boots cannot establish
  overhead. Test floating point, AltiVec and larger working sets separately.

**Optional Hybrid comparison.** Keep the [three build targets](UNIFIED-PACKAGE-AND-ECOSYSTEM.md#51-rust-inside-the-guest)
and their test inputs in SheepStation-Apps. SheepStation observes where the
work runs and qualifies recovery. Reuse module bytes only if imports,
exports and memory fit the Hybrid ABI. Otherwise identify both builds. Require
independent host opt-in and label the execution location.

### 2.1 Two independent isolation hypotheses (Spike 4)

**Demoted.** §2.0 carries the 9.5 goal. Reopen this research only when a named
app needs native PPC code in its own address space. The findings below stand.

**VERIFIED source.** The full-switch model for v02.28 in
`SheepShaver/src/include/wp4_context_return.h:8-19,77-123` distinguishes the
selected **TCB** at live `[KDP-8]` from the ContextBlock at `[KDP-0x14]`.
A late path replaces the latter and `[TCB+0x88]` before the final PC and SP loads
without publishing a new TCB. This narrows the shorthand in
[nanokernel.md](../../newworld-boot/nanokernel.md). It establishes neither a unique
task lifetime nor the complete set of switches. Use the boot's live KDP identity,
never a fixed forge address or a later arbitrary SDR1.

**VERIFIED source** under `SheepShaver/src/kpx_cpu`.

- `src/cpu/ppc/ppc-execute.cpp:13996-14029,14694-14754,16565-16582,16845-16858`
  covers syscall routing, mtmsr and two rfi commits. The latched return writes MSR
  directly and can immediately present an interrupt. A hook on the architectural
  setter misses it. A syscall or interrupt is not evidence of a task switch.
  The privileged program exception gate is opt-in
  (`../include/ns_wp4_program_exc.h:79-85,120-137`). Prove privilege enforcement
  on every execution lane before using PR as a trust boundary.
- [Apple's MP guide](https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/Multitasking_MultiproServ/03tasks/tasks.html)
  puts tasks in the creating process. `SheepShaver/tools/guest-testbench/cst_mp_atomics.c:382-424,463-464`
  requests a stack size and uses shared globals and function pointers. A private
  stack does not imply page-separated heap, CFM code, TOC, runtime or low memory.
  Actual page sharing and lifetime on this arm are UNMEASURED.
- `guest_data_mmu_live.cpp:3215-3278` and `src/cpu/jit/aarch64/ns_xlate_jit_leaf.c:134-213`
  can reuse C translations without a fresh walk. The leaf can return a two-page
  base without inserting a JIT entry. `ppc-execute.cpp:9002-9045,9125-9130`
  distinguishes full mirror clearing from segment invalidation. The data tags
  and fetch memo lack task identity. A mirror clear plus fetch epoch bump alone
  cannot enforce isolation.

**Proposed tests, UNRUN.** No automatic fallback between paths.

1. For a second NK2 address space require distinct, stable translations and page
   ownership under VM pressure. Preserve segment invalidation on VSID change and
   prevent any non-Blue fallback to Blue's FlatPageList. Test the same EA in both.
2. For host domains, use the TCB only as a correlation hint. First trace two
   registered tasks, Blue, nested IRQ, syscall, fast and slow returns, termination,
   TCB reuse, restart and restore. Correlate final TCB, context, PC and SP before
   the first user fetch. Unknown ownership must fail closed. Require independent
   host-controlled creation, revocation and generation per vCPU, including for
   callbacks. Enumerate private pages and explicit shared grants by access and
   backing alias. Reject mixed-owner writable pages. A single EA interval fails
   this design review.
3. Start with a separate enhanced execution path selected before compilation.
   Keep faithful emitters unchanged. On grant or domain change leave chained
   execution, invalidate C and JIT translations, fetch memo, decoded blocks and
   direct links, then resume only after authorization. Initially disable unchecked
   fast fills there. Validate every page before HLE output and cover device writes
   separately. Exercise warm A/B/A reads, stores, execution, straddles, remap,
   revocation and stale handles. Require correct DSI (protection 0x08000000 plus 0x02000000 for a store,
   `include/guest_tlb.h:204-205` under `SheepShaver/src`) or fetch ISI and
   an intact sibling and Finder. Kill either path on an ambiguous transition,
   leaked access or fatal guest fault. Cost and containment remain UNMEASURED.

### 2.2 Candidate `SheepOS Native` API backlog

**Grow this from shipped apps.** Drop the 200 to 400 function target. Add a service only when a second app needs it, and test it against stock 9.2.2. The compositing Window Server waits until an app cannot be built with ordinary Classic windows.

- **Candidate API surface**
  - **Carbon Events:** `ReceiveNextEvent`, `RunApplicationEventLoop`, timers, mouse/keyboard/window/command events (zero `WaitNextEvent` polling).
  - **Backing-Store Windows & Platinum Appearance:** Opaque `WindowRef` backed by a private offscreen `GWorld` + `QDFlushPortBuffer()` dirty-rect notifications over fast MP queues to the **Compositing Window Server**; core Platinum controls, menus, and dialogs.
  - **Core Services:** Thread-safe Memory allocator, Resource reader, async File I/O (`FS*` / `ExtFS`), `StdCLib`/`MathLib`, `MP 2.1` queues/semaphores, Clipboard & Apple Events IPC (`odoc`, `GURL`, `quit`) marshaled cleanly to Blue Finder.
  - **Unified Surface Compositing:** `HostShmSurface` windows (`Hybrid 1.1`, `WebView`, `UnClassic`) register directly with the Window Server, cutting redundant QuickDraw copies when `SheepStation Display` is active.
- **Retro68 Differential Conformance Suite:** Verify each implemented `SheepOS Native` API against stock Mac OS 9.2.2 + `CarbonLib 1.6` running in headless SheepStation.

### 2.3 Native PowerPC Authenticated Hypercall ABI (`POWERPC_NATIVE_OP`, Replacing 68k `0xfe67` Outside Blue)

Keep the 68k bridge in Blue and avoid calling services under an MMIO region lock. The proposed PPC transport remains disabled pending the following checks.

**VERIFIED source.** `kpx_cpu/sheepshaver_glue.cpp:2929-2935,3008-3014,16689-16702`
shares native dispatch with the 68k EXEC_NATIVE bridge, advances the PPC PC or
loads LR after dispatch and can quit on an unknown selector. Selector 63 is
reserved by a fixture (`sheepshaver_glue_internal.h:278`). A new switch arm alone
cannot implement the proposed trap.

**Proposed.** Reject unauthorized entry before dispatch on every lane, including
the 68k bridge. For faithful PPC, test architectural program exception 0x700,
faulting SRR0, saved MSR with illegal-instruction cause and no subsequent PC/LR
advance. Keep ordinary Blue 0xfe67 clients on their existing independent policies.
PC segment VSID, PR and a guest pointer cannot authenticate a client. Require
Spike 4 first, then bind grants to host instance, lifetime and domain, authorize
the actual fetch mapping and each buffer page including segment crossings, and
test revocation. Keep the ABI disabled without those proofs.

## 3. Verification & Acceptance Criteria (9.5 Gate Matrix)

G95-3 and G95-3b qualify the module path. Apply G95-1 to engine changes,
G95-2 and G95-4 to native isolation and transport, and G95-5 to new APIs.
Use host-observed witnesses. Separate testbench exit and normal shutdown
as in [G93-7](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#5-qualification-order).

| Gate | Test & Controls | Host-Observed Pass Criterion |
|---|---|---|
| **G95-1: Faithful Non-Regression** | Full `make e2e` + `[READY-WORK]` / `ri_instructions` on `faithful` profile after segment-clear / `PDID` TLB integration | 0 regressions; zero measurable `faithful` performance penalty |
| **G95-2 Isolation** | Run §2.1 separately for each proposed path | All positive and negative controls observed, including fault type and continued sibling work. No inheritance of a pass between paths. |
| **G95-3: Preemptive Fairness** | A contained module loops forever while its app animates and Finder handles the mouse. Control with the same loop on the application thread. | Host frame capture shows animation and Finder responding, and the control freezes. The [first in-guest receipt](RISKS-AND-RED-TEAM-LEDGER.md#spike-a-modern-languages-and-containment-in-the-guest) covers events only. |
| **G95-3b: Containment** | Test invalid loads, stores, indirect calls, divide by zero, stack and growth limits, and 1,000 cancellations including import-free loops and outstanding service requests. Include valid boundary accesses and a deliberate change inside an owned guard buffer. | Observe each expected trap or limit result. Detect the guard control. Require intact guards on all other runs, matching task completions, no outstanding resources or partial outputs, responsive UI and correct retry. **Partial.** [Cancellation, one wild store and the guard control](RISKS-AND-RED-TEAM-LEDGER.md#follow-up-boot-stalls-resolved-and-modules-cancelled) passed. The [third review](RISKS-AND-RED-TEAM-LEDGER.md#contained-modules-in-the-guest) adds every listed trap, the stack and growth limits, valid boundaries and 1,000 mixed cycles: 600 cooperative stops, 200 of them with a request unanswered, and 400 traps. The 1,000 cancellations this gate asks for remain. Visible UI, a real app and clean quit remain. |
| **G95-4 Hypercall** | Wrong domain, stale token, 68k bridge, faithful PPC and legitimate owner | Reject without side effects, preserve faithful exception state per §2.3 and accept only the authorized control. |
| **G95-5: Conformance Differential** | Run Retro68 `SheepOS Native` conformance suite on stock 9.2.2 + `CarbonLib 1.6` vs. 9.5 `SheepOS Native` | Pixel/return-code parity across all implemented APIs |

---

## 4. Parallel Engine Track: Multi-Core SMP (`CpuCount >= 2`)

Keep SMP independent. No second guest CPU has run code yet (**UNMEASURED**).

[Multiprocessing tracker #334](https://github.com/khawkins98/SheepStation/issues/334).
The two-CPU run on one host thread is a control for the concurrency test.

```mermaid
flowchart TD
    Vec["322 · Interrupt vectors"] --> One["329 · One G4<br/>Driver active and clean shutdown"]
    Tau["323 · Thermal registers"] --> One
    Flag["328 · Enhanced opt-in"] --> One
    One --> Layout["Preserve register layout<br/>Verify JIT offsets"]
    Layout --> Turns["Two guest CPUs, one host thread<br/>Prove reset, scheduling and IPIs"]
    Turns --> Concurrent["Two host threads<br/>Prove simultaneous guest work"]
    Cost["Single-CPU control<br/>Check translation cost"] --> Concurrent
    Concurrent --> Qualify["Qualify apps, devices and restore"]
    classDef cpu fill:#e4edff,stroke:#4167a8,color:#1e355e,stroke-width:2px
    classDef good fill:#def5ec,stroke:#16735b,color:#123d32,stroke-width:2px
    class One,Turns,Concurrent cpu
    class Qualify good
```

### 4.1 What the stock CPU driver needs

**VERIFIED** against the driver installed with 9.2.2 and Linux's public Core99
support ([feature.c](https://raw.githubusercontent.com/torvalds/linux/v6.1/arch/powerpc/platforms/powermac/feature.c),
[keylargo.h](https://raw.githubusercontent.com/torvalds/linux/v6.1/arch/powerpc/include/asm/keylargo.h),
[uninorth.h](https://raw.githubusercontent.com/torvalds/linux/v6.1/arch/powerpc/include/asm/uninorth.h)),
except where marked. **Live** means the driver used it in the
[scratch run](RISKS-AND-RED-TEAM-LEDGER.md#spike-b-what-the-stock-dual-g4-driver-asks-for).

| Piece | What the driver expects | Today | Live |
|---|---|---|---|
| Memory controller | Node `uni-n`, compatible `uni-north`, registers at 0xF8000000. Version at +0x0, arbiter +0x40, CPU number +0x50 | No node or registers | Yes |
| CPU nodes | One per CPU, `device_type` `cpu`, `reg`, and `state` other than `dead` | CPU 0 only, no `state` | Yes |
| Reset lines | `soft-reset` per CPU, GPIO 0x5b and 0x5c. Drive low, then release | Plain GPIO latch, no effect | Yes, CPU 1 |
| Clock and interrupt lines | `timebase-enable` 0x73, `cpu-interrupt-enable` 0x74 | Not modeled | 0x74 only |
| Second interrupt bank | OpenPIC CPU 1 window and interprocessor interrupts | Refused, [`dev_openpic.cpp:665`](../../../SheepShaver/src/machine/dev_openpic.cpp) | Window touched |
| Exception vectors | NanoKernel low-vector stubs read SPRG3-relative slots with translation off | System calls yes. Decrementer and external interrupts no. | Both used |
| Thermal registers | 7400 thermal assist unit, SPR 1020 to 1022. The driver polls for a valid reading with interrupts disabled | Writes dropped, reads zero. Boot hangs. | Yes |
| Reset entry | A reset CPU starts in boot firmware, which hands over to the driver. The driver writes a mailbox at physical 0x80 and 0x84 and its own code at 0x100 just before release (**VERIFIED**, seven boots). That the code reads the mailbox is **SUSPECTED** | None | Yes, writes only |

**Partial discovery only.** The driver reached reset signaling without guest
patches. Keep the contract behind a separate default-off lab switch under
`enhanced`. Require an unchanged device tree for ordinary enhanced and
faithful boots. Reset handoff and scheduling are **UNMEASURED**.

**Production boundary.** Use public processor manuals and the public platform
references above for device behaviour. Keep the local scratch patch
as experimental evidence only. Do not merge it or derive a replacement driver
from private observations.

**Vector audit, VERIFIED source at `e4914225c`.** [#322](https://github.com/khawkins98/SheepStation/issues/322)
can share a checked physical word reader with the system-call route. Check for
overflow before adding a slot offset, as in [sc_sprg3_route.h](../../../SheepShaver/src/include/sc_sprg3_route.h).
Preserve route-specific bounds and refusal behaviour. The system-call reader
allows mapped kernel data. The FP and AltiVec gates admit main RAM only.

For FP unavailable (0x800, +0x20) and AltiVec unavailable (0xF20, +0x3c),
[`ns_vec_gate_read32`](../../../SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp)
uses [`vm_read_memory_4`](../../../SheepShaver/src/kpx_cpu/src/cpu/vm.hpp),
which can consult translation. Test both slot and handler-prefix views.
Preserve existing handler checks, foreign routing and the
[G8 limits](../../newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md). A live
misroute on stock faithful remains **UNMEASURED**.

**Thermal dispatch, VERIFIED source at `e4914225c`.** The AArch64 emitter
in [ppc-jit-alu.cpp](../../../SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-alu.cpp)
declines `mfspr` and `mtspr` for SPRs 1020 through 1022. [#323](https://github.com/khawkins98/SheepStation/issues/323)
should use one model and record the actual execution path under JIT and
interpreter. Resolve the default-off setting once via `MachineConfigResolve`
and `MachineConfigInit`. No environment lookup in the instruction path.

### 4.1b Register layout and remaining engine work

**VERIFIED source and offline layout.** `Unix/sysdeps.h:143` defines
`KPX_MAX_CPUS 1`. Raising it used to make the reservation fields static, which moved
SPRG through the RAS ring eight bytes earlier and failed the build.
`powerpc_registers` now keeps one per-vCPU prefix at every count, and
`SheepShaver/tools/tests/test_vcpu_register_layout.py` compares it with the JIT's own
offsets for counts 1 and 2. CPU 1 stays disabled. The reservation is the pair
(valid, EA) in the interpreter and in compiled code. The interpreter's extra value
compare is gone: compiled `lwarx` never recorded a value, so mixed pairs failed at
count 2. The pair cannot see another CPU's store. CPUs that share one host thread
must clear it at every switch; CPUs on separate threads need the physical reservation
tested below.

The [Spike 5 layout](RISKS-AND-RED-TEAM-LEDGER.md#6-independent-review-and-offline-receipts)
admits shifted ADD bases and a scaled epoch load. The current hoist is conditional
(`src/cpu/jit/aarch64/ppc-jit-internal.h:3865-3879` under `kpx_cpu`). Exercise
load-only, store-only, both and neither, metadata clears, alternate register
pointers and fetch paths. Require every X20 source to point to a compatible
allocation. Include C TLB, occupancy metadata, fetch epoch, counters, callbacks,
fault routing and singleton `ppc_cpu` in the ownership audit.

**Remaining experiments.** Test physical reservations across interpreter and
inline JIT (`ppc-execute.cpp:13590-13670`, `ppc-jit-alu.cpp:2035-2140`), including
ordinary, alias, HLE and DMA stores, same-value writes and intervening writes
that restore the original value. A value comparison alone cannot observe those.
Prove per-CPU OpenPIC routing, IPIs, cross-CPU tlbie/icbi completion, code
retirement and Blue/HLE serialization. Per-vCPU code ownership still requires
synchronizing invalidation and execution. Do not assume multiple executable
mappings are available. Evaluate one owned arena with disjoint regions first.

**Taking turns on one host thread: VERIFIED offline, no guest.** `make -C SheepShaver
test-jit-register-bank-swap` runs two register banks in turns inside one CPU object. For turns
of 1,000 to 1,000,000 work units, two unrelated loops end as their solo runs do and a shared
lwarx/stwcx. counter is exact, in compiled code and in the interpreter's decode-cache lane. The
banks can differ in segment registers, a data BAT or the page table. Keeping cached
translations, keeping the reservation, or ending turns inside the lwarx/stwcx. loop each gives
a wrong answer. Interrupts, timers, devices, instruction translation, the BAT shadow arena and
idle are not covered.

### 4.2 Guest SMP milestones

**Four steps. Each must pass before the next.** They target stock universal
9.2.2, v02.28, Coherent VM actually on, and one enhanced Mac with private
storage. Keep faithful at one CPU. Never patch the reported count.

1. **9.3, one CPU with the real driver (Spike 7).** A scratch engine
   [reached Finder and shut down cleanly](RISKS-AND-RED-TEAM-LEDGER.md#follow-up-boot-stalls-resolved-and-modules-cancelled) (**VERIFIED**).
   Qualify the following changes separately, then combine them on one lab Mac.

   - **Vector reads.** Cover DEC, EXT precheck, the diagnostic and
     `ExcInjectExternal`. The scratch reader always consults the logical view
     and falls back to it if physical access fails. Remove both behaviours.
     Check slot arithmetic, alignment, RAM and mapped kernel data, excluding
     MMIO. Defer unresolved vectors. Test a stale nonzero logical word and
     trace a single source through refusal, retry, handler PC and acknowledgement.
   - **Thermal registers.** Give each CPU resettable state. Test disabled,
     invalid, equal, above and below threshold cases, sampling delay and
     interrupt behaviour against the selected processor specification. Drive
     time from the guest clock. Label synthetic inputs explicitly.
   - **Integration.** [#329](https://github.com/khawkins98/SheepStation/issues/329)
     requires #322, #323 and the [enhanced capability](https://github.com/khawkins98/SheepStation/issues/328).
     Enable the contract only on the opt-in lab Mac. Verify
     driver registration, actual VM state, Finder and clean shutdown on the
     same installed medium. Compare faithful and ordinary enhanced trees with
     their own baselines. Refuse suspend and restore before storage changes.

2. **9.3 to 9.5, two CPUs on one host thread.** Keep two complete register sets
   and per-CPU interrupt state. [The third review](RISKS-AND-RED-TEAM-LEDGER.md#8-third-review-spike-wave-of-31-december-2026)
   proposes, from reading the code (**SUSPECTED**), that this step needs no per-CPU translation tables: keep one engine object, swap
   the register set at `check_spcflags()` when nesting depth is 1, and empty the translation caches at
   every swap. Work in this order: a register-swap test with no guest, the second OpenPIC bank and
   IPIs, then a kill test that starts CPU 1 and checks whether the unmodified driver carries on.
   Bound each turn in guest work units, never in host time, even when
   JIT blocks form a cycle or one CPU idles. Test wakeups, shared
   timebase and IPIs. Check that reservations, translations and code are
   invalidated correctly across turns (§4.1b). Require two scheduled CPUs and useful
   work on each. One vCPU runs at a time. Host device threads can still race,
   so record input and timer delivery before comparing traces. This step
   cannot qualify parallel execution.
3. **Preview, two host threads. Not scheduled** until one named period program and operation
   dispatches work to both CPUs in step 2. Require the register and coherence work
   in §4.1b, two independently executing vCPUs, per-CPU interrupt delivery and a
   successful guest rendezvous. Observe both CPUs enter useful MP task code and make
   progress concurrently on separate host threads. Exercise a serial control
   and a time-sliced control with two tasks. Neither may score as parallel.
   Keep the preview opt-in and refuse unsupported suspend or restore before
   any disk changes. It need not wait for protected address spaces.
4. **Support.** Qualify VM pressure, device I/O, audio, input,
   Restart, shutdown and synchronized suspend/resume. Preserve or explicitly
   reject incompatible CPU topology before restore. Require reproducible
   benefit on a new app and an unmodified MP-aware workload. Publish results
   by application, operation and version. Keep higher CPU counts experimental.

**Kill rule.** If step 1 or 2 needs a patched guest binary or a forged result,
drop the stock-driver route.

**A second route worth one bounded trial.** The experimental
[New Classic](../../ARCHITECTURE.md) profile already serves the kernel's task
calls on the host and reports one processor (`machine/pseudo_kernel.cpp:1287`).
It could run MP tasks on real host threads with no CPU driver, reset line or
OpenPIC. It still needs the per-CPU register, reservation and code-cache work,
and runs without guest VM. Results there are not evidence about this profile.

### 4.3 Application compatibility and acceptance

[Apple's MP Services guide](https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/Multitasking_MultiproServ/03tasks/tasks.html)
distinguishes available processors from currently scheduled processors and
describes preemptive tasks within the creating process.

| Workload | What to expect and test |
|---|---|
| New C, C++ or Rust apps | Submit independent work to the same guest job queue. Size the pool to scheduled processors, retain the serial path and marshal UI work to Blue. |
| Existing MP-aware PPC applications | Exercise their original MP Services paths. [Seventeen Photoshop 7 filters, QuickTime and ColorSync](RISKS-AND-RED-TEAM-LEDGER.md#who-would-use-a-second-cpu) link the task and processor-count calls. Score one only after observing it dispatch concurrent work. Check identical output with MP disabled and enabled. |
| Single-threaded PPC and 68k apps | A second CPU cannot split a serial loop. An MP-aware plug-in or an explicitly accelerated service can improve that operation. Independent apps in separate Classic workers are a different form of parallelism. |

**VERIFIED source.** [CST-04](../../../SheepShaver/tools/guest-testbench/cst_mp_atomics.c)
launches four workers with 4,000 iterations each. It prints processor counts but
scores counters and invariants. It can pass without parallel execution.

**GSMP-1 (UNRUN).** Extend that workload to the planned 10 million operations.
Check MP initialization, both available and scheduled counts in the active
window, reservation loss, queue correctness, IPIs and translation shootdowns.
Correlate with host-observed execution per guest CPU and a host scheduling trace
showing actual simultaneous CPU use. Count distinct completed tiles, compare
against a scalar reference and verify cancellation and shutdown. A count of two,
a shorter elapsed time or two host helpers alone cannot pass. Use the
[measurement contract](RISKS-AND-RED-TEAM-LEDGER.md#live-acceptance-for-all-pages)
including matched work and single-CPU faithful controls.
