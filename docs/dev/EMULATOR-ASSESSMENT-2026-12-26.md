# SheepStation technique assessments, 26 December 2026

This is a source review of the [December research leads](EMULATOR-RESEARCH-2026-12-25.md)
against SheepStation `aa553a87c`. The report holds the donor commits, PRs and licence
notes. These decisions concern experiments. No guest or donor code ran during this assessment.
The only confirmed discrepancy in the first three items is the rotate test encoding.

**Try** means a bounded test could change a decision. **Covered** means the named
behavior already has a local check. **Defer** gives a condition for revisiting it.
**Reject** applies to the proposed transfer, not the source project. Small means one
fixture or local check, medium involves multiple paths or a guest run, and large
requires new infrastructure or changes to ownership or execution semantics.

Paths below are relative to `SheepShaver/`. `J/` abbreviates
`src/kpx_cpu/src/cpu/jit/aarch64/` and `App/` means `SheepStation/`.
For guest runs use the research report's isolated 9.2.2 setup and record actual VM,
ROM, boot medium, binary and route. An unexercised path remains unmeasured.

## Local checks

With the engine at `aa553a87c` (documentation branch `c76330e97`), a fresh standalone
build passed `test_edge_release_over_adb` (9,194 checks), `test_dev_atapi_dma` (53)
and `test_dev_pci_config` (159). All 15 `test_extract_hfsplus_resource.py` tests passed.
These existing tests establish the starting coverage. They do not execute the proposed
new scenarios. Independent field extraction and mask arithmetic confirmed the two
fixture discrepancies and expected results below.

We also checked the new `test_xlate_multi_straddle.cpp` at `0e624980b`. It exercises
two-page mapped-RAM operations for lmw/stmw. The retry below concerns a different
instruction and state transition. Line references throughout use the earlier baseline.

## Start with three independent tests

1. **Rotate masks, small.** `jit-test/run.sh:961–967` encodes ME 15 in both named
   cases. Preserve those inputs as controls. Add the intended swap (SH 16, MB 0,
   ME 31) and wrap (SH 0, MB 28, ME 3). Check the encoded fields independently.
   For input `ABCDEF01`, require `EF01ABCD` and `A0000001` respectively. Test the
   record form with SO clear, checking both CR0 LT via `mfcr` and an immediate
   taken `blt` in separate runs. Require both JIT and interpreter to match the
   explicit answers. Correct the fixture even if the engine already passes.
2. **Click after motion, small.** `src/adb.cpp:1796,2029` consumes button edges while
   draining movement. `src/machine/tests/test_edge_release_over_adb.cpp:127`
   protects movement. Add a packet trace for a 600 × 400 relative move and a tap
   in one tick at both packet widths. Require one click at the destination, no
   intermediate drag and a genuine held drag that still works. Separate hardware
   ADB and HLE. USB cannot establish this result. Avoid delaying every press.
3. **Fault and retry, medium.** `J/xlate-fast-hit-fixture.inc:3968` tests successful
   and read-only stores separately. Chain them without resetting registers. On
   `stwu` and `stwux` with source equal to base, require no update on fault, then
   one write of the old base and one advance after permission repair and resume.
   Count writes so a duplicate side effect cannot hide behind equal final bytes.

## CPU, memory and diagnostics

| Decision and effort | Local evidence, risk and next check |
|---|---|
| Try, medium · Ptolemy-Ports page reuse and UTM DMA | `J/content-reuse-fixture.inc:61–109,280` checks changed bytes and remaps. Add aliases, device writes after code, overlap and page straddles. Require new markers after the guest cache protocol. Count recompiles separately. A no-`icbi` run is observational. |
| Covered in part · MAME refill | The same fixture at 276–300 refuses stale keys and executes the remapped target. Only add small refill counters if identical mappings recompile often. Reject a blanket 603 policy. |
| Try, medium · POM68K deadlines | `jit-test/run-r1-r2-switches.py:290–319` checks segmented compilation. Trigger by guest exit index to avoid host timing noise. Compare registers and memory at interrupt and return. A skipped-poll control must fail. |
| Try, small · Dolphin register aliases and Honnaker carry model | `jit-test/run.sh:5422–27,5485` covers arithmetic and sticky flags. Cross r0, aliases, carry and record forms for addme/subfme and seeded adde/subfe chains. Use independent expected GPR, CA, OV, SO and CR0 values and retain any failing seed. |
| Defer, medium · Dolphin code publication | `J/ppc-jit-mem.cpp:3930,4065,4201` exercises far stubs, swapped accesses and faults. When patching changes, account for written and flushed intervals before execution. Omit a range only in the accounting control. |
| Covered · BookMac stops | `src/kpx_cpu/sheepshaver_glue_tests.cpp:4217–4260` covers nested and repeated quits. A small optional IRQ case should park a single stop until outer return. Repeated quit deliberately escalates. |
| Try, medium · SheepRazor diagnostics | `src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp:713,783`, `src/emul_op.cpp:4534` and `src/kpx_cpu/sheepshaver_glue.cpp:16676` already have stop paths. Child tests should identify the dispatch PC and skip a sentinel on invalid selectors. A valid VM fault must resume. Keep production defaults. |
| Covered in part · Darling and LoetLuemmel FP | `jit-test/run-scalar-fp-fused.py:122–137,184–208,355–365` covers signed ties and special flags. Ordinary exception mask `82020000` excludes FR (`40000`). Try a medium G4 comparison across sign, rounding and exactness before changing semantics. |
| Defer, medium · Centris | `jit-test/jit-codegen.json` already tests srawi/addze. A guest-pixel test adds value only if an independent image prediction catches reversed subtraction and the compiler cannot fold the workload. |
| Defer, medium · PsychoSync FP | `J/ppc-jit-fp-vec.cpp:232–258` already has cold NaN and guarded FPSCR paths. Require fallback frequency by rounding mode, lower code size and retired work, unchanged flags. |
| Defer census, reject sharing · Cemu and RPCS3 | `J/ppc-jit.cpp:8835,9050` tracks ranges and incoming chains. Large correctness risk from PC-relative exits. First measure duplicate bytes, then prove independent invalidation of twins and untouched holes. |
| Try, small · Xenia MMIO | `J/ppc-jit-mem.cpp:4763,4934–38` has parity and sparse mapping tests. Place devices around a 4 KiB guest boundary within one larger host page. Check address, byte order and exact callback count. Skip claims on incompatible hosts. |
| Defer, medium · FEX resident memory | `J/content-reuse-fixture.inc:116–125` measures occupied code. Only investigate granular release if dirty lookup pages persist across restarts. Measure extra faults and restart time. |
| Reject direct port · QEMU probes and flags | `J/ppc-jit.cpp:3152` observes block entry. There is no matching dynamic watch insertion here. If exit state diverges, compare normal and `NS_JIT_MAX_INSNS=1` at a common exit. The cap at 11694 is not single-stepping. |
| Defer, large · MAME Cuda scheduling | `src/include/dev_cuda.h:50,74,308–310` already skips some polling. Require measured idle pressure and preserve byte order, releases and tail latency under the bursts in `test_dev_cuda.cpp:1147`. |

## Input, display, app and builds

| Decision and effort | Local evidence, risk and next check |
|---|---|
| Try, small · Korkman focus | `src/SDL/video_sdl3.cpp:7714` clears grab and button state. Hold Shift through focus loss and release elsewhere. Require one release and lowercase next input. SDL may already handle this. Avoid X11-specific changes. |
| Try, medium · international typing | `App/core/src/mcp/gestures.rs:443` validates strings and `tools.rs:1632–55` paces keys. Compare 5, 15 and 30 ms independently of German/US layout. Require saved bytes and no stuck modifier. Unsupported strings must emit nothing. |
| Try, medium · PocketBasilisk cancel | `App/core/src/mcp/control.rs:218–239` compensates key-down. Use existing authorized edges for Command-period. Require foreground cancellation and releases, human takeover abort and timeout on a stalled guest. Avoid wrong-target cancellation and new listeners. |
| Defer, large · Dock shortcuts | `App/src-tauri/src/supervisor.rs:2816` holds leases. `App/core/src/mcp/consent.rs:164` gates app verbs independently. Require one live authorized owner, no second writable attachment and refusal of stale or ambiguous targets. |
| Try, small · OpenEmu launch twice | `App/src-tauri/src/main.rs:948–959` and `main_tests.rs:7492` cover pending opens. Open one machine twice during startup, require one PID, clean quit and lease reacquisition. |
| Try, medium · VirtualBuddy drop | `App/src/main.ts:769` highlights on hover. `App/src/library/media-modals.ts:787–806` previews then commits. Switch targets, cancel and require zero writes. An explicit eligible drop must publish both forks exactly once. Preserve running-disk exclusions. |
| Try, medium · cursor latency | `src/adb.cpp:1792` samples polls and `src/SDL/video_sdl3.cpp:7211` publishes cursor-only updates. Require a visible cursor witness, since a host cursor can be absent from guest pixels. Measure idle and animated p50/p95 by pointer mode. |
| Reject sampling · cat7 redraw | `src/SDL/video_sdl3.cpp:10001,10188` has dirty spans and frame skip. Extend `test_ati_scanout.cpp:318` with all eight row phases and a single-refresh transient at frame skip 1. Loss or extra delay defeats the saving. |
| Try, medium · GL timings | `e2e/run_host_opengl_pixel.py:115,248` checks finish/flush and `tools/guest-testbench/opengl_texture_probe.h:74` has a subimage fixture. Compare equal-work upload, draw and readback batches with identical sync, pixels and zero rejects. Async work can skew attribution. |
| Defer, large · Granny Smith reuse | `src/opengl_spike/opengl/gl_context.cpp:2456–88` covers bind, update and deletion. Require measured redundant resolves first. Exercise mutation and deletion/rebind to exclude stale textures. |
| Try, medium · Ptolemy clip | `test_dev_ati_rage128_probe.cpp:8473,12709` uses left 10 for one case and left 1 for 2D copy. Compare textured triangles at left 11 and 10 using the FIFO. Check outside pixels and a trailing marker. |
| Defer, medium · GLU contours | `src/opengl_spike/opengl/gl_context.cpp:1902` dispatches GL. Establish the guest tessellator first. Require reordered contours to preserve holes and empty contours to add no fill. Avoid blaming the renderer for guest behavior. |
| Reject XNU port · desktop detection | `e2e/tests/test_finder_open_reissue.py:99–101` rejects unknown roles. Keep a negative control proving unknown layouts cannot qualify as Finder. |
| Try, small · Retro68 dependencies | `tools/guest-tools-launcher/CMakeLists.txt:8–24` and `tools/unclassic/applications/mac/CMakeLists.txt:7–22` flatten inputs. Edit nested menus and icons alone, require incremental and clean resource forks to match and no Rez on unchanged rebuild. Keep compatibility until proven. |
| Try, small · Cavalieri timing | `e2e/README.md:1304` documents launch MAD. Extend only to fixed QuickDraw work with the pixel control in `tools/qd-baseline-probe/qd_baseline_probe.c:145`. Preserve raw timings and distinguish paired differences from median absolute deviation. Keep gates unchanged. |

## Media, devices and transport

Paths starting `test_dev_` here and above are under `src/machine/tests/`.

| Decision and effort | Local evidence, risk and next check |
|---|---|
| Try, small · cat7 media geometry | `src/sony.cpp:306–307,353–358,531–552` advertises MFM and a single 2,880-sector format. A capability list alone cannot prove the inserted medium is misread. Test synthetic 400/800 KiB and 720/1,440 KiB media, actual guest reads and Status 6/10, including output bounds. Preserve intentional short-image expansion and never format originals. |
| Try, small · Infinite Mac and mihaip preload | `tools/tests/test_extract_hfsplus_resource.py:150–163` already rejects wrong types, duplicates and malformed maps. Add two types with the same ID. Require distinct expected bytes and unchanged input, then compare normal and preload only if the guest path exists. Defer a field browser until a real diagnostic needs it. |
| Try, medium · Okapia | `App/core/src/hfs_classic.rs:745` checks extent bounds. This cannot certify catalog consistency. Feed separate HFS and HFS+ fixtures for a bad extent, damaged catalog and unavailable check. Report unsupported and silent failures separately from clean. Defer a complete filesystem checker. |
| Try, medium · AfterTalk metadata | `App/core/src/staging_ops.rs:447,475,543` inspects both forks. Test a synthetic file through preview and import with distinct bytes, dates, Finder flags and type/creator. Check preservation only for fields the format promises. Defer adding new archive formats. |
| Try, medium · multicast and restart | `src/ether.cpp:91` allocates nodes, but `src/machine/pk_device_tree.cpp:410` also embeds the guest driver. Verify which runs. Trace joins and leaves across `src/Unix/machine_restart.cpp:1477` with active traffic. Require no stale callbacks and successful post-restart delivery. Avoid a fixed pool unless deferred heap reentry is observed. |
| Try, medium · Snow VDE and mac-phoenix TCP | `e2e/run_net_vde_922.py:118,303,421` already checks AppleTalk echo around restart. `tools/tests/test-vde-guest-recovery.sh` targets 8.6. For 9.2.2 compare sync and async TCP across isolated link loss without restarting. Require one completion per request, correct nonce and guest notifier return. Distinguish reconnectable transports from URLs requiring restart. |
| Defer, medium · AfterTalk SLP | The AppleTalk echo above cannot establish IP service discovery. Only pursue with a Network Browser use case. On an isolated segment, count discovery replies, visible listings and actual connections separately. Never infer one from another. |
| Try, medium · serial cancellation and MIDI | `src/machine/tests/check_serial_unix_open_test.py:1504–1538` covers blocked workers and cancellation controls. Add two synthetic PTYs at MIDI pacing. Cancel one direction under backpressure. Check port isolation and the first reopened byte. Defer USB adapter work until hardware is available. |
| Try, small · AppleBridge framing | `App/core/src/rpc_client.rs:2051,2122` uses exact reads. The donor text-delimiter bug does not map directly. With a binary fixture split at every boundary, require CR, LF and zero preservation, two coalesced replies aligned and prompt EOF. No protocol change. |
| Covered in part · Snow transfer phases | `test_dev_atapi_dma.cpp:233–294` already verifies a 6,144-byte read into two 4,096-byte descriptors, residuals of 0 and 2,048, one completion and a short inquiry. Only add an uneven descriptor crossing the phase boundary if distinct. Require one completion and exact per-descriptor residuals. Avoid importing SCSI semantics. |
| Covered in part · DingusPPC PCI | `test_dev_pci_config.cpp:102–138,176–179,225–232,324` covers reset, absent devices, lane reads and partial writes. Small optional test for byte/word writes to a writable register with masked fields and unchanged neighbors. Stay within local register contracts. |
