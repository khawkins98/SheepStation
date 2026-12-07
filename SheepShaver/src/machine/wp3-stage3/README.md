# WP3 Stage 3 exception-entry fixtures ([#3116](https://github.com/khawkins98/NewSheep/issues/3116))

The baseline is current main at preparation time, `04eb60cde848197ca58099959f9249b55765a149`.
It includes the landed Stage 1 experiment and precedes Stage 2. Scope follows the
[Stage 3 design](../../../../docs/planning/2026-11-13-CPU-CONTRACT-UNIFICATION.md#stage-3-one-applier-ns_wp3apply)
and the independent source scout at
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/wp3-3116-stage3-source.1Yp5wp/REPORT.md`.

From the repository root, run:

```sh
make -C SheepShaver/src/machine check-wp3-stage3
```

The target runs `check.py`, `check_candidate.py` and `check_wiring.py`.

The historical and applier-only runners need the pinned commit in the local Git object store.
All three require Python 3. The historical and applier-only runners use C++11, and the wired
runner uses C++17 for the Stage 2 witness. They build in temporary directories and compare
ordered traces against [the signed-off trace](old-entry.trace). The historical runner's `--print` displays a fresh observation without rewriting the baseline.

## What the trace covers

[The slice index](check.py) gives exact inclusive source ranges at the pinned commit.
The runner compiles those source statements and the production `ExcEnter`, injection/resolution
helpers, `VirtClock`, and FP/VMX planner. [The adapter](entry.cpp) plants the CPU and memory inputs,
selects the route, and records writes in order. Each `final` lists PC, MSR, SRR0, SRR1, SPRG0–3, r1,
LR, DAR, DSISR and DEC pending. SPRG0 is the KDP sentinel and SPRG3 is the planted vector-table
selector. Neither register may be written, including a redundant same-value write.

| Trace rows | Old path exercised and assertion |
| --- | --- |
| `ext-live`, `ext-static` | The live writer resolves the Alternate SPRG3 slot twice. The static row is the legacy D9 EXT branch inside DEC. It uses the configured target. Both save SPRG1/2 before SRR0/1 and consume the host edge after MSR and PC. No EXT writer in this matrix omits the SPRG saves. |
| `dec-published`, `dec-bare`, `dec-legacy-kdp` | The published route resolves the Alternate SPRG3 slot and clears the DEC latch before the two SPRG writes. Bare and legacy clear before their common SRR/MSR/PC tail and preserve the initial SPRG1/2 sentinels. The legacy shim's actual writes save through the planted KDP/ECB, then update GPRs and CR before SRR0/1. Guest memory, the fixed rotate and CR0 with XER.SO clear use fixture adapters. |
| `dec-unresolved` | The Alternate slot contains `deadbeef`. The actual resolver returns zero, the old branch requests re-poll, and the real clock latch remains set with every seeded register intact. |
| `sc-live`, `sc-static` | Both entry sites and the two glue SPRG writes. SC saves the distinct successor `5004e4f4`. |
| `program-live`, `program-static`, `program-probe` | Three register writers and both glue SPRG writes. The trap saves `5004e4f0` with the trap cause in SRR1. The probe target is a diagnostic override. |
| `dsi-scalar`, `dsi-composite` | The scalar and composite write statements run with synthetic plan getters. DAR and DSISR precede SPRG1/2. The System-table translation-miss load and store operands match the existing planner fixture. Both restart at `5004e4f0`. |
| `isi-fetch` | Exact shared apply function with synthetic plan getters for a translation miss at `5004e4f0`, matching the System-table IR-only case in the planner fixture. |
| `fp-unavailable`, `vmx-unavailable` | The planner accepts planted historical handler prefixes. FP writes r1 to the handler and LR to `824`. VMX writes r1 to `f20` and LR to the handler. Both write r1/LR after architectural MSR and before PC. |

The actual architectural MSR setter runs with recording substitutes at its observer and MMU
boundaries. The selected diagnostic invalidation and MMU conditions are true. The observer records
the PC it sees when MSR is committed. PC-last therefore refers to architectural register writes.
EXT edge consumption remains after PC. The runner compiles two mutants of the pinned ISI slice
as positive controls. PC-before-MSR changes the event order and the observer's PC. Raw MSR still
writes the same value and lacks the setter callbacks. Both controls change only the ISI trace and
preserve its final state.

## Candidate applier

The candidate runner compiles the current production `powerpc_cpu::apply_exception_entry` body
and plan header with the same recorder and pinned architectural MSR setter. Its adapters build
plans at the fixture boundaries. Fifteen rows apply a transition and reproduce the historical
write order, callback order and final state. Unresolved DEC exits in the historical resolver slice
before the adapter can call the candidate. Two additional controls select SPRG1 alone (a same-value
write) and SPRG2 alone (a zero write).

The applier writes DAR/DSISR, the selected SPRGs, SRR0/1, architectural MSR, unavailable-stub
r1/LR and finally PC. Vector reads, re-poll, the DEC latch, legacy KDP guest memory and GPR/CR
setup, and EXT host-edge consumption belong to callers. Those receipts come from the shared
fixture adapter and pinned caller slices. MSR invalidation, observer PC and MMU notification come
from the setter. The candidate mutations move the PC write before MSR or replace the setter with
a raw assignment. Each changes all 17 applying traces and preserves their final states. Early PC
makes the observer report the handler PC. Raw MSR drops all three setter receipts.

## Historical fixture limits

- In glue `4900–5231`, published DEC resolves and rejects the live slot first. A resolved slot permits
  low-memory alias, hardware-info and VIA publication, then conditional IPL halfword mirror
  (`5067–5099`, including Stage 1's write gate), other mirrors and optional guest-memory work. The
  transition is composed and checked before the latch clears. An unresolved slot returns before
  the publication/mirror block and clear. The intervening block is source-audited.
- In glue `7174–7297`, live EXT resolves the slot, publishes hardware info and VIA data, performs
  guarded KDP/IRP work, then re-resolves through `ExcInjectExternal`. Edge consumption after PC is
  represented by a callback receipt. OpenPIC retirement and edge internals are source-audited.
- In execute `1187–1206`, the live program route republishes ECB and applies the resume redirect
  before resolving the vector. Program shim patch callbacks precede its SPRG writes in glue
  `13633–13637`. These side effects, surrounding telemetry, and trap/SC dispatch are source-audited.
- The DSI/ISI planner tests run the real private plan builders separately. The fixture covers
  the DSI write tails and the shared ISI applier. Dispatch, operand/transaction admission and the
  two fetch call sites in `ppc-cpu.cpp:43123,43610` are source-audited. The older unavailable path at
  `ppc-cpu.cpp:33463–33490`, physical vectors and D9/P7 retirement remain outside the applier fixture.

## Current call-site coverage

`check_wiring.py` compiles current source slices under the real startup selector. Since `#3269`
retired the pre-WP3 applier fallbacks, both `line` and `line,apply` resolve to `stages=line,apply`
and run the shared applier unconditionally (with the line witness off and on). The fixture counts
entries to the actual applier body: 17 rows call it once and four rows have zero calls. Each
applier mutation changes the 17 wired traces with identical final architectural registers and
leaves the four excluded traces unchanged.

| Design routes | Actual code compiled and adapter boundaries |
| --- | --- |
| D1 live EXT and D9 legacy static EXT | Live EXT compiles the two resolvers, pre-EXT hardware/VIA calls, entry writer, and edge consumption. Initial sentinel and a vector that vanishes between reads are exercised through the resolver with a real `HostExtInputLatch`. Both retain the same input receipt. Successful live EXT consumes it after PC. The D9 branch inside DEC compiles and delivers through its old writer in both arms. It also consumes its edge after PC. There is no separate supported static D1 writer. The adapter plants pending input and models the publication calls and vanishing slot. |
| D2 published, bare and legacy KDP DEC | The live SPRG3 resolver rejects the sentinel, requests re-poll and leaves a real DEC latch set before any publication. For a resolved vector the named DEC prelude calls alias, Hnfo and VIA adapters while the latch is set. The real latch clear follows publication and precedes the writes. Published saves SPRG1/2. Bare and legacy omit both saves. The D9 legacy DEC KDP shim retains its admission, memory writes and GPR/CR setup. Only the shared D2 SRR/MSR/PC tail joins the applier. Branch choice, guest RAM and CR/rotate primitives use test inputs. |
| D3 live and static SC | Both C++ writer tails and the glue SPRG save guards. The SC successor is distinct from the interrupted PC and is compared with the historical trace. |
| D4 live, static and probe program | All three writer tails and glue save guards. The live prelude issues ECB republish and the resume redirect before vector resolution. The arena control models a continuation copy into the live EDP and checks its order before vector lookup, SPRG/SRR and PC. ECB, redirect and program patch effects are adapters. Diagnostic probe admission is driven by the adapter. |
| D5 scalar and composite DSI | Both write tails and the production conversion into the shared entry plan. Synthetic plan getters supply DAR, DSISR, saves, restart PC and handler. DAR/DSISR lead both SPRG saves and the SRR bracket. The private plan producers are exercised by their standalone tests. |
| D6 JIT and interpreter ISI | Each actual call is extracted from its own FaultAtEntry or FaultPrepared branch. The interpreter slice includes the fetch-loop continue. Both feed the shared production apply helper. The adapters supply admitted outcomes and drive the extracted sites directly. Fetch validation, JIT accounting and full loop dispatch are outside the slice. |
| D7 FP and VMX unavailable | One shared writer with two distinct stub plans from the real planner. r1 and LR follow architectural MSR and precede PC. The older v02.27 unavailable code keeps its independent route. |

The wired fixture compiles the current architectural MSR setter and Stage 2 line witness with
recording observer/MMU substitutes. A separate synthetic EE rise at depth 2 samples a planted
pending source exactly once with the witness armed, including caller and depth. It samples
nothing with the witness off. Normal exception entry rows produce no EE rise in either arm.
SC, program, DSI and ISI also exercise their before/after SRR calls with a recording
sink that checks the route class and site, old PC, prior saves and both SRR values. Stage 1's
actual IPL mirror body is covered by `test_wp3_stage1.py`. The other DEC mirrors, the EXT IRP
work, nested interpreter admission and live hook-witness liveness remain source-audited here.
The Stage 2 line fixture independently exercises actual opcode and nested-return boundaries. The
program or DEC publication receipts show invocation and order, with guest memory effects
limited to the adapter map. P7 and other D9 retirements remain separate. No Stage 3 selector
check was added to the JIT fast edge.

## Qualification after Stage 2

The provisional replay uses the reviewed Stage 2 treatment while its qualification is pending.
On the accepted-main integration, repeat the wired comparisons with the accepted Stage 2 seam
and qualify the applicable `line` state. Register the focused fixture in the integration gate
where the pinned commit is available. Run the exact-head `task-observer` gate and the unchanged `test_exc_core`,
`test_exc_inject`, `test_exc_chain`, `test_guest_dsi_live`, `test_guest_isi_live` and
`test_vec_unavailable_nk` targets on the replay.

Guest results are **UNMEASURED**. Use `newworld-native-product-v0228`, Mac OS 9.2.2/v02.28,
Coherent Memory, VM off, private installed disk and stock unarmed ROM 68k recompiler.
Compare matched arms through application use and clean Shut Down. Bind logs to the launch
lease and exact binary. Record READY, the authenticated application save, POWERDOWN, clean exit
and DSErr. Keep the normal lifecycle runs free of the tripwire.

- Set `NS_READY_CPU=1` on both measured arms. At READY, `[READY-INSN]` measures macOS
  whole-emulator host instructions and cycles, including helper threads. It also carries the
  delivered/deferred exception tuple at READY. `[READY-WORK]` reports C dispatch blocks and
  regions on the JIT lane, up to 4096 dispatches after READY. Native chained or inline-lookup hits
  can bypass this counter. Record both receipts alongside the matched run identities.
- Set `NS_EXC_CENSUS=1` on both arms for `[EXC-CENSUS]` totals and program slots. It covers
  DEC, EXT, SC and program deliveries and reports elapsed windows since the first covered
  delivery plus exit totals. It has no DSI, ISI or unavailable class. The narrower
  `[DSI-BAND]` prepared-fault census, `[GUEST-IJIT]` entry-fault line and `[FP-GATE]` /
  `[VEC-GATE]` receipts are bounded to their own routes and gates. Missing route-local liveness
  leaves that route unmeasured. QEMU can check early class/source mix through Happy Mac.
- Per-class **bridged instruction** counts on the regular installed path are **UNMEASURED**.
  `jit_phase_*` records top sites during an admitted phase, with an inline aggregate and
  overflow, and cannot reconstruct the class histogram from those rows. `[READY-WORK] j2i`
  counts dispatch falls into the interpreter. These measurements are distinct from inline
  bridges and exception deliveries. `NS_CONTRACT_TRIPWIRE=1` deliberately routes eligible
  native sysreg instructions through the bridge, changing the population.

## Inline-bridge witness

Use `NS_WP3_BRIDGE_COUNTS=1` on a separate matched diagnostic pair. Only the literal `1`
arms the counter, independently of `NS_WP3`. Disarm the tripwire and route-changing observers
and collect uninstrumented instruction/work receipts separately. The AArch64 inline bridge
calls `powerpc_cpu::jit_interp_one` synchronously on the CPU thread. Each callback entry
increments a total and one class before running its handler. Classes are decoded mnemonic IDs.
Operand and flag variants share the same class. The decoder also gives `dst` and `dstst` a
shared ID, reported as `dst`. The SheepShaver extension is `sheep`. Invalid and unrecognized
IDs go to `other`. Class coverage spans every PC and includes nested calls. The callback
counts instruction attempts, including ones whose handler subsequently traps. Interpreter
execution through the whole-block fallback or through cached and uncached loops, native
instructions, and actual exception deliveries each require separate measurements.

`[WP3-BRIDGE] armed version=1 pid=N` marks startup opt-in. Each subsequent `[WP3-BRIDGE]`
line gives `version`, `pid`, `seq`, `phase`, `total`, `class_sum`, and a comma-separated
`classes` histogram. Every summary is cumulative from process start. The histogram always
includes `other` and omits zero mnemonic buckets. `ready` reuses the settled Finder hook,
`shutdown-request` uses the app's pre-Power-key request, and `exit` uses guest power-off
after CPU unwind. Bind each line to the exact binary and slot lease. Require the arm line,
the expected phase endpoints with increasing sequence, monotonic class and total counts,
and equality of the class sum and total at each endpoint. Subtract matching cumulative
receipts to get each window, and require a positive total delta in both arms before scoring
a zero class or unchanged mix. An absent receipt or an enabled zero-total window leaves
that window **UNMEASURED**.

READY to shutdown request includes the intervening application use and any surrounding
idle. Authenticate the application save separately. Shutdown request to exit covers the
app-driven shutdown path if the request was observed. Direct guest shutdown may lack the
request receipt. A host quit, reset or crash cannot supply an unwound guest power-off
endpoint. Pair the exit receipt with POWERDOWN, clean DSErr and a clean process exit.

On a built AArch64 emulator, run the asset-free opcode fixture:

```sh
python3 SheepShaver/jit-test/run-wp3-bridge-counts.py /path/to/raw-logs
```

It reads the actual emitter's `opcode-test` summary after driving compiled blocks and
checks operand aliases, the shared DST mnemonic, disabled selectors, and armed controls
without callback entries. Its standalone execution leaves the guest lifecycle endpoints
unmeasured.
