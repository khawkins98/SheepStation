# Emulator research, 25–26 December 2026

[Wider review](#wider-review-26-december) · [Coverage and repository list](#coverage-record) · [How to repeat the search](../UPSTREAM-LINEAGE-SYNC.md#refresh-procedure)

We screened 597 reachable GitHub repositories and retained four unresolved names
for retry. We examined selected work in 50 repositories. The [coverage record](#coverage-record)
lists what still needs a closer look, including 44 repositories with recent activity.

The experiments below are research leads for SheepStation [aa553a87c](https://github.com/khawkins98/SheepStation/commit/aa553a87c).
They carry no decision to adopt a change. The [rotate-mask tests](#1-check-what-the-rotate-tests-actually-encode)
are a concrete example of how an external change led to a local finding.

We followed selected changes around December 18–25, plus older work worth revisiting,
from the [fork inventory](../UPSTREAM-LINEAGE-SYNC.md#ecosystem-inventory-2026-12-25).
We also searched independent repositories for PowerPC and Macintosh emulators and mentions
of SheepShaver in READMEs. PR states were checked on December 25–26. We read source and
discussions and decoded local fixtures. We did not run donor code or boot a guest.
All proposed outcomes below are tests to run. No runtime defect or speedup is established.

**For guest comparisons** use universal Mac OS 9.2.2, v02.28, 256 MiB, an isolated copy
of the installed disk and a recorded guest VM setting. Verify the actual input, display
or network path under test. Keep VM-on and VM-off results separate.

## Where the search paid off

- The default tips of [cebix](https://github.com/cebix/macemu/commit/0fc600a0ea8424130dbde627f6f3f752a229e978),
  [kanjitalk755](https://github.com/kanjitalk755/macemu/commit/f86d477a7610291a1f6ecbb24faa581f32e9c4f5)
  and [rcarmo](https://github.com/rcarmo/macemu-jit/commit/ba4a541f7afb554069e7401841a48bbbf71004b2)
  matched the same-day inventory. The more promising leads came from side branches,
  independent projects and tests in other emulators.
- **New to this survey** are Ptolemy-Ports (repository created December 23),
  PocketBasilisk (December 21), Centris (December 17), Darling’s extracted Dolphin PPC
  core (December 5) and POM68K (November 22). Creation dates describe GitHub repositories,
  not the origins of their code. Their individual changes are linked below.
- **Credit and reuse.** Names identify the author of the cited work or the published account.
  Licence notes identify the file when possible, otherwise the repository. Treat every idea
  here as a research reference. Before any port, check the exact files, dependencies and
  notices under the [donor policy](../../CONTRIBUTING.md#sources-and-donor-policy) and
  [record credit](../FORK-ECOSYSTEM.md#attribution-policy). A repository licence alone
  does not clear a file for reuse.

## Three small experiments to run first

### 1. Check what the rotate tests actually encode

Dolphin’s **dok.slade (dokslade)** and reviewer **JosJuice** simplified how the x86 JIT
determines whether a masked result can be negative in [merged PR #15147](https://github.com/dolphin-emu/dolphin/pull/15147)
([commit](https://github.com/dolphin-emu/dolphin/commit/be95d64ae89e4ae35610610660f3382ce3cdc66b),
`Jit_Integer.cpp`, GPL-2.0-or-later). That led us to decode the actual words in
[SheepStation’s run.sh](https://github.com/khawkins98/SheepStation/blob/aa553a87c51ac5c9fb03ac98da70ce4f2feb3eec/SheepShaver/jit-test/run.sh#L960-L967).

| Fixture | Word | Intended SH, MB, ME | Encoded SH, MB, ME |
|---|---|---|---|
| `fuzz_rlwinm_swap16` | `5463801E` | 16, 0, 31 | 16, 0, 15 |
| `fuzz_rlwinm_wrapmask` | `5464001E` | 0, 28, 3 | 0, 0, 15 |

Both have Rc clear. Extract the five-bit fields by shifting right 11, 6 and 1 bits,
respectively, then masking with 31. Preserve the existing cases under accurate names.
Add the intended full swap and a wrapping record-form case (`54640707`). With
`r3 = ABCDEF01` and SO clear, require `r4 = A0000001`, CR0 LT and a taken immediate
`blt`. Read CR separately with `mfcr`. Compare interpreter and JIT to the explicit
expected values. This finding is confined to those two named cases.

### 2. Can a fast click turn into a drag?

**Alexandre Lollini (alollini)** split large mouse deltas in
[ShapeShiftShaver](https://github.com/alollini/ShapeShiftShaver/commit/230fbe6871e2d0f4733c943828999fff6818dad2).
**Alexei Svitkine (asvitkine)** delayed queued button changes until the final packet in
[macemu #103](https://github.com/asvitkine/macemu/pull/103)
([commit](https://github.com/asvitkine/macemu/commit/4f23f94e8fd768742971e3ac2f6f19a049c05f8e)).
Both `BasiliskII/src/adb.cpp` headers credit Christian Bauer, GPL-2.0-or-later.

SheepStation already splits motion. In [adb.cpp](https://github.com/khawkins98/SheepStation/blob/aa553a87c51ac5c9fb03ac98da70ce4f2feb3eec/SheepShaver/src/adb.cpp#L1796)
the hardware path dequeues a button before clamping movement. Feed a 600 × 400 relative
move and a same-tick press/release. Capture each packet at both widths. Require one click
at the destination and no intermediate drag. A button already held before motion must
still drag. Exercise the HLE path separately. A USB-only run cannot answer this question.

### 3. Retry the same store after fixing its permissions

**Yang Liu (ksco)** moved pointer updates past potentially faulting x86 writes in
[Box64 #4970, open](https://github.com/ptitSeb/box64/pull/4970)
([head](https://github.com/ptitSeb/box64/commit/663211c1e70ab33d7afde0139dd49b7b70c2a5ed),
[MIT at root, ptitSeb](https://github.com/ptitSeb/box64/blob/663211c1e70ab33d7afde0139dd49b7b70c2a5ed/LICENSE)).
The transferable question is when the guest observes a register update.

Extend the [existing stwu hit and fault cases](https://github.com/khawkins98/SheepStation/blob/aa553a87c51ac5c9fb03ac98da70ce4f2feb3eec/SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/xlate-fast-hit-fixture.inc#L3968).
Alias source and base, fault on a read-only page, repair permissions and retry from
the saved PC without resetting registers. Require unchanged memory and base on fault,
then exactly one write of the original base and one base update. Repeat for `stwux`.

## JIT correctness and diagnostics

| Source and credit | What to try in SheepStation |
|---|---|
| **Ptolemy-Ports**, alollini, [page reuse test](https://github.com/alollini/Ptolemy-Ports/commit/0e039d5857a650c73e1c208723cde78626ab1c11). `ports/lab/trap-test.c` says GPL-2.0-or-later. Separate x86-64 translator and third-party notices. | Refill the same physical page with three tiny programs returning different markers, including via an alias. Compare a normal guest cache flush with the donor’s zero-and-refill experiment without `icbi`. Only assert architectural behavior where the guest contract requires it. Record stale dispatches separately from needless invalidations. |
| **POM68K**, Arnaud Verhille (habib256), [deadline sweep](https://github.com/habib256/pom68k/commit/0246e50c5714914c78fd545e7f029d5845b5685e). `jit_run030_test.cpp` GPLv3, study only. | Sweep a synthetic interrupt across each permitted exit of one short segmented PPC loop. Compare guest PC, CR, pending interrupt and memory at the handler and at return against the interpreter. Deliberately skip one poll in a test double to prove detection. The 68030 clock model does not transfer. |
| **Dolphin**, Sintendo, [open #15155](https://github.com/dolphin-emu/dolphin/pull/15155), [head](https://github.com/dolphin-emu/dolphin/commit/da76ec1c8ff42acb1f58b961d01d5861082d9ec2). `JitArm64_Integer.cpp` GPL-2.0-or-later. | Stress `addme` and `subfme` with the unused B field zero under register pressure. Cross r0, destination aliasing the source and a distinct destination with both carry inputs and Rc states. Compare GPRs, CA and CR0. |
| **Dolphin**, Phillip May (Flipphone22), [merged #15148](https://github.com/dolphin-emu/dolphin/pull/15148), [commit](https://github.com/dolphin-emu/dolphin/commit/20a98168b48157a79d1d67b9cdca16f174ec9ede). `JitAsm.cpp` GPL-2.0-or-later. | In `NS_MMIO_THUNK_SELFTEST`, log byte ranges written for auxiliary code and ranges covered by host instruction-cache maintenance before first use, patch and reuse. Omit a range only in the accounting test and require detection. |
| **BookMac**, Scott Chamberlain (spc6486), [bookmac interrupt stress](https://github.com/spc6486/macemu/commit/769ecb34193bcb54b6381529a05d33e07894c0db). `irq_flags.cpp` has no explicit header. | Our `spcflags.hpp` already uses atomics. Race a pending interrupt, nested callback return and outer stop. Count lost or stale requests and require a single stop to be honored at depth one. Repeated quit requests deliberately escalate. |
| **SheepRazor**, Isaac Braud (ibraud), [#59](https://github.com/ibraud/SheepRazor/pull/59), [strict mode](https://github.com/ibraud/SheepRazor/commit/453cafc6867291ddb271f92ca3126c5fab1881fd). `strict_mode.cpp` GPL-2.0-or-later. | Expand the optional illegal-opcode diagnostic to a child-process test matrix including unknown EMUL_OP and native selectors. Require the correct guest PC before a sentinel runs, while handled VM faults still resume. Keep production defaults. |

## Guest input, graphics and app integration

**Route an app shortcut to the machine that owns its disk.** Brian Peat (brianpeat)
uses [disk-aware Dock shortcuts](https://github.com/peatlabs/beige-box/commit/23dd17851adbf8b6cf59211d6b9cdbcc5e36972d)
on `peatlabs/beige-box` branch `midi-mac`. This is a different project from
`AgentiLoop/BeigeBox`. Try two profiles referencing one disk. For a user-initiated
launch with Guest Agent access already enabled, resolve the lease holder and open only
in that machine. Decline ambiguous ownership, missing permission or a disabled agent.
Verify there is no second writable attachment. Design reference only. `MacApp.swift`
lacks a grant and the [GPLv2 text](https://github.com/peatlabs/beige-box/commit/d7bc85b379229ecaf1b2ac5976300723577272a0)
appeared later.

**Make a blocked tool cancellable.** Pit Förster’s
[PocketBasilisk control port](https://github.com/LoetLuemmel/PocketBasilisk/commit/0fdd94f7d4ab10995cfd8fef27ce92b63dde3e7d)
sends Command-period through ADB when in-guest automation is busy. Test an existing
authorized input path with a foreground MPW tool, a dialog and a guest that has
stopped polling. Confirm actual cancellation and modifier release, and report a timeout
for the unresponsive guest. Do not expose a new listener or bypass physical input
priority. LoetLuemmel repository, GPLv2 text, no explicit grant identified in the
`pb_control.mm` header.

**Exercise international typing.** Förster’s open [PocketShaver #60](https://github.com/carbjo/PocketShaver/pull/60)
([German layout](https://github.com/LoetLuemmel/macemu/commit/22353535b3d399fe11b98100d44f7e6fbfff965c))
and [macemu #3](https://github.com/LoetLuemmel/macemu/pull/3)
([key timing](https://github.com/LoetLuemmel/macemu/commit/c7007bea092d13d009c17167f071b53cc6755410))
separate physical key choice from hold time. Carl Björkman (carbjo) contributed to
the discussion. Compare 5 and 30 ms synthetic taps, with and without a modifier lead,
in German and US SimpleText. Check saved bytes and the next unmodified key. iPad
results need local confirmation. `InputInteractionModel.swift` credits Björkman but
lacks an explicit grant. Use synthetic cases without copying Apple keyboard tables.

**Measure cursor latency on a quiet desktop.** Joshua Liebowitz (taquitos) moved
[SDL2 presentation after guest cursor drawing](https://github.com/taquitos/macemu/commit/d718d1d0602ad98432f31b689d6249da6bcc22b2)
on `bpi-cm4` (BasiliskII, Linux, Mac OS 8.1). SheepStation’s SDL3 path already
presents cursor-only changes. Time a motion event through guest cursor work to the
first matching frame. Compare median and 95th-percentile stale frames with animation
on and off, separately for Direct Pointer. Christian Bauer, `emul_op.cpp`,
GPL-2.0-or-later.

**Split GPU measurements by operation.** Isaac Braud’s [SheepRazor #60](https://github.com/ibraud/SheepRazor/pull/60)
([glbench](https://github.com/ibraud/SheepRazor/commit/9f54a5ce03710475f21f6f7a63badfe2479f2034),
GPL-2.0-or-later) suggests adding separate upload, draw and readback cases to
[OpenGLFrontProbe](../../SheepShaver/e2e/run_host_opengl_pixel.py).
Hold pixel output and synchronization constant. Only if repeated draws dominate,
study **pappadf**’s [Granny Smith #542](https://github.com/pappadf/granny-smith/pull/542)
([Voodoo2 texture reuse](https://github.com/pappadf/granny-smith/commit/b192671dbe88c7c9c7ad3c1dba9fd82f4cdeeb0c),
MIT at root). Count repeated resolves and force a texture change and eviction.
Require changed pixels after both. The Voodoo2 implementation targets different hardware.

**Explain resource-fork differences.** Mihai Parparita (mihaip) added
[structured resource views](https://github.com/mihaip/infinite-mac/commit/196077b5cf0eb533fab7e4e7b759c8a12568ad96)
in Infinite Mac. Try a read-only diagnostic alongside `test_extract_hfsplus_resource.py`
that reports type, ID and the first changed field of a synthetic string list or menu
before and after a Work Disk replacement. Reject truncated lengths and preserve opaque
types. Apache-2.0 at root, independent implementation under SheepStation’s engine policy.

## Device and transport tests

| Credit and evidence | Experiment and decision |
|---|---|
| **Isaac Braud**, [SheepRazor #62](https://github.com/ibraud/SheepRazor/pull/62), [multicast allocation](https://github.com/ibraud/SheepRazor/commit/91f2a88eba905b1a2a0cb385230cde14ffc55374). `ether.cpp` GPL-2.0-or-later, Marc Hellwig, Christian Bauer and Braud. **Pit Förster**, [LoetLuemmel/macemu restart branch](https://github.com/LoetLuemmel/macemu/commit/6674442ee9fef49cc7fdf302351f540303c56128), `SheepShaver/src/ether.cpp` GPL-2.0-or-later. | Trace the loaded `EthernetDriverFull.i` and `ether_ndrv_patch.h` path. Cycle multicast joins and leaves with traffic across Special → Restart. Count deferred guest heap calls, callbacks into the old guest and delivery after reopening. Host transport reset already exists. Consider a bounded pool only if reentry occurs, then test exhaustion and recovery. |
| **Eckhart Köppen (ekoeppen)**, [upstream #341](https://github.com/kanjitalk755/macemu/pull/341), [serial cancellation](https://github.com/kanjitalk755/macemu/commit/0d5cd71541a80d322b09051102a324d823d909c2). Christian Bauer, `serial_unix.cpp`, GPL-2.0-or-later. **Brian Peat**, [dual-port MIDI](https://github.com/peatlabs/beige-box/commit/5c3bf3748fa6677301944ab5ca6cb361ecafdd53). `keyspan_usb.cpp` GPL-2.0-or-later, cites InnoSys. | Local cancellation pipes already have blocked-pipe tests. Use two pseudo-terminals with synthetic data paced at 31,250 baud. Block input and backpressure output. Cancel one direction, reopen and check byte order, isolation and the first byte after reconnect. Hardware support would need its own evidence. |
| **Pit Förster**, [AppleBridge #434](https://github.com/LoetLuemmel/AppleBridge/pull/434), [framing regression](https://github.com/LoetLuemmel/AppleBridge/commit/941631d9ec78267ab55982c6d37b08d7b32a7ced), MIT at root. | A text terminator consumed the first binary byte. Our RPC framing differs. Test every split of a small length-prefixed response and two responses coalesced, with CR, LF and zero leading bytes. Require exact payloads, correct next-message alignment and prompt EOF handling. |
| **Dan Young (idleyoungman)**, [Snow repeated data-out test](https://github.com/twvd/snow/commit/ca3b1a97e3e19a8f8458e5394a99b0c535d2e5d9). MIT at root, Thomas W. | Transfer the test pattern from SCSI to `test_dev_atapi_dma.cpp`. Use a supported multi-part read split across descriptors. Check residual counts, byte order and completion at each boundary, including a short last segment. Do not assume SCSI signalling on ATAPI. |

## Keep as cross-checks

- **Centris**. Adam Londero (alondero), [#129](https://github.com/alondero/centris/pull/129),
  [carry tests and whole-program fixtures](https://github.com/alondero/centris/commit/6adc397584c8c8068e60e3be01564eff15f2230c),
  MIT at root. SheepStation already has `xer_srawi_carry` in `jit-codegen.json`.
  The useful extension is a tiny original guest program whose expected pixels are
  derived independently from its arithmetic and drawing calls. Deliberately reverse
  subtraction operands to prove the image comparison catches it.
- **Darling’s Dolphin PPC core**. Cristian Magherusan-Stanciu (cristim),
  [#91](https://github.com/darlinghq/darling-dolphin-ppc/pull/91),
  [fused multiply-add tie handling](https://github.com/darlinghq/darling-dolphin-ppc/commit/2f244c0a1d7d4e1c0bb1e716d2f09fd98df478a9).
  Dolphin Emulator Project, `Interpreter_FPUtils.h`, GPL-2.0-or-later.
  [Local fused tests](https://github.com/khawkins98/SheepStation/blob/aa553a87c51ac5c9fb03ac98da70ce4f2feb3eec/SheepShaver/jit-test/run-scalar-fp-fused.py#L122)
  already exercise double rounding. Compare adjacent values on either side of a tie,
  signed variants and FPSCR flags with Pit Förster’s open
  [LoetLuemmel/macemu #4](https://github.com/LoetLuemmel/macemu/pull/4)
  ([head](https://github.com/LoetLuemmel/macemu/commit/d44141a4ba89fb0268f5763c71879cf8f46e69f3),
  `ppc-operations.hpp` GPL-2.0-or-later). Require independent G4 evidence
  before changing semantics.

## Provenance notes

The cited ShapeShiftShaver, peatlabs/beige-box, PocketBasilisk, LoetLuemmel/macemu,
AppleBridge, Centris and Darling commits include AI co-author trailers. Preserve the
human attribution and review the actual changes before reuse. The two Dolphin merge
commits credit JosJuice as merger. The linked PRs identify the patch authors.

For follow-up, start from the linked commit even if the topic branch has moved. Record
a local failing case or a measurable user benefit before proposing a port. Keep the
[existing pickup decisions](../UPSTREAM-LINEAGE-SYNC.md#pickup-queue) in the ledger.
## Wider review, 26 December

**First follow-ups from the wider pass.** Try the UTM and MAME cases together to
separate unnecessary recompiles from necessary invalidations. Check Retro68’s open PR
before maintaining another resource build workaround. For a guest-facing improvement,
start with cat7’s floppy geometry tests. Each has a specific local path to exercise.
The [coverage record](#coverage-record) distinguishes source reading from metadata.

### Translation, memory and timing

- **Device writes and translated code.** Steve Shreeve (shreeve), [UTM #8306, open](https://github.com/utmapp/UTM/pull/8306),
  [qemu/keep-code-before-write](https://github.com/shreeve/UTM/commit/d7e95cfe3b75e5761c11c40b07bd28aaad6dde1b).
  Extend `content-reuse-fixture.inc` with DMA writes after the code on the same page,
  overlapping code, and crossing a page boundary. Count unnecessary compilations
  separately from stale instructions. The reviewer used a different DMA workload.
  UTM is Apache-2.0, the [QEMU target](https://github.com/qemu/qemu/blob/v10.0.12/accel/tcg/tb-maint.c)
  credits Fabrice Bellard, LGPL-2.1-or-later. Patch terms unverified.
- **Refill versus remap.** R. Belmont (rb6502, arbee), [MAME PPC page exits](https://github.com/mamedev/mame/commit/01736f8a33935e622a89fa073b455311a28a3340).
  Compare guarded cross-page chains after a refill with unchanged physical mapping
  and a remap to different instructions. Require the new result after remapping.
  Measure recompiles and guard exits separately. Avoid importing 603 assumptions.
  `ppcdrc.cpp` and `ppcfe.cpp`, BSD-3-Clause, Aaron Giles and Belmont.
- **Discontinuous blocks.** Exzap, [Cemu’s guest ranges](https://github.com/cemu-project/Cemu/commit/922f61793c7473c3e8957b4b3be734e06849aa81)
  (MPL-2.0 at root), and Elad Ashkenazi (elad335), [RPCS3 draft #15308](https://github.com/RPCS3/rpcs3/pull/15308)
  ([head](https://github.com/RPCS3/rpcs3/commit/660a37c7a0595f34abc1ae4789ece546628bf88e),
  GPLv2 text at root). Count identical blocks in memory, exclude PC-relative targets,
  then patch one twin and a gap between ranges. Require independent invalidation.
  The draft has boot concerns. Keep this experiment observational.
- **Host versus guest pages.** Shuren81, [Xenia Canary offset handling](https://github.com/xenia-canary/xenia-canary/commit/7db37093dae81e91c60b7198d779d23b75d14631).
  Compare fast and slow MMIO addresses either side of a 4 KiB guest boundary inside
  one larger host page. Check byte order and callback count. `a64_seq_memory.cc`,
  BSD-3-Clause, Ben Vanik.
- **Sparse cache backing.** Justin Becker (javelina-pkwy), [FEX #6040, open](https://github.com/FEX-Emu/FEX/pull/6040),
  [head](https://github.com/FEX-Emu/FEX/commit/8ee20eca7655f14b4ad94da248ee7c05bb2a9591),
  `LookupCache.cpp` MIT. Measure resident and dirty pages, misses, faults and restart
  cost after sparse fills on macOS before considering granular release. Linux virtual
  size alone cannot predict Darwin footprint.
- **Dynamic probes.** Richard Henderson, [QEMU Patchwork v4 51/52](https://patchwork.ozlabs.org/project/qemu-ppc/patch/20261222110135.3769238-52-richard.henderson@linaro.org/),
  reviewed by Philippe Mathieu-Daudé. Proposal to narrow TLB flushes on watchpoint
  insertion. Warm adjacent pages, arm a watch spanning two pages, check both hits and
  continued fast access outside. `system/watchpoint.c`, Fabrice Bellard, LGPL-2.1-or-later.
  No merge assumed. Philippe Mathieu-Daudé’s [PPC translation flag fix](https://github.com/qemu/qemu/commit/da70db241dc765d5dc547a416ce6aa97c449d216)
  checks the correct field for `CF_NO_GOTO_PTR` (Jocelyn Mayer and Freescale,
  LGPL-2.1-or-later). Compare single-step and normal exits. The earlier OpenPIC CTPR
  change is separate. This sample does not requalify the oracle.
- **Activity-sensitive scheduling.** R. Belmont, [MAME Cuda and ADB](https://github.com/mamedev/mame/commit/015e5a335e91fa476aa2d9b7aeb1858a0b0a66fc),
  BSD-3-Clause, Belmont and Olivier Galibert. Compare idle polling and tail latency
  during bursts of byte acknowledgements. Require exact reply order and every key
  release before changing scheduling. SheepStation models a higher-level protocol.

### Device, disk and network behavior

| Source and credit | Local comparison |
|---|---|
| cat7, [floppy geometry on usb-passthrough](https://github.com/cat7/macemu-cat7/commit/8649ba7d0e8a2b2ae3cf81dd66dd2dd4bc2118f9). Christian Bauer, `sony.cpp`, GPL-2.0-or-later. | Local `sony.cpp` reports MFM and 2,880 sectors. Compare Status 6, capacity and last-sector reads on synthetic 400/800 KiB GCR and 720/1,440 KiB MFM images. Bound every reported format and use disposable copies. Derive geometry independently from published specifications, excluding ROM-derived values. |
| Jonathan Pepin (jpep-in), [Okapia HFS checker](https://github.com/jpep-in/okapia/commit/a5405af47f23e53ff1f8427fb0879c8b966cc849), GPLv3 at root. | For each supported volume checker, feed one damaged synthetic catalog, allocation inconsistency and a checker that exits silently. Require distinct corruption and unmeasured outcomes. HFS Standard and HFS+ need separate fixtures. |
| Eric Butler (codebutler), [AfterTalk #102, merged](https://github.com/codebutler/AfterTalk/pull/102), [head](https://github.com/codebutler/AfterTalk/commit/470e38d97e55953fb43a62c0ed8c7dd9c1f11c0d), [merge](https://github.com/codebutler/AfterTalk/commit/892527c93de30d3e9072981535b4bd9f554e5c28) and [SLP discovery](https://github.com/codebutler/AfterTalk/commit/cdd3b88a28441cf8dbafda749f73ff5ef56c14ac). MIT, Butler and AfterTalk contributors. | Compare read-only archive previews against a synthetic dual-fork file with Finder flags, dates and type/creator. Separately test Network Browser service discovery over isolated networking. Count listings and successful connections independently. |
| Michael (sirmick), [mac-phoenix G3 TCP reproducer](https://github.com/sirmick/mac-phoenix/commit/35fc366f961fceac96525321b8a930788405c3da), GPLv2 text at root. ryaxnb, [Snow #501, open](https://github.com/twvd/snow/pull/501), [VDE branch](https://github.com/ryaxnb/snow/commit/55283e1cac791f328c3fc80629fdf1533f15dd0f), MIT at root. | Prior host VDE recovery leaves a guest question. Compare synchronous and asynchronous Open Transport echo across link loss. Observe the first guest notifier entry and return, one completion per request and correct bytes. The older 7.6.1 case is a prompt for a 9.2.2 test. |
| [DingusPPC draft #249](https://github.com/dingusdev/dingusppc/pull/249), [head](https://github.com/BuilderGuy1/dingusppc/commit/1d71da89f3fade9cc62742ef4538ec816346481c), Jason (BuilderGuy1), nonblocking serial. Fork [jarz draft #2](https://github.com/jarz/dingusppc/pull/2), [PCI vectors](https://github.com/jarz/dingusppc/commit/8388554fb710f81bfe83b9ff6f7a416900b02545), Copilot agent with jarz. GPLv3 repositories, CSV lacks a grant. | Pair serial work with the blocked-PTY test above. Independently generate width, offset and reset cases for `test_dev_pci_config.cpp`. Verify byte lanes and unchanged neighboring fields using our device contracts. |
| startergo, [Ptolemy #48, open](https://github.com/dadanobel/ptolemy/pull/48), [voodoo-ssh](https://github.com/startergo/ptolemy/commit/cdfe4f3df0ee5af9a11ce8792d860402afabf9b7). `pt_vsa100.h` GPL-2.0-or-later. Exclude proprietary ROM and drivers. | The maintainer discussed fixes for release. Check final trees before claiming novelty. In `test_dev_ati_rage128_probe.cpp`, add an odd left clip edge and textured triangle followed by a marker. Verify untouched borders and FIFO progress without assuming ATI behaves like Voodoo. |

### Display, host app and guest builds

- **Avoid stale resource builds.** jarreboum, [Retro68 #337, open](https://github.com/autc04/Retro68/pull/337),
  [rez-depfile](https://github.com/jarreboum/Retro68/commit/3213b554eab795435e7223ec35edef5f64fdad6f).
  The launcher and Unclassic already flatten Rez inputs. Edit only a nested icon or
  menu include, rebuild incrementally, compare output with a clean build and check an
  unchanged rebuild. Keep the workaround until supported toolchains pass. GPLv3 at
  repository level, `Rez.cc` has no leading grant.
- **Drop once, into the right machine.** Sash Zats (zats),
  [VirtualBuddy draft #751](https://github.com/insidegui/VirtualBuddy/pull/751),
  [head](https://github.com/zats/VirtualBuddy/commit/09df6a6df8242d171630cb1a5fda0e98fac46995).
  Stage on the host and publish only on drop. In `media-modals.ts` test cancellation,
  target switching and two running Macs. Require cleanup and one complete dual-fork
  copy. BSD-2-Clause at root, Swift controller headerless.
- **Open and quit.** LorenzoRD2003, [OpenEmu #5162, open](https://github.com/OpenEmu/OpenEmu/pull/5162),
  [head](https://github.com/LorenzoRD2003/OpenEmu/commit/cbe4ae34f30bb9682a03061e4871bd9943a264d6).
  Launch from a machine file twice and quit. Check one registration, one shutdown
  and lease release. The source uses AppKit documents. Check the user journey only,
  licence unresolved.
- **Idle redraw.** cat7, [rotating row sampling](https://github.com/cat7/macemu-cat7/commit/937933eafdd51ade1d2edc274d43575e3b877c64),
  followed by Alexei Svitkine’s [closed unmerged #347](https://github.com/kanjitalk755/macemu/pull/347)
  ([feat/sdl3-dynamic-refresh](https://github.com/asvitkine/macemu/commit/930ebee93e89f0d509d037a4371a3eb9c53a789e)).
  After idle, change one pixel at each of eight row phases. Include a one-tick transient.
  Compare CPU and worst presentation delay. Reject savings that hide the transient.
  Christian Bauer, `video_sdl3.cpp`, GPL-2.0-or-later.
- **More input and graphics controls.** Korkman’s [X11 phantom keys](https://github.com/Korkman/macemu/commit/3799defafac9e13146532430ef906c28959afe63)
  suggest holding a modifier through focus loss and verifying the next unmodified key.
  Avoid X11 repeat handling on macOS. Sierra Burkhart (sierra760), [PocketShaver GLU contours](https://github.com/sierra760/PocketShaver/commit/21698979c809cbdd126fba644df2d34ea3b376b5),
  suggests an empty contour, two outlines and a hole drawn in different orders.
  Compare guest pixels only where GLU is available. SDL3 and `gl_engine.cpp` headers
  respectively credit Christian Bauer and Burkhart, GPL-2.0-or-later.
- **Two Ptolemy forks.** Greg Gant (bourbonicfisky), [experimental/intel-mac](https://github.com/bourbonicfisky/ptolemy/commit/4f15a0bd4ffb14e5acc6c0f127c7e086b41c8cfd),
  adjusts desktop detection across XNU revisions. Test that unknown guest layouts
  return unmeasured. Anthony Gillis, [PsychoSync’s scalar FP cold paths](https://github.com/PsychoSync/Ptolemy-x86_64/commit/a83c7c85f64a5271f688418692b548d3898ab534),
  suggests counting hot-path bytes and fallback frequency by rounding mode before
  moving code. Both repositories carry GPLv2 text. Neither host backend transfers directly.
- **Measurement controls.** Jamie Honnaker (jhonnaker1), [merged #346](https://github.com/kanjitalk755/macemu/pull/346),
  [UAE instruction tests](https://github.com/jhonnaker1/macemu/commit/d2e43981de07b33cfa85e397c22aded7a9684872),
  GPL-2.0-or-later. Generate reproducible PPC carry chains with aliases and an
  independent CA/OV/SO/CR0 model. Bill Cavalieri (billcavalieri),
  [sheepforce timing](https://github.com/billcavalieri/macemu/commit/6e90d26cde9eb59c268f1a6a7c650000ca02e186),
  copyright notice only in timing files. Trial median absolute deviation on a fixed
  QuickDraw workload with verified pixels and work counts. Keep qualification unchanged.
- **Resource identity.** Mihai Parparita, [mihaip/macemu preload fix](https://github.com/mihaip/macemu/commit/678e5ca152943940ed11b83a7d873eb5949163fe),
  Christian Bauer, `emul_op.cpp`, GPL-2.0-or-later. Extend the resource inspector
  experiment above with two types sharing one numeric ID. Verify preload and ordinary
  lookup independently, rejecting truncated reference lists.

The cat7, Korkman, jhonnaker1 and billcavalieri commits above also have AI co-author
trailers. For draft or unmerged work, keep both the PR discussion and the inspected
head. An author’s benchmark or a reviewer’s reproduction applies to their setup.

## Coverage record

**597 reachable GitHub repositories, four unresolved names.** The 22 cited in the
first pass were a selection. The wider pass includes all 137 external GitHub names
linked from the survey, ledger and credits at `aa553a87c` (134 resolved), all 484
repositories from the recursive inventory, plus independent projects, plain-text
references and PR source repositories. These sets overlap. We counted
`mplsllc/macsurf` once under `ptrickyy/macsurf` and excluded SheepStation and NewSheep.

We combined the December 25 recursive snapshot with December 26 lookups. We screened
5,446 branch names and 1,701 open PR records (306 drafts) using GitHub metadata.
We checked closed-unmerged updates back to December 18 UTC (77 records), and sampled
default history and older proposals. The activity filter used branch tip commit dates,
sampled default commits and PR updates. It can miss a newly created branch at an old
commit, a deleted branch, or a merge that preserves old dates. We did not diff every
branch against its parent or read every patch. Counts reflect the time of each
lookup. For example, AfterTalk #102 was open during enumeration and merged before
the final check. A PR read in its target repository does not establish a separate
source review of its author’s fork.

| Outcome | Repositories | Meaning |
|---|---:|---|
| Selected work examined | 50 | Source, tests or discussion linked above, including older work and linked PR forks. |
| Reviewed, no material update | 4 | Direct comparison with existing pins. |
| Activity flagged for follow-up | 44 | Recent metadata, substantive review still open. |
| No recent signal in metadata | 492 | No qualifying date in the sample. Older work may still matter. |
| Additional PR source forks | 7 | Branch and PR metadata checked during review. See the parent PRs for the patches. |
| Unresolved | 4 | GitHub API lookups returned 404. Retain the names for retry. |

OpenPowerMac remained at `4cb55335d9` with no PRs returned. Cronocide remained at
`27e892cc3b`. The two lineage pins are above. Of the pending reads, start with
`AgentiLoop/BeigeBox` (`smp-threads`), `alollini/classic-mac-tools` (#9 and #10),
`amcchord/RetroBoot` (pointer and touch branches) and `silverdr/kanjitalk755_macemu`
(`fix-sheep-net-bootp-reply`). Check the actual guest path before proposing work.

Outside GitHub, we checked the QEMU mailing-list proposal above and resolved HEAD
for [libslirp](https://gitlab.freedesktop.org/slirp/libslirp) (`3862c5c7c1`) and
[xf86-video-r128](https://gitlab.freedesktop.org/xorg/driver/xf86-video-r128)
(`524f48c4f7`). Those last two still need source review. Forums, private repositories
and unlinked projects are outside these totals.

### Repository list for the next sweep

Each block has one GitHub name per line. Carry all blocks forward, including unresolved
names. Keep each project's newest decision with its source above or in the ledger.
The separate fork block makes it possible to spot disappeared forks on the next pass.

<details><summary>Selected work examined (50)</summary>

```text
alollini/Ptolemy-Ports
alollini/ShapeShiftShaver
alondero/centris
asvitkine/macemu
autc04/Retro68
billcavalieri/macemu
bourbonicfisky/ptolemy
carbjo/PocketShaver
cat7/macemu-cat7
cemu-project/Cemu
codebutler/AfterTalk
dadanobel/ptolemy
darlinghq/darling-dolphin-ppc
dingusdev/dingusppc
dolphin-emu/dolphin
FEX-Emu/FEX
habib256/pom68k
ibraud/SheepRazor
insidegui/VirtualBuddy
jarreboum/Retro68
jarz/dingusppc
jhonnaker1/macemu
jpep-in/okapia
kanjitalk755/macemu
Korkman/macemu
LoetLuemmel/AppleBridge
LoetLuemmel/macemu
LoetLuemmel/PocketBasilisk
LorenzoRD2003/OpenEmu
mamedev/mame
mihaip/infinite-mac
mihaip/macemu
OpenEmu/OpenEmu
pappadf/granny-smith
peatlabs/beige-box
PsychoSync/Ptolemy-x86_64
ptitSeb/box64
qemu/qemu
RPCS3/rpcs3
ryaxnb/snow
shreeve/UTM
sierra760/PocketShaver
sirmick/mac-phoenix
spc6486/macemu
startergo/ptolemy
taquitos/macemu
twvd/snow
utmapp/UTM
xenia-canary/xenia-canary
zats/VirtualBuddy
```

</details>

<details><summary>Reviewed, no material update (4)</summary>

```text
cebix/macemu
codingncaffeine/OpenPowerMac
Cronocide/macemu
rcarmo/macemu-jit
```

</details>

<details><summary>Activity flagged for follow-up (44)</summary>

```text
AgentiLoop/BeigeBox
AgentiLoop/Macxine
alollini/classic-mac-tools
amcchord/ClassicMac
amcchord/RetroBoot
ArcticaProject/nx-libs
benletchford/systemless
cafe-megabyte/MacQuadra
cebix/frodo4
chromasystemprofessional/Zac-OS-9
eliel9012/ptolemy-windows-nt
guimaraeslucas/macemu
jhonnaker1/bmmacintosh
Korkman/basilisk68k-appimage
Korkman/dingusppc-appimage
Korkman/macemu-appimage-builder
Korkman/macemu-cat7
Korkman/macemu-cat7-appimage
lainejones/Execintosh
metalsnake-classic-mac-ports/ouro-macemu
metalsnake-classic-mac-ports/ouro-tools
nerdistmonk/basilisk68k
niighth4wk/happymac
niighth4wk/happymac-ppc
openbsd/xenocara
pf67j9nwfh-web/Behistun
pkgforge-dev/SheepShaver-AppImage
quatric/macemu-wii
RibhuNoodleBoodle/PocketShaverDroid
rickgcn/rustyppc
rlucencic/sdlmac
rlucencic/sdlmac2
rlucencic/sdlmac3
rzookol/pefpef
SamwiseMerriadoc/Copland-Revamped
silverdr/kanjitalk755_macemu
SimoSbara/airport-extreme-macos9
smithwicks-red/classic-media-center
spc6486/emulator-manager
tordona/macemu
torvalds/linux
unicorn-engine/unicorn
wr/macintosh-mini
ZoltanTheHun/macemu
```

</details>

<details><summary>No recent signal in metadata (106)</summary>

```text
adespoton/snow-agent
agranlund/macemu
amcchord/macemu
AndrewNile/macemu
andyvand/macemu
audiocontrol-org/macemu
boingball/macemu
cartheur-forks/macemu755
cat7/classicvirtio
cat7/openbios
cat7/Qemu-GUI-G4-Openbios
CIRE328/QEMU-MacOSPPC-Windows-Sound-3D
clementgallet/macemu
coderjimbo/macemu-pi
DavidLudwig/macemu
discotag/Basilisk2-haiku64
DMJC/macemu
e-z-g/macemu
EastCation/PowerMacEmulator
EastCation/Rhapsody-Emulator
elliotnunn/machfs
elliotnunn/NanoKernel
elliotnunn/newworld-rom
elliotnunn/OldKern
elliotnunn/powermac-rom
elliotnunn/tbxi
emaculation/macemu
emendelson/macemu-liquidglass
emendelson/macemu-rootless
erique/macemu
eyeonpower/macemu
gbraad-apple/macemu-fork
grayseff/emulator
hghpublic/kanjitalk755-macemu
invariablyafk/macemu
jonassvatos/macemu
jrepp/macemu
jsdf/macemu
jvernet/macemu
kwhr0/macemu
lampmerchant/tashrouter
ldgarcia/macemu
lubert/macemu
lyons88/openbios-mac99-smp
lyons88/qemu-mac99-smp
markymark5127/macemu
mathieutozer/classic-sdk
mathieutozer/codebeige
mathieutozer/macemu
matjam/aura
matjam/os9-enforcer
MatthewCroughan/macemu
MatthiasWM/kanjitalk_macemu
mattwaltbriggs/sheepshaver-arm64
mcayland/openbios
mcbridet/Blue
md0-code/Livadix
merryhime/oaknut
MRPROGRAMMA/DeiroMACemu
mstevenson/macemu
NearlyTRex/MacEmu
openbios/openbios
pappadf/powerpc-test
PegLeg-Computer/macemu-rootless
pfhore-github/macemu
Photosounder/macemu
polluks/macemu
prozacchiwawa/powerpc-test-suite
ptrickyy/macsurf
quentinmit/macemu
rainygirl/macos9-sh
RandoOnSteam/PocketShaver
realhidden/macemu
RobotRoom/macemu
robxnano/macemu
rokuyama/powerpc_fpu_tests
rsemu/rsemu-dev-mac
SavantEnvs/macemu
schinkelg/macemu
seanmadawala/macemu
seanpm2001/Cebix_MacEmu
sebastianbiallas/pearpc
SegHaxx/macemu-flatpak
sgtbilge/macemu
siddhartha77/macemu
sirmick/macemu
Skryptonyte/rosalie
smithwicks-red/h264-classic
Tevo45/macemu
thetrung/macemu
timothy-fuchs/macemu
tjpadula/macemu
ToTsRETRO/macemu
ucosty/macemu
uliwitness/macemu
uyjulian/macemu
vaccinemedia/macemu
vasi/archpower
vasi/macemu
WarlockD/macemu
whimbrels/macemu
xenia-project/xenia
xp5-org/macemu_xp5
zCubed3/macemu
zenwheel/macemu
zydeco/macemu
```

</details>

<details><summary>No recent signal in metadata (additional recursive forks) (386)</summary>

```text
9hs6r4bfy5-beep/ptolemy
A-Random-Person-on-Github/macemu
aarojun/macemu
acidburn0zzz/macemu
ACOPS1206/macemu-ios-autobuild
adamhope/macemu
adamsmasher/macemu
adav/macemu
adespoton/macemu
adespoton/ptolemy
adlt3ch/macemu
ads-mirrors/macos-macemu-mihaip
agoodkind/ptolemy
AIUniverseiscool/pinp0n
alcexhim/macemu
alejandroalffer/macemu
AlexandreCo/macemu
alicela1n/dingusppc
amade/macemu
anabate123/macemu
anardelli/macemu
aperezbios/macemu
aquaboxs/dingusppc
Arakula/macemu
armcknight/macemu
Artoria2e5/macemu
astrotuna201/macemu
atmaxinger/macemu
atoxique/macemu
atsampson/macemu
aut0d3lta/macemu
autc04/macemu
AVCHD/macemu
aviallon/macemu
aviumcaravan/dingusppc-nt
b-/macemu
barbeque/macemu
bbond007/macemu
beanstaaalk/macemu
beholdnec/macemu
Bekenn/macemu
benbaez/macemu
bencz/dingusppc
benletchford/macemu
beosro/macemu
bhyvex/macemu
BlastarIndia/macemu
BlastBlaster17/macemu
bnied/macemu
boredzo/macemu
brly069/macemu
brnrds/EmptyPocketShaver
bsniezul/macemu
bucketmouse/macemu
BuilderGuy1/dingusppc
bungalord/macemu
buserror/macemu
bvarner/macemu
BytinIsDead/dingusppc
cacahuates11111/macemu
Cacodemon345/dingusppc
caioleitao/macemu
calmsacibis995/dingusppc
cartheur-forks/macemu
cartheur/macemu
cekkr/macemu
cementimental/macemu
chadg858/macemu
ChaoticFusion40/dingusppc
chenchijung/macemu
chrisballinger/macemu
ChrisNonyminus/dingusppc
CinterForge/cinterforge-macemu
claunia/dingusppc
clehner/macemu
Cloudxtreme/macemu
cnsuhao/macemu
codeandcreate/macemu
coderforlife/macemu
CogitoErgoSum/ptolemy
coreycusick/ptolemy
corum/macemu
cualquiercosa327/dingusppc
cunei/macemu
dajhorn/macemu
danielpunkass/macemu
dannooooo/macemu
darkjedijr/macemu
dasoslukos/ptolemy
davecheney/macemu
davidbaisley/ptolemy
davidfstr/macemu
davidjamesmoss/macemu
dbarth/macemu
DBJ314/dingusppc
dblaber/macemu
dbrant/macemu
dcoshea/macemu
DeveloperVox/macemu
dh219/macemu
dlo/macemu
dmac100/macemu
DogeMaster03/macemu
donboven/macemu
dougg3/macemu
dougmencken/macemu
DPastl/macemu
DrDonk/dingusppc-nt
driver1998/dingusppc-nt
DrLex0/macemu
dsmirc/dingusppc
dsumorok/macemu
dtseto/macemu
Duy-Thanh/macemu
dyharlan/dingusppc
eaas-framework/macemu
echeoquehaii/macemu
eggseggstorst/nm
eisaev/dingusppc
ekoeppen/macemu
eloscarfr/macemu
eqramul01/dingusppc
Eriba-Adad/macemu
erichelgeson/dingusppc
eroen/macemu
esayre-um/macemu
EVWeb/macemu
ExtraordinaryBen/macemu
extrowerk/macemu
FacetiouslyWry/macemu
faical-yannick-congo/macemu
feiyunwill/ptolemy
felixrieseberg/macemu
FixedBit/macemu
fourks/macemu
fpiesche/macemu
fragglet/macemu
frojo/macemu
frostbite-forks/dingusppc
frostbite-forks/dingusppc-joevt-fork
FSMaxB/macemu
fzg/dingusppc
gbeauchesne/macemu
gbraad-apple/macemu
Gichobi321/macemu
gifburst/macemu
GillesXP/macemu
ginanjarizk/macemu
gingerbeardman/macemu
gleesoftware/macemu
gokuvsfish/macemu
gorans/macemu
gtrevg/macemu
GuiltyDoggy/macemu
GutPuncher/dingusppc
gzdxyy/macemu
habnabit/macemu
hackipedia/macemu
HadetTheUndying/ptolemy
Halixch/macemu
hayleyxyz/macemu
heavysink/macemu
heyitsbyron/macemu
hfmanson/macemu
iCodeIN/macemu
ifernandez/macemu
iosdevzone/macemu
IssacAlegre/dingusppc
itomato/dingusppc
J-O-H-N-P-A-U-L/macemu
Jaeritson/macemu
Jaklyl/dingusppc
JamesLinus/macemu
jamesweiner/macemu
jammnrose/macemu
jariou/macemu
JARVIS-AI/macemu
jharg93/dingusppc
JimmyHwang/dingusppc
jjpkkkl/macemu
jjuran/macemu
jm2/ptolemy
jmaebe/macemu
joevt/dingusppc
johnballentine/macemu
johnkgibson/macemu
jonathanmeibergen/macemu
Jose64141/macemu
JosephHillstrom/macemu
jpkrautw/macemu
jsabby/macemu
juandesant/macemu
julenuri/dingusppc
JupSys/macemu
jurbz2019/macemu
JustinCB/macemu
juvenal/macemu
KaiBLI/macemu
KenniVelez/macemu
khawkins98/macemu-jit
kiljorn1109/macemu
killvxk/dingusppc-dingusdev
kinglocar2/macemu
kkaisershot/dingusppc
krechert/macemu
ksixty/macemu
kubatyszko/ptolemy
kversl/macemu
kxa/macemu
kyselejsyrecek/macemu
landonf/macemu
LasDesu/macemu
leap0x7b/dingusppc
lieven/macemu
lihqi/dingusppc
Link4Electronics/dingusppc
LongJohnCoder/dingusppc
louisdem/macemu
lucaji/macemu
lyons88/dingusppc
lyons88/ptolemy
mactcp/macemu
MaddTheSane/macemu
mahoney1999/macemu
marie0x00/dingusppc-dev
markrwilliams/macemu
Masaq-/macemu
matdotcx/macemu
mathan416/dingusppc-pippin
mattjvw/macemu
mattwaltbriggs/macemu
maximumspatium/dingusppc
MBeijer/macemu
mborjesson/macemu
McNeight/macemu
mdales/macemu
mg4400/macemu
mhjacobson/dingusppc
Miguel160/macemu
mihaip/dingusppc
miken-dev/macemu
Miss-Inputs/macemu
mist64/dingusppc
mkpuig/macemu
mmmpie/macemu
molton/macemu
moneytech/macemu
Motardo/macemu
mrcodechef/dingusppc
mrcodechef/macemu
mrpapersonic/dingusppc
mtennes/macemu
muchitto/macemu
muhqu/macemu
mylordmonkeyman/macemu
Na1w/dingusppc
nabeelr/macemu
nagyistoce/cebix-macemu
nathan8299/macemu
net-lisias-retro-apple/macemu
nocapkey/macemu
NSGod/macemu
oaguy1/macemu
OCForks/macemu
octokas/macemu
oldweb-today/macemu
olliemunday/dingusppc
omega1119/macemu
Orillian/ptolemy
orklann/macemu
osoumen/macemu
otosan-maker/macemu
p07r0457/macemu
paulwratt/macemu
paulyc/macemu
pflatt/macemu
pgodwin/macemu
phcoder/macemu
phrxmd/macemu
pietronaccari/macemu
piperamirez/macemu
plainkey/macemu
Ploos-AS/MacSandbox
pmgpm/ptolemy
pololei/macemu
polsley/macemu
potatolain/macemu
probonopd/dingusppc
probonopd/macemu
pulkomandy/macemu
pyssling/macemu
rakslice/macemu
randPharoah/macemu
raygun101/macemu
raytran08/macemu
rbarraud/macemu
rbruels/macemu
RedOrion/macemu
reeserichard/macemu
Release-Pre-1668/macemu
Ressmann/macemu
richardatlateralblast/macemu
RichCini/macemu
richrad/macemu
rickyzhang82/macemu
rishabhtalim/macemu
RiverCityJim/macemu
rmoorman/macemu
roboulos/macemu
roto31/dingusppc
rouge555/macemu
roytam1/dingusppc-nt
rreinhardt/macemu
rscaboyke/PocketShaver
rubin55/macemu
rwbaskette/macemu
rybr-dev/macemu
saevherne7/macemu
sdkmap/dingusppc
seanwallawalla-forks/macemu
seanwolter/macemu
seta-san/macemu
Shaah/SheepStation
shadyproject/macemu
Sharq7/macemu
siathalysedI/ptolemy--dadanobel
simon-frankau/macemu
somestupidgirl/macemu
startmenu/dingusppc-timingfix
steelejoe/macemu
stossy11/dingusppc-ios
strogo/macemu
sudoWright/macemu
SuvadeepSahoo/macemu
svediNL/macemu
sycomix/macemu
takasky85/sheepshaverimagewriter
TaraHoleInIt/macemu
TeAeg/dingusppc
Teufelhunden-0311/ptolemy
thaoc/macemu
ThermQpple/macemu
therocketforever/macemu
thomashiggins/macemu
thorhall1/dingusppc
threader/dingusppc-nt
timdoug/chungusppc
timofonic-mac/macemu
Tiza59/ptolemy
tlosm/macemu
tocheskey/macemu
tolkien/macemu
tonylakeqqq-story/ptolemy
toolbits/macemu
tositrino/macemu
trgswe/macemu
trodemaster/ptolemy
tufty/macemu
twslankard/macemu
ultraquix/macemu
uxmal/macemu
valthewu/macemu
vampirecat35/macemu-jit
Velek/macemu
Veneteaou/macemu
Venomtek/macemu
vincbic/macemu
vladkorotnev/macemu
voent/macemu
Wack0/dingusppc-nt
Waqar144/dingusppc
Wayzer107/macemu
WeedyWeedSmoker/macemu
wezm/macemu
wiccasoft/macemu
wjcsharp/macemu
wr/macemu
wyf180/macemu
xlfdll/dingusppc-nt
xlla/macemu
yhaenggi/macemu
ysh86/macemu
yuyexingkong/macemu
z-proxy/macemu
zacares/macemu
zaka13alt/hhhhh
```

</details>

<details><summary>Additional PR source forks (7)</summary>

```text
cristim/darling-dolphin-ppc
dokslade/dolphin
elad335/rpcs3
Flipphone22/dolphin-nx
javelina-pkwy/FEX
ksco/box64
Sintendo/dolphin
```

</details>

<details><summary>Unresolved (4)</summary>

```text
emendelson/macemu
Link4Electronics/macemu
Lockl00p/macemu-WiiU
mabam/macemu
```

</details>
