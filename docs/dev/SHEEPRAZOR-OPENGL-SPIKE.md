# SheepRazor OpenGL bridge spike

SheepRazor 0.2.2 ran the classic Quake III Arena 1.11 demo with textured gameplay on an Apple
M5. Its Mac OS 9.0 reference run reported 1,346 frames in 6.0 seconds at 640×480×32
(223.7 fps). SheepStation's Mac OS 9.2.2 Rage 128 Pro run delivered a black frame after fixing
the observed texture format and filtering rejects. The reference establishes a viable alternative
graphics path. A performance comparison needs common guest settings and rendered output.
See [benchmark configuration](../BENCHMARKS.md) and [PR #44's upstream audit](https://github.com/khawkins98/SheepStation/pull/44#issuecomment-7854698721).

## December 19 overnight results

The local `spike/sheeprazor-opengl` branch renders the Quake III demo and the
windowed triangle through the same SheepRazor library on Mac OS 9.2.2. The
window test verified clipping and an overlapping QuickDraw window with guest VM
on and off. A VM-on Restart preserved the emulator PID and reran the window
probe successfully. The fixture installer and Apple-library recovery both
passed on cloned disks.

The repeat benchmark passed twice per VM setting and measured median
**26.5 fps with VM on** and **77.3 fps with VM off** on the same host, binary
and prepared fixture. GPU readback averaged about 1.9 ms per swap in both
settings. The VM-on CPU profile and JIT-exit census direct performance work
toward guest CPU execution, including the origin of the subnormal FP results.
[Paired benchmark and profiles](#matched-vm-on-and-vm-off-replays)

The local `task-observer` gate passed all 14 stages against `7741d9a6`.
The authoritative JIT comparison scored 100 with 1,487 passing vectors.
The offline harness recorded 5,367 passes and 28 skips, and the macOS host
integration suite recorded 34 passes. The portable and ROM compatibility-plan
checks are deferred to CI under the repository gate policy. The private
`overnight-task-observer.log` and `task-observer-invocation.json` retain the
gate output and exact source receipt.

## Prototype

The local spike adds an opt-in `NS_OPENGL_SPIKE=1` entry for the SheepRazor 0.2.2 library.
It publishes the native PPC thunk at the release ABI's `0x28e0` low-memory word.
The first ABI probe checked CFM init, termination and an aligned translated
`GL_MAX_TEXTURE_SIZE` write with 2,048 as the expected value. Later commits
added the bounded offscreen and drawable rendering paths, and the renderer
queries and fixed-function OpenGL calls exercised by the Quake demo.

### CFM and guest memory results

The first boot wrote the thunk pointer before NewWorld replaced low memory. An independent
guest window receipt showed `0x28e0=0` and `GetMemFragment=-2821`. That CFM error means
the fragment's initialization routine returned an error. SheepRazor's original fragment
returns an error when the entry word is zero. SheepStation now publishes the pointer
through the active guest mapping with the existing guest bridge signatures. It refuses to
overwrite an unexpected nonzero value.
[Apple CFM result codes](https://dev.os9.ca/techpubs/mac/PPCSoftware/PPCSoftware-66.html)

All three arms used the v02.28 ROM, Mac OS 9.2.2, a private clone of the Quake III ATI
games disk, and the original SheepRazor 0.2.2 PPC library fragment. A Retro68 guest
application independently journaled the entry word, CFM status, and value read back from
its own memory. Each arm shut down cleanly.

| Guest Virtual Memory | OpenGL bridge | Guest journal | Native dispatch |
|---|---|---|---|
| On, guest-controlled | Enabled | Nonzero entry, load and close returned 0, query read 2048 | Init, translated write, termination |
| Off, OS request declined by hybrid policy | Enabled | Nonzero entry, load and close returned 0, query read 2048 | Init, translated write, termination |
| On, guest-controlled | Disabled | Zero entry, loader returned `-2821` | No dispatch |

This covers the shipped library's CFM lifecycle and one translated write. The probe
loads a private copy of the fragment and leaves Apple's extension installation alone.

### Repeating the ABI check

Build the optional `OpenGLAbiProbe_APPL` target with the pinned Retro68 PPC toolchain
shown in [host-tools.mk](../../SheepShaver/mk/host-tools.mk). Bind the release's
`Guest Extensions/SheepRazor OpenGL.bin` into the build container and pass its path
with `-DSHEEPRAZOR_OPENGL_MACBINARY=...` at configure time. The build extracts the PEF
data fork locally and includes it in the test app.

Stage `OpenGLAbiProbe.bin` on a private TestOut HFS exchange disk and launch it in
Finder. Use the `newworld-ati-cursor-v0228` boot profile with a private copy of the
ATI games disk. Set `NS_OPENGL_SPIKE=1` for the two positive arms and
`NS_M18_GUEST_VM_OFF=0` or `1` to select the Virtual Memory policy. With the bridge
disabled, use `NS_OPENGL_SPIKE=0` and require both the guest loader failure and the
absence of native dispatch. Read `opengl_abi_probe.txt` from TestOut after shutdown.
[Exchange disk and journal helpers](../../SheepShaver/e2e/run_ati_pixel_witness.py)
[Guest probe source](../../SheepShaver/tools/guest-testbench/opengl_abi_probe.c)

## First rendered window

The optional `OpenGLTriangleProbe_APPL` target uses the same original CFM library. The
adapter exposes one offscreen AGL context per library connection and the scalar calls
needed to clear a target and draw a triangle. It sends those calls to the SheepRazor
renderer, synchronously reads the SDL GPU target, and validates every destination page
before copying any pixels to the guest's locked 32-bit GWorld. The guest uses QuickDraw
`CopyBits` to show the image in a window with its clip set to the left half.

On the v02.28 Mac OS 9.2.2 ATI games-disk clone, the 128×128 target rendered through
SDL GPU's Metal backend. With guest Virtual Memory on, the guest read a red triangle
pixel in the GWorld and in the window, green in the clipped half, and dark blue in the
clear-color background. A cropped console capture showed those same regions. This
exercises GPU readback, guest address translation, QuickDraw clipping and console
presentation. The first VM-off arm completed the Metal swap and returned the blue
clear color, yet the triangle's expected red pixel was blue. Its guest could not verify
the window stage. The paired run does not establish VM-off rendering parity.

### Direct AGL drawable

The optional `OpenGLDrawableProbe_APPL` target binds the window with `aglSetDrawable`
and presents through `aglSwapBuffers` without a guest `CopyBits` call. On v02.28 with
guest Virtual Memory on, its journal and cropped console frame reproduced the red
triangle, blue clear color, and untouched green half. The adapter rereads the
CGrafPort, PixMap, visible region and clip region at every swap. It admits the
current 32-bit ATI framebuffer. Rectangular regions use bounds directly and complex
regions use QuickDraw inversion rows. With Virtual Memory on, a covering magenta
window kept its color during a second swap. A pixel erased before that swap returned
to red in the exposed part of the triangle, and the clipped green half stayed
green. The guest journal recorded all three pixels and the guest shut down cleanly.

An early VM-off trace captured the first vertex as `0,0` at host dispatch. The
second and third vertices were correct. The image contained 1,475 non-background
pixels versus 5,716 with VM on. An otherwise matching VM-off run with
`NS_FP_GATE=0` recovered the expected vertex arguments and passed the offscreen
and clipped-window checks. That switch also disables the vector lazy gate by
default. A split-gate diagnostic with `NS_LAZY_GATE_SPLIT=1 NS_FP_GATE=0` likewise
received the three expected vertex arguments.

A later VM-off pair ran the direct drawable and overlapping-window test twice,
with `NS_JIT_SCALAR_FP_FAST=0` and the default fast path. Both journaled the
expected four colors, the intact magenta cover, and a clean shutdown. The default
VM-off run verifies the direct triangle and clipping on that build. The trigger
of the earlier first-vertex failure remains unidentified. The private evidence
is in `gl-spike.q4PrHt/launch-triangle-vm-off-{slow-control,fast-paired}.log` under
the Quake workload directory.

A same-PID Finder restart also passed on VM-on. Two separately named copies
of the drawable probe recorded the same triangle and overlap results, one before
and one after Restart. Both CFM connections closed, the second boot republished
the thunk entry, and Finder shut down cleanly. The private journals are in
`gl-spike.q4PrHt/triangle-vm-on-restart/`.

### Quake III renderer discovery

A local SheepRazor 0.2.2 reference run with OpenGL logging enabled captured the demo's
actual renderer negotiation. It used AGL 1.1, a single accelerated renderer, a
double-buffered RGB context with a 16-bit depth request, synchronous swap interval
zero, and standard OpenGL strings. The recorded workload mixed immediate-mode
vertices with client arrays, including `glArrayElement`. Matrix loads and 2D
texture uploads crossed the guest/host boundary. This was an API trace with logging
overhead, so it supplies no performance comparison.

The SheepStation drawable probe replayed the same version, device and pixel format
queries with guest Virtual Memory on. It received AGL 1.1, the GPU flag, a 32 MiB
compatibility budget, 16-bit depth, zero stencil bits, and guest-readable renderer
strings. The direct and covered-window pixel checks still passed on the same boot.
This exercises the initial handshake independently of the full Quake launch.

### Quake III texture and vertex inputs

The `OpenGLTexturedProbe_APPL` target replays the reference game's 2D texture,
subimage, matrix, client-array and `glArrayElement` calls through the shipped
CFM library. The texture source and vertex array cross 4 KiB guest page boundaries.
The texture upload also exercises the ninth PPC stack argument. On v02.28 with
guest Virtual Memory on, the guest reported `glGetError=0` and saw the red textured
triangle, blue clear color, and both clipping controls in the actual ATI window.

The renderer copies the admitted texture, matrix and array inputs page by page
using the trapping guest's translation. The other donor pointer handlers are still
outside the adapter's call set. This fixture establishes rendering with translated
client data. It does not measure Quake throughput or establish that a tested page
boundary mapped to physically discontiguous frames.

### Quake III preview on SheepStation

The classic v1.11 demo launched on the v02.28 Mac OS 9.2.2 ATI games-disk clone with
guest Virtual Memory on, SLIRP attached, and the original SheepRazor library in
Extensions. The Apple library's two forks were retained in a backup folder on the
private clone. The canonical Quake fixture and read-only archive were separate
from the installation and boot disks.

The application entered the hosted CFM library, produced repeated 640×480 Metal
swaps into its QuickDraw drawable, and displayed a textured gameplay scene. A
cropped gameplay frame showed the stone stairs, weapon view and lighting effects.
With this arm the original black-frame symptom is absent.

The first timing attempt did not produce an authenticated score. The application
returned to Finder with `DSErrCode=000a` after the console was recovered and several
benchmark commands were submitted, including enabling the game's disk log.
The boot log recorded PPC illegal-instruction execution before the CFM termination
call. The order establishes the guest error and the rendering result separately.
The controlled replay omitted the disk-log command, verified the console was
responding before playback, and opened the console after the replay to read the
score. Quake reported **1,346 frames in 94.2 seconds (14.3 fps)** and then quit
normally. SheepStation observed CFM termination and a clean guest shutdown. This
single Apple M5 sample used the shared boot gate, 640×480 scanout, guest VM on,
SLIRP and SDL GPU Metal. The different guest OS, ROM and presentation path in
the SheepRazor reference prevent a matched performance comparison.

Private score receipt:
`gl-spike.q4PrHt/quake-preview-timedemo-controlled/score-console.png` under the
Quake workload directory. SHA-256:
`02430ca33b49cdb4cee7609f20ea7a72557e1fdb2620ef0213443b67570d577a`.
The trigger of the earlier guest error remains unmeasured.

### Exclusive replay and early swap timing

A replay under the exclusive host gate reported **1,346 frames in 85.6 seconds
(15.7 fps)**. The guest scene crop shows a textured room and an opponent. The
runner reached the score but marked the arm inconclusive after OCR misread the
elapsed time, so this is a visually verified score without a harness PASS.
The two private crops are in `gl-spike.q4PrHt/benchmark-vm-on-visual/`.
The score SHA-256 is
`cd8b56c788b83a4c5e012998129e75101d935901f43eb3da261efaa6a4522981`.

An earlier launch with the same instrumentation exited with a guest type 10
error after a shorter warm-up. It recorded 506 swaps, zero rejected, 664 ms
inside the swap path, and 624 ms in the nested SDL GPU readback path. These
are startup and menu aggregates before the replay. They establish the cost
of those swaps. Timedemo needs its own swap measurements before choosing a
performance optimization.

### Matched VM-on and VM-off replays

These single runs used private clones of the same prepared game disk, the same
SheepStation binary, Mac OS 9.2.2 v02.28, 640×480 SDL GPU Metal and SLIRP. Both
ran under the exclusive host gate. The guest confirmed each VM state. Both arms
rendered textured arena scenes, completed the replay, recorded zero rejected
window swaps, and shut down cleanly.

| Guest Virtual Memory | Frames | Seconds | FPS | Result |
|---|---:|---:|---:|---|
| On | 1,346 | 68.8 | 19.6 | Automated PASS |
| Off, hybrid policy declined the disk's request | 1,346 | 16.2 | 83.1 | PASS after manually reopening the console for the score |

The VM-off sample was 4.2× faster. The all-session mean swap duration was
1.35 ms with VM on and 1.20 ms with VM off. Those durations include menu draws,
and the VM-off arm spent longer in the menu while the score was being recovered.
The corresponding result and score files are retained privately under the Quake
workload directory `gl-spike.q4PrHt`. The two JSON receipts are
`benchmark-vm-on-result.json` and `benchmark-vm-off-result.json`. The VM-off
score crop, `vm-off-score-assisted.png`, has SHA-256
`eb74f33576339a6f4f003edf49a5c59a835fcf2e813d10543485fb41d704aa42`.

A follow-up used two unattended replays per VM state, with a binary that
also reports cumulative timings every 32 hosted swaps. Both arms passed under
exclusive admission with no rejected swaps and clean shutdown. Each replay
reported 1,346 frames.

| Guest Virtual Memory | Replay FPS | Median FPS | GPU readback per swap in the middle of playback |
|---|---|---:|---|
| On | 24.3, 28.7 | 26.5 | 1.85 ms, 1.89 ms |
| Off | 78.9, 75.7 | 77.3 | 1.86 ms, 2.10 ms |

Each readback figure covers 1,088 swaps away from the loading and menu
boundaries. It measures the SDL GPU submission, fence wait, and copy into host
memory. The two medians differ by 2.9× while the per-swap measurements overlap.
The repeated runs use a fresh clone per VM setting and retain both samples
within each guest boot. Private receipts are
`benchmark-vm-on-rolling-result.json` and `benchmark-vm-off-rolling-result.json`
under `gl-spike.q4PrHt`.

An eight-second VM-on host process sample during arena playback found the PPC
CPU thread in the translation-safe decoded instruction loop in 1,179 of 1,710
samples (69%). The SDL GPU readback call was on that thread in 89 samples (5%).
The matching VM-off host sample found the decoded loop in 459 of 1,618 samples
(28%), including 456 in its nested SheepShaver dispatch handler. VM-on had 151 samples
under that handler within the same loop. The guest instruction handlers account
for most of the remaining VM-on samples in the loop. The SDL GPU readback call
was present in 275 VM-off samples (17%). The exit receipt confirmed active native
JIT dispatch in both exclusive runs. The exact guest sites driving the increased
decoded execution remain unmeasured. Both host samples ran during separate
functional replays outside the exclusive benchmark table.

A separate paired JIT-exit census found 16.64 million scalar FP slow calls
with VM on and zero with VM off. Nearly all of the VM-on calls classified their
result as subnormal. Both census arms completed the 1,346-frame replay. These
are whole-session counters, including boot and menus, and the census can alter
execution timing. The counts identify a floating-point difference to localize
alongside the CPU profiles. They do not prove which guest routine produced it
or how much of the VM-on slowdown it explains.

The VM-on sound control verified `s_initsound=0` in Quake, restarted its sound
configuration, and completed the same replay at 27.4 fps. The whole-session
scalar FP slow-call count fell to 9.01 million, versus 16.64 million with sound
enabled. The replay still ran in the same VM-on performance range. The sound
control changed one game setting on a private clone and was outside the
exclusive benchmark. It narrows the next investigation to the guest routines
that still enter decoded execution and produce subnormal results.

### Running the hosted Quake lane

```sh
make -C SheepShaver bench-quake3-demo \
  SYSTEM=/path/to/private-hosted-quake.dsk NATIVE_NVRAM=off RUNS=1 \
  E2E_QUAKE3_ARGS='--renderer host-opengl --guest-vm on --demo-timeout 210'
```

The runner uses the 640×480 demo mode. It clears the console, checks that the
guest echoed a fresh token, captures part of the arena during playback, and
reads the 1,346-frame score. The result also records host window swaps, guest
system-error state, CFM teardown and clean power-down. The benchmark target
requires exclusive host admission. Use `e2e-quake3-demo` for the shared functional
lane and `--guest-vm off` to test the hybrid VM policy. Both targets clone
`SYSTEM` before booting.

Add `--display standard` to `E2E_QUAKE3_ARGS` to run hosted OpenGL on Standard
Display. The runner explicitly switches off the ATI device and its apertures
and requires an emulator receipt for the mapped Standard Display framebuffer.
Use `--guest-vm on` on the prepared fixture, or `--guest-vm disk` on a
private clone with Virtual Memory switched off in the guest Memory panel.

### Preparing another private preview disk

Build the optional `OpenGLSpikeFixture_APPL` target with the same Retro68 toolchain
and `SHEEPRAZOR_OPENGL_MACBINARY` input used by the ABI probe. This target stages
both forks from that release input. Use `build_testout_disk` to place
`OpenGLSpikeFixture.bin` on a private TestOut exchange disk. Boot a new writable
clone of the installed Quake fixture under the host gate and launch the app from
TestOut. After shutdown, use `read_testout_journal` to read `opengl_install.txt`.
Require `stage-forks=0`, `exchange-forks=0` and `install=0`. The branch target
recorded all three and exited cleanly on a new clone of the installed fixture.

The app exchanges the staged library and the existing file in Extensions.
The original forks stay at `System Folder:OpenGL Spike Backup:OpenGLLibrary`.
An existing backup must match the complementary library before exchange. Retain the archived Quake
fixture as the recovery point. Launch the preview by cloning the prepared disk
again, with the bridge enabled from boot.

To test recovery on a clone of that prepared disk, build and launch
`OpenGLSpikeRestore_APPL` in the same way. It verifies both active forks against
the release before exchanging them with the backup. The recovery arm recorded
`active-hosted-forks=0`, `exchange-forks=0`, `restore=0` and a clean shutdown.
The next cold boot verified the Apple shared library with the bridge disabled.
The guest saw a zero bridge entry word and enumerated the Apple software and
accelerated ATI renderers. It then shut down cleanly. The canonical installed
Quake disk and its December 18 archive both retained SHA-256
`3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f`.
[Exchange disk and journal helpers](../../SheepShaver/e2e/run_ati_pixel_witness.py)
[Guest fixture source](../../SheepShaver/tools/guest-testbench/opengl_fixture.c)

### Renderer provenance

This local experimental branch uses a Tier 3 port from SheepRazor v0.2.2,
`781c3606810c3a98819b356e72b8605e73cb8994`, under GPL-2.0-or-later. The port carries
`SheepRazor/src/opengl/gl_context.{cpp,h}` and the selector table generated by
`tools/gl/mkgllib.py` from `tools/gl/functions.txt`. It also carries
`SheepRazor/src/rave/rave_gpu.{cpp,h}`, its generated `rave_shaders.h`, and the two
shader sources in `tools/rave/shaders/`. SheepStation's native bridge owns activation
in place of SheepRazor's RAVE preference. The adapter exposes scalar calls and
the texture, client-array and matrix inputs that now use translated copies. Other
raw guest-pointer handlers in the donor, including pointer-based GLU paths, stay
outside the explicit call set.
[Source and attribution](https://github.com/ibraud/SheepRazor/tree/781c3606810c3a98819b356e72b8605e73cb8994)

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

The managed NewWorld launcher forwards the default-off setting from the Mac's
manifest as an explicit launch argument. The general Diagnostics filter omits
the bridge flag. The launch guard requires the tested NewWorld 9.2.2 ROM,
Standard Display and a verified active library with the Apple backup.
[Managed launch builder](../../SheepStation/src-tauri/src/main.rs)
[Diagnostics allowlist](../../SheepStation/src/shared/debug-env.ts)

### App preview and reversible setup

SheepStation exposes **Hosted OpenGL Preview** for an installed Standard
Display Mac. It is per Mac and defaults to Off. The app identifies the
startup partition through ROM discovery and reads its blessed HFS+ System
Folder without mounting the disk. Enabling requires both SheepRazor 0.2.2
forks in Extensions and a separate PowerPC library in `OpenGL Spike Backup`.
Disabling a configured preview requires the restored Apple-library layout.
The same fork preflight runs again at hosted launch.

Build the development setup disc from the MacBinary in the
[SheepRazor 0.2.2 release](https://github.com/ibraud/SheepRazor/releases/tag/v0.2.2).
Use a private Mac OS 9.2.2 disk and set its display to Standard and 32-bit color.

```sh
make -C SheepShaver hosted-opengl-setup-disc \
  SHEEPRAZOR_OPENGL_MACBINARY='/path/to/SheepRazor OpenGL.bin'
```

The build produces `SheepShaver/build/hosted-opengl-setup/Hosted OpenGL Setup.iso`.
Once Finder has finished loading, insert the disc through SheepStation's
optical drive menu and open the Hosted OpenGL folder. Run **Install Hosted OpenGL**, wait for
its result, shut down the Mac, eject the setup disc from SheepStation, and switch
**Hosted OpenGL Preview** to On.
To return to Apple OpenGL, insert the same disc, run **Restore Apple OpenGL**,
shut down, eject the setup disc, and switch the preview Off. The helpers save their logs in the
guest's System Folder. The app checks the forks on disk when saving the setting.

The helper writes and verifies both hosted forks under a private staging
name, renames the file, and flushes before exchanging it with the original
library. An interrupted staging attempt can be run again. A verified
exchange pair can be resumed or reversed. Repeating an already completed
operation flushes and reports the existing result. Unexpected or mixed
forks stop the exchange. This keeps the original library in the backup
while Hosted OpenGL is active. The helper and launcher verify both hosted
forks against the release. They check the Apple copy for a bounded PowerPC
PEF and a nonempty fragment table. Exact Apple fork identity across unrelated
installs is outside this structural check.

A stage-only probe on a private Quake clone recorded `exchange-forks=staged`
and `stage=0` before clean shutdown. Read-only HFS+ inspection confirmed both
active Apple forks against the source disk and both staged SheepRazor forks
against the release. The managed launcher accepted this disk for the Apple
setting and refused to enable the preview until the exchange completed.
The live optical insert mounted the authored disc on that staged Mac. Its
install helper reported `exchange-forks=0` and `install=0`, then the guest
shut down cleanly. The hosted forks became active and both Apple forks
matched the original in the backup.

With the installed library on Standard Display and ATI hardware disabled,
two probe launches around Finder Restart recorded `triangle=pass` and
CFM teardown. The restart retained the emulator PID. The guest then shut
down cleanly. This was the v02.28, guest-VM-on arm.

On a separate clone of that installed disk, the same disc's restore helper
reported `exchange-forks=0` and `restore=0` before clean shutdown. Both active
Apple forks matched the source and both hosted forks remained in the backup.
The managed launcher accepted the installed and restored images for the
corresponding settings and rejected both mismatches. A cold boot of the
restored disk on Standard Display found the Apple software renderer and a
zero hosted entry word, recorded `stock=pass`, and shut down cleanly.
Repeating each helper on a separate clone already in its requested state
recorded `exchange-forks=unchanged`. Read-only checks confirmed all four
fork checksums for each result.
The first restore attempt inserted immediately after the Finder-ready marker
and stalled before opening the helper. The successful run let Finder settle before inserting.
The original Quake disk and archive both passed their recorded SHA-256 checks.

Finder Restart uses the existing bridge lifecycle. SheepStation refuses
saved-session creation, suspend and restore with the preview enabled
because the GPU contexts are process-local. The emulator also refuses those
snapshot operations when started outside the app with the bridge enabled.
Restore Apple OpenGL before switching the Mac to its installer. Bundling and offering the
setup disc directly in the app remain separate release work.

Run the single-buffer pixel regression with `e2e-host-opengl-pixel` and
`E2E_HOST_OPENGL_ARGS='--guest-vm on --front-buffer --probe /path/to/OpenGLFrontProbe.bin'`.
Build `OpenGLFrontProbe_APPL` with the Retro68 guest testbench and the same pinned
MacBinary. The probe checks a front-buffer clear after `glFinish` and a triangle
after `glFlush`, with zero swaps.

On the earlier Rage 128 Pro app checkpoint `359e1763`, the `product-smoke`
gate passed all three stages, including the packaged WebView tour. The managed-launch fixture test accepted the prepared
library, verified the bridge argument and refused the restored stock disk with
the preview still enabled. The separate emulator lane rendered all 1,346 frames
of Quake III `demo001` and shut down cleanly with guest VM on and off. These were
shared-host functional runs. The packaged app tour exercised the UI without
booting a guest. The fixture and archive both passed the recorded SHA-256 checks.

Standard Display uses the same framebuffer bounds and QuickDraw clipping
checks as the earlier Rage 128 Pro trial. The framebuffer is the 32-bit
display aperture at `0x81000000`. With v02.28 and guest VM on, the triangle
probe verified its exposed, clipped and obscured pixels on a private Quake
fixture clone. Finder Restart preserved the emulator PID. A second launch
verified the same pixels and CFM teardown, then the guest shut down cleanly.

On that same v02.28/VM-on configuration, Quake III `demo001` rendered all
1,346 frames with zero rejected window swaps and shut down cleanly. The
boot identified the Standard Display aperture and the launcher disabled the
ATI device, apertures and topology. The prepared fixture still contains its
stock ATI extensions. The timing came from a shared functional run.

With `NS_M18_GUEST_VM_OFF=1` on the same VM-requesting fixture, the Standard
Display boot stalled before Finder. The bridge-off control reproduced the
stall. The QEMU early-boot trajectory comparison lacked the guest reach
measurements needed to identify the first divergent landmark.

A separate v02.28 clone saved VM Off through the guest Memory panel and
shut down cleanly. Cold boot controls on that clone reached Finder with
the bridge on and off. A shared Quake attempt stalled before Finder, then
an exclusive rerun following the guest setting rendered all 1,346 frames
with zero rejected swaps and shut down cleanly. The Memory panel reported
Off before shutdown and the replay log recorded no VM start. The different
boot outcomes leave VM-off reliability open. The installed Quake fixture
and its archive both passed their recorded SHA-256 checks again.

### Standard Display with the ATI software disabled

On a private copy of the prepared Quake disk, a guest File Manager move put
all seven `ATI ` extensions and `OpenGLRendererATI` in Extensions (Disabled).
The before-and-after HFS+ catalogue check matched each file's CNID and both
forks. It also matched both forks of the active SheepRazor library and the
Apple backup. A separate cold boot audited zero active matches and eight
disabled matches. The managed launcher accepted this disk in the fixture test.

With v02.28, guest VM on, and Standard Display with the ATI device disabled,
Quake III `demo001` rendered all 1,346 frames with zero rejected swaps and
reported a clean shutdown. The runner verified the Standard Display aperture
and scene content. This was a shared functional run.

- **CINEBENCH 2003.** OpenGL Hardware Lighting submitted more than 600
  successful swaps to the 32-bit Standard Display framebuffer. The bridge
  rejected fixed-function lighting calls during that run, so the benchmark's
  score cannot establish graphics correctness. The diagnostic guest did not
  complete a clean shutdown.
- **Sacrifice.** The installed application reached its retail CD prompt
  before issuing any window swaps. The referenced retail image was absent
  from the local asset path. The diagnostic guest did not complete a clean
  shutdown from the modal prompt.
- **GLTron 0.70.** The published Mac OS 9 archive passed its SHA-256 check.
  The application initialized and terminated the CFM library, then returned
  to Finder with zero observed window swaps. Running from a private writable
  HFS+ volume reproduced the result seen on read-only optical media.
  [Upstream Mac OS 9 release](https://sourceforge.net/projects/gltron/files/gltron-mac/0.70/gltron-0.70-macos9.sit/download)

For startup diagnostics, use `NS_OPENGL_SPIKE_STARTUP_TRACE=1`. The per-boot
trace records the first 128 calls, including dispatched names, arguments,
results, AGL errors and context state. It records the attribute words the
pixel-format parser reads and separately records the first occurrence of up
to 128 selectors dropped after context creation. On the v02.28, VM-on,
ATI-disabled clone, Quake
filled the trace, completed all 1,346 frames and shut down cleanly. The same
trace on GLTron recorded only library init and termination. A guest CFM
probe resolved the 14 requested GL and AGL exports, including all seven
AGL entry names listed by GLTron's bundled SDL, as transition vectors.

At an 800×600 guest desktop, GLTron reached `aglChoosePixelFormat` and received
`AGL_BAD_ATTRIBUTE` on `AGL_ALL_RENDERERS` (1). The bundled SDL also reproduced
“Couldn't match OpenGL desired format” in a standalone guest probe. The host
now accepts that flag because its one hosted renderer is eligible. The same
SDL probe then created contexts for 800×600 windowed, 640×480 windowed and
640×480 fullscreen requests. This verifies mode setup up to context creation.

With v02.28, VM on and all eight ATI components still disabled, GLTron then
created an 800×600 window and submitted successful hosted swaps. The console
crop showed part of the title logo on a black field. Usable menus, gameplay
and correct rendering remain unverified. At the original 640×480 desktop,
the Apple OpenGL control also returned to Finder before a visible frame.
The 800×600 hosted run continued swapping but produced no clean guest
shutdown receipt. The harness closed its private session.
Quake passed `demo001` again after the fix with all 1,346 frames, zero
rejected swaps and clean guest shutdown on the ATI-disabled VM-on clone.

### GLTron menu rendering

The 800×600 v02.28 VM-on clone with ATI disabled dropped `glGenTextures`,
integer texture parameters and environment calls, matrix stack and transforms,
integer 2D vertices and vector colors. Before the fix it rendered only part
of the title logo. Forwarding the calls
restored the title artwork, bikes and legible Game, Video, Audio and Quit menu
items. Generated texture names are written only after the entire guest output
span has valid writable mappings, and vector colors use translated copies.

Selecting Start Game reached the in-game overlay on that same configuration.
The arena view was black after unpausing. The trace recorded dropped projection and
matrix calls, 3D vertices, indexed draws and light/material inputs. The host
also reported unsupported lighting. These receipts identify missing calls
past the menu without establishing which omissions account for every pixel.
The guest exited GLTron through its menu and shut down cleanly. The hosted
Quake regression passed all 1,346 frames with zero rejected swaps and clean
shutdown on the ATI-disabled VM-on clone.

### GLTron arena on Standard Display

A fresh v02.28 run on the same 800×600 VM-on disk and Standard Display showed
the textured floor and walls, bike geometry, shadows and the paused minimap.
After unpausing it showed a different camera view and the race result. The
game quit through its menu and the guest powered down with 23,192 hosted swaps
and zero rejected swaps. The in-game foreground snapshots timed out, so the
visual evidence is the viewport crops together with the swap and shutdown logs.

The changes admit the observed projection calls, 3D immediate vertices,
floating-point texture vectors, and indexed drawing. Index data and the
modelview matrix query use checked guest-page translation. An indexed draw
with an unreadable position is discarded as a unit to preserve topology.
Models still appear as white silhouettes in the paused crop. Lighting and
material calls remain unimplemented in this checkpoint.

### GLTron fixed-function lighting

GLTron 0.70 uses directional lights for the arena and a positional light
for the bikes. The bridge now captures light positions in eye coordinates
when the guest sets them and uses the inverse-transpose modelview matrix for
normals. Front and back materials are evaluated separately for two-sided
lighting. Polygon winding selects the material after clipping. This scope
covers ambient, diffuse, specular, emission, shininess, color-material tracking
and the default attenuation. Spotlight and custom attenuation controls remain
outside the implemented subset.
[OpenGL 1.1 specification, section 2.13](https://registry.khronos.org/OpenGL/specs/gl/glspec11.pdf)

The 800×600 VM-on Standard Display arm showed a shaded yellow and silver bike,
colored trails, and moving opponents and scenery. The application returned
to the menu and the guest powered down with zero swap rejects. This is a
gameplay witness on the same clone with the ATI software disabled. The
original Quake fixture and the December 18 archive are separate from these
throwaway boots.

The optional `OpenGLTexturedProbe_APPL` guest test now draws a pair of
indexed triangles with opposite winding and normals. Distinct red and green
materials and a nonuniform scale distinguish two-sided shading and the
normal transform from the current blue vertex color. The index stream and
modelview output cross guest page boundaries. The same probe then runs the
existing textured triangle and window clipping checks.
[Guest probe source](../../SheepShaver/tools/guest-testbench/opengl_texture_probe.h)

The lighting probe passed with guest VM on and with VM declined by the hybrid
policy. Both arms read back red `e4e4,0000,0000` and green `0000,e4e4,0000`,
the expected modelview matrix, and zero GL errors. Both retained the red
textured triangle, green clip region, blue background and magenta covering
window, closed CFM and powered down cleanly. The hosted Quake III demo passed
all 1,346 frames with a scene capture, zero rejected swaps and clean shutdown
with guest VM on. This shared run served as a functional regression.

CINEBENCH 2003 reached an OpenGL Hardware Lighting score and shut down
cleanly. The in-progress crop still showed a blank render area. Its trace
recorded dropped array draws, front-face winding, line width and stipple calls.
The score alone is insufficient to validate CINEBENCH rendering.

### VM-off gameplay and CINEBENCH follow-up

With guest VM declined, a repeat GLTron run showed the shaded foreground bike
in both the paused arena and an active race. The scripted quit selected the
wrong menu entry and the shutdown wait expired. Navigating to Quit and
dismissing the credits manually returned to Finder, after which the guest
acknowledged power-off and the slot exited zero. The run logged 29,851 swaps
and zero rejects. This verifies observed gameplay and assisted shutdown on
that arm. It does not certify the scripted quit sequence.

On a fresh VM-on Standard Display boot, the guest pixel probe then passed
the sequential-array draw starting at vertex 3. Reversing the front winding
and changing the back material produced `0000,0000,e4e4` in the same sample
that was green after the indexed draw. The textured triangle, clipping and
cover checks still passed, and the guest powered down cleanly.

The final shared Quake control passed all 1,346 frames of `demo001` with
guest VM on, ten scene-content tiles, zero rejected swaps and clean shutdown.
The original installed fixture and its December 18 archive both matched their
recorded checksums. Private captures, probe journals and the Quake result are
under `gl-spike.q4PrHt/no-ati.G46MYh/strict` in the Quake workload directory.

CINEBENCH still showed a blank render area after admitting the observed
`glDrawArrays`, winding and line-width calls. It submitted 292 swaps with
zero rejects, reached its score screen and powered down cleanly. The startup
trace records `aglSetInteger(AGL_BUFFER_RECT, ...)` returning a bad-property
error, an unhandled `aglEnable` for the same property, and a 1000×650 viewport
on a 787×551 target. The missing buffer-rectangle contract is the next
drawable-specific question. A controlled probe should distinguish the
window structure and content origins and verify where a clipped swap writes
pixels.
[Apple AGL reference](https://leopard-adc.pepas.com/documentation/GraphicsImaging/Reference/AGL_OpenGL/index.html)

### AGL buffer rectangle and clipped readback

The bridge now accepts `AGL_BUFFER_RECT` set, enable, disable and update
calls for the windowed route. It reads all four words through guest memory,
converts from the lower-left of the window structure into QuickDraw port
coordinates, and limits framebuffer writes to the drawable, PixMap, visible
region and QuickDraw clip. Supported drawable dimensions are 1–1024 pixels
per axis. Replacing a target allocates the new surface before releasing the
old one.
[Apple AGL reference](https://leopard-adc.pepas.com/documentation/GraphicsImaging/Reference/AGL_OpenGL/index.html)

On v02.28 with guest VM on and ATI disabled, the guest pixel witness set a
64×64 buffer with arguments spanning two pages. It verified a red interior,
green pixels above, left and beyond the QuickDraw clip, and a magenta
covering window. Disabling the subrectangle restored writes outside it.
The existing indexed, sequential and textured probes passed on that boot
and the guest powered down cleanly. The hosted Quake III replay passed all
1,346 frames with zero rejected swaps and clean shutdown on the same build.

The buffer-rectangle and clipping checks also passed on the same prepared
disk with guest VM declined by the hybrid policy. The guest closed the CFM
connection and acknowledged power-off in both arms.

CINEBENCH's rectangle `(2, -160, 1000, 650)` was accepted. The trace recorded
a nonempty destination clip and successful 1000×650 readbacks. Some early
readbacks contained a small number of colored pixels. The sampled benchmark
frames were uniform gray in host GPU memory, before the copy to QuickDraw.
The guest also issued GLU table calls tagged with `0x1000` for `glFrustum`,
`glMultMatrixd` and `glTranslated`. This traced omission is earlier than the
rendered pixels.
[SheepRazor v0.2.2 guest dispatch generator](https://github.com/ibraud/SheepRazor/blob/v0.2.2/tools/gl/mkgllib.py)

### Apple GLU context table

The OpenGL bridge now recognizes the `0x1000` tag used by the
SheepRazor `glc_cc` record. It drops the leading context word before
decoding PowerPC register and stack arguments. The ordinary OpenGL
allowlist still controls which table calls reach the renderer.

The guest witness called the embedded library's table TVectors with
`glFrustum`, `glTranslated` and `glMultMatrixd`. It read back the expected
combined modelview matrix. The textured triangle starts with a table
`glTexImage2D` upload, with both trailing arguments now on the guest stack.
The subsequent direct update showed the expected red texture. It then
passed the existing window, cover and buffer-rectangle checks and shut
down cleanly with guest VM on and ATI disabled.

The shared hosted Quake III replay passed all 1,346 frames with guest VM on,
zero rejected swaps, and clean shutdown on the GLU table build.

CINEBENCH reached all three transform handlers through the table. The
captured render area still lacked visible scene geometry. The startup
trace also showed a refused `GL_MAX_LIGHTS` query during scene setup.
[SheepRazor v0.2.2 host dispatch](https://github.com/ibraud/SheepRazor/blob/v0.2.2/SheepRazor/src/opengl/opengl.cpp)

### CINEBENCH light capability control

The guest returned eight lights for `GL_MAX_LIGHTS`, matching the host
lighting state. The startup trace records the first request for each
integer property so repeated queries do not flood the normal log. The
VM-on guest witness verified the value, the GLU matrices, the textured
triangle and the clipped AGL buffer. The GLU matrix and drawable checks
also passed with guest VM declined, and both guests powered down.

CINEBENCH successfully retrieved the light count. The following trace
exposed a scalar `glLightf` request and still showed gray in the sampled
GPU readbacks and the cropped render area. This adds evidence that the
missing light-count query alone did not account for the blank scene.
The remaining scene investigation needs to follow the first model
triangle through submission, projection and rasterization.
The final hosted Quake III replay on Standard Display passed all 1,346 frames
with six scene-content tiles, zero rejected swaps, and clean shutdown. The
CINEBENCH control reached its score screen and also shut down cleanly.

Private captures and journals are in the Quake workload's
`gl-spike.q4PrHt/no-ati.G46MYh/strict` directory.

### Shared renderer regression and projection round-trip

The CINEBENCH trace showed the app reading `GL_PROJECTION_MATRIX` and
passing the same output buffer to `glLoadMatrixf` three times. The bridge
previously accepted only the modelview query. At the fourth swap, the app
issued 902 polygon draws, and the renderer emitted zero triangles from
them. The GPU readback was uniform gray. Exposing the projection and
texture queries through the existing checked matrix write repaired the
projection round-trip. At the corresponding swap, the same 902 polygon
draws emitted 52,566 triangles, and the rendered crop showed a textured
room with shaded moving models. CINEBENCH reached the score screen and
shut down cleanly on Standard Display with guest VM on and ATI disabled.

The opt-in startup trace now samples draw, rejection, clear and emitted
triangle counts at the first four swaps and powers of two through swap
1,024. It records depth and color state for the first emitted polygon.
A rejected client array, an empty draw batch and a blank readback have
distinct receipts. The trace is off by default.

Use the same VM fixture and fresh emulator build for the shared guest
probe and application regressions. The shared probe runs the embedded
SheepRazor OpenGL library through matrix read, save and restore in all
three matrix modes, then checks indexed and sequential lighting,
cross-page inputs, textured pixels, the QuickDraw covering window and
the AGL buffer rectangle. Both VM policies passed with six swaps, zero
rejects, clean shutdown and a clean guest error receipt.

```sh
make -C SheepShaver e2e-host-opengl-pixel \
  SYSTEM=/path/to/private-hosted-quake.dsk \
  E2E_HOST_OPENGL_ARGS='--probe /path/to/OpenGLTexturedProbe.bin --guest-vm on'
```

Repeat with `--guest-vm off`. The lane copies the prepared system, builds
its own TestOut exchange disk and prints an artifact directory containing
the guest journal, boot log and passing JSON result. The Make entry point
also passed on a new VM-on boot. Benchmarks use the
same pixel witness and separate application evidence. Quake's exclusive
benchmark lane supplies timing, while shared functional runs establish
scene output, swaps and teardown.
[Guest pixel lane](../../SheepShaver/e2e/run_host_opengl_pixel.py)

### Title coverage on the shared renderer

The projection build used the same prepared Mac OS 9.2.2 disk and Standard
Display throughout. The ATI device was disabled and the guest ATI software
was in Extensions (Disabled). The application runs used fresh clones.

- **CINEBENCH 2003.** OpenGL Hardware Lighting showed models and changing camera
  views with VM on and off. Both completed the benchmark and powered down
  with 395 swaps and zero rejects. The first VM-off attempt exited before
  Finder. The retry with identical settings booted and completed.
- **Quake III Arena demo.** The hosted `demo001` runner passed all 1,346 frames
  with VM on and off. Both checks saw scene content, zero rejected swaps and
  clean guest shutdown.
- **GLTron 0.70.** The shaded bikes and moving trails were visible with VM on
  and off. The VM-on run needed VNC-assisted menu input and reached power-off
  after the wait window. The VM-off run used held key presses to navigate the
  menu and credits, returned to Finder, and powered down. The completed runs
  recorded 15,597 and 7,087 swaps respectively, with zero rejects.

CINEBENCH still requests scalar spotlight parameters and polygon and line
stipple. The scene witness covers visible geometry and shading. Comparison
against the original renderer and matched performance measurements are
still open. Private captures and results for this pass use the `Projection`
and `projection-` names under the existing Quake workload directory.

### Known `glReadPixels` limitation

`F_glReadPixels` is intentionally omitted from
[`opengl_spike.cpp`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)'s
dispatch allowlist while its guest memory ABI remains unported (although
`gl_context.cpp` contains the upstream `read_pixels` body and
`gl_functions.inc` lists selector 274). As a result, RGBA and BGRA
`glReadPixels` calls on Hosted OpenGL Preview leave the caller's destination
buffer unchanged. The compatibility suite records this single unsupported
operation as six accepted pilot differences (`center_rgba`, `changed_bytes`,
and `pixels_sha256` for both `readpixels_rgba` and `readpixels_bgra`) in
[`catalogue.json`](../../SheepShaver/tools/api-compat/catalogue.json).

- **Affected applications:** None confirmed beyond the `ApiCompatGLProbe`
  compatibility pilot yet. Quake III Arena `demo001`, GLTron 0.70, and
  CINEBENCH 2003 OpenGL HW-L complete without relying on `glReadPixels`
  destination writes.
- **Next step:** Record confirmed affected applications before proposing a
  guest-ABI implementation; `catalogue.json`'s `review_trigger` fires
  `STALE_EXCEPTION` automatically once `F_glReadPixels` is ported and
  admitted.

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

The graphics correctness risks still center on resize, display mode changes
and concurrent QuickDraw updates. The current replay data place the larger
VM-on performance investigation in guest CPU execution. Run the existing
RAVE/OpenGL pixel witness on the ATI route and reuse its OpenGL cases on the new route
with the route-specific assertions adjusted. Benchmark Quake windowed and fullscreen with
matched networking, color depth, resolution, RAM and sound. Broader title coverage and a
clean-room rewrite have separate scope.
[Existing pixel witness](../../SheepShaver/e2e/run_ati_pixel_witness.py)
[Quake workload](../../SheepShaver/e2e/run_quake3_demo.py)
