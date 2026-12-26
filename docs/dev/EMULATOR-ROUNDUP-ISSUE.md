# Tracker: emulator ecosystem ideas and candidate PRs

Follow-up to [#202](https://github.com/khawkins98/SheepStation/pull/202).

## Where should SheepStation hand work to the host?

[32Silicon](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/docs/architecture.md) binds application imports. [Ptolemy Optics](https://github.com/dadanobel/ptolemy/tree/38e560745a2ce1b018126b69d7e5e92f53a5f8ac/src/optics) receives commands after the guest driver runs. Keep Mac OS 9 in charge and choose the boundary per operation. Which earlier handoffs save measurable time while preserving what applications observe?

- **Architecture next.** Reprofile VM-on Quake III demo001 after the JIT return fix. Separate transition, upload, fence, staging and conversion costs. Count depth-clear splits. Pick one measured bottleneck or stop. Sections 4 and 7 cover graphics and native calls. Check a pointer and a callback before expanding a bridge. Measure QuickDraw separately in Finder and a drawing app.
- **Independent work.** Review the CPU and graphics tests and validate physical USB capture separately. Their results do not establish the value of a new host handoff.
- **Future work.** Keep the tables as a record of options. Promote a lead when a workload, observed defect or user need justifies it. Record the evidence and what would reopen a deferred decision.

[Research, authors and licence evidence](https://github.com/khawkins98/SheepStation/blob/ba38af4795e15e5f477e4690e07be94debab3fe2/docs/dev/EMULATOR-RESEARCH-2026-12-25.md) · [SheepStation baseline](https://github.com/khawkins98/SheepStation/tree/92fb5a154023420e8803dd52b80b179435b0bbbd)

The 26 December follow-up adds graphics evidence checks, callback tests, CPU fixtures and host integration ideas against [48d0daea7](https://github.com/khawkins98/SheepStation/tree/48d0daea7f97e2fa59265537356f2f5089b44d2c). Start the graphics work with the two P1 checks in section 4 before changing the readback path. Offline experiments have not established an in-guest speedup.

## Prototype findings on December 26

All eight rows marked underway have local experiments on `48d0daea7`. None has landed. Review the rotate and ATI checks first. Prioritize captured USB input for product impact.

- **USB reproduced in Mac OS 9.2.2.** Two runs per arm, each with eight 300 by 200 taps and four held drags. Guest EventRecord positions matched the settled cursor for 0/16 immediate taps and 0/8 drag releases on baseline. Preserving pre-click motion and waiting 34 USB frame milliseconds after it drained gave 16/16 and 8/8. The adaptive wait gave 16/16 and 6/8. Both strategies also passed six reversal controls each. Stationary holds and deliberately delayed clicks worked on baseline.
- **Keep the delay experimental.** On the timed repeat, median host release to guest MBState change was bounded at 2.7–5.8 ms on baseline and 63–66 ms with the 34 ms hold. With a 600 by 400 move the latter reached 76–81 ms. These are synthetic RPC bursts on private clones of the same prepared 9.2.2 v02.28 disk with guest VM started. Physical capture and game latency remain open. Software ADB is a separate legacy control.
- A further single-guest run took the 34 ms total to 24/24 immediate taps and 12/12 drag releases. Each shorter hold tested at 24, 28 and 30 ms missed at least one position in its run. This does not establish a safe minimum.
- **Next USB test candidate is 2 ms polling.** Local spike `c88f4f96` kept the remaining 34 ms hold available when a button arrived just after motion drained. On W4 quake-control clones with the same OS, ROM, VM and relative USB route, 10, 4, 2 and 1 ms polling each passed 64/64 positions across four complete runs. An additional 4 ms run scored 15/16 after a cursor reset failed at the screen edge. The scorer now rejects that setup. Large-drag median release bounds across repeats were 73–80 ms at 10 ms, 50–56 at 4 ms, 41–46 at 2 ms and 36–41 at 1 ms. The 2 ms runs recorded roughly half as many empty OHCI polls as 1 ms. Measure host CPU cost and physical game input before changing defaults.
- The updated local regression series at `b572b4ede` passed 15/15 observer gates, including 3,167 tool tests (16 subcases skipped), 1,520 JIT vectors, 5,283 offline tests (28 skipped) and 33 host integration tests. The regular JIT gate now checks carry chains and native rotate completion. Four clean Hosted OpenGL journals passed and both damaged controls failed. Input prototypes remain separate. Remote CI is unmeasured.
- Corrected rotate and CR0 checks detected 16 altered cases across both engines. An independent carry model passed 600 cases per engine. Five new virtual-clock checks cover rollover at the clock layer. Forced rollover in generated code remains open.
- Both store-update forms recovered through guest `rfi` after page repair in four JIT configurations. Final state cannot exclude identical repeated writes.
- The offline ATI verifier rejected all 79 inconsistent records previously accepted. Live Hosted OpenGL on 9.2.2 v02.28 with guest VM started and SheepStation Display passed two 256-cell frames and a two-window test. Wrong-texture and exchanged-read controls both failed guest checks despite zero host swap rejects.

## How to use this tracker

**P0** is a confirmed fixture discrepancy. **P1** covers the next correctness and measurement work. **P2** covers targeted follow-ups. **Explore** requires evidence of demand or a measured bottleneck. Priorities are proposed. Impact describes what we hope to establish or improve.

Of 53 ideas, 39 are grouped into 36 candidate PRs. The other 14 are exploratory. Track each idea in its **Status** cell. When a PR covers several ideas, link it in every affected row. Check off the proposed PR below the table once each of its rows has a recorded outcome.

- **Open to investigation** means the idea is available to pick up.
- **Underway** means work has started. Add the SheepStation PR link when available.
- **Implemented** means the change landed. Link the merged PR or commit.
- **Deferred** means we may revisit it. Record what would make it worth reopening.
- **Not adopted** means we decided against it. Give the reason or link the evidence, including tests that ruled out a suspected defect.

Source links pin the inspected revisions, including experimental branches and unmerged work. Licence notes are scoped to the file where known. “Root” means repository-level evidence only. “Unclear” means study the behavior independently. Before adapting any code, verify the exact file grants, dependencies and [credit requirements](https://github.com/khawkins98/SheepStation/blob/ba38af4795e15e5f477e4690e07be94debab3fe2/CONTRIBUTING.md#sources-and-donor-policy).

## 1. PowerPC instruction coverage

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| P0 | Correct the swap and wrapping-mask vectors | Underway | Exercise two intended cases currently encoded with ME 15 | JIT tests | [`be95d64a`](https://github.com/dolphin-emu/dolphin/commit/be95d64ae89e4ae35610610660f3382ce3cdc66b) | GPL-2.0-or-later | Dolphin / dokslade, JosJuice |
| P1 | Test carry chains with r0 and overlapping registers | Underway | Catch wrong results or sticky flags under register pressure | CPU correctness | [`da76ec1c`](https://github.com/dolphin-emu/dolphin/commit/da76ec1c8ff42acb1f58b961d01d5861082d9ec2) · [`d2e43981`](https://github.com/jhonnaker1/macemu/commit/d2e43981de07b33cfa85e397c22aded7a9684872) | GPL-2.0-or-later, both | Dolphin / Sintendo and macemu / Jamie Honnaker |
| P1 | Check fused rounding direction on a G4 | Open to investigation | Resolve whether ordinary inexact cases set FPSCR FR correctly | Floating point | [`2f244c0a`](https://github.com/darlinghq/darling-dolphin-ppc/commit/2f244c0a1d7d4e1c0bb1e716d2f09fd98df478a9) · [`d44141a4`](https://github.com/LoetLuemmel/macemu/commit/d44141a4ba89fb0268f5763c71879cf8f46e69f3) | GPL-2.0-or-later, cited headers | Darling Dolphin PPC / cristim and macemu / Pit Förster |
| P2 | Force a timebase rollover | Underway | Catch stale upper words and incorrect retries | Clock reads | [Delay loop](https://github.com/rickgcn/rustyppc/commit/bc03fd2e84d5500f07537e626b0a262f1c781faf) | BSD-3-Clause at root | RustyPPC / rickgcn |
| P2 | Enable FP exceptions with FEX already set | Open to investigation | Identify model-dependent exception timing | Supervisor state | [Model](https://github.com/pappadf/powerpc-sail/blob/4c1778b0f3dc2e54e709b938090ca9ba38965641/test/feenable.S) · [Vectors](https://github.com/pappadf/powerpc-test/tree/2b771c5b4821c7ae0178614a2bc004a79c90c9cd/vectors/smoke) | MIT at root | powerpc-sail and powerpc-test / pappadf |

- [ ] **Rotate fixtures.** Keep the old inputs as controls in [run.sh](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/jit-test/run.sh#L960-L967). From `ABCDEF01`, require `EF01ABCD` for swap and `A0000001` for wrap. Check CR0 and an immediate branch separately in the JIT and interpreter.
- [ ] **Carry model.** Retain failing seeds and compare GPR, CA, OV, SO and CR0 with independently computed values.
- [ ] **FP evidence.** Compare both signs, all rounding modes and exact/inexact results against hardware. Existing double-rounding tests stay in place.
- [ ] **Timebase rollover.** Drive the low word through wrap. Coalesced reads should share one sample. Separate upper/lower/upper reads must retry on disagreement. Reject a stale high word.
- [ ] **Pending FP exception.** In an isolated fixture cross mtmsr and rfi with neither enable, FE0 or FE1, with and without ZE. Confirm derived FEX first. Record vector entry, SRR0 and SRR1. Seek independent CPU evidence before changing policy.

## 2. Fault recovery and translated code

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| P1 | Retry stwu and stwux after permission repair | Underway | Detect a premature base update or a duplicate write | VM correctness | [`663211c1`](https://github.com/ptitSeb/box64/commit/663211c1e70ab33d7afde0139dd49b7b70c2a5ed) | MIT at root | Box64 / Yang Liu |
| P1 | Separate DMA writes after code from overlapping writes | Open to investigation | Count avoidable recompiles while catching stale dispatch | JIT performance | [`d7e95cfe`](https://github.com/shreeve/UTM/commit/d7e95cfe3b75e5761c11c40b07bd28aaad6dde1b) | UTM Apache-2.0, QEMU target LGPL-2.1-or-later, patch unclear | UTM / Steve Shreeve |
| P1 | Refill, remap and reuse executable pages through aliases | Open to investigation | Distinguish safe reuse from a changed instruction stream | JIT correctness | [`01736f8a`](https://github.com/mamedev/mame/commit/01736f8a33935e622a89fa073b455311a28a3340) · [`0e039d58`](https://github.com/alollini/Ptolemy-Ports/commit/0e039d5857a650c73e1c208723cde78626ab1c11) | BSD-3-Clause / GPL-2.0-or-later test | MAME / R. Belmont and Ptolemy-Ports / alollini |
| P1 | Check MMIO on both sides of a guest page boundary | Open to investigation | Detect a doubled offset or a second device callback | Memory correctness | [`7db37093`](https://github.com/xenia-canary/xenia-canary/commit/7db37093dae81e91c60b7198d779d23b75d14631) | BSD-3-Clause | Xenia Canary / Shuren81 |
| P2 | Inject an interrupt at each permitted loop exit | Open to investigation | Catch missed polls and state lost across an interrupt | Timing | [`0246e50c`](https://github.com/habib256/pom68k/commit/0246e50c5714914c78fd545e7f029d5845b5685e) | GPLv3, study only | POM68K / Arnaud Verhille |
| P2 | Check guest PC reporting across invalid opcodes and selectors | Open to investigation | Identify the first unsupported operation without breaking valid fault recovery | Diagnostics | [`453cafc6`](https://github.com/ibraud/SheepRazor/commit/453cafc6867291ddb271f92ca3126c5fab1881fd) | GPL-2.0-or-later | SheepRazor / Isaac Braud |
| P1 | Perturb condition bits the JIT considers dead | Underway | Detect an incorrect assumption about a later overwrite | JIT differential tests | [Differential checker](https://github.com/rithulkamesh/dcompile/blob/baea95565ccfd7d18c5999dbbb29d5e0eab1257f/src/jit/difftest.h#L23-L142) | MIT | dcompile / Rithul Kamesh |
| P2 | Check host registers on JIT return | Open to investigation | Detect damage to caller state across helper exits | AArch64 ABI | [x86 precedent](https://github.com/Korkman/macemu/commit/58ec3ce67d8575ed9f608cd2830a3fabbc5bbc3e) | Generated header unclear | macemu / Korkman |

- [ ] **Store retry.** Require unchanged memory and base on fault, then one write of the old base and one update after resuming from the saved PC.
- [ ] **Invalidation measurements.** Compare non-overlap, overlap, aliases and page crossings. Count compilations and guard exits separately. Require the correct marker after a guest cache flush. Keep runs without a flush observational.
- [ ] **MMIO boundary.** Use two 4 KiB guest pages within one larger host page. Check exact address, byte order and callback count.
- [ ] **Interrupt timing.** Compare handler and return state with the interpreter. A deliberately skipped poll must fail the test.
- [ ] **Diagnostic exits.** Capture the dispatch PC in a child process. Confirm a handled VM fault still resumes.
- [ ] **Dead condition bits.** Vary one supposedly dead CR field and compare live state and final RAM with the interpreter. A branch that reads the field must change outcome. An omitted store must be detected.
- [ ] **Host register preservation.** Seed x19 through x28 and the low halves of v8 through v15. Check ordinary return, chained exit and helper fallback. The upstream fix concerns a different CPU backend.

## 3. Input and guest control

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| P1 | Queue a click behind a large relative move | Underway | Prevent an unintended drag or click at the wrong location | Pointer accuracy | [`230fbe68`](https://github.com/alollini/ShapeShiftShaver/commit/230fbe6871e2d0f4733c943828999fff6818dad2) · [`4f23f94e`](https://github.com/asvitkine/macemu/commit/4f23f94e8fd768742971e3ac2f6f19a049c05f8e) | GPL-2.0-or-later, both | ShapeShiftShaver / alollini and macemu / Alexei Svitkine |
| P1 | Release modifiers across focus changes | Open to investigation | Avoid stuck Shift and duplicate releases | Keyboard | [`3799defa`](https://github.com/Korkman/macemu/commit/3799defafac9e13146532430ef906c28959afe63) | GPL-2.0-or-later | macemu / Korkman |
| P1 | Separate keyboard layout from key-hold duration | Open to investigation | Improve fast typing on German and US layouts | International input | [`22353535`](https://github.com/LoetLuemmel/macemu/commit/22353535b3d399fe11b98100d44f7e6fbfff965c) · [`c7007bea`](https://github.com/LoetLuemmel/macemu/commit/c7007bea092d13d009c17167f071b53cc6755410) | Swift file unclear | PocketShaver and macemu / Pit Förster, Carl Björkman |
| P2 | Measure cursor latency on an idle desktop | Open to investigation | Find stale cursor frames hidden by continuous animation | Responsiveness | [`d718d1d0`](https://github.com/taquitos/macemu/commit/d718d1d0602ad98432f31b689d6249da6bcc22b2) | GPL-2.0-or-later | macemu / Joshua Liebowitz |
| P2 | Exercise Command-period during a blocked guest operation | Open to investigation | Give users a predictable way to cancel a responsive foreground tool | Automation | [`0fdd94f7`](https://github.com/LoetLuemmel/PocketBasilisk/commit/0fdd94f7d4ab10995cfd8fef27ce92b63dde3e7d) | GPLv2 text at root, file unclear | PocketBasilisk / Pit Förster |
| P2 | Dismiss an alert during game mouse capture | Open to investigation | Restore control when a guest dialog opens without host focus loss | Pointer ownership | [Alert probe](https://github.com/alollini/ShapeShiftShaver/blob/608e906b371c4c9f79dd98fac5a5944d15531cdf/tools/lab/alertcheck/alertcheck.c) | Probe grant unclear | ShapeShiftShaver / alollini |
| P2 | Reset fractional motion across capture and restart | Open to investigation | Avoid a stale delta or held button in a new session | Pointer state | [Pointer tests](https://github.com/amcchord/RetroBoot/blob/6f2d153497bd4474f0c62d276344552a29583242/presenter/tests/test_pointer.c#L201-L287) | Per component | RetroBoot / Austin McChord |

- [ ] **USB relative order first.** On the default NewWorld USB route, drain movement preceding a tap before reporting down and up. Preserve real drags, reverse motion, queue overflow recovery and OHCI retry. Confirm a guest click with capture enabled. Keep absolute positioning separate.
- [ ] **ADB packet order (separate control in the same investigation).** Trace a 600 × 400 move and same-tick tap at both packet widths. Require one destination click, no intermediate drag and a working held drag. Test hardware and HLE separately. Add guest StillDown and Button polling controls, keeping USB and ADB results separate.
- [ ] **Keyboard regression suite.** Check focus loss and compare 5, 15 and 30 ms taps. Verify saved bytes and the next unmodified key. Hold both Control keys and release one. Verify Control remains down until the second release.
- [ ] **Cursor measurements.** Compare idle and animated desktops by pointer mode. Measure the first visible cursor update, including host-drawn cursors.
- [ ] **Cancellation.** Use existing authorized input only. Verify release on takeover and timeout when the guest stops polling.
- [ ] **Captured pointer.** Click OK once while a foreground game owns the pointer. Require resumed motion. Repeat with focus loss and require capture to stay released. A background dialog must leave the game alone.
- [ ] **Fractional movement.** At unit scale compare two half steps within one grab with the same steps separated by recapture or a same-process restart. Verify reset and the next complete unit of movement.

## 4. Graphics and benchmarks

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| P2 | Measure upload, draw and readback separately | Open to investigation | Locate OpenGL costs hidden by aggregate scores | Graphics performance | [`9f54a5ce`](https://github.com/ibraud/SheepRazor/commit/9f54a5ce03710475f21f6f7a63badfe2479f2034) | GPL-2.0-or-later | SheepRazor / Isaac Braud |
| P2 | Clip textured triangles at an odd left edge | Open to investigation | Catch border corruption or FIFO stalls | Rendering accuracy | [`cdfe4f3d`](https://github.com/startergo/ptolemy/commit/cdfe4f3df0ee5af9a11ce8792d860402afabf9b7) | GPL-2.0-or-later header, exclude proprietary assets | Ptolemy / startergo |
| P2 | Report timing spread on fixed QuickDraw work | Open to investigation | Avoid mistaking run-to-run noise for a gain | Benchmarking | [`6e90d26c`](https://github.com/billcavalieri/macemu/commit/6e90d26cde9eb59c268f1a6a7c650000ca02e186) | Copyright notice only in timing files | macemu (sheepforce) / Bill Cavalieri |
| Explore | Reuse texture resolves across unchanged draws | Open to investigation | Reduce repeated work if profiling shows it dominates | GPU performance | [`b192671d`](https://github.com/pappadf/granny-smith/commit/b192671dbe88c7c9c7ad3c1dba9fd82f4cdeeb0c) | MIT at root | Granny Smith / pappadf |
| Explore | Exercise holes and empty contours in guest GLU | Open to investigation | Separate tessellator failures from renderer failures | Compatibility | [`21698979`](https://github.com/sierra760/PocketShaver/commit/21698979c809cbdd126fba644df2d34ea3b376b5) | GPL-2.0-or-later | PocketShaver / Sierra Burkhart |
| P1 | Audit all 17 ATI pixel records on the host | Underway | Reject duplicate or contradictory passing records | Test integrity | [Verifier](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/tools/tests/test_testbench_io.py#L68) · [Comparison method](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/tests/check_lion.py) | GPL-2.0-or-later / MIT at root | SheepStation and 32Silicon / Jackson Dam |
| P1 | Detect stale frames and incorrect texture binding | Underway | Catch two matching captures of the wrong frame | Hosted OpenGL | [Stale frames](https://github.com/chromasystemprofessional/Zac-OS-9/blob/a54809ce693927d5398482e48d589f2382aa97c9/tests/emulation/test_classic_probe.py#L91-L217) · [Texture test](https://github.com/ibraud/SheepRazor/blob/ef60a89cb1b90673e35f355e313008d4c5c50f94/tools/gl/gltest/gltest.cpp#L2989-L3025) | GPLv3 / GPL-2.0-or-later | Zac-OS-9 / Adam Lawson and SheepRazor / Isaac Braud |
| P2 | Compare QuickDraw acceleration and fallback | Open to investigation | Catch clipped writes and incorrect transfer modes | QuickDraw | [Colored XOR](https://github.com/benletchford/systemless/commit/cc3e4553a8611d0bc582c5a43c212478e8d51fb2) · [Probe](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/tools/qd-accel-probe/qd_accel_probe.c#L692-L760) | GPL-3.0-or-later / GPL-2.0-or-later | Systemless / Sam and SheepStation |
| Explore | Convert pixels while the completed transfer buffer is mapped | Open to investigation | Remove an intermediate copy if staging costs matter | Readback | [Current copy](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/opengl_spike/rave/rave_gpu.cpp#L363-L385) · [Surface ownership](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon/blob/25e336022d565c20c42aba18724ac9bb5e10f621/Source/PassthroughOpenGL/direct-vram-render-target-host.c#L1-L21) | GPL-2.0-or-later / MIT at root | SheepStation and Virtual Intel Mac / nfzerox |
| Explore | Pack plain RGBA byte textures directly | Open to investigation | Reduce measured upload time while preserving guest flags | Texture uploads | [Byte upload](https://github.com/ibraud/SheepRazor/blob/ef60a89cb1b90673e35f355e313008d4c5c50f94/SheepRazor/src/opengl/gl_texture.cpp#L192-L218) | GPL-2.0-or-later | SheepRazor / Isaac Braud |
| Explore | Use masked rectangles for mid-frame depth clears | Open to investigation | Trade fewer pass breaks for extra draws only if faster | Render passes | [Clear handling](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/src/mgl/draw.m#L1882-L2182) | MIT at root | 32Silicon / Jackson Dam |

- [ ] **OpenGL microbenchmarks.** Hold pixels and synchronization constant and count rejected operations. Revisit reuse only after measuring repeated resolves and testing eviction and rebind. Time the fence wait, map, staging copy, conversion and unmap separately. Count mid-frame clear splits and extra draws. Check clipped windows, padding and failed mappings before trying direct conversion.
- [ ] **Clipping regression.** Compare left edges 10 and 11 through the real FIFO. Require untouched guard pixels and a consumed marker.
- [ ] **QuickDraw timing.** Retain raw samples, pixel checks and work counts. Add median absolute deviation without changing acceptance thresholds. Split shape declines by operation, pixel area and time before considering patterned fills.
- [ ] **ATI journal integrity.** In an offline 17-tag fixture the host accepted 79 duplicate or inconsistent variants. The guest checks metrics independently. Reject all 79, keep the 34 missing or interrupted controls failing and accept the clean fixture. Validate per-case tolerances only in the ATI runner.
- [ ] **Hosted GL frame identity.** Draw 300 textures across 256 cells in 1,100 draws. Check last-bound colors and changing frame and window markers with guest GetCPixel after offscreen swap. Reject matching stale captures, exchanged windows and one deliberately wrong cell.
- [ ] **QuickDraw comparison.** Test eligible solid fills and simple srcCopy at 63, 64 and 65 pixels. Confirm the size threshold and compare with forced guest output. Require fallback for patterns, 16-bit surfaces and colored XOR. Check the first XOR result and restoration after the second.

## 5. Disks, resource forks and guest builds

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| P2 | Compare floppy format reports with the inserted image | Open to investigation | Identify incorrect geometry for older media | Storage compatibility | [`8649ba7d`](https://github.com/cat7/macemu-cat7/commit/8649ba7d0e8a2b2ae3cf81dd66dd2dd4bc2118f9) | GPL-2.0-or-later, derive geometry independently | macemu-cat7 / cat7 |
| P2 | Treat an unavailable or silent disk check as unmeasured | Open to investigation | Avoid reporting a damaged volume as clean | Data integrity | [`a5405af4`](https://github.com/jpep-in/okapia/commit/a5405af47f23e53ff1f8427fb0879c8b966cc849) | GPLv3 at root, study only | Okapia / Jonathan Pepin |
| P2 | Check resource identity by type and ID | Open to investigation | Detect a wrong resource after preload or Work Disk replacement | Developer tools | [`196077b5`](https://github.com/mihaip/infinite-mac/commit/196077b5cf0eb533fab7e4e7b759c8a12568ad96) · [`678e5ca1`](https://github.com/mihaip/macemu/commit/678e5ca152943940ed11b83a7d873eb5949163fe) | Apache-2.0 at root / GPL-2.0-or-later | Infinite Mac and macemu / Mihai Parparita |
| P2 | Preserve both forks and Finder metadata through import | Open to investigation | Avoid losing application identity or artwork | File exchange | [`892527c9`](https://github.com/codebutler/AfterTalk/commit/892527c93de30d3e9072981535b4bd9f554e5c28) | MIT at root | AfterTalk / Eric Butler |
| P2 | Rebuild guest resources when nested includes change | Open to investigation | Prevent stale icons and menus after incremental builds | Build reliability | [`3213b554`](https://github.com/jarreboum/Retro68/commit/3213b554eab795435e7223ec35edef5f64fdad6f) | GPLv3 at root, Rez.cc unclear | Retro68 / jarreboum |

- [ ] **Floppy geometry.** Compare Status 6 and 10, capacity and last-sector reads on disposable 400, 800, 720 and 1,440 KiB images. Preserve write bounds. Eject and remount a formatted disposable image to detect stale cached sizes.
- [ ] **Volume checks.** Separate bad extents, damaged catalogs and unavailable checkers. Keep HFS and HFS+ fixtures separate.
- [ ] **File round trip.** Use two resource types sharing an ID. Verify both forks, promised metadata and rejection of truncated maps. Defer a resource browser until a real diagnostic calls for it.
- [ ] **Rez dependencies.** Compare incremental and clean builds after icon-only and menu-only edits. An unchanged build should skip Rez. Keep the workaround until supported toolchains pass.

## 6. Networking, serial and transport

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| P2 | Trace multicast allocation and callbacks across restart | Open to investigation | Identify stale guest callbacks and unsafe deferred allocations | Ethernet reliability | [`91f2a88e`](https://github.com/ibraud/SheepRazor/commit/91f2a88eba905b1a2a0cb385230cde14ffc55374) · [`6674442e`](https://github.com/LoetLuemmel/macemu/commit/6674442ee9fef49cc7fdf302351f540303c56128) | GPL-2.0-or-later, cited headers | SheepRazor / Isaac Braud and macemu / Pit Förster |
| P2 | Exercise guest TCP recovery after VDE link loss | Open to investigation | Distinguish host reconnection from guest recovery | Networking | [`35fc366f`](https://github.com/sirmick/mac-phoenix/commit/35fc366f961fceac96525321b8a930788405c3da) · [`55283e1c`](https://github.com/ryaxnb/snow/commit/55283e1cac791f328c3fc80629fdf1533f15dd0f) | GPLv2 text / MIT at root | mac-phoenix / sirmick and Snow / ryaxnb |
| P2 | Split and coalesce binary RPC replies | Open to investigation | Protect the first byte and the next message boundary | RPC reliability | [`941631d9`](https://github.com/LoetLuemmel/AppleBridge/commit/941631d9ec78267ab55982c6d37b08d7b32a7ced) | MIT at root | AppleBridge / Pit Förster |
| P2 | Cancel one serial direction under backpressure | Open to investigation | Check isolation and clean reopen before adding hardware | Serial I/O | [`0d5cd715`](https://github.com/kanjitalk755/macemu/commit/0d5cd71541a80d322b09051102a324d823d909c2) · [`1d71da89`](https://github.com/BuilderGuy1/dingusppc/commit/1d71da89f3fade9cc62742ef4538ec816346481c) | GPL-2.0-or-later / GPLv3 at root | macemu / Eckhart Köppen and DingusPPC / BuilderGuy1 |
| Explore | Support dual-port MIDI hardware | Open to investigation | Connect classic music applications to external devices | Peripheral support | [`5c3bf374`](https://github.com/peatlabs/beige-box/commit/5c3bf3748fa6677301944ab5ca6cb361ecafdd53) | GPL-2.0-or-later, check InnoSys dependency | Beige Box / Brian Peat |
| Explore | Discover network services from Mac OS 9 | Open to investigation | Make reachable services easier to find | Network Browser | [`cdd3b88a`](https://github.com/codebutler/AfterTalk/commit/cdd3b88a28441cf8dbafda749f73ff5ef56c14ac) | MIT at root | AfterTalk / Eric Butler |

- [ ] **Restart lifecycle.** Identify the active driver and trace join, leave and traffic across Special → Restart. Require no old callbacks and successful post-restart delivery.
- [ ] **Link recovery.** Compare synchronous and asynchronous guest echo without rebooting. Require the correct nonce and one completion per request.
- [ ] **RPC framing.** Split a small response at every boundary. Preserve CR, LF and zero bytes, including back-to-back responses and EOF.
- [ ] **Serial lifecycle.** Use two synthetic PTYs at MIDI pacing. Verify port isolation, byte order and the first byte after reopen. Hardware qualification is separate.

## 7. Host integration

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| P2 | Open the same machine twice during startup, then quit | Open to investigation | Avoid a duplicate guest or a retained disk lease | App lifecycle | [`cbe4ae34`](https://github.com/LorenzoRD2003/OpenEmu/commit/cbe4ae34f30bb9682a03061e4871bd9943a264d6) | Unclear, behavior only | OpenEmu / LorenzoRD2003 |
| P2 | Cancel or retarget a file drop before import | Open to investigation | Avoid writes to the wrong machine | Drag and drop | [`09df6a6d`](https://github.com/zats/VirtualBuddy/commit/09df6a6df8242d171630cb1a5fda0e98fac46995) | BSD-2-Clause at root, Swift file unclear | VirtualBuddy / Sash Zats |
| Explore | Launch a guest application from the Dock | Open to investigation | Open it in the authorized machine that owns its disk | Desktop integration | [`23dd1785`](https://github.com/peatlabs/beige-box/commit/23dd17851adbf8b6cf59211d6b9cdbcc5e36972d) | Swift file unclear, GPLv2 text added later | Beige Box / Brian Peat |
| P1 | Verify mixed-mode callback state | Open to investigation | Catch argument or caller-state corruption | Native bridges | [Adapters](https://github.com/darlinghq/darling/blob/250f227f091b75bc6061dbea259346bfaa37a04c/src/frameworks/Carbon/LaunchCFMApp/cfm_mm68k.c#L358-L468) · [Mixed-mode test](https://github.com/benletchford/systemless/blob/4364fa24d72260c537f0ac5c38a86228176f86eb/src/systems/macintosh/loader/ppc/tests/mixed_mode.rs#L1407-L1478) | GPL-3.0-only / GPL-3.0-or-later | Darling and Systemless |
| P2 | Check scalar and pointer GL arguments | Open to investigation | Verify size, byte order and ownership across guest pages | Bridge ABI | [Generator](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon/blob/25e336022d565c20c42aba18724ac9bb5e10f621/Source/scripts/generate-passthrough-opengl.py#L556-L571) · [Typed calls](https://github.com/touchHLE/touchHLE/blob/ca1de89c578e79746f33c1332e28efd106c334ba/src/abi.rs#L258-L326) | MIT at root / MPL-2.0 | Virtual Intel Mac / nfzerox and touchHLE |
| Explore | Compare PEF imports with observed calls | Open to investigation | Prioritize expensive guest services by scene | App diagnostics | [Import scan](https://github.com/Shagulka/mac32/blob/dcfed5b9ad1ca1356bddd39ac6a26e564d536c28/src/main.c#L248-L254) · [Observed calls](https://github.com/lainejones/Execintosh/blob/44db37c3f375d0e0c0c2eaec8ae44cf523e24bbc/docs/trap-census.md#L23-L46) | GPLv3 at root for both | mac32 / Boris Khesin and Execintosh / lainejones |
| Explore | Batch fixed-size vector reads within one guest page | Open to investigation | Reduce translation calls without touching extra pages | Bridge performance | [Vector reader](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/src/opengl_spike/opengl_spike.cpp#L607) · [Leaf calls](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/src/interp/jit_leaf.h) | GPL-2.0-or-later / MIT at root | SheepStation and 32Silicon / Jackson Dam |

- [ ] **Launch lifecycle.** Require one running process, one shutdown and successful lease reacquisition. Repeat with two spellings of the same bundle path and verify one writable owner.
- [ ] **Drop lifecycle.** Require zero writes on cancel and one complete copy to the final eligible target. Preserve running-disk restrictions.
- [ ] **Mixed-mode callback.** Use a guest-owned transition vector with nonzero TOC and a two-argument descriptor. Check callee r2, argument order, result and restored caller r2 and stack pointer. Mutate the expected r2 and argument order independently.
- [ ] **Hosted GL arguments.** Test a scalar and a pointer selector with known guest inputs. Include a split across discontiguous pages, a refused second page and an early non-finite value. Preserve which pages the reference reads.

For the Dock idea, first try a per-machine SimpleText favorite in an already running machine with an armed Guest Agent. Confirm foreground ownership independently. Test ambiguous identity, a second launch and stale sessions after restart. Never persist a session nonce. See the [existing guest test](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/docs/dev/W4-GUEST-AGENT-C2-RECEIPT.md#L35-L49).

## 8. Performance ideas awaiting evidence

| Priority | Idea | Status | Expected impact | Category | Source code | Licence | Project / contributor |
|---|---|---|---|---|---|---|---|
| Explore | Move rare floating-point cases out of line | Open to investigation | Reduce hot code size if fallback frequency warrants it | JIT performance | [`a83c7c85`](https://github.com/PsychoSync/Ptolemy-x86_64/commit/a83c7c85f64a5271f688418692b548d3898ab534) | GPLv2 text at root | Ptolemy-x86_64 / Anthony Gillis |
| Explore | Release unused JIT lookup backing | Open to investigation | Reduce persistent dirty pages after restart | Memory footprint | [`8ee20eca`](https://github.com/FEX-Emu/FEX/commit/8ee20eca7655f14b4ad94da248ee7c05bb2a9591) | MIT | FEX / Justin Becker |
| Explore | Adapt Cuda polling to device activity | Open to investigation | Reduce idle work without delaying input | Scheduling | [`015e5a33`](https://github.com/mamedev/mame/commit/015e5a335e91fa476aa2d9b7aeb1858a0b0a66fc) | BSD-3-Clause | MAME / R. Belmont |
| Explore | Count duplicate translated blocks and unused gaps | Open to investigation | Estimate savings before considering reuse | JIT measurement | [`922f6179`](https://github.com/cemu-project/Cemu/commit/922f61793c7473c3e8957b4b3be734e06849aa81) · [`660a37c7`](https://github.com/RPCS3/rpcs3/commit/660a37c7a0595f34abc1ae4789ece546628bf88e) | MPL-2.0 / GPLv2 text at root | Cemu / Exzap and RPCS3 / elad335 |

## Boundaries and completion

- Keep the exploratory rows parked until a local workload, compatibility report or user need justifies a separate proposal. Disk ownership alone cannot authorize launching an app. Do not share translated code on byte equality alone.
- Existing ATAPI, PCI, nested-quit and double-rounding coverage is a starting point. Add cases only where a distinct gap remains. Keep transient frame loss and unsupported host-specific shortcuts out of scope.
- For guest results record the commit, ROM, VM state, medium and active device route. For performance claims include matched work counts and a correctness check. Record a skipped or unavailable test as unmeasured.
- Close this roundup when every proposed PR has a linked result or a documented disposition, and remaining exploratory ideas have a reason to revisit them. Credit adopted work in [CREDITS.md](https://github.com/khawkins98/SheepStation/blob/ba38af4795e15e5f477e4690e07be94debab3fe2/CREDITS.md).
