# Gate policy: what local tiers leave to CI (decided 2026-11-07)

**Decision (Ken, 2026-11-07): options 1, 2 and 4 APPROVED; option 3 rejected (keep the local
`test-tools-ci`).** Implemented in `tools/gates.sh`; the rules live in
[CONTRIBUTING](../../CONTRIBUTING.md#build-and-gate-selection) and
[HOW-WE-WORK](../dev/HOW-WE-WORK.md). This page records the data the decision was made on.

1. Batch `test-jit` runs only in `inner`; `task`, `task-observer`, `full` and `full-observer` run
   the plain authoritative `test-jit` alone.
2. `check-portable` and `test-rom-compat-plan` are certified by CI on the PR's head commit. The
   local `task` tiers skip them and name them `CI-certified` in the verdict, **only when the
   branch's changed paths trigger `machine-tests.yml`**; otherwise they run locally as before, and
   `NS_GATES_RUN_CI_STEPS=1` always runs them. **Condition:** merge only on a non-empty, all-pass
   CI check list (`tools/pr_checks_green.py`), which GitHub cannot enforce on this plan.
   *Implementation note (2026-11-08):* the trigger check was added during implementation. The
   workflow runs only on its path filter (`drift-gates.yml`, also listed below, is
   dispatch-only), and the portable set compiles sources outside that filter
   (`SheepShaver/src/Unix/nvram_*.cpp`, `shared/disk.cpp`, `shared/CrossPlatform`, `src/dummy`).
   Without the check, such a change would have been run by neither side.
4. An edit to `SheepShaver/tools/tests/test_gates_task_portable.py` no longer escalates
   `task-observer` to FULL; the route runs that module locally instead (`gate selector tests`).

The mechanical speed-ups that kept the certified set unchanged landed separately in [#2891](https://github.com/khawkins98/NewSheep/issues/2891): the shared
gate-lock class, the tool-unit fan-out, the de-flaked tests and per-gate timings.

## Data and options as proposed


Source: 169 `gates.sh` receipts (`/tmp/gates.*/invocation.json`) and `/tmp/ns-gates-lock/history.log`, 2026-11-05 11:40 to 2026-11-07 19:28 UTC (about 56 h). Per-day figures are lock-hold time scaled to 24 h.

| task-observer step (PASS runs) | n | median | lock time/day | Does CI run it on the same commit? |
|---|---|---|---|---|
| observer tool units (`test-tools-ci`) | 27 | 1,087 s | 3.67 h (before fan-out) | yes: `tool-tests.yml`, Linux x86 `contabo`, serial |
| test-jit (plain, authoritative) | 67 | 173 s | 1.53 h | no |
| test-jit (batch) | 68 | 129 s | 1.28 h | no |
| e2e-test (offline) | 63 | 143 s | 1.22 h | no (`e2e-harness.yml` covers part of it) |
| portable machine suite (`check-portable`) | 67 | 72 s | 0.87 h | yes: `machine-tests.yml` (contabo) and `drift-gates.yml` (dispatch-only, so not per-PR; ubuntu arm) |
| machine suite | 67 | 73 s | 0.75 h | no (needs proprietary ROM) |
| test-rom-compat-plan | 67 | 35 s | 0.33 h | yes: `machine-tests.yml` |

36 of 78 task-observer runs escalated to FULL mode, which adds the 1,087 s aggregate. 20 escalated because `SheepShaver/Makefile` changed and 16 because `test_gates_task_portable.py` changed.

A result cache keyed on an identical tree **would save little**. Re-running an already-PASSed identical tree cost 2,114 s in 56 h. Most repeat runs are on a new tree (rebases) or retries after a FAIL. **Not built.**

### Options, each a change to what is certified before merge

1. **Drop `test-jit (batch)` from `task`/`task-observer`** when the plain authoritative `test-jit` runs in the same tier. Saves about 1.3 h/day of lock time. Cost: batch mode (`NS_HARNESS_BATCH=1`), which is the fast inner loop's own harness path, is no longer exercised at the branch tip. CONTRIBUTING already says plain is the one that must run before merge.
2. **Let CI's `check-portable` and `test-rom-compat-plan` stand for the local runs**, provided the merge rule below holds. Saves about 1.2 h/day. CI runs exactly these targets on the same commit, on Linux, which is the point of "portable". Cost: a macOS-only build break in the portable set would surface in `task` only via the other machine gates.
3. **Let CI's `test-tools-ci` stand for the local aggregate in FULL-mode `task-observer` and `tools`.** After the fan-out ([#2891](https://github.com/khawkins98/NewSheep/issues/2891)) this step takes about 470 s, so the remaining saving would be about 2.0 h/day (36 FULL runs per 56 h). **Not recommended**: CI runs on Linux x86 without proprietary assets, and macOS-only tool behaviour (hdiutil, taskpolicy, SDL, asset-backed cases) is skipped or different there, so it is not a faithful equivalent.
4. **Narrow the FULL-mode escalation trigger** for `test_gates_task_portable.py`: a test-only edit to the gate's own tests need not run the 2,200-test aggregate. Mechanically the selector would treat that path like a test-list addition. Saves the fan-out aggregate on about 16 runs per 56 h.

Also seen, not a policy question: **`e2e-test (offline)` failed 3 times in 63 runs** (4.8%) on `hdiutil create failed - error 0xf8da0001` / `hdiutil detach` inside `tests/test_software_stage_*`. That is host disk-image contention, not code. Each failure costs a whole task-observer rerun (~25-30 min). A bounded retry around the `hdiutil` call in the staging fixture (or in `sheeplib.software_stage`, which is product code) would remove it. That needs its own owner and PR.

### Recommendation

Adopt 1 and 4. Adopt 2 only together with the merge rule agents already follow: merge only on a non-empty, all-pass check list. GitHub branch protection and rulesets are not available on this repository's plan (API 403), so nothing *mechanically* stops a merge before CI finishes. Keep 3 as is.
