# Finder launch controls on 29 December 2026

Supplement to the [migration ledger](FINDER-AUTOMATION-INVENTORY.md)
for #309 and #310. Each comparison tests one launch step. A missing
Open must prevent the expected outcome even if a previous window or
boot looked correct. The controls ran in temporary wrappers outside
the checkout. No guest media or captures are included.

## Restart and input controls

These tests used the engine and runners at `f6d99627c` (engine SHA-256
prefix `8bae6810eb20`), private `disk-apps-922` clones and fresh TestOut
disks. Mac OS 9.2.2, v02.28, `newworld-native-product-v0228`, native
shared memory, VNC disabled and no Guest Agent. VM started on boot zero.
After an authentic CUDA Reset in the same process the state line again
said guest-controlled. The first boot's VM shadow marker cannot establish
that VM started on boot one. The multicast Finder reader reported
`unsupported-context` for VM policy after Restart. Input UX did not sample
Finder memory.

A local wrapper intercepted `finder._send_key` inside `dispatch_open` on
the target TestOut child. Each negative arm suppressed only Command-O
at the named step, keeping the real navigation, focus checks, typing,
timeouts and independent outcome checks. The host exceeded the load
threshold. These are functional controls only.

* [Multicast](../../SheepShaver/e2e/run_net_vde_recovery_922.py),
  `--mode multicast-restart`. The normal run matched the guest journal
  to both peers' join and leave challenges across Restart. The restart
  burst produced no stale callbacks. GMAC activity and authentic powerdown
  passed.
* [Input UX](../../SheepShaver/e2e/run_input_ux_922.py),
  `--mode kbd-restart-207`. The normal journal confirmed Abc, Def and
  Ghi, dual Control release and relative motion across Restart. Both
  launches showed KbdRestart207 and the guest powered down cleanly.
  This used the US Roman layout.

| Step withheld | Outcome |
| --- | --- |
| OtNetRecoveryProbe before Restart | DHCP succeeded. No join or leave. Peer zero timed out with exit 4 before Restart. |
| OtNetRecoveryProbe after Restart | Peer zero recorded both join and leave. Peer one saw DHCP but timed out with exit 4 and no join or leave. |
| InputUx after Restart | The first KbdRestart207 window did not satisfy the new 30-second wait. The final snapshot showed Finder at TestOut. |
| InputUx before Restart | The 30-second KbdRestart207 wait expired at Finder, TestOut. The runner did not reach Restart. |

The initial keyboard attempt before Restart timed out in
`finder_dispatch_InputUx` before reaching the drop. Only the fresh
retry above logged the suppressed chord. The negative runs did not
certify shutdown. The multicast failures came from the peer check,
not an acknowledgement of the launch by Finder.

### Alert capture

On the same Input UX fixture, `--mode alert-capture` passed both guest
journals and the foreground and background checks. Withholding the
InputUx Open after launching BgDialog left Finder at TestOut. The
InputUxGame wait timed out after 30 seconds. Separately, withholding
the final BgDialog reactivation left the already running dialog in
the APP log. That did not satisfy the 20-second foreground owner and
dialog wait. The last snapshot again showed Finder at TestOut.

### Cursor launch

Input UX `--mode cursor-latency` with the hardware cursor option off
reached CursorLatencyProbe and recorded absolute and relative batches
on idle and animated desktops. The guest powered down cleanly. Dropping
the InputUx Open left Finder at TestOut and the 30-second probe window
wait expired before the batches. This comparison tests launch only.

### OldWorld keyboard

[Guest layout fidelity](../../SheepShaver/e2e/run_guest_layout_fidelity.py)
at `f6d99627c` used direct test prefs, Mac OS 8.6, ROM v1.1, two private
`macos86_fresh.dsk` clones and native ADB via shared memory. VNC was
disabled. Both boots reported hybrid policy outside NewWorld scope.
There was no runtime VM state receipt. VM start is unmeasured.

Normal input opened Keyboard. After clean shutdown the stopped disk
showed new folder suffixes y and z for the same ADB key, plus x and
composed é. This does not identify the active KCHR. In the control the
console discarded all three Keyboard Command-O requests inside UIDump's
`finder_open`. Control Panels remained visible. The final snapshot
lacked a qualified foreground owner and raised `OPEN-UNMEASURED` before
the layout change.

## Timed workload setup controls (#310)

On 2026-12-29 at `f6d99627c` (engine SHA-256 prefix `8bae6810eb20`),
a local wrapper ran [run_bench_suite.py](../../SheepShaver/e2e/run_bench_suite.py)
with `--display published`. It retained `attach_rpc`, `launch` and `quit`
from each journey, omitted the export verifier and passed
`--vncserver false`. Each shared-slot boot used a fresh private system
clone, the native shared-memory console and no Finder selection sampling.
The negative arms returned from `finder._send_key` only for the specified
`super-o` inside `_dispatch`. Typing, focus checks and waits ran unchanged.
Run IDs below omit the common `20261229-` prefix.

### iMovie

`disk-bench-apps`, `newworld-e2e-v0228`, standard display, 1024 by 768,
ADB mouse. Normal run `121454.2513` opened `untitled` and two successive
iMovie folders. The window pointer changed from `0x00913150` to
`0x00913200` despite the unchanged title. The APP log showed iMovie
with Main at tick 3157. The native project frame (SHA-256 prefix
`5fd2744f375c`) showed Fixture.dv on the timeline and color bars in
the preview. Cmd-Q returned to Finder and guest powerdown completed.

* Dropping the child folder Open (`121746.13204`) left Finder at the
  original iMovie pointer (`0x009130e0`). The `finder_open_iMovie` wait
  expired before application dispatch.
* Dropping the application Open (`121559.7103`) timed out at
  `imovie_Main` after 45 seconds. The failure snapshot showed the
  iMovie folder in front. The result reported an unknown adapter and
  lacked an archived boot log. The run directory recorded in the lease
  independently showed the standard display, VM start and Finder at
  the child pointer (`0x00911dd0`).

The failed launch exposed a gap in
[app_runner](../../SheepShaver/e2e/sse2e/app_runner.py). Closing a
failed session before reading its log can release the slot and prevent
the lease-checked read. The runner now reads the log while the session
is still bound and closes it in cleanup. A pre-termination log is
diagnostic only. It cannot certify shutdown.

Run `122154.29394` repeated the dropped application Open with only the
updated app_runner module on the same base. It still failed at the
45-second wait. The archived log and result now identified the standard
display and guest-controlled VM start. The
[regression test](../../SheepShaver/e2e/tests/test_app_runner.py)
makes a late read fail and leaves a foreign boot at the fallback path.

### CINEBENCH 2003

`disk-bench-clean` with `disc-bench-cinebench`,
`newworld-native-product-v0228`, Rage 128, 640 by 480.
[launch_cinebench](../../SheepShaver/e2e/run_cinebench_ab.py) opened
ClassicBench and its CINEBENCH 2003 folder before typing `cine`.
Normal run `121855.17774` recorded CINEBENCH 2003 with Untitled 1 at
tick 2642. OCR found “Start all tests” in the native frame (SHA-256
prefix `68584f5ae859`). Cmd-Q restored Finder, the menu bar and Trash.
Guest powerdown completed.

Dropping the application Open (`121956.21154`) exhausted the 60-second
OCR wait. The final frame (`42c1935ba2a9`) still showed Finder with
the CINEBENCH 2003 icon highlighted. The APP log never reported
CINEBENCH 2003 in front.

### Scope

All five boots reported Mac OS 9.2.2, ROM v02.28 and guest-controlled
VM started. All five load monitors reported `INVADED`. These checks
cover launch and refusal only. Export, rendering, separate A/B runner
ownership and performance remain unmeasured here.

## Native installer Finder controls (#309)

On 2026-12-29 the non-packaged [native ATAPI runner](https://github.com/khawkins98/SheepStation/blob/f6d99627c/SheepShaver/e2e/run_native_atapi_install.py#L2259)
at `f6d99627c` used `newworld-native-atapi-922-v0228`, the Universal
`iso-922` (SHA-256 prefix `ba65d1ec2d6a`) and a fresh blank 2 GiB ATA
target per boot. The engine (`8bae6810eb20`) recorded v02.28, SYSV 0922,
and guest-controlled policy. The installer emitted neither runtime
VM state nor a VM start receipt.
The runner used private native NVRAM, host input lockout, RPC input
and 640 by 480 shared-memory captures. Clipboard and ExtFS were disabled.
No Guest Tools. The slot printed `vncserver=1`. The
[retired preference](../../SheepShaver/src/prefs_items.cpp) is ignored
and no VNC service or client participated.

A local wrapper at [the installer helper](https://github.com/khawkins98/SheepStation/blob/f6d99627c/SheepShaver/e2e/run_siliconsheep_install.py#L787)
forwarded typing but suppressed every `key("super-o")`, with the original
three 10-second attempts. On `AcceptanceError` it captured the guest and
repeated the call with the original console. Counts below are actual drops
at the console boundary. UIDump's `opensSent` alone counts requests.
The stock calls run outside `foreground_snapshots()`. Each failed with
`OPEN-UNMEASURED` because no qualified owner was available.

| Runner line and requested item | Drops | Last failed tick | First successful UIDump tick | Independent evidence after one real Open |
|---|---:|---:|---:|---|
| 2259 Utilities | 3 | 4412 | 4616 | Finder Utilities at 4590, folder icons |
| 2261 Drive Setup | 3 | 7071 | 7280 | Drive Setup at 7265, ATAPI CD and uninitialized ATA rows |
| 2490 Mac OS Install | 3 | 10669 | 11131 | Install Macintosh Software at 11113, Welcome and Continue |

Each failure left the parent visible, respectively Mac OS 9.2.2, Utilities
and Mac OS 9.2.2. A nonblocking AppleTalk warning remained on screen.
The normal calls returned the expected front titles, corroborated by
`[APP]` and guest-only pixels. The runner initialized only its private
target. The wrapper deliberately stopped before license or copy
(runner exit 4, cleanup TERM 143). This measures launches only. The shared
host exceeded the load threshold and provides no timing evidence.

### Foreground opt-in probe

On a second private boot, adding `NS_UI_FOREGROUND_SNAPSHOT=1` and
`uidump.foreground_snapshots()` around these same calls failed before
Utilities Open. Finder's CD window existed but `[READY] desktop settled`
had not fired. The first request raised `CensusUnmeasured` with
`no-idle-provider` and the slot missed its READY expectation.

On a third private boot, the wrapper waited for that log marker before
the first guarded request (60-second bound). The calls now dispatched
one Open apiece and only observed on subsequent attempts. Suppression
left the qualified Finder in control and returned `OPEN-NOT-ACTED`.
For Utilities, Drive Setup and Mac OS Install respectively, rejection
ticks were 3800, 5826 and 8942. Real Opens yielded the same front titles
at 4009, 6048 and 9413, after matching `[APP]` events at 3983, 6032 and
9397. This probe did not change production defaults. Neither arm covers
the 9.2.1 diagnostic at line 713, packaged relaunch, optical reinsertion,
stale titles or selection identity.

## Private Python transfer comparisons for #309

On 2026-12-29 the Python runners and engine came from `f6d99627c`
(engine SHA-256 prefix `8bae6810eb20`). The existing packaged SheepStation
acceptance executable had prefix `2de40a8ce8df`. Each arm used a fresh
private library and import of `macos922-import-source.dsk`, the packaged
NewWorld profile, 256 MiB, Mac OS 9.2.2, ROM v02.28 and guest-controlled
VM. VM started on the initial boot. After Restart only guest-controlled
state was confirmed. The runners used foreground UIDump and native shared-memory input
(`NS_E2E_CONSOLE_TRANSPORT=shm`, VNC disabled) without Guest Agent queries.
These are functional comparisons on a busy host. No timing claim.

For a negative arm, wrap the console only at the named target in
`run_siliconsheep_install.finder_open_and_wait`. Forward all operations
except `key("super-o")`, including selection and fresh focus checks.
Drop every attempt for that target. The helper records attempts at the
proxy boundary. Those counts do not prove delivery. The comparison tests
failure when the expected window never appears, leaving unrelated modals
and pre-existing windows outside its scope.

### ExtFS

[`run_siliconsheep_shared_folder.py`](../../SheepShaver/e2e/run_siliconsheep_shared_folder.py)
went through `OpenLedger.open` for the volume and `open_journey_document`
for both files. All six Opens passed without reissue or sibling recovery.
Finder opened Unix, then `host523.txt`. The guest duplicated and renamed
the file, opened `guest523.txt`, restarted and opened it again. The source
and copy each held 4,005 identical bytes (SHA-256 prefix `4f9c02d83a9a`)
after authentic powerdown. Disconnect passed.

Dropping the single Open of `host523.txt` at `first-boot-source` failed
with `OPEN-NOT-ACTED` after three observations (guest ticks 3128 to
4920 in `artifacts/open-attempts.json`). Finder retained ownership
with only Unix and Desktop visible. No copy appeared.

### Imported removable ATA

[`run_siliconsheep_exchange_disk.py`](../../SheepShaver/e2e/run_siliconsheep_exchange_disk.py)
used `--attachment imported` with a fresh 64 MiB HFS fixture named
`Portable Work`. The harness kept hfsutils state private and disabled
native mounts. The generated HFS+ Exchange Disk and its host transfer
API remain unmeasured by this comparison.

The normal arm opened the volume and `host525.txt` in the guest.
Finder duplicated the file. The ATA ledger confirmed guest eject.
After Restart, Finder reopened the reinserted volume. Following authentic
powerdown, the runner read both `host525.txt` and `host525.txt copy`
from the stopped image and matched the original 4,073 data-fork bytes
(SHA-256 prefix `be950b11c35b`). Disconnect and reuse passed.

Dropping the single Open of `host525.txt` failed with `OPEN-NOT-ACTED`
after three observations (guest ticks 1708 to 3512 in the runner error).
Finder retained ownership with only Portable Work and Desktop visible.
The runner stopped before Duplicate.
