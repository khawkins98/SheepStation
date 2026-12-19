# SheepStation Display project plan

**Proposal, 19 December 2026.** Add **SheepStation Display** as a third, opt-in adapter
for universal Mac OS 9.2.2 (v02.28, Coherent Memory, Apple silicon macOS). Its first job
is to run the installer and Finder on a clean disk, with reliable resolution changes
and less work for everyday QuickDraw operations. No Guest Tools or replacement system
library should be needed for that experience.

Keep **ATI Rage 128 Pro** as the current new-Mac default. Consider changing the
preselection for **new supported Macs only** after a separate release decision.
**Hosted OpenGL** stays off by default under either policy. Selecting a display never
installs software, moves ATI extensions or changes the guest's Virtual Memory setting.

| Choice | What users get | Contract to preserve |
| --- | --- | --- |
| Standard Display | Existing native framebuffer, desktop and widescreen modes | Stable compatibility option and independent control for every new feature. Preserve this branch's optional Hosted OpenGL Preview. |
| ATI Rage 128 Pro | Emulated ATI hardware, guest ATI drivers, their mode list and 2D/3D paths | Retain for driver-dependent software and comparison. Leave the ATI device and PM4 implementation alone. |
| SheepStation Display | Native framebuffer with separately qualified mode handling and targeted 2D acceleration | New persistent identity, feature switches and diagnostics. Offer optional hosted rendering only after its own qualification. |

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
  cover install, restart, restore and repeat operations. These are controls for future
  work. The proposed adapter has **no measurements**. Pixel equivalence across titles,
  2D speedup, mode-change safety and a default recommendation remain open.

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

| Phase | Deliverable | Exit decision | Effort |
| --- | --- | --- | ---: |
| 0. Establish controls | Matched Standard and Rage runs, shared pixel and mode probes, baseline variance | Identify a frequent costly 2D operation and a reproducible resize or recovery test. Record acceptance thresholds before implementation. | 0.5–1 |
| 1. Separate identity | Development-only third selection, profile round trips, guest identity probe, unchanged scanout | Prove all three routes in one binary, including switching back, cold install and clean Finder shutdown without Tools. Keep an alias out of the public picker. | 1–2 |
| 2. Qualify modes | Confirmed guest mode transactions, timeout recovery, restart and restore tests | Pass the mode matrix below. Prove a failed request leaves a usable desktop and valid next boot. | 1–2 |
| 3. Prove 2D value | First bounded QuickDraw operation with fallback, pixel oracle and matched work counts | Open the third choice only after the opt-in gate below. If dispatch is sparse or work increases, stop expansion and revisit the measured bottleneck. | 2–4 |
| 4. Qualify Hosted OpenGL | Independent optional setting, recovery flow, distribution review and application regressions | Enable separately on this adapter when both setup and rendering pass. Can proceed after phase 2 without blocking stock 2D. | 2–4 |
| 5. Evaluate default | Release-candidate comparison, known gaps, support guide and rollback rehearsal | Maintainer decides whether to change only the new-Mac preselection. | 1–2 |

Budget roughly **5–9 engineer-weeks to a useful third choice**, then another
**1–2** for default evaluation, plus the independent **2–4** for hosted integration.
Calendar time for a release of opt-in use, external testing and licence review is extra.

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
   framebuffer generation before writing. Decline unsupported operations to guest
   QuickDraw before any mutation. Use [checked guest translation](../../SheepShaver/src/include/guest_xlate.h)
   for guest memory. Count attempts, admitted operations, pixels, fallbacks by reason
   and invalid requests. Include a forced fallback and a one-pixel mismatch control.
4. **Compare like with like.** Use fresh private clones of the same installed disk,
   the same binary, VM state, RAM, extensions, resolution, depth and workload. Run
   Standard, Rage, SheepStation with acceleration off, then on, alternating order
   across repeats. Keep ATI extensions installed for the primary comparison and
   verify the Rage driver is active. Record unsupported mode pairs separately.
   Compare work to identical completion markers for Finder, a deterministic blit
   loop, [Speedometer QuickDraw](../../SheepShaver/e2e/run_uidump_live_speedometer.py)
   and MacBench Graphics. Report host instructions,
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

**Offer the third choice.** Require a demonstrated benefit over Standard with stock
guest software, independent selection in the packaged app, passing mode and 2D tests,
the installer-to-Finder journey and a tested return to each existing adapter. Run
profile, IPC, picker, clone, import, downgrade, saved-session and stale environment
tests. Retain [ATI regressions](../../SheepShaver/e2e/run_ati_video.py) and verify
R100 retention. If these conditions fail, keep the option development-only.

**Consider preselecting it.** After at least one opt-in release, repeat the stock
journey on two Apple silicon hosts, including small windows, high-density screens,
restart, shutdown, snapshots and recovery. Compare against both established adapters.
Document software that loses ATI 3D without extra installation and make the Rage
choice clear before first launch. If representative compatibility, stability or work
regresses beyond the agreed limits, keep Rage as the default. A positive decision
changes only new supported Mac creation. Test rollback by reverting that single policy
and verifying that previously created Macs, imports and clones keep their selections.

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
3. **Device engineer** prototypes the candidate-only identity and a guest probe
   recording active capabilities, mode and QuickDraw dispatch. Leave drawing unchanged.
4. **Joint review** selects the first measured operation, freezes the initial mode
   matrix and confirms a useful stock experience before widening the implementation.
