# Fixed waits in the e2e runners: inventory and ranking ([#1863](https://github.com/khawkins98/NewSheep/issues/1863))

**Status:** inventory as of `origin/main` `431fecb8a` (2026-09-24). No runner behaviour changed
with this page. It answers [#1863](https://github.com/khawkins98/NewSheep/issues/1863)'s first acceptance item and ranks the candidates for its
"one justified migration per measured claim" item. Parent: [#1861](https://github.com/khawkins98/NewSheep/issues/1861).
Counts and lines below describe that commit. Runners listed here may since have been deleted.

Precedents that already replaced a fixed wait or a single observation with a bounded predicate:
[#1852](https://github.com/khawkins98/NewSheep/issues/1852) (`run_newworld.py --wait-finder-scene`, two consecutive qualifying Finder frames) and
[#1900](https://github.com/khawkins98/NewSheep/issues/1900) (`run_newworld_workload._wait_for_pinball_window`, retry only a missing observation inside
the unchanged 30 s window). Boot-budget reliability is [#1854](https://github.com/khawkins98/NewSheep/issues/1854) and is out of scope here.

## 1. The domain, stated so the count means something

- **Paths:** every `*.py` under `SheepShaver/e2e/` (runners, `sse2e/` helpers, `vde_guest_ui.py`),
  excluding `tests/` and `test_*.py`. `grep`/`rglob` does not follow symlinks; this tree has none
  under `SheepShaver/e2e/` at the base commit.
- **Unit:** one call whose callee is named `sleep` (`time.sleep`, or a bare `sleep` imported from
  `time`). A line with two calls is two sites. Waits hidden inside a polling helper (for example the
  0.05 s poll inside `uidump.snapshot`) are counted where the `sleep` call is written, once.
- **Tools the runners call:** `SheepShaver/tools/ss-slot-boot.sh` (via `sheep boot` and
  `SlotRunner`) has 7 shell `sleep`s: lock/lease admission loops (lines 888, 983, 999), a test-only
  claim delay (1035), teardown polls (1256, 1869) and the watchdog deadline (1744). All are bounded
  admission or teardown mechanics, not guest-UI readiness, and are not ranked below. `sheep` and
  `sheeplib/` have no `sleep` call. Other tools are out of this domain.

Recipe (RUN at the base commit, from `SheepShaver/e2e/`):

```sh
python3 - <<'EOF'
import ast, pathlib
total = in_loop = 0
for p in sorted(pathlib.Path(".").rglob("*.py")):
    if "tests" in p.parts or p.name.startswith("test_"):
        continue
    def walk(node, depth):
        global total, in_loop
        for child in ast.iter_child_nodes(node):
            d = depth + isinstance(child, (ast.For, ast.While))
            if (isinstance(child, ast.Call) and getattr(child.func, "attr",
                    getattr(child.func, "id", None)) == "sleep"):
                total += 1
                in_loop += depth > 0
            walk(child, d)
    walk(ast.parse(p.read_text()), 0)
print(f"sleep call sites={total} inside_loop={in_loop} outside_loop={total - in_loop}")
EOF
```

Output: `sleep call sites=398 inside_loop=238 outside_loop=160`.

## 2. Sites inside a loop (238): poll intervals, not readiness decisions

A `sleep` inside a loop is the pacing of a loop whose exit condition is the predicate. By loop
test text: 185 are `while` loops whose test names a deadline, `monotonic()` or a `<` bound; 47 are
finite `for` loops (attempt counts or fixed sample schedules); 6 are `while True` loops. The six
`while True` loops were read by hand and each has a deadline exit (VERIFIED):
`run_newworld.py` `HostExclusiveLease.__enter__` and `wait_for_qualified_guest_clock`,
`run_rage128ps_metal_ab.py` `wait_for_busy_pair_admission`,
`run_siliconsheep_shared_folder.py` `duplicate_with_convergence`,
`run_software_stage.py` `wait_for_finder_frontmost`, `run_writable_volumes.py`
`wait_for_unit62_lease`. The other 232 are classified by their loop test only (SUSPECTED bounded
per site; not read one by one).

Two in-loop patterns are still worth knowing when you touch them: a fixed per-attempt wait inside
an attempt loop (for example `run_photoshop_smoke._open_finder_path`, `sleep(2.0)` then
`sleep(3.0)` per attempt) is a retained-attempt design, and a snapshot timeout inside a deadline
loop must not reset the deadline (the [#1873](https://github.com/khawkins98/NewSheep/issues/1873) lesson, fixed by [#1900](https://github.com/khawkins98/NewSheep/issues/1900)).

## 3. Sites outside a loop (160), by class

Each site was read with its neighbouring statements and given one class:

| Class | Sites | Meaning | Replaceable by a bounded predicate? |
| --- | ---: | --- | --- |
| `PRIM` | 32 | Settle/hold parameter inside an input primitive (`sse2e/vnc.py` 26, `sse2e/qemu_key_client.py` 5, `uidump.finder_open` 1). | No. The caller owns readiness; the primitive has no per-event acknowledgement to wait on. |
| `PACE` | 51 | Pacing between scripted inputs, or a wait immediately followed by a bounded predicate that owns the readiness decision. | No. No guest-side acknowledgement exists per keystroke. |
| `DUR` | 15 | The wait is the measured interval or a designed hold: liveness windows, audio mute holds, census windows around input, a pre-SIGKILL drive, the [#1852](https://github.com/khawkins98/NewSheep/issues/1852) fixed-pair control path, `--pre-shutdown-settle`. | No. Changing it changes the measurement. |
| `EVID` | 10 | Settle before an unscored evidence capture. | Possible but low value; a late frame costs evidence, not a verdict. |
| `POSTREADY` | 8 | Settle after an existing `[READY]` predicate, before first capture/VNC input. | Only with a named post-READY observable; none is shared today. |
| `RESTORE` | 4 | Wait for Finder's saved-window (spatial) restore to finish before navigating. | **No positive completion observable exists** (section 5). Keep the fixed wait. |
| `BLIND` | 25 | Fixed wait standing in for a guest state; the next input assumes it, and a miss surfaces later as a different failure. | Yes, when a positive observable exists (front window title, `[APP]` event, host file). |
| `ONESHOT` | 9 | Fixed wait, then **one** observation decides a verdict (raise, OCR requirement, pixel comparison). | Yes, when a positive observable exists; this is [#1873](https://github.com/khawkins98/NewSheep/issues/1873)'s class. |
| `LOGFLUSH` | 6 | Fixed wait for the host-side log to receive a dump before parsing it. | Yes: poll for the dump's own tagged lines. |

Per-file assignment (line numbers at the base commit):

| File | Sites | Classes and lines |
| --- | ---: | --- |
| `run_appleworks_install.py` | 5 | BLIND 283; EVID 280; PACE 47; POSTREADY 243; RESTORE 100 |
| `run_appleworks_smoke.py` | 11 | BLIND 208, 215, 219, 228, 234, 241; ONESHOT 249, 335; PACE 330, 332; RESTORE 189 |
| `run_ati_video.py` | 1 | BLIND 297 |
| `run_carbonlib_install.py` | 13 | BLIND 112, 113, 117, 121, 125, 162; PACE 111, 112, 113, 120, 121, 125; POSTREADY 80 |
| `run_disk_repair.py` | 1 | DUR 537 |
| `run_fc_discover.py` | 6 | BLIND 86; EVID 95; PACE 84, 85, 90; POSTREADY 75 |
| `run_finder_open_smoke.py` | 1 | RESTORE 83 |
| `run_guest_layout_fidelity.py` | 6 | BLIND 53; EVID 105; PACE 57, 82, 103; POSTREADY 185 |
| `run_input_at_failure.py` | 4 | DUR 230, 256, 313, 328 |
| `run_layout_fidelity.py` | 2 | LOGFLUSH 100, 105 |
| `run_modifier_fidelity.py` | 7 | BLIND 138; PACE 124, 126, 128, 143, 145; POSTREADY 244 |
| `run_native_atapi_install.py` | 6 | ONESHOT 2657, 3751, 5265, 5278, 5286; PACE 5263 |
| `run_newworld.py` | 2 | DUR 3434, 3522 |
| `run_newworld_audio.py` | 2 | DUR 311, 314 |
| `run_newworld_benchmark.py` | 6 | EVID 810; ONESHOT 645; PACE 659, 704, 758, 814 |
| `run_newworld_persistence.py` | 1 | PACE 110 |
| `run_newworld_restart.py` | 1 | POSTREADY 235 |
| `run_newworld_workload.py` | 4 | BLIND 242; EVID 303; PACE 240, 333 |
| `run_photoshop_smoke.py` | 14 | BLIND 843; DUR 1160; EVID 529, 788; ONESHOT 677; PACE 466, 480, 549, 552, 696, 735, 1067, 1135; RESTORE 1055 |
| `run_pointer_transport.py` | 5 | DUR 167, 182, 193, 198, 208 |
| `run_siliconsheep_exchange_disk.py` | 4 | BLIND 441; EVID 456; PACE 454, 471 |
| `run_siliconsheep_shared_folder.py` | 5 | BLIND 289; PACE 157, 159, 302, 340 |
| `run_uidump_live_items.py` | 1 | EVID 219 |
| `run_uidump_live_shutdown.py` | 1 | PACE 202 |
| `run_uidump_live_speedometer.py` | 1 | PACE 114 |
| `run_writable_volumes.py` | 4 | LOGFLUSH 462, 668, 689, 1815 |
| `sse2e/qemu_key_client.py` | 5 | PRIM 93, 106, 108, 112, 114 |
| `sse2e/scenario.py` | 9 | BLIND 811; EVID 256; PACE 202, 262, 810, 811, 820; POSTREADY 56, 800 |
| `sse2e/uidump.py` | 1 | PRIM 488 |
| `sse2e/vnc.py` | 26 | PRIM (all 26) |
| `vde_guest_ui.py` | 5 | BLIND 70, 78, 85; PACE 47, 64 |

A line listed twice (for example `run_carbonlib_install.py` 112) holds two calls on one line.
The class is a reading of intent and consequence, not a measurement; a reviewer who reads a site
differently should change its row.

## 4. Failure evidence: what the retained artifacts do and do not show

Searched on 2026-09-24: every `result.json` at depth ≤7 under `/Users/Shared/macemu/dumps/` and the
main checkout's `SheepShaver/e2e/artifacts/` (125 files), plus a text search of retained `*.json`,
`*.log` and `*.txt` under the dumps root for the one-shot messages below.

- **Only two retained failure classes trace to a fixed wait or a single observation, and both are
  already migrated:** [#1851](https://github.com/khawkins98/NewSheep/issues/1851)'s early Finder capture ([#1852](https://github.com/khawkins98/NewSheep/issues/1852)) and [#1873](https://github.com/khawkins98/NewSheep/issues/1873)'s single 5 s UIDUMP timeout
  ([#1900](https://github.com/khawkins98/NewSheep/issues/1900); first live recovery witness in [#1873](https://github.com/khawkins98/NewSheep/issues/1873)'s `1858-runtime-live-04` comment).
- No retained artifact contains `Finder did not open`, `installer volume could not be focused` or
  `Finder did not settle to Desktop` (0 files). No retained `result.json` records
  `did not become the front application`.
- `run_newworld_workload._launch` navigation (BLIND 242): 25 of 25 retained `01-apps-volume`
  snapshots have front window `E2E Apps`, and 25 of 25 `02-app-folder` snapshots have front
  window `3D Pinball Demo`. The fixed 2 s wait has not been seen to fail.
- `run_photoshop_smoke._open_finder_path` (also used by `run_appleworks_smoke.py`): 35 retained
  runs captured `00-finder-path-0-0`; none captured a second attempt (`00-finder-path-*-1`), so no
  navigation needed a retry.

So every remaining ranking below is **structural risk, not observed failure**. A migration of any
of them is justified by its consequence and its observable, not by a retained failure; its PR
should say so.

## 5. Photoshop restored-window readiness ([#1863](https://github.com/khawkins98/NewSheep/issues/1863)'s named starting point): do not migrate

`run_photoshop_smoke.py:1055` sleeps 10 s after the READY capture so Finder's saved windows finish
opening before `_open_finder_path` closes windows until `Desktop` is front and navigates by name.
The actual observable is "Finder has opened every saved window". The guest publishes no event for
that, and the harness cannot know how many windows a given medium saved.

Measured on retained logs (zero boots; `[READY]` tick versus later Finder `[APP]` title changes,
restricted to the 9.5 s before the harness's first possible input; 27 runs with both a log and a
`00-ready` snapshot):

- Restore can **finish before `[READY]`** (9 runs: four windows already present at READY, no
  later Finder title change) or **start after it** (18 runs: one or two windows at READY, then the
  last Finder title change at +1.28 s to **+3.08 s** after READY).
- `[APP]` reports only the front window's title, so a window restored behind the front one is not
  seen by this measure. The snapshot check below covers that gap for the step that matters.
- In all 29 runs with both `00-ready` and `00-finder-path-0-0` snapshots, the first navigation
  step saw exactly `untitled` and `Desktop`: no late-restored window leaked past the 10 s wait.

A window-set stability predicate would therefore have to treat "no change yet" as "done", and the
retained data shows restore can begin up to ~3 s after READY with nothing changing before it. That
is the wrong-zero shape HOW-WE-WORK warns about. The fixed 10 s wait is the conservative bound
here, with at least ~6.9 s margin over the largest observed restore activity. The same reasoning
covers the other `RESTORE` sites (`run_appleworks_install.py:100` 8 s, `run_appleworks_smoke.py:189`
4 s, `run_finder_open_smoke.py:83` 3 s). If one of them ever fails, the fix is a positive restore
observable in the emulator, not a stability heuristic in the runner.

## 6. Ranked shortlist

Ranking weighs, in order: whether a miss is misattributed (a harness wait surfacing as a guest
failure, which is [#1861](https://github.com/khawkins98/NewSheep/issues/1861)'s concern), whether one observation decides a verdict, whether a positive
observable and an in-tree bounded predicate already exist, and how actively the runner is used
(retained runs in the last 30 days).

1. **`run_newworld_workload._launch` folder navigation** (`_open_selected`, BLIND 242, used for
   `E2E Apps` and each `workload.folders` entry). Waiting for: the opened folder's window to be
   front before the next type-to-select. A miss types into the wrong window and surfaces 75 s
   later as `did not become the front application`, i.e. as an application-launch failure. Used by
   the Pinball workload and `run_newworld_audio.py` (the [#1854](https://github.com/khawkins98/NewSheep/issues/1854)/[#1858](https://github.com/khawkins98/NewSheep/issues/1858)/[#1873](https://github.com/khawkins98/NewSheep/issues/1873) campaign) and Classilla.
   Observable: UIDUMP front window title equals the name opened. In-tree precedent: [#1900](https://github.com/khawkins98/NewSheep/issues/1900)'s
   observation loop and `run_photoshop_smoke._wait_for_finder_front`. **Selected for the one
   migration.**
2. **`run_newworld_benchmark.launch_speedometer`** (ONESHOT 645): `Cmd-O`, 2 s, one snapshot,
   `raise` unless the front window is `MacEmu test system`. Same observable as (1). One retained
   benchmark capture in the searched roots, so lower activity.
3. **`run_writable_volumes.py`** (LOGFLUSH 462, 668, 689, 1815): 1 s after a queue-dump request,
   then parse `boot.log`. Observable: the dump's own tagged lines. A miss reads an empty or stale
   queue set.
4. **`run_appleworks_smoke.py`** (ONESHOT 249, 335): fixed 4 s and 3 s, then an OCR requirement on
   one frame. Observable: the AppleWorks modal `[APP]` event the runner already reads
   (`_latest_appleworks_modal`), then OCR with retained attempts.
5. **`run_photoshop_smoke.py`** (ONESHOT 677): 5 s, then a pixel comparison of the filter result.
   Observable: framebuffer stability of the document region (consecutive equal captures). Do not
   reuse Finder reference predicates for this; the filter region has its own contract.
6. **`run_native_atapi_install.py`** (ONESHOT 2657, 3751, 5265, 5278, 5286): 1-3 s, then one
   snapshot feeding a `JourneyError` or a pixel authentication. Observable: UIDUMP front window or
   selection state.
7. **`sse2e/scenario.run_workload`** (BLIND 811, 4 s after opening the volume, before the baseline
   hash that launch divergence is measured against) and **`vde_guest_ui.py`** (BLIND 70, which
   touches the ready file for an external consumer after a fixed 4 s).

Not ranked, deliberately: `PRIM`, `PACE`, `DUR` (no per-event acknowledgement exists or the wait
is the measurement), `RESTORE` (section 5), and `EVID`/`POSTREADY` (no verdict depends on them).

## 7. Rules for a migration taken from this list

- Name the observable first and show it is **positive** (it appears when the state is reached),
  not the absence of change.
- Keep the existing budget or state the new bound; the deadline covers the capture **and** the
  assessment, and a reply that arrives after it is not readiness.
- Retry only a missing observation. Lease refusals (`LifecycleLeaseError`, guest exit, rollover)
  propagate on the first occurrence.
- Retain every attempt in the run's artifacts.
- Tests: positive, delayed, timeout and stale identity (the real `owned_slot` lease fixture used
  by [#1877](https://github.com/khawkins98/NewSheep/issues/1877)/[#1900](https://github.com/khawkins98/NewSheep/issues/1900)/[#1940](https://github.com/khawkins98/NewSheep/issues/1940)).
- Do not transplant a Finder pixel predicate to another application's window.
- Workload acceptance, boot defaults and other runners' budgets stay unchanged.

## 8. Finder migration (#289)

The historical counts above describe the original survey. Track current
dispatch sites in the [migration ledger](../../docs/dev/FINDER-AUTOMATION-INVENTORY.md).
The type-to-select interval is still input pacing. The [passive memory read](AGENT-API.md#compare-a-passive-finder-read-with-independent-evidence)
runs by default on eligible guarded Opens. It records a comparison once.
It cannot replace input pacing, trigger a retry or prove a launch. The
optional Guest Agent query is separate. The pre-Open guard
checks the parent WindowPtr, foreground process when qualified, freshness
and absence of blockers. A blank zero-area utility turn can consume the
remaining budget waiting for the original parent. No conflicting parent
or dialog authorizes a retry. The ordinary driver checks the same deadline
after observation and cursor capture. Host transport calls can outlast the
budget, in which case Open is refused.

Preserve Finder spatial restoration, key pacing, timed document Open,
playback intervals and reference-system controls. A process, active new
window, live control, frame or stopped-disk receipt must still show the
effect. A matching selection never establishes success.

For `finder.open_app`, a matching window title alone cannot distinguish
a document from a Finder folder. If the snapshot lacks a foreground
process, require a new active window and a target application event
after Open. Finder's Special menu vetoes that fallback. A caller without
either an owner or a fresh application log cannot confirm launch.
