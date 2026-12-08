# Overnight app stress campaign, 7–8 December 2026

## Mission and boundaries

The maintainer requested an overnight test-and-improve cycle on PR
[#7](https://github.com/khawkins98/SheepStation/pull/7), including narrated user
journeys, SDL3 window controls, graphics/resolution permutations, guest media,
third-party software, lifecycle recovery and clear bug fixes. Campaign start:
7 December, approximately 21:50 Europe/Berlin; planned morning checkpoint:
8 December, approximately 08:00. Starting code/document tip: `50b93a87`.

This continues the [initial setup trial](APP-LAUNCH-DOGFOOD-2026-12-07.md).
The installed **Dogfood Setup 922** Mac and clearly named disposable copies are
the only writable test guests. Original software/system media are immutable
sources. No shared writable images, host mounts of guest disks, unrelated host
settings, account creation, purchases or external messages are authorized.
Fullscreen can be toggled, but no screenshots are taken while it fills a display.
The draft PR may be updated; merging or publishing a release is outside this task.

Raw evidence and append-only participant notes:
`/Users/Shared/macemu/dumps/app-overnight-20261207/`. Apple media and guest disk
contents remain local. The user-journey participants learn from visible controls
and product Help; diagnosis and code inspection happen separately. Repeat trials
are labelled informed retests rather than fresh discoverability assessments.

Further work: [locked-session follow-up](APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md)
records the independent red team, delayed-driver falsification and proposed
single-owner design. The different Unix/high-slot references below are deliberate
in the existing design; they are not proof that a rebind was omitted.
After the desktop was unlocked, a fresh ordinary-app trial again showed Finder's
quit notice before guest input. Normal shutdown stalled and confirmed Force
Stop succeeded. The follow-up also records the later golden test's missing-VNC
harness failure; neither Shared Folder nor the complete golden journey passed.
The later default-off driver prototype passed three private cold-boot file and
power checks. Its rebuilt app then showed both volumes, read the host seed and
shut down normally. An informed Work-file save/reopen also survived Restart.
Ordinary Shared Folder saving still failed to establish persistence; the
follow-up records that diagnosis. The public app's Shared Folder behavior is
unchanged while the switch remains disabled.

## Morning checkpoint, 07:36

The production-code cohort is `c5dc32dc`. Its complete release-style bundle and
all seven embedded Guest Tools helper forks verified successfully. Local
`task-observer` passed 17/17 and `product-smoke` passed 3/3; all substantive CI
jobs passed on that exact commit. Documentation followups do not extend those
receipts to different production code.

The informed memory trial completed at 128 and 512 MB, including exact saved
text after Restart/cold start, two concurrent independent Macs, unchanged
original text and normal shutdown. A further 26 min 46 sec ATI/512 MB session
verified guest-reported 512 MB physical / 513 MB virtual memory, a real
1920x1200x8 desktop, a native window move, exact note readback and normal
POWERDOWN/exit 0. Its new 170-byte root note matches the stopped disk's HFS+
data fork exactly.

**PR #7 remains Draft and is not ready to merge.** Shared Folders still produces
an authentic Finder quit notice. A system-only, app-equivalent private case
reproduces it without Work or remembered extra media. A matched diagnostic
Classic-arming-off case has Finder/system/Unix and no quit notice in its final
frame, but changes the driver-ownership/admission configuration and does not
establish a repair. No normal shutdown or file-transfer acceptance comes from
those two interrupted diagnostic runs.

Fresh participants A-F and their informed continuations remain distinct.
Participant G's system-only sharing task was prepared but never dispatched:
the Mac reported `screen_locked` after the final gates, and a temporary display
wake did not restore access. No unlock was attempted. Later work used owned
hidden copies only. Pointer/click ordering and residual, clipboard filename
mismatch, foreground-title accuracy, intermittent early SIGTRAP and physical
speaker output remain deferred or unmeasured as described below.

## Coverage ledger

Rows begin UNMEASURED and are updated only from observed outcomes. A controller
failure is not a product defect until reproduced separately.

| Area | Intended outcomes | Status |
| --- | --- | --- |
| SDL3 window lifecycle | Close/cancel, keep running/reopen, minimize/restore, multiple owned windows | Corrected minimize/Bring Display restoration, close/Cancel and keep-running/reopen PASS; original and independent copy concurrently running/window switching PASS with controller identity assistance |
| Resolution and display | Explicit choices, cancel/confirm, resize/lock, Standard/ATI across clean shutdown/start | Standard automatic 1152 × 900, Browse cancel and explicit 800 × 600 under drag lock PASS; ATI fresh Browse 1280 × 1024 × 16 with authentic DMEnd PASS |
| Fullscreen | Enter/exit without losing guest or normal geometry; AX-only while fullscreen | Enter/exit and original geometry PASS; isolated visibility differential and two patched-bundle round trips PASS, menus/geometry retained |
| Guest media | Insert/eject supported discs, invalid-media refusal, guest writable disk persistence | Startup/live mount PASS; four remembered writable volumes remounted; new edited LiveMount file survived authentic same-PID Restart |
| Software | Obtain/stage a reputable catalogue title, launch/install in guest, save/reopen work | Glider PRO played; informed EVO installer/gameplay PASS on Standard; repaired ATI 8-bit registration/menu/game/map/quit and normal shutdown PASS |
| Guest Tools | Insertion, visible helpers, useful ordinary guest action | Rebuilt native insertion, Network Check/service reachability and report creation/opening PASS; wrong capacities reproduced; final rebuilt disc3/report2 insertion and concise report capacities PASS |
| Clipboard/input/audio | Own fixture text both ways, pointer release, mute/unmute, ordinary guest input | Own text both ways PASS; native Mute state/icon toggles PASS and earlier nonzero SDL PCM observed; physical speaker output unmeasured; pointer ordering/residual and clipboard filename anomaly unresolved |
| Shared Folders | Dedicated host directory, guest read/write and normal lifecycle | Valid path mounts Unix but Finder quit and bus-error shutdown reproduced; disconnected control powers down normally; system-only private arming contrast narrows configuration, cause/repair unresolved |
| Storage recovery | Duplicate, backup/restore, cancellation and retention of owned data | Backup/restore, rollback hash preservation and guest-visible rollback PASS; Duplicate creates independent installed-system copy, new note persists and original note unchanged |
| Memory choices | Separate 128/256/512 MB starts, saved work and normal lifecycle | 128 MB fail-stop reproduced twice, reviewed qualified physical-source fix; informed 128 MB Restart/persistence and 512 MB cold-start/persistence PASS, 256 MB original concurrent control PASS; final idle publication unmeasured |
| Repeated lifecycle | Owned installed Mac startup/restart/shutdown, liveness and persistence checkpoints | Corrected installed same-PID RESET, note persistence and normal POWERDOWN PASS; six further three-minute installer cycles PASS |
| Long-run workload | Sustained ordinary guest work with authenticated periodic checkpoints | ATI/512 MB ordinary session 26 min 46 sec, sampled zero DSErrCode, useful saved note and normal POWERDOWN/exit 0; stopped-image note bytes exact; sustained game stress unmeasured |
| Release bundle | Built-in helper/engine and SheepSSL paths, without dependence on checkout | Full c5dc32dc package/all-seven-helper verification PASS; 7c3c1767 with 128/512 MB informed acceptance; earlier 747 toolbar/report and 583 import/recovery plus ATI 8-bit/normal shutdown PASS |
| Regression/fixes | Reproduce clear failures, review bounded fixes, retest original tasks and eligible gates | Clean c5dc32dc observer 17/17, product 3/3 and substantive CI PASS; Shared Folder product blocker unresolved |

## Measurement plan

For live checkpoints, bind the exact slot lease (`wrapper_pid`, `emu_pid`, `start`,
`rundir`) and verify peer PID before reading RPC snapshots. Record ROM family,
RAM, actual guest VM policy/state, medium and graphics adapter for each arm.
Nonce-tagged UI snapshots and viewed normal-window captures establish actual guest
progress; sampled `$AF0` complements visible outcomes. No hidden-error-free claim
comes from a desktop image alone.

Long-run checks must include useful guest work or state transitions, a live guest
tick/frame witness, owned-data persistence, and authentic shutdown where applicable.
Repetition counts are functional stability coverage, not performance benchmarks.
Resource samples are diagnostic observations; growth without a controlled cause
does not establish a leak. Skipped, blocked and unauthenticated checks are recorded
as UNMEASURED or controller/setup failures, never passing.

## Wave notes

### A — Fresh participant, ordinary app and SDL3 exploration

Entry was the production app with one installed, stopped test Mac. A normal-window
screenshot was captured and viewed before dispatch. The participant owns the GUI
exclusively while the coordinator performs independent read-only work and harness
preparation.

An initial controller obstruction was preserved before intervention: macOS's old
Documents-access prompt covered the guest. The coordinator inspected the actual
UserNotificationCenter dialog and chose **Don't Allow**. Its window disappeared,
the guest remained at Finder, and control returned to the participant. This also
provides direct evidence for the earlier optional-Git folder-access mechanism;
the fixed bundle does not require granting that access.

Further observations, reproduced findings, fixes and exact gate receipts will be
appended as the campaign progresses.

### A — Reproduced disk failure and preboot control

The participant created a 250 MB **Overnight Work** disk. The app timed out and
said the disk was left unchanged while its running panel already advertised the
disk on the Mac. The guest stopped responding to ordinary Finder/menu input.
Owned run `20261207-215249.98603`, emulator PID 98761, was preserved before using
the product's confirmed Force Stop recovery. This was an interrupted exit, not
an authentic guest shutdown.

Separate diagnosis found live `PBMountVol` nested below the idle EmulOp. A sampled
guest async read remained pending; its completion producer and an IRQ root cause
are **not established**. `$AF0` was sampled as `0000`; the UI snapshot timed out,
so that zero does not establish a healthy guest. The QEMU oracle has no equivalent
host `.Disk` RPC mount path; a differential on that path is UNMEASURED.

Same image, same original engine, attached before boot: first attempt
`20261207-221347.9121` exited 133 early in startup, cause unresolved. Retry
`20261207-221746.22637`, PID 22821, reached Finder with **Overnight Work** visibly
mounted, matching VCB/listing state, a nonce-bound UI snapshot and sampled `$AF0`
`0000`. Product Shut Down then produced authentic CUDA POWERDOWN and exit 0.
Arm: v02.28 / guest-controlled VM-on / installed Dogfood Setup 922 system disk /
256 MB / ATI Rage128Ps. This validates the owned disk as a startup control and
bounds the reproduced failure to the live path; it does not prove a fix.

A bounded emulator continuation candidate is separately committed as `d483e86f`.
It stages the mount after the idle EmulOp returns and preserves request ownership,
registers, CCR, stack and continuation PC. Focused byte-model, mailbox lifecycle,
ROM-plan checks and a fresh without-VNC build pass. Independent review and live
VM-on/off acceptance are pending. The app-side timeout now distinguishes an
unserviced request from a serviced/unknown request that may still be in progress;
it no longer trusts the old engine's unchanged-disk assurance.

### B — Fully bundled application

A separate clean checkout at `50b93a87` produced an ad-hoc signed release-style
bundle with built-in SDL3 helper/engine, SheepSSL dependencies and freshly built
Guest Tools. Package verification passed. Its local unpublished label is
`v0.1.0-overnight.50b93a87`; the source offer points to that exact source commit.
The custom source-offer status is explicitly unverified; this is not a published
or notarized release. Original app and emulator artifacts were preserved.

Fresh participant B entered the stopped Mac List in supervisor PID 38997. Lease
`20261207-222845.49477` identifies the engine inside the bundled helper, PID 49636,
rather than the checkout engine. Early startup briefly advertised Running without
a guest window; Bring Display to Front exposed raw `Expected ACK, got -3004`.
A Finder window appeared approximately a minute after launch. Final observations
and outcome remain in progress in `participant-b.md`.

### Visible dialog actions

Participant A's first-start graphics dialog hid **Start Mac** and **Cancel** below
its scroll area at the default 560 × 440 Library size. A source change moves only
the trailing direct action group into a fixed dialog footer; body content still
scrolls. Added real-WebView checks cover both default and minimum 520 × 320 sizes,
button containment and footer stability while scrolling. Independent review passed;
the populated tour passed and its default/minimum screenshots were viewed.

### Reviewed changes queued for live acceptance

The continuation candidate integrated as `eee7e33b`; independent review found a
stale-callback rejection that could still fall through into guest disposal. The
followup `29f7006f` redirects rejection directly to the existing illegal terminal
before cleanup or stack restoration. Exact-byte rejection cases include nonzero
stale pointers and negative controls for the old policy. A second independent
review found that blocker closed. Root's fresh integrated without-VNC engine
build passed (SHA-256 `38b1c987019fa03b1c5a72e6ab4b9f35bd39b0d38a1f15e885de7df552856672`).
These facts permit live testing; they do not establish that the mount now works.

App changes `b212261e` and `118b90fe` keep dialog actions visible, correct timeout
wording, retain running-control scroll position across refreshes for the same Mac,
and let that column gain width with the window while device menus wrap. Source
review found no remaining blocker. Typecheck, 38 writable-volume frontend tests,
2 Rust timeout tests, spec consistency and the updated UI-test build pass. The
populated WebView tour passes; running-control and guest-path live retests remain.

B's resumed session opened the preboot Work Disk and created a guest folder.
Synthetic controller typing produced repeated `a` characters instead of its
intended name; physical typing and cause remain unmeasured. Both participants
observed the toolbar Devices menu lacking the Help-advertised Software Library
route. This reproduces a sampled discoverability failure, not proof the separate
native menu-bar route is absent. Root's nonce-bound checkpoint for bundled helper
PID 49636 retained a valid UI snapshot and sampled `$AF0=0000`. The local-network
permission prompt disappeared before the attempted normal Allow action could be
confirmed; no permission-granted claim is made.

### B — Completed baseline journey and diagnosed Standard stall

The resumed participant opened the startup Work Disk and created a folder, resized
and minimized the guest, requested Restart, reached Finder again in the same
PID 49636, then used normal Shut Down. The retained log authenticates CUDA RESET
and POWERDOWN. Work Disk was absent in post-restart samples: file persistence
across that restart is not established, and this needs its own recovery check.
Synthetic typing, delayed captures and the toolbar's resolution label do not
prove physical keyboard behavior or the guest's actual resolution.

Bring Display to Front left the native window minimized in both immediate and
later inventory; controller restore recovered it. Reviewed change `fbd3c826`
requests restoration only when minimized, preserving the existing maximize policy.
Live restoration acceptance subsequently passed; see the corrected Standard arm below.

Baseline Standard startup at `20261207-223941.65247`, PID 65406, exited 133 just
after ROM admission. No matching crash report was found; fresh report mtimes
belonged to other older events and were excluded by internal PID/time. The
separate earlier ATI startup failure has the same unexplained signal class.
Retry `20261207-224027.72270`, PID 72428, required macOS **Don't Reopen** recovery,
then remained black beyond three minutes. A normal shutdown request did not
complete. The saved host sample shows the CPU thread blocked acquiring the
framebuffer mutex during `video_open()` (301/301 samples), with AppKit still
pumping. Source supports an ownership mismatch between initial main-thread open
and CPU-thread mode reopen; that mutex has no other remaining SDL3 consumer.
Reviewed `8e065e3f` removes this obsolete lifetime lock, preserving redraw joins,
palette and presentation synchronization. Live Standard acceptance subsequently passed; see the corrected Standard arm below.
After evidence capture, the app's two-step Force Stop reached Stopped and an
interrupted lease; this is recovery, not a normal guest shutdown. Sampled `$AF0`
was `0000`, but UI snapshot timed out, so the guest was not scored healthy.

### Candidate startup and test infrastructure limits

The first hidden lifecycle invocation was refused before boot because the source
tree had pending documentation. The next was inconclusive because the preceding
Tauri bundle build had removed the standalone NVRAM creator path; rebuilding the
creator restored it. These are setup failures, not five successful guest runs.

The ready five-attempt batch then consistently exited 5 before guest execution:
the added EmulOp changes the sealed high-ROM dispatch mirror, but its exact
manifest still had the previous expected hash. The existing guard correctly
refused it. A worker regenerated current pins using owned ROMs and added a
regression through that same production guard; independent review and a new live
batch are pending. No manifest bypass was used, and this candidate failure is
separate from baseline's intermittent SIGTRAP.

The graphics footer's populated WebView tour passed in 16.3 seconds; captures at
560 × 440 and 520 × 320 were viewed. An attempted assets-free simulated-running
fixture could not affect the app's authoritative running query through the
controller's script context. Those failures were retained, then that fixture was
removed. No production mock seam was added. Running scroll/width/wrap coverage
will use an actual owned guest; it is not claimed from the assets-free tour.


### Corrected Standard arm — observed live acceptance

The root's informed regression pass used reviewed source through `3fc99ef4`,
engine SHA-256 `ec8777b6f548672aefc49e7d4cba9b31cc35797c160bb20d66f28a8d15a459e2`,
and the production app built through `7f5c0e25`. Lease
`20261207-225501.23527` bound wrapper 23527 and emulator 23686.
Arm: v02.28 / guest-controlled VM actually started (positive
`[XLATE] VM-SHADOW DECLINED` witness) / installed Dogfood Setup 922 system disk /
256 MB / Standard. The sealed guard committed 88/88 sites, 1,637 writes and nine
publications. This is separate from the hidden installer-media loops below.

Startup completed the automatic 1152 × 900 mode reopen and reached a viewed,
drawn Finder desktop. The existing Work Disk folder was visible. After native
minimize, the parent's **Bring Display to Front** changed the same window's
`isMinimized` from true to false without a controller restore action. The running
controls remained at their scrolled position across multiple status refreshes.
The width change was still overridden by `workspace.css`; reviewed `0ac239c2`
moves it to the correct selector. Live width acceptance remains pending.

The app attached its own remembered copy of the 64 MB **OvernightLiveMount**
fixture while this VM-on Mac ran. Request 1 staged at idle depth 1, returned from
its FILL continuation, completed `PBMountVol` with result 0 and retained the
mailbox/frame ownership checks. The new guest volume icon appeared and its empty
root opened, reporting 62.3 MB available. This proves mount and Finder enumeration/opening; a new file
written to that target is **UNMEASURED**. An attempted synthetic New Folder action
instead created a folder on the Desktop, so it is excluded from target-write
acceptance. Delayed guest captures and pointer restoration are recorded controller
limitations, not a confirmed product input defect.

Normal Power → Shut Down reached Stopped, authentic CUDA POWERDOWN, saved NVRAM
and lease exit 0. No Force Stop was used for this arm. Evidence:
`live-mount-standard/` under the raw campaign directory, including bound leases,
boot logs and UI snapshots. Sampled `$AF0=0000` accompanies advancing guest
snapshots; it is not a continuous hidden-error census.

### Corrected manifest and lifecycle repetitions

`3fc99ef4` updates the exact sealed dispatcher/mirror pins without weakening
source or container admission. The production guard/private apply regression
passes nine owned ROM/shape arms and rejects old pins, corrupt source, forged
hashes and the wrong container. Independent review checked the source and actual
before/after output. Baseline pre-CPU refusals remain negative evidence.

The corrected installer batch completed five Finder/start/shutdown cycles with
main-thread capture/release checks and authentic exit 0. Its requested 60-second
settle was accidentally omitted from repeated child commands; those five runs
are therefore not scored as settled trials. `f422ddb8` forwards settle and pointer
verification to repeated/A-B child commands (175 focused runner tests pass).
A second five-run batch then passed with each child's actual 60-second settle,
verified guest pointer movement and authentic shutdown. Raw directories:
`native-lifecycle-corrected5/` and `native-lifecycle-settled-pointer5/`.
Arm: v02.28 / guest-controlled VM not started / private writable ATA copy derived from the universal 9.2.2 installer / hidden SDL3 window and SHM console. These are functional coverage,
not installed-VM-on acceptance or a performance benchmark.

### Restart and native menu followups

`b13a71bf` addresses the baseline's missing Work Disk after same-PID Restart.
Only a closed, uninstalled, drive-zero retained startup path with compatible
protection can be reused. Duplicate live attach remains refused, and no host
handle is reopened. The compiled production reset/attach seam exercises two
retained handles through two resets, plus unsafe negative cases. Independent
source review and focused tests pass. Live restart/remount/file-persistence
acceptance remains pending.

The separate native Devices toolbar defect is reproduced by a small AppKit
probe: mutating an already attached menu hides its first real entry, while
assigning a fully populated replacement preserves all entries. The production
source uses that failing mutation lifecycle. Reviewed `826f6ac8` builds a detached
replacement and adds Software Library under the existing optical eligibility.
MRC ownership and weak action targets were checked separately. Live menu
tracking, Insert/Eject and catalogue navigation remain pending; probe evidence
is `menu-probe/` and is not substituted for product acceptance.

The intermittent baseline SIGTRAP remains unresolved. Successful corrected
startup does not establish that it was fixed. Third-party installation, manual
resolution changes, fullscreen, Guest Tools, clipboard, audio and storage recovery
still need ordinary user trials.

### Gate checkpoint at 23:44

`task-observer` at clean `b13a71bf` passed its observer stages, fresh build,
machine suite and plain JIT gate: 1,463 passed, zero failed, score 100. Its
aggregate verdict is **FAIL**: the offline timeout audit found an unbounded
compiler subprocess in the new mailbox regression. Adding a 60-second compiler
timeout passes four focused checks, followed by the full offline suite:
5,097 passed, 27 retained-fixture skips. The failed aggregate receipt is preserved
under `task-observer-b13a71bf/`; the standalone correction log is
`offline-timeout-correction.log`. Host integration and a clean aggregate rerun
remain pending. CI-deferred portable and ROM-plan stages are UNMEASURED locally;
the gate's CI-certified policy label is not evidence that CI ran.

The reviewed Devices change is integrated at `d14a5816`. A clean full bundle at
that exact source passed package verification, including the built-in helper,
Guest Tools, Python and SheepSSL. It remains ad-hoc signed, unpublished and
unnotarized; its commit archive source offer is explicitly override-unverified.


### C — Independent software and document journey

Fresh participant C entered the viewed, stopped Macs list of full bundle
`d14a5816`, parent PID 70292. Exact lease `20261207-235614.71229` bound guest
71398. Arm: v02.28 / guest-controlled VM started / installed Dogfood Setup 922 /
256 MiB / Standard. Initial goals were installing/using a catalogue title and
bringing in, editing, saving and reopening a supplied disposable note.

The participant expected **Stage Software** to offer games, but it opened
**Insert a Folder of Mac Files**. They used that route to import the legitimate
note folder, then found Software Library through the product's own Help.
Glider PRO downloaded through the catalogue, became a remembered writable copy,
launched, requested 256 colors, and reached actual Slumberland gameplay. Viewed
captures show the glider moving and animated candles. No level-completion or
rendering-correctness benchmark is claimed. A full installer wizard remains
unmeasured.

The note opened in SimpleText. The coordinator's modern LF fixture displayed
line-break squares; no line-ending conversion was promised or measured.
Synthetic controller typing and modifier shortcuts produced literal `a`
characters. Native System Events keyboard actions and clipboard input recovered
the task without coordinator navigation coaching. The participant saved a
readable three-line desktop copy, closed it and reopened the marker and edit.
Original host input stayed unchanged. This establishes same-session disk saving;
the participant's Restart persistence goal remained unmet.

A Documents-access alert obstructed one coordinate action. The coordinator viewed
it but the attempted **Don't Allow** action was refused as the alert disappeared
from the controller's window inventory. No permission-granted claim is made; the
unrelated app process was left alone. Later, the coordinator discovered that a
concurrent hidden lifecycle process could acquire foreground focus. That affects
interpretation of subsequent synthetic input and is excluded from independent
host-input acceptance. Initial download, editing and gameplay preceded that
batch. Future visual trials run without concurrent hidden launches.

The participant exited Glider normally, including its save-game confirmation.
Parent Restart requests did not produce RESET in the preserved run. Separate
source/log diagnosis confirms that a request encountered Glider's dialog, released
the Power key after four idle callbacks, refused unready controls, then stayed
pending after the candidate disappeared. Further explicit requests could not
start a fresh sequence. The initial Power-packet delivery cause remains
unmeasured; the missing retry transition is verified. Full notes and material
viewed captures: `participant-c/`; root checkpoints: `participant-c-root-observations/`.

### Reviewed power and interface repairs

`ea2e0cde` renames the three folder-only **Stage Software** actions to **Insert
Folder**, uses request-acknowledgment toasts rather than claiming the guest has
already restarted/shut down, and gives the custom Power/close decision panel a
scrollable body with a fixed Cancel footer. Root reproduced the clipped Cancel
button in the previous bundle; this panel is separate from the generic modal
footer repaired earlier.

`e97d658a` requires the ready shutdown default control's exact English **Shut
Down** title. Previously any stable ready default could qualify, including Save;
Restart already required its named action. Actual-header tests reject foreign,
empty, prefix/case and localized titles without changing outputs, and a mutation
removing the guard must fail. The English-only/resource-control bound is explicit;
localized and OldWorld live compatibility remain unmeasured. An exact label does
not establish universal Shutdown Manager identity.

`62e23867` admits explicit supersession only before confirmation in WAIT/SETTLE,
after the owed Power key-up. Confirmation history, acknowledgement, pause and
completion block rearming. Cleanup retires owner/dwell/audio state and stale
intent; initial idle-boot queued intent is preserved. Actual handlers/full-FSM
checks and six unsafe mutations cover the boundary, including foreign Save
receiving no Return. Signal bits still coalesce requests: there is no queued,
exactly-once or latest-request-wins claim. Independent reviews found no blocker.

The old run was preserved, then recovered through the product's confirmed Force
Stop. Its lease records **interrupted**, not normal shutdown. Console RPC pointer
input was refused for the diagnostic caller; that ownership boundary was not
bypassed. Ordinary native keyboard navigation remained usable.

### Corrected power, retention and foreign-dialog live acceptance

A clean release-style `62e23867` bundle passed package verification. Its private
unpublished source offer remains override-unverified and signing remains ad-hoc.
Root's informed pass used parent 15366 and exact lease
`20261208-003646.15734`, guest 15893. Arm: v02.28 / guest-controlled VM (positive
started witness during initial boot) / installed Dogfood Setup 922 / 256 MiB /
Standard. This pass requested the ADB trace flag; no separate original-delivery
cause is inferred from that request.

Viewed actual Power panels at 560 × 440 and 520 × 320 retain Cancel completely.
At minimum size, the choices scroll while Cancel stays fixed; clicking Cancel
returns to the running Mac. The corrected folder label is visible. The preceding
bundle's Devices toolbar also showed its first optical item and Software Library;
the Library action successfully opened the catalogue. Menu tracking was observed,
not an instrumented count of rebuilds during tracking.

Normal parent Restart produced authentic CUDA RESET in the same PID 15893.
The retained startup Work Disk was reused without reopening its handle; the
returned Finder showed **Overnight Work**, **OvernightLiveMount** and **Glider
PRO**. Reopening the saved system-disk note showed the exact three lines, marker
and edit. This verifies note persistence and all three remounts; a new write to
the LiveMount target remains unmeasured.

Root then intentionally modified the disposable note and opened SimpleText's
Save confirmation. Its copied live default was **Save**. Host shutdown produced
a balanced Power press/release and observed that same candidate. Two bound,
nonce-tagged snapshots show the Save prompt still present over **2,000 advancing
guest ticks**, sampled `$AF0=0000`, and no automatic confirmation/lifecycle marker
in that request window. Root then chose Save manually. A fresh native shutdown
request logged explicit supersession of the unconfirmed phase-3 attempt, a fresh
balanced Power sequence, the real **Shut Down** control ready for 30 guest ticks,
and authentic CUDA POWERDOWN. NVRAM saved, parent reached Stopped and lease exit
was **0**. No Force Stop was used on this corrected pass. Evidence:
`power-live-62e23867/`, including full final boot/lease, exact snapshots and viewed
persistence/foreign-dialog/default/minimum captures.

### Longer repetitions and gate followups

At clean `5ca823b5`, six more hidden installer cycles each passed with an actual
180-second settle, verified pointer movement and authentic shutdown/exit 0.
Arm: v02.28 / guest-controlled VM not started / private writable ATA copies from
immutable universal 9.2.2 installer media / SHM console. They overlap the end of
C's session and later informed work, so neither their timings nor the overlapping
host-input actions are isolation/performance evidence. Artifacts:
`native-lifecycle-long6/`. All guests were stopped before further gates.

`product-smoke` at clean `5ca823b5` passed 3/3 stages, including 512 Rust tests
and the real surface tour. Its 104 ignored entries include isolated/retained
controls and two private-media cases. The explicit private-storage runner then
passed both real-ISO cases (graft and installed partition reorder) in 61.63
seconds. New power/UI code still needs its own full branch-tip gates.

CI at `5ca823b5` passed machine, tool, Rust, source and documentation jobs, but
one e2e admission negative control timed out after 60 seconds with no child output.
The unchanged private-root case passes locally in 1.60 seconds; the stuck helper
and a CI-specific cause remain unmeasured. The failed-job rerun then passed on the same source (`run_attempt=2`), without a
timeout increase or product-code change. Its original cause remains unmeasured. Raw logs:
`ci-5ca823b5/`. Fresh eligible gates and CI for the new code remain pending.

### Completed local gates for the power candidate

The full `task-observer` invocation at clean **e742b49c** passed **16/16**
stages with CI steps explicitly enabled locally. This includes fresh build,
177/177 portable tests, ROM-plan checks, authoritative plain JIT **1,463 passed,
zero failed, score 100**, offline **5,097 passed / 27 retained-fixture skips**,
and host integration **27 passed**. Machine suite aggregate: 32 ALL PASS;
five advisory FAIL strings remain advisory, rather than a failed aggregate.

The preceding attempt at 5702c084 stopped at runner inventory because the new
retry regression was absent from `test-tools-ci`. e742b49c adds that registration;
its inventory passed 27 checks and its aggregate-import regression passed,
including six rejected unsafe mutations. No host lock or gate was bypassed.

`product-smoke` at clean **5702c084** passed **3/3** stages, including the
release-style build and real surface tour. Its only subsequent code delta is the
test-runner registration; the receipt is not relabelled as e742b49c. Complete
receipts and logs are retained under `task-observer-e742b49c/` and
`product-smoke-5702c084/` in the private evidence root. These local results do not
replace CI: the new pushed tip has repeated an admission-test timeout, under
investigation. Further independent visual trials continue on the built
62e23867 production source; later commits so far change reports/test registration.

### Optical title consistency followup

The informed native-menu captures exposed an opaque staged SHA filename in the
Eject label. Source diagnosis found that native chrome and console device status
used `fileName()` while other surfaces used the existing remembered title lookup.
Both now use `discLabelFor()`, retaining filename fallback for unknown media.
Independent review found no source blocker: title saves precede insertion/update,
and normal chrome polling recomputes the payload and its deduplication key.
Existing disc-title/console helper tests passed **17/17**, and typecheck passed
with the supported Node 26 toolchain. Live rebuilt-menu verification is still
pending; the running independent participant retains the earlier build.

### Fresh participant D: tools discovery and writable-volume persistence

D started from the stopped Mac in a fresh context, with no source or prior findings.
The 62e23867 full bundle ran parent 42282 and guest 43296, bound to lease
`20261208-013524.43135` (wrapper 43135/start 1796690124). Arm: v02.28 /
guest-controlled VM started / installed Dogfood Setup 922 / 256 MiB / Standard.
The positive VM heap witness is present in the bound boot log.

Help taught D to use Devices → Optical Drive → Insert Guest Tools or CD/DVD
Settings. After ordinary ejection completed and the drive was empty, neither
route exposed that action. Root viewed `participant-d/02-no-guest-tools-cd.png`;
the native menu observation was accessibility-only. Source diagnosis confirmed
the focused editor omitted the existing group and native menus omitted its
command. bd7013a6 restores both routes using the shared readiness/status and
existing insertion path. Unknown status remains disabled, with update/reason
feedback and bounded concurrent status warmup. Independent source review found no
blocker; 54 focused checks and supported Node 26 typecheck passed. Native build,
actual insertion, Network Check and Guest System Report remain pending.

D downloaded and remembered the writable Escape Velocity Override installer,
reached its real license screen and initially declined under the conservative
participant brief. The original boundary is preserved. A separately labelled
informed followup was authorized within the user's ordinary third-party trial
installation request; no purchase, account or paid commitment is authorized.
Installer completion is not claimed at this checkpoint.

D imported the supplied CR-text fixture through Insert Folder and opened it in
SimpleText. Synthetic typing produced an `a` run; Undo removed it and clipboard
paste produced the intended edit. Save As selected **OvernightLiveMount** as the
explicit destination. After normal Restart, D opened that volume's one file and
reopened its edited contents with the original D marker intact. Root viewed the
actual destination, post-reset folder and reopened-content captures (06–08), and
the exact bound log records authentic guest RESET with retained Work Disk reuse.
This verifies a new write specifically to the runtime-mounted volume and
persistence across same-PID reset, closing the earlier write-coverage gap.
Further display/window and installer followups are still in progress.

### New CI failures and bounded diagnosis

At e742b49c, CI passed machine, Rust, configure, source, unit and documentation
jobs, but e2e-harness-units repeated the 60-second admission negative-control
timeout and also timed out an inherited-slot fixture after 15 seconds. The
private local cases pass; the exact slow helper remains unknown. e48ff175 adds
test-only bounded trace-tail/process-tree evidence to the former timeout, retaining
its deadline, stderr assertions and original TimeoutExpired. Local narrow checks:
13 passed / one Linux-Bash-only skip. Actual Bash trace routing remains unmeasured
on this host; inherited-FD transport and the 16 KiB cap were tested independently.

The tools CI failure was separate: its RPC bounds-rejection fixture sent END in a
later write after invalid arguments. The real server can reject and close before
that write, producing EPIPE. A 25 ms delayed-END control reproduces the original
assertion locally. The test-only correction batches the entire frame in one send and requires its
full length, preserving FAILURE, peer-close, side-effect and healthy-peer checks.
Ordinary and delayed-receive controls pass; production RPC behavior and timeout
lengths are unchanged. Raw evidence:
`ci-e742b49c/`. These CI failures are retained, not relabelled as local passes.

### D completed installation and ordinary shutdown

The informed EVO followup reviewed the remaining free-trial terms, accepted the
ordinary 30-day installation without payment or registration, and completed Easy
Install onto the owned system disk. D separately launched the installed EV
Override application, created a disposable default pilot/ship, and reached actual
starfield gameplay beyond the main menu. Root reviewed the material captures.
D quit the game, requested ordinary shutdown, and returned the parent to Stopped.
The bound lease records **exit_status=0**, with authentic CUDA POWERDOWN and NVRAM
save. No Force Stop was used. Captures 11–16 and the immutable first-attempt
boundary remain in `participant-d/`; full final boot/lease are preserved in
`participant-d-root-observations/`.

D also approved 800 × 600 through the resize/Browse dialog. The bound log confirms
successful Begin/Set and authentic DMEnd after 300 guest ticks. The toolbar first
showed the prior host viewport 902 × 702, then settled to 800 × 600. This was a
transient label problem, not a final wrong-mode result; cropped Finder icon
positions do not independently establish a framebuffer defect. Source review
found the native Display & Resolution action opens disabled startup settings.
The corrected action uses existing explicit Browse/confirmation; automatic drag
lock remains distinct from deliberate choices. Labels now use validated guest
snapshot geometry with process-generation protection, never host viewport or
proposal dimensions. Twenty-nine behavioral tests and Node 26 typecheck passed;
independent review found no source blocker. Rebuilt live acceptance is pending.

### Informed chooser and storage recovery acceptance

On the full 62e23867 bundle, root selected an empty ISO named with spaces and Ω
through the real native chooser. The app refused it and disabled Continue.
Canceling the picker retained the refusal; selecting an independent read-only
APFS clone of the supported ISO with the same filename characteristics produced
supported-v02.28 recognition and enabled Continue. Step 3 → Back retained the
selection and recognition. Cancel → Discard ended setup without another Mac.
The native controller sometimes reported AX Open failure despite eventual action;
actual page outcomes were inspected separately. Evidence: `native-chooser-results/`.

Back Up Now on the stopped owned Mac created a 4 GiB copy-on-write system-disk
backup. Whole-file SHA-256 matched the source, with distinct inodes. Root then
booted Standard, created two ordinary Desktop folders and shut down normally.
Restore through the app preserved the newer disk as a rollback backup and selected
the older backup. Before boot, the active restored disk exactly matched the older
hash, while the rollback exactly matched the newer hash; installed startup-role
metadata was retained. A fresh boot showed the two new folders absent, the
original folder present, and all four remembered volumes remounted after their
normal 15-second settling period. Both guest runs ended in authentic POWERDOWN /
exit 0. No disk was mounted on the host. Evidence: `storage-recovery/`, with hashes,
backup metadata, viewed captures and exact leases/complete logs.

### Fullscreen rendering finding and bounded next observers

During the first recovery-test run (guest 88884, lease
`20261208-020452.88724`), native fullscreen entry/exit preserved the guest and
restored the original window dimensions. Fullscreen was observed only through
AX and read-only RPC; **no fullscreen screenshots** were taken. Bound observations
show host fullscreen 2560 × 1600, guest 1152 × 900, then windowed host content
1152 × 900 and advancing guest ticks 6,204 → 8,151, with sampled `$AF0=0000`.

After exit, toolbar button glyphs/titles remained blank while CPU text updated and
AX names survived. Root reproduced the pixels with both Orca and native
window-only capture. Cause remains unresolved: no blind toolbar reconstruction or
redraw fix is claimed. New default-off `NS_HOST_INPUT_TRACE` observers capture at
most eight AppKit lifecycle snapshots per controller and bounded native pointer /
USB handoff receipts. They preserve input dispatch and existing lock/guest-read
behavior. Extracted input fixture: eight checks passed; observer/runner inventory:
27 passed. Headless Cocoa fixture verified disabled silence and eight-snapshot
cap. Independent source reviews found no blocker. Real enabled-observer behavior,
AppKit cause and pointer attribution remain unmeasured until the new bundle runs.

### 03:25 checkpoint: rebuilt features and a confirmed startup crash

The complete dfede5ae bundle passed package verification, including its engine,
helper, Python, Guest Tools and SheepSSL payloads. It is an unpublished ad-hoc
build; the commit-archive source-offer override was explicitly unverified.

On Standard / v02.28 / installed Dogfood Setup 922 / 256 MiB / guest-controlled
VM, the rebuilt native Devices menu showed the readable staged-disc title,
disabled Guest Tools insertion while occupied with a reason, and enabled it when
empty. Actual insertion exposed the guest helper files. Network Check reported
10.0.2.15 and reached SheepSSL at 10.0.2.2:4430. Guest System Report created and
opened its Desktop report. The native Display action opened the real Browse
choice; Cancel preserved 1152 × 900, and explicit 800 × 600 succeeded with Lock
Resolution enabled, authentic DMEnd and matching guest snapshot geometry. These
outcomes are bound to guest 8195, lease `20261208-022430.8037`, normal exit 0.
Evidence: `dfede-unarmed-live/`.

The first armed dfede5ae launch, guest 12806 / wrapper 12648 / lease
`20261208-024101.12648`, exited **134**. Its preserved exception says AppKit
`nextEventMatchingMask` must run on the main thread. The stack reaches it from
SDL window-frame synchronization through the RPC worker. Source diagnosis found
`run_sdl_main_sync` executed its callback inline on a worker when the main loop
was inactive or scheduling failed. 10519ab77 now refuses both worker fallback
paths; the parent can retry frame restoration. Focused ASan/unsafe-mutation
checks and independent review passed. A new complete bundle and repeated live
starts remain pending. This measured 134 exception does **not** establish the
cause of the earlier unresolved 133 exit.

Archive/code search found no matching local exception record. The retained
trajectory audit returned **UNDETERMINED**, without an eligible QEMU control or
armed guest landmarks; it is not an oracle pass for a host AppKit/RPC failure.
The old-bundle retry showed macOS's crash-recovery prompt; choosing Don't Reopen
allowed Finder to appear. That recovery is separate from fixed-build acceptance.

### Pointer evidence and transactional USB repair

The retry, guest 16668 / wrapper 16510 / lease `20261208-024426.16510`, ran the
same installed Standard arm, with a positive VM heap witness and sampled
`$AF0=0000`. Read-only RPC bound the exact lease and peer PID; no input-RPC
ownership check was bypassed.

A short CUA coordinate click produced native button coordinates (0,0), no new
motion, and unchanged cursor (4,4). That attempt is a controller delivery limit.
An Orca foreground click produced the correct SDL/guest target (540,144), but
Down followed motion by 54.8 ms while the guest observation was (185,104) and USB
still held correction (177,20). Up followed at 109.9 ms with residual motion;
the actual image showed an unintended drag selection. A settled same-position
repeat selected the intended folder. It is a repeated click, not a pure
move-then-click trial. MTemp ultimately read (533,143), seven pixels from target;
that is outside the controller's declared one-pixel deadband. MTemp, RawMouse and
Mouse/event position are distinct observables; the last was unmeasured.

An actual-source offline control proves unchanged RawMouse can leave a residual
absorbing state after one emitted correction. It does not explain why the live
last correction produced no observed movement. No gain, retirement or sequencing
workaround is included. Blocking waits would also obstruct CPU/event paths.

Source inspection separately found HID state consumed before report-buffer DMA
success. 3cfdbf55 + ffb80dd6 generate against a value copy and commit after a
successful buffer write. Quiet NAK still commits legitimate overflow maintenance;
independent review caught that requirement in the first candidate before root
integration. The final production-device fixture passes **332 checks** and
rejects both original failed-DMA consumption and the first candidate's quiet-NAK
regression. Later TD/ED writeback is outside this transaction. No evidence yet
links DMA failure to the live wrong click or residual. Full build/gates and live
new-bundle input acceptance remain pending.

### Fullscreen isolated from SDL, clipboard and keep-running recovery

The unarmed dfede5ae run reproduced blank toolbar content after fullscreen, so
the observer is not required for the failure. Armed retry metadata retained
nonempty titles/images and visible nonzero custom-view geometry. Lock/Mute symbol
objects change during normal synchronization; not every image identity persists.
Minimize/restore did not heal the blank pixels.

A separate, source/hash-bound AppKit-only probe copied the exact production
controller into an ordinary NSWindow, without SDL, Metal or a guest. Both baseline
PID 42530 and treatment PID 46401 reproduced blank toolbar button contents after
fullscreen while content controls and CPU text remained drawn. An explicit
one-shot custom-view layout/display invalidation did not repair it. Bounded
ancestor snapshots showed no new collapse, replacement or hidden/alpha change.
The glass-effect branch is a hypothesis boundary, not a diagnosed OS defect.
Both probes quit normally. Only windowed captures were taken; no fullscreen
screenshots. Evidence: `appkit-toolbar-probe-20261208/`.

The original report was selected/opened normally and copied with guest Select All
and Copy. Host clipboard content was read only after that known copy, checked for
the report prefix and preserved as `original-system-report-clipboard.txt`.
This verifies guest-to-host text in addition to the prior host-to-guest fixture.
The report's legacy capacities disagree with Finder (for example 48 MB versus a
6 MB Glider volume). An unintegrated extended-query prototype ran through ordinary
Insert Folder after its MacBinary forks were materialized as a native APPL file.
It created/opened a report, but displayed zero free bytes and incorrect totals.
That failed result and its copied text are preserved; ABI and formatter behavior
are under investigation. A static layout assertion alone did not establish a
correct live report. No capacity fix is claimed.

Close Window & Keep Running removed the guest's windows while the exact PID/lease
continued and guest ticks advanced 133662 → 134174. Bring Display to Front restored
the same window and open report. Subsequent ordinary shutdown produced authentic
CUDA POWERDOWN, NVRAM save and exit 0. No Force Stop was used. Full final lease/log,
read-only snapshots and captures are in `dfede-armed-retry/`.

### Latest CI admission fixture followup

At dfede5ae, CI passed Rust, app units, machine, source contracts, configure,
harness and documentation jobs. Tool units failed an unlocked admission-race
control: two reclaimers paused, but the fixed observation window saw peak one.
a78db308 replaces sleeps with removal-boundary rendezvous and an actual flock
contention witness for the locked arm. Both unlocked payloads must really coexist
before either can finish; production admission and deadlines are unchanged.
A controlled four-second payload delay reproduces the old peak-one result and
passes with the new rendezvous. Independent review found no blocker; root's four
focused cases passed in 13.689 seconds. The initial root invocation used the wrong
module path and failed import before tests ran; rerunning from tools corrected
that invocation. New CI remains pending. Earlier failures are not relabelled.

### 03:45 checkpoint: two repaired-bundle starts and qualified report values

The complete ffb80dd6 bundle passed package verification. Its first ordinary
Standard start, parent 75105 / guest 75600 / wrapper 75439 / lease
`20261208-032713.75439`, reached Finder and normal POWERDOWN / exit 0. Arm:
v02.28 / installed restored Dogfood Setup 922 / 256 MiB / Coherent Memory /
guest-controlled VM, with the positive heap witness. Full lease/log, viewed
captures and nonce-bound snapshots are in `ffb-live/start-1/`.

The corrected decimal-report prototype ran through ordinary folder insertion,
created/opened a report and copied its known text back to macOS. Exact totals and
free bytes now agree with independent Finder checks: system 4,293,926,912 total /
3,725,262,848 free; LiveMount 67,076,096 / 65,359,872; Glider PRO 6,352,896 /
405,504 (Finder 6 MB / 396 K). Raw 32-bit words corroborated the decimal strings.
The packed structure/glue remained unchanged; unsupported guest long-long printf
was the prototype output defect. The final source removes probe verbosity, keeps
qualified exact byte counts or Capacity unavailable, registers the regression,
and increments report component to 2 / disc to 3. Independent review passed.
Final helper/disc delivery was subsequently verified in the 74703e6c run below; packaging must
use the newly rebuilt seven-helper directory, not the old cached report binary.
See [the focused report note](GUEST-REPORT-VOLUME-CAPACITY.md).

A second ordinary ffb80dd6 start selected ATI, guest 97232 / wrapper 96965 / lease
`20261208-033634.96965`, on the same installed v02.28 / 256 MiB / guest-controlled
VM-started arm. Two early worker calls hit the new inactive-main-loop refusal
in-band; the guest subsequently reached actual Finder. Thus the repaired refusal
path was reached live, not inferred from absence of another exception. The earlier
133 exit still has no attributed cause.

Native Browse changed 640 × 480 at 32 bits to 1280 × 1024 at 16 bits. Actual guest
PixMap, nonce-bound screen geometry, viewed Finder and authentic DMEnd success
agree; the host's converted RGBA surface is not used as a guest-depth witness.
Initial incomplete Desktop drawing at tick 1008 was a transitional capture;
settled Finder was viewed at tick 2321. No startup failure is inferred from that
first image.

### Fresh participant E exposed a read-only import failure

E received only a neutral saved-Mac task, an immutable 4 GiB installed-system
clone with spaces/Ω in its name, and a stopped-library entry screenshot. The app
promised to copy the source without using/changing it, then refused the 0444
source at step 2 as target not writable. It also incorrectly advised selecting an
installer CD. Root separately viewed `participant-e/02-import-refused.png`.
E preserved the first attempt, explored visible Help, discarded setup and handed
back the stopped library without creating a Mac. ATI work, note recovery and
report collection on an imported Mac were **not completed** by this trial.
Help observations are not successful network/report measurements.

Source diagnosis found the original passed as writable --system to launch
preflight; clone/copy also retained source permissions without making its owned
system copy writable. 74703e6c adds an explicitly preflight-only readable
--import-source role, preserving normal writable launch admission and existing
media/profile/ROM checks. Only the verified owned staging copy gains owner-write
permission and a read/write-open proof before publication. Import failures now
use task-appropriate guidance. Reported focused checks: 133 launcher, 23 UI,
Node 26 typecheck and three actual Rust tests, including APFS clone and forced
full copy, source SHA/mode preservation and writable owned outputs. Independent
review found no blocker. The first fixed-bundle continuation accepted selection but failed at Create; see the creation-path followup below. Import/recovery acceptance was pending here; the later 583bda6d continuation below completed actual creation, exact-note recovery after Restart and normal shutdown.
ACL-only permissions, unusual ownership/modes and privileged invocation are not
established by the ordinary-user 0444 test.

### ATI game palette boundary and safe recovery investigation

The installed EV Override application was launched normally on the second ATI
arm at 1280 × 1024. It switched the guest to 8-bit colour. The host retained the
old Finder pixels while bound snapshots showed EV Override and advancing ticks
through 23,380, with sampled DSErrCode zero. This is a stale display, not a healthy
gameplay pass. The native diagnostic reports an unavailable zero-seed, size-zero
CLUT followed by unsupported live PixMap. The indexed PixMap tuple is already
accepted; the native host-thread reader did not obtain a qualified palette.
The earlier inference that this arm needed a DAC palette producer is withdrawn:
subsequent owner-bound typed reads found a full authentic active screen table.
A synthetic palette or removal of validation is not a verified repair.

On the same installed Dogfood Mac OS 9.2.2/v02.28, 256 MiB Coherent guest-VM-on
arm, 17 read-only transactions verified the exact lease and RPC peer before and
after each transaction (2328 guest bytes total, private packet
`ati97232-readonly.json` under the overnight dump directory). The same PixMap
`0x0012f9b0` and table handle `0x000432ac` resolved through typed reads to table
`0x010285f0`, seed 2017, flags `0x8000`, size 255. All 256 entries were read;
header and the complete published GDevice/PixMap chain remained stable across
checks. The older scanout log instead named table `0x00f55630` with zero header.
No simultaneous flat-versus-translated serving differential was measured.

Source inspection establishes the serving mechanism: native ATI metadata used
plain off-thread `ReadMacInt*`, while the typed read guard resolves Coherent
logical pages and applies the existing per-chunk architectural-generation policy.
The proposed
repair shares that existing guarded RAM read branch for native ATI metadata,
keeps its 12-attempt bound, and requalifies chain/table identities and headers.
BAR0 VRAM access and strict device-table/256-entry/nonzero-seed requirements
remain. Per-chunk generation validation is not an atomic whole-PixMap snapshot.
Offline production-body fixtures cover remapped and split pages, generation
retry/refusal, unmapped/MMIO refusal, corrupt pointers, table/chain mutation and
unarmed parity. Fixed-bundle 8-bit pixels and normal application use were still required here; the later 583bda6d trial below completed them. This source repair alone was not a gameplay pass.

The ordinary native resolution chooser remained reachable, but preserved the
current 8-bit depth in all choices; it could not restore 16-bit colour through
that route. Root canceled without changing modes. Physical Escape and Quit did
not dismiss the guest registration prompt; no Return or hidden registration
control was activated. After bounded read-only diagnosis handed ownership back,
root preserved the full run and used the product's specifically named Force Stop
confirmation. The lease records **interrupted**, not authentic POWERDOWN or exit
0. Regression against an earlier build and the simultaneous serving-view differential remain unmeasured; later 583bda6d functional 8-bit acceptance is recorded below. Final lease/log are in `ffb-live/start-2-ati/`.

The isolated fullscreen visibility differential has been integrated as 95194614:
AppKit retains ownership of runtime toolbar presentation. Initial setup, fullscreen
state/menu updates and size restoration remain. Independent review inspected
both differential captures and found no source blocker. Two patched-bundle round trips subsequently passed below. Older supported macOS
remains visually unmeasured.


### 04:10 checkpoint: fullscreen and final report acceptance

The complete 74703e6c app ran Standard / v02.28 / installed restored Dogfood Setup
922 / 256 MiB / Coherent Memory / guest-controlled VM, with its positive heap
witness. Exact binding: parent 47145, guest 54073, wrapper 53907, lease
`20261208-035350.53907`.

Two fullscreen round trips retained the actual 1152 × 900 × 32 guest screen and
restored the original host content frame (704,334,1152,900), window 1152 × 940.
Bound ticks advanced 1,792 → 4,177 → 6,261 → 10,256 → 10,904, sampled DSErrCode
zero. Both post-exit captures were viewed: all toolbar button glyphs/titles
remained visible and CPU text updated. Actual Power and Devices menus opened
and were inspected after the second exit. During fullscreen, AX exposed the
native toolbar and RPC reported host content 2560 × 1560; permanent absence or
hover behavior is not claimed. No fullscreen screenshots were taken. Evidence:
`747-live/standard-1/`.

The native Devices menu showed Guest Tools Update Available, disabled insertion
with an occupied drive, and enabled insertion after ordinary guest ejection.
Actual updated disc insertion exposed the helper folders. Guest System Report
created/replaced and opened a concise report; its copied known text is preserved
as `final-bundled-system-report.txt` (993 bytes). Glider total/free remained
6,352,896 / 405,504 bytes; system total 4,293,926,912; the report contained no legacy
or raw prototype diagnostics. Package verification had independently compared
both embedded forks of all seven helpers against the supplied artifacts,
including report component 2 / disc 3. This closes final bundled-report delivery
for this arm, not every filesystem or capacity above 4 GiB.

The final report-open snapshot at tick 34,999 sampled DSErrCode zero. Ordinary
quit and shutdown then produced authentic CUDA POWERDOWN, NVRAM save and exit 0.
Full final lease/log and thirteen viewed windowed feature captures are preserved.
No Force Stop was used on this pass.

### Creation-path import followup and build integration

E's first informed continuation on 74703e6c accepted the same read-only source at
selection, reached Review, and failed at Create & Start with the same original
source writable-target refusal. Root viewed `participant-e/09-create-error-visible.png`.
No guest/new Mac was created. This is a second preserved failure, not import
acceptance. E handed back control at the error; root discarded the unfinished
setup through its ordinary confirmation.

The missing caller was Tauri `create_vm`, which still repeated ordinary --system
preflight. 7f3d6835 makes selection and creation share source-role preflight.
The added isolated test invokes the real creation entry, Command child and sheep
parser/storage checks, with only synthetic ROM discovery/build readiness stubs.
It reproduces the original permission failure before the correction, then checks
selection, refusal before allocation, successful creation, writable owned output,
source byte/mode preservation and no staging residue. Four focused Rust and four
launcher controls passed; independent review found no blocker. Real creation and recovery were pending here; the subsequent 583bda6d continuation below passed both.

The first e75d2f11 full build failed before packaging because the new video
metadata reader lacked the canonical PagedMmuEnabled declaration. A private trial
including the heavy CPU header exposed legacy isfinite macro pollution and also
failed. 583bda6d instead places the existing C++ gate declaration in its
lightweight paged-MMU API and imports it from the CPU header. The gate implementation
is unchanged. Independent review and an actual release-style engine compile/link
passed; the full 583bda6d bundle then passed package verification with the new
seven-helper input. No e75 app was produced or used. Failed and successful build
logs/receipts are retained separately; subsequent ATI 8-bit acceptance is recorded below.

### Additional settings and CI observations

On the stopped owned Mac, Shared Folders selected a dedicated host directory
containing only an owned text fixture. The app retained the selection for the
next boot; guest Unix-volume access remains unmeasured. No guest disk was mounted
on the host for this preparation.

A deliberately invalid file with a WAV extension was refused on actual content
signature, and the previous SheepStation chime remained selected. A generated
quiet PCM WAV with spaces/Ω in its name was then accepted and copied into the
owned Mac; the complete copied-file hash matches the source (22,094 bytes).
Audible playback remains unmeasured. The generic Something Went Wrong framing
for invalid sound input is a possible polish followup, not a validation failure.

CI at 2fb2fb08 failed the admission timeout again, now with an in-band trace:
ancestry traversal repeatedly spent several seconds in ps parent queries before
the unchanged 60-second timeout. The bounded process census also timed out.
No generic host-load cause or ownership bypass is inferred. A separate port-test
failure read an empty readiness file during write_text's create/write interval.
8e9df2ef publishes through a closed temporary file and atomic replacement;
controlled open-to-write delays 0/0.15 seconds retain SIGTERM/exit/lock checks.
Three focused cases passed; independent review found no blocker. The subsequent Linux ancestry repair and focused differential checks are recorded below; new eligible gates and loaded-runner CI acceptance were pending here.

### Participant E: actual import and restart recovery

The second informed continuation uses complete bundle 583bda6d, parent 5474,
guest 7635, wrapper 7477, lease `20261208-041254.7477`. The same immutable
read-only source now passed selection and actual creation, then reached Finder
with ATI / v02.28 / installed universal 9.2.2 / 256 MiB / Coherent Memory /
guest-controlled VM started. Its positive heap witness appears in the bound log.
Root observed a distinct owned 4 GiB system inode, mode 0644; the original remains
0444. The confirmation authorizes a full copy if cloning is unavailable; its
wording alone does not establish which method actually ran.

The participant's first save was incomplete, exposed by the unsaved-document
prompt on Restart. The preserved recovery saved through that prompt, completed
authentic same-PID RESET, and reopened the document with exact text
`Participant E saved Mac trial`. Root independently viewed
`participant-e/14-note-recovered-content.png`. Controller-generated repeated
characters, wrong turns and the failed initial save remain in the notes; the
recovered result does not replace them.

A resolution chooser opened before Restart remained behind the guest window.
Confirming its old 800 x 600 choice after Restart produced the visible generic
screen-change error and retained 640 x 480. Root viewed
`participant-e/16-resolution-error.png`; this is not a fresh post-restart
mode-change failure. A fresh chooser and the hidden/retained-dialog recovery need
separate evaluation. The participant subsequently viewed System Profiler (9.2.2,
256 MiB built-in / 257 MiB virtual) and the app-created bug-report ZIP through
Show Files. Network connectivity was not verified. Later unsaved document input
was discarded at the shutdown prompt, preserving the already verified saved
note. Root verified authentic POWERDOWN, NVRAM save and exit 0. The complete final
lease/log and the original source's unchanged SHA/0444 mode are preserved in
`participant-e-root-observations/`. The agent handed back both Macs stopped.

### CI manifest assertion followup

The 2fb2fb08 Rust job also failed `the_shipped_manifest_is_valid`: its hardcoded
disc-version assertion still expected 2 after the deliberate component-2/disc-3
report update. The job reports 496 passed, one failed and 101 ignored. Its full
failure log is retained as `rust-2fb2fb08-failed.log`. Updating this assertion to
the shipped version does not change disc generation or the product. The exact
focused test passed (one passed, zero failed); independent review confirmed the
deliberate manifest bump and found no blocker. A full new Rust suite/CI result
remains pending.

### Linux ancestry CI repair

d37f7e5a replaces only Linux ancestry-edge ps/tr subprocesses with builtin reads
of fixed `/proc/PID/status` paths. Unique numeric Pid/PPid fields must match the
queried process; malformed, missing, unreadable and self-parent records fail
closed. Every present lock must still pass the original ancestry predicate.
There is no cross-check cache, timeout extension, lock bypass or ownership change;
Darwin keeps the original ps path. Kernel proc documentation identifies the
fields; the actual production-script differential supplies the behavioral check.

An isolated Linux container (uid 1000, network disabled, read-only source, no
guest assets) passed eight controls. Six real-holder scenarios compared exact
old 583bda6d source against the candidate with delayed/counted ancestry-only ps
queries: old counts 1/1/2/4/4/6, candidate zero throughout. Return status, run
markers, normalized receipts and owner bytes matched. Elapsed times are
diagnostic, not a loaded-runner performance claim. Six Darwin fallback/parser
controls passed; independent review found no blocker. Receipt and original logs
are `linux-lease-ancestry-receipt.json` and the Linux/Darwin differential logs in
the private packet. The unchanged larger Linux pytest parametrization and full
new CI remain unmeasured.

### 04:28 ATI 8-bit bundled acceptance

Root cold-started the stopped owned imported Mac through the complete 583bda6d
app. Binding: parent 5474, guest 25910, wrapper 25731, lease
`20261208-042352.25731`, ATI / v02.28 / imported installed universal 9.2.2 /
256 MiB / Coherent Memory / guest-controlled VM started. A fresh native Browse
choice changed 640 x 480 x 32 to 1280 x 1024 x 16, with actual PixMap/snapshot
geometry, viewed settled Finder and authentic DMEnd osErr 0. The gray surface
captured before deferred End completed was transitional, not a failure.

The installed EV Override then changed to actual 8-bit color. The authentic
256-entry CLUT was qualified live and its palette fades rendered; actual viewed
pixels showed the registration dialog, animated title/menu, existing disposable
pilot, gameplay and map. Root selected the visible Not Yet trial control, entered
the ship, opened its map with M, closed through the visible Done control, and
quit through the game's ordinary confirmation. No registration/purchase, hidden
control, synthetic palette or guest-memory write was used. Sampled ticks advanced
5,727 -> 6,690 -> 8,856 -> 9,926 -> 12,225 -> 13,849 with DSErrCode zero.
Transient palette qualification refusals occurred during table transitions;
subsequent live entries and rendered output were observed, not a zero-refusal
claim. Synthetic clicks sometimes required a settled second click; earlier
pointer-ordering/residual concerns remain unresolved.

Viewed Finder returned after ordinary game quit. Native Power -> Shut Down then
completed authentic POWERDOWN, NVRAM save and exit 0. The first generic Stopped
wait matched the other Mac and was not a success witness; the exact imported-Mac
wait and final lease/log established the outcome. A following Return attempt
was refused because the guest had already exited, so it delivered no input.
No Force Stop was used. This is functional acceptance on the imported owned
copy, not an interleaved timing/mechanism comparison against the earlier disk.
Full lease/log, nonce-bound snapshots and twelve viewed windowed captures are
preserved in `583-live/ati-import/`.


### 04:43 integrated gate and fixture followup

At clean 2d564989, product-smoke passed all three stages: offline check/build
725 seconds, surface tour 65 seconds, full Rust suite 514 passed / zero failed /
105 ignored. Isolated worker tests invoked by their owning wrappers have their
separate results in the full log; the ignored count is not an all-features pass.
The receipt and complete stage logs are preserved in `product-smoke-2d564989/`.

The same head's task-observer failed 6/7 stages before engine build or plain JIT.
Its full observer tool aggregate ran 180 modules / 191 tasks and failed only
`test_rpc_multipeer_events` and `test_sdl3_managed_controls`: their scratch source
copies omitted the new shared logical-read header. This is a failed gate, not
current emulator/JIT acceptance. `task-observer-2d564989/` preserves its receipt
and logs. CI machine-units also failed its old CLUT extracted-body fixture on
missing reader dependencies; inspection found a second stale PixMap extraction.

The reviewed a7b9719c test-only repair includes actual production metadata readers
in those two machine fixtures, preserves two CLUT/six PixMap/two geometry unsafe
controls, and copies byte-identical shared headers into contained repo-shaped RPC
scratch paths. All four fixture paths receive observer-tier registration. Nine
focused entrypoints passed, including ATI/RPC policy fixtures and registry/runner
inventory checks. Raw logs/source hashes are in `ati-fixture-deps-2d564989/`.
The failed original receipts remain; fresh integrated gates are required.

### Stale resolution approval repair

Participant E's retained chooser is confirmed separately from its focus behavior.
The authoritative same-PID restart advances the supervisor run while retaining
PID; frontend approval previously survived while the engine cleared its proposal.
Its stale choice therefore failed safely. Hidden presentation is still unmeasured:
the app requests parent focus, but Orca may restore the previous foreground app
after an embedded DOM modal, which creates no new native window. No AppKit focus
or stacking change is justified by that evidence.

Reviewed a9100b5b binds a resolution coordinator once at creation to its supervised
run. A restart event must match the current authoritative owner/run before it can
abort an older approval. Existing dispose/AbortSignal handles dismissal; tokens
and a run high-water mark reject late old creation snapshots and events without
canceling a newer approval. An already-aborted dialog cannot replace a newer one
after asynchronous focus preparation. Existing coordinators add no per-drag
identity lookup. Engine/DMEnd/consent and focus semantics are unchanged. Thirty-two
focused cases and Node 26 typecheck passed; receipt/logs are in
`resolution-approval-restart-*` in the private packet. Failed identity lookup
retains the old owner and engine refusal. Bundled modal dismissal/fresh Browse acceptance subsequently passed on both Standard and ATI below; new full product gates remain pending.


### 05:22 bundled restart-approval acceptance

The complete clean 39f6fb76 app passed release/package verification and byte
comparison of both forks of all seven supplied Guest Tools helpers. Its loaded
engine identity matches the earlier 583bda6d engine (whole-file hashes differ).
Raw build/input/identity receipts are `full-candidate-39f6fb76-*`. Inputs were
recorded after build start and matched previously verified supplied hashes;
expected prior-bundle hashes came from preserved receipts. Those bundles remained
unchanged. This is ad-hoc, unpublished, unnotarized, with an unverified source-offer
override; no release was published.

On installed Dogfood Setup 922 / Standard / v02.28 / 256 MiB / Coherent Memory /
guest-controlled VM started, parent 92537, guest 92944, wrapper 92785, lease
`20261208-050642.92785`, root viewed the pending chooser, requested ordinary
Restart, observed authentic same-PID RESET, and viewed the chooser dismissed.
A fresh Browse then completed 1152 x 900 x 32 -> 800 x 600 x 32 with authentic
DMEnd osErr 0, matching nonce-bound guest/host geometry and viewed settled Finder.
Sampled DSErrCode stayed zero. Native shutdown reached POWERDOWN, NVRAM save and
exit 0. No forced stop; exception tracing was not armed on this acceptance run.

The original participant-E ATI scenario also passed on the same complete app,
installed owned imported Mac / ATI / v02.28 / 256 MiB / Coherent Memory /
guest-controlled VM started. Guest 97017, wrapper 96857, lease
`20261208-051224.96857` retained its PID through authentic RESET. The viewed pending
640 x 480 chooser was dismissed; a newly opened chooser and fresh consent changed
to actual 800 x 600 x 32 with DMEnd osErr 0 and sampled DSErrCode zero. Viewed
Finder followed, then normal POWERDOWN/NVRAM save/exit 0. The mode-shift Error from
the old stale-dialog attempt is not relabeled a successful change. These are one
live regression trial per adapter, plus the focused asynchronous refusal tests.
Evidence: `39f-live/modal-restart-unarmed/` and `39f-live/modal-restart-ati/`.

### Shared Folder failure and procedural control

The first 39f6fb76 start of original Dogfood with a newly selected dedicated host
folder displayed the actual yellow Finder unexpectedly-quit notice. Root viewed
and preserved it; Unix mounted, and the other remembered backends subsequently
attached. Binding: parent 84183, guest 84701, wrapper 84542, lease
`20261208-044708.84542`, Standard / v02.28 / installed original restored disk /
256 MiB / Coherent Memory / guest-controlled VM started. Initial AF0 zero did not
certify health. Normal Power -> Shut Down reached the qualified default control,
confirmation and cleared dialog, then stalled with typed AF0=0001 (bus error).
No drawn bomb appeared. Root ended it via the specifically named product Force
Stop confirmation; final lease says interrupted. This is not a clean shutdown.

The dedicated directory is canonical, owner-readable/writable, 0755, with a
regular owned text fixture and ample path-length headroom. The audited printed
preferences differed from preceding Standard runs only in extfs. Both compared
boot logs had an empty removable optical drive; a transient Guest Tools label
before readiness was not actual media insertion. Unix drive1/ref-63 and Work
later drive2/ref-95 do not demonstrate a drive-number collision. Unit62 remained
nil under its existing REFUSED-DISK-CLASSIC-ARMED guard; its documented historical
boundary is relevant, not a measured cause. Old host icon SIGSEGV recurrence is
not demonstrated: this run's icon buffer was translated/SERVED and the host lived.
QEMU has no counterpart to this guest ExtFS driver, so no exact oracle was available.

Root disconnected the folder in stopped settings and restarted the same 39f app
with the existing ExitToShell observer armed, retained for the connected trial.
Control guest 87724 / wrapper 87564 / lease `20261208-045616.87564` showed no quit
notice, mounted all four remembered volumes, and completed authentic POWERDOWN /
exit 0. Reconnecting the exact folder and starting guest 89274 / wrapper 89114 /
lease `20261208-050058.89114` reproduced the viewed notice, then the same qualified
shutdown -> AF0=0001 stall and confirmed Force Stop/interrupted outcome. Captured
control/treatment preference files differ exactly in extfs; both used the same
parent and observer flags. Guest disks and directory metadata evolve, so this is
a procedural off/on comparison, not byte-identical interleaved timing evidence.
The original host folder had gained a Desktop Folder during first use.

The diagnostic control logged a positive admitted-DR/A-line/Finder liveness
summary with zero observed A9F4 hits, but its first-128 exception printer exhausted
during anonymous startup (3777 total, 3649 dropped). The connected trial's one
A9F4 hit preceded READY and the explicit ExtFS guest mount; its unreadable app
words/zero reported A7 do not identify Finder ownership or the fault origin. Later
fault absence is unmeasured with that exhausted printer. Enabled observer cost is
unmeasured; these are not performance or unarmed acceptance claims.

Raw exact leases, logs, images and typed observations are in `39f-live/standard-restart/`,
`39f-live/extfs-control-1/`, `39f-live/extfs-treatment-1/` and `39f-live/extfs-scout/`.
Source/config audits are `shared-folder-config-audit-84701.json` and
`shared-folder-control-87564-config-diff.json`. The feature remains unresolved and
disconnected for the other journey trials; its failure is not hidden by that setup.
The later Standard modal trial independently returned to ordinary unarmed healthy
startup/shutdown after disconnection. A private baseline contains five independent
COW disk copies for isolated diagnostics, with hashes/inodes and no operational
reuse of source NVRAM ownership metadata (`extfs-private-baseline/receipt.json`).

### Diagnostic trail and subscription publication followups

Reviewed c01909ca retains a fixed32 atomic rolling exception-context trail under
the existing default-off ExitToShell trace. It emits bounded ordered snapshots
on at most eight A9F4 calls and final summary, with independent wrap/drop/miss
witnesses and explicitly unknown ownership. Existing first-128 output is retained.
Five production-body cases cover disabled zero effects, gates, wrap/order, output
caps, busy refusal, empty liveness and concurrent capture; classifier/gate/registry
checks passed. This is diagnostic only; enabled cost, engine build and live fault
attribution remained pending at integration. Receipt: `app-exception-trail-receipt.json`.

CI at 39f6fb76 passed machine units and the full e2e harness, including admission
that previously timed out. Tool CI failed the deliberately old-ps differential
control on its slow real ps dependency, then emitted a secondary missing-result
IndexError. f74c5147 makes that dependency controlled using independently parsed
real /proc/stat parent IDs, preserving old-script query/delay/count, all admission
results/receipts/owner-byte checks, and candidate zero-query witness. Primary
failure remains visible when an arm fails. Three actual Linux controls passed;
this is a deterministic dependency stub, not a loaded-runner performance result.

The other tool failure revealed a real RPC publication race. SUBSCRIBE_EVENTS is
specified as ACK then event frames, and the Rust client treats ACK as completion;
eligibility previously became visible only after dispatch had already sent ACK.
Reviewed 3bd1d334 publishes only after complete empty-frame validation and peer
authorization, before ACK. The same poll thread later flushes queued events, so
ACK remains first; role-based disconnect cleanup remains. A controlled pause just
after dispatch ACK makes the original source fail immediate event eligibility on
both Linux and macOS, while the fixed path passes eligibility and exact event
sequence/delivery after release. Malformed/unauthorized subscriptions remain
ineligible. Three RPC cases passed on each host. Failed socket-send delivery is
not established by this ordering proof. Original CI and intermediate rejection
controls remain in `/Users/Shared/macemu/dumps/ci-fixture-races-20261208/` and
`tool-39f6fb76-failed.log`. New eligible gates/CI are still required.
## 05:44 checkpoint: memory trial failure and private harness refusal

Fresh participant F created an independent installed-system duplicate, named
Overnight Memory Trial, and selected 128 MB with Standard graphics. Two starts
on the `07009107` bundle exited 134 before the participant observed a guest
window. The leases were `20261208-052755.39222` and
`20261208-052832.39998`. Both logs report an HLE translation refusal for
`07ef4dc0`, followed by the deliberate no-flat-fallback fail-stop. This is not
an established AppKit failure. F's first attempt is preserved separately from
any informed continuation.

Source diagnosis identifies the cached physical NKSystemInfo producer address
being reread through logical translation after guest VM activation. A bounded
physical-source repair and regression controls are under independent review;
live acceptance remains pending. The 256 MB original profile is a separate
control, not a one-variable RAM experiment: lease `20261208-053253.41851`
reached visibly healthy Finder with all four remembered volumes and sampled
DSErrCode zero. Its native Mute control changed from unchecked to checked and
back, with the corresponding visible icon. Physical speaker output remains
unmeasured. Native Power > Shut Down then completed normally with exit 0.

The first private, hidden Shared Folder treatment refused at the aggregate
mounted-volume qualification after three successful attachment replies. It
did not reach its intended observation/shutdown window and does not reproduce
the Finder failure or bus-error shutdown. Fresh NVRAM ownership and hidden
SHM capture worked; passive OS samples observed the original control remaining
foreground and no on-screen window belonging to the private processes. All
known private processes exited; the private lease ended interrupted. The last
viewed frame showed Mac OS startup. Exact aggregate replies were not preserved
by that first harness version, so the failing volume is unknown. A private
harness correction is being reviewed before any further treatment. Evidence:
`extfs-private-baseline/runs/treatment-6913aac8f12944508b828b852770b163/`.

Current-source CI passes Rust and frontend units, source contracts, docs audit
and configure-addressing. Machine units exposed an undeclared diagnostic
receipt printer in the lane-visibility audit; a narrow declaration correction
is in progress. These results do not replace the required current-source local
observer/JIT and product gates, which remain pending.

## 05:51 checkpoint: qualified source repair and private Finder reproduction

Reviewed repair `7c3c1767` qualifies the SystemInfo producer against the current
physical KDP/IRP, exact layout and RAM bounds before reading its three size
fields. The same validated captured values feed the public logical view and
arena repair. Logical translation fail-stop, guest VM policy, destination
postchecks and restart reset remain intact. Sixteen executable cases and five
unsafe mutations pass, including the actual KDP accessor, nonresident and
wrong-frame logical aliases, malformed spans, stale generation and restart.
The original production body/header fail the corresponding split-domain
controls. Two independent source reviews found no blocker. The separate lane
audit declaration repair passes all 26 mutation controls, 32 unit tests and
110 declarations on both Linux and macOS.

The complete `7c3c1767` release-style bundle compiled, linked and passed package
verification; all seven embedded Guest Tools helper forks match the fresh
helper inputs. Prior bundles remain byte-unchanged. Parent executable SHA-256
is `ed47509b0b8fa3dcc37d60fe6fed21eef8362cd4b3b31bfca6fcb7f2e535c37a`;
engine SHA-256 is
`c2e7d021b7adf5872e268a41b16361325f773f6470488084d54975dae6ebedb1`.
The bundle remains ad-hoc signed, unpublished and unnotarized, with an explicitly
unverified source-offer override. Its app entry was captured and viewed before
participant F's informed continuation; all three owned Macs were stopped.
Live correction and 512 MB/multiple-Mac acceptance remain pending at handoff.

A second private hidden treatment, still pinned to the earlier `07009107`
engine, **reproduces the visible Finder quit notice**. Root independently viewed
`settling-010.png`: the yellow notice names Finder, and Unix and Overnight Work
are visible. Earlier READY/settling frames showed wallpaper with an empty menu
bar, so those frames do not establish Finder health. This treatment uses fresh
private NVRAM and fresh independent COW image copies; it is a narrowed harness
reproduction, not an identical replay of the actual app profile.

The reviewed coordinator revision retained every raw/parsed volume reply and
the original mounted-volume qualification. Work reached mounted; all three
additional attachment replies returned success but remained not-mounted
through the finite 30-second settling window. The run therefore refused before
the intended functional window and normal shutdown. The Finder failure is
visually reproduced, while AF01 shutdown remains unmeasured in this private
run. Exact lease `20261208-054815.82876` ended interrupted and reserved process
group custody settled. No second arm or predicate relaxation occurred.

The rolling exception trail is present, but its A9F4-triggered dump precedes
BOOT/READY and ExtFS mounting, and carries unknown application ownership. It
does not identify the later Finder failure. Evidence remains under
`extfs-private-baseline/runs/treatment-2f3d6d29b37e41219a1a8dce22ef58b2/`.
The participant now exclusively owns the GUI; no private guest or host GUI gate
overlaps the informed memory/window trial.

## 05:59 checkpoint: informed memory and multiple-Mac trial accepted

Participant F completed the previously blocked task on `7c3c1767`, using the
same independent installed-system copy. At 128 MB they saved a new five-line
SimpleText document, **F Memory Trial.txt**, then reopened the exact text after
ordinary Restart. An authentic same-PID CUDA RESET and subsequent POWERDOWN
are present in the bound log; lease `20261208-055104.84889` ended exit 0.
Root independently viewed the reopened document and stopped-library captures.
The saved marker is `F-7C3C-128-512-PRESERVE.`.

They selected 512 MB in Settings and cold-started the same Mac separately. The
same five lines reopened exactly, including the marker. They then started the
256 MB original concurrently, switched between the guest windows and verified
the original **Overnight note.txt** retained its previous C marker and text.
The copy's newly saved note remained exact after the concurrent session. Root
independently viewed captures 12, 20, 21, 22 and 23: cold-start readback,
unchanged original, both library rows Running, final copy readback, and all
three Macs Stopped. Both guests shut down normally with authentic POWERDOWN:
copy lease `20261208-055430.89603` and original lease
`20261208-055542.91749` each ended exit 0. No forced stop was used.

Read-only snapshots were pinned to exact leases, peer PIDs and unchanged lease
bytes. The 128 MB sample advanced to tick 6400, the 512 MB samples to 4122 and
9921, and the original concurrent sample to 4977; each sampled DSErrCode was
`0000`, at 1152x900x32 in a window. An additional point check confirmed both
named guests/wrappers alive concurrently. These are sampled functional results,
not a continuous error census or a RAM performance comparison. Final idle
SystemInfo publication has no PASS/FAIL receipt and remains unmeasured; the
new guards may decline a stale producer or invalid prefix rather than publish.

The controller's bundle selector exposed only the copy while both guests were
running. Root supplied the original's exact PID/window identity after an OS
inventory read, without any UI action or task-route coaching. The informed
notes preserve that assistance, stale-window recovery, pointer wrong-target/
drag observations, delayed redraw and a clipboard-save filename mismatch.
The clipboard duplicate retained its five lines but was saved under a
content-derived title rather than the requested name. Its cause is unresolved;
the main trial document remained safe. These observations are not automatically
assigned to product code.

F returned exclusive GUI ownership with all owned Macs stopped and no dialog.
The first attempt's two fail-stops remain preserved separately. The source
repair now has live startup/lifecycle/persistence acceptance at 128 and 512 MB;
full eligible gates remain pending. Evidence: `participant-f/informed7c3c-*`
and `7c3c-live/{memory128-first,memory512-cold,original256-concurrent}/`.

### Exception-vector diagnostic correction; Shared Folder cause unresolved

The private 70a treatment reproduced the viewed Finder quit notice and failed
the all-four-mounted predicate. Its explicit ring dump retained 3776 selected
records versus 3771 at that run's earlier A9F4 dump: five new records, with
Finder-name hints and UNKNOWN process ownership. The separate disconnected
control mounted all four disks, advanced through 75 seconds, and shut down
normally with authentic POWERDOWN/exit 0. Its later exit dump also retained
3776 selected records and the same raw PC/A7/R6/R7 tail pattern. These are
different observation windows, not a matched-time exception comparison.

Archive/source review then found the diagnostic used R7 too early. At the
admitted prepush frame-builder hook, R6 holds the format/vector word; the DR
derives R7 only after that hook. Thus the old vector labels, selection counts,
and dropped totals are **INVALID-VECTOR / UNMEASURED**. Ordinary A-line entries
could consume the old budget. Raw records remain preserved unchanged; their
biased selection cannot be retroactively converted into a corrected census.

The diagnostic correction derives the vector from `R6 & 0xffc`, retains raw
R6/R7, and emits `vector_source=r6-format-vector-prepush`. Scope remains vectors
2 through 9 at the same admitted hook, with unchanged caps, no new guest reads
or writes, and UNKNOWN ownership. It is not a Finder or ExtFS repair. The old
private treatment never reached normal Power, so it adds no shutdown AF01
measurement. QEMU has no counterpart to this ExtFS HLE driver. Corrected
full-engine compilation and live capture remain pending.

The classifier also requires corrected summary provenance and per-record R6
mask agreement. Old, missing or mismatched vector evidence fails closed as
INVALID-VECTOR / UNMEASURED, including an old summary with no printed exceptions;
no old zero is promoted to a passing census.

Private evidence: `extfs-private-baseline/runs/treatment-8ee810e4ae8d4ec490ccb735a039e10a/`
and `control-f1dcf3602dc04ec6ab42fd616071283d/`. The preserved frames, exact
identities and source/configuration differences remain authoritative for their
individual observations; no cause is assigned from these old vector labels.

## 07:36 checkpoint: sustained ATI work and final gates

The installed independent memory-trial copy ran at 512 MB with ATI graphics on
the complete `7c3c1767` bundle, lease `20261208-060058.7786`. Its 1606-second
session ended through native Power > Shut Down, a qualified stable Shut Down
control, authentic CUDA POWERDOWN, NVRAM save and exit 0. System Profiler was
actually opened and viewed: built-in memory 512 MB, virtual memory 513 MB.

Native Display changed 640x480x32 to 1920x1200x8. The live PixMap and qualified
CLUT drove an actual correctly rendered indexed desktop; guest and host content
geometry matched 1:1, fullscreen false. A native title-bar drag moved content
x=704 to x=604 while preserving guest geometry. Bound samples at ticks 22585,
39611, 55035, 57301, 72128 and 94831 each read DSErrCode `0000`. This is sampled
ordinary-work coverage, not a continuous error census or a performance result.

The participant's F Memory Trial document reopened with all five lines exact.
Root created a separate **ATI512work.txt**, viewed the requested filename before
confirming Save, then viewed the saved title/content. After normal shutdown,
the existing read-only HFS+ reader found `/Desktop Folder/ATI512work.txt`, CNID
2954: all 170 bytes exactly match the expected CR-delimited text, SHA-256
`998d935e477acc1f0468e06f90880793e5500496739c44edff4aa41316af4999`.
The reader opened O_RDONLY, no open image handles were observed beforehand,
no mount was used, and whole-image identity/SHA stayed unchanged across reads.
This verifies durable bytes, not a later cold GUI readback. The classic-HFS
wrapper and the Recent Documents alias are not the selected data file.

The 512 MB game launch attempt through Sherlock did not complete; no new game
acceptance is claimed. Earlier 256 MB ATI game acceptance remains separate.
One controlled Orca clipboard paste into focused Sherlock inserted the exact
requested `Override` query, while restoring the previous host clipboard;
this does not resolve F's earlier filename mismatch under two-Mac concurrency.
Pointer misselection, delayed image settling and occasional native-title
background-context names remain preserved observations. Private evidence:
`7c3c-live/ati512-workload/`, including 37 window captures (the two final Power
captures are explicitly marked captured but unviewed in the manifest).

At clean pushed `c5dc32dc`, **task-observer PASS 17/17** includes 2954 executed
tool tests (19 skipped subcases unmeasured), 110 lane declarations, 26 mutation
controls, 32 lane-audit unit tests, 27 runner-inventory checks, fresh emulator
build, machine suite, 177/177 portable tests, docs/ROM-plan checks and
authoritative plain JIT **1463 passed / 0 failed / score 100**. The separate
exact-instruction-count arm has five declared differing-stream exclusions and
zero unexplained differences; those exclusions are retained, not relabelled
passing comparisons. Offline E2E: 5105 passed / 28 skipped. Host integration:
27 passed, with the offline lane deliberately deselected there.

The machine log's five advisory FAIL lines were inspected: three ATA summary
order diagnostics in the partial-command machine fixture and two reports for
the unsuccessful alternative MAP_JIT/remap alias probe. The named-entry alias
routes pass; no failed asserted machine outcome was suppressed. Raw logs keep
these limitations. **Product-smoke PASS 3/3** includes offline checks/build
(514 Rust passed, 105 ignored; 610 seconds) and the actual surface tour
(92 seconds). The tour waited 1306 seconds for exclusive host admission rather
than overlapping the observer run. All substantive CI jobs passed on c5dc32dc.
Receipts/logs: `task-observer-c5dc32dc/` and `product-smoke-c5dc32dc/`.

## 07:36 checkpoint: locked display and system-only sharing probes

After the gates, the latest c5dc32dc parent was launched normally without added
diagnostic flags, but native control returned `screen_locked`. A temporary
display wake did not restore access. No authentication or unlock was attempted.
The prepared participant-G brief therefore has no dispatch, viewed entry or
visual session. The three actual test Macs remain stopped; subsequent probes
use fresh private system-only clones and fresh native ownership.

The reviewed system-only harness is a separate scope, not a weakened version
of the five-media test. It verifies the effective lease, launch and generated
prefs, exactly 256 MB/Standard/v02.28/guest-controlled policy, one private
system image, no supplementary backing, and one empty supplementary-backend
listing. Driver-open state is recorded independently. Both variants collect
75 seconds, then one explicit bound CPU44 snapshot/final frame and interrupted
owned cleanup; neither has a Power path or an automatic health verdict.

`app-empty-a2a52efae467496b9482a13a01ea80b0` uses the ordinary app's explicit
Classic arming 1. Its final frame, independently viewed, has the Finder quit
notice with system and Unix only: Work and remembered extra disks are not
necessary in that narrowed configuration. The unchanged unit62 policy refuses
prospective Classic ownership; the empty high-slot driver is installed later.

`off-probe-e20f3eca3698415eb3a648e3336b0c68` deliberately sets arming 0. Its
verified final PNG has Finder menus and system/Unix icons with no quit notice.
Normalized command and effective-env comparison differs only in the arming
value; normalized prefs, initial system hash and Read me bytes match. Existing
unit62 admission installs backing in this variant. A conflicting image preview
was resolved by loading the preserved PNG bytes directly, SHA-256
`7e8170b2f9b00c12d05d280f0446d57b268a2304d0d804149e419b41973a6004`;
no evidence file changed. The earlier blank guest-004 frame is not the final
state. No ordinary sharing, read/write, shutdown or repair claim follows.

This contrast changes future `.Disk` ownership, unit62 admission and the
refusal's low-memory hand-back together. Both installers share a global
driver refnum, an Open-by-name operation and one backend list. It does not
justify removing the prospective-owner exclusion or installing two drivers.
Actual ExtFS control/status fault identity and a safe single-owner binding
repair remain unresolved. All private processes exited and custody settled.
Evidence: `extfs-private-baseline/system-only/runs/`, respective audit receipts,
and `app-empty-off-probe-input-diff.json` in the off-probe directory.


## Morning source follow-up: Unix retains the legacy driver binding

Independent read-only review and root inspection of the preserved system-only
app-empty log establish a narrower concrete discrepancy. Its pre-install Unix
DQE and VCB both carry drive 1/refnum -63. The installer then claims unit 94,
installs DCE `0086fee0`/stub `005b2f00`, and Open returns ioResult 0/refnum -95.
Both post-install Unix records still carry -63. These are existing observations
from that run, not a new experiment or a proven Finder-fault stack.

[ExtFS AddDrive](../../shared/extfs.cpp) labels its DQE with constant
`DiskRefNum`; ExtFS GetVInfo returns the stored DQE reference. Its mount path
publishes a VCB through UTAddNewVCB. The high-slot installer in
[rom_patches.cpp](../../SheepShaver/src/rom_patches.cpp) sets the global
`DiskDrvrRefNum` but implements no corresponding ExtFS rebind. Thus an update
of only the DQE would leave the already published VCB inconsistent.

Using the one actual verified high-slot owner for both records could avoid a
second driver, but is a proposed design direction, not qualified functionality.
Later red-team review confirmed that the separate references are deliberate.
The [locked-session follow-up](APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md) then
reproduced Finder quitting before that high-slot driver opened, so a high-slot
rebind is not the recommended next step. A single unit62 owner is the candidate
to investigate; its ordinary app and Restart behavior remain unqualified.
The generic [disk driver](../../shared/disk.cpp) searches only its host-block
backend list; it has no special virtual-Unix drive. General Control 1/65 and
Status 43 run before drive validation; other drive-specific requests generally
return nsDrvErr for an absent drive. ExtFS filesystem calls use its separate
FSD. A valid fix cannot invent successful disk responses to hide the failure.

Next diagnosis should bind the actual unit62 and unit94 DCE/stub/open identities,
Unix DQE and VCB references, and the precise failing guest Control/Status or
filesystem request at a qualified cut. Any binding repair needs consistent
publication and reset lifetime, followed by ordinary folder read/write and
Restart/Shut Down acceptance. No production patch is made from the present
association. This preserves the prospective-owner exclusion and the green
c5dc32dc production-code cohort. The relevant existing log is
`system-only/runs/app-empty-a2a52efae467496b9482a13a01ea80b0/slots/slot0/runs/20261208-070932.94236/boot.log`.


## Final documentation and readiness checks

The documentation followup passed direct rendered-link, conflict-marker,
claim-reference, handoff-freshness and 15 environment-catalogue parity checks,
plus `git diff --check`. The canonical docs command also ran with the explicit
code-scope override reason: **Documentation followup only; executable c5dc32dc
already passed task-observer and product-smoke separately**. Its doc-check stage
passed, but overall `GATES docs: UNMEASURED (1/2 gates)`/exit 2 correctly retains
the branch's non-documentation scope. It is not docs-only branch clearance.

The separate canonical golden gate stopped at readiness:
`GATES golden: UNMEASURED (0/1 gates, failed: golden path readiness)`/exit 1.
Doctor reports the current-user console locked; the actual multi-lifecycle
journey did not run. Its auxiliary e2e readiness also reports the root checkout's
native creator absent; the complete candidate and private probes used their
explicit independently verified creator paths. No missing prerequisite was
bypassed. Both late invocations were on the uncommitted report followup, so their
finish provenance remains UNMEASURED; neither replaces the clean c5dc32dc code
receipts. Full logs and receipts are preserved in `morning-docs-followup/` and
`morning-golden-locked/` under the private evidence root.
