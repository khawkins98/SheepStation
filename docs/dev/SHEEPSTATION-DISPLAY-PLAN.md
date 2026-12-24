# SheepStation Display project plan

**Status: Default for new NewWorld Macs (Waves 1-5, 20 December 2026).** **SheepStation
Display** is the default display adapter for newly created universal Mac OS 9.2.2 Macs
(v02.28, Coherent Memory, Apple silicon macOS; `graphics_adapter: "sheepstation"`,
`graphics_choice_remembered: true`, `NS_SHEEPSTATION_DISPLAY_ACCEL=on`), with filtered
BAR0/14-bit pitch modes, recoverable SDL3 mode switching, and optional Hosted OpenGL
Preview via Guest Tools v13. No Guest Tools or replacement system library is required
for stock OS 9 install, boot, Finder, mode recovery, or 2D acceleration.

**Standard Display**, **ATI Rage 128 Pro**, and experimental **Radeon R100** remain
available as deprecated manual choices in Mac Settings -> Display. Existing Macs,
clones, and legacy imports keep their configured adapter untouched (never silently
migrated to `"sheepstation"`). **Hosted OpenGL** stays off by default. Selecting a
display never installs software, moves ATI extensions or changes the guest's Virtual
Memory setting.

**Architectural synthesis and boundaries.** SheepStation Display replaces the retired
pre-start chooser split by keeping Standard Display's flexible widescreen/custom modes and
fast startup (avoiding ATI Rage 128 Pro's fixed driver mode list and `+11.04%` Finder PM4
ring overhead at `1024x768x32`: `196.47B` vs. `176.94B` retired host instructions on
`ROM v02.28 x VM on x quake3-installed.dsk CoW clone`, W1 baseline) while adding stock NDRV
32-bit QuickDraw 2D acceleration (`>= 64 px` opaque `FillRect` and `srcCopy` `BitBlt` with
zero Guest Tools; 8/16-bit depths, masked or blended transfer modes, and complex
non-rectangular clips fall back transparently to stock Color QuickDraw). On `QdBaselineProbe`
(`ROM v02.28 x VM on x quake3-installed.dsk CoW clone`), SheepStation Display (`accel=on`)
outperforms ATI Rage 128 Pro and Standard Display (`1.86B` vs. `3.23B` Rage 128 Pro vs.
`25.30B` Standard Display retired host instructions on W2 `qd-640x480-vmon`, and `1.26B` to
`1.86B` across all four W2 cells; W1 baseline `3.05B` Rage 128 Pro vs. `24.94B` Standard
Display). Optional **Hosted OpenGL Preview** (Guest Tools v13) covers OpenGL 1.1 / AGL
applications (such as Quake III Arena, GLTron, and CINEBENCH) on SDL3 GPU/Metal and pauses
saved-session snapshots while enabled because host GPU contexts are process-local. Direct
**RAVE**-only titles (such as RAVE-renderer Deus Ex) and software requiring emulated ATI
hardware drivers stay on **ATI Rage 128 Pro** under `Deprecated` in `Mac Settings -> Display`.

**Wave 1-4 evidence notes:**
[W1 dispatch and identity](SHEEPSTATION-DISPLAY-W1-DISPATCH.md) ·
[W1 matched baseline](SHEEPSTATION-DISPLAY-W1-BASELINE.md) ·
[W2 modes and SDL3 recovery](SHEEPSTATION-DISPLAY-W2-MODES.md) ·
[W2 2D QuickDraw acceleration](SHEEPSTATION-DISPLAY-W2-2D.md) ·
[W2 Hosted OpenGL and Guest Tools v13](SHEEPSTATION-DISPLAY-W2-OPENGL.md) ·
[W3 integrated qualification](SHEEPSTATION-DISPLAY-W3-QUALIFICATION.md)

| Choice | What users get | Contract to preserve |
| --- | --- | --- |
| Standard Display (deprecated) | Existing native framebuffer, desktop and widescreen modes | Deprecated manual choice in `Mac Settings -> Display`. Stable compatibility option and independent control without 2D QuickDraw acceleration. |
| ATI Rage 128 Pro (deprecated) | Emulated ATI hardware, guest ATI drivers, their mode list and 2D/3D paths | Deprecated manual choice in `Mac Settings -> Display`. Retain for driver-dependent software and comparison. Leave the ATI device and PM4 implementation alone. |
| SheepStation Display (default) | Native framebuffer with qualified BAR0/14-bit pitch mode filtering, SDL3 recovery, bounded 2D QuickDraw acceleration, and optional Hosted OpenGL Preview via Guest Tools v13 | Default for newly created universal Mac OS 9.2.2 Macs (`graphics_adapter: "sheepstation"`). Existing Macs, clones, and imports keep their stored adapter untouched. |

Preserve the existing experimental Radeon R100 choice and restrictions where available.
No R100 changes, new ATI emulation, general RAVE or Glide support are in scope.

## What we know

- The [native display device](../../SheepShaver/src/include/dev_display.h) already
  separates framebuffer scanout (BAR0) from versioned control and vertical blank
  interrupts (BAR1). [Open Firmware](../../SheepShaver/src/machine/openfirmware_ci.cpp)
  publishes the native display driver (NDRV). The [mode catalogue](../../SheepShaver/src/machine/display_modes.cpp)
  already includes widescreen sizes and a configured custom mode. A larger list by
  itself gives users little reason to choose another adapter.
- The [v02.28 preference diagnostic](../../SheepShaver/src/include/inactive_prefs.h)
  explicitly marks `gfxaccel` inactive. The [legacy QuickDraw hooks](../../SheepShaver/src/gfxaccel.cpp)
  are design references. Establish live dispatch before counting any accelerated work.
  [Historical QuickDraw and MacBench results](../BENCHMARKS.md) combine CPU and ATI
  PM4 changes. The relative cost of Standard and Rage on a matched build is unknown.
- The [spike's title tests](SHEEPRAZOR-OPENGL-SPIKE.md#title-coverage-on-the-shared-renderer)
  document Quake III `demo001` completing all 1,346 frames with scene content, zero
  rejected swaps and clean shutdown on the prepared installed 9.2.2 disk, v02.28,
  VM on and off, Standard Display at 32 bits, ATI hardware and guest ATI extensions
  disabled. The [setup trials](SHEEPRAZOR-OPENGL-SPIKE.md#app-preview-and-reversible-setup)
  cover install, restart, restore and repeat operations. These are the historical spike controls.
  Waves 1-5 completed the SheepStation Display measurements (pixel equivalence across titles,
  2D speedup, mode-change safety, end-to-end qualification, and default cutover) linked in the
  W1-W3 evidence notes above. Symmetric `n=2` `finder-{640x480,1024x768}-vmoff` cells remain
  explicitly `UNMEASURED`, and multi-host release-candidate soak remains future work.

## Feasibility review

- **QuickDraw dispatch is the first decision gate.** The current generated 9,008-byte native
  driver passes the import table to the host. Guest CFM resolves `InterfaceLib!NQDMisc`, and
  previous v02.28 boots recorded the host accepting its TVector. An offline check of the
  generated driver's PowerPC code found no load of the
  `NQDMisc` import slot. The older `PatchAfterStartup` installer was reached through a legacy
  disk startup path that NewWorld skips. Prove a late, guest-task-time registration with a
  callback that counts invocations and always declines drawing. Require authentic draw calls
  while the target workload runs and equal pixels with the callback absent. An import or
  successful registration alone cannot satisfy that gate. Never register via re-entry during
  driver initialization or from the VBL interrupt. Require the guest-owned call to return as
  well as the callback to fire. Existing display code documents a separate InterfaceLib call
  whose PPC-to-68k round trip hangs under host re-entry. If dispatch remains unproven, estimate a
  guest component separately before committing to stock 2D acceleration.
  [Driver generator](../../SheepShaver/tools/core/gen_video_ndrv.py) ·
  [Host import binding](../../SheepShaver/src/video.cpp) ·
  [Legacy startup hook](../../SheepShaver/src/main.cpp) ·
  [NewWorld startup guard](../../SheepShaver/src/emul_op.cpp)
- **Mode recovery needs a bounded implementation.** Today the SDL3 path changes saved mode
  fields before waiting for a redraw acknowledgement, closes the old display, and can exit the
  emulator if reopen fails. Snapshot restore calls the same reopen helper. Qualify separately
  a cancel before the guest starts switching, recovery after it starts, and a host reopen failure.
  Establish a recoverable path for the candidate before testing this as a release feature. Record
  guest mode ID, pixel size, and stride as well as requested width and height because the Standard
  and ATI driver tables use different depth IDs.
  [Current SDL3 mode switch](../../SheepShaver/src/SDL/video_sdl3.cpp) ·
  [Resize request state](../../SheepShaver/src/include/display_resize_control.h) ·
  [Guest mode lookup](../../SheepShaver/src/video.cpp)
- **Validate geometry beyond the catalogue.** The offline catalogue admitted a custom
  3840×2160 mode whose 32-bit image needs about 32 MiB, beyond the current 16 MiB BAR0.
  A 4096-pixel 32-bit row also exceeds the 14-bit classic PixMap pitch. These are catalogue
  observations only. Qualify or filter mode/depth pairs by pitch and mapped span before
  advertising them. A separate offline probe showed that the legacy 8×4 fill planner could
  admit `x=7`, `width=2` on the first row while rejecting the same geometry on the last row.
  Require both per-row and total-span checks before handing a fill to the host.
  [Mode catalogue](../../SheepShaver/src/machine/display_modes.cpp) ·
  [PCI aperture](../../SheepShaver/src/include/dev_pci_config.h) ·
  [Legacy geometry](../../SheepShaver/src/include/nqd_geometry.h)
- **Adapter choice has a backup and restore surface.** The full-state manifest explicitly
  allowlists hardware keys, the classic `.sheepvm` importer constructs its own adapter defaults,
  and the guest settings payload independently checks R100 for resize availability. Include
  those paths when adding the resolved choice, alongside creation, runtime settings, and launch.
  Test restoring a prior profile and adapter together, plus imports that have no SheepStation
  Display identity.
  [Full-state manifest keys](../../SheepStation/src-tauri/src/full_state.rs) ·
  [Classic import](../../SheepStation/src-tauri/src/sheepvm_import.rs) ·
  [Guest settings payload](../../SheepStation/src-tauri/src/guest_settings.rs)

A private live probe used the original installed Quake fixture as the cloning source,
universal Mac OS 9.2.2 v02.28, guest VM running, and the same emulator binary. The
probe performed 1,024 QuickDraw rectangle fills and 512 overlapping `CopyBits`
operations per run. It checked four sample pixels per batch. With the same 800×600
host window request, the guest reported 800×600×32 on Standard and 640×480×32 on
Rage. Both pixel journals passed and both guests powered down cleanly. The Rage
shutdown summary recorded 512 accepted `blit92` commands and zero rejected 2D
commands over the boot. Treat that counter as a whole-run witness. Future benchmarks
must qualify the attained guest mode and work window before comparing scores.
A repeat on Standard attained the same 640×480×32 guest mode, passed the pixel samples,
and shut down cleanly. Shared admission and short guest-clock batches limit these runs
to functional checks. The original fixture and archive passed their stored SHA-256 checks.

## Design and compatibility

**Share device code and isolate behavior.** Resolve one adapter per cold boot. Reuse
the native PCI endpoint, NDRV, framebuffer, VBL, [Display Manager integration](../../SheepShaver/src/video.cpp)
and [SDL3 presentation](../../SheepShaver/src/SDL/video_sdl3.cpp). Initially keep the
working PCI identifiers and driver matching. Give SheepStation Display a distinct model
and versioned capability record on its own Open Firmware node, visible to a guest probe.
Advertise only implemented features. Keep the existing BAR layout and interrupt meanings.
Negotiate a new control version before adding commands or queues.
Require agreement between manifest, launch arguments, published device and guest observations.
A second PCI card or parallel framebuffer would complicate mode ownership and rollback.

**Persist a choice independently of the default.** The current
[start picker](../../SheepStation/src/shared/graphics-start-choice.ts) uses `default`
for Standard. Preserve that meaning permanently. Add a `sheepstation` selection through
the picker, [Display settings](../../SheepStation/src/settings/hardware-pages.ts), IPC,
[profile](../../SheepStation/src-tauri/src/vm.rs) and [launcher](../../SheepStation/src-tauri/src/main.rs).
Use one typed adapter value in memory and one resolver for both UI and acceptance launches.

- For old records without the new field, preserve the current `graphics_policy_version`
  0-to-1 interpretation and the resulting `ati_graphics` and `r100_graphics` choices.
  Never infer opt-in from two false bits, an unset Remember flag, or an app upgrade.
  Write the new selection and Remember atomically while stopped. Preserve the choice
  on clone and import. Keep resolution confirmation independent.
- For downgrade compatibility, write both legacy bits as false for SheepStation
  Display, retain policy version 1 and store the explicit new identifier. Test an
  older reader loading and rewriting it. Older builds may lose the selection and
  see Standard. Document that limit and require a verified return to stock Apple
  OpenGL and Standard before a supported downgrade. Reject conflicting or unknown
  new records in current builds with a repair choice.
- Include adapter and capability version in saved-session compatibility checks.
  Resume older sessions only with their original compatible device. Block switching
  while suspended and refuse incompatible restores without deleting the session.
  Test same-adapter restore with stock libraries. Preserve the preview's snapshot,
  Hibernate and restore restrictions while host GPU contexts are process-local.
- Roll back by shutting down and choosing the previous adapter. Retain the last
  confirmed geometry per adapter, validate it on return and offer a safe mode if
  unavailable. Recover from a failed launch through stopped-Mac settings. If hosted
  rendering is active, restore Apple OpenGL before moving to an incompatible
  adapter. Provide recovery media for a guest that cannot reach Finder.

## Delivery sequence

Estimates are incremental person-weeks for one engineer familiar with the emulator and
launcher, starting from the existing spike. They assume access to private test media,
reuse of the existing NDRV and renderer, and no new hardware emulation. Re-estimate if
QuickDraw needs an entirely new guest driver or the library cannot be distributed.

| Phase | Deliverable | Exit decision / status | Effort |
| --- | --- | --- | ---: |
| 0. Establish controls | Matched Standard and Rage runs, shared pixel and mode probes, baseline variance and a count-and-decline QuickDraw callback | Done (Wave 1): live dispatch and matched baselines recorded in W1 evidence notes. | 1–2 |
| 1. Separate identity | Development-only third selection, profile round trips, guest identity probe, unchanged scanout | Done (Wave 1): `sheepstation` adapter identity, Open Firmware record, and profile round trips verified. | 1–2 |
| 2. Qualify modes | Confirmed guest mode transactions, timeout recovery, restart and restore tests | Done (Wave 2): BAR0/14-bit pitch filtering, `VideoDisplayModeGeneration()`, and SDL3 reopen recovery qualified. | 2–3 |
| 3. Prove 2D value | First bounded QuickDraw operation with fallback, pixel oracle and matched work counts | Done (Wave 2-3): 13/13 equivalence suite and 32/32 `QdBaselineProbe` passes; symmetric `n=2` `finder-*-vmoff` cells remain `UNMEASURED`. | 2–4 |
| 4. Qualify Hosted OpenGL | Independent optional setting, recovery flow, distribution review and application regressions | Done (Wave 2-3): SheepRazor v0.2.2 preview via Guest Tools v13 qualified on SheepStation Display with Apple OpenGL restore. | 2–4 |
| 5. Evaluate default | Release-candidate comparison, known gaps, support guide and rollback rehearsal | Default cutover applied (Wave 5): new NewWorld Macs default to `sheepstation`; existing Macs, clones, and imports stay untouched; multi-host soak remains future work. | 1–2 |

Original planning budget was roughly **6–11 engineer-weeks to a useful third choice**, plus
**1–2** for default evaluation and **2–4** for hosted integration. Phases 0-4 completed in
Waves 1-4 and Phase 5's new-Mac default cutover landed in Wave 5.

### Mode and 2D acceptance tests

1. **Verify the guest sees the change.** Test 640×480, 800×600, 1024×768, a widescreen
   size and one configured non-catalogue size. Exercise advertised 8/16/32-bit depths,
   palette and gamma, cursor alignment, Follow Window, fullscreen and Seamless.
   Compare the requested size with guest Display Manager, PixMap base, bounds, stride,
   depth, visible test pattern and pointer hit targets. Host window scaling alone
   cannot pass. Cycle accept, cancel, timeout, rapid resize and restart. Reject stale
   requests and invalid spans before updating the remembered mode.
2. **Find a real producer.** Trace registration and dispatch during a fixed Finder
   scroll, window drag and redraw workload. If coverage supports it, start with
   an opaque 32-bit solid fill or same-format screen copy. Prove the native driver
   can register the operation on a clean install. If it requires Guest Tools, keep
   that optimization optional and reconsider the stock benefit before promotion.
3. **Prove equivalence before speed.** Compare complete guest pixels and untouched
   guard regions against unaccelerated QuickDraw. Test clipped edges, odd strides,
   overlapping copies in both directions, masks, unsupported transfer modes,
   offscreen PixMaps and mode changes. Validate the entire operation and current
   framebuffer generation before writing. Use [checked guest translation](../../SheepShaver/src/include/guest_xlate.h)
   for guest RAM and check framebuffer bounds against the active BAR0 and mode separately.
   Decline unsupported operations before replacing the guest draw callback. Once accepted,
   complete the draw or invoke an explicit guest fallback. Returning early from a replacement
   draw callback can silently drop pixels. Count attempts, admitted operations, pixels, fallbacks by reason
   and invalid requests. Include a forced fallback and a one-pixel mismatch control.
4. **Compare like with like.** Use fresh private clones of the same installed disk,
   the same binary, VM state, RAM, extensions, resolution, depth and workload. Run
   Standard, Rage, SheepStation with acceleration off, then on, alternating order
   across repeats. Keep ATI extensions installed for the primary comparison and
   verify the Rage driver is active. Record unsupported mode pairs separately.
   Compare work to identical completion markers for Finder, a deterministic blit
   loop, Speedometer QuickDraw and MacBench Graphics. Reuse the report export and phase
   timing from the [NewWorld benchmark runner](../../SheepShaver/e2e/run_newworld_benchmark.py).
   Its existing launch and media setup still need adaptation for a matched adapter comparison.
   Report host instructions,
   guest dispatches plus chain hits, interrupts and fast-path state per
   [performance rules](HOW-WE-WORK.md#accepting-performance-work). Treat elapsed time
   and scores as context. Require repeatable savings outside baseline variation for
   the target operation and no material regression in the whole workload.

### Hosted OpenGL and Guest Tools

Extend the existing Standard preview allowlist explicitly. Require a supported installed
Mac, verified startup volume, active library and intact Apple backup. Start with the
[checked 32-bit drawable](../../SheepShaver/src/opengl_spike/quickdraw_target.cpp).
Invalidate stale drawables on mode changes. Refuse unsupported depths visibly and test
clipping, covering windows, readback, teardown and subsequent QuickDraw repaint.

Offer the [setup helpers](../../SheepShaver/tools/guest-tools/hosted-opengl-setup.json)
as an individually selected Guest Tools component after distribution review. Keep
the standalone recovery disc available. Explain the library exchange before install.
Verify both forks after install and restore, repeat each operation, interrupt staging,
test mismatched versions and damaged backups, and cold-boot the restored Apple renderer.
A routine Tools update must leave the library alone. Preserve credit to **Isaac Braud,
SheepRazor v0.2.2**, pinned source, GPL-2.0-or-later notices, modifications and
corresponding source for distributed components. Follow the [port inventory](SHEEPRAZOR-OPENGL-SPIKE.md#renderer-provenance)
and [lineage review](../UPSTREAM-LINEAGE-SYNC.md). Never bundle Apple's library.

Run the [guest pixel probe](../../SheepShaver/e2e/run_host_opengl_pixel.py),
[Quake replay](../../SheepShaver/e2e/run_quake3_demo.py), GLTron gameplay and CINEBENCH
scene checks on Standard and SheepStation. Repeat with ATI extensions present and
disabled on separate clones. Require correct pixels and clipping, scene content,
complete demo, zero rejected valid swaps and clean teardown. Catalogue unsupported
calls and compare reference scenes before claiming fidelity.

## Release decisions

**Offer the adapter (Wave 4 outcome).** Wave 3 qualified the stock journey, mode recovery,
bounded 2D acceleration, Hosted OpenGL preview, rollback to Standard Display and ATI Rage 128 Pro,
and `R100` retention (`27/27` Wave 3 qualification passes, plus post-Step-7 snapshot
reconciliation re-verified in Wave 4). Symmetric `n=2` `finder-{640x480,1024x768}-vmoff` cells
remain `UNMEASURED`. Wave 4 promoted SheepStation Display to user-facing opt-in with
`NS_SHEEPSTATION_DISPLAY_ACCEL=on` by default.

**Preselect for new Macs (Wave 5 outcome).** Per maintainer direction, Wave 5 made
**SheepStation Display** the default adapter for newly created universal Mac OS 9.2.2 Macs
(`graphics_adapter: "sheepstation"`, `graphics_choice_remembered: true`), retired the pre-start
graphics chooser modal, and grouped **Standard Display**, **ATI Rage 128 Pro**, and experimental
**Radeon R100** under `Deprecated` in `Mac Settings -> Display`. Previously created Macs, clones,
and legacy imports keep their stored adapter untouched. Rollback reverts only the new-Mac creation
policy without affecting existing Macs, clones, or imports. Multi-host soak across two Apple
silicon hosts remains a future release check.

For both decisions use `newworld-native-product-v0228`, the universal installer and
a separately identified installed 9.2.2 disk with guest VM on and off where supported.
Record the actual VM state, ROM, OS, medium, build ID, active adapter and renderer,
guest verdict, DSErr history and shutdown for each run. Skips are **UNMEASURED**.
Apply the [repository gates](../../CONTRIBUTING.md#build-and-gate-selection) to the
integrated changes before landing.

## First work packages

1. **Test engineer** captures matched Standard and Rage receipts and publishes the
   workload definitions, variance and proposed thresholds in the evidence notes.
2. **Launcher engineer** adds failing profile and picker fixtures for all choices,
   legacy versions, Remember, import, clone, downgrade and incompatible resume.
3. **Device engineer** proves late QuickDraw dispatch with the count-and-decline probe,
   then prototypes the candidate-only identity and records active capabilities and mode.
   Leave drawing unchanged.
4. **Joint review** selects the first measured operation, freezes the initial mode
   matrix and confirms a useful stock experience before widening the implementation.
