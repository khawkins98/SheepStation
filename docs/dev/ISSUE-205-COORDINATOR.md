# SheepStation issue 205 | Coordinator handoff

You are coordinating research and implementation for [issue 205](https://github.com/khawkins98/SheepStation/issues/205). The maintainer sets priorities and decides what ships. You own the plan, assignments, integration and evidence. The originating research agent is available to the maintainer for independent review. Send concise decision notes back through the maintainer so each review can stand alone.

**First response requested:** Return a one-page plan for the first measurement wave. Identify what already exists, what must be instrumented, who owns each deliverable, the acceptance and stop conditions, and any missing assets. Leave implementation for the maintainer’s next instruction.

## Why this project exists

We began by asking whether [32Silicon](https://github.com/JacksonDam/32Silicon) repeated [Ptolemy](https://github.com/dadanobel/ptolemy). They expose different choices. 32Silicon binds application imports. Ptolemy Optics receives commands after the guest driver runs. SheepStation boots Mac OS 9 and already has opportunities to intercept some operations earlier through Hosted OpenGL and QuickDraw.

**Where can SheepStation hand work to the host earlier, save measurable time and preserve what Mac OS 9 applications observe?** Keep the guest responsible for its state and fallback. Decide separately for each operation. Leaving an operation alone is a valid outcome.

The fork survey produced useful CPU fixtures, graphics checks and a reproducible USB issue. The graphics checks help detect false wins. None establishes that moving more work to the host improves a real workload. Keep this distinction visible when assigning work.

## Recover the context

Read the checkout’s AGENTS.md from disk and follow its startup instructions. Fetch origin, read RIGHT NOW from origin/main and read both the body and comments of issue 205. Start new implementation from current origin/main. The research snapshot used 48d0daea7. Check what has changed before relying on old measurements.

| Read in order | What it owns |
|---|---|
| [Roadmap](ISSUE-205-ROADMAP.md) and [original comparison](32SILICON-STUDY.md) | Current priorities, architectural reasoning and stopping rules |
| [Graphics](GRAPHICS-COMPARISON.md) and [native calls](COMPATIBILITY-BRIDGES.md) | Candidate measurements, pointer contracts and failure cases |
| [Prototype results](ISSUE-205-WAVES.md#review-follow-up) and [USB results](ISSUE-205-GUEST-INPUT.md#polling-interval-and-late-presses) | Local validation, failed controls and limits |
| [Research index](EMULATOR-RESEARCH-2026-12-26.md) and [repository inventory](emulator-inventory-2026-12-26.tsv) | Sources, forks and ideas to revisit when evidence changes |

These branches were local at handoff. Inspect them independently. Avoid combining experimental runtime changes with the regression suite.

- `review/205-roadmap` holds the research and this handoff. In another worktree use `git show review/205-roadmap:docs/dev/ISSUE-205-ROADMAP.md` or read the supplied archive.
- `review/205-regressions` at `b572b4ede` passed 15/15 local observer gates. Skips and remote CI remain unmeasured. The result applies only to that revision.
- `spike/205-poll` at `6b0234795` has focused checks. The 2 ms candidate needs physical testing. Keep current defaults.

## Plan the first measurement wave

1. **Replay owner.** Locate the existing Quake III Arena v1.11 benchmark in the repository’s docs/BENCHMARKS.md. Reproduce demo001 after the high-address JIT return fix. Match 1,346 frames, 640×480×32, 256 MiB, Mac OS 9.2.2 v02.28, confirmed VM on, SheepStation Display and Hosted OpenGL. Specify repeats, warmup, noise estimate and how to verify equal work. Record commit, binary, medium, prefs and actual guest state. If unavailable, identify the missing prerequisite and keep performance unmeasured.
2. **Instrumentation owner.** Inventory existing counters first. Separate guest transitions, interpreter time, uploads, fence waits, mapping, staging, conversion and unmapping. Count depth-only flushes by cause. Account for overlap and compare instrumented with uninstrumented timing. Report raw samples, frame times, swaps and rejects.
3. **Correctness owner.** Review the clean and damaged grid and window controls. Specify checks for stale frames, clipping, untouched padding and failure cleanup. Identify one pointer-taking GL call and one mixed-mode callback to test before extending a bridge. Check guest pages, byte order, lifetime, arguments and restored caller state. Distinguish journal consistency from reference agreement.

One owner per deliverable. Follow docs/dev/HOW-WE-WORK.md for worktree limits, host locks and gates. Use private guest clones and explicit profiles. Keep competing benchmarks off the measurement host. Share derived evidence without guest media.

**Decision after measurement.** Rank costs against run-to-run spread. Select at most one reversible experiment. If staging dominates, try conversion during the completed buffer mapping. If depth clears dominate, evaluate masked rectangles. If calls dominate, establish the call contract first. Stop if no material cost emerges. Retain a change only with repeatable end-to-end benefit at matched work and clean guest evidence.

QuickDraw needs its own Finder and drawing workload. Keep physical USB validation and regression review independent. Revisit application favorites, new CPU work and additional forks when a user need, measured cost or defect justifies them.

## Return this note for independent review

Send it with the plan, after baseline measurement and before recommending a behavioral change. Update the roadmap with the decision and link detailed evidence from the wave notes.

- **Question and proposed decision:** Which operation, which boundary, and why now?
- **Evidence:** Revision, workload, route, controls, raw results or links, variation and instrumentation cost.
- **What could disprove it:** Strongest alternative explanation, failed controls, skipped checks and remaining unknowns.
- **Scope:** What stays unchanged, rollback path, parked work and reopening trigger.
- **Next action:** One owner, one deliverable and the decision requested of the maintainer.
