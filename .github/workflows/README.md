# CI workflows

**Status (2026-09-22): the five cheap Linux gates are back on automatic
triggers, running on self-hosted x86_64 runners (`[self-hosted, contabo]`; the seconds-long
short checks use `[self-hosted, contabo-short]`, [#2130](https://github.com/khawkins98/NewSheep/issues/2130)):**
`pr-title-lint`, `pr-body-lint`, `docs-audit`, `machine-tests`, `tool-tests`. They cost zero
hosted Actions minutes now, so the billing problem that took them offline
doesn't apply to them anymore. See the Contabo-side setup and rationale in
[contabo-client's docs/ci-runner.md](https://github.com/khawkins98/contabo-client/blob/main/docs/ci-runner.md)
(private repo — ask if you need access).

**`siliconsheep-units` (new, [#1326](https://github.com/khawkins98/NewSheep/issues/1326)) also runs on every PR on the Contabo.** It
also runs a hosted Ubuntu job for the standalone core tests and dependency check.
The Contabo job is the OS-portable half of `siliconsheep`: vitest (280 tests) plus `cargo test`, with
no Tauri bundle. `siliconsheep` itself is untouched and still dispatch-only on
`macos-14` — it remains the only gate for the macOS `.app` bundle, the
`#[cfg(target_os = "macos")]` Rust tests, and the WebdriverIO webview suite.

**`source-contracts` runs on `[self-hosted, contabo-short]`, while
`configure-addressing` and `sheepssl-units` run on `[self-hosted, contabo]`**, for PRs and pushes to `main`,
splitting fast source/catalogue/lint/VDE checks (`env_inventory`, `gate-poke-lint`,
`test_env_catalogue_parity`, `test_host_subprocess_timeouts`, `check_addresses_tsv`,
`check_test_references`, `vde-reconnect-policy-test`), generated-configure addressing
probes (`make -C SheepShaver test-configure-addressing`), and the 253-mutant SheepSSL C++
suite (`make -C SheepShaver sheepssl-unit-test`) out of `tool-tests.yml`'s heavy PR path.

**`e2e-harness` runs the full offline harness collection on Linux**
(`SheepShaver/e2e/tests`) for PRs and pushes touching
`SheepShaver/e2e/**`, `SheepShaver/tools/sheeplib/**`, `SheepShaver/tools/sheep` or
`native-hfsplus.py`. Before it, no workflow ran that suite on a PR (`e2e.yml`'s `e2e-units` is
dispatch-only, on a hosted runner). Platform and tool skips still apply on Linux.
The macOS `e2e-offline`, `task*` and `full*` gates and `make test-all-offline`
require the native host target alongside the fast suite.

⚠ `sheep-net-module` is **not** manual-only -- it has a pre-existing `pull_request` trigger,
paths-filtered to `SheepShaver/src/Unix/Linux/NetDriver/**`, `tools/test-sheep-net-module.sh` and its own
workflow file, on **hosted** `ubuntu-24.04`. Like the standalone core job it uses hosted minutes. It
wants a disposable KVM guest ([#1326](https://github.com/khawkins98/NewSheep/issues/1326)). 

**`siliconsheep`, `drift-gates`, and `e2e` remain
dispatch-only.** They need macOS, ARM64, or a disposable KVM guest — none of
which the Contabo box can provide safely per-PR. Run them by hand:

```
gh workflow run drift-gates.yml --ref my-branch
```

or Actions → the workflow → **Run workflow**.

Read the cost table and [#1326](https://github.com/khawkins98/NewSheep/issues/1326) before changing any of the four dispatch-only
ones, because the answer to "which ones can move to self-hosted?" is not
"all of them" — see "What the Contabo can never do" in [#1326](https://github.com/khawkins98/NewSheep/issues/1326).

## Fork pull requests

The self-hosted runners (`contabo`, `contabo-short` and the maintainer's `macOS` runner) hold
private media, asset-store access and repository credentials. Code from a fork PR must never run
on them ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)). Two layers enforce that:

1. **The repository settings are the real lock.** Under Settings, Actions, General, fork pull
   request workflows use **"Require approval for all external contributors"**, and the
   self-hosted runner group is restricted to this repository. These are set in the GitHub UI at
   the public cutover, not in this directory. They are the lock because a fork PR runs the
   **fork's own copy** of these workflow files, so a fork can simply delete the guard below. The
   maintainer approves a fork's run only after reading its diff, workflow files included.
2. **Defence in depth in the files.** Every job not on a GitHub-hosted runner carries
   `if: github.event.pull_request == null || github.event.pull_request.head.repo.full_name == github.repository`,
   joined with `&&` to any existing condition. It tests the PR payload rather than
   `event_name`, so `pull_request_review*` or any other PR-carrying event is covered too.
   Same-repo PRs (only people with write access can open them), pushes, dispatches and
   schedules run exactly as before. A called workflow (`tree-dedupe.yml`) sees its caller's
   event, so its guard reads the caller's PR. Every workflow declares a top-level
   `permissions:` block, normally `contents: read`. Write grants are limited to an allowlist in
   the test, each with a comment naming the step that needs it: `cancel-closed-pr-runs.yml`'s
   `actions: write` (cancelling runs), `golden-path.yml`'s receipt push, receipt PR and [#2092](https://github.com/khawkins98/NewSheep/issues/2092)
   comment, and `website.yml`'s `pages: write` / `id-token: write` (manual `main` Pages deployment). No workflow uses `pull_request_target` or `workflow_run`, and `e2e.yml` and
   `golden-path.yml` (`[self-hosted, macOS]`) must stay `workflow_dispatch`-only.

[`tools/test_workflow_runner_safety.py`](../../tools/test_workflow_runner_safety.py) (run by
`source-contracts.yml` and `tools/gates.sh tools`, which both discover every `tools/test_*.py`) fails if any of layer two is
missing. It treats any `runs-on` other than a single GitHub-hosted label (`ubuntu-*`,
`macos-*`, `windows-*`) as self-hosted, and fails on a `runs-on` or job shape its small parser
cannot read. It catches accidental removal in a same-repo change and reads only the YAML shapes
it knows; it cannot stop a fork, which is what layer one is for.

Fork PRs still get feedback: `fork-pr-lint.yml` runs the title, body and `git diff --check`
lints on a **GitHub-hosted** runner, only when the head repository differs from this one. It
must never move to a self-hosted runner. For same-repo PRs it shows as skipped.

## Tool-test worker policy

`tool-tests.yml` runs the Makefile's `test-tools-ci` inventory with four module workers on
both PRs and pushes to `main`, sharding the five slowest stateless I/O-bound modules
(`test_ns_boot_lock:4`, `test_qemu_rig_probe_policy:4`, `test_gates_task_portable:4`,
`test_slot_boot_dry_run:2`, `test_slot_crash_report_retention:2`) via `--shard`. On
`pull_request`, standalone host-C++ leaves (`sheepssl`, `vde_reconnect`, and
`guest-tools-launcher/**` other than `NOTICE.txt` and `forks.json`, which `test_make_guest_tools_disc` reads)
are excluded because `sheepssl-units.yml` (`contabo`) and `source-contracts.yml`
(`contabo-short`) cover them; pushes to `main`
keep full unfiltered path coverage. Generated-configure probes (`test_configure_addressing`)
live in `make -C SheepShaver test-configure-addressing` and `configure-addressing.yml`
(`contabo`), so they no longer run inside `test-tools-ci`. The nightly `schedule`
(`17 3 * * *`) preserves full shared-interpreter, list-order serial coverage (`TOOL_UNITTEST_RUNNER=''`).
Manual dispatch defaults to four workers and accepts `tool-workers=1` (serial control),
`2` (two-worker control), or `4` (four workers + sharding):

```sh
gh workflow run tool-tests.yml --ref my-branch -f tool-workers=1
gh workflow run tool-tests.yml --ref my-branch -f tool-workers=2
gh workflow run tool-tests.yml --ref my-branch -f tool-workers=4
```

Run comparisons sequentially or on distinct refs: the workflow cancels superseded
runs in its concurrency group. Compare the same commit and record competing workloads,
queue delay, aggregate-step duration, whole-job duration, test identities and skips.
For host-capacity decisions, also compare machine-tests and sample CPU, memory, swap
and I/O pressure. A shorter tool job does not establish proportionally higher queue
throughput.

The worker prefix is resolved from `SheepShaver/tools`, where the aggregate executes.
`test_boot_signature_provenance` runs alone after the worker pool because it hashes the
live checkout while other tests can temporarily modify source fixtures. Each worker gets
an isolated temporary `TMPDIR` cleaned up on exit. `--shard` uses a read-only discovery
probe and falls back to an unsharded module process if `setUpModule`/`tearDownModule`/
`load_tests` or custom `setUpClass`/`tearDownClass` hooks are present. One process per
module or shard preserves test cases and failure reporting, but cannot expose
shared-interpreter state leaks. Worker count also does not bound CPU use by every nested
subprocess. The short-check runner retains its separate label; no extra runner or host is
provisioned.

For a local fanout reproduction (plain `make` remains serial; run `make -C SheepShaver test-configure-addressing` separately):

```sh
make -C SheepShaver test-tools-ci \
  "TOOL_UNITTEST_RUNNER=python3 ../../tools/unittest_fanout.py -j 4 --serial test_boot_signature_provenance --shard test_ns_boot_lock:4,test_qemu_rig_probe_policy:4,test_gates_task_portable:4,test_slot_boot_dry_run:2,test_slot_crash_report_retention:2 --"
```

Rollback: remove the workflow's `TOOL_UNITTEST_RUNNER` expression to restore serial
automatic checks (or drop `github.event_name == 'push'` / revert to `-j 2` without
`--shard`). A manual `tool-workers=1` run is a control, not a persistent rollback. Keep
the nightly `schedule` serial sweep (or restore serial main-push) when changing worker policy.

Trial evidence and limitations: [NewSheep #2923](https://github.com/khawkins98/NewSheep/pull/2923)
and [Contabo #10](https://git-home.allaboutken.com/khawkins98/contabo/issues/10).

### Measured rollout (2026-11-08, [#2923](https://github.com/khawkins98/NewSheep/issues/2923))

At `5b83be827`, a matched serial/fanout pair passed with 2,251 tests and 62 skips:
the aggregate step took 1,382 s serial versus 772 s at two workers. These jobs overlapped
on one host, so this is one observed pair, not a guaranteed speedup.

The follow-up at `d44f7ab0a` compared serial and two workers alongside machine-tests.
All jobs passed; suite totals (2,251 tests, 62 skips) and the 2,089 parsed verbose test
identities matched. Skips remain unmeasured. Runs and measurements:

| Mode | Tool aggregate / whole job | Portable machine step | Run evidence |
| --- | --- | --- | --- |
| Serial control | 1,389 s / 1,435 s | 187 s | [tools](https://github.com/khawkins98/NewSheep/actions/runs/42524699925), [machine](https://github.com/khawkins98/NewSheep/actions/runs/42525155677) |
| Two workers | 743 s / 785 s | 218 s | [tools](https://github.com/khawkins98/NewSheep/actions/runs/42527144366), [machine](https://github.com/khawkins98/NewSheep/actions/runs/42527196506) |
| Machine repeat during the same fanout | same tool run | 190 s | [machine repeat](https://github.com/khawkins98/NewSheep/actions/runs/42527755133) |

The tool aggregate was 646 s shorter (46.5%) in the follow-up pair. The fanout runner
itself reported 139 modules, zero failures and 732 s; the aggregate also runs prerequisite
targets. Machine impact was variable: the first 218 s result was 16.6% above control,
just outside the provisional 15% budget, so it was repeated rather than called a pass.
The repeat was 1.6% above control. The machine portable step overlapped the tool aggregate
for 182/187 s in control, 218/218 s in the first treatment, and 173/190 s in the repeat.
Different suite phases and background services limit causal attribution; the repeat does
not erase the first result or prove a maximum slowdown below 15%.

Thirty-second vmstat interval samples in those three machine windows (7/7/6 samples,
excluding the since-boot row) showed mean CPU idle of 59%/33.4%/43%, no sampled I/O wait
or swap-out, and at least 7,866 MiB free memory. This is host sampling, not per-job peak
memory or an assertion that every short pressure spike was captured.

Decision: use bounded fanout for PR feedback, retain serial main coverage and the manual
control, and monitor machine impact. Correctness and lower observed runner occupancy
support this cautious rollout; a strict no-slowdown or <=15% worst-case claim is NOT
established. Queue throughput was not measured, no extra capacity was provisioned, and
macOS-only behavior is covered by local gates rather than these Linux trials.

## PR metadata checks

`pr-title-lint.yml` keeps the squash-merge subject ASCII and within 72 characters.
`pr-body-lint.yml` checks the PR body's documented headings, claim/evidence markers, and accidental
literal `\\n` prose. It runs for non-draft PRs when opened, reopened, made ready, or when the body
changes. It deliberately does not grade prose: see
[`CONTRIBUTING.md#required-pr-protocol`](../../CONTRIBUTING.md#required-pr-protocol) for the
reader-first writing rule, template, and local preflight command.

## Tool-test coverage means automatic reachability

`make -C SheepShaver test-tools-ci` includes the offline screen-verdict and
visual-capture-region suites. `tool-tests.yml` invokes that target on matching
pull requests and pushes; its path filters include all workflow YAML files
because the inventory consumes their trigger declarations. Host-local captured
frame cases still report explicit skips when their corpus is absent; classifier
manifest, rectangle parsing and evidence-retention tests run without a guest.

`make -C SheepShaver test-tool-runner-inventory` distinguishes code-triggered
(`push`, `pull_request`, `pull_request_target`, `merge_group`), manual dispatch,
and other workflow routes. A module reached only by dispatch prints
`MANUAL-ONLY CI-GAP` and belongs to the `no_ci_runner` backlog. Migrating the
inventory in [#1383](https://github.com/khawkins98/NewSheep/issues/1383) exposed 33 existing manual-only modules; the backlog records
that newly visible gap rather than treating those modules as automatically tested.

This is declared name/trigger reachability, not a receipt that a job ran. It does
not evaluate branch/path filters, job conditions, runner availability or test
results. Scheduled and reusable workflows also do not certify a code-change
gate. Unsupported trigger YAML syntax fails classification instead of silently
claiming coverage.

## Why they are off

Hosted Actions exhausted the monthly allowance **in under a day** after [#412](https://github.com/khawkins98/NewSheep/issues/412)
reinstated them on 2026-08-01 (~100 workflow runs that day). Every PR then went
red with pre-startup billing refusals — which is the exact failure mode [#412](https://github.com/khawkins98/NewSheep/issues/412)
existed to eliminate, since a refusal carries no information about the code and
reads like a test failure.

Turning the automatic triggers off is the honest state: no runs, no red, and the
gates stay one command away.

## Where the money actually goes

**GitHub bills macOS runners at 10× Linux.** That single fact dominates
everything else, and it is why "just trim the paths" would not have been enough.

Confirmed against the actual invoice for 1 Aug 2026:

| SKU | Minutes | $/min | Cost |
|---|---|---|---|
| Actions Linux | 179 | $0.006 | **$1.07** |
| Actions macOS 3-core | 176.23 | $0.062 | **$10.93** |
| Actions storage | 3.44 GB-hr | — | <$0.01 |

Near-identical minutes on each; **macOS was 91% of the spend** at 10.3× the rate.
The problem is *which runner*, not *how often*.

Measured durations from the same day:

| Workflow | Runner | Typical | Linux-equivalent | Verdict |
|---|---|---|---|---|
| `pr-title-lint` | ubuntu | 3–5 s | ~5 s | negligible |
| `docs-audit` | ubuntu | 15–19 s | ~19 s | negligible |
| `tool-tests` | ubuntu | 22–24 s | ~24 s | negligible |
| `machine-tests` | ubuntu | 29–37 s | ~37 s | negligible |
| `e2e` (units job) | ubuntu | seconds | seconds | negligible |
| **`siliconsheep`** | **macos-14** | **~3.5 min** | **~35 min** | **dominant** |
| **`drift-gates`** | **macos-latest** | builds SheepShaver, 30 min cap | **up to ~300 min** | **dominant** |
| `e2e` (run job) | self-hosted macOS | — | not billed | free |

The four Linux gates together cost roughly **90 seconds of Linux time per PR**.
One `siliconsheep` run costs more than twenty of them. The budget was not spent
by running too many cheap checks; it was spent by running two expensive macOS
jobs automatically.

### Cost after [#1326](https://github.com/khawkins98/NewSheep/issues/1326)'s follow-up (2026-09-11)

All of it is now self-hosted and therefore **$0**, so the remaining number that
matters is wall-clock. Two Contabo runners serve the long jobs (`contabo-x86_64` and
`contabo-x86_64-2`), so those pair up rather than fully serialising. A third,
`contabo-x86_64-3`, serves only the short checks (see below).

### Current queue cost (2026-09-27)

The 2026-08 durations in the table above are historical, not today's tool-suite
budget. The expanded `tool-units` job took **15m17s** on
[#2125](https://github.com/khawkins98/NewSheep/actions/runs/36345413538) and
**14m56s** on [#2126](https://github.com/khawkins98/NewSheep/actions/runs/36346206021).
When two such jobs occupy both Contabo runners, short title/body lint and docs
jobs queue even though their own work takes seconds. A queued check is pending,
not a failure or a pass; run its local preflight while waiting, then confirm
the CI result before calling the PR fully green.

### Short checks have their own runner (2026-09-30, [#2130](https://github.com/khawkins98/NewSheep/issues/2130))

`pr-title-lint`, `pr-body-lint`, `docs-audit`, `source-contracts`,
`cancel-closed-pr-runs` and `tree-dedupe` run on `[self-hosted, contabo-short]`, a
third Contabo instance (`contabo-x86_64-3`) that carries **only** the `contabo-short` label,
while multi-minute suites (`machine-tests`, `e2e-harness`, `configure-addressing`,
`sheepssl-units`, `siliconsheep-units`, and `tool-tests`) share the two-runner `contabo` pool.
The long jobs ask for `contabo`, which that instance lacks, so a tool suite can never occupy
it, and the short checks no longer queue behind two 15-minute suites. The maintainer chose
this over hosted Ubuntu minutes, given the 2026-08 billing refusal.

What this does **not** give: a fallback. `runs-on` labels are AND-ed, so if
`contabo-x86_64-3` is offline the short checks stay queued. They do not fall
back to the other two instances. Check with
`gh api repos/khawkins98/NewSheep/actions/runners --jq '.runners[]|{name,status}'`.
Wire only seconds-long, headless Linux checks to `contabo-short`; anything heavier
belongs on `contabo`.

`machine-tests`, `tool-tests`, `source-contracts`, `sheepssl-units` and `siliconsheep-units`
are filtered with a
trailing `!**/*.md` (re-including executable doc inputs such as `POKE-LEDGER.md`, `ADDRESS-CODEX.md`,
and `DIAGNOSTIC-INDEX.md` where needed), so **a pull request whose every changed path is ordinary
Markdown runs only `docs-audit` and `pr-title-lint`** — seconds, not minutes. The filter is a
`paths` allowlist plus one negation; it has no diff-parsing step and no job that
could report green having scanned nothing. A PR touching one `.py` and one `.md`
still runs everything.

`machine-tests` is also filtered on the inputs its *audit* steps read, not just
the two trees its C++ suite builds ([#1341](https://github.com/khawkins98/NewSheep/issues/1341)): `SheepShaver/tools/*lane*visibility*`,
`lane_source_model.py`, `instrument-guard-mutation.py`, `SheepShaver/src/kpx_cpu/**`
and `SheepShaver/src/include/**`. Before that, the lane-visibility audit -- the gate that
stops an instrument from measuring something other than what its consumers
believe -- did not run on a PR that changed the manifest it checks or the
`ppc-cpu.cpp` it derives the truth from. PR [#1340](https://github.com/khawkins98/NewSheep/issues/1340) added two instruments and
`machine-tests` never ran; it was green only because its author ran it by hand.
**When you add a step to a filtered workflow, add that step's inputs to the
filter in the same commit** -- a gate whose subject is outside its own trigger is
not a gate.

This is safe to do here because the repository has **no required status checks**
(`branches/main` reports `protected: false`, and the protection API answers 403 —
branch protection needs GitHub Pro on a private repo). A `paths`-filtered job that
does not run reports as *pending*, never *success*; that would block a merge if it
were required, and it is not. **Re-check this before enabling branch protection or
going public.**

## Qualification path before automatic CI returns

Do **not** restore the previous configuration wholesale. [#620](https://github.com/khawkins98/NewSheep/issues/620) replaces the
old macOS drift lane with the dispatch-only `ARM64 Linux gates` workflow:

1. **Qualify the ARM64 lane by dispatch.** It builds from a clean checkout,
   records and checks the actual address-mode macros, runs the existing portable
   machine and tool suites, and runs `make test-jit` on the same ISA the JIT
   targets.
2. **Only after a hosted run is green, restore an automatic pull-request trigger.**
   [#620](https://github.com/khawkins98/NewSheep/issues/620) owns that evidence and the path-filter decision. The standalone x64 Linux
   workflows remain useful until parity is proven; do not delete them on theory.
3. **Keep SiliconSheep dispatch-only on macOS.** The Tauri app build and any
   explicit `MAP_JIT` coverage are genuinely macOS-only. The asset-bearing E2E
   run remains manual on the unbilled self-hosted Mac.
4. **Only then consider raising the spending limit**, with hosted macOS still
   absent from the automatic path.

## Caveats when dispatching by hand

- `pr-title-lint` reads `github.event.pull_request.title`. Under
  `workflow_dispatch` there is no PR context, so dispatching it is not
  meaningful — it is listed here for completeness, not as a manual gate.
- `ARM64 Linux gates` installs `binutils-m68k-linux-gnu`; without its assembler,
  three `test_synthetic_ata_driver` tests ERROR rather than skip, reporting
  failure while proving nothing about drift.
- `e2e`'s `e2e-run` job needs a logged-in self-hosted Mac with staged assets.

## Local gates remain the real contract

Nothing here changes what must pass before a merge. From `SheepShaver/`:

```
make test-jit          # JIT codegen gate; score must be 100
make -C src/machine check-portable
make e2e               # Mac OS 9.2.2: boot -> Finder -> authentic shutdown
make e2e-oldworld      # OldWorld 8.6 paravirtual smoke
make e2e-newworld      # NewWorld lifecycle (9.2.2 default; RUNS=N for timing)
```

Those run on a developer machine at no billing cost and are stricter than the
hosted subset. The hosted gates exist to catch what a local run does not — a
fresh checkout, a Linux toolchain, and the things people forget to run.
