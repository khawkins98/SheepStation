# App launch dogfood, 7 December 2026

## Scope and evidence

PR [#7](https://github.com/khawkins98/SheepStation/pull/7), starting at `ed27db4b`
(base `2a8a2bbd`). Built the production app with `pnpm build` and the SDL3 engine
with `make -C SheepShaver build-ss`, configured without VNC. Host: Apple silicon,
macOS 27.0 (`26A428`). Subsequent checks use Node 26; the initial production build
used Node 24 and succeeded with the declared-engine warning.

The real app library did not exist at entry. Only newly created, clearly named
Dogfood Macs are authorized test data. No existing VM or host-mounted guest image
is part of this test. Controllers use app-window screenshots, never full-screen
captures. Maintainer-local evidence is under
`/Users/Shared/macemu/dumps/app-dogfood-20261207/`; no Apple media or ROM bytes are
included in this document or the PR.

One fresh simulated participant used only the interface and the supplied ISO path.
It recorded concise expectations, actions and visible results before diagnosis.
Later trials are informed recovery/regression checks, not independent human
usability research. Both roles captured and viewed screenshots at meaningful
transitions. Native chooser capture timing and padding are controller limitations.

## First attempt, preserved before intervention

| Step | Expectation and action | Visible result |
| --- | --- | --- |
| Empty Mac List | “I expect a guided setup”; choose New Mac. | Clear empty-library action and setup assistant. |
| Setup method | Fresh install matches the goal; Continue. | Installer selection explains a read-only ISO and a separate writable system disk. |
| Choose installer | Select the supplied universal 9.2.2 ISO through the native chooser. | Selected filename appears, but Continue remains disabled. |
| Failure recovery | Read the error before changing the file. | “SheepStation can't use this file” and installer-finding advice, while technical detail says profile resolution timed out after 60 seconds. No distinct Retry action is visible. |

No Mac was created in the first attempt. Original notes are preserved as
`participant-first-attempt.md` in the local evidence directory.

## Reproduced defects and fixes

1. **Bundled preflight blocked on optional Git metadata (VERIFIED).** The timed-out
   profile resolver left a Git child running. A process sample shows it blocked
   in `read_gitfile_gently` / `__open`; this worktree's `.git` points into Documents.
   Folder-access mediation is the suspected cause of that blocked open, not a
   measured macOS permission verdict. Bundled launcher and signature scripts now
   skip checkout metadata even inside a worktree or when using an external
   development engine. Source identity stays explicitly unknown; binary/config
   identity remains available. The same correct ISO subsequently reached a green
   preflight and enabled Continue. The test records Git invocations, exercises
   `--print-resolved --profile` and dry-run provenance, and includes a reachable
   ordinary-checkout control.
2. **Launcher failures blamed the ISO (VERIFIED).** Profile-resolution timeout and
   launch-prerequisite failures now explain that the installer may be fine, give
   retry/report guidance and preserve the technical detail. They do not direct
   users to obtain another installer.
3. **9.2.1 reported as recognised 9.2.2 media (VERIFIED).** Selecting the available
   9.2.1 ISO showed a green “Mac OS 9.2.2 installer recognised” message with
   `v02.24` and enabled Continue. Ordinary fresh-install preflight now requires
   `v02.28`; explicit advanced ROM overrides and existing-system imports retain
   their prior contracts. This check establishes the ROM family, not the identity
   of every installer file. Family/override differential tests cover the bounds.
4. **Ancestor capacity search hid metadata errors (review finding, VERIFIED by
   regression fixture).** The initial missing-library fix used `exists()`, which
   treats access and malformed-path errors as absence. The search now ascends only
   on `NotFound`. A real file used as a parent directory produces a storage error
   rather than a capacity figure; the missing-directory success case remains.

## Trial matrix

| Input or transition | Result measured so far |
| --- | --- |
| Text renamed `.iso` | UI gives a readable invalid-disc refusal; Continue disabled. |
| Empty `.iso` | UI refuses an unreadable disc; Continue disabled. |
| Mac OS 8.6 ISO | UI refuses the unsupported ROM family with installer guidance. |
| Mac OS 9.2.1 ISO | Helper admits diagnostic `v02.24`; after the fix the ordinary UI refuses it as the wrong installer. |
| Cancel chooser after invalid media | Selected filename and refusal remain; cancellation does not clear or accept the invalid image. |
| Recover from invalid to valid media | Choosing the original valid ISO replaces the error with green readiness and enables Continue. |
| Universal Mac OS 9.2.2 ISO | After the bundle fix, UI recognises `v02.28`, checks storage and enables Continue while VMs directory is still absent. |
| Space/Unicode symlink to valid ISO | Helper resolves and admits the original image. Participant could not resolve the optional symlink through Go to Folder; native chooser case remains unverified. |
| 2, 32, then 4 GiB | UI updates target size and capacity; final created disk is 4 GiB. |
| Blank name | Continue disabled; entering the Dogfood name enables it. |
| Back and Continue | Valid media, size and entered name survive navigation. |
| Create & Start | One new Mac is created; default ATI graphics starts the installer at visible Finder. |
| Install Mac OS | Actual installer finishes copying Mac OS 9.2.2 onto the new disk. |
| Cancel Eject Installer CD | Installer role and stopped Mac remain available. |
| Eject CD & Start Mac | Installed disk boots with no optical disc; Mac OS Setup Assistant appears above the desktop. |
| Native Power menu Restart | After confirming the guest assistant's Quit dialog, the same engine PID restarts and returns to Finder. |
| Close running display, then Cancel | Four-way safe-close dialog appears in the supervisor; Cancel retains the running guest. |
| Library Power, Shut Down | Guest POWERDOWN is acknowledged; app returns to Stopped. |

Only one disposable Mac was created: `dogfood-setup-922-bace0dc8.sheepvm`, named
**Dogfood Setup 922**. It is left installed and stopped in the app's library.

## Guest lifecycle evidence

Both runs used **v02.28 ROM, 256 MiB RAM, Coherent Memory, guest-controlled VM**,
and the default ATI Rage 128 Pro graphics. In-band logs record
`osVersion=0x0922`, `rom=v02.28`, `vm=on`, and `policy=guest-controlled`.

- Installer arm: universal `macos-922-uni.iso`, read-only CD plus the new 4 GiB
  writable target. Slot lease binds wrapper PID `76846`, engine PID `77005`, start
  `1796674618`, run `20261207-211658.76846`. Visible CD Finder and the completed
  installer were inspected. Native Power → Shut Down produced authentic guest
  POWERDOWN and exit status 0.
- Installed arm: the newly installed `Dogfood Setup 922.dsk`, with no optical disc.
  Slot lease binds wrapper PID `93408`, engine PID `93567`, wrapper start `1796675331`
  (engine start `1796675332`), run
  `20261207-212851.93408`. Initial startup reached the guest Setup Assistant. Native
  Power → Restart elicited its ordinary Quit confirmation; confirming Quit allowed
  an in-place restart. The log records reset/rebind, a second `osVersion=0x0922`,
  and a second READY; the engine remained PID `93567`. Finder was visually inspected
  afterward. Library Power → Shut Down produced authentic guest POWERDOWN, saved
  NVRAM and exit status 0.
- Authenticated read-only RPC snapshots check peer PID and carry unique nonces for
  installation, installed startup and after restart. Each sampled `$AF0` was readable
  and `0000`. This is a sampled system-error check, not an uninterrupted census of
  all error transitions. Power receipts also recorded `AF0=0000` before shutdown.

Installation used the visible guest installer. Orca mouse input and captures were
occasionally delayed; keyboard controls and settled recaptures allowed progress.
One direct RPC input attempt was correctly refused by the console-owner check;
no admission change or guest-state patch was used. The auxiliary native controller
could not address the unbundled development engine. These are controller boundaries,
not diagnosed product input defects. The guest's personal/network setup was not
filled out; quitting its assistant for the restart did not invent user details.

## Validation and follow-up

- Initial full `pnpm check`: PASS, including 509 Rust tests (104 isolated-worker
  entry points ignored by design and exercised through their owning tests).
- Bundle Git regression class: 4 tests PASS.
- Missing/non-directory ancestor tests: 2 PASS.
- Fresh-installer family/override differential: PASS.
- Full wrapper dry-run suite: 94 tests PASS.
- Media-refusal and PRAM-choice frontend suites: 26 tests PASS.
- Independent read-only review: no remaining blocking findings after fixes.
- `tools/gates.sh product-smoke`: PASS, 3/3 stages at clean code commit
  `01c4ab1b573603174587ece747c8ea9ff2838beb`; receipt and logs preserved locally as
  `product-smoke-01c4ab1b/`. Includes full frontend/Rust checks, UI-test build, and
  isolated empty/populated/unreadable library surface tours. The production app was
  kept at a distinct artifact path during the tour and restored afterward; its
  running PID was never mistaken for a tour fixture.
- Production app and engine hashes, local logs, lease identities, original participant
  notes, informed retest notes and selected screenshots are preserved with the evidence.

Potential follow-up: a distinct retry action could make launch-prerequisite
recovery clearer than choosing the same installer again. This is a discoverability
hypothesis from a simulated participant, not a measured human-usability result.

Limits: this was a development production-build app using a freshly built external
engine. Release-helper embedding, signing/notarization, a second clean host,
OldWorld setup, full-screen/display changes, and space/Unicode native chooser
selection remain UNMEASURED. No JIT/CPU/MMU/emulator runtime code changed, so
`make test-jit` is N/A for these app and launcher-script fixes.
