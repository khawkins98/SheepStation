# SheepStation Native Services Architecture: Contracts and Anchor Specs

> **Status:** Active design and contract specification (Issue #205 Section 9)
> **Created:** 2026-12-26
> **Companion overview:** [`docs/ARCHITECTURE.md#sheepstation-native-services`](../ARCHITECTURE.md#sheepstation-native-services) and [`docs/GLOSSARY.md`](../GLOSSARY.md)
> **Scope rule:** Docs-only contract specification grounded in verified `origin/main` source paths (`b769df5ed`). This document introduces **no mandatory common dispatcher** and **no shared runtime abstraction**; shared runtime helpers are deferred until at least two distinct services prove identical boundary mechanics on live workloads.

**SheepStation Native Services** are selective, host-native implementations of classic Mac OS
operations that preserve guest-visible application behavior while taking advantage of modern
hardware and operating system capabilities. Mac OS 9 stays in charge of application state,
window/port ownership, and guest fallback. Every accelerated service must carry a disable switch,
compare against the guest implementation (and original PowerPC Mac OS 9.2.2 hardware where
available; labeled `UNMEASURED` until recorded), and justify expansion with a measured workload
benefit.

**Provenance, credits, and terminology boundary:**

- **Bridge-boundary and compatibility-comparison references:** Jackson Dam's
  [32Silicon](https://github.com/JacksonDam/32Silicon) (MIT root licence) informed the bridge
  boundary analysis and recorded-reference compatibility method; see the acknowledgement in
  [`CREDITS.md`](../../CREDITS.md) (lines 539-558: `Jackson Dam, 32Silicon`).
- **Hosted OpenGL implementation credit:** The Hosted OpenGL Preview renderer, shaders, and
  guest CFM library derive from **Isaac Braud's [SheepRazor](https://github.com/ibraud/SheepRazor)**
  `v0.2.2` (`781c3606810c3a98819b356e72b8605e73cb8994`, `GPL-2.0-or-later`), adapted for VM-on
  guest memory translation and hardened compiled vertex arrays (`#248`) by SheepStation (see
  [`CREDITS.md`](../../CREDITS.md) lines 47-57).
- **Motion-draining research leads:** The mouse motion-draining leads from
  `alollini/ShapeShiftShaver`
  ([`230fbe6871`](https://github.com/alollini/ShapeShiftShaver/commit/230fbe6871e2d0f4733c943828999fff6818dad2))
  and `asvitkine/macemu`
  ([`4f23f94e8f`](https://github.com/asvitkine/macemu/commit/4f23f94e8fd768742971e3ac2f6f19a049c05f8e))
  remain **research leads** unless explicitly adopted; they are distinct from the 16-bit relative
  USB HID report-width change shipped in `#272`.
- **Classic API acceleration vs. new opt-in Host Services (`#278`):** This document specifies
  acceleration and host delegation of **existing Classic Mac OS APIs** (QuickDraw 2D `NQDMisc(6)`,
  opt-in Hosted OpenGL `OpenGLLibrary`, Clipboard, ExtFS). It is distinct from the **new opt-in
  Host Services platform** proposed in
  [#278](https://github.com/khawkins98/SheepStation/issues/278) (a shared `0xfe67` registry,
  Lane A Hybrid 1.0 sandboxed `.wasm` compute, and Lane B host-trusted native services starting
  with `SHEEP-WEBVIEW v1.0` / `SheepWeb`).

---

## 1. Inventory of existing host-delegated paths (`origin/main`)

The table below inventories the concrete host-delegated paths that exist in the tree today. Each
entry cites verified `file:line` locations rather than a hypothetical unified dispatcher.

| Mechanism / service | Entry point (guest -> host) | Host implementation and guard files | Status / notes |
|---|---|---|---|
| **EmulOp table (`0x71xx` / F-line)** | `M68K_EMUL_BREAK + selector` ([`emul_op.h:56-108`](../../SheepShaver/src/include/emul_op.h)) -> `EmulOp(r, pc, selector)` ([`emul_op.cpp:3186`](../../SheepShaver/src/emul_op.cpp)) | Bogus-selector fail-stop logs guest `pc=%08x` ([`emul_op.cpp:4550`](../../SheepShaver/src/emul_op.cpp)); host-presence signature `'SHST'`/`'Baah'` at `XLM_SHEEPSTATION_SIG` (`0x2860`) and `XLM_SHEEPSTATION_SIG2` (`0x2864`) ([`xlowmem.h:53-54`](../../SheepShaver/src/include/xlowmem.h), published via `vm_guest_buffer_host_access_ex` in [`emul_op.cpp:1245-1305`](../../SheepShaver/src/emul_op.cpp)). | **Implemented.** Core 68k-side boundary for patched traps and guest tools. |
| **Patched A-traps (Clipboard, DebugStr, Idle)** | ROM A-trap table patches for `ZeroScrap` (`0xa9fc`), `PutScrap` (`0xa9fe`), `GetScrap` (`0xa9fd`) ([`rom_patches.cpp:5987-6025`](../../SheepShaver/src/rom_patches.cpp)); `OP_DEBUG_STR` (`0xfe67`, [`emul_op.cpp:3643`](../../SheepShaver/src/emul_op.cpp)); `OP_IDLE_TIME` ([`emul_op.cpp:4476-4495`](../../SheepShaver/src/emul_op.cpp)); `M68K_GUEST_HIBERNATE_OPCODE` (`0xfe7f`, [`sheepshaver_glue.cpp:95,2938`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). | `OP_PUT_SCRAP` validates 68k stack args (`A7+4..15`) and stages multi-page buffers page-by-page under Coherent VM-on ([`emul_op.cpp:3507-3552`](../../SheepShaver/src/emul_op.cpp)). `OP_GET_SCRAP` is strictly host-only, driven by a guest ROM replay stub ([`emul_op.cpp:3554-3642`](../../SheepShaver/src/emul_op.cpp)). | **Implemented.** `0xfe67` and `0xfe7f` require `'SHST'`/`'Baah'` guard before execution. |
| **Clipboard backend (macOS)** | `OP_ZERO_SCRAP` / `OP_PUT_SCRAP` / `OP_GET_SCRAP` ([`emul_op.cpp:3498-3642`](../../SheepShaver/src/emul_op.cpp)) | [`clip_macosx64.mm:62-71,905-907,1044-1084,1201-1231`](../../SheepShaver/src/MacOSX/clip_macosx64.mm) and [`clip_import_queue.h:2-135`](../../SheepShaver/src/MacOSX/clip_import_queue.h). Host pasteboard items are staged into `clip_import::Queue`; guest ROM stub allocates and calls `PutScrap` at depth 1 with an exact-item echo guard (`consume_put`) and stale-replay owner check (`CurrentA5`, `A7`, `Ticks`). | **Implemented.** Eliminated `#3741` nested `Execute68k` interrupt-deferral freeze. |
| **Shared Folders (`ExtFS`)** | `OP_EXTFS_COMM` / `OP_EXTFS_HFS` ([`emul_op.cpp:4434-4475`](../../SheepShaver/src/emul_op.cpp)) | `ExtFSComm()` / `ExtFSHFS()` ([`extfs.cpp:79-116,2698-2745`](../../SheepShaver/src/extfs.cpp)) and [`extfs_macosx.cpp`](../../SheepShaver/src/MacOSX/extfs_macosx.cpp). Uses resolve-or-refuse guest pointer checks so stale or unmapped guest param blocks cannot SIGSEGV host memory. | **Implemented.** Opt-in per folder; normal ATA/HFS+ disks stay in machine emulation. |
| **NativeOps and Mixed-Mode thunks** | PowerPC `NativeOpcode(selector)` stubs + `SheepRoutineDescriptor` (`0xAAFE` Mixed Mode trap, [`thunks.cpp:358-462`](../../SheepShaver/src/thunks.cpp)) -> `sheepshaver_cpu::execute_native_op()` ([`sheepshaver_glue.cpp:16229-16415`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). | Wraps every call in `ScopedHostFpRoundingGuard` and `NksNativeOpScope` (entering `ns_fl_hle_scope` and `ns_xlate_hle_scope`, [`sheepshaver_glue.cpp:16194-16195,16231-16232`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). Bogus selector logs `pc=%08x` ([`sheepshaver_glue.cpp:16681`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). | **Implemented.** Shared entry mechanism for NDRV I/O, NQD hooks, and Hosted OpenGL, without a monolithic service framework. |
| **Hosted OpenGL Preview (`NS_OPENGL_SPIKE=1`)** | SheepRazor v0.2.2 CFM `OpenGLLibrary` -> low-memory entry `XLM_OPENGL_SPIKE` (`0x28e0`, [`xlowmem.h:66`](../../SheepShaver/src/include/xlowmem.h), published in [`emul_op.cpp:1280-1289`](../../SheepShaver/src/emul_op.cpp)) -> `NATIVE_OPENGL_SPIKE` ([`sheepshaver_glue.cpp:16290-16303`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). | [`opengl_spike.cpp:25-1087`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp), [`guest_buffers.h:15-68`](../../SheepShaver/src/opengl_spike/guest_buffers.h), [`quickdraw_target.cpp:51-160`](../../SheepShaver/src/opengl_spike/quickdraw_target.cpp), [`gl_context.cpp:557-712,2220-2252,2465-2526`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp), [`rave_gpu.cpp`](../../SheepShaver/src/opengl_spike/rave/rave_gpu.cpp). | **Implemented (opt-in preview).** Explicit selector allowlist; SDL3 GPU/Metal backend with synchronous readback. |
| **QuickDraw 2D acceleration (`SheepStation Display`)** | `NQDMisc(6)` resident `SheepMem` TVectors (`NATIVE_NQD_BITBLT_HOOK`, `NATIVE_NQD_FILLRECT_HOOK`, `NATIVE_NQD_BITBLT`, `NATIVE_NQD_FILLRECT`, [`gfxaccel.cpp:310-465`](../../SheepShaver/src/gfxaccel.cpp), [`sheepshaver_glue.cpp:16365-16405`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). | [`gfxaccel.cpp:48,570-812,1010-1215,1219-1607`](../../SheepShaver/src/gfxaccel.cpp), [`nqd_geometry.h:17-282`](../../SheepShaver/src/include/nqd_geometry.h), [`gen_video_ndrv.py`](../../SheepShaver/tools/core/gen_video_ndrv.py). Bounded 16-bit and 32-bit `FillRect` and `srcCopy` `BitBlt` (`>= 64` px) with Stage-2 pure-guest PPC fallback. | **Implemented.** Enabled on `SheepStation Display`; vetoed on `Standard Display`. |

**Prospective services (proposed design only, not implemented):** Sound Manager mixing/conversion,
selected QuickTime codecs, and Game Sprockets (InputSprocket / DrawSprocket / SoundSprocket)
integration. None of these has host code today; each requires a separate proposal, measured
workload cost or compatibility report, reference comparison against the guest implementation (and
original hardware where available), and a disable switch.

**Why there is no mandatory common dispatcher today:** `EmulOp` serves 68k register-and-stack
A-traps, `NATIVE_OPENGL_SPIKE` decodes PPC CFM `r3..r10`/`f1..f13`/stack signatures plus the
`0x1000` Apple GLU table tag, and `NATIVE_NQD_*` uses a two-stage resident `SheepMem` trampoline
with a pure-guest `MSR[DR]=1` fallback loop. Forcing those three distinct guest ABIs through one
abstract dispatcher would add indirection without reducing bugs. Shared helper code (for example,
a reusable page-range prevalidator or big-endian reader) should be extracted only when at least
two services need the exact same boundary behavior.

---

## 2. Six-axis boundary contract rules

Every implemented and future Native Service must specify and test its behavior across all six axes
below.

### Axis 1: Big-endian layouts and alignment

- **Explicit big-endian decode/encode:** Classic Mac OS runs big-endian PowerPC and 68k code while
  Apple Silicon runs little-endian ARM64. Native services must never cast a guest pointer to a
  host struct pointer. Decode every integer, coordinate, fixed-point field, and IEEE-754 float
  through explicit byte-swapping helpers (`opengl_spike::ReadWord` in
  [`guest_buffers.h:32-40`](../../SheepShaver/src/opengl_spike/guest_buffers.h), `read_be16s` /
  `read_be32` in [`gfxaccel.cpp:1018-1190`](../../SheepShaver/src/gfxaccel.cpp), `be16` / `be32` in
  [`quickdraw_target.cpp:21-29`](../../SheepShaver/src/opengl_spike/quickdraw_target.cpp) and
  [`gl_context.cpp:2240`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)).
- **Alignment checks before translation:** Where the guest ABI requires alignment, reject
  misaligned addresses before touching guest translation (`(ea & 3) != 0` in
  [`guest_buffers.h:35`](../../SheepShaver/src/opengl_spike/guest_buffers.h); `(p & 1) != 0` for
  QuickDraw param blocks in [`gfxaccel.cpp:1104`](../../SheepShaver/src/gfxaccel.cpp); `(base & 3)`
  and `(pitch & 3)` for Hosted GL offscreen targets in
  [`opengl_spike.cpp:282`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)). Note that
  QuickDraw offscreen `PixMap` row strides may be 2-byte aligned (even non-multiples of 4, such as
  `134` or `310` bytes/row tested in `qd_accel_probe.c`), so QuickDraw 2D row plans and byte-safe
  loops must handle 2-byte-aligned strides cleanly without assuming 4-byte row alignment.
- **32-bit wrap and signed coordinate overflow checks:** Compute end addresses in 64-bit arithmetic
  and reject any 32-bit wrap before translation (`uint64_t(ea) + size > (uint64_t(1) << 32)` in
  [`guest_buffers.h:17,48`](../../SheepShaver/src/opengl_spike/guest_buffers.h); signed 16-bit
  coordinate bounds and per-row pitch checks `row_offset >= -stride && row_end <= stride` in
  [`nqd_geometry.h:67-97`](../../SheepShaver/src/include/nqd_geometry.h)). Verified offline by
  `contract_abi_alignment_and_overflow` in
  [`readback_abi_contract_test.cpp:855-882`](../../SheepShaver/src/opengl_spike/readback_abi_contract_test.cpp)
  and [`test_nqd_geometry.cpp`](../../SheepShaver/src/machine/tests/test_nqd_geometry.cpp).

### Axis 2: 68k / PowerPC calling conventions and Mixed Mode

- **68k A-trap / EmulOp ABI:** Arguments arrive in `M68kRegisters` (`D0-D7`, `A0-A7`) and on the
  68k stack (`A7+4..`), as in `OP_PUT_SCRAP`
  ([`emul_op.cpp:3508-3513`](../../SheepShaver/src/emul_op.cpp)). Validate the stack frame bytes
  through guest translation before reading them (`hle_guest_fields_ok` at
  [`emul_op.cpp:3508`](../../SheepShaver/src/emul_op.cpp)).
- **PowerPC CFM ABI:** Arguments arrive in `r3..r10` (up to 8 integer words), `f1..f13` (up to 13
  FP args, consuming 1 word for `float` and 2 words for `double` in the parameter image), and
  overflow slots on the guest stack starting at `r1 + 24 + 4 * word` past the 24-byte PowerPC
  linkage area (`decode_arguments()` in
  [`opengl_spike.cpp:578-604`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp), captured from
  the CPU in [`sheepshaver_glue.cpp:16295-16301`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)).
  Special guest conventions must be documented and isolated: for example, Apple GLU's `glc_cc`
  table tags calls with `kGluTableCall = 0x1000` and prepends a context pointer in `r3`, shifting
  register words to 7 and advancing `sp` by 4
  ([`opengl_spike.cpp:1049-1064`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)).
- **Mixed Mode Manager, TVectors, and `RoutineDescriptor`s:** Retain Mac OS 9's Mixed Mode
  Manager. A PowerPC callable is an 8-byte big-endian transition vector `{code_addr, toc}`. A
  Mixed Mode `RoutineDescriptor` carries `goMixedModeTrap = 0xAAFE`, `version = 7`, `ISA = 1`
  (`kPowerPCISA`), `routineFlags = 4`, a `ProcInfoType` word, and `procDescriptor = tvect`
  ([`thunks.cpp:395-404`](../../SheepShaver/src/thunks.cpp); verified in
  [`sheepshaver_glue_tests.cpp:4345-4368`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue_tests.cpp)).
  Host-to-guest PPC calls (`execute_macos_code`,
  [`sheepshaver_glue.cpp:7851-7903`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)) must
  load the callee's own `r2` from `tvect + 4` and restore the caller's `r2` on return (never
  assuming `toc == 0`).

### Axis 3: Guest VM and page access order

- **No flat host-linear assumptions under Coherent Memory:** With `NS_M18_XLATE=1`
  ([`guest_xlate.h`](../../SheepShaver/src/include/guest_xlate.h)), adjacent guest logical 4 KiB
  pages can map to discontiguous host physical frames or be paged out. Every multi-byte guest RAM
  read or write must walk 4 KiB page boundaries under the trapping PPC `MSR` (`ns_guest_msr_ppc()`
  in [`sheepshaver_glue.cpp:10861`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)):
  - Hosted OpenGL: `opengl_spike::ReadRam` / `WriteRam` via `guest_xlate_data`
    ([`guest_buffers.h:15-68`](../../SheepShaver/src/opengl_spike/guest_buffers.h)).
  - QuickDraw 2D: `nqd_read_guest_ram`, `nqd_write_guest_ram_u32`, and `nqd_prevalidate_ram_plan`
    ([`gfxaccel.cpp:570-613,785-811`](../../SheepShaver/src/gfxaccel.cpp)).
  - EmulOp clipboard / ExtFS: `vm_guest_buffer_host_access_ex` page loop
    ([`emul_op.cpp:3522-3550`](../../SheepShaver/src/emul_op.cpp)).
- **Page access order and early-stop parity:** Because `guest_xlate_data` updates PowerPC PTE `R`
  (and `C` on write) bits on fill ([`guest_xlate.h:90-97`](../../SheepShaver/src/include/guest_xlate.h)),
  speculatively copying a whole multi-page structure before validating earlier fields can touch a
  second page that the guest or reference implementation would never touch. Validate element-by-element
  when an early invalid value stops the call (as `float_vector_call` does in
  [`opengl_spike.cpp:607-625`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp), proven with
  zero second-page touches on early NaN/Inf in
  `contract_abi_early_nonfinite_stop_page_touch_parity`,
  [`readback_abi_contract_test.cpp:964-1019`](../../SheepShaver/src/opengl_spike/readback_abi_contract_test.cpp);
  see also [`32SILICON-STUDY.md`](32SILICON-STUDY.md#3-preserve-guest-memory-behavior-while-reducing-bridge-calls)).
- **All-or-nothing destination resolution:** For multi-page guest outputs, resolve and verify
  write permission on **every** page before storing the first byte (as `WriteRam` does via its
  chunk list in [`guest_buffers.h:46-68`](../../SheepShaver/src/opengl_spike/guest_buffers.h), plus
  the `kWriteFloor = 0x3000` low-memory protection floor).

### Axis 4: Relocatable `Handle`s vs. opaque host object IDs and invalidation

- **Relocatable guest `Handle`s are never cached across calls:** Classic Mac OS Memory Manager
  `Handle`s (`PixMapHandle`, `RgnHandle` for `visRgn`, `clipRgn`, `strucRgn`, `contRgn`) are
  double-indirected pointers that can relocate whenever unlocked memory compacts. Services must
  re-read the master pointer and validate the target block on every invocation (`read_handle`,
  `read_region`, `ReadWindowTarget` in
  [`quickdraw_target.cpp:51-118`](../../SheepShaver/src/opengl_spike/quickdraw_target.cpp)).
- **Opaque host object IDs isolate host pointers:** Never expose raw 64-bit host C++ pointers to
  32-bit guest code. Issue small integer IDs or per-connection table keys (`kFormat = 1`,
  `kContext = 2`, `kRenderer = 3` and `processes[call.toc]` in
  [`opengl_spike.cpp:25-33,105-124`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp); OpenGL
  texture IDs in [`gl_context.cpp:2465-2510`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp))
  and validate ID ownership on every entry.
- **Explicit invalidation across mode switches, driver unload, restart, and snapshots:**
  - Display mode changes bump `VideoDisplayModeGeneration()`
    ([`gfxaccel.cpp:1469,1572`](../../SheepShaver/src/gfxaccel.cpp); `note_mode_invalidation` in
    [`opengl_spike.cpp:396`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)).
  - Driver close/finalize/supersede disarms resident hooks (`NQDOnNativeDriverIO` in
    [`gfxaccel.cpp:1293`](../../SheepShaver/src/gfxaccel.cpp)); resident `SheepMem` stubs fast-return
    in pure PPC without dereferencing unloaded PEF memory
    ([`gfxaccel.cpp:361-368,390-397`](../../SheepShaver/src/gfxaccel.cpp)).
  - Same-PID Restart resets host-owned service state (`NQDResetForRestart` in
    [`gfxaccel.cpp:1225`](../../SheepShaver/src/gfxaccel.cpp), `OpenGLSpikeReset` in
    [`opengl_spike.cpp:1067`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp),
    `EmulOpResetGuestServices` in [`emul_op.cpp:477`](../../SheepShaver/src/emul_op.cpp)).
  - Whole-machine snapshots and suspend must either serialize service state cleanly or refuse the
    snapshot when process-local GPU objects are active
    ([`SHEEPRAZOR-OPENGL-SPIKE.md`](SHEEPRAZOR-OPENGL-SPIKE.md)).

### Axis 5: Callbacks, reentrancy, and restored execution state

- **CPU-thread synchronous execution only:** `Execute68k()`
  ([`sheepshaver_glue.cpp:7660`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)) and
  `execute_macos_code()`
  ([`sheepshaver_glue.cpp:7851`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)) may run only
  synchronously on the CPU thread from inside an EmulOp or NativeOp handler. Background I/O or UI
  threads must never invoke guest callbacks directly.
- **Nested-call interrupt-deferral hazard and reentrancy guards:** Inside a nested `Execute68k`
  (execute depth 2), DEC and external interrupts stay deferred (`clip_import_queue.h:4-11`,
  [`NESTED-EMULOP-AUDIT.md`](NESTED-EMULOP-AUDIT.md)). Any Toolbox routine that waits on timers,
  interrupts, or paged-out disk I/O can wedge if called nested from host C++. Prefer host-side
  staging with depth-1 guest replay (as in `clip_import::Queue` and `OP_GET_SCRAP`,
  [`emul_op.cpp:3554-3563`](../../SheepShaver/src/emul_op.cpp)) and guard re-entry explicitly
  (`StageVerdict::nested` / `StageVerdict::stale` in
  [`clip_macosx64.mm:1059-1084`](../../SheepShaver/src/MacOSX/clip_macosx64.mm); exact-item echo
  guard `consume_put` in
  [`clip_macosx64.mm:1209-1231`](../../SheepShaver/src/MacOSX/clip_macosx64.mm)).
- **Complete caller state restoration:** Every host boundary and callback must preserve:
  - Caller PowerPC `r1` (SP), `r2` (TOC), non-volatile GPRs, argument GPRs across nested calls,
    `pc`, `lr`, and `ctr` (`execute_macos_code`,
    [`sheepshaver_glue.cpp:7859-7897`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)).
  - Host/guest floating-point rounding mode (`ScopedHostFpRoundingGuard`,
    [`sheepshaver_glue.cpp:16231`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)).
  - HLE translation scope (`ns_xlate_hle_scope_enter`/`leave` and `suspend`/`resume` across nested
    `execute()`, [`guest_xlate.h:444-449`](../../SheepShaver/src/include/guest_xlate.h),
    [`sheepshaver_glue.cpp:16194-16195`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)).

### Axis 6: Error handling, pre-write validation, safe fallback, and post-side-effect recovery

- **Decline before any visible write:** Validate mode, geometry, alignment, bounds, and every
  required guest page **before** writing guest RAM, mutating a guest parameter block (such as
  `p + acclDrawProc`), or committing host state. That guarantees guest fallback executes cleanly
  with zero duplicated or partially applied effects:
  - `NQD_bitblt_hook_ctx` validates geometry, surface class, and all RAM pages before writing
    `p + acclDrawProc` ([`gfxaccel.cpp:1509-1535`](../../SheepShaver/src/gfxaccel.cpp)).
  - `opengl_spike::WriteRam` resolves every destination page before copying any bytes
    ([`guest_buffers.h:46-68`](../../SheepShaver/src/opengl_spike/guest_buffers.h)).
  - `tex_image` stages replacement GPU storage in `Texture next` and commits `t = next` only after
    `rave_gpu::TextureUpdateRect` succeeds
    ([`gl_context.cpp:671-711`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)).
- **Mandatory unsupported-case tests:** Every service must carry negative controls proving that an
  unsupported or forced-fallback call leaves zero partial writes and matches guest execution
  bit-for-bit (`NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=hook` / `=draw` in
  [`gfxaccel.cpp:161-178`](../../SheepShaver/src/gfxaccel.cpp); misaligned, overflowing, and
  refused-page cases in
  [`readback_abi_contract_test.cpp:855-961`](../../SheepShaver/src/opengl_spike/readback_abi_contract_test.cpp)).
- **Recovery after a side effect or commitment:** When a failure occurs *after* an irreversible
  step (a hook slot written, a GPU command submitted, or a multi-step replay started), the service
  must define deterministic recovery rather than dropping work silently or leaking resources:
  1. *QuickDraw Stage-2 draw recovery:* Once Stage 1 has installed `acclDrawProc`, QuickDraw will
     not re-run its own draw routine. If mode generation changes, the driver disarms, a RAM page
     declines, or `FALLBACK=draw` triggers inside `NQD_bitblt_ctx` / `NQD_fillrect_ctx`
     ([`gfxaccel.cpp:1441-1485,1542-1595`](../../SheepShaver/src/gfxaccel.cpp)), the host loads the
     validated guest EA row plan into volatile `r4..r9` and sets `r12 = 1`, handing control to the
     resident `SheepMem` pure-guest PowerPC (`MSR[DR]=1`) loop
     ([`gfxaccel.cpp:411-465`](../../SheepShaver/src/gfxaccel.cpp)) so every pixel completes with
     zero host re-entry and zero dropped draws.
  2. *Hosted OpenGL GPU/readback recovery:* On transfer-buffer map failure or fence wait error
     during readback (`present` / `present_window`,
     [`opengl_spike.cpp:444-558`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)), the host
     releases fences, unmaps buffers, leaves guest destination memory untouched, increments
     `rejected_swaps`, and records `AGL_BAD_CONTEXT` / `AGL_BAD_DRAWABLE`
     ([`opengl_spike.cpp:990-1007`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp); verified
     by `contract_readback_map_failure_cleanup` in
     [`readback_abi_contract_test.cpp`](../../SheepShaver/src/opengl_spike/readback_abi_contract_test.cpp)).
     On `tex_image` upload failure, the newly allocated `next.gpu` is deleted and the previous
     texture plus `texture_bytes` budget remain intact while `GL_OUT_OF_MEMORY` is set
     ([`gl_context.cpp:701-705`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)).
  3. *Clipboard replay abandonment recovery:* If a guest process unwinds or exits mid-replay,
     `clip_import::stage_verdict` detects the stale `{CurrentA5, A7, Ticks}` owner on the next
     `GetScrap`, drops the abandoned host queue, and clears the echo guard so future imports
     proceed cleanly ([`clip_import_queue.h:126-135`](../../SheepShaver/src/MacOSX/clip_import_queue.h),
     [`clip_macosx64.mm:1069-1083`](../../SheepShaver/src/MacOSX/clip_macosx64.mm)).

---

## 3. Concrete anchor specifications

These three anchor specifications ground the 6-axis contract in real paths already in `origin/main`
and tie directly to Issue #205 Section 9 Workstream A's comparison probes.

### Anchor A: Hosted OpenGL pointer call (`glDrawElements`, with `glTexImage2D` stack-arg note)

| Field | Specification |
|---|---|
| **Guest entry** | Application calls CFM export `glDrawElements(mode, count, type, indices)` in the opt-in SheepRazor v0.2.2 `OpenGLLibrary`. The library loads the host entry pointer from low memory `XLM_OPENGL_SPIKE` (`0x28e0`, [`xlowmem.h:66`](../../SheepShaver/src/include/xlowmem.h), published via `vm_guest_buffer_host_access_ex` in [`emul_op.cpp:1280-1289`](../../SheepShaver/src/emul_op.cpp)) and invokes `NativeFunction(NATIVE_OPENGL_SPIKE)` ([`thunks.cpp:93,315`](../../SheepShaver/src/thunks.cpp)) -> `sheepshaver_cpu::execute_native_op(NATIVE_OPENGL_SPIKE)` ([`sheepshaver_glue.cpp:16290-16303`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)), passing selector in `r12` (optionally tagged with `kGluTableCall = 0x1000`), CFM `toc` in `r2`, stack pointer in `r1`, `r3..r10`, `f1..f13`, and `ns_guest_msr_ppc()`. |
| **Native target** | `OpenGLSpikeDispatch()` ([`opengl_spike.cpp:1049`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)) -> `gl_call()` ([`opengl_spike.cpp:692-695,801`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)) -> `decode_arguments()` ([`opengl_spike.cpp:578-604`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)) -> `gl::ContextCall(ctx, gl::F_glDrawElements, args, msr)` -> `case F_glDrawElements` ([`gl_context.cpp:2220-2252`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)). *(Related 9-argument pointer call: `glTexImage2D` at [`opengl_spike.cpp:772`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp) and [`gl_context.cpp:631-712,2523`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp), which also exercises PPC stack argument slot 9 at `sp + 24 + 4*8` and `unpack_image` at [`gl_context.cpp:557`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp).)* |
| **Supported inputs** | Active current context bound to an offscreen target or window port; not inside `glBegin`/`glEnd` (`!process.drawing`); `mode <= 9` (`GL_POINTS..GL_POLYGON`); `0 < count <= kMaxVertices (16384)` ([`opengl_spike.cpp:31,692-694`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)); `type` in `{GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT}` ([`gl_context.cpp:2223`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)); `indices` and enabled client arrays (`vertex`, optional `color`/`texcoord`/`normal`) readable page-by-page under trapping `msr` via `opengl_spike::ReadRam` ([`guest_buffers.h:15-30`](../../SheepShaver/src/opengl_spike/guest_buffers.h), [`gl_context.cpp:1084-1155,2232`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)). |
| **Guest fallback** | Per-VM opt-in (`NS_OPENGL_SPIKE=1`, default off). Disabling the preview and restoring Apple's `OpenGLLibrary` leaves `0x28e0 == 0` so all OpenGL calls stay on Apple's guest software or ATI renderer ([`SHEEPRAZOR-OPENGL-SPIKE.md`](SHEEPRAZOR-OPENGL-SPIKE.md)). Inside an active hosted session, individual rejected calls do not fall back to Apple GL; they fail closed as no-op / GL error. |
| **Errors** | Outside-bounds `mode` or `count > kMaxVertices` or `process.drawing` returns `0` before decoding ([`opengl_spike.cpp:693-694`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)). Unsupported `type` sets `GL_INVALID_ENUM` ([`gl_context.cpp:2225`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)). An unreadable `indices` span or any unreadable referenced vertex element increments `frame_trace.array_rejects` and discards the **entire draw as a unit** so partial topology is never emitted ([`gl_context.cpp:2232-2246`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp)). *(For `glTexImage2D`, bad targets/formats/sizes set `GL_INVALID_ENUM`/`GL_INVALID_VALUE` and GPU budget/upload failure sets `GL_OUT_OF_MEMORY` while preserving the previous texture, [`gl_context.cpp:641-705`](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp).)* |
| **Side effects** | Reads guest index and client-array pages via `guest_xlate_data` (sets PTE `R` bits on touched pages); decodes big-endian indices and vertex attributes into host `c->verts` and queues primitives into the host SDL3 GPU target (`draw_prims`). Writes zero bytes to guest memory during the draw call; guest pixels are written only on `aglSwapBuffers` / front-buffer `glFlush` / `glFinish` after full destination validation. |
| **Lifetime** | Context and shared texture table live in `processes[call.toc]` (max `kMaxProcesses = 8`, [`opengl_spike.cpp:33,105-124`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)), freed on `gl::F_TERM` / `aglDestroyContext`, same-PID Restart (`OpenGLSpikeReset`, [`opengl_spike.cpp:1067`](../../SheepShaver/src/opengl_spike/opengl_spike.cpp)), or process exit. Whole-machine snapshots refuse active hosted contexts. |
| **Matching Workstream A comparison probe** | Existing `#209` / `#214` baseline: [`readback_abi_contract_test.cpp`](../../SheepShaver/src/opengl_spike/readback_abi_contract_test.cpp) (5 readback + 5 OpenGL ABI contracts covering byte order, alignment/overflow, discontiguous pages, refused 2nd page, and early non-finite page-touch parity), [`test_host_opengl_contracts.py`](../../SheepShaver/tools/tests/test_host_opengl_contracts.py), [`opengl_texture_probe.h`](../../SheepShaver/tools/guest-testbench/opengl_texture_probe.h), and the portable-vs-hosted split in [`opengl_triangle_probe.h`](../../SheepShaver/tools/guest-testbench/opengl_triangle_probe.h). **OpenGL pilot merged in `#267`:** trap-free portable [`api_compat_gl_probe.c`](../../SheepShaver/tools/api-compat-gl-probe/api_compat_gl_probe.c) (`gl-offscreen-compat-v1`, see Section 9A OpenGL API Pilot below) compares SheepStation Apple GL (`fallback`) and SheepStation Hosted OpenGL (`accelerated`) with `71/77` exact `MATCH` + `6` `EXPLAINED_DIFF` (omitted `F_glReadPixels`), isolating vendor/capability strings while keeping original PPC 9.2.2 hardware `UNMEASURED`. |

### Anchor B: Clipped offscreen QuickDraw `srcCopy` with padded rows (`rowBytes > width*4`) (First Joint Review Target)

This is the **first joint review case** shared between Section 9 Workstream A (guest API
compatibility suite) and Workstream B (Native Services Architecture). The goal is to confirm
whether this documented contract predicts every destination pixel and every untouched border and
padding byte before proposing any shared runtime code.

| Field | Specification |
|---|---|
| **Guest entry** | Application executes QuickDraw `CopyBits` (`srcCopy`, transfer mode `0`) on 32-bit direct-color offscreen `GWorld` / `PixMap` storage with a clip region and padded rows (`rowBytes > width * 4`, including 2-byte-aligned non-multiples of 4). QuickDraw dispatches through its system-global `NQDMisc(6)` opcode `0` (`BitBlt`) table into SheepStation's resident `SheepMem` hook TVector (`bitblt_hook_idx`, [`gfxaccel.cpp:390-397`](../../SheepShaver/src/gfxaccel.cpp)), passing guest `accl_params` pointer in `r3`. |
| **Native target** | **Stage 1 (admission):** `NativeOpcode(NATIVE_NQD_BITBLT_HOOK)` ([`sheepshaver_glue.cpp:16371-16373`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)) -> `NQD_bitblt_hook_ctx(p, msr)` ([`gfxaccel.cpp:1509-1539`](../../SheepShaver/src/gfxaccel.cpp)) -> `parse_bitblt_operation()` ([`gfxaccel.cpp:1101-1182`](../../SheepShaver/src/gfxaccel.cpp)) + `NQDMakeBitBltPlans()` / `NQDPlanOverlapTraversalSafe()` ([`nqd_geometry.h:103-214`](../../SheepShaver/src/include/nqd_geometry.h)) + `check_bitblt_host_eligibility()` ([`gfxaccel.cpp:1184-1212`](../../SheepShaver/src/gfxaccel.cpp)). On admission, installs `s_bridge.accel_bitblt_draw_tvector` at `p + acclDrawProc` ([`gfxaccel.cpp:1532`](../../SheepShaver/src/gfxaccel.cpp)). **Stage 2 (draw):** QuickDraw invokes `acclDrawProc` -> resident `bitblt_draw_idx` ([`gfxaccel.cpp:417-452`](../../SheepShaver/src/gfxaccel.cpp)) -> `NativeOpcode(NATIVE_NQD_BITBLT)` ([`sheepshaver_glue.cpp:16374-16388`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)) -> `NQD_bitblt_ctx()` ([`gfxaccel.cpp:1542-1607`](../../SheepShaver/src/gfxaccel.cpp)) -> `copy_32bpp_mixed_plans()` ([`gfxaccel.cpp:885-932`](../../SheepShaver/src/gfxaccel.cpp)), copying exactly `width_bytes = dst_w * 4` per row while advancing by `src_row_bytes` and `dst_row_bytes`. |
| **Supported inputs** | Driver armed (`SheepStation Display` + `NS_SHEEPSTATION_DISPLAY_ACCEL=on`); 32-bit `RGBDirect` (`pixelSize == 32`, `pixelType == 16`, matching `cmpCount` in `{3, 4}`, `cmpSize == 8`); `simple_shape` (`pb+0x18 == pb+0x128 == pb+0x130 == 0` and `route_count > 0`, meaning rectangular QuickDraw clipping already resolved into `srcRect`/`dstRect` with no mask or complex region); `transfer_mode == 0` (`srcCopy`); `1:1` scale (`src_w == dst_w && src_h == dst_h`); `pixels >= kMinAccelPixels (64)` ([`gfxaccel.cpp:48,1154`](../../SheepShaver/src/gfxaccel.cpp)); matching stride signs and safe overlap direction ([`nqd_geometry.h:111,168-214`](../../SheepShaver/src/include/nqd_geometry.h)); per-row pitch containment (`row_offset >= -stride && row_end <= stride`, [`nqd_geometry.h:76-82`](../../SheepShaver/src/include/nqd_geometry.h)); every covered 4 KiB RAM page validated via `nqd_prevalidate_ram_plan` / `guest_xlate_data` ([`gfxaccel.cpp:785,1203-1209`](../../SheepShaver/src/gfxaccel.cpp)). |
| **Guest fallback** | (1) **Disable switch:** `NS_SHEEPSTATION_DISPLAY_ACCEL=off` (or `Standard Display`, which vetoes `ACCEL=on` to `off`) keeps `NQDMisc(6)` unhooked so stock QuickDraw executes 100% in guest. (2) **Stage-1 pre-write decline:** Any unsupported depth, complex clip, non-`srcCopy`, scaling, `< 64` px, bad pitch/overlap, unmapped page, or `NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=hook` returns `r3 = 0` **before** writing `p + acclDrawProc` ([`gfxaccel.cpp:1519-1535`](../../SheepShaver/src/gfxaccel.cpp)), so stock QuickDraw executes. (3) **Stage-2 pure-guest PPC recovery:** If mode generation changes, driver disarms, a RAM page declines, or `NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=draw` triggers after Stage-1 admission ([`gfxaccel.cpp:1566-1589`](../../SheepShaver/src/gfxaccel.cpp)), the host returns `r12 = 1` with the validated row plan in `r4..r9` and the resident `SheepMem` pure-guest PPC (`MSR[DR]=1`) loop ([`gfxaccel.cpp:422-452`](../../SheepShaver/src/gfxaccel.cpp)) finishes every byte with zero host re-entry and zero dropped pixels. |
| **Errors** | No Mac OS error code is injected (`NQDMisc` returns boolean admit/decline in `r3`). Declined or recovered operations increment typed reason counters (`NQD_REJECT_INACTIVE`, `DEPTH`, `SHAPE`, `TRANSFER`, `GEOMETRY`, `SMALL`, `XLATE`, `MODE`, `INVALID_REQ`, `FORCED`) logged in `[SHEEPSTATION-QD2D]` at exit ([`gfxaccel.cpp:213`](../../SheepShaver/src/gfxaccel.cpp)). |
| **Side effects** | Stage 1 reads `kAcclParamsReadBytes` from `p`, translates source/dest pages (`R`/`C` PTE bits), and writes `p + acclDrawProc` (4 bytes) only when admitted. Stage 2 writes **only** destination bytes `[dst_first + r * dst_step, +dst_w * 4)` for `r in 0..dst_h-1`: every clipped border pixel outside `dstRect` and every row-padding byte in `[dst_w * 4, abs(dst_row_bytes))` MUST remain byte-identical to its pre-call sentinel value. If destination is `NQD_SURFACE_BAR0_FB`, marks dirty scanout rects (`mark_screen_dirty`, [`gfxaccel.cpp:1592-1593`](../../SheepShaver/src/gfxaccel.cpp)). |
| **Lifetime** | Resident `SheepMem` block allocated once at `ThunksInit()` (`NQDInitResidentBridge`, [`gfxaccel.cpp:1219`](../../SheepShaver/src/gfxaccel.cpp)); armed/disarmed on NDRV lifecycle (`kInitialize`, `kClose`, `kFinalize`, `kSuperseded`, `kReplace` via `NQDOnNativeDriverIO`, [`gfxaccel.cpp:1293`](../../SheepShaver/src/gfxaccel.cpp)) and same-PID Restart (`NQDResetForRestart`, [`gfxaccel.cpp:1225`](../../SheepShaver/src/gfxaccel.cpp)). Disarmed calls fast-decline (`r3 = 0`) in pure guest PPC without touching unloaded PEF memory. |
| **Matching Workstream A comparison probe** | Existing baseline: [`test_nqd_geometry.cpp`](../../SheepShaver/src/machine/tests/test_nqd_geometry.cpp) (`162/162`), [`qd_accel_probe.c`](../../SheepShaver/tools/qd-accel-probe/qd_accel_probe.c) (`ODD_STRIDE_DIGEST`, `OFFSCREEN_BIG32_DIGEST`, 16-pixel guard ring, `NEG_CONTROL`), and 13-boot equivalence receipts in [`SHEEPSTATION-DISPLAY-W2-2D.md`](SHEEPSTATION-DISPLAY-W2-2D.md). Workstream A pilot probe runs an identical trap-free clipped offscreen `srcCopy` with padded rows (`rowBytes > width * 4`) and a deliberate 1-byte mutation control across original PPC Mac OS 9.2.2 hardware (`UNMEASURED`), SheepStation guest fallback (`ACCEL=off` / `Standard Display`), and SheepStation native acceleration (`ACCEL=on`), checking both destination pixels and untouched border/padding bytes against this contract. **Pilot implemented:** the trap-free [`api_compat_probe.c`](../../SheepShaver/tools/api-compat-probe/api_compat_probe.c) (three cases: `rowBytes` 336/314/400 with aligned and odd clip edges, sentinel border, padding and tail guards) and the [`api_compat.py`](../../SheepShaver/tools/api-compat/api_compat.py) comparator (separated `references/hardware-ppc-922/` and `observations/` stores, normalization allowlist, `(probe_id, profile, baseline, field)` difference catalogue, `UNEXPLAINED_DIFF` and `STALE_EXCEPTION` mutant kills). Live 9.2.2 x `v02.28` (VM on, guest-controlled): `sheepstation-guest-fallback` (`ACCEL=off`) vs `sheepstation-accelerated` (`ACCEL=on`) match on `80/80` compared fields, and both equal the analytic `srcCopy` model byte for byte; direct per-call admission, unsupported-input decline, and Stage-2 pure-guest PPC recovery are `VERIFIED` in `#250` (see the S9-2 receipt immediately below), while original PPC hardware stays `UNMEASURED`. |

#### S9-2 Joint `srcCopy` contract-vs-observation verification receipt

Cross-checked Anchor B against PR `#235`'s committed captures under
`SheepShaver/tools/api-compat/observations/` (`probe_id=qd-srccopy-clipped-padded-v1`,
`input_seed=0x5eed0205`, `probe_sha256=fef311e2...`, `os_version=0x0922`, `rom=v02.28`,
`vm_state=on` guest-controlled, `binary_sha256=60f6708a...`) plus a 5-arm live 9.2.2 `v02.28`
admission, unsupported-input, and fallback-recovery run
([`anchor_b_contract_probe.c`](../../SheepShaver/tools/api-compat-admission-probe/anchor_b_contract_probe.c),
[`run_anchor_b_contracts_922.py`](../../SheepShaver/tools/api-compat/run_anchor_b_contracts_922.py),
`binary_sha256=882bd5a5...`, `build_id=macho-loaded-v1:6482b626...`, `dserr=clean`,
`ss-fastpath.py=LIVE`, `shutdown=exit_code=0 powerdown=True`):

- **Verified guest-to-guest parity (`80/80` fields):** `api_compat.py report` matches `80/80`
  compared fields (`explained=0 open=0 unexplained=0 stale=0 verdict=PASS`) between
  `sheepstation-guest-fallback` (`ACCEL=off`, `nr-caps:features=0x00000003`, `admitted.bitblt=0`)
  and `sheepstation-accelerated` (`ACCEL=on`, `nr-caps:features=0x0000001b`,
  `admitted.bitblt=56/58`, `completed.bitblt=56`, `draw_fallbacks=0`). Across all three cases
  (`aligned` `rowBytes=336` +16 B pad, `unaligned` `rowBytes=314` 2-mod-4 +6 B pad, `clip_edge`
  `rowBytes=400` +16 B pad), both routes report `qd_error=0` and zero changed bytes across ROI,
  clipped border guard, row padding, and 64-byte tail guard, matching Anchor B's analytic `srcCopy`
  contract byte for byte.
- **Verified direct per-call admission of offscreen `srcCopy` (`VERIFIED`):** Running
  `ApiCompatProbe`'s exact 3 clipped offscreen cases x 200 iterations (`600` calls, `1,232,000` px)
  in `accel_on_offscreen_only` drove `[SHEEPSTATION-QD2D]` from the `#235` single-iteration
  baseline (`admitted.bitblt=56`, `pixels.bitblt=205,720`) to `attempts.bitblt=654`,
  `admitted.bitblt=652`, `completed.bitblt=652`, `pixels.bitblt=1,426,308` (`+596` admitted
  BitBlts, `+1,220,588` px, `draw_fallbacks=0`, `0` changed guard/padding/tail bytes). Adding the
  full unsupported-input and on-screen burst (`accel_on_full`: `100` on-screen `100x50` calls +
  offscreen/on-screen `7x7=49 px` small rects + offscreen/on-screen `srcXor` + oval clips) drove
  `admitted.bitblt=751` (`+99`), `pixels.bitblt=1,924,868`, `fallbacks.small: 0 -> 2`, and
  `fallbacks.transfer: 27 -> 29`, directly confirming that Mac OS 9.2.2 QuickDraw dispatches
  both offscreen `GWorld` and on-screen `BAR0` `CopyBits` through `NQDMisc(6)`.
- **Verified Axis 6 unsupported-input decline and post-commitment recovery (`VERIFIED`):**
  - `fallback_hook` (`NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=hook`): `attempts.bitblt=757`,
    `admitted.bitblt=0`, `completed.bitblt=0`, `fallbacks.forced=1036`, `fallbacks.small=2`,
    `fallbacks.transfer=29`. All 18 64-bit FNV-1a digests (including non-idempotent `srcXor`
    `0xe8d23591ec493d40` with only 18/4608 zero-source RGB bytes unchanged, `small49`, and
    `oval_clip`) matched `accel_off` bit for bit.
  - `fallback_draw` (`NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=draw`): `admitted.bitblt=751`,
    `completed.bitblt=0`, `draw_fallbacks=1036`, `fallbacks.forced=1036` (100% of admitted calls
    recovered via the resident `SheepMem` pure-guest PPC `MSR[DR]=1` loop after Stage-1
    `acclDrawProc` commitment). All 18 digests matched `accel_off`, `accel_on_full`, and
    `fallback_hook` bit for bit, proving zero dropped draws and zero duplicate execution.
- **Comparator pre-hardware guardrails (`#246`, `api_compat.py`):** (1) `overall=PASS` and
  `--require-hardware` strict exit `0` now require all three pairwise comparisons to be measured
  (verified across all 8 presence combinations plus missing-profile mismatch controls); (2)
  `MODEL_MISMATCH` is advisory (`ADVISORY MODEL_MISMATCH`) for `hardware-ppc-922` so valid
  physical-hardware observations stay preserved as the reference while emulator observations still
  hard-fail; (3) `stage-run` and `check-repeats` preserve raw repeats and metadata in separate
  run directories and check repeatability before selecting a reference for `ingest`.
- **Remaining `UNMEASURED` boundary:** `hardware_ppc_922=UNMEASURED` (no attested physical PowerPC
  Mac OS 9.2.2 capture exists yet in `references/hardware-ppc-922/`).
- **Architecture disposition:** Anchor B's contract predicts every observed guest-to-guest pixel,
  untouched padding/guard byte, unsupported-input decline, and Stage-2 recovery outcome; no shared
  runtime dispatcher or cross-service helper is proposed from this review.

### Anchor C: Mixed-Mode callback (`RoutineDescriptor` + guest-owned nonzero-TOC `TVector`, building on `#209`)

| Field | Specification |
|---|---|
| **Guest entry** | Covers two complementary Mixed-Mode seams: (1) **Host-to-guest PPC callback:** Host C++ inside an EmulOp/NativeOp calls `CallMacOS*` ([`sheepshaver_glue.cpp:16725-16774`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)) -> `sheepshaver_cpu::execute_macos_code(tvect, nargs, args)` ([`sheepshaver_glue.cpp:7851-7903`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)), or `ExecuteNative(selector)` ([`thunks.cpp:458-462`](../../SheepShaver/src/thunks.cpp)) -> `Execute68k(NativeRoutineDescriptor(selector), &r)` ([`sheepshaver_glue.cpp:7660`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). (2) **Guest-to-guest Mixed Mode UPP dispatch:** Classic app builds a `RoutineDescriptor` (`NewRoutineDescriptor` with `kTwoArgCProcInfo = 0x000003F1`, `kPowerPCISA`) pointing at a guest-owned `PPCProcDescriptor` TVector carrying a nonzero TOC, and invokes `CallUniversalProc` ([`mixedmode_contract_probe.c:83-131`](../../SheepShaver/tools/guest-testbench/mixedmode_contract_probe.c)). |
| **Native target** | `SheepRoutineDescriptor` / `ThunksInit()` ([`thunks.cpp:395-417`](../../SheepShaver/src/thunks.cpp)) and `sheepshaver_cpu::execute_macos_code()` ([`sheepshaver_glue.cpp:7851-7903`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). Unlike SheepStation's internal `NativeOp` stubs (which carry `toc == 0` and `procInfo == 0`, [`thunks.cpp:399`](../../SheepShaver/src/thunks.cpp)), real Mac OS 9 callbacks carry nonzero TOC pointers (`r2`), so contract verification requires distinct caller and callee TOC values. |
| **Supported inputs** | Valid 4-byte-aligned guest TVector `{code_addr, toc}` in mapped guest RAM; `0 <= nargs <= 7` integer args (`regs[8]` in [`sheepshaver_glue.cpp:7871`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)); valid guest stack `r1` with room for a 64-byte frame (`gpr(1) -= 64`, [`sheepshaver_glue.cpp:7866`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)); valid `RoutineDescriptor` (`goMixedModeTrap = 0xAAFE`, `version = 7`, `ISA = 1`, `routineFlags = 4`). Synchronous CPU-thread execution only; never invoked from a host helper thread. |
| **Guest fallback** | Mac OS 9's own Mixed Mode Manager stays in charge of guest-to-guest UPPs. Native services do not replace Mixed Mode; host-initiated guest callbacks remain confined to bounded EmulOp/NativeOp sites and must avoid nested `Execute68k` where interrupt deferral can deadlock (see `OP_GET_SCRAP` staged replay in [`clip_import_queue.h:4-11`](../../SheepShaver/src/MacOSX/clip_import_queue.h) and [`NESTED-EMULOP-AUDIT.md`](NESTED-EMULOP-AUDIT.md)). |
| **Errors** | Calling `Execute68k` outside `MODE_EMUL_OP` fails fatally ([`sheepshaver_glue.cpp:7669`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). A null or unmapped `tvect`, `code_addr`, or callback stack triggers guest DSI/ISI or Mac OS `dsAddressErr`/`dsIllInstErr`. A callback that never returns to `POWERPC_EXEC_RETURN` hangs the nested execute frame (tracked in [`sheepshaver_glue.cpp:4682-4684`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). |
| **Side effects** | Allocates a 64-byte frame on guest `r1`, points `lr` at a stack-scoped `SheepVar32` `POWERPC_EXEC_RETURN` trampoline ([`sheepshaver_glue.cpp:7863-7864`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)), loads callee `r2 = toc` and `r3..(r3+nargs-1) = args`, executes guest PPC until `blr` hits `POWERPC_EXEC_RETURN`, captures `r3`, restores caller `r2`, argument GPRs, `r1`, `pc`, `lr`, `ctr`, and calls `post_nested_return_interrupt("execute_macos_code")` ([`sheepshaver_glue.cpp:7869-7897`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)). Callee writes to guest memory persist. |
| **Lifetime** | `SheepVar32` return trampoline lives for one `execute_macos_code` call; `NativeOp` `SheepRoutineDescriptor`s live from `ThunksInit()` to `ThunksExit()` ([`thunks.cpp:395-417`](../../SheepShaver/src/thunks.cpp)). Guest `RoutineDescriptor`s (`NewRoutineDescriptor` / `DisposeRoutineDescriptor`) and `PPCProcDescriptor` TVectors are guest-owned and must stay live and mapped across the entire callback. |
| **Matching Workstream A comparison probe** | Existing `#209` offline harness (verified on both `NS_USE_JIT=0` and `NS_USE_JIT=1`): [`run-mixedmode-contract.py`](../../SheepShaver/jit-test/run-mixedmode-contract.py) driving `ns_test_mixedmode_contract()` ([`sheepshaver_glue_tests.cpp:4309-4457`](../../SheepShaver/src/kpx_cpu/sheepshaver_glue_tests.cpp)), checking nonzero callee TOC (`0xCAFEBABE`), argument order (`0x13572468`, `0x24681357`), `callee_r1 = caller_r1 - 64`, return value, restored caller `r1`/`r2`/`r3`/`r4`, and independent `mutate_toc` / `swap_args` negative controls. **Live 9.2.2 `v02.28` PEF probe (`VERIFIED`):** standalone trap-free [`mixedmode_live_probe.c`](../../SheepShaver/tools/guest-mixedmode-probe/mixedmode_live_probe.c) driven by [`run_mixedmode_live_922.py`](../../SheepShaver/e2e/run_mixedmode_live_922.py) (`os_version=0x0922`, `rom=v02.28`, `vm_state=on`, `binary_sha256=882bd5a5...`, `dserr=clean`, `ss-fastpath.py=LIVE`, `shutdown=exit_code=0 powerdown=True`) verifies both compiler-emitted (`real_rd`, `r2=0x0f1f3068`) and guest-owned synthetic-TOC (`synth_rd`, `r2=0xcafebabe != caller_r2`, `RoutineDescriptor` `0xAAFE`/v7/`kPowerPCISA`/`0x000003f1`) 2-arg `CallUniversalProc` callbacks, exact argument order and return values, 16-byte-aligned stack pointer (`callee_r1 == caller_r1 = 0x0f417de0`, observing that Mac OS 9's Mixed Mode Manager tail-dispatches `kPowerPCISA` UPPs via `bctr`), restored caller `r2`/`r1`, in-guest `neg_toc` (`0xcafebabf`) and `neg_swap` negative controls, and 6 host-side verifier mutant kills ([`test_mixedmode_live_probe.py`](../../SheepShaver/tools/tests/test_mixedmode_live_probe.py)). Original physical PPC 9.2.2 hardware execution remains `UNMEASURED`. |

### Section 9B Second API Pilot: Sound Manager compatibility probe (`snd-mgr-channel-callback-v1`)

To establish a reusable baseline before any future native Sound Manager mixing proposal is
considered (with zero runtime C++ or audio mixing changes), Section 9B adds a second trap-free
Retro68 guest probe ([`api_compat_sound_probe.c`](../../SheepShaver/tools/api-compat-sound-probe/api_compat_sound_probe.c))
integrated directly into [`api_compat.py`](../../SheepShaver/tools/api-compat/api_compat.py) and
driven by [`run_sound_live_922.py`](../../SheepShaver/tools/api-compat/run_sound_live_922.py):

- **Coverage and determinism:** Records `SndSoundManagerVersion` (`0x03678000`) and
  `Gestalt('snd ')` (`0x00001fff`), exercises `SndNewChannel` / `SndDisposeChannel`, sequential
  16-bit stereo `ExtSoundHeader` (`extSH/22050Hz/2ch/16bit/1024f`) and 8-bit mono `SoundHeader`
  (`stdSH/22050Hz/1ch/8bit/1024f`) `bufferCmd` playback interleaved with 4 deterministic
  `callBackCmd` tokens (`0x1001`/`'SND1'` .. `0x1004`/`'SND4'`), `flushCmd` + `quietCmd`
  cancellation (`0x2001`/`'FLSH'` flushed; post-quiet `0x2002`/`'QUIT'` delivered), safe
  invalid-call `OSErr` codes (`bad_synth_err=-50`, `unknown_info_err=-32767`,
  `null_chan_cmd_err=-205`, `null_chan_dispose_err=-205`), and pre/post SHA-256 + raw dump
  verification of all three synthetic PCM buffers and 64-byte head/tail guards. No exact wall-clock
  duration assertions exist (`ticks_start`, `ticks_end`, and `case.*.elapsed_ticks` are allowlisted
  as `timestamp`).
- **Live Mac OS 9.2.2 `v02.28` repeatability receipt (`VERIFIED`):** Two independent boots on
  `newworld-native-product-v0228` (private APFS clones, shared `/tmp/ns-boot-flock`,
  `NS_RTC_EPOCH=3879103029`, `vm_state=on` guest-controlled, `binary_sha256=1dacf5d4437980c8...`,
  `build_id=macho-loaded-v1:7e4937cb93f9784c...`, `probe_sha256=effc7a5efeacd9a0...`,
  `dserr=clean`, `ss-fastpath.py=LIVE`, `shutdown=exit_code=0 powerdown=True clean=True`) ran
  stock guest Mac OS 9.2.2 Sound Manager over emulated Core99 AWACS/Screamer DBDMA
  (`dev_awacs.cpp`) into SDL3 `disk` audio (`device_open=1`, `bursts=2`, `audible_bursts=1`,
  `out_nonsilent=3666`, `peak=1303`, `pcm_nonzero_frames=3966` on both repeats). Staged via
  `stage-run` and verified via `check-repeats`:
  `REPEATABLE profile=sheepstation-guest-fallback runs=2 probe_id=snd-mgr-channel-callback-v1`
  (zero non-allowlisted drift), ingested into
  [`observations/sheepstation-guest-fallback/snd-mgr-channel-callback-v1.json`](../../SheepShaver/tools/api-compat/observations/sheepstation-guest-fallback/snd-mgr-channel-callback-v1.json).
- **Explicit `UNMEASURED` boundaries:** `hardware_ppc_922=UNMEASURED` (no attested physical PowerPC
  Mac OS 9.2.2 capture exists yet in `references/hardware-ppc-922/`) and
  `sheepstation-accelerated=UNMEASURED` (native Sound Manager mixing is prospective / not
  implemented, so `api_compat.py report --probe-id snd-mgr-channel-callback-v1` reports
  `guest_to_guest=UNMEASURED hardware_ppc_922=UNMEASURED overall=INCOMPLETE` and never falsely
  `PASS`).

### Section 9A File Manager Pilot: Dual-Fork & Resource Manager compatibility probe (`filemgr-dual-fork-rsrc-v1`)

To cover classic Mac OS 9 File Manager and Resource Manager semantics cleanly (with zero runtime
C++ changes), Section 9A adds a trap-free Retro68 guest probe
([`api_compat_filemgr_probe.c`](../../SheepShaver/tools/api-compat-filemgr-probe/api_compat_filemgr_probe.c))
validated by [`filemgr_compat.py`](../../SheepShaver/tools/api-compat/filemgr_compat.py) via
[`api_compat.py`](../../SheepShaver/tools/api-compat/api_compat.py) and driven by
[`run_filemgr_live_922.py`](../../SheepShaver/tools/api-compat/run_filemgr_live_922.py):

- **Coverage and determinism:** Operates strictly inside a fresh disposable subdirectory
  (`ApiCompatFM_Tmp`) on the guest startup volume and deletes all created files and folders before
  exiting (`cleanup.dir_gone_err=-43`). Verifies: (1) dual-fork read/write and cross-fork isolation
  (`FSpCreate`, `FSpOpenDF`, `FSpOpenRF`, `1536` B data fork + `768` B resource fork, overwrite and
  `SetEOF` truncation of the data fork to `1024` B leaving the resource fork byte-for-byte
  unchanged, guarded with 64-byte sentinels and raw hex dumps); (2) catalog/Finder metadata and
  directory lifecycle (`FSpGetFInfo` / `FSpSetFInfo` updating `fdType`/`fdCreator`/`fdFlags`,
  `PBGetCatInfoSync` logical/physical fork lengths `data_lg_len=1024`, `rsrc_lg_len=768`,
  `data_py_len=4096`, `rsrc_py_len=4096`, plus `FSpDirCreate`/`FSpRename`/`FSpDelete`;
  `case.*.cr_dat` and `case.*.md_dat` allowlisted as `timestamp` with zero exact wall-clock
  assertions); (3) Resource Manager type+ID identity (`FSpCreateResFile`, `FSpOpenResFile`,
  `AddResource`/`WriteResource`/`Get1Resource` with two distinct types `'FMA1'` 512 B and `'FMB2'`
  384 B sharing ID `128`, `Count1Resources`, `RemoveResource` removing only `'FMA1'` while `'FMB2'`
  remains intact); and (4) deterministic `OSErr` codes (`fnfErr=-43`, `dupFNErr=-48`, `eofErr=-39`,
  `resNotFound=-192` via `HomeResFile` on a non-resource `Handle` alongside `Get1Resource`
  returning `NULL` + `noErr` for an absent ID, `bdNamErr=-37`, `rfNumErr=-51`).
- **Live Mac OS 9.2.2 `v02.28` repeatability receipt (`VERIFIED`):** Two independent boots on
  `newworld-native-product-v0228` (private APFS clones, shared `/tmp/ns-boot-flock`,
  `NS_RTC_EPOCH=3879103029`, `vm_state=on` guest-controlled, `binary_sha256=a887803b7f3f1102...`,
  `build_id=macho-loaded-v1:9bb2d73e4e34dea3...`, `probe_sha256=c13feb8162945011...`,
  `dserr=clean`, `ss-fastpath.py=LIVE`, `shutdown=exit_code=0 powerdown=True clean=True`) ran
  stock guest Mac OS 9.2.2 File Manager and Resource Manager on the local HFS+ startup volume over
  Core99 ATA (`dev_ata.cpp`). Staged via `stage-run` and verified via `check-repeats`:
  `REPEATABLE profile=sheepstation-guest-fallback runs=2 probe_id=filemgr-dual-fork-rsrc-v1` (zero
  non-allowlisted drift; only allowlisted `ticks_*` and `cr_dat`/`md_dat` varied), ingested into
  [`observations/sheepstation-guest-fallback/filemgr-dual-fork-rsrc-v1.json`](../../SheepShaver/tools/api-compat/observations/sheepstation-guest-fallback/filemgr-dual-fork-rsrc-v1.json).
- **Explicit `UNMEASURED` boundaries:** `hardware_ppc_922=UNMEASURED` (no attested physical PowerPC
  Mac OS 9.2.2 capture exists yet in `references/hardware-ppc-922/`) and
  `sheepstation-accelerated=UNMEASURED` (ExtFS shared folders are opt-in host-path volumes rather
  than a drop-in acceleration switch on the local HFS+ startup volume, so
  `api_compat.py report --probe-id filemgr-dual-fork-rsrc-v1` reports
  `guest_to_guest=UNMEASURED hardware_ppc_922=UNMEASURED overall=INCOMPLETE` and
  `--require-hardware` exits `2`).

### Section 9A OpenGL API Pilot: Portable Apple GL vs. Hosted OpenGL (`gl-offscreen-compat-v1`)

To compare stock Apple Software OpenGL against SheepStation's opt-in Hosted OpenGL Preview using
the identical trap-free PEF binary (zero `NS_TESTBENCH`, `EmulOp`, `0xFExx`, `0x2860`/`SHST`, or
inline assembly), Section 9A adds [`api_compat_gl_probe.c`](../../SheepShaver/tools/api-compat-gl-probe/api_compat_gl_probe.c),
[`gl_compat.py`](../../SheepShaver/tools/api-compat/gl_compat.py) hooked into
[`api_compat.py`](../../SheepShaver/tools/api-compat/api_compat.py),
[`run_gl_live_922.py`](../../SheepShaver/tools/api-compat/run_gl_live_922.py), and
[`test_api_compat_gl.py`](../../SheepShaver/tools/tests/test_api_compat_gl.py):

- **Coverage and renderer-identity separation:** Exercises 64x64 double-buffered AGL rendering via
  `aglSetDrawable` + `aglSwapBuffers` + `CopyBits` readback into a sentinel-guarded 32-bit `GWorld`
  (`clear_scissor`, `ortho_quads`, `clipped_triangles` with integer-aligned geometry to avoid
  subpixel rounding ambiguity), `glReadPixels` RGBA/BGRA readback with 64-byte tail guards, and
  deterministic `glGetError()` transitions (`GL_NO_ERROR=0x0000`, `GL_INVALID_ENUM=0x0500` via
  `glBindTexture(0xDEAD, 0)`, `GL_INVALID_VALUE=0x0501` via negative `glViewport`/`glScissor`/
  `glGenTextures`, each drained back to `0x0000`). Renderer identity strings (`renderer.gl_vendor`,
  `renderer.gl_renderer`, `renderer.gl_version`, `renderer.gl_extensions`, `renderer.agl_version`,
  `renderer.accelerated`) are strictly isolated from cross-profile portable comparisons while still
  checked for non-empty presence and within-profile repeatability.
- **Live Mac OS 9.2.2 `v02.28` repeatability & comparison receipt (`VERIFIED`):** Two independent
  repeats per route on `newworld-native-product-v0228` (private APFS clones, shared
  `/tmp/ns-boot-flock`, `NS_RTC_EPOCH=3879103029`, `vm_state=on` guest-controlled,
  `binary_sha256=4c7dfdbe6f7ab07e...`, `build_id=macho-loaded-v1:9dfdceb279c365be...`,
  `probe_sha256=20fb115e9c55755c...`, `dserr=clean`, `ss-fastpath.py=JIT-FASTPATH LIVE`,
  `shutdown=exit_code=0 powerdown=True clean=True` across all 4 boots):
  - `sheepstation-guest-fallback` (stock Apple Software OpenGL, `NS_OPENGL_SPIKE=0`,
    `renderer.gl_vendor=Apple`, `renderer.gl_renderer=Generic`, `renderer.gl_version=1.1`):
    `REPEATABLE` across 2 repeats (`stage-run` + `check-repeats`), ingested into
    [`observations/sheepstation-guest-fallback/gl-offscreen-compat-v1.json`](../../SheepShaver/tools/api-compat/observations/sheepstation-guest-fallback/gl-offscreen-compat-v1.json).
  - `sheepstation-accelerated` (Hosted OpenGL Preview installed via `Hosted OpenGL Setup.iso`,
    `NS_OPENGL_SPIKE=1`, `renderer.gl_vendor=SheepStation`,
    `renderer.gl_renderer=SheepRazor SDL GPU`, `renderer.gl_version=1.1`,
    `[OPENGL-SPIKE] swaps=3 rejected=0` on both repeats):
    `REPEATABLE` across 2 repeats (`stage-run` + `check-repeats`), ingested into
    [`observations/sheepstation-accelerated/gl-offscreen-compat-v1.json`](../../SheepShaver/tools/api-compat/observations/sheepstation-accelerated/gl-offscreen-compat-v1.json).
  - `api_compat.py report --probe-id gl-offscreen-compat-v1`: `71/77` portable fields exact `MATCH`
    (all three 64x64 surface RGB SHA-256 digests, center/background RGB samples, 64-byte tail
    guards, all 9 `glGetError()` checks, and environment/extensions provenance) plus `6`
    `EXPLAINED_DIFF` entries in [`catalogue.json`](../../SheepShaver/tools/api-compat/catalogue.json)
    documenting that `F_glReadPixels` is currently omitted from `opengl_spike.cpp`'s dispatch
    allowlist (`review_trigger` fires `STALE_EXCEPTION` automatically when `F_glReadPixels` is
    ported): `VERDICT guest_to_guest=PASS hardware_ppc_922=UNMEASURED overall=INCOMPLETE`
    (`--require-hardware` exits `2`).
- **Explicit `UNMEASURED` boundary:** `hardware_ppc_922=UNMEASURED` (no attested physical PowerPC
  Mac OS 9.2.2 capture exists yet in `references/hardware-ppc-922/`).

### Section 9A Event Manager Ordering Pilot (`evt-mgr-ordering-mask-v1`)

To establish a reusable baseline for deterministic Mac OS 9 Event Manager queue semantics (with
zero runtime C++ changes), Section 9A adds a trap-free Retro68 guest probe
([`api_compat_eventmgr_probe.c`](../../SheepShaver/tools/api-compat-eventmgr-probe/api_compat_eventmgr_probe.c))
with its isolated validator module
([`eventmgr_compat.py`](../../SheepShaver/tools/api-compat/eventmgr_compat.py)) hooked into
[`api_compat.py`](../../SheepShaver/tools/api-compat/api_compat.py) and driven by
[`run_eventmgr_live_922.py`](../../SheepShaver/tools/api-compat/run_eventmgr_live_922.py):

- **Coverage and determinism:** Purely synthetic events with zero host-injected timing races and
  zero wall-clock duration assertions (`ticks_start`, `ticks_end`, `case.*.elapsed_ticks`, and
  `case.*.qel*_addr` are strictly allowlisted). Covers: (1) `FlushEvents(everyEvent, 0)`,
  `PostEvent`/`PPostEvent` across `keyDown`, `keyUp`, `autoKey`, `app1Evt`, and `app2Evt`,
  non-destructive `EventAvail` peeking, and exact FIFO `GetNextEvent` dequeue; (2) selective mask
  filtering (`app1Mask`, `app2Mask`, `keyUpMask`, `keyDownMask`, `everyEvent`) proving masked-out
  events stay queued and dequeue afterward in FIFO order; (3) deterministic `PPostEvent`
  `evtQModifiers` preservation (`0x1180`, `0x0a80`, `0x1280`), `FlushEvents(everyEvent, app1Mask)`
  `stopMask` barrier semantics, and selective `FlushEvents(keyDownMask, 0)` filtering; and
  (4) `SetEventMask` disabling `app1Mask | keyUpMask` to produce deterministic `evtNotEnb` (`1`)
  `OSErr` on blocked types while allowed types succeed (`0`), followed by clean
  `SetEventMask(everyEvent)` restoration. All 21 observed slots are also written to a canonical
  336-byte big-endian transcript bounded by 64-byte head/tail sentinel guards with guest-computed
  SHA-256 digests and raw hex dumps.
- **Live Mac OS 9.2.2 `v02.28` repeatability receipt (`VERIFIED`):** Two independent boots on
  `newworld-native-product-v0228` (private APFS clones, shared `/tmp/ns-boot-flock`,
  `NS_RTC_EPOCH=3879103029`, `vm_state=on` guest-controlled, `binary_sha256=539bfa6fc3fb41fe...`,
  `build_id=macho-loaded-v1:16606ae066647b10...`, `probe_sha256=e11dd2d0f8f24b13...`,
  `dserr=clean`, `ss-fastpath.py=JIT-FASTPATH LIVE`, `shutdown=exit_code=0 powerdown=True clean=True`)
  ran stock guest Mac OS 9.2.2 Event Manager. Staged via `stage-run` and verified via
  `check-repeats`:
  `REPEATABLE profile=sheepstation-guest-fallback runs=2 probe_id=evt-mgr-ordering-mask-v1`
  (zero non-allowlisted drift), ingested into
  [`observations/sheepstation-guest-fallback/evt-mgr-ordering-mask-v1.json`](../../SheepShaver/tools/api-compat/observations/sheepstation-guest-fallback/evt-mgr-ordering-mask-v1.json).
- **Explicit `UNMEASURED` boundaries:** `hardware_ppc_922=UNMEASURED` (no attested physical PowerPC
  Mac OS 9.2.2 capture exists yet in `references/hardware-ppc-922/`) and
  `sheepstation-accelerated=UNMEASURED` (no host-native Event Manager replacement path exists, so
  `api_compat.py report --probe-id evt-mgr-ordering-mask-v1` reports
  `guest_to_guest=UNMEASURED hardware_ppc_922=UNMEASURED overall=INCOMPLETE` and never falsely
  `PASS`).

---

## 4. Website visibility review notes (merged in #251)

The website updates below (reviewed against `origin/main` and merged in
[#251](https://github.com/khawkins98/SheepStation/pull/251), `Part of #205`) keep zero em dashes
(enforced by
`website/tools/check_site.py`), explicitly distinguishing shipped Native Services from candidate /
prospective families, preserving Mac OS 9 as the compatibility baseline with no mandatory shared
dispatcher, and keeping physical PowerPC Mac OS 9.2.2 hardware parity (`hardware_ppc_922`) marked
`UNMEASURED`:

1. **[`website/architecture.html`](../../website/architecture.html) (applied):**
   - **`section#architecture` ("The architectural choice / Keep the thin design. Move the engine forward."):** Added the explicit three-layer split (CPU execution, machine emulation, and **SheepStation Native Services** across separate existing entry points with no mandatory dispatcher) and linked directly to `docs/ARCHITECTURE.md#sheepstation-native-services`.
   - **`article#accuracy` ("02 / Check the arithmetic."):** Added the `Guest API compatibility (pilot).` bullet citing the trap-free Mac OS 9.2.2 probe (`api_compat_probe.c` / `api_compat.py`), keeping per-call admission and physical PowerPC Mac OS 9.2.2 hardware reference recordings explicitly marked `UNMEASURED`.
   - **`article` "03 / Give Mac OS the machine it needs." and `article#host` "04 / Let the new Mac lend a hand.":** Separated bounded Core99 machine devices in Article 03 from **SheepStation Native Services** in Article 04, explicitly distinguishing **shipped Native Services** (QuickDraw 2D acceleration, opt-in Hosted OpenGL Preview, clipboard, Shared Folders, Guest Tools / Hibernate / UnClassic hooks) from **candidate / prospective families (not implemented)** (Sound Manager mixing/conversion, selected QuickTime codecs, Game Sprockets), plus surrounding host services and conveniences.
   - **`.story-source` links:** Kept `docs/ARCHITECTURE.md` and added `docs/dev/NATIVE-SERVICES-ARCHITECTURE.md`.
2. **[`website/compare.html`](../../website/compare.html) (applied):**
   - **`section#features` ("Five ways to run classic software."):** Cross-linked `architecture.html#host` highlighting SheepStation's selective host-native acceleration with Mac OS 9 fallback compared against full-machine emulators (QEMU, UTM) and translation-only environments.
   - **`section#benchmarks` / `div#ptolemy-results` and `div#display-opengl`:** Added explicit notes keeping fallback vs. accelerated arms separate and marking physical PowerPC Mac OS 9.2.2 hardware parity checks for the compatibility suite `UNMEASURED`.
3. **[`website/index.html`](../../website/index.html) (applied):**
   - **`section#under-the-hood` (`article#feature-hardware` and `article#feature-network`):** Added concise links to `architecture.html#host` and `architecture.html#sheepssl` so landing-page readers can jump straight to the Native Services overview.
