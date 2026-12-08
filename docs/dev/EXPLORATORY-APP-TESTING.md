# Free-form app testing with narrated subagents

Use this method to discover problems through ordinary use of SheepStation.
Give a fresh participant a goal and let it choose its route through the app.
Different sessions should explore different paths; the goal, safety limits and
standard of evidence stay consistent. This is simulated user testing, not a
human usability study.

## Prepare the session

The coordinator reads `AGENTS.md`, the project process and the installed
`evaluate-user-journeys` skill, including its evaluation protocol. If that skill
is unavailable, record that limitation and use this guide without claiming it
was applied. The skill needs no particular model or controller.

Build and identify the exact app and engine being tested. Prepare disposable,
owned Macs, separate writable disk copies, neutral starting materials and a
private evidence directory. Define allowed changes and a time budget. Follow
[host ownership and gate rules](../../CONTRIBUTING.md#host-gate-lock): never
share writable images, host-mount guest images or operate another owner's Mac.
Use window-only screenshots. Only one agent controls the GUI at a time.

Start a fresh-context subagent with only the participant brief below and its
allowed materials. Withhold source code, suspected bugs, expected routes and
previous participants' findings. Other agents may review code or evidence while
the participant uses the interface, but must not steer its first attempt.

## Observe, then diagnose

Ask for short spoken-style notes: what the participant expects, what it tries
and what it visibly sees. For example: “I expect Cancel to return to my document.
I click Cancel. The Save dialog is still open.” Do not request private internal
reasoning or invented emotions. Record wrong turns and tool failures too.

Explore normal work, recovery and alternatives naturally. Useful areas include
setup with valid and invalid installers, disks, software installation, saving,
reopening, restarting, shutdown, display modes, ATI/Standard graphics and SDL3
window controls. These are areas to explore, not a required click sequence.
Inspect actual window captures at meaningful transitions; a screenshot filename,
tool success or healthy-looking metadata does not establish a visible outcome.

Preserve the first attempt before coaching or fixing anything. After two failed
tries on a branch without new evidence, record the blockage and explore another
independent feature. Stop the whole session if ownership, safety or access is
uncertain. Label any coached recovery or repeat by the same participant as an
informed retest, not a fresh discoverability trial.

Reproduce consequential findings separately. Use source review and, where useful,
a red-team or Astra design review to distinguish a product defect from a setup
or controller failure. Fix confirmed defects within the authorized scope, run
appropriate focused checks, and retest the original task and affected state
changes. A build or unit-test pass cannot replace visible reopening, exact saved
bytes, restart persistence or normal shutdown. Keep failed experiments separate.

## Reusable participant prompt

Fill the brackets before dispatching into a fresh context. Broader campaigns can
use several participants with different goals, handing off the GUI between them.

```text
You are trying SheepStation as [persona and legitimate prior knowledge].
Your goal is [ordinary user outcome]. Begin at [app entry point].
Your materials are [installer, documents, software and disposable owned Macs].
You may [authorized changes]; do not touch other Macs or original media.
Use the visible interface only. Do not inspect source, backend APIs or logs.
Explore freely: choose your own route, try alternatives and recover from errors.
As time permits, try related disk, software, display, window and power features.
Keep brief notes of expectations, actions and visible results, including mistakes.
View window-only screenshots at meaningful changes and preserve their evidence.
Do not treat a successful tool call as proof that the app did what you intended.
After two repeated failures without new evidence, record that branch and try
another independent feature. Stop for uncertain ownership, safety or access.
Preserve your first attempt before requesting coaching. Label later assistance.
Use only your assigned GUI turn. Budget: [duration]. Evidence: [private path].
Finish by normally shutting down your owned Macs; report any that cannot stop.
Report completed and blocked goals, surprising behavior, interventions and limits.
```

## Leave a reviewable result

Keep raw logs, captures and receipts in the authorized private evidence location.
Commit a concise report under `docs/dev/` and link it from the PR: task, exact
build/configuration, attempted coverage, first failures, interventions, reproduced
bugs, fixes, retests and deferred work. Keep ROM bytes, SDK extracts and guest
disk contents out of Git. Separate observations, suspected causes and verified
fixes. Explicitly identify skipped checks and unresolved regressions.

The [December 2026 campaign](APP-OVERNIGHT-STRESS-2026-12-07.md) and its
[follow-up](APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md) show this method in use,
including unsuccessful trials and candidates that were held back.
