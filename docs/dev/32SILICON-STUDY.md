# What SheepStation can borrow from 32Silicon

[Current priorities and open decisions](ISSUE-205-ROADMAP.md)

26 December 2026. Source review and four offline experiments against SheepStation
[92fb5a154](https://github.com/khawkins98/SheepStation/tree/92fb5a154023420e8803dd52b80b179435b0bbbd).
No guest, GPU, external emulator or performance gate ran. All new counts below come from synthetic
inputs. Previous guest measurements are linked separately.

**Keep Mac OS 9 in charge of the machine.** Use 32Silicon as a reference for the points where
we already hand work to the host. First strengthen the evidence for graphics correctness, then
measure the frequency and cost of these handoffs before implementing more of them.

[32Silicon's runtime](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/docs/architecture.md)
loads i386 Mach-O applications and binds imports to host implementations. It controls the
application's address space. [Ptolemy Optics](https://github.com/dadanobel/ptolemy/tree/38e560745a2ce1b018126b69d7e5e92f53a5f8ac/src/optics)
receives device commands from the original guest driver. SheepStation boots the OS and can also
intercept selected operations above the driver. Hosted OpenGL takes this approach through
a guest PowerPC library. QuickDraw hooks can decline an operation and let the guest execute it.

## 1. Check what graphics tests actually recorded

[32Silicon's checker](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/tests/check_lion.py)
compares expected text with archived Lion outputs. Unexplained differences and obsolete exceptions
both need attention. [Ptolemy's comparator](https://github.com/dadanobel/ptolemy/blob/38e560745a2ce1b018126b69d7e5e92f53a5f8ac/guest/antiochus/os9/compare.py)
also checks repeated runs and image evidence. Use the first approach for reviewed differences
between platforms and the second for repeatability within a platform.

I built a synthetic journal using all 17 tags from
[the ATI runner](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/e2e/run_ati_pixel_witness.py#L63) and the metric layouts in
[the guest program](../../SheepShaver/tools/guest-testbench/rave_gl_witness.c).
Both the [existing verifier](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/tools/tests/test_testbench_io.py#L68)
and a scratch validator accepted the clean input. Each mutation changed one record at a time.

| Mutation | Cases | Accepted by verifier | Accepted with extra checks |
|---|---:|---:|---:|
| Missing or interrupted record | 34 | 0 | 0 |
| Duplicate PASS | 17 | 17 | 0 |
| Negative control reports no defect | 1 | 1 | 0 |
| RAVE PASS reports one bad pixel | 7 | 7 | 0 |
| GL PASS reports one bad pixel in one of three comparisons | 27 | 27 | 0 |
| One GL comparison absent | 27 | 27 | 0 |

The host collects a set of passing names. It cannot independently catch contradictory metrics.
The guest checks the pixels itself, and the runner also checks authenticated completion.
These mutations establish a host audit gap. They do not establish that a live run falsely passed.

**First change.** Add a validator specific to the ATI runner. Require one record per expected tag,
the control's one bad pixel and maximum difference of 255, and all expected comparison fields.
Check limits against the guest's per-case tolerances. The spike checked only the listed mutations.
Keep the generic parser usable by ISA and QuickDraw. A within-tolerance change can be reported
separately from failure. Preserve raw metrics by profile and require a reason for each accepted
difference. For Hosted OpenGL, split [vendor and capability assertions](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/tools/guest-testbench/opengl_triangle_probe.h#L69)
from portable clipping, lighting and texture probes before attempting an Apple GL reference run.

## 2. Measure Hosted OpenGL clear costs

[32Silicon](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/src/mgl/draw.m#L1882-L2182)
can issue a masked rectangle during an active render pass. SheepStation already uses
[rectangles for partial clears](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/src/opengl_spike/opengl/gl_context.cpp#L1563).
A full depth clear at depth 1 after queued draws can force a flush.

I compiled the baseline [Draw, Clear and same_state routines](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/src/opengl_spike/rave/rave_gpu.cpp#L697)
with a counting replacement for flush. Each segment submitted 100 identical-state triangles.
Between segments I issued either a depth clear or six vertices with depth writes enabled and
color writes masked. Both arms retained the initial clear.

| Intervening clears | Current flushes / batches | Rectangle flushes / batches |
|---:|---:|---:|
| 0 | 1 / 1 | 1 / 1 |
| 1 | 2 / 2 | 1 / 3 |
| 8 | 9 / 9 | 1 / 17 |

Count real mid-frame depth-only splits separately from upload and capacity flushes. If frequent,
compare GPU time and frame time with identical scenes. Verify overlapping geometry before and
after a clear, color preservation, depth visibility, scissoring and masks. The harness counted
queued work only. Extra full-screen drawing may cost more than a pass boundary.

## 3. Preserve guest memory behavior while reducing bridge calls

[32Silicon's leaf calls](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/src/interp/jit_leaf.h)
specialize small operations in translated code. A narrower SheepStation experiment is to reduce
repeated address translation inside [float_vector_call](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/SheepShaver/src/opengl_spike/opengl_spike.cpp#L607)
before changing JIT dispatch.

Using the real [ReadWord and ReadRam](../../SheepShaver/src/opengl_spike/guest_buffers.h)
with a mock translator, I modeled 2, 3 and 4 floats at every aligned start in a 4 KiB page,
with finite inputs or one NaN at each possible index. The next page mapped to a discontiguous
frame or was refused. All variants agreed on acceptance and accepted bits in 24,576 cases
(6,138 accepted).

| Strategy | Translation calls | Cases touching different guest pages from baseline |
|---|---:|---:|
| Validate each word | 57,335 | 0 |
| Copy whole vector before validation | 24,628 | 20 |
| Copy whole vector only within a page | 24,645 | 0 |

An early NaN can stop the original loop before it touches the second page. Eager copying can
consult that page and potentially change the guest's page reference state. Prefer the same-page
variant if profiling shows these selectors matter. Preserve alignment, overflow and null checks.
The synthetic input mix overrepresents invalid vectors. Translation counts do not predict FPS.

The [matched Quake III experiment](../BENCHMARKS.md#quake-iii-with-virtual-memory-on)
already found a major return-path improvement on Mac OS 9.2.2, v02.28, 256 MiB, VM on,
Hosted OpenGL on SheepStation Display, demo001 at 640×480×32. Restoring JIT execution at high
virtual addresses raised median FPS from 31.25 to 139.90. The earlier discovery profile
predates this fix. Re-measure call counts, swap waits and interpreter time in the timed replay
before prioritizing further CPU changes. Existing [PPC fuzzing](../../SheepShaver/jit-test/run-multi-family-fuzz.py)
already covers multi-instruction sequences and shrinking.

## 4. Separate QuickDraw fallback reasons

[32Silicon implements QuickDraw calls](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/src/bridge/qt_quickdraw.c#L1984).
SheepStation can keep port state, clipping and fallback in Mac OS 9.
In the [W2 probe records](https://github.com/khawkins98/SheepStation/blob/92fb5a154023420e8803dd52b80b179435b0bbbd/docs/dev/SHEEPSTATION-DISPLAY-W2-2D.md#L146) for Mac OS 9.2.2 v02.28,
shape accounted for 371/519 listed declines with VM on (quake3-installed.dsk clone) and
272/413 with VM off (vm-off-seed clone). These are separate probe workloads. Shape combines
non-solid fills and complex blits. The 83 small declines per run cover at most 5,229 pixels each
run, under 0.15% of each run's accelerated pixel count.

A scalar reference and tiled 8×8 monochrome pattern fill agreed on all 2,048 synthetic 32-bit
buffers (seed 32, 64 phases, eight widths, four offsets, eleven padded rows, 1,856 row splits
at 4 KiB boundaries). A deliberate byte change was detected. This checks arithmetic on contiguous
storage. It says nothing about actual QuickDraw pattern origin, guest mappings or speed.

Split shape counts by operation and record pixel area and time in Finder and a drawing application.
Only try patterned patCopy if it accounts for substantial work. Compare output to forced guest
fallback, including clipping and discontiguous pages. Keep existing size thresholds pending evidence.
