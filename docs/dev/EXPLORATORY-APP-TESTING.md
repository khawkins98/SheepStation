# Exploratory app testing playbook

Use this playbook to find real user-facing problems in SheepStation through
ordinary, unscripted use. Give a fresh participant a realistic goal, let it
choose its own route, and keep observation separate from engineering diagnosis.
Different runs should take different paths; only the isolation, safety limits
and evidence standard stay fixed. This is simulated user testing, not a human
usability study.

## Three separate phases

Never mix open-ended exploration, deep kernel instrumentation and release
packaging in one marathon session. Split the work into three phases:

1. **Phase 1 — Discovery & Triage (zero code edits).** Run one or more blind
   participants against an identified build, preserve raw first-attempt notes
   and screenshots, and triage findings into product bugs, controller quirks
   and setup issues.
2. **Phase 2 — Focused Fix & Regression Coverage.** Reproduce consequential
   findings separately with source review, bounded diagnostics and real unit
   or integration tests. A build or unit-test pass never replaces visible
   reopening, exact saved bytes, Restart persistence or normal shutdown.
3. **Phase 3 — Fresh Verification Pass.** After fixes land and package cleanly,
   dispatch a **new** blind participant to verify the user outcome without
   coaching. Keep failed experiments and intermediate builds separate.

## Context and data isolation

A fresh agent thread does not automatically isolate context or application data.
Enforce both before dispatching a participant:

- **Context isolation.** Launch the participant in an **empty scratch working
  directory outside the git checkout** so repository `AGENTS.md`, `HANDOFF.md`
  and `HOW-WE-WORK.md` are not auto-loaded. The coordinator owns project rules
  and the `evaluate-user-journeys` rubric (if installed; if unavailable, note
  that limit and follow this guide). **Never** tell a blind participant to read
  `AGENTS.md`, `HANDOFF.md`, `AGENT-CONTEXT.md`, `HOW-WE-WORK.md` or
  `evaluate-user-journeys/SKILL.md`. Give it only the neutral prompt below and
  its allowed materials; withhold source code, suspected bugs, expected routes
  and prior participants' notes.
- **Data isolation.** Follow [host ownership and gate rules](../../CONTRIBUTING.md#host-gate-lock).
  Use disposable, clearly prefixed test Macs (for example `Dogfood-*`, or an
  isolated app-support directory when supported) and separate writable copies
  of disks and folders. Never touch personal VMs, modify original media, share
  writable images between guests, or host-mount guest images. Record cleanup in
  the campaign checklist so leftover multi-GB test VMs do not accumulate.

## Coordinator preflight (60-second gate)

Complete this check before handing off the GUI to any participant:

1. **Build identity.** Record the exact commit, app bundle and engine binary
   being tested, plus the private evidence directory.
2. **Screen and prompts.** Confirm macOS is unlocked and no permission dialogs
   (`UserNotificationCenter`) cover app windows.
3. **Exclusive GUI ownership.** Stop or defer all hidden E2E runs and
   background GUI tests; concurrent launches steal foreground focus and corrupt
   pointer and keyboard observations.
4. **Window discovery.** Verify how the active controller addresses both
   `SheepStation` (Library) and `SheepStation Machine` (guest helper). Some
   controllers' `list-apps` omit helper processes — verify the lookup pattern
   or PID up front and note any discovery requirement in the handoff.
5. **Input and clipboard smoke test.** Check text entry and clipboard behavior
   on the target controller before dispatch. Synthetic `type-text` can deliver
   wrong keycodes into SDL3 guests (for example repeated `a` characters); know
   which fallback works. Snapshot and clear the host clipboard first so
   unrelated host text cannot leak into guest filenames or reports.
6. **Entry screenshot.** Capture and visually inspect a window-only entry
   screenshot before dispatching. Never take full-screen captures.

## Free-form charter menu

Pick one neutral starting charter per participant so repeat campaigns cover
different areas without scripting clicks. Mention goals, not step sequences:

- **First-Time Setup & Recovery:** try invalid and valid installers, adjust
  disk sizes, navigate Back/Continue and reach first boot.
- **Everyday Documents & Sharing:** use Shared Folder and a Work Disk to bring
  in, create, edit, save and reopen documents, then verify persistence across
  Restart.
- **Software, Graphics & Window Lifecycle:** install or run software via
  Software Library or a folder import, switch Standard vs ATI and resolutions,
  test fullscreen (AX/state only; no fullscreen screenshots), minimize/restore
  and safe close.
- **Storage Recovery & Power:** test Duplicate, Backup/Restore, 128/256/512 MB
  memory settings, Restart, Shut Down with unsaved work and Force Stop
  recovery.

## Think-aloud notes, budgets and retirement

Ask for short, natural `Expect / Try / See` notes in ordinary user language:

> Expect: Cancel closes the Save sheet and returns to my note.
> Try: Click Cancel.
> See: The Save sheet stays open.

Keep notes plain: avoid internal codenames, QA-protocol legalese, private
reasoning dumps or invented emotions. Record wrong turns and tool failures
alongside successes. View actual window-only screenshots at meaningful
transitions; a successful tool call or screenshot filename does not prove what
appeared on screen.

Enforce strict stopping and lifetime discipline:

- **Session budget:** 20–30 minutes or roughly 40 GUI actions per participant.
- **Branch stop:** after two repeated failures on a branch with no new
  evidence, note the block and try another independent area.
- **Immediate stop:** halt if ownership, safety, permissions or access become
  unclear.
- **Retire after handback:** once a participant returns its first-attempt
  report, retire it. Never silently convert a fresh participant into a
  long-lived informed retest agent or reuse one subagent across hours and
  context compactions. Label any coached recovery or repeat pass separately as
  an **informed retest**, never a fresh discoverability trial.

## Reusable participant prompt

Fill the brackets and launch in an empty scratch directory outside the repo:

```text
You are trying SheepStation as [ordinary user persona and prior knowledge].
Goal: [plain user outcome from the charter menu]. Start at [app entry point].
Materials: [installer/files/disposable prefixed Macs].
Allowed scope: [permitted actions]; never touch other Macs or original media.
Use only the visible interface and built-in Help. Do not inspect source code,
logs, backend APIs or hidden files.
Choose your own route, explore related features as time allows, and try normal
recovery when something goes wrong.
Keep brief Expect / Try / See notes in plain user language, including mistakes
and tool hiccups. Do not invent feelings or technical jargon.
Capture and visually inspect window-only screenshots at meaningful changes
(never full-screen captures). Do not assume a tool call worked without looking.
After two failed tries on one branch without new evidence, note the block and
move to another independent area. Stop immediately if access or safety is
uncertain.
Budget: [20–30 min / ~40 actions]. Private evidence folder: [path].
Finish by shutting down your owned Macs normally; report any that will not
stop, plus completed goals, blocks and surprising behavior.
```

## Cleanup and public-repo hygiene

- **Clean shutdown and VM removal.** Shut down every owned test Mac normally
  (confirm no lingering processes or open disk handles), then remove or archive
  disposable test VMs and scratch disk copies so the user's app library stays
  clean and multi-GB images do not accumulate.
- **Private evidence vs. committed docs.** Keep raw screenshots, logs, leases
  and chronological session diaries in the private evidence folder (or private
  development archive), not in the public repository. Never commit
  maintainer-local host paths (`/Users/...`), ROM bytes, SDK extracts or guest
  disk contents.
- **Reviewable summary.** Put the session summary in the PR or issue, not in a new
  `docs/dev/` journal (CONTRIBUTING: no session journals). Move only durable
  contracts or methods into the doc that owns them. Keep observations, suspected
  causes, verified fixes, informed retests and `UNMEASURED` limits clearly separated.

Examples from the December 2026 launch campaign (removed from the tree once their
findings landed; permalinks):
[initial dogfood](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LAUNCH-DOGFOOD-2026-12-07.md),
[overnight stress](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-OVERNIGHT-STRESS-2026-12-07.md) and
[locked-session follow-up](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md).
