# App follow-up while macOS is locked, 8 December 2026

## Current result

**The shared-file deletion guard and corrected mount volume-reference read are
integrated.** Private builds with identical guard/probe bodies passed GUI
Save/close/reopen, readback after Restart and normal shutdown with exact host
bytes, using the experimental single-owner switch. Controlled deletion passed
seven cases on each of HFS Work and Unix with guest virtual memory On and again
with the guest's saved setting Off: **28 actual deletion cases**. These results
do not qualify the ordinary default driver path.

**The corrected ordinary default still fails.** Trial N reproduced Finder's
quit notice before any guest input on BF5, after the mount correction. Normal
shutdown timed out after 90 seconds and needed confirmed owned Force Stop.
The single-owner prototype remains off by default. A separate app opt-in
candidate is committed locally but is not included or live-validated here.

**Mouse experiments are held back.** The 8f candidate failed two title-bar drags.
The later 0b8 candidate moved only part of the requested distance and failed a
subsequent document double-click. Neither behavior change is integrated.
The fresh participant's input/recovery failure remains separate from the
successful informed storage cases.

Focused integrated checks passed: 35 Python tests (including 37 actual deletion
producer cases), 29 guest-probe host API tests and 27 native host integration
tests. The last complete code gate remains `0dac7094` (17/17). The newer
`dbbea755` full gate remains failed at 14/15; the repaired host fixture passing
27 tests does not turn that full gate into a pass. A fresh final branch package,
full applicable gate, plain JIT check and final ordinary/golden journeys remain
pending. The PR stays draft.

This follows the [overnight campaign](APP-OVERNIGHT-STRESS-2026-12-07.md).
The user authorized independent red-team review, further fixes and confirmation
checks while offline, then specifically requested Astra's design advice. The
desktop was locked during the investigations below. The user then unlocked it,
allowing the fresh trial recorded at the end of this report. No automated
unlock was attempted.

## Independent review

The storage reviewer found that keeping Unix at driver reference -63 while
supplementary disks use another reference is deliberate in the existing design.
The different references alone do not prove a missing update. A simple rebind
could send Unix requests to a block driver that does not own that drive.

The runtime reviewer found no new reproduced blocker in the reviewed memory,
event subscription, HID and resize paths. Focused offline checks passed: two
SystemInfo tests, ten CPU-snapshot tests, one actual subscription test and
24 frontend resize/screen tests. These checks do not qualify Shared Folder.

The reviewer ruled out two possible regressions: the current HID fix retains
quiet-NAK maintenance, and resolution tickets keep increasing across Restart,
so an old ticket cannot become current simply because the Mac restarted.
The existing RPC dispatcher still ignores ACK send/flush errors. That predates
this change; behavior under send failure remains unmeasured.

## Delaying the driver: what actually happened

Arm: `newworld-native-product-v0228`, installed universal Mac OS 9.2.2, v02.28
ROM, guest-controlled virtual memory started, 256 MB, Standard graphics. Engine
and native creator were pinned to the complete `c5dc32dc` package. The system
image, native NVRAM namespace and shared directory were fresh owned copies;
there was no Work Disk or remembered extra medium.

The only intended configuration change from the app-empty setup was
`NS_M18_DISK_CLASSIC_DELAY=180`. Explicit Classic arming stayed 1. The unit62
policy and its low-memory refusal handling were unchanged. The reviewed private
harness kept its hidden window, exact lease checks, 75-second observation window,
one explicit CPU44 snapshot/final frame and owned interrupted cleanup. It has
no Power or input path.

The final frame shows **The application "Finder" has unexpectedly quit**, with
the system and Unix icons. Before and after that frame, bound VolumeList replies
showed `driver_open=false`, zero backend volumes and refnum -63. The bound log
contained no supplementary install-complete record. The unit62 decision had
refused prospective Classic ownership with UT62 empty.

All 15 observation-window snapshots advanced. The final before/after checks
prevent an installation that happens between the first query and the frame
from being counted as a pre-install failure. Two negative mocks explicitly
cover that race. No normal shutdown was attempted or inferred; the test ended
through owned interruption and its launch custody settled.

Private run: `extfs-private-baseline/system-only-delayed-driver/runs/app-empty-1261762393e842a49e1bc9ae52403b85`.
Wrapper 6286, guest 6545, start 1796713725; final lease records interrupted exit.
Final PNG SHA-256:
`b86e897d9950f7b73173211575d24c878cc8c07cc521dc37ed28797b156699b5`.
Root viewed the preserved PNG bytes directly, rather than relying on an
unqualified preview. This is a guest-window frame, not a full-screen capture.
Harness SHA-256:
`3f626385ed5f7f8b7d9c586f2251fd2266a1bfe0738dfa8130eb0fc7583622d3`.
Eight adapted original mocks, two late-install negative controls and actual
profile-resolution checks passed before execution.

## Candidate design, not an implemented repair

Astra recommends testing **one disk driver at unit 62 before Unix is mounted**.
This preserves Unix's existing -63 reference and avoids opening a second copy of
the shared driver. It would also avoid editing drive/volume records after the
guest has started using them. The current NewWorld admission guard remains in
place until the candidate is independently tested.

There is relevant precedent, with a different memory model: the archived
[New Classic sharing PR](https://github.com/khawkins98/NewSheep/pull/3747)
reports Unix and a writable boot backend sharing unit62 on v02.28 with VM off,
exact file bytes and normal POWERDOWN. The
[runtime-volume PR](https://github.com/khawkins98/NewSheep/pull/3750) reports
Unix alongside flat/staged runtime disks and normal shutdown. These archived
results do not establish NewWorld with virtual memory running or same-PID
Restart. They support an experiment, not a product claim.

The candidate must check the actual unit entry, DCE, intended driver code and
Open result for the current boot before publishing Unix on a later independent
idle. A failed or partial installation must prevent another installation in
that generation. Restart must retire old guest addresses and revalidate the
new driver while retaining only eligible owned host handles.

Drive identity also matters. Unix and Work could share one driver reference;
that reference alone cannot prove which volume mounted. The archived sharing
receipt reports Unix on drive 2 but labels drive 1 as extfs_drive. Future checks
must identify Unix by its drive and filesystem ID, and each block volume by its
registered backend drive and matching guest volume record.

Offline checks need occupied slots, wrong Open results, nested idle, partial
registration, mixed queue order and stale Restart state. Headless checks then
need empty, startup-backed and runtime-attached Work disks, distinct file bytes,
actual Restart and normal POWERDOWN. Final acceptance still needs the ordinary
app: open a host file in Finder, save a guest file back to the host, use Work
alongside Unix, Restart, reopen both files and Shut Down normally.


## Other confirmation work proposed by Astra

These are test plans, not newly confirmed product bugs or implemented repairs.

- **Pointer:** on one identified guest window, move to a harmless folder without
  clicking. Compare the host target, committed USB reports, RawMouse, MTemp and
  advancing guest ticks. Then click without moving. Repeat with an immediate
  click and ordinary native input. The existing seven-pixel MTemp residual does
  not prove what Finder saw; the correction loop uses RawMouse. Fix only the
  first stage shown to diverge, then verify intentional dragging and button-up.
  A global delay or gain change is not justified yet.
- **Save filename:** use different short tokens for document text and filename.
  Capture the default filename, the selected field, its contents immediately
  after Paste, and the saved title. Keep the fixture clipboard value until the
  field is visible. Repeat on one and two Macs, addressing each by PID/window,
  plus a typed-name control. The original missing before-Return capture leaves
  an unchanged default, stale clipboard and wrong focus all possible.
- **Window title:** capture the visible app, each bound snapshot and native title
  through several polls, then deliberately switch apps. If the title follows
  brief background-extension samples, qualify the foreground source or omit an
  uncertain app suffix while retaining the Mac name. If snapshots are correct,
  inspect per-Mac delivery and generation handling. Do not mask the problem by
  blacklisting component names.


## File transfers before and after the install

A separate C5 system-only run used the same installed 9.2.2/v02.28,
guest-VM-started, 256 MB/Standard arm, without the 180-second delay. It enabled
only the existing pre/post file-I/O probe in addition to the prior observers.
The shared directory and its 40-byte ASCII host token were private to this run.

The guest read that exact host token before and after installation. It also
created, wrote and read back 31-byte and 32-byte probe files, respectively;
the host-side outputs matched the expected bytes exactly. The numeric records
show create/open/write/write-close/read all returning zero, with exact counts.
The private scorer checked those fields, exact seed text/length, host bytes,
source hash and independent clone identity rather than trusting PASS text.

Root viewed the final preserved PNG bytes: Finder's quit notice is still up.
Thus these File Manager transfers can complete despite the visible failure.
This does not establish that every filesystem or Device Manager request works.
The old producer does not record read-close or seed-close status, so those
remain unmeasured; normal shutdown was not requested. The owned run ended
through interruption with custody settled.

Private run: `extfs-private-baseline/system-only-prepost/runs/app-empty-583546853a9641eaa7cf6ee2bcc68d6f`.
Final PNG SHA-256:
`f3430c147abeb749d394a2acdd9df61f9ff1fa765dcb48cf2a49d033d289199f`.
Harness SHA-256:
`72674bb89babc3729612b90cf2937febfeb8c12d98d362ee18252048c7a9bc37`.
Ten offline harness controls passed. Overall I/O health and user-journey
acceptance are not inferred from the transfer scorer.

## Diagnostic close-result repair

The existing opt-in file probe can print PASS despite a failed file close.
It can also print a seed-read failure followed by the main PASS. An executable
fixture calling the actual C5 function reproduced six such false-success cases:
three close failures, seed-read failure, an empty seed and a non-absence seed
open error. Three healthy/optional-absence controls passed.

The repair checks every close before reusing its parameter block or printing
success. Only a genuinely absent optional seed is skipped; other seed failures
return before the main PASS. This changes the diagnostic result, not Shared
Folder driver ownership or ordinary app behavior. Initial confirmation passes
ten tests, including mutations that ignore the close results or continue after
seed failure. Independent review passed after strengthening the success receipts to require
read-close and seed-close results. A CR-containing fixture also verified that
the close status stays before raw payload text on the log line. The code gates and rebuilt live positive check subsequently passed, as recorded
below. This does not turn the earlier C5 unprinted close results into passes.


## Rebuilt close-result check

The complete `0dac7094` package passed VERIFY, including both forks of all seven
Guest Tools helpers. Its engine SHA-256 is
`6f801a662095b5a3acee8909dce6891748a6ab1bf1fd10afe92c15debc58b569`;
app executable SHA-256 is
`917162238bff8610ffc42ccb1acb05c338921e7d3e4c08cd1064dea63f60adcf`.
The producer function independently matched source SHA-256
`2c188dbe35d03c73128b1f90aa0c5bcee77e4546e874ce77d0cb0d886ed29b24`.
All 48 recorded prior bundle files remained unchanged. This is an ad-hoc,
unnotarized, unpublished build; its source-offer override remains unverified.

A fresh private system-only run on the same installed 9.2.2/v02.28,
guest-VM-started, 256 MB/Standard arm repeated the pre/post file transfers.
The new strict parser accepts only the new close-bearing records. Both phases
returned zero for write-close, read-close and seed-close, with exact 40-byte
host seed and exact 31-/32-byte host outputs. Missing/new-format fields and
nonzero closes are rejected by the offline controls.

Root viewed the preserved final PNG bytes: Finder's quit notice remains.
The diagnostic fix therefore has a live positive control without a Shared
Folder repair claim. No normal shutdown was requested in this arm; owned
interrupted cleanup settled and the recorded guest/wrapper were absent.
The source and binaries were frozen while this functional check overlapped
the deterministic JIT gate; no performance comparison is made.

Private run: `extfs-private-baseline/system-only-prepost-closed/runs/app-empty-7c4d147f9c204634bfc7d781e19c9ce9`.
Wrapper 32801, guest 33137, start 1796715477. Final PNG SHA-256:
`6c7325866e7242739e3dc88811b5e16d3ae09a79a06126450c8fa98407164849`.
The exact source/build/binary binding is in
`closed-prepost-root-source-build-binding.json`; the root audit is retained
beside that run. Harness SHA-256:
`42b365744e0ed21c38bd81e977d5f8a61378c5c9f1b03c4b225317e995f0140d`.
Ten offline harness controls passed and independent review cleared this scope.

## Final code checks and remaining access limit

At clean `0dac7094ed6391b890f9462102ba49f19da815f2`,
`task-observer` passed **17/17**. Source endpoint identity was equal, with zero
tracked delta. The preserved receipt is `task-observer-0dac7094/invocation.json`.
It includes 2964 tool tests (19 skipped subcases unmeasured), machine tests,
177/177 portable tests, the fresh build, lane/inventory checks, docs and ROM-plan
checks, authoritative plain JIT **1463 passed / 0 failed / score 100**, offline
E2E **5105 passed / 28 skipped**, and **27 host-integration passes**. All
substantive CI jobs on that commit passed.

The separate instruction-count comparison retains five different-stream
exclusions and zero unexplained differences; those five are not passing count
comparisons. The machine log's five advisory FAIL lines were checked: three
partial-command ATA summaries and two unsuccessful alternative mapping probes.
Asserted machine outcomes passed; no failure was suppressed.

The official `make nvram-creator` build also completed. Readiness now confirms
the default root creator is present and fresh. `sheep doctor --require golden`
still reports UNMEASURED because the current-user desktop is locked; it now
names exactly that one golden-path blocker. The golden journey did not run.
No code gate is rerun for subsequent documentation-only updates.

## Deferred early SIGTRAP collection

A bounded additional search found no matching crash stack for the recorded ATI
PID 9295/run `20261207-221347.9121` or Standard PID 65406/run
`20261207-223941.65247`. Saved system logs corroborate those startup PIDs/times,
but none of 62 SheepShaver reports dated 7–8 December matched them. Reports with
fresh file times belonged to different earlier processes and SIGABRT; they
cannot explain these exit-133 observations.

The original temporary run/boot-log paths are now absent, so the exact failed
binary cannot be fully revalidated from those paths. No attribution to the
repaired AppKit exit-134 or memory fail-stop is justified. Future owned runs
should use the existing retain-to option before launch. If the event recurs
without a report, a separately scoped debugger-controlled spawn can capture the
first signal and matching image identities. No debugger or new runtime trial
was performed for this archival search.


## Single unit62 with a runtime Work Disk: cold-boot result

The existing engine can serve Unix and a runtime Work Disk through one driver
on this **diagnostic** arm: installed universal Mac OS 9.2.2, v02.28 ROM,
guest-controlled VM started, 256 MB/Standard, fresh private system/Work copies
and native NVRAM. Explicit Classic arming was 0, the existing unit62 admission
policy was unchanged, and the existing unit62 file probe was 1. This is not the
ordinary app's Classic1 configuration or a production policy change.

The run first mounted Unix, then opened the existing empty driver at unit62.
Its one installed/Open/INSTALLED chain matched handle `00041578`, DCE `0060b320`
and stub `0004d820`, with refnum -63. Unix was drive1, identified independently
by its volume name, signature `0x4244`, actual DQE/VCB and mount receipt. The
mount receipt reports FSID25185; queue FSID fields are not exposed by this API
and remain unmeasured. The host-seed and primary file probe returned zero close
results and exact bytes.

After 75 seconds with 15 advancing snapshots, one fresh 250 MB Work clone was
attached to that already-open driver. It mounted as **Overnight Work**, drive2,
RW, with its own matching DQE/VCB and canonical backend path. It did not exist
in the pre-attach drive inventory. No second driver was installed.

The guest wrote the same new filename on Unix and Work with different 37-byte
tokens. Both write receipts show successful create/open/write/close, and both
stat calls report the expected length and target volume. The host's Unix file
contained the Unix token. Work stayed attached through the existing qualified
Shut Down request: stable action control, authentic CUDA POWERDOWN, exit0.
There was no Force Stop. After settled ownership and a successful empty-handle
enumeration, the existing read-only parser found the exact Work token in the
stopped image. Its whole-image hash stayed unchanged across that read.

The driver census contains 67 calls in 13 rows, zero overflow, 32 successful
Work Prime calls (24 reads, eight writes) and zero Unix Prime calls. The Work
calls are an in-window positive control because drive2 was created only after
attachment. Block reads do not prove a guest application reopened the test
file: post-attach guest file reads remain unmeasured because GuestProbe has no
read verb. Unix Control23 returned -56 three times and Status43 returned -18
once; those responses were retained, not replaced with invented successes.
They did not prevent the measured writes or shutdown.

Root viewed the saved guest-012 and immediate pre-Power PNG bytes: Finder and
Unix are visible, with no quit notice. The early READY image is blank and is
not a Finder-health witness. Work's icon is not visible in the immediate
pre-Power frame; ordinary Finder visibility/opening was not tested. No timing
or product cause is assigned to that frame. Both later frames have SHA-256
`039b9483b9c2190cdc2e1f060f881dbb7c0c4f9e03f6283b5335f028f6e4591b`.

Private run: `extfs-private-baseline/single-unit62-coexistence/runs/single62-df28c7ab201c4d6086d56fb577339444`.
Wrapper76493, guest76766, start1796717099; final lease exit0. The stopped Work
file's SHA-256 is
`5c70c8e839d861555fef8715b18509303a8c80880d6a93c389de5f023f043182`.
The root audit and exact source/build/binary binding are preserved privately.
Reviewed harness SHA-256:
`867a9f24bb9fa50b37fb138687429a0193d75ca190bfc4cf13630fc777562b68`.
Seventeen offline controls passed before execution. Review corrected an
impossible completion marker, ambiguous lsof failure, a zero-without-liveness
census and missing stalled-window refusal; original artifacts are preserved.

**What this supports:** one current driver can handle this cold-boot Unix plus
runtime-Work case on Coherent Memory with guest VM started, including distinct
durable writes and normal shutdown. It strengthens the single-owner design.
It does not qualify owner-before-Unix publication, startup-backed Work,
same-PID Restart, post-attach guest reopen/readback or the ordinary packaged GUI.

Astra's next recommendation remains a default-off candidate: let the ordinary
app's sole supplementary installer claim free unit62, verify its current
handle/DCE/stub/Open, then publish Unix on a later outermost idle. Preserve
current driver responses. Before enabling it, test failed/foreign/partial
ownership and generation reset offline, then the empty/startup/runtime Work
matrix, actual file reopen, same-PID Restart and normal shutdown on matched
private copies. Finally open both volumes and files through the ordinary GUI.
That was the design checkpoint before the default-off implementation below.

## Unlocked ordinary-app trial and golden test

After the user unlocked the desktop, a fresh participant used the complete
`0dac7094` app through its visible interface. It duplicated Dogfood Setup 922
as **Shared Folder Solo 256**, kept memory at 256 MB and Work Disk uncreated,
and connected the dedicated `shared-solo256` host directory through Settings.
Standard graphics was selected through accessibility controls; the graphics
dialog was not captured in the corresponding screenshot.

The first guest frame already shows Finder's unexpectedly-quit notice and
the Unix icon. This precedes the participant's first guest input. Two attempts
to open Unix produced unexpected targets; controller versus product
responsibility remains unresolved. The participant stopped pointer attempts.
No seed file was opened, document saved or Restart verified. Root independently
viewed the exact saved settings, first guest and final stopped PNG bytes, and
confirmed that the host directory still contains only its original 79-byte
Read me.txt. The requested output file does not exist.

Normal shutdown requested through the app did not finish within 90 seconds.
The participant then used the named copy's confirmed Force Stop. The final
Library frame shows all four Macs stopped; originals were never started or
settings-edited during the trial. Private notes and frames are under
`participant-g/unlocked-trial/`, with separate root audits. The earlier locked
attempt and initially blank entry capture remain preserved as failed setup
evidence, separate from the successful entry capture.

The canonical golden gate then ran on clean report tip `7da5645b`. Readiness
and real-wizard creation passed. The install stage stopped because slot prefs
did not publish a VNC port; doctor had reported this build was not linked to
libvncserver. This is a harness prerequisite failure, not a completed installer
verdict. Overall: **GATES golden FAIL, 1/2 gates**. The private
`golden-7da-unlocked/` packet retains the gate receipt and bounded journey
logs, reports and frames. No installer acceptance is claimed.

Latest-tip CI also failed one lock-race fixture: its last waiter exceeded a
20-second admission budget. Other substantive jobs passed. Three isolated
focused attempts subsequently passed (Linux twice, macOS once). The fixture
starts waiters before intentionally staging a zombie and checking its retained
claim; scheduling during that staging is a suspected cause, not a reproduced
explanation of the CI run.

A test-only repair now starts those waiters after genuine zombie observation
and unchanged owner/inode checks, before releasing the fixture's private lock.
The 20-second bounds, real release-refusal receipt and capacity assertions stay
unchanged. With a controlled 22-second staging delay, the old fixture fails and
the repaired fixture passes. A deliberately serial collector still fails, so
the test continues to detect the original collection bug. Independent review
found no blocker; root's focused confirmation passed in 2.907 seconds. This
proves a fixture weakness, not the exact historical CI schedule. No production
lock code changed. Evidence: `ci-tip-7da/STAGING-REPAIR.md` privately.

## First single-driver prototype trials

The prototype was built and independently reviewed at experimental commit
`86e49ef4` (implementation `00ec7689`), then integrated here with defaults left
unchanged. Review corrected stale reads after a reset during Open, incomplete
driver-record checks, trap result width and missing production-body tests.
The four fixture tests exercise 43 installer/status/reset cases, seven complete
idle-service cases, real queue observers and three rejected unsafe mutations.
Header-state tests, ten existing file-probe checks, environment checks and all
five documentation checks passed. These focused checks do not replace the
pending complete branch-tip gate.

All live cases used `newworld-native-product-v0228`, a fresh copy of the same
installed universal 9.2.2 medium, v02.28 ROM, 256 MB and Standard graphics.
The measured VM policy was guest-controlled; an explicit started-state witness
was not established in this audit. The standalone experimental engine links
VNC, unlike the previous release-style app. Each case used that exact engine
and creator, a fresh native NVRAM namespace and an owned shared directory.
Work cases used a separate fresh 250 MB copy. No image was mounted on the host.

| Switch / Work | File evidence | Normal power-off | Viewed final frame |
| --- | --- | --- | --- |
| On / none | Unix probe reopen/close and exact new host token | Authentic POWERDOWN, exit0 | Finder and Unix, no quit notice |
| Off / none | The same transfer checks passed | Unmeasured: 90-second timeout with progress and high host load | Finder quit notice |
| On / startup | Distinct Unix/Work tokens; exact stopped Work bytes | Authentic POWERDOWN, exit0, Work still attached | Finder, Work and Unix, no quit notice |
| On / runtime | Zero backends at boot, one attachment, distinct tokens and exact stopped Work bytes | Authentic POWERDOWN, exit0, Work still attached | Finder and Unix, no quit notice; Work visibility unmeasured |

Every admitted case completed a 75-second window with 15 advancing snapshots.
The on cases verified their one unit62 driver before publishing Unix. Startup
Work was drive1 and Unix drive2; runtime Unix stayed drive1 and Work became
drive2. Each block volume was matched by its own backend path and actual
drive/volume records, rather than the shared -63 reference alone.

The guest's existing file probe read the exact 40-byte host seed and wrote,
closed, reopened, read and closed its own 32-byte Unix file. Both close results
were zero. Separate GuestProbe writes created different 37-byte Unix and Work
tokens under the same new filename, with zero write/close results and matching
stat lengths. Root independently read each Unix token on the host. After clean
power-off, the strict read-only image reader found each exact Work token;
before/after whole-image hashes matched, and lsof returned rc1 with empty
stdout and stderr. This proves stopped durability, not guest application reopen.

Root viewed the exact pre-Power PNG bytes for all four cases. The runtime Work
icon is absent from the immediate final frame; no cause or eventual visibility
is assigned. Ordinary Finder opening must still confirm that workflow. CPU44
returned DISABLED and the census was unarmed, so exception/CPU details and
selector zeros remain unmeasured. Restart, guest application reopen, ATI/memory
variations and the complete packaged app remain unmeasured for this prototype.

Private runs beneath `extfs-private-baseline/single-owner-matrix/runs/`:

- On/empty: `owner1-empty-b492902c81d24a23a90ecc5075d94912`.
- Off/empty: `owner0-empty-6e857c87194c48f9942d7fdfa85ae1f8`.
- On/startup: `owner1-startup-4625f386a2474bed9d24cebbb1ec805e`.
- On/runtime: `owner1-runtime-7ce5c10ce665483bb783dae657b95fbf`.

The first on/empty attempt, `owner1-empty-ba68b32eceb34bceaeab2dfc0cf5c942`,
was not admitted within its 120-second bound and created no guest lease. It is
preserved as unmeasured. Later admission waits used normal locking; no holder
was killed and no lock was bypassed. All owned groups settled and source-image
hashes remained unchanged.

Engine SHA256: `82c7df258758eccf120df7e973d4ad281fa24620ae15296d8a4c4c29ab4b2b1c`.
Reviewed harness SHA256: `4d00d6a94306b576195d8a63caf337cc3540d3791c05e7c8b5b1d10990e78271`.
Source/build/configuration receipts, prior failed harness versions, actual
import paths, raw results and root audits are preserved privately. The final
gate/package/GUI checks must use their own exact source and binary identities.

All substantive CI jobs subsequently passed at the fixture/report tip
`a223029a`, including tool-units. That receipt predates the new prototype and
does not qualify its complete code gate.


## Packaged app: fresh journey H and informed input check I

The complete experimental app was rebuilt at `86e49ef4` with SDL3, JIT,
VDE and SheepSSL, without VNC. Package verification and all seven helper
resource/data forks passed. Its engine differs from the standalone experimental
engine above: SHA256
`bcec8ad9494c5280e90c7db7495d1e9ff2afd7123899da559ce77b77b3856bbd`.
The parent app is SHA256
`ce586e00a87ac5b15c75baac560ccefa25ca89d994ec491e7bffe522b926953e`.
It remains ad-hoc signed, unnotarized and unpublished. The explicitly unverified
source-offer URL is not a verified release tag.

Fresh visual participant H created another 256 MB/Standard Mac through the
app, connected an owned Shared Folder and attached a separate Work image while
the guest was running. Finder visibly showed Unix and Overnight Work. Opening
the supplied host text file displayed its contents in SimpleText. Normal Shut
Down completed with authentic guest POWERDOWN, exit0 and the app showing this
Mac stopped; Force Stop was not needed. This is packaged-app evidence beyond
the earlier standalone trials. The private parent override enabled the
prototype; it does not prove that the ordinary app default enables it.

H could not confirm saving and reopening a new document. Synthetic text entry
produced repeated A characters; paste recovered the requested document text.
A named SimpleText window appeared, but H could not locate the requested file.
Independent stopped, read-only catalog scans found neither requested filename
on the system or Work disk, including punctuation-insensitive matching. Strict
lsof checks were empty, and whole-image hashes were unchanged by inspection.
The host shared directory also contained no requested document. These checks
establish absence of those names, not absence of every possible saved file or
a cause. H did not create the Work document or attempt Restart.

Two interventions are recorded separately from H's actions: root established
the native folder sheet's parent-window identity without sending its chosen
path or keys, and reported when another legitimate host test released its lock.
The first Start refusal is preserved; no competing job was stopped or bypassed.
Private evidence is under `participant-h/visual-trial/`, `root-launch-binding/`
and the two stopped-file scan receipts. Independent review confirmed the
limited GUI/read/power claims.

Root then made a separate copy for informed diagnosis I, preserving H's disks.
Tracing showed that the controller's text-entry command for `bx` reached SDL as
two `0x61` symbols, mapped and delivered as Mac key00; SimpleText displayed
`aa`. Separate physical B and X commands reached SDL as `0x62` and `0x78`,
mapped and delivered as Mac0b and07, and displayed `bx`. The discrepancy is
present by SDL symbol delivery; the controller/macOS-to-SDL cause remains open.
This does not justify changing the guest keyboard mapping.

The first document double-click also arrived during pointer correction. A
later read-only sample still showed a cursor short of its target. Existing
logs do not identify the last committed HID packet or Finder's click position,
so no gain or button-timing fix is claimed. A bounded diagnostic is being
prepared separately. CPU44 was enabled for I and returned CAPTURED. The cold trials' CPU
observations remain unmeasured.

In I, the Save dialog visibly entered Unix and accepted the short physical-key
filename `i`; the named document window then appeared. The host directory and
subsequent Unix Open dialog did not show that file. This is a reproduced save
anomaly, with destination resolution and responsibility still under diagnosis.
The earlier successful file probe uses an absolute Unix path and therefore
does not qualify Standard File's selected-volume/working-directory route.
I's informed recovery then saved a separate document on Overnight Work,
closed and reopened it, performed normal Restart in the same guest process,
and reopened the exact text again. Unix and Work returned, and the host seed
reopened from Unix. The log shows generation2 reset, a newly verified driver
and Unix publication after Work. Normal Shut Down completed with authentic
POWERDOWN and exit0; root viewed the final stopped app. A strict stopped,
read-only disk check independently found `/wi`, exactly the 15 bytes
`I-20261208-WORK`, SHA256
`6bb32b8c541371cdb7c4f5a558a665ca45ffc56cf8e7e6082fa10c5d59793f74`.
The requested Unix filename `i` was absent from both inspected catalogs, as
well as the host folder. The Unix save anomaly remains unresolved; Work
persistence does not qualify Shared Folder saving. Fresh-start attachment
with this packaged prototype was not tested. Private evidence is under
`input-calibration-20261208/`; I is an informed recovery, not another fresh
participant trial.

At `edbb0571`, source-contracts passed after adding the fixture's missing
30-second compiler timeout. Rust, machine, configure and docs CI also passed.
Two jobs failed: existing extracted-body restart/reset fixtures no longer
compile with the new shared-owner dependencies, and a different lock-reclaim
race test exceeded its 240-second bound. These failures are being investigated;
no complete current-tip CI or local code-gate pass is claimed.


A fixture-only repair was then independently reviewed and integrated at
`54b1f229`. The startup/reset tests now compile the actual owner state, guards
and checked installer dependencies. The copied lock-test hook closes its staging
phase after the required witnesses, allowing later authenticated cleanup to
finish; production locks and all time bounds are unchanged. Root confirmed all
four tests in the two E2E files (1.02 seconds) and all four locked/unlocked race
controls (13.031 seconds), under the normal shared host lock. Linux compiled
and ran the two affected test bodies and passed the four race controls; this
was not Linux pytest collection. The old late-helper wait was demonstrated in
a private control, while live-owner refusal and unchanged owner bytes remained
intact. The historical CI schedule is still suspected, not reconstructed.
Complete CI and the final prototype code gate remain pending.


## Diagnostic build and complete-gate retry

Two independently reviewed, default-off diagnostics were combined at `47e034d3`.
The save observer records one explicitly armed ExtFS call window, actual host
operations and paired results; it reads only verified-backed or translated guest
spans. The pointer observer connects native SDL targets, successful USB report
DMA and later cursor samples. Its nonblocking drain uses the exact OHCI lock
pinned before frontend startup, so it does not scan a changing device registry.
Neither is a storage or pointer behavior fix. Their dedicated guides record the
scope, budgets, missing-evidence rules and inherited RPC availability limit.

Root's combined focused confirmation passed 33 Python/RPC/catalogue tests,
native-pointer tests, 376 USB-controller checks, 123 MMIO checks and the machine
reset checks. All 28 nonshared integration paths matched the reviewed commits;
the three combined metadata files passed source/generated catalogue parity.
The full app then built and passed package verification, including all seven
helper forks. All 60 recorded earlier artifact hashes were unchanged. Root
independently matched the engine and parent executable hashes. These are build
receipts, not live diagnostic qualification.

The canonical `task-observer` gate at `47e034d3` failed, with **6 of 7 stages passing**. Its 26
mutation controls, 32 lane tests, 110 declarations and 27 inventory checks
passed. The full tool aggregate failed in five legacy fixtures missing the new
diagnostic interfaces: absolute-pointer observation, native input observation,
product HLE buffers, RPC multipeer and SDL3 managed controls. Build, machine,
authoritative JIT and E2E stages did not run after this failure. The failed
source transaction and normal host-lock release are preserved privately under
`gate-47e034d3/`; no skipped stage is counted as passing.

Three isolated fixture-only repairs were independently reviewed and combined
at `8eb0c233`. The RPC/managed fixtures share an abort-on-use ExtFS boundary;
product buffer tests extract the real trace-call ABI and supply the disabled
observer boundary. Pointer fixtures use the production HID/trace state, retain
the actual route/sampler and show captured compiler errors. Existing timeout
bounds, delivery assertions and all unsafe-mutation checks remain intact.
The whole production source subtrees match `47e034d3` exactly. Root confirmed
all affected modules together with both enabled diagnostics: **34 tests passed
in 4.894 seconds**, including 26 absolute parity cases and 1270 synthetic product
buffer checks. The latter still leaves real guest page permissions unmeasured.
The complete code gate must be rerun on the repaired checkpoint before live
qualification. No new guest was started during this gate/build cycle.

At that checkpoint, the prepared post-Finder control was PLAN-only. It required the exact
qualified source/package/lease and a fresh owned copy, then joins actual
Create/Open/Write/Close results with exact host bytes. A separate informed GUI
save will still be needed; neither a named document nor a probe substitutes for
that workflow. The public Shared Folder path and app-side enablement remain
unchanged while the experimental switch is disabled.

## Matching package and final host-fixture repair

The complete `dbbea755` package passed verification, including all seven helper
forks and preservation of all 66 recorded earlier artifacts. Root independently
matched both executable SHA-256 values. The engine is
`16cb8483367a33988a6bf51ab6aebe7fa78a0ad80b62468714d68bc069ae3764`,
loaded-v1 `c899a37623d001a764128c5fd61e47063013541f7b4d9bcf0a7f41639cde5254`.
The app/native creator is
`56962082935ab75c3712c70393df85afa1069ec4a46f1469f71097ff2589cb5a`.
SDL3, JIT, VDE and SheepSSL are enabled; VNC is absent. The package remains
ad-hoc signed, unnotarized and unpublished, with the recorded unverified source
offer override. These build facts do not establish GUI acceptance.

The canonical `task-observer` transaction at clean `dbbea755` **FAILED 14/15**.
Its tool aggregate passed 2985 tests, with 19 skipped subcases unmeasured.
Build, machine, docs, lint and link stages passed. Plain authoritative JIT
passed **1463/1463, zero failures, score 100**. Its separate instruction-count
comparison had 1458 matching cases and five declared different-stream exclusions.
Offline E2E passed **5105**, with **28 skipped**. The final host stage passed
26 tests and failed to compile one extracted reset fixture: it lacked the new
save-trace definitions. The reset assertions did not run in that failed case.
Portable-machine and ROM-plan checks were deferred to CI and remain locally
unmeasured. The five machine advisory FAIL lines were inspected: the existing
partial ATA command trajectories and unsuccessful alternative mapping attempts.
No additional unexpected failure was found.

The fixture-only repair is `60462fa5` followed by `d95126cc`. It retains the
actual reset body and all previous ADB/ExtFS assertions. Disabled tracing must
make no stop call; enabled tracing must stop exactly once with reason `restart`.
The normal complete host target at clean `d95126cc` passed **all 27 original
selected IDs** in 84.47 seconds, with normal measurement/shared-lock admission.
Root reviewed the complete 20-line change and verified that every other tracked
path, mode and blob matches `dbbea755`. This separate success does not turn the
original complete gate into a pass. A complete gate at the repair tip is
**UNMEASURED**. The failed transaction and all raw artifacts are preserved in
the private `gate-dbbea755/` packet.

Before the live diagnostics, Astra and an independent reviewer checked a new
private admission procedure. It binds the original failed receipt, the exact
fixture repair and full 27-case host rerun, and the original clean `dbbea755`
tooling/package identities. It does not certify a branch or permit promotion.
The original full-PASS coordinators remain unchanged and refuse the failed gate.
The final bundled code still requires its applicable complete gate.

## Informed GUI save trial J

This was an informed diagnostic trial, not another fresh-participant session.
Root launched the verified package as app PID 29367 with explicit owner, save,
pointer and existing host-input diagnostic flags. Through the UI, Root duplicated
the stopped I Mac, named the copy **Save Trace J**, and selected a new owned
`shared-j-dbbea755` host folder containing the unchanged 50-byte host seed.
Settings showed Standard graphics, 256 MB, no Work Disk and no CD. The duplicate
received its own system image and fresh native PRAM identity.

Guest PID 38280, wrapper 38111 and
`/tmp/ss-slots/slot0/runs/20261208-141536.38111` were bound by the exact lease,
process births, app ancestry, executable identities, effective media/prefs and
owner generation before and after each diagnostic operation. The installed
9.2.2/v02.28 guest on its private `restored-1796691804-2f5395d8.dsk` copy used
guest-controlled **started VM**, Standard graphics and 256 MB. Unix appeared
without a Work volume. Root opened the host seed in
SimpleText, created a blank document and visually verified `J-20261208-UNIX`.

After the Save dialog drew, Root armed nonce 3979315733 for leaf `j`, entered
the filename with a physical J key, chose Desktop, selected Unix and opened it.
The first click on the Unix row did not select it; a stationary repeat did.
Root viewed the Unix popup and seed listing before a separate Return activated
Save. The document then showed title `j` and the expected text. The trace was
stopped before expiry, before the later Open dialog, to isolate the save window.

**Save/reopen failed.** Neither the selected host root nor a recursive host scan
contained `j`. After closing the named document, SimpleText's Unix Open dialog
listed only the seed. The trace gives positive operation evidence:

| Call | Observed operation |
| --- | --- |
| 12 | HCreate resolves root `j`, item 30, and host creation succeeds. |
| 23, 24 | HOpen data ref 506 and resource ref 514 resolve the same item. |
| 25 | Host write to ref 506 reports 15 requested and 15 written, errno zero. |
| 39 | HDelete resolves the same root item, host removal succeeds, and result/writeback are zero/true. |

The earlier resource ref 486 was closed in call 21. No classified Close for
506/514 appears before call 39. There were 24 mutation and eight history records,
with no ordinary overflow, unmatched or pending records. However, **two distinct
unknown selector types exceeded their separate capacity**. Thus this is not a
complete absence proof or a measurement of every way an FCB can change. Exact
fork liveness at deletion and SimpleText's reason for requesting it were not
measured. The diagnostic did not record the file payload itself while it existed.

Both independent reviewers identified a concrete handler mismatch: Apple's
[PBHDelete contract, p. 2-189](https://developer.apple.com/library/archive/documentation/mac/pdf/Files/File_Manager.pdf#page=185)
requires `fBsyErr` for an open file, while `fs_delete` proceeds directly to host
removal. An isolated guard candidate uses the dispatch volume and resolved file
ID. The later trial K establishes one live open-data-fork refusal and GUI
save/reopen result. Controlled closed/open-fork deletion remains pending; this
does not yet qualify the complete fix.

Root cancelled the Open dialog and used the native Power → Shut Down command.
The exact lease ended with exit zero and authentic POWERDOWN plus stable Shut
Down confirmation. Strict `lsof` found no remaining system-image handle. All
seven UI test Macs were stopped. The frozen private `save-trace-gui-j-dbbea755/`
packet contains action receipts, window captures, the 220-row save trace,
pre/post host audits, final lease/launch/prefs/log and Root's final audit.

## Guard-only GUI save trial K

The private `bf5cd8a3` package contains only the open-file deletion guard on top
of the previous production code. The newer mouse and guest-probe changes are
excluded. Independent review cleared this build for a private live trial after
37 actual-producer cases passed. Review also corrected the mount routine to
read its signed 16-bit volume reference instead of the adjacent 32-bit word.
The full branch gate has not run on this candidate.

Through the ordinary app, Root duplicated the stopped Input Trace I Mac into
**Delete Guard K** and selected a new host share in Settings. It used installed
Mac OS 9.2.2/v02.28, Standard graphics, 256 MB, guest-controlled started VM and
the experimental single-owner switch. There was no Work Disk or CD. The app,
guest, slot lease, new system image, ROM and share were bound explicitly to the
verified package. Unix appeared and its existing `Read me.txt` opened correctly.

Root created a new SimpleText document containing `K-20261208-UNIX`, selected
Unix in the Save dialog and saved as `k`. The first pointer click on Unix
missed; a second stationary click selected it. This build does not contain the
pending pointer behavior fix. The new file existed on the host with all **15
exact bytes**, SHA-256
`2d6fe1ceb0e9b868b34144d359acd8601cdf9c0185b7591e726510fb49b70178`.

The trace was armed only after Unix and filename `k` were visible, then stopped
before reopening. Delete call 36 resolved Unix VCB 11409776, FSID 25185 and
CNID 30. The guest lookup returned an open data-fork reference, 534, matching
the earlier successful Open call 18. The same Delete returned **-47
(`fBsyErr`) with result writeback**, rather than removing the open file as in J.
This is positive evidence from that call. The whole trace is **incomplete**:
129 arrivals, six history records and 23 mutations, with zero ordinary
overflow, unmatched or pending records, but 31 unknown-selector overflow
events. It cannot exclude other unclassified activity.

Root closed the document, reopened `k` through SimpleText's Open dialog and
visually confirmed its exact text. Native Power → Shut Down completed normally,
without Force Stop. The lease recorded exit zero and the log acknowledged
authentic guest POWERDOWN. All eight UI test Macs were stopped; strict `lsof`
found no handle to K's system image. The stopped host file still contained the
same exact 15 bytes.

The private `save-trace-gui-k-bf5cd8a3/` packet retains window captures, raw
actions, the one-shot binding, sealed stop log, positive-call witness and
`k-root-final-audit.json`. The trace SHA-256 is
`f85375a84502c56f26d93cbcc236f8b0bb7231d07b95d491593603052525d795`.
This passes **one ordinary Save/close/reopen/shutdown case**, not every Shared
Folder operation. Closed deletion and separate data/resource/both-fork cases
on real HFS and Unix, both guest VM settings, ordinary app opt-in and final
combined-source gates remain unmeasured. The default-off prototype has not
been enabled for ordinary app launches.

## Fresh participant L: input boundary

A fresh-context participant received a neutral task and no suspected defects or
routes. On the BF5 package, it independently duplicated a Mac, named it Journey
L, connected a new supplied share, booted and read its seed in SimpleText. It
viewed window captures and recorded concise expectations, actions and results.

Automated `type-text` produced repeated lowercase A characters instead of the
requested text. During recovery, a failed Cancel left the Save dialog active;
paste then inserted older clipboard text into its filename. The participant
mistakenly issued Save despite the visible filename dialog. Root's stopped host
audit found an unintended file containing 17 lowercase A bytes; required `l`
was absent. This is an input/recovery boundary, not evidence that correct file
contents were lost. Unrelated clipboard text is omitted from this report.

The participant stopped normally after choosing Don't Save at the guest prompt.
The lease ended zero with authentic POWERDOWN, all nine UI Macs were stopped,
and strict `lsof` found no system-image handle. Root independently viewed the
typing, paste, save-prompt and stopped-library captures. Correct Save/reopen,
Restart and display checks were not reached. The private `fresh-journey-l/`
packet preserves the original brief, notes, raw actions, viewed images and
`root-host-and-stop-audit.json`.

## Informed combined-package trial M

Clean private package `8f37d33e` combines the reviewed BF5 guard, fork probes and
mouse candidate. Focused producer checks, the full app build, package verification
and all seven helper-fork comparisons passed. Root independently matched both
executables' full and loaded identities. The app automatic opt-in is excluded.

A fresh Pointer M copy used the same installed 9.2.2/v02.28, Standard 256 MB,
guest-controlled started VM, experimental owner switch and no Work/CD. Both a
persistent host clipboard token plus separate Cmd+V and ordinary automation
`paste-text` worked in the verified SimpleText editor. L's old clipboard result
therefore remains unresolved; no clipboard code fix is claimed.

One long-distance click selected the intended desktop note, verified by opening
it. The first click on Unix in the Save dialog selected the row without the
stationary retry needed by K. SimpleText saved `m`, closed and reopened it, then
reopened it after normal native Restart. A double-click opened the correct file
after Restart. The owner reset and republished Unix at generation 2 in the same
guest PID. Normal Shut Down completed without Force Stop. The stopped host file
held all 15 exact bytes, `M-20261208-TOOL`, SHA-256
`8acf573b3d913ec6a11157f26b99ec00c20fcd458ddcae2aa308a7ecbd58a54f`.
Strict `lsof` found no remaining system handle; all ten UI Macs were stopped.

**The pointer candidate is blocked for promotion.** Two title-bar drags left the
document window unmoved, including a retry after positioning the pointer near
the starting point. The observed target-2 USB prefix held buttons up while
correcting, unlike J's early Down. Its window ended at 509 OHCI frames with
RawMouse `(466,210)` versus target `(451,208)`; frames are not host milliseconds.
The eight-target observer budget exhausted during the first drag, so it cannot
establish eventual Down/Up timing or timeout as the cause. Source review found
a separate ordering counterexample: queued Down can be followed by Up carrying
the displacement, with no report of movement while held. A repair and matched
earlier-build drag comparison are pending. No gain or timeout tuning is justified
by these observations alone.

The private `pointer-gui-m-8f37d33e/` packet retains the first attempts, clipboard
controls, two drag failures, Restart/readback captures and `m-root-final-audit.json`.
Another unrelated workload ran concurrently; no timing/performance claim is made.
Resolution and fullscreen were not attempted in this run. The pointer changes
are not integrated; the guard and probe production bodies are byte-identical
between this package and the integrated storage candidate.

## Controlled fork deletion on Work and Unix

The private `8f37d33e` VM-on oracle completed **seven actual guest File Manager
cases on each volume**, on fresh system/Work copies and an empty share. It used
installed 9.2.2/v02.28, Standard 256 MB, Coherent Memory, guest-controlled started
VM and one verified disk owner. Work was drive 1/vRef -3; Unix was drive 2/vRef
-2. Their queue identities and signed volume refs were checked independently;
only Unix has a traced dispatch VCB address. The Work VCB address is unmeasured.

| Held state at Delete | Work | Unix |
| --- | --- | --- |
| Data fork only | -47 | -47 |
| Data and resource forks | -47 | -47 |
| Resource fork remains after data Close | -47 | -47 |
| Both forks closed | 0 | 0 |
| A different file's data fork open | 0 | 0 |
| Resource fork opened first | -47 | -47 |
| That resource fork closed | 0 | 0 |

The Unix trace pairs calls 9/12/15/18 to VCB 11984864, FSID 25185 and CNID 27.
Data ref 58 and resource ref 78 came from successful controlled Opens. Calls
9/12 matched the data fork; call 15 matched the remaining resource fork, each
returning -47 with writeback and no host removal. After both Closes, call 18
reported actual lookup **-43**, host removal success and Delete **0** with
writeback. This validates the signed no-match result on the installed 9.2.2 ROM;
it is not inferred from later file absence.

The single trace stopped before expiry with 68 arrivals, four history records,
eight mutations and zero overflow, unknown overflow, unmatched or pending records.
The whole private protocol qualified, including normal Power/exit zero, settled
owned process groups, unchanged baselines, deleted `q` and exact surviving
19-byte `r` payloads on both stopped volumes. Root independently read the four
raw Delete witnesses and repeated the read-only Work and Unix byte checks.
No image was mounted on the host.

Evidence is under private `fork-delete-oracle-8f37d33e/runs/`
`control-2201755e62fc44b6b8bddc54f3d151ba/`, including the frozen runbook/runner,
per-command ACK/log brackets, final log, `qualification.json` and
`root-independent-final-audit.json`. The guest-saved VM-off arm, automatic app
opt-in, final branch gate and broader pointer acceptance remain unmeasured.

## Separate post-Finder write controls

Both hidden controls used installed 9.2.2/v02.28 with guest-controlled started
VM, Standard graphics and 256 MB, on separate fresh copies of the preserved
`restored-1796691804-2f5395d8.dsk` baseline (SHA-256
`f78d3844547baa98b13d1359533af0050cb59142021d03d746eac030b72f9619`).
There was no Work volume. The first control used an empty share. It
stopped **before arming or writing** when a metadata sample named Control Strip
Extension after two advancing Finder samples. The sample had no modal indicator
and readable zero DSErrCode. Normal Power ended with guest exit zero and settled
custody; the baseline, ROM and prefs hashes stayed unchanged. Its complete
outcome remains **UNMEASURED**, not a write failure.

A separately reviewed revision required bounded pairs of advancing quiet Finder
samples before and after arming. On a new copy, control
`d0ce57a0e9c240c7a5f34d55093224aa` issued exactly one acknowledged guest write.
Create/Open/Write/Close all returned zero, with **37 of 37 bytes**. The selected
trace calls were 6/7/10/11, ref 1470, FSID 25185; both Create/Open volume
determinations were actual full-path status 1. The stopped window had four
mutations, no pending/unmatched/expired/overflow records and no unknown overflow.
Root independently read the regular, single-link host file after normal Power:
37 exact expected bytes, SHA-256
`75335591eb1cfdf40ba32f283ed9167deb17105d66d09d01a868bc74e9195523`.
The baseline, ROM and prefs stayed unchanged and both custody groups settled.

The whole revision-2 control remains **UNMEASURED** because its final immediate
post-write metadata sample named a background process rather than Finder. The
positive file-operation, trace and after-Power byte observations above remain
separate measured facts, not a promoted protocol PASS. This is a guest probe,
not Standard File Save, guest reopening, Restart or crash-durability acceptance.
Both original attempts and the private root partial-positive audit are retained.

The deferred golden installer test still requires VNC. A separate read-only
review found that porting it requires preserving app-owned console access and
reconnecting across installation/Assistant/target-boot phases; it is more than
replacing one screenshot call. The older unused runner's `hmount` discriminator
must also be removed before that path is used. Ordinary native-window installer
testing and automatic golden-gate repair remain separate work.

## Final wrap-up: default, saved VM Off and rejected mouse retest

All evidence below is private under `app-overnight-20261207/`. The source cohorts
are distinct; no final-tip app acceptance is inferred from these builds.

- **N, BF5 ordinary default:** no inherited owner switch, Standard/256 MB,
  guest VM On, no Work or CD. Finder quit before input; it remained visible after
  90 seconds. Normal Power failed, then owned Force Stop settled. The retained
  final lease and `default-gui-n-bf5cd8a3/n-root-final-failure-audit.json`
  establish cleanup. This supersedes the earlier “default retest pending” status.
- **N2, BF5 control:** with no Shared Folder, a prepositioned title-bar drag moved
  about 189 by 99 pixels. An unpositioned drag failed. The participant then used
  the guest Memory panel to save Off, shut down normally, cold-booted and verified
  Off again without a pending-change notice. No forced VM-off environment was used.
- **Saved-Off oracle, 8f:** fresh owned system and Work copies, Standard/256 MB,
  single-owner switch enabled and guest-controlled VM Off throughout. All seven
  deletion cases passed on each of Work and Unix, with exact stopped readback and
  normal Power. Unix's three open-fork deletes returned -47; closed lookup -43
  then allowed deletion. Trace overflow, unknown overflow, unmatched and pending
  counts were all zero. Evidence:
  `fork-delete-oracle-off-8f37d33e/runs/control-e589e4fb3bd54f508feacad41cb9417a/`,
  including qualification, results and Root's independent final audit. Combined
  with the earlier On arm, this is 28 cases, not 14 shared across the two states.
- **P, 0b8 rejected mouse candidate:** two fresh copies, no Shared Folder,
  Standard/256 MB and guest VM On. The unpositioned drag moved 10 by 6 pixels;
  the prepositioned drag moved 147 by 80, short of BF5's 189 by 99 control.
  File menu and Close worked, but the document double-click failed to reopen it.
  Both guests shut down normally, with final leases, empty disk handles and
  independent audit in `drag-gui-p-0b8f66f8/root-final-audit.json`. All 14 owned
  UI-test Macs were stopped. This candidate is not included in the PR.

The reusable [free-form testing guide](EXPLORATORY-APP-TESTING.md) records how to
repeat the fresh-participant method without prescribing a deterministic route.
