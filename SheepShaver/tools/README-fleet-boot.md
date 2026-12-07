# fleet-boot.py — fleet boot search over the ss-slot pool

`fleet-boot.py` runs a **matrix of HEAVY boot configs in parallel** across the
`ss-slot` pool, **scores each by the boot-progress ladder + measured terminal
signals**, and **ranks by furthest-reached**. It is the parallelized realization of
combined-gate / delta-debugging cut-set search — my "fleet of workers racing boots
to see which config gets furthest."

It builds directly on the existing tooling:

- **`ss-slot-boot.sh`** — the slot-protocol wrapper (atomic lease, per-slot isolated
  prefs/logs/NVRAM, SIGTERM-at-timeout). fleet-boot never launches the emulator
  itself and never global-`pkill`s.
- **`boot-progress.sh`** — the authoritative rung (L0..L4+) source. Every config's
  rung comes from here, not from inference.

## When to use (and when not)

**Reach for fleet-boot when you need to know WHICH CONFIG GETS FURTHEST, REPRODUCIBLY** —
specifically, to establish or verify an A/B baseline, search for a combined-gate cut-set, or
confirm that a new gate advances the boot-progress rung without regressing others.

Good fits:
- You have a candidate gate (or several) and want to know whether adding it moves the ladder
  rung before spending time on deeper diagnostics.
- You need a reproducible baseline: run the 8-gate matrix, confirm rank #1 is the baseline,
  then re-run after a change to measure delta.
- You want to delta-debug a gate set down to its minimal jointly-sufficient subset (`--ddmin`
  generates the first round; subsequent rounds are manual today).

**When NOT to use fleet-boot:**
- It does not read guest cells — there is no WATCH arming. If you need to know *what* changed
  inside the guest, pair fleet-boot with an instrumented boot
  carrying `NS_JIT_WATCH_ADDR` / `NS_M18_PAGED_READ`.
- `program_max` and `ring_lines` come back null/0 on a hard SEGV — that is a crash artifact,
  not a regression in those metrics. Check `segv: true` in the JSON first.
- `terminal_pc` is the last disasm-window PC in the boot log, not the fault-marked instruction
  pointer. Trust the `>` marker line in the raw boot log for the actual fault address.

Rule of thumb: **fleet-boot = which config wins · classic instruments = why/where.**

---

## Quick start

```bash
cd SheepShaver/tools

# Built-in default matrix (HEAVY 8-gate baseline + two variants), 3 workers:
python3 fleet-boot.py --max-slots 3 --json --json-out /tmp/verdict.json -v

# Your own matrix:
python3 fleet-boot.py --matrix my-matrix.json --max-slots 3 --json
```

A fresh git worktree has **no built emulator of its own**; fleet-boot auto-detects a
built `SheepShaver` binary (via `NS_SLOT_BINARY`, then the tree next to the resolved
`ss-slot-boot.sh`, then sibling worktrees), or pass `--binary /path/to/SheepShaver`.

## Matrix format

JSON (or YAML if PyYAML is installed) — a list of `{label, env}`:

```json
{
  "configs": [
    {"label": "heavy-8gate-baseline",
     "env": "NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1"},
    {"label": "heavy-8gate+nrlib-pef-finalize",
     "env": "... NS_M18_NRLIB_PEF_FINALIZE=1"}
  ]
}
```

**`env` is the SPACE-separated gate string** passed straight to `ss-slot-boot.sh
--env`. **NEVER use semicolons** — a `;` silently drops all but the first gate (the
well-known footgun). fleet-boot rejects any `env` containing `;` at load time.

## Scoring (the fitness function)

For each finished boot fleet-boot captures, from the boot log:

| field | source | meaning |
|-------|--------|---------|
| `rung` / `rung_name` | `boot-progress.sh` | authoritative ladder rung (L0..L4+) |
| `terminal_pc` | last `0x68xxxxxx` in the log | within-rung progress proxy |
| `terminal_kind` | classified | `park-#101-dsCoreErr-spin` (0x68067ed4), `SEGV`, `crash-...`, or the raw last PC |
| `program_max` | `program_max=N` | max PROGRAM# delivered (NK scheduling depth) |
| `dr68k` | `dr68k=1` / `[DR68K] first instruction` | did the 68k DR emulator start |
| `ring_lines` | `[RING`/`[HB ` count | trace-ring activity volume |
| `park_hits` | 0x68067ed4 outside banner lines | [#101](https://github.com/khawkins98/NewSheep/issues/101) park signal count |
| `segv` | `[SEGV]`/`SIGSEGV` | crash flag |

**Ranking (furthest-reached first):** `(rung desc, ring_lines desc, program_max desc,
terminal_pc desc)`. The PC is only a tiebreak — it never overrides the ladder rung.

**Truth protocol:** same rung != same PC. The table prints **both** the rung and the
actual terminal signature, so a config that crashed past the park (e.g. L4 + `SEGV`) is
never silently equated with a clean L3 park. The rung is from `boot-progress.sh`;
everything else is a direct grep of measured log lines — no inference.

## Output

Human table (stderr) ranked furthest-first, plus the per-config boot.log path for
drill-down. With `--json`, an agent-first verdict on stdout:

```json
{
  "configs": [{"label","env","rung","rung_name","terminal_pc","terminal_kind",
               "program_max","dr68k","ring_lines","park_hits","segv",
               "exit_status","boot_log","elapsed","ok"}],
  "winner": "<label of rank #1>",
  "ranking": ["<label>", ...]
}
```

`--json-out FILE` also writes it to a file.

## Slots, waves, and the concurrency reality

- fleet-boot discovers the slots that are **unlocked at start**, takes the first
  `--max-slots` of them, and assigns each concurrent worker a **distinct explicit
  `--slot N`**. Matrices larger than the worker count run in **waves** (a worker picks
  up the next config when its slot frees).
- **Keep `--max-slots` low (default 3)** when a co-resident agent is booting, so you
  leave it free slots. An externally-held slot is detected (`is busy`), deferred with a
  backoff, and retried on another candidate.
- Per-config latency ≈ the `--timeout` (a HEAVY boot parks/spins; it does not exit on
  its own), so throughput ≈ `max_slots` boots per `timeout` window. With 3 workers and
  a 45s timeout, a 9-config matrix is ~3 waves ≈ 135s.

### Why explicit `--slot` (a wrapper race we route around)

Observed 2026-07-02: **two simultaneous `ss-slot-boot.sh` *auto-pick* invocations can
both acquire `slot0`.** `try_acquire()` has a TOCTOU window — invocation A `mkdir`s the
lock but has not yet written its lease, so invocation B sees the *previous* run's stale
lease (dead PIDs), takes the reclaim branch, `rmdir`s A's lock and re-`mkdir`s its own.
Both then believe they own slot0. fleet-boot avoids this entirely by never using
auto-pick: it hands each worker a **distinct** slot number, so no two of its own workers
can collide. (The wrapper race itself is a separate, pre-existing issue in
`ss-slot-boot.sh` and is out of scope here — fleet-boot only routes around it.)

## Guided search (ddmin) — WIRED recursion

`--ddmin` runs a Zeller (ESEC/FSE 1999) delta-debugging cut-set search over the gate
set of the **first** matrix config and **recurses to the minimal jointly-sufficient
subset** — the smallest gate set that still reaches a declared target. Give it a
**predicate** and it drives the boots itself:

```bash
# Minimize the HEAVY 8-gate set to the smallest subset that still reaches rung >= 3:
python3 fleet-boot.py --ddmin --target-rung 3 --max-boots 64 --json --json-out dd.json -v

# Or target a specific terminal PC (substring match on the measured terminal_pc):
python3 fleet-boot.py --ddmin --target-terminal 68067ed4 --json
```

**SAME-REASON predicate (construct-validity — the load-bearing guard).** Rung alone is
NOT a valid target: two configs can reach the same rung for **different reasons** (a
genuine L4 advance vs an L4-SEGV crash), so a rung-only ddmin can converge on a wrong
subset even with unlimited boots. The predicate therefore matches on the **terminal
SIGNATURE**, not just the rung number:

- ddmin boots the **full gate set first** (round 0) and captures its measured terminal
  signature (`terminal_kind` + crash-ness) as the **reference**.
- Every candidate subset must reproduce **that same signature** to count as "reaching",
  in addition to the rung floor. The candidate's emulator-produced `CONFIG-FP
  resolved=...` is mandatory evidence; a missing or malformed fingerprint is rejected.
  Input-token deletion is never described as a selector's off arm: for example, deleting
  `NS_M18_TRAMPOLINE=1` on NewWorld leaves `TRAMPOLINE=1` in the resolved policy.

Predicate flags (applied to each config's measured JSON verdict — rung from
`boot-progress.sh`, terminal from the log; never inferred):

- `--target-rung R` — ladder floor "reaches rung >= R". **Not same-reason on its own**;
  ddmin ANDs in the reference terminal signature automatically.
- `--target-terminal PC` — pin the terminal PC (substring match on `terminal_pc`).
- `--target-signature KIND` — pin the same-reason `terminal_kind` explicitly (e.g.
  `SEGV`, `park-#101-dsCoreErr-spin`); overrides the auto-captured reference kind.
- `--max-boots N` — boot budget **safety cap** (default 64). Rounds run in **parallel**
  (see below), so a real converge is cheap. On exhaustion ddmin returns the smallest
  **validated** reaching subset found so far, marked `converged:false` and reported as
  **"UNVERIFIED best-effort (budget-limited) — NOT a proven minimal set"** (never
  "minimal jointly-sufficient"). Results are memoized by gate frozenset.

**Parallel rounds (performance).** ddmin is sequential *across* rounds, but the
subset/complement candidates *within* a round are independent, so each round is booted
as **one parallel batch** across the slot pool (up to `--max-slots`, cap 8, via the
TOCTOU-safe explicit-`--slot` path). Wall-clock is ~ *(rounds × timeout)*, not
*(total-boots × timeout)*.

**Precondition:** the full gate set must itself reach the target (else there is nothing
to minimize — reported as such). The JSON verdict is `{mode:"ddmin", minimal_gate_set,
dropped_gates, boots_used, converged, reference_signature, note,
trace:[{gates,reaches_target,rung,terminal_kind,segv}...]}`.

**Minimized sets are a DELTA over the slot and machine defaults.** `ss-slot-boot.sh`
always supplies its reported `env_defaults`, and the NewWorld machine profile independently
defaults every graduated selector in `GRADUATED-SELECTORS.md` on. Therefore a token "dropped"
by ddmin is only redundant relative to those defaults; it is not evidence that the selector
was off. The verdict declares `candidate_semantics:delta-over-slot-and-machine-defaults`,
gets `base_env` through the wrapper's authoritative `--print-resolved` API, and includes the
full `reference_resolved_policy`, `minimal_resolved_policy`, and per-candidate resolved policy.
Use explicit `NAME=0` versus `NAME=1` for an actual graduated-selector A/B.

Measured example (2026-07-02, `ss-converge` [#165](https://github.com/khawkins98/NewSheep/issues/165) A/B to true convergence, 9 boots / 4
parallel rounds / ~231s wall; `converged:true`): the winner is the finalize config
reaching **L4-SEGV at 0x6806e2e0** (a crash *past* the [#101](https://github.com/khawkins98/NewSheep/issues/101) park). The same-reason minimal
DELTA is **just `NS_M18_NRLIB_PEF_FINALIZE=1`** — every reaching subset reproduces
0x6806e2e0, every miss stops at the L3 park 0x6806d764. Positive/negative controls confirm
it: `base-only` and `NS_M18_TRAMPOLINE`-only both stop at the L3 park, while
`NS_M18_NRLIB_PEF_FINALIZE`-only reaches the L4-SEGV — so `NS_M18_TRAMPOLINE` is neither
necessary nor sufficient for this signature (the base's `NS_NW_TRAMPOLINE` already supplies
the trampoline). This is same-reason **measured**, not the earlier rung-only artifact: a
rung-only predicate accepts any subset that merely scores rung>=4 (a *different-reason*
crash counts), which is the construct-validity bug this predicate fixes.

### Round-1 plan only (no boots)

`--ddmin` **without** a predicate (or `--ddmin-plan`) keeps the old behavior: it prints
the round-1 `subset-*/complement-*` delta matrices for a driver to boot manually, then exits.
The JSON marks their candidate semantics explicitly; absence must not be interpreted as off.

```bash
python3 fleet-boot.py --ddmin > round1.json          # plan only, boots nothing
python3 fleet-boot.py --matrix round1.json --json     # boot them yourself
```

### Closed-loop driver + invariant gate (siblings)

- `ss-converge.py` orchestrates the whole loop (rank a hypothesis space → shrink the
  winner via this `--ddmin` recursion → emit a converged `--json` verdict). It shells
  out to fleet-boot; it does not reimplement it. See its header docstring.

## Guardrails

- **Read-only w.r.t. the guest.** Only existing gate env vars are set; no emulator code
  change, no `NS_SEED_MEM`, no stack-cell seeds.
- **Slot protocol only.** Never global-`pkill`; `--reap-when-done` uses the lease-aware
  `ss-reap.sh` (never by name). Never touches `~/.sheepshaver_prefs`.
- **Scores are measured, not inferred** — `boot-progress.sh` + grep, with the actual
  terminal signature reported per config.

See `README-slots.md` for the underlying slot protocol and
`docs/newworld-boot/BOOT-PROGRESS-LADDER.md` for the rung definitions.
