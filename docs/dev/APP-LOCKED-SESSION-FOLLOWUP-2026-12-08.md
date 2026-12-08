# App follow-up while macOS is locked, 8 December 2026

## Current result

**Shared Folder is still broken. Finder can quit before the supplementary disk
driver opens.** A new private test delayed that driver for 180 seconds, then
captured Finder's quit notice while the backend still reported no open driver
and no extra volumes. The later high-slot driver installation is therefore not
required for this failure. This does not yet identify the failing guest request.

This follows the [overnight campaign](APP-OVERNIGHT-STRESS-2026-12-07.md).
The user authorized independent red-team review, further fixes and confirmation
checks while offline, then specifically requested Astra's design advice. The
locked desktop prevents ordinary interactive tests; it does not prevent builds,
source review or owned hidden-copy diagnostics. No unlock was attempted.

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

## Diagnostic close-result repair in progress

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
the close status stays before raw payload text on the log line. The final code
gates and rebuilt live positive check are still pending at this checkpoint.
