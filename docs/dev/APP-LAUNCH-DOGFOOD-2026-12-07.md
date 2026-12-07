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
| 4 to 32 GiB | UI updates target size and capacity, with Continue enabled on this host. |

Final recovery, creation and guest lifecycle results are recorded below after the
informed retest. Unattempted outcomes must not be read as passing.

## Validation and follow-up

- Initial full `pnpm check`: PASS, including 509 Rust tests (104 isolated-worker
  entry points ignored by design and exercised through their owning tests).
- Bundle Git regression class: 4 tests PASS.
- Missing/non-directory ancestor tests: 2 PASS.
- Fresh-installer family/override differential: PASS.
- Full wrapper dry-run suite: 94 tests PASS.
- Media-refusal and PRAM-choice frontend suites: 26 tests PASS.
- Independent read-only review: no remaining blocking findings after fixes.

Potential follow-up: a distinct retry action could make launch-prerequisite
recovery clearer than choosing the same installer again. This is a discoverability
hypothesis from a simulated participant, not a measured human-usability result.

Guest installation, installed-disk startup, restart/shutdown and final branch-tip
gate are pending the informed retest; they are UNMEASURED here until updated.
