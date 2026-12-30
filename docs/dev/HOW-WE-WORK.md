# How we work

This project targets thin, fast **Mac OS 9.2.2** emulation on Apple Silicon, with substantial guest
execution optimizations and ATI graphics. On the supported path (`v02.28` ROM, Coherent Memory,
128/256/512/768 MiB) the guest's own Virtual Memory setting decides whether VM runs
([#3451](https://github.com/khawkins98/NewSheep/issues/3451)); outside that scope guest VM requests
are declined. Other Classic Mac OS releases are
[softly deprecated, best effort](../newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy).

Replaces the archived 2026-09 process docs (`TRUTH-PROTOCOL.md`, `MILESTONE-WORKFLOW.md`,
`MULTI-AGENT-FEATURE-WORKFLOW.md`, `CODEX-FLEET-PLAYBOOK.md`, `DEBUG-TOOLING-LEVELS.md`). Detailed
internal maintainer procedures (host-lock queues, convergence/loadgate runbooks, merge trains, and
swarm prompt templates) live in [`MAINTAINER-RUNBOOK.md`](MAINTAINER-RUNBOOK.md).

## Measuring

- **Build fresh before you measure.** A stale binary is not evidence. Match builds by `sha256`
  (same-directory clean rebuild) or `binary_build_id` (launch record / gate receipts,
  [README-slots](../../SheepShaver/tools/README-slots.md#build-reproducibility-and-binary_build_id-1957)).
- **Start from current `main` and quote your base commit.** Do not move branches or shared
  checkouts (`git reset --hard`, force-pull) while another agent is live; use separate worktrees.
  See [re-verifying rules](../../CONTRIBUTING.md#re-verifying-when-main-moves).
- **Name the arm: ROM version x VM on/off x boot medium** in the claim sentence itself.
- **A zero proves nothing without an in-band, live-window positive control.** A witness must be
  registered inside the measured lane and active across the exact phase/window claimed (unprinted
  gated printers are `UNPRINTED`, not zero).
- **Bind run identity via slot `lease`, never log-scraping.** Use `exact_lease_identity()`
  (`wrapper_pid`, `emu_pid`, `label`, `start`, `rundir`) with liveness checks and refuse as
  `FATAL-HARNESS` on mismatch. Every literal in a scoring table must come from a printer both armed
  and reached on that arm's code path.
- **Use the QEMU oracle differentially (`ss-trajdiff.py`) and early.** QEMU `mac99` is QEMU
  evidence, not Apple Open Firmware evidence. Under the **two-reference Gestalt rule**, classify a
  value as a defect only when it differs from *both* references.
- **Do not forge values.** Never write guest queue state, completion flags, or interrupt state to
  satisfy a consumer; `UNMEASURED` is a valid outcome. Never publish an unrun recipe without marking
  it `UNRUN`. Retain original logs/artifacts for both control and treatment arms.
- **Control timing and host confounds.** Compare arms on one binary and one instrument set; keep
  timing-heavy instruments off go/no-go pairs; run go/no-go comparisons interleaved (`n=2`: `C,T,C,T`)
  with failure-class void rules keyed to guest events; score mechanism wins against the owning issue's acceptance criteria;
  verify ring walkers in guest address space; and profile before optimizing.
- **Quote command output; do not recall it.**

<!-- CLAIM-REF: 1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS status=WITHDRAWN -->
**If you can name the artefact, open it before writing a property of it.** State the exact domain
of every search (paths and whether symlinks are followed) and prefer `git grep` over `grep -r`. The
historical `1,826` / `~10` count errors in [#1695](https://github.com/khawkins98/NewSheep/issues/1695)
were caused by `grep -r` skipping symlinks (the 101 `shared/` symlinks were later collapsed in
`#98` Stream 2C, but stating search domains remains binding; see
[`FALSIFICATION-LEDGER.md`](FALSIFICATION-LEDGER.md)).

### Accepting performance work

**Measure work, not host time** (maintainer decision, 2026-11-12,
[#2927](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6825722870)):

- **Guest work to a marker:** `[READY-WORK]` blocks by region, compiled blocks, bridged/delegated
  instructions, JIT exits, exceptions/interrupts, plus jump-cache hit counts
  (`[JIT-ILOOKUP] hits=`, `[JIT-ILOOKUP-ARENA] hits=`/`bcctr_hits=`, `[JIT-ILOOKUP-RAM] hits=`/`hits_ir0=`).
  Compare only runs with matching jump-cache flags (or sum all five hit counts).
- **Name the dispatcher state:** Run `SheepShaver/tools/diagnostics/ss-fastpath.py boot.log` and
  quote its state with any count or timing (`OFF` means an armed observer disabled the fast path).
- **Host work to the same marker:** Retired instructions (`proc_pid_rusage` `ri_instructions`,
  `/usr/bin/time -l`).
- **Code complexity:** Static instructions, hot-path branches/calls, net LOC, and special cases.
- **Indicative wall/CPU time:** Record with `load5` for context only; never accept/reject on
  seconds alone, and do not wait for a quiet host for work-count runs. Compare `j2i` counts within
  the same boot-mode cluster (~8,675 / ~8,750 / ~8,800).

**Reporting rule for every boot quoted in a PR:** Quote the full verdict line containing the
**top-level verdict**, the **shutdown verdict (`shutdown=...`)**, and the **DSErr line (`dserr=...`)**
(never summarize as bare `PASS`).

**Default state of a new JIT feature:** Propose default ON (with one opt-off switch) only when
(1) offline invariants + mutant kills pass, (2) pre-registered work counts moved as predicted,
(3) boots pass all three verdict items, and (4) one application-lifecycle run is clean. Otherwise
propose default OFF and name the gap. All JIT/CPU-core merges require maintainer sign-off. Design
precedents live in [BENCHMARKS](../BENCHMARKS.md#design-precedents).

## Boots

- **Admission by claim class:** Functional and count-based boots run under
  `SheepShaver/tools/core/ns-host-lease shared` (`/tmp/ns-boot-flock`, up to `NS_BOOT_SHARED_MAX=6`
  across `slot0..slot15`). Timing/seconds (`clean=1`) and convergence boots take
  `ns-host-lease exclusive` (`ss-slot-boot.sh --exclusive`). End-user `SheepStation.app` sets
  `NS_SHEEP_BOOT_NO_TOKEN=1`.
- **6-minute default cap:** Dev/CI boots cap at 360 s except for registered convergence (900 s),
  prior-witnessed functional app lifecycle (3,600 s), or single post-READY read-only diagnostic
  (600 s) runs documented in [`MAINTAINER-RUNBOOK.md`](MAINTAINER-RUNBOOK.md#6-boot-cap-exceptions-loadgate-and-historical-measurement-lessons).
- **Load recording vs gating:** Functional runs record host load via `ns-loadgate.sh` (`sample`,
  `monitor`, `report`) without running `wait` or requiring `load5 <= 4`; load-sensitive seconds
  claims retain `wait`. Full details and historical `#1709`/`#1829` notes live in
  [`MAINTAINER-RUNBOOK.md`](MAINTAINER-RUNBOOK.md#load-recording-and-ns-loadgatesh).

## Claiming

- **One landing PR = one coherent outcome with measured evidence.** Consolidate diagnostic stacks
  before PR review (`#1639`). Verify delegated outputs (comments, PR bodies, receipts) are visible.
- **Tag every claim `VERIFIED` or `SUSPECTED`**, and state what did *not* happen (negative controls,
  absent markers, unrun arms). Quote whole denominators (e.g. `ss-vmon-census.py` `RATE` lines).

### Gate-verdict trust boundaries (`#154` / `#163`)

**Gate verdicts belong exclusively to deterministic runners and in-band, host-observed witnesses**
(`UI_SNAPSHOT`, `CONSOLE_FRAME`, `DSErrCode [$AF0]`, `ss-screen-verdict.py`, `gates.sh`).

- **Cooperative channels are never a gate verdict:** Replies from the cooperative Guest Agent
  (`RPC_METHOD_GUEST_AGENT_REQUEST`, `trust="guest-cooperative"`) and calls driven through the
  in-app MCP server are setup and user/agent convenience paths only. Nothing driven through MCP
  may be quoted as a measured gate result, and no gate runner or verdict helper may import MCP or
  consume Guest Agent replies (`SheepShaver/tools/tests/test_gate_verdict_boundaries.py` enforces
  this across `tools/`, `SheepShaver/tools/`, and `SheepShaver/e2e/`).
- **Testing MCP itself:** `make e2e-mcp-live` lets MCP act, and decides the result without reading any
  MCP reply (`run_mcp_live_922.py`, the one runner that may start the MCP server).
- **Single explicit exception:** The default-off, nonce-bound `[SHEEPSTATION-TESTBENCH]` exit code
  (`200+N`) under `NS_TESTBENCH=1` (validated by `test_slot_testbench_verdict.py`).

## Working with agents

Use sub-agents for non-trivial parallelizable questions or disjoint file edits; keep `<= 3` active
writer worktrees plus the lead. One agent owns one role and one deliverable. Full role definitions,
team makeups, and operating rules 1-10 live in
[`MAINTAINER-RUNBOOK.md`](MAINTAINER-RUNBOOK.md#5-multi-agent-teams-operating-rules-and-swarm-prompt-block).

### Gate, rebase, and merge discipline for swarms and orchestrators

1. **Pick the narrowest eligible gate tier** (`tools/gates.sh auto` or [`CONTRIBUTING.md#build-and-gate-selection`](../../CONTRIBUTING.md#build-and-gate-selection)); never set `NS_GATES_SKIP_HOST_LOCK=1`.
2. **Iterate fast; gate once *after* red-team review** (bundle cosmetic fixes before the single
   branch-tip gate, or defer to a follow-up).
3. **Match host lock capacity:** `<= 3` active writers, `<= 2` concurrent shared-lock `gates.sh`
   runs, serialize GUI WebView tours on `/tmp/ns-gui-lock`.
4. **Never re-gate** on PR-body edits, `.md`-only edits (`tools/gates.sh docs` or the 4 doc
   scripts), or unrelated `main` movement.
5. **Bounded mechanical conflicts only (`git merge origin/main`, never `rebase`):** Hard stop on
   `kpx_cpu/`, `machine/`, `emul_op.cpp`, ROM/MMU logic, or non-additive edits; preserve exact-SHA
   receipt honesty (`UNMEASURED at <new-SHA>`).
6. **Integrate related PRs** into a parent branch and gate the combined tip, or use a signed-off
   [merge train](../../CONTRIBUTING.md#merge-train-for-a-signed-off-batch).

The copy-pasteable swarm discipline prompt block is in
[`MAINTAINER-RUNBOOK.md`](MAINTAINER-RUNBOOK.md#copy-pasteable-swarm-gate-and-merge-discipline-prompt).

## Gates

Gate tiers, merge rules, and the host gate lock are documented in
[`CONTRIBUTING.md#build-and-gate-selection`](../../CONTRIBUTING.md#build-and-gate-selection) and
[`CONTRIBUTING.md#host-gate-lock`](../../CONTRIBUTING.md#host-gate-lock). A gate that cannot run is
`UNMEASURED`, never passing. Commit and branch rules:
[`CONTRIBUTING.md#branches-commits-and-pull-requests`](../../CONTRIBUTING.md#branches-commits-and-pull-requests).
