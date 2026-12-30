# Finder launch qualification, 29 December 2026

These final comparisons supplement the [migration ledger](FINDER-AUTOMATION-INVENTORY.md)
and [earlier controls](FINDER-LAUNCH-CONTROLS.md). They test whether each
caller distinguishes real input from a missing Open. A setup pass requires
independent evidence such as a guest window, pixel check or journal.
Where a separate failure prevented the normal outcome, both results
are recorded. Host load excludes performance claims.
The separate 9.2.1 installer diagnostic in the earlier controls
remains unmeasured. The 9.2.2 results do not cover it.

## Packaged Python Finder launch comparisons (#309)

On 29 December 2026 the runners at `97f8de3d5` used engine SHA-256 prefix
`8bae6810eb20` and the existing packaged acceptance CLI `2de40a8ce8df`.
Each boot used a private packaged NewWorld library, 256 MiB,
640 by 480, Mac OS 9.2.2, ROM v02.28,
native shared memory, RPC input, VNC disabled and no Guest Agent.
Temporary wrappers dropped only Command-O at the console boundary for
the named target, keeping selection, focus checks and the three original
10-second observation budgets. A rejection was followed by the real
call on the same guest. Host load excludes timing claims.

### Generated HFS+ Exchange

[Exchange](../../SheepShaver/e2e/run_siliconsheep_exchange_disk.py)
used a fresh `native-separate-v1` import of
`macos922-import-source.dsk`. After qualification
the packaged CLI created an empty 256 MiB Exchange Disk. A local driver
used the runner's `launch_to_finder`, content indexing wait, Desktop
focus and foreground UIDump volume Open. Guest-controlled VM started
on both boots. One dropped Open left only Desktop visible through
three observations (ticks 5709 to 7494), yielding `OPEN-NOT-ACTED`.
With normal input Finder logged NewSheep Exchange at tick 7785.
The guest frame showed 0 items and 249.8 MB available. Both boots
powered down authentically.

The [file import](../../SheepStation/core/src/vm/exchange.rs) would
call [hfs_mount](../../SheepStation/core/src/volumes.rs) on the host.
That step, export and native stopped-image inspection were excluded.
The `host525.txt` Open uses the same foreground helper and expected
document title on the [imported ATA path](FINDER-LAUNCH-CONTROLS.md#imported-removable-ata).
This covers the Finder call only. The [offline refusal
test](../../SheepShaver/e2e/tests/test_finder_launch_refusals.py)
uses NewSheep Exchange as the parent and checks for lost ownership
both before and after typing.

### Runtime optical

The [optical runner](../../SheepShaver/e2e/run_siliconsheep_optical.py)
on the same import medium reached Finder. The separate `insert-optical`
CLI process failed with `RPC read: failed to fill whole buffer` before
Finder dispatch. The managed console belonged to Python. The engine
[checks peer ownership](../../SheepShaver/src/Unix/rpc_server.cpp)
for every method.

On a new private import the console owner invoked the existing
[`volumes.optical_insert`](../../SheepShaver/e2e/sse2e/volumes.py)
directly with `iso-922` (SHA-256 prefix `ba65d1ec2d6a`). The RPC
reported generation 1 and the engine acknowledged insertion. Both boots
reported guest-controlled VM start. The original plain UIDump call for
Mac OS Install exhausted three dropped Opens at tick 5143. Its final
snapshot lacked a qualified foreground owner (`OPEN-UNMEASURED`).
The guest frame still showed Finder and the CD window. Real input
reached Install Macintosh Software at tick 5560 with Welcome and
Continue visible. Quit restored Finder and guest powerdown passed.
The comparison checked unchanged source and ISO hashes. It did not
exercise profile persistence or optical ejection.

### Installer relaunch

The [installer](../../SheepShaver/e2e/run_siliconsheep_install.py)
with `--inspect-installer`, `iso-922` and `legacy-combined-v1` created
a blank 2 GiB target. Packaged NewWorld preflight rejected
`APM partition 7: unexpected volume signature 0x0000` before guest boot.
This leaves the initializer, fresh combined install and post-copy
optical reinsertion unmeasured.

For the Finder comparison a temporary driver used the same packaged
topology with `targetDiskMode=existing` and a private empty 1 GiB HFS
file formatted by `hformat`. It waited for READY instead of initializing,
powered down and relaunched. Both boots reported guest-controlled policy
without a runtime VM state or start receipt. To exercise the conditional
volume Open the driver closed the front Mac OS 9.2.2 window and verified
its absence before returning to the runner.

Each plain UIDump call exhausted three dropped Opens with
`OPEN-UNMEASURED`. The volume wait ended at tick 3306 with only Desktop
visible. The application wait ended at 6007 with the volume still open.
On real inputs the APP log showed Mac OS 9.2.2 at 3495 and Install
Macintosh Software at 6462. The runner stopped at the Welcome screen
before license or copy. Both boots powered down authentically. The
plain waits do not exclude an already open namesake.

### Packaged follow-up (#325)

On 29 December 2026 the following runs used engine `97fbcbd6b64c` built
from `f2e77b6c1`, private packaged libraries, Mac OS 9.2.2, ROM v02.28,
256 MiB and the native shared-memory console. All used guest-controlled
VM policy. The installed images reported VM start. The installer reported
policy only. Host load excludes timing claims.

* `run_siliconsheep_install.py --inspect-installer` with CLI `ff6571c54b94`
  initialized a blank 2 GiB target on the combined disk, powered down,
  relaunched and reached Install Macintosh Software with Continue enabled.
  Preflight allows the declared final writable target during installer
  boot only when its whole extent is zero. Nonempty and truncated
  targets with missing signatures still fail.
* `run_siliconsheep_optical.py` with CLI `d6cd718ca2d4` imported
  `macos922-import-source.dsk`. An unrelated process received
  `RPC_MESSAGE_FAILURE` on Get Stats. The owner inserted `iso-922`
  through the packaged CLI. A prior experiment handing the writer
  descriptor to the child failed because Darwin reported the child as
  the peer. The owner now writes each request and the CLI reads the
  engine reply. The guest launched Mac OS Install, powered down, then
  read 158 blocks from retained media on the next boot. Guest ejection
  preceded host reconciliation. Desktop region distance returned to
  zero, the profile remained clear after powerdown and both source
  hashes stayed unchanged.
* A separate existing-target control with that CLI used a private copy
  of the installed HFS partition from the same import medium, grafted
  alongside the installer. Mark as Installed swapped the partition
  roles. The installed-target portion of the combined runner opened
  the reinserted installer, observed the guest eject count rise from
  zero to one and measured desktop restoration of 1.0 before clearing
  the drive. The profile stayed clear through powerdown. This control
  omitted the absent Setup Assistant and stopped before the two Restart
  cycles. No license was accepted. A full fresh OS copy and reinsertion
  on that same newly installed disk remain unmeasured.

## Legacy launchers

The comparisons below used the native shared-memory console, no VNC or
Guest Agent, and private disk clones. Both OldWorld fixtures reported
hybrid policy outside NewWorld scope without runtime VM state. No VM
start claim. The engine at `97f8de3d5` had SHA-256 prefix `8bae6810eb20`.

### CarbonLib image

[run_carbonlib_install.py](https://github.com/khawkins98/SheepStation/blob/88e7e884a/SheepShaver/e2e/run_carbonlib_install.py)
used direct test prefs, ROM v1.1, Mac OS 9.0.4 and separate private
`macos9_fresh.dsk` and `e2e-apps.dsk` copies. Withholding Command-O in
`finder.dispatch_open` after typing CarbonLib left Finder at E2E Apps.
The 50-second panel wait expired. Normal Open logged CarbonLib 1.6.smi
with Software License Agreement at tick 1474. The live Agree button
passed the owner, window pointer and actionability checks. The wrapper
stopped there before accepting terms.

The [offline installer controls](https://github.com/khawkins98/SheepStation/blob/88e7e884a/SheepShaver/e2e/tests/test_finder_launch_refusals.py)
reject a modal at either launch, including the later Apple SW Install
step. [Panel tests](https://github.com/khawkins98/SheepStation/blob/88e7e884a/SheepShaver/e2e/tests/test_carbonlib_install.py)
reject stale events and mismatched pointers. The custom installer panel
and a new installation remain unmeasured. As a separate fixture check,
read-only `machfs` inspection of a stopped copy of
`e2e-macos9-workload-boot.dsk` found CarbonLib in System Folder/Extensions.
Both forks matched the [1.6 reference](../../SheepShaver/e2e/run_fractal_carbon_workload.py)
(SHA-256 prefixes `839c4b7a1c07` and `ef70f7af5477`). Neither fork matched
on the clean system at the license boundary. The configured workload
master was never booted writable.

### AppleTalk

[vde_guest_ui.py](../../SheepShaver/e2e/vde_guest_ui.py) used
`oracle-86-cfm-watch`, ROM v1.1, `macos86_fresh.dsk`, Mac OS 8.6
and the 800 by 600 layout. The initial shell wait expired despite a
Finder idle marker. Another preliminary wrapper failed before dispatch.
Neither counted as a dropped Open.

The revised launcher waits for a PID from its own lease and for first
idle. The UI client requires the Finder desktop and File and Special
menus before typing. In the paired trial the normal guest opened
AppleTalk. The private peer observed one 60-byte AppleShare lookup
before and one after switch replacement. The inbound echo reached
`guest-driver-returned`. The control dropped only the final AppleTalk
Command-O. The 25-second window wait expired before the popup or peer
trigger. Termination during the Chooser search is intentional and
provides no guest shutdown evidence.

The paired trial used the revised startup path before final cleanup
and readiness hardening. The production Make target
`make -C SheepShaver test-vde-guest-recovery` on `78c1ecd8c` rebuilt
the engine after #321 (SHA-256 prefix `6170e7a09698`). Run
`135629.85408` passed host reconnect and guest recovery, including
the 60-byte echo at tick 3466. Its external load sampler failed to
start. No timing data from that run is used. A second production run
passed both checks again with the guest driver returning the 60-byte
echo at tick 3342. Its load sampler reported `INVADED`.

## Additional benchmark setup

The [suite](../../SheepShaver/e2e/run_bench_suite.py) at `97f8de3d5`
used engine `8bae6810eb20`, Mac OS 9.2.2, ROM v02.28, guest-controlled VM
started, private clones, native shared memory and `--display published`.
VNC and Finder memory sampling were disabled. No Guest Agent.
Each comparison kept attach, launch and quit, omitting later workload
steps and their verifiers. Fractal renders on launch, so its complete
render and canvas check ran. A temporary wrapper discarded only
`super-o` directly inside the application dispatch in `finder._dispatch`.
It recorded the attempted chord. All normal arms powered down cleanly.

The first four pairs used Rage 128 and `newworld-native-product-v0228`.
Fractal used Standard Display and `newworld-e2e-v0228`.

| Suite workload and media | Normal evidence | Missing application Open |
| --- | --- | --- |
| Speedometer, disk-bench-clean and disc-bench-speedometer | Speedometer 4.02 splash then Hardware Information in APP records | The 45-second speedometer_launch wait expired. An initial attempt expired before dispatch and was excluded. |
| MacBench, disk-bench-macbench5 and disc-macbench5 | MacBench 5.0 menu and Current System in the captured frame | No application event. The MacBench launch wait expired. |
| iTunes, disk-bench-apps and disc-bench-itunes | iTunes window and library capture | No application event. The iTunes launch wait expired. |
| Photoshop, disk-ata-921-photoshop and disc-bench-photoshop | Adobe Photoshop 7.0 APP record and Color Settings OCR | The Color Settings wait expired with `UNMEASURED` (exit 4). |
| Fractal, disk-apps-922 with staged FractalCarbon media | Render title and expected canvas digest | The render wait expired. |

The Photoshop asset name is historical. The boot log reported
`osVersion=0x0922`. This is separate from the [VM-off refusal](FINDER-AUTOMATION-INVENTORY.md#workflows-with-open).
The [CINEBENCH suite pair](FINDER-LAUNCH-CONTROLS.md#cinebench-2003)
also covers the Finder action in [the standalone driver](../../SheepShaver/e2e/run_cinebench_ab.py).
Both call `launch_cinebench` and check for the same two OCR strings.
The standalone caller saves intermediate images and waits 45 seconds
instead of 60. Its lease replacement has a [separate refusal test](../../SheepShaver/e2e/tests/test_cinebench_lease.py).
No A/B timing, lease overhead or export result is inferred.

## Quake III launch checks

On 29 December 2026 [run_quake3_demo.py](../../SheepShaver/e2e/run_quake3_demo.py)
at `97f8de3d5` ran on Mac OS 9.2.2, ROM v02.28, native shared memory,
VNC disabled, native NVRAM off, engine SHA-256 prefix `8bae6810eb20`.
Each shared boot used a fresh private clone. Host load excluded timing
claims. No Finder memory or Guest Agent queries ran. A temporary wrapper
logged the final MacQuake3 Command-O inside `finder._dispatch` and
discarded only that chord in the negative runs. Selection, focus checks,
timeouts and replay scoring ran unchanged. Run IDs omit `20261229-`.

### Hosted OpenGL

Both arms used SheepStation Display, `newworld-native-product-v0228`,
`--renderer host-opengl --display sheepstation --guest-vm off` and
the prepared #272 `quake3-hosted-gl.dsk` (SHA-256 prefix `2b355e123447`).
Offline inspection matched the hosted OpenGLLibrary and Apple backup
fork hashes in [the setup runner](../../SheepShaver/e2e/run_sheepstation_hosted_opengl.py).
The hybrid policy declined the disk's VM request.

Normal run `134119.14721` reached the post-dispatch swap threshold,
cleared the console and verified the echo. OCR read 1,346 frames for
`demo001`, all 12 scene tiles passed and the bridge recorded 9,626
swaps with zero rejections. Finder returned, DSErr was clean and
authentic guest powerdown completed.

The initial control (`134332.27290`) exhausted the selection deadline
before dispatch and is excluded from the dropped-key comparison.
Fresh run `134952.57220` suppressed Open. The post-dispatch log had
no MacQuake3 APP entry or hosted window swaps. The 75-second wait
for swap 1,024 returned `INCONCLUSIVE` (exit 4) before replay input.

### Stock Rage 128

The stock path used the canonical `quake3-installed.dsk` (SHA-256
prefix `3b63bc5f7ab9`), `newworld-ati-cursor-v0228`, guest-controlled
VM started and the Metal Rage 128 backend. The wrapper recorded the
existing log cursor from `finder.open_app` just before the chord.

Run `134504.35643` sent Open at the 3,314-line boundary. Neither a
MacQuake3 APP entry nor an ATI texture sample preceded it. MacQuake3
appeared at tick 4860 with a zero window pointer. Finder appeared at
4862. Subsequent ATI texture samples reached draw 256. The foreground
wait failed after ten attempts. The captured frame was black (all RGB
channel maxima zero).

Run `134747.47497` withheld Open at the 2,938-line boundary. No
MacQuake3 APP entry or ATI texture sample followed. Finder still
showed Quake 3 Demo. The same wait failed after 46 attempts.

The stock comparison distinguishes game startup from missing input.
Neither arm established a stable foreground owner or reached replay
scoring. A transient APP entry and texture sampling cannot certify
a visible game. The cause of the [stock black frame](../BENCHMARKS.md#quake-iii-arena-demo-on-the-ati-games-disk)
remains unresolved. The hosted path uses a different library, display,
VM setting and launch check.

## QuickDraw and W3 launch controls

On 29 December 2026 the [QuickDraw suite](../../SheepShaver/e2e/run_qd_accel_suite.py)
used `97f8de3d5`. The [W3 runner](../../SheepShaver/e2e/run_sheepstation_w3_qualification.py)
used the same base with this PR's reconnect change. Engine SHA-256 prefix
`8bae6810eb20`, profile `newworld-native-product-v0228`, Mac OS 9.2.2,
ROM v02.28, private `quake3-installed.dsk` clones and new TestOut disks
for the probes. Guest-controlled VM started on each initial boot.
The shared-memory console used RPC input with VNC, ExtFS and Finder
sampling disabled. No Guest Agent was needed. Host load excludes timing
claims.

The wrapper logged Command-O inside Finder dispatch, returning without
sending it only at the named step. Focus checks, selection and the
caller's outcome waits stayed intact. The probes were rebuilt with
the pinned Retro68 image. Run IDs omit the `20261229-` prefix.

* `prepare_symmetric_vm_off_seed`, Standard Display, 640 by 480.
  In `134051.13534` the Memory panel appeared and requestedOff changed
  from false to true before clean powerdown. This checks preparation
  only. In `134229.21786` withholding Memory Open left Control Panels
  visible. The 35-second memory-controls wait expired.
* `run_single_equivalence_case`, SheepStation Display acceleration on,
  640 by 480. In `134450.34068` QdAccelProbe (`1572616c46c9`) reported
  Ready, Done and Finder return at ticks 4087, 4390 and 4495. The stopped
  journal gave RGB24 `0x9779774f7ed5c71e` and raw32 `0xfbfe4e67020b8b72`.
  Withholding the application Open in `134638.43411` left Finder at
  TestOut and exhausted the Ready wait without a probe launch.
* W3 S5, `_run_s5_rollback_standard_leg`, Standard Display, 800 by 600.
  This isolated the stock launch on fresh stock clones, outside the
  hosted install and restore sequence. In `134853.51784` no debounced
  OpenGLStockProbe APP event appeared. After guest powerdown the new
  journal showed entry word zero, the NewSheep Virtual Display model,
  shared library 1 and software renderer 00020200. The runner passed
  those four checks. The probe (`7500f79a7ece`) wrote `stock=fail`
  because its own predicate requires the SheepStation,Display model.
  In `134954.57623` withholding Open still allowed a Finder observation
  and authentic powerdown. Reading the stopped TestOut disk failed for
  missing `opengl_stock.txt`, so neither observation could yield a pass.

### W3 S3 after Restart

The [reconnect test](../../SheepShaver/e2e/tests/test_w3_restart.py)
reproduced the previous driver's reuse of the first boot's console.
After the process identity and display generation checks, S3 now uses
a new console for both driver input and direct captures.

Both live arms used SheepStation Display with acceleration on at
800 by 600, and private native NVRAM from creator `2de40a8ce8df`.
Initial wrapper attempts missing a handoff or a canonical bundle path
were refused before boot. After Restart only guest-controlled state
was observed, with no second VM start receipt.

In `135050.61620`, QdAccelProbe showed Ready and Done at ticks 2655
and 2765, and again at 2602 and 2757 after the authentic CUDA reset.
The guest powered down and its stopped journal reported a passing
handshake. **The full S3 leg failed** in `assert_bit_exact_qd_oracle`.
The pixel digests matched the 640 by 480 pair of values above but
differed from the [W2 reference](SHEEPSTATION-DISPLAY-W2-2D.md)
of `0xd999066ab988a4e6` and `0x8277479055a4708a`. W2 used probe
`fe26b2a2ab33`. Although #313 added a 16-bit suite, the
[probe](../../SheepShaver/tools/qd-accel-probe/qd_accel_probe.c)
writes PIXEL_DIGEST before running that suite. See the [stage comparison](SHEEPSTATION-DISPLAY-W3-QUALIFICATION.md#stage-specific-pixel-checks-326) for the later resolution.

In `135244.70719` the first probe reached Done. Suppressing only the
second Open left Finder at TestOut in the APP log with no post-reset
probe event. The Ready wait expired after 46 attempts. Its final
snapshot was unavailable. The old Done could not establish
another launch.

For comparison, `run_single_equivalence_case` on Standard Display
at 800 by 600 (`135513.80007`, no Restart) passed with the same rebuilt
probe. The RGB24, raw32 and 16-bit (`0xf5f124acedc4bf58`) digests
matched the second S3 journal. This does not resolve the historical
difference. The reference constants remain unchanged.

### Scope of shared checks

* W3 S1 opens Mac OS Install with the same installer helper and
  Install Macintosh Software title as the [native installer](FINDER-LAUNCH-CONTROLS.md).
  Its installed desktop and S2 both use S3's QdAccelProbe driver.
  S2 launches ModeQualProbe through the display matrix's
  `launch_probe_interactive`. These comparisons cover the shared
  launches only, excluding installation, resize and reopen behavior.
* W3 S5 uses the hosted setup driver's `acknowledge_setup` check for
  Install and Restore. Its textured probe uses the pixel runner's
  dispatch-relative `await_bridge_exit`, journal and six-swap check.
  See [earlier controls](FINDER-AUTOMATION-INVENTORY.md#graphics-and-api-receipts)
  and the [setup mutations](../../SheepShaver/e2e/tests/test_probe_launch.py).
* W3 S4 only opens folders after snapshot restore. No application launch
  or snapshot restore claim here. The timed QuickDraw route uses
  `launch_qd_probe` with QdBaselineProbe. The
  [graphics controls](../../SheepShaver/e2e/tests/test_graphics_probe_controls.py)
  reject stale readiness and lost input without adding any sampling
  inside benchmark intervals.
