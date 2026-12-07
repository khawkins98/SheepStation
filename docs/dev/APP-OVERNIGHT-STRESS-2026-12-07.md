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

## Coverage ledger

Rows begin UNMEASURED and are updated only from observed outcomes. A controller
failure is not a product defect until reproduced separately.

| Area | Intended outcomes | Status |
| --- | --- | --- |
| SDL3 window lifecycle | Close/cancel, keep running/reopen, minimize/restore, multiple owned windows | Corrected minimize/Bring Display restoration PASS; other transitions pending |
| Resolution and display | Explicit choices, cancel/confirm, resize/lock, Standard/ATI across clean shutdown/start | ATI baseline desktop; corrected Standard startup and automatic 1152 × 900 mode change PASS; manual selection pending |
| Fullscreen | Enter/exit without losing guest or normal geometry; AX-only while fullscreen | UNMEASURED |
| Guest media | Insert/eject supported discs, invalid-media refusal, guest writable disk persistence | Startup Work Disk and corrected live mount PASS; target-disk guest write and corrected same-PID restart persistence pending |
| Software | Obtain/stage a reputable catalogue title, launch/install in guest, save/reopen work | Baseline A/B completed; software installation still UNMEASURED |
| Guest Tools | Insertion, visible helpers, useful ordinary guest action | UNMEASURED |
| Clipboard/input/audio | Own fixture text both ways, pointer release, mute/unmute, ordinary guest input | UNMEASURED |
| Storage recovery | Duplicate, backup/restore, cancellation and retention of owned data | UNMEASURED |
| Repeated lifecycle | Owned installed Mac startup/restart/shutdown, liveness and persistence checkpoints | UNMEASURED |
| Long-run workload | Sustained ordinary guest work with authenticated periodic checkpoints | UNMEASURED |
| Release bundle | Built-in helper/engine and SheepSSL paths, without dependence on checkout | Baseline 50b93a87 and candidate b13a71bf package verification PASS; newest menu candidate rebuilding |
| Regression/fixes | Reproduce clear failures, review bounded fixes, retest original tasks and eligible gates | In progress |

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
