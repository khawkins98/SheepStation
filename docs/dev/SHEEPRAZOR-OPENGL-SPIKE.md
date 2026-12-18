# SheepRazor OpenGL bridge spike

SheepRazor 0.2.2 ran the classic Quake III Arena 1.11 demo with textured gameplay on an Apple
M5. Its Mac OS 9.0 reference run reported 1,346 frames in 6.0 seconds at 640×480×32
(223.7 fps). SheepStation's Mac OS 9.2.2 Rage 128 Pro run delivered a black frame after fixing
the observed texture format and filtering rejects. The reference establishes a viable alternative
graphics path. A performance comparison needs common guest settings and rendered output.
See [benchmark configuration](../BENCHMARKS.md) and [PR #44's upstream audit](https://github.com/khawkins98/SheepStation/pull/44#issuecomment-7854698721).

## Prototype

The local spike adds an opt-in `NS_OPENGL_SPIKE=1` entry for the SheepRazor 0.2.2 library.
It publishes the native PPC thunk at the release ABI's `0x28e0` low-memory word. The handler
recognizes CFM init and termination and implements a single synthetic `GL_MAX_TEXTURE_SIZE`
query. The query accepts one aligned guest word and uses the PPC translation and write
permission check for that word. It returns 2,048 as a sentinel. There is no renderer in the
prototype.

The rebuilt emulator reached Finder with the v02.28 ROM, guest Virtual Memory active, and
the feature flag enabled, then shut down cleanly. The boot log recorded
`[OPENGL-SPIKE] published entry=5058fcf8`. The library fixture was carried on a secondary
HFS+ exchange disk connected through the classic disk bridge. The Quake fixture was cloned
per run. The working fixture and read-only archive still had matching SHA-256 digests.

The CFM round trip is **unmeasured**. The first optical arm stalled before Finder. The
classic-disk arm mounted the probe volume and reached the probe application in Finder.
Both the adjacent library trial and a probe carrying the original fragment for
`GetMemFragment` yielded zero native-dispatch receipts. The latter run confirmed Finder
selection and issued Open, with no in-app receipt to authenticate execution or distinguish
a CFM loader error from the thunk failing to run. The next test should record app entry and
the `GetMemFragment` return code through an independent guest channel. Then require an
init receipt, a guest-verified data write and a termination receipt before porting the
renderer. Windowed rendering and Quake performance on this route are pending.

## Proposed product boundary

Add a per-VM **Accelerated OpenGL** setting for NewWorld 9.2.2. Treat it as a guest library
and host rendering feature that can use the existing display adapter for scanout. SheepRazor
replaces `OpenGLLibrary` with a PowerPC CFM shim, handles the OpenGL 1.1 and AGL calls on
the host, and sends draws through its SDL3 GPU backend. That route can bypass the ATI 3D
register stream for OpenGL applications. Keep the hardware adapter selection for ATI driver
testing and applications using hardware-facing APIs. Direct RAVE and Glide coverage require
their own validation. Keep the Apple library recoverable when users turn the feature off.
[SheepRazor rendering design](https://github.com/ibraud/SheepRazor/blob/v0.2.2/PLAN.md#rave-opengl-and-the-jit)

The initial port can use the existing native-op dispatch and SDL3 presentation. It needs a
versioned CFM contract covering r2, r3–r10, the floating-point registers, stacked
arguments and the `glc_cc` call-table convention used by Apple GLU. Use SheepStation's
guest translation to copy client arrays, textures, pixel data and output buffers page by
page. Keep deferred GPU work in host-owned storage until readback can validate the current
guest drawable, clip region and mapping. An application can exit or reclaim those guest pages
before a swap completes. Start with synchronous readback into the guest PixMap, then measure
whether asynchronous swaps are needed. This retains a path through SDL3 presentation for
screenshots, VNC and QuickDraw compositing.
[Native dispatch](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)
[Guest translation API](../../SheepShaver/src/include/guest_xlate.h)
[SDL3 presentation](../../SheepShaver/src/SDL/video_sdl3.cpp)

The app already resolves per-VM graphics policy and disables adapter changes while a VM
runs. Use that lifecycle for a distinct setting and add the effective routing to its
diagnostics and saved configuration. Check extension installation, disable and recovery
on a cloned disk first. Require a shutdown for a routing change. Give restart and hibernate
an explicit contract for guest library state and host GPU resources before offering the
setting in the app.
[App graphics policy](../../SheepStation/src-tauri/src/main.rs)
[Persisted formats](PERSISTENT-FORMATS.md)

## Estimate

These are cumulative estimates for one developer on macOS, assuming a reviewed, attributed
reuse of the compatible GPLv2-or-later code. The five core OpenGL/RAVE implementation files
in 0.2.2 total about 6,200 lines. The estimate assumes reuse of the renderer and shaders,
with the native dispatch, guest memory access, and lifecycle adapted to SheepStation.
See the [upstream license and attribution](https://github.com/ibraud/SheepRazor/blob/v0.2.2/COPYRIGHT)
and the [lineage audit](../UPSTREAM-LINEAGE-SYNC.md).

| Milestone | Elapsed engineering time | Exit evidence |
|---|---:|---|
| First rendered window | 3–5 working days | An OpenGL triangle presented in a 9.2.2 guest window and captured through SheepStation, with VM on and off |
| Local Quake III preview | 1–2 weeks | Known-good textured scene, repeatable `demo001`, context teardown, and working GLU on the private fixture |
| First-class opt-in | 4–6 weeks | Managed install, disable and recovery, cold boot and restart, explicit hibernate behavior, windowed/fullscreen correctness, and graphics regressions wired to diagnostics and tests |

The largest uncertainty is correctness and cost of readback into VM-on guest windows,
especially during resize, mode changes, and concurrent QuickDraw updates. Run the existing
RAVE/OpenGL pixel witness on the ATI route and reuse its OpenGL cases on the new route
with the route-specific assertions adjusted. Benchmark Quake windowed and fullscreen with
matched networking, color depth, resolution, RAM and sound. Broader title coverage and a
clean-room rewrite have separate scope.
[Existing pixel witness](../../SheepShaver/e2e/run_ati_pixel_witness.py)
[Quake workload](../../SheepShaver/e2e/run_quake3_demo.py)
