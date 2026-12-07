# ROM Harness — Headless JIT Exerciser

A standalone tool that loads a Mac ROM file and exercises the SheepShaver AArch64 JIT
by compiling and executing real ROM code blocks, comparing JIT output against a built-in
reference interpreter.

## What It Does

1. **Loads the ROM** — reads the raw 4MB ROM file into memory
2. **Scans for blocks** — finds PPC basic blocks (instruction sequences ending at branches)
3. **Filters** — skips blocks with memory access, privileged ops, or EMUL_OP trampolines
4. **Tests each block** — seeds registers with deterministic pseudo-random values, runs both
   interpreter and JIT, compares all 32 GPRs + CR + XER + LR + CTR + PC
5. **Reports** — shows pass/fail counts, JIT coverage stats, and detailed mismatch info

## Building

```bash
make        # builds rom-harness
make clean  # removes build artifacts
```

## Usage

```bash
# Full scan of all testable blocks
./rom-harness <rom-file>

# Quick smoke test (first 500 blocks, stop on first failure)
./rom-harness <rom-file> --count=500 --stop-on-fail --verbose

# Test a single block at a specific ROM offset
./rom-harness <rom-file> --entry=0x1910 --verbose

# Multi-pass with different random seeds
./rom-harness <rom-file> --passes=10 --seed=42

# Control block size
./rom-harness <rom-file> --min-insns=2 --max-insns=16
```

## Options

| Option | Description | Default |
|--------|------------|---------|
| `--offset=0xN` | Start scanning at ROM offset | 0 |
| `--count=N` | Max blocks to test (0=all); limits testing, not the scan | 0 |
| `--verbose` | Print each block result | off |
| `--stop-on-fail` | Stop at first mismatch | off |
| `--min-insns=N` | Minimum block size | 1 |
| `--max-insns=N` | Maximum block size | 64 |
| `--entry=0xN` | Test single block at offset | — |
| `--seed=N` | Random seed for register init | 0xDEADBEEF |
| `--passes=N` | Number of random passes | 1 |
| `--compute-only` | Skip memory-access blocks | on |
| `--all-blocks` | Include memory-access blocks | off |
| `--selftest-oracle` | Oracle self-test, no ROM (see below); `--selftest-branch-lr` is an alias | — |

## Oracle self-test (`--selftest-oracle` / `make test-rom-oracle`)

`test-rom` scores the JIT against this harness's own interpreter, so an interpreter bug is
reported as a JIT failure. `make test-rom-oracle` (from `SheepShaver/`) checks the interpreter
against hand-computed PowerPC ISA results in four groups, each printing `N/N passed`. It needs no
ROM and no JIT.

- **Branch LR** ([#1892](https://github.com/khawkins98/NewSheep/issues/1892)): linked conditional branches (`bcl`, `bclrl`, `bcctrl`, taken and not
  taken, plus LK=0 controls). Until [#1892](https://github.com/khawkins98/NewSheep/issues/1892) the interpreter wrote LR only on a taken linked branch;
  on the 96CD923D OldWorld ROM that produced 19 of the 22 `make test-rom` failures.
- **CR-logical** ([#1902](https://github.com/khawkins98/NewSheep/issues/1902)): all eight XL-form CR ops over all four input pairs, against written-out
  truth tables. Each case pre-loads the destination bit with the inverse of the answer, so an op
  must both set and clear it. Until [#1902](https://github.com/khawkins98/NewSheep/issues/1902) `crorc` computed `a | ~b` on ints and always set the
  bit (the `ROM+0x01b0dc` failure), and `crnand` was not implemented at all.
- **XO-form OE** ([#1914](https://github.com/khawkins98/NewSheep/issues/1914)): add/subtract/negate/multiply/divide with OE=1 must set or clear XER[OV]
  for this result, make SO sticky, and (with Rc=1) copy the new SO into CR0; two OE=0 rows must
  leave OV alone. Until [#1914](https://github.com/khawkins98/NewSheep/issues/1914) the interpreter decoded OE and ignored it, and did not decode
  `mullwo`/`divwo`/`divwuo` at all. Divide-overflow rD (ISA-undefined) follows the real
  interpreter and JIT: divw fills rD with rA's sign bit, divwu gives 0.
- **Branch target** ([#1914](https://github.com/khawkins98/NewSheep/issues/1914)): `bclr`/`bcctr` branch to LR/CTR with the two low bits cleared, for all
  four low-bit patterns. Until [#1914](https://github.com/khawkins98/NewSheep/issues/1914) the interpreter branched to the raw LR.

## JIT block chaining is off during the comparison

<!-- CLAIM-REF: 1902-ROM-HARNESS-0760B0-IS-A-JIT-BRANCH-DEFECT status=WITHDRAWN -->
The oracle runs one scanner block. With chaining on, a JIT block whose exit PC is an
already-compiled block (one tested earlier in the same scan, or itself) jumps straight into it,
so the JIT runs guest code the oracle never ran and a block's result depends on scan order. On
96CD923D this produced two false failures ([#1902](https://github.com/khawkins98/NewSheep/issues/1902)): `ROM+0x0760b0` (`bc 21,14,-28`) chained into
`ROM+0x076094`, a `b -0x1E09900`, and `ROM+0x05133c` (`bdnzf 0,.`) chained to itself and looped
to CTR=0. The harness therefore forces `NS_JIT_NO_CHAIN=1` before JIT init, prints
`Chain sites recorded: 0`, and refuses to print a score (exit 3, `test-rom` reports UNMEASURED)
if any chain site was recorded. This mode no longer tests chaining itself; boots and
`make test-jit` do.

## Mixed Mode `bclr` handoff (LR bit 0)

SheepShaver uses LR bit 0 to request a Mixed Mode switch to 68k code. The JIT's `bclr` (every
BO, with or without LK) tests raw LR bit 0 first and, when it is set, leaves the block with PC at
the `bclr` itself, without evaluating the condition, touching CTR or writing LR; the dispatcher
then runs that `bclr` in the interpreter. The JIT block therefore ends one instruction early by
design. When the terminator is a `bclr`, the oracle's LR just before it is odd, and the JIT's PC is
exactly the `bclr` address, the harness compares against the oracle state *before* the `bclr`
and counts the block on the `Mixed Mode bclr handoff:` line. These blocks are still scored (they
are in Passed/Failed). The `bclr`'s own behaviour under an odd LR is not tested here. On 96CD923D
the whole-ROM scan has 47 such blocks, all below `ROM+0x36fe08`; the old 10K-block default had 0.

## Whole-ROM scan status (96CD923D, seed `0xDEADBEEF`)

`make test-rom` tests every block the scanner finds (`--count=0`), and the scanner covers the whole
ROM ([#1948](https://github.com/khawkins98/NewSheep/issues/1948)). It prints its coverage on one line, which `test-rom` echoes:

```
Scanned ROM+0x000000..ROM+0x400000 of 0x400000 (whole span)
```

If that line says `STOPPED SHORT`, `test-rom` withholds PASS and reports
`UNMEASURED reason=partial-scan` (failures still report FAIL). The scanner's block array is sized
to the scanned span (one block per 4-byte word at most), so it cannot fill. Before [#1948](https://github.com/khawkins98/NewSheep/issues/1948) it was a
fixed 100000, which ended the scan at `ROM+0x36fe08` with nothing printed, so a larger `--count`
tested nothing more. The scan also used to skip the ROM's last word.

| Scope | Scored | Harness wall (median of 5, noisy host) |
|---|---|---|
| `--count=10000` (old `make test-rom` default) | `2265/2265` | ~0.08 s |
| `--count=100000` (first 100K blocks, up to `ROM+0x36fe08`) | `31933/31933` | ~0.2 s |
| `--count=0`, whole ROM (current default) | `68912/68912` | ~0.34 s |

Measured on `origin/main` `c9300f43d` plus this change, 2026-09-23. Seeds `1`, `42`, `0x12345678`,
`0xCAFEBABE` and `--passes=5` also give 0 failures over the whole ROM.

The part the old cap never reached (`ROM+0x36fe08..0x400000`) adds 36,979 scored blocks, and they
are almost all one shape. Scanned on its own (`--offset=0x36fe08 --verbose`), the tail scores
36,980 blocks. 36,164 of those are 2-instruction stubs: one integer op, then an unconditional
`b` (36,058 with AA=LK=0). The op is mostly `ori` (12,515), `addi` (7,240), `or` (3,932, of
which at least 3,731 are `mr`), `rlwinm` (3,789), `addic.`, `add` or `extsh`. They are real code, so they are scored, but they exercise few opcodes.
Do not read the jump from 31,933 to 68,912 as twice the opcode coverage. Versus the 100K scope,
the tail adds no JIT SIGSEGVs (80 in both). It adds 4 JIT fallbacks, 1 span mismatch and 25
interp-unsupported blocks, all skipped as before.

History: the 100K scope scored `31836/31931` before [#1914](https://github.com/khawkins98/NewSheep/issues/1914), and `31930/31933` after it. The last 3
failures (`ROM+0x1baed4`, `ROM+0x2713b4`, `ROM+0x367a80`) were a real JIT defect (`slw` then `srw`
leaking the upper host half), fixed by [#1925](https://github.com/khawkins98/NewSheep/issues/1925).

## Microbenchmark mode (`--bench` / `make bench`)

Fast, deterministic per-instruction timing of the JIT's codegen, so an
optimization can be A/B'd in **seconds, no boot**. Needs no ROM.

```
make bench                                   # run all kernels
make bench BARGS=--save-baseline=/tmp/bb.txt # record a baseline (before a change)
make bench BARGS=--compare=/tmp/bb.txt       # show % deltas vs the baseline (after)
make bench BARGS=--bench-iters=1000000       # more iterations = less noise
```

Three columns, computed by **differential timing** — each kernel is compiled at
two sizes (16 and 144 body instructions) and the fixed per-call cost
(prologue/epilogue + register reset) cancels in `(big − small) / (144 − 16)`:

| Column | What it is | Noise |
|---|---|---|
| **`ns/insn`** | wall-time per PPC op — **median** across `BENCH_ROUNDS` interleaved rounds (each round = min-of-5 after warm-up) | host-dependent (see below) |
| **`cv%`** | coefficient of variation of `ns/insn` across rounds — the host-noise estimate | — |
| **`a64/op`** | emitted **ARM64 instructions per PPC op** (from the JIT's own `code_size`) | **ZERO — deterministic** |

**The noise gate.** Timing is only `<1%` on a *quiet, cool* machine. Under load
(parallel builds/boots, a co-tenant agent, thermal pressure) it swings wildly —
a fixed, unchanged binary has been measured at **±25%**. So:
- a `cv%` above `BENCH_CV_NOISE_PCT` (3%) is flagged with `*`, and `--compare`
  prints **`NOISY`** instead of a timing delta rather than reporting a number the
  host already proves untrustworthy;
- **`a64/op` is deterministic** — it is the JIT's exact emitted-instruction count,
  identical run-to-run regardless of host load. It catches every
  redundant-instruction-removal win (trailing-MOV elimination, leaner CR0, etc.)
  with **zero noise**, and works on a loaded laptop or in CI. Use it as the
  primary signal for codegen-size optimizations; use `ns/insn` (on a quiet host)
  only for timing-only wins it can't see — instruction scheduling, equal-count
  substitutions, latency reordering.

On Apple Silicon the bench pins itself to a performance core via QoS
(`QOS_CLASS_USER_INTERACTIVE` — thread affinity is a no-op there) and times with
`CLOCK_THREAD_CPUTIME_ID` (excludes time a co-tenant preempted us). Neither
corrects DVFS/thermal; that is what the `cv%` gate is for.

Kernels target specific optimizations: `carry-chain` (adde — 0b/0f), `rc1`
(add. — 0g lazy-CR0), `alu` (RA throughput), `fp-add`/`fp-fma` (FP latency —
these run ~30× slower per insn than integer ALU because the JIT has no FP
register allocator yet; every FP op round-trips the FPRs through the regs struct),
`compute` (mullw/divw/add recurrence — models the runtime-dominant Speedometer
hot block `0x1ed7befc`), `shift` (rlwinm single-insn fast path), and the AltiVec
trio `av-add`/`av-fma`/`av-perm` (`vadduwm`/`vmaddfp`/`vperm` → NEON
`ADD.4S`/`FMLA.4S`/`TBL`). The AltiVec kernels read **a64/op ≈ 4–5** (vs 1.0 for
register-resident scalar ops) because every guest AltiVec op currently spills its
VRs to/from the regs struct (load 2–3 NEON q-regs, op, store 1) — the same
round-trip the FP-RA removed for FPRs. They are how a future **VR register
allocator** (the FP-RA analog) would be A/B'd; see `docs/planning/OPTIMIZATION-PLAN.md`.

## Threaded-dispatch microkernel (`--dispatch-bench` / `make dispatch-bench`)

Prices the **block boundary** — leaving compiled code and re-entering through the C
dispatcher — for issue **[#374](https://github.com/khawkins98/NewSheep/issues/374)**, and carries [#379](https://github.com/khawkins98/NewSheep/issues/379)'s persistent-frame model.
Deterministic, asset-free, **~7 s**.

```
make dispatch-bench                            # all four arms + attribution
make dispatch-bench BARGS=--bench-iters=2000000
make dispatch-bench BENCH_QUIET=1              # mask JIT engine chatter on stderr
```

**Why it is a separate mode, not another `BENCH_KERNELS[]` row.** `make bench` reports
`(ns_big − ns_small) / (N_BIG − N_SMALL)`, which **by construction cancels the fixed
per-call cost** — prologue, epilogue, and the dispatch round trip. That cancelled term is
exactly what [#374](https://github.com/khawkins98/NewSheep/issues/374) is about. So this mode uses the **opposite differential**: hold guest
work constant and vary the number of **boundaries**.

It models the arena's measured six-block 68k dispatch cycle (~88% of all JIT block
entries in a NewWorld lifecycle) using the real terminator words the profiler observed —
`0x4CA80020` (`bgelr cr2`, native codegen) and `0x4D850420` (`bgtctr cr1`, interpreter
fallback).

| arm | what it adds |
|---|---|
| `merged` | 1 block holding all the guest work — 1 call/iter |
| `split-direct` | 6 blocks, `fn[]` precomputed — prices prologue+epilogue |
| `split-lookup` | + the real `ppc_jit_aarch64_lookup_fast()` hash per boundary |
| `split-bridge` | + one edge routed through `emit_inline_interp_call` |

After the four [#374](https://github.com/khawkins98/NewSheep/issues/374) arms, two harness-only AArch64 arms model [#379](https://github.com/khawkins98/NewSheep/issues/379) with the same actionable
`spcflags` poll, real block-cache lookup, per-target `x19` memory-base reload, and synthetic ALU
work at six semantic boundaries. `legacy` opens the JIT's six-pair/96-byte frame six times;
`persistent` opens it once. They run paired and interleaved over nine rounds and report the saved
ns per added boundary. The same compiled arms carry a live safepoint control: body one injects an
actionable flag and body two must not run; a pre-pending flag must stop body one as well.

This model correctly screened the mechanism but did not predict a lifecycle win. [#379](https://github.com/khawkins98/NewSheep/issues/379)'s real
persistent helper reduced public entries by three orders of magnitude, yet the observer-free 3+3
NewWorld A/B was 1.39% slower by median and overlapped control noise, so the production treatment
was removed. Retain this as a cost-bound and ABI experiment tool, not as evidence that persistent
dispatch is profitable.

Successive differences give the **(a) / (b) / (c)** attribution printed at the end. It
inherits `make bench`'s `cv%` noise gate and refuses to print deltas when any arm exceeds
it.

> **Read it as a LOWER BOUND, two ways.** (1) It models the epilogue/prologue, the
> block-cache lookup, and the bridge call — **not** the further inline-guarded gates in the
> production fast-dispatch tail. (2) The harness's bridge implements only the one measured
> invariant fallthrough, not `decode()` + the real interpreter handler, so column (c) is the
> *call* cost. **`a64/op` is deliberately not reported here**: any treatment that deletes a
> boundary emits *more* code, so code size is the wrong axis and quoting it would invite
> exactly the wrong conclusion.

### Maintenance (per `docs/TESTING.md`)
- **Baselines are per-machine** (ns depends on the host CPU) — **do not commit
  them**. Record a baseline on your machine right before an optimization, compare
  right after.
- `--compare` **warns if the baseline file is older than `ppc-jit.cpp`**, so you
  never A/B against a stale baseline.
- **To add a kernel:** add a `k_*()` emitter and a `BENCH_KERNELS[]` row in
  `rom-harness.cpp`, then re-baseline. Register-only kernels work anywhere;
  memory kernels (`k_loadstore`) are deferred — guest data access needs the
  DIRECT_ADDRESSING base set up (macOS can't map the low 4 GB).

## Architecture

- **No SheepShaver dependencies** — compiles standalone against only the JIT source
- **Built-in reference interpreter** — subset PPC interpreter covering all ops the JIT handles
- **Register layout** matches the JIT's expected struct offsets exactly (verified with static_assert)
- **SIGSEGV protection** — JIT crashes are caught and reported, never abort the harness

## Interpreting Results

```
Score: 663/766
```

- **Score** = passed / (passed + failed)
- **Skipped** blocks are excluded from the score (incomplete JIT, unsupported interp ops)
- **JIT compile fail** = JIT couldn't compile the block (incomplete, unknown opcode)
- **Interp unsupported** = harness interpreter doesn't handle an opcode in the block
- **Span mismatch** = the JIT compiled/ran more instructions than the scanner's block (a `bc`
  inside the block: terminator to the scanner, fall-through to the JIT). Skipped because interp and
  JIT would run different instruction spans — see the block-model note below.
- **JIT fallback** = a block the compiler marked `complete` still emitted an inline-interp
  fallback call at runtime (`ppc_jit_interp_one`), which this standalone harness can't execute.
  These are **skipped, not fatal** — previously the bridge `abort()`ed, killing the whole run
  on the first such block and making broad random sweeps impossible. (The underlying cause —
  `complete` not distinguishing fallback-ending blocks — is tracked as fix-(ii) must-fix (a) in
  `docs/archive/2026-06/superpowers/specs/2026-06-05-verify-memory-snapshot-fix-ii-design.md`.)

> **⚠️ Most raw-ROM-scan failures are a block-model mismatch, NOT codegen bugs.** The scanner ends
> a block at the first **terminator**, and it counts a conditional branch (`bc`, opcode 16) as a
> terminator — so a `bc`-terminated block is, to the scanner, `blk.n_insns` long ending at the
> `bc`. **The JIT does not treat `bc` as a block terminator** (both arms fall through to the
> dispatcher), so it compiles and runs *past* the `bc` — `jblk.n_insns` can be much larger. The
> harness then compares a short interp run against a longer JIT run of the **same start PC**:
> registers diverge because the two ran *different instruction spans*, not because either is wrong.
> (This is the exact analog of the `NS_JIT_VERIFY` "fix (i)" block-exit problem — see
> `docs/archive/2026-06/superpowers/specs/2026-06-05-verify-memory-snapshot-fix-ii-design.md` and
> `docs/planning/OPTIMIZATION-PLAN.md` "Verify-oracle memory replay" — the old §0b-extra4 anchor
> this pointed to was renumbered away.) **This is now gated:** the harness compares only when `jblk.n_insns == blk.n_insns`
> and reports the dropped blocks as **`Span mismatch`** (so the coverage cost is visible). On the
> OldWorld ROM this cleaned the signal from ~46 failures/seed to **~7–8 span-matched, trustworthy
> failures** (≈711 bc-terminated blocks now skipped instead of producing false diffs). A future
> upgrade could *recover* that dropped coverage by running the interpreter for the
> JIT's instruction count instead of skipping. Note this means GPR diffs are no longer cascade
> artifacts — the remaining failures are genuine span-matched divergences worth refereeing.
>
> **Worked example (2026-06-05, verified).** The single-instruction block `42424642`
> (`bc BO=18,BI=9`, AA=1) "fails" here — but the JIT compiled **5** instructions past it while the
> harness interp ran **1**. The `bc` codegen itself is correct: a non-vacuous real-emulator test
> `NS_TEST_HEX="38600002 7C6903A6 42424642"` (li r3,2; mtctr r3; bc) gives **identical** interp and
> JIT REGDUMP (CTR 2→1, branch taken to the correct AA=1 target). So this is a harness
> block-comparison artifact, *not* a JIT bug and *not* a harness-interp ISA bug.
>
> To confirm any *genuinely* suspicious failure, use the **real** emulator as referee:
> `NS_TEST_HEX=<hex...> NS_TEST_DUMP=1 NS_TEST_JIT={0,1} ./src/Unix/SheepShaver`, diff the REGDUMP.
> The scanner also runs mis-scanned **data** as code (string tables `50425831`=`"PBX1"`,
> `206d656d`=`" mem"`). Net: the absolute failure count is a noisy upper bound for regression
> deltas (same seed, before/after), **not** an "N JIT bugs" figure — and it is currently dominated
> by the block-model mismatch on legitimate branch-terminated blocks.

## Bugs Found By This Harness

1. **CR logical NOP-default** — `mcrf`, `crand`, `cror`, etc. silently treated as NOPs
2. **Missing XER[SO] in comparisons** — `cmp`, `cmpi`, `cmpli`, `cmpl` didn't set CR[SO]
3. **Wrong NZCV→CR mapping in cmpi** — raw ARM64 NZCV used instead of proper signed LT/GT/EQ
4. **bdz not implemented** — only bdnz was handled, bdz (BO=0b01111) fell into wrong path
5. **bc epilogue skip-over bug** — CBZ/CBNZ +8 didn't skip the full multi-instruction epilogue

## Microbenchmark recovery and coverage

`make bench` runs generated code without an interpreter. A runtime interpreter
fallback is therefore `UNSUPPORTED`, even when compilation marked the block
complete. In particular, the JIT deliberately delegates FP arithmetic to preserve
FPSCR semantics; those kernels cannot provide native arithmetic timing here.
Fallback diagnostics retain the opcode, guest PC, kernel, body size and warmup or
sample phase. A signal is `INVALID` and ends the run immediately.

Warmup and sampling each establish a live recovery frame outside their invocation
loop. The timed loop still resets registers and calls generated code directly;
there is no per-call setjmp. The new phase boundaries and checks mean historical
timing comparisons need fresh matched controls. Host elapsed/CPU time remains
context; the emitted bytes are static codegen evidence, not retired instructions.

The coverage line labels `full` or `native-subset` and counts native, unsupported,
invalid and unrun kernels. Native rows remain usable within that declared subset.
Raw small/big emitted byte counts are printed separately, including for unsupported
kernels; their bytes do not prove the requested body executed. Incomplete coverage
returns nonzero, suppresses baseline comparison and refuses baseline publication.
An existing baseline stays intact. Native execution coverage is separate from
qualified timing: every round's small/big durations and differential must be
positive and finite, and the resulting CV must be finite and at most the existing
3% noise bound. Invalid/noisy timing is shown without a usable ns/op value,
blocks baseline saving and comparisons, and retains static emission evidence.
The legacy format contains no CV, so regenerate old baselines with this qualified
writer; earlier saved timing cannot retrospectively acquire a noise witness.
Invalid/nonfinite numerical baseline inputs are refused. Complete qualified runs preserve the legacy text format
and publish it by renaming a completed sibling temporary file.

`make test-bench-guard` runs asset-free native-return and deliberate-fallback
controls in both phases, checks recovery/disarming, and kills mutants that omit
the live guard, accept fallback as native, or leave the guard armed. It builds no
JIT and deliberately raises no native fault.

The required `make -C SheepShaver test-jit` check depends on
`test-rom-bench-guard`, which runs both recovery and aggregate fixture suites.
Aggregate tests extract the real metric/coverage/publication logic and supply
deterministic observations: full native success, incomplete execution, nonpositive
and nonfinite differentials, excessive CV, and I/O failures preserving a sentinel
baseline. No benchmark measurement or deliberate native fault is needed.
