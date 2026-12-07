# How we work

This project targets thin, fast **Mac OS 9.2.2** emulation on Apple Silicon, with substantial guest
execution optimizations and ATI graphics. On the supported path the guest's own Virtual Memory
setting decides whether VM runs ([#3451](https://github.com/khawkins98/NewSheep/issues/3451));
outside that scope a guest VM request is declined. Other Classic Mac OS releases are
[softly deprecated, best effort](../newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy).
These rules protect measurements on both product and research configurations from recurring
failure modes; retained diagnostic fixtures do not expand product support.

Replaces the 2026-09 process archive under [`archive/2026-09-freeze/docs/`](https://github.com/khawkins98/NewSheep/tree/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/docs):
`TRUTH-PROTOCOL.md`, `MILESTONE-WORKFLOW.md`, `MULTI-AGENT-FEATURE-WORKFLOW.md`,
`CODEX-FLEET-PLAYBOOK.md`, `DEBUG-TOOLING-LEVELS.md`.

## Measuring

**Build fresh before you measure.** A stale binary is not evidence. If you did not build
the tree you are quoting, you are not measuring this tree.

**"Same binary" means the same `sha256` or the same `binary_build_id`.** Since [#1957](https://github.com/khawkins98/NewSheep/issues/1957) a clean
rebuild of one commit in the same directory reproduces the whole-file `sha256`, so a lost binary
can be rebuilt and checked. A rebuild in another directory still changes the `sha256`, because
the debug map records absolute paths. `binary_build_id` (the launch record, gates receipts and
`sheep baseline`) matches across directories and covers only what dyld loads. Quote which of the
two you matched on. A record without the field is unrecorded, not a match. Scheme and limits:
[README-slots](../../SheepShaver/tools/README-slots.md#build-reproducibility-and-binary_build_id-1957).

**Start from current `main`, and quote your base commit.** `git fetch` first, then record
the branch and commit you measured. `git fetch` and stale artifact snapshots have produced
wrong results in the past. A commit hash identifies the checkout; verify claims by confirming
the fixing evidence appears in the built artifact. Once a PR is already gated, reviewed, and
mergeable, do not rebase and re-run heavy local gates merely because an unrelated change landed on
`main` — see [Re-verifying when main moves](../../CONTRIBUTING.md#re-verifying-when-main-moves).

⚠ **Do not move branches or shared checkouts while another agent is live.** `git reset --hard`,
force-pull, and merging `main` into active branches can destroy in-progress work. Sync long-lived
branches only between tasks, and use separate worktrees for parallel work.

**Name the arm: ROM version × VM on/off × boot medium.** A result missing any one arm
dimension is unreadable and easy to misread. Put all three in the claim sentence, not in a link.

**A zero proves nothing without a liveness witness.** "The marker never appeared" and "the
code never ran" are the same log. Prefer an **in-band positive control** — one registered
*inside* the lane being measured — because a control that sits outside the lane reports
success by being absent, which is exactly the failure it was meant to catch.

**The witness must be live in the WINDOW the claim covers, not merely somewhere in the
run.** A control can be in-band and genuinely fire, yet still certify a wrong zero if its lane
ended before the thing being counted began. Measured 2026-09-11 ([#1300](https://github.com/khawkins98/NewSheep/issues/1300)): a
per-selector census read `sel 8 = 0` behind a witness of **45,912,098** arena block entries —
every rule above satisfied — because the observer's legacy-JIT lane stops compiling at
`[NW-VM-SHADOW] INSTALLED` and every one of the 31,754 real calls happens after it. Partition
the counter and witness by phase, so an unmeasurable window prints
`NON-MEASUREMENT ... which is NOT a count of 0` instead of a confident zero.

**A witness certifies only the question it was built for.** "Executing" is not "idle", and
"no `$FE06`" is not "no faults". Before writing *idle*, *quiet*, *stops*, *never* or *no X*, list
each lane and event class that could carry X on this arm, and name the printer that would show
it **and its gate**. A printer gated on a flag this run did not set makes the reading
**UNPRINTED, not zero**; say so in the sentence. Measured 2026-09-14 ([#1603](https://github.com/khawkins98/NewSheep/issues/1603), [#1605](https://github.com/khawkins98/NewSheep/issues/1605)): every "idle"
on the VM-on frontier was written with the DSI printer unregistered while the guest took
~1,275 faults/s.

**Name the token that proves WHICH RUN the instrument read — and REFUSE, do not verdict, when it
does not match.** Every rule above is about the *guest*. None is about the **input**, and the
vocabulary had no term for *"I do not know which run I measured."* Measured 2026-09-19
(`i1691-drive-20260919/RESULT.md`, four boots, four for four): each attempt returned a
**pre-registered verdict on the wrong input**. `VOID` — the driver discovered the run directory
with a regex whose character class stopped at the `-` in `20260919-171659.83648`, tailed a path
that does not exist, and reported "no `[READY]`" for the best boot on record (`[READY] … 395.4 s`,
terminal ordinal 450,968). `INSTRUMENT-NOT-ARMED` — it read the *previous* run's `boot.log`, saw
`[READY]` two seconds after launch, and queried the guest ~20 s into a 414 s boot. `FATAL: no
rundir` — a **correct refusal**, which is what exposed the third mechanism: the capture's stdout is
redirected to a file, so Python **block-buffers** it and the `rundir=` line can sit unflushed for
minutes. And then **`PASS` — a false positive**, which "closed" the Finder's uncloseable `Desktop`
root window by clicking `(0,8)` into empty space and scoring a title going empty as a close. The
pre-registered vocabulary was right every time and protected the conclusion every time; **it never
once checked that the input was the right input.** The first three were nulls and cost only a scarce
quiet-host window. The fourth would have entered the record as a finding.

So: a pre-registration must name the **token by which the instrument proves it measured the intended
run** — one that could not have come from any other run — and the harness must **refuse rather than
score** when it does not match. Spell the refusal as its own non-scored outcome (`FATAL-HARNESS`),
never as one of the nulls, so a reader cannot mistake a harness failure for a guest result.

⛔ **Log-scraping for run identity is forbidden.** It failed three times in one day in three
unrelated ways (truncating regex, stale leftover file, output buffering), and each failure looked
like a result. The binding token is the slot **`lease`** — `wrapper_pid`, `emu_pid`, `label`,
`start`, `rundir`, written by the wrapper
([`README-slots.md:359`](../../SheepShaver/tools/README-slots.md)) — and the checker was already in the
tree and unused: `exact_lease_identity()` at
[`SheepShaver/tools/guest-file-mapping-probe/run_acceptance.py:252`](../../SheepShaver/tools/guest-file-mapping-probe/run_acceptance.py),
which raises `"slot lease lacks one exact PID/start/run identity"` unless the lease publishes a
numeric `emu_pid` and `start` **and** its recorded `rundir` is byte-equal to the directory being
read. Bind to that, and add the two liveness clauses a stale lease cannot satisfy: `emu_pid` alive,
and `start` at or after your own start stamp. Do not re-derive any of it from a log line.

**A literal in a scoring table must be emitted by a printer that this run both ARMED and REACHED.**
⚠ A "does this tag exist in the tree?" check is **insufficient**, and so is "is it behind the flag I
armed?" — the 2026-09-19 prereg's `INPUT NEVER DELIVERED` row was keyed on `[ADB-MM] branch=`, which
passes both tests and still could not fire. VERIFIED: the tag exists
(`SheepShaver/src/adb.cpp:992`, a symlink to `shared/adb.cpp`) and its gate is
`NS_INPUT_MOTION_TRACE` — deliberately *the same switch* as the SDL-side trace, per the comment
above `ns_adb_mm_trace()` — which that run armed (`NS_INPUT_MOTION_TRACE=1` twice in `launch`,
`[MOTION] tracing enabled` at `boot.log:58`). Yet `grep -c '\[ADB-MM\]'` over all 11,992 lines of
that run's `boot.log` is **0**, because VNC-injected absolute motion never reached `ADBMouseMoved()`
on this arm — three ungrabbed motion events were seen and the guest-cursor feed never published
(`boot.log:11796-11797`). ⇒ Before a literal earns a row, quote the printer's `fprintf`, quote its
`getenv`, and say **on which code path of the arm you are running** it executes; if you cannot show
that path, the row is decoration. Where a retained log from the same arm exists, replay the
predicate against it — the corrected prereg found that `[MOTION]` matches 2 lines where `[ADB-MM]`
matches 0, at a cost of zero boots. (Two smaller errors in the same write-up, recorded because both
were assertions about a file the same sentence cited: `[ADB-MM]` was said to occur "once in the
whole tree" — it is two paths through one symlinked file — and to sit "behind an unrelated printer",
when it is behind the identical gate.)

**Use the QEMU oracle differentially, and early.** It is the first move at a boot wall
(`SheepShaver/tools/ss-trajdiff.py`), not the last gate before a claim. It names the
divergence; a sink does not. QEMU mac99 evidence is QEMU evidence — it is not Apple Open
Firmware evidence.

**Do not forge values.** "Not measured" is an acceptable answer and often the required one.
Never write guest queue state, completion flags, modes, or interrupt state merely to satisfy
a consumer: that moves the terminal sink without changing the mechanism.

A recipe recorded but never run is equivalent to a guess. (PR [#1309](https://github.com/khawkins98/NewSheep/issues/1309): a `$0CF0` read-back recipe
was cited and reasoned from; its length argument was `atoi()`'d as decimal, so it read one
word while printing a normal-looking block.) If you write a recipe into a doc, run it first or mark
it UNRUN.

Retain and cite original artifacts, logs and capture stdout for both control and treatment arms,
including negative outcomes; a reconstructed fixture does not replace the original measurement.

**Instruments can change guest timing, and timing changes the guest.** Compare arms only within one
binary and one instrument set, and diff a control's env against its reference arm mechanically
rather than by eye. On 2026-09-17 ([#1620](https://github.com/khawkins98/NewSheep/issues/1620) T5/T5b, SUSPECTED, confounded by host load), turning on
`NS_M18_ATA_CMD_RING` on a byte-identical binary coincided with paging ~20 s later and 2 page-ins
instead of 21.

**Keep timing-heavy instruments off decision pairs.** Never arm the fault hand-off ring (or a
comparable instrument) on a go/no-go pair; on 2026-09-17 it moved the [#1642](https://github.com/khawkins98/NewSheep/issues/1642) gates-on arm's sel 5
from 114 to 98 and the SIGSEGV disappeared ([#1648](https://github.com/khawkins98/NewSheep/issues/1648)).

**A go/no-go needs n=2, interleaved, on one binary** (C,T,C,T), with a pre-registered rule for
when the control is VOID.

**Score mechanism wins against the outcome ladder** in HANDOFF RIGHT NOW. A new nested DSI or a
cleared FATAL is not progress until a rung on the ladder moves.

**Write void rules for the failure class, and key windows to guest events.** A pre-registered
control-reproduction rule should name the class ("band DSIs resume at pc+4 and a PTE word breaks
the ring"), not an exact node, address or second. Host load moves both. On 2026-09-17 a quiet-host
[#1621](https://github.com/khawkins98/NewSheep/issues/1621) mini-M3 control reproduced the class but voided on a node-exact rule, and [#1621](https://github.com/khawkins98/NewSheep/issues/1621) T13 lost its
verdict to a wall-clock window.

**Prove a checker on a known-good case, in the guest's address space.** A ring walk by physical
offset reported a translated ring as BROKEN; walked through the NK page list it was closed
([#1621](https://github.com/khawkins98/NewSheep/issues/1621) mini-M3 rerun).

**Profile before optimising a suspected hot path.** [#1634](https://github.com/khawkins98/NewSheep/issues/1634) assumed ATA PIO was the cost; `sample`
showed an uncached `getenv` taking ~66% of the CPU thread and `AtaRead` under 0.1%.

### Accepting performance work

**Measure work, not host time** (maintainer decision, 2026-11-12,
[posted on #2927](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6825722870)).
Judge a performance or efficiency claim by how much code runs and how complex it is:

- **Guest work to a marker:** `[READY-WORK]` blocks by region, compiled blocks, bridged or
  delegated instructions by class, exits from generated code to C, exceptions and interrupts
  delivered. `[READY-WORK]` blocks are C dispatches: chained blocks and, since
  [#2966](https://github.com/khawkins98/NewSheep/pull/2966) (default on), ROM-target `blr`/`bctr`
  jumps are not in them; those jumps are `[JIT-ILOOKUP] hits=`. Since [#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 3b (default
  on), arena-to-arena taken `bclr` jumps are not in them either (nor in `jARN`); those are
  `[JIT-ILOOKUP-ARENA] hits=`; since stage 3c, arena-to-arena taken `bcctr` jumps are
  `[JIT-ILOOKUP-ARENA] bcctr_hits=`; since stage 4 (RAM-target jump cache), taken `bclr` jumps into
  IR=1 RAM under Coherent Memory are `[JIT-ILOOKUP-RAM] hits=` (in neither `[JIT-ILOOKUP] hits=`
  nor its `miss_range=`, nor the C-dispatch-only `[XLATE] REPORT jit{fetch_admit_*}` counters);
  since stage 2 of that cache ([#3218](https://github.com/khawkins98/NewSheep/issues/3218)), taken `bclr` jumps into IR=0 RAM (NanoKernel code) are
  `[JIT-ILOOKUP-RAM] hits_ir0=` and are not in `jRAM` either (that NanoKernel code is a RAM PC;
  `jNK` counts ROM blocks). Compare blocks only between runs with
  the same `NS_JIT_JUMP_CACHE`, `NS_JIT_JUMP_CACHE_ARENA`, `NS_JIT_JUMP_CACHE_ARENA_BCCTR`,
  `NS_JIT_JUMP_CACHE_RAM` and `NS_JIT_JUMP_CACHE_RAM_IR0` settings, or add all five hit counts.
- **Name the dispatcher state.** Before quoting a timing, CPU or instruction count, run
  `SheepShaver/tools/ss-fastpath.py boot.log` and report its state with the number. `OFF` means an
  armed diagnostic held the dispatch observer mask, the jump cache never hit, and the run was slower
  than the product ([#3110](https://github.com/khawkins98/NewSheep/issues/3110): two days of install
  profiling measured that state). Compare only runs in the same state.
  [How to read it](../../SheepShaver/docs/DIAGNOSTICS.md#jit-fast-path-is-this-run-slowed-by-a-diagnostic).
- **Host work to the same marker:** instructions retired by the emulator process (macOS reports
  them through `proc_pid_rusage` `ri_instructions`; `/usr/bin/time -l` prints "instructions
  retired"). This is the measure for a change that saves host work without changing guest
  counters, such as hoisting disabled observer checks out of the dispatcher.
- **Code complexity:** static instructions, branches and calls on the hot path per dispatch or
  operation, net lines, and the special cases, mirrors and gates added or removed.

Pre-register the expected movement in these counts and where it should fall. CPU-seconds and wall
time are indicative only: record them with load5, never accept or reject a change on them alone,
and never wait for a quiet host to obtain them. Guest work is not perfectly invariant either:
guest time follows the wall clock, so a starved guest takes more timer interrupts for the same
boot. Report interrupt counts beside block counts, and treat a count difference as real only
where the mechanism predicts it. Treat system-call, trap and `rfi` counts at READY with caution:
they appear to rise with emulator speed, perhaps because the guest polls during wall-timed waits
such as the settle wait before READY (SUSPECTED: across 34 boots, controlling for boot mode, `sc`
tracks the block rate near READY, t=3.9; the raw matched-progress correlation, r=0.83, n=19, mixes
boot modes and does not hold within the low and middle modes, r=-0.27, n=12, or the low mode
alone, r=-0.10, n=11; polling mechanism SUSPECTED;
[#2927 analysis](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6845492433)).
So use them as context, not as acceptance counts; blocks by region and host instructions retired
remain the acceptance counts. Why: on 2026-11-12 two builds of main without the change under
test read 26.7 CPU-s to READY at load5 about 5 and 54.8 at about 13.6, while a pre-registered
block-count prediction (-9M to -14M, measured -12.4M, n=1 pair) held under the same load. This replaces the earlier wording that CPU and elapsed
time assess net cost, and the quiet-host admission for performance claims under
[Boots](#boots).

**Reporting rule for every boot quoted in a PR.**
- Give two verdicts and the DSErr line: the top-level verdict, the shutdown verdict, and the
  `DSErr` line (a code, not a verdict). The installed-target check could print PASS when the
  guest's Shut Down failed, until [#2962](https://github.com/khawkins98/NewSheep/pull/2962)
  ([#2957](https://github.com/khawkins98/NewSheep/issues/2957), the verdict scoring gap); its
  verdict line now carries `shutdown=... dserr=...` (before `adb_tail=`) whenever the boot was
  judged, so quote that whole line.
- Compare counts within one boot mode. On the installed-target recipe the `j2i` count at READY
  has fallen into three groups: about 8,675, about 8,750 and about 8,800. These are observed
  groupings; their cause is not established (the middle one is SUSPECTED on [#2927](https://github.com/khawkins98/NewSheep/issues/2927)). Compare
  against sibling runs in the same group, not across groups and not against one paired boot.
  Boots with and without the [#2966](https://github.com/khawkins98/NewSheep/issues/2966) jump cache fell in the same group ([#2966](https://github.com/khawkins98/NewSheep/issues/2966) round 4: six boots,
  `j2i` 8674-8679), so the grouping still applies with it on.

**Lead with work eliminated, reuse and capacity recovered.** A repeated, substantial capacity
benefit can justify a bounded default-on change without a minimum seconds or percentage threshold.
Millions of operations are not automatically expensive: name the operation, its observation window
and denominator, the added maintenance work, and the evidence that it is on the workload's
execution path.

Pre-register the primary claim: fewer dynamic calls/scans/compilations, fewer emitted host
instructions, recovered metadata capacity, or reduced stalls. These are different units.
Static call sites are not dynamic calls; emitted instructions are not retired instructions;
metadata-slot reuse is not compilation or dispatch avoided; peak occupancy reduction is not
allocated-memory reduction. Do not sum unlike counters or infer CPU shares from event counts.

Acceptance requires the applicable fresh branch-tip gates and unchanged functional endpoints,
positive in-window instrumentation witnesses and closed/conserved counters where applicable,
matched controls for the claimed mechanism, and negative cases for the optimization's bounds.
Retain added lookup, guard, patch, unlink and reclamation costs, including opposing results.
Use the existing interleaved n=2 rule for go/no-go comparisons. A timing-qualified speed claim (a
headline seconds figure) still requires its original admission and interference rules, but since
2026-11-12 acceptance does not rest on one (above); functional or diagnostic runs
can establish their own bounded outcomes without establishing a speed factor. Do not wait for
low host load merely to obtain functional acceptance, or weaken an existing runner's ownership
requirements. A valid diagnostic counter window can survive a later shutdown failure, but that
failure still prevents claiming lifecycle acceptance for that run.

**Default state of a new JIT feature** (maintainer decision, 2026-11-13). Propose it default ON,
with one switch that turns it off, when its evidence is complete:
1. its invariants are covered by offline fixtures, and mutants of those fixtures are killed;
2. its counts moved as pre-registered;
3. boots with it ON are clean on all three verdict items: top-level verdict, shutdown verdict and
   DSErr line;
4. one application-lifecycle run with it ON is clean.

Otherwise propose it default OFF and name the missing item in the PR. Either way the maintainer
signs off each JIT or CPU-core merge. The general rules below still apply.

For default promotion, state the repeated measured benefit, remaining cost uncertainty,
correctness limits and rollback. A benefit proven only in a fixture or one medium stays scoped
there. Required lifecycle failures remain failures; a large operation count cannot waive them.
Report whether the change is enabled on an isolated candidate, a PR branch, or merged main.
Design precedents and credit are in [BENCHMARKS](../BENCHMARKS.md#design-precedents-and-credit).

**Quote command output; do not recall it.** Paste the log line, count or `git` output a claim rests
on. A remembered number is a guess.

<!-- CLAIM-REF: 1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS status=WITHDRAWN -->
**If you can name the artefact, open it — before writing a property of it.** The expensive form of
the rule above is not a mis-remembered number; it is a claim about a file the same sentence is
citing. This happened **three times on 2026-09-18**, and every time the refuting bytes were already
in the directory being cited: *"a SIGSEGV exit writes no RAM dump"* (three 256 MiB dumps were on
disk, one per cited run); *"`paramBlock` is above `RAMSize`"* (it is inside RAM — the culprit was
`iconBufferPtr` — and this one reached a new issue and an `addresses.tsv` row before it was caught);
and *"1,826 call sites"* as the size of a class whose actionable subclass is ≥47 logical sites in 14 files.
⚠ **That replacement figure was itself wrong twice more** — "11 sites in 5 files", then "~10 logical
sites in 4 files", both **withdrawn**. The count was never the defect; the **unstated domain** was.
`grep -r` does not follow symlinks, `SheepShaver/src/{adb,audio,cdrom,disk,extfs,scsi,sony,timer}.cpp`
and `SDL/`, `Unix/`, `MacOSX/` all *are* symlinks into `shared/`, and every sweep silently scored
zero on 1,248 matching lines in 20 files. **State the domain of every grep — which paths, and
whether symlinks were followed — or the number means nothing** ([#1695 comment](https://github.com/khawkins98/NewSheep/issues/1695#issuecomment-5744405536)). Where the claim
rests on a decode, **prefer a decode that refutes itself**: the right `FSMGetIconRec` alignment was
confirmed because only it gave `message=1` **and** `requestSize==256` **and** `iconType==1` at once,
while the wrong offset produced obvious garbage. Instances and limits:
[`FALSIFICATION-LEDGER.md`](FALSIFICATION-LEDGER.md) `1691-ASSERTED-WITHOUT-OPENING-THE-ARTEFACT`.

## Boots

**Choose admission by the claim, not by the word "exclusive".** Functional
correctness (window creation, Finder pixels, input, clean shutdown) is not a
performance benchmark. Keep the mkdir boot lock, slot `--exclusive`, exact live
lease identity, private media and canonical load recording below. Do **not** add
the lifecycle runner's optional `--host-exclusive` benchmark CPU ceiling merely
to serialize a functional boot. Use `run_newworld.py --slot-exclusive` for that
purpose. It supplies ownership, not timing qualification; reported durations
are diagnostic only. Performance comparisons still require their registered
whole-host timing admission and interference checks. Ordinary desktop activity
or a high load average is not grounds to delay, refuse or void a functional run.
Never weaken pixel, clock, shutdown or identity checks to get a pass.
The distinct lease mechanisms and CPU units are owned by README-slots below.

- **Admission is by claim class** (2026-09-29; maintainer-approved up to 3 outcome-only boots on
  2026-09-25). **Outcome-only** boots (`clean=0`: did it reach Finder, pass, crash) run under
  `SheepShaver/tools/ns-boot-lock.sh shared --purpose "..." -- <launch>`, up to **3 at once**, each
  through `sheep boot` / `ss-slot-boot.sh` **without** `--exclusive` (own slot, private media).
  **Timing, measurement (`clean=1`) and convergence** runs use `ns-boot-lock.sh exclusive`, which
  waits for the machine-wide benchmark lease and drains every shared boot first. Measured: three
  concurrent `heavy-finder` boots all `BOOT-VERDICT: PASS`, READY 16.5–17.0 s against 16.1 s solo
  (one binary, load5 ≤ 2.0; `/Users/Shared/macemu/dumps/par-boots-20260929-r2/`). One run each,
  not a rate; concurrent boots are never timing-comparable.
  **Count-based comparison boots** (work executed to a marker: `[READY-WORK]` block counts,
  bridged instruction classes, host instructions retired; see
  [Accepting performance work](#accepting-performance-work)) use the **shared** token, because
  those counts are not load-sensitive the way seconds are. `ns-boot-lock.sh exclusive
  --measurement` is only for claims scored in wall-clock or CPU seconds. On 2026-11-12 several
  agents queued exclusive requests for count-only runs, and the queue starved for about an hour
  ([#2927](https://github.com/khawkins98/NewSheep/issues/2927)).
- **CONVERGENCE RUN — a sanctioned exception to the 6-minute cap** (maintainer-authorised
  2026-09-18). Permitted only when the pre-registration **names the window-dependent rung it
  converts**. Bounded by a **900 s worst-case `--timeout`**. ⚠ `quiet_ms > 30 s` was the original
  stopping criterion and is **VOID**: every run shows a global `$FE06` silence longer than 30 s
  followed by resumed work (40.4 s, **80.2 s**, 40.3 s), each resuming with the run's first
  `VMMarkCleanUnused` call, so a 30 s rule reports false convergence. ⛔ **`--stop-on-fe06-silence` DOES NOT EXIST** (corrected 2026-09-18). It appears nowhere in the
  tree except this sentence and one restatement in HANDOFF; `ss-visual-capture.py --help` has no
  such flag, and nothing consumes `since_last_fe06_ms` as a stop condition. **This was a recipe
  written and never run** — exactly what the rule above forbids — and an agent that followed it
  had to invent a stopping rule or abandon it. Until it is built, a convergence run uses a bare
  `--timeout` and the silence rungs are read **after the fact** from the log: the emulator reports
  silence only at `{5,10,20,40,80,160}` s, so **160 s is the effective and largest rung** (an
  earlier `>120 s` in HANDOFF was unimplementable). **No stop firing is UNMEASURED, not
  converged.**
- **FUNCTIONAL APPLICATION LIFECYCLE — a narrow exception to the 6-minute cap.** A registered
  correctness run may use a hard **3,600 s maximum slot timeout** only when a prior retained run
  on the named ROM x guest VM state x medium shows that the required application milestone occurs
  after 360 s. The pre-registration must name that prior witness, the application and exact
  lifecycle milestones, the arm and binary identity, its timeout, terminal stop conditions, and
  the evidence retained at each milestone. Stop at the first terminal verdict; unused time is
  not a reason to keep the guest running. Keep the normal boot admission, private media, exact
  live lease, guest error and screen checks, and load recording. The longer allowance is for
  functional outcomes only: elapsed times from it are diagnostic, not a performance comparison.
  A long timeout by itself does not establish an application launch, process exit, Finder
  stability or clean shutdown. W16 and W19 on ROM 9.0.1/NK v02.27 x guest-authored VM on x
  private canonical Photoshop 9.2.2 clones first reached Photoshop UI after 587 s and 698 s,
  respectively ([#2043 W16](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5919999641),
  [#2043 W19](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5921159809));
  those observations justify a longer *functional* arm, not a general longer boot cap.
- **POST-READY IN-BAND DIAGNOSTIC — a bounded exception to the 6-minute cap.** A new
  pre-registration may permit **one read-only guest query, at most 600 s total**, when a retained
  run on the same named ROM x guest VM state x medium reached authenticated READY but the query
  was not serviced within 360 s. Name that earlier run and its exact READY/request evidence,
  the new binary and query, the single submission point, hard deadline, fault/reply stop
  conditions, and retained lease, screen, guest-error and load evidence. Use normal boot
  admission and private media. Stop at the first terminal verdict; a missing reply is
  INCONCLUSIVE, never an empty answer or proof of guest failure. This exception is for
  functional diagnostic reachability, not boot timing or a general longer observation window.
  W28 on the Photoshop VM-on arm reached READY at 265.6 s, submitted one census request, and
  received no service within its 360 s cap; W26's current-only reply arrived about 124 s after
  READY on a different run ([#2043 W28](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5925403015),
  [#2043 W26](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5924180661)).
  These facts justify **one newly registered** longer provider trial, not a retroactive W28 result.
- **Historical expired `#2043` exceptions (2026-09, closed 2026-10-01):** two one-run passive CDEF16
  exceptions on ROM 9.0.1/`v02.27` × VM on (`1,500 s` producer allowance and `1,300 s`
  resource-decision allowance) expired and are not renewable
  ([#2043](https://github.com/khawkins98/NewSheep/issues/2043) closed 2026-10-01, fixed by `#2250`;
  witness records in
  [`I2043-CDEF16-PRODUCER-WITNESS.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2043-CDEF16-PRODUCER-WITNESS.md) and
  [`I2043-CDEF16-RM-DECISION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2043-CDEF16-RM-DECISION.md)).
- Other boots run **at most 6 minutes**, except the registered cases above. Make the arm reach
  its event sooner (a leaner env) when possible.
- **Hold a boot admission for every boot, without exception:** `ns-boot-lock.sh shared` or
  `exclusive`. `exclusive` is `/tmp/ns-boot-lock` itself (atomic `mkdir`, then an owner file, removed
  on exit), so a hand-rolled `mkdir /tmp/ns-boot-lock` still counts as exclusive, but it does **not**
  wait for shared boots to drain. Use the tool. The owner file is **`key=value` with
  `pid=`, `started=` and `purpose=` mandatory**, and a lock is reclaimable **only** when its
  `pid=` no longer answers `kill -0` (or it never had one, and the directory is >16 min old).
  ⛔ A live lock is never stolen, however long it has been held. Schema, the 60 s grace step, and
  what a reclaimer must record:
  [README-slots](../../SheepShaver/tools/README-slots.md#the-tmpns-boot-lock-owner-file-and-when-a-lock-is-dead-1608-follow-up).
  The lock serialises boots, not compiles. A run with a pre-registered **`clean=1` cell** also writes
  `measurement=1`, which makes `tools/gates.sh`, `make build-ss`, `make test-jit`, any `make`
  in `src/Unix` and `autogen.sh` wait ([#2070](https://github.com/khawkins98/NewSheep/issues/2070); the full list, and what is not held, is in
  [README-slots](../../SheepShaver/tools/README-slots.md#measurement-leases-hold-builds-and-gates-1938-host-hygiene)).
  A pre-registered outcome-only `clean=0` run records foreign builds and their load but does
  not hold builds. It cannot be used for a timing band or a claim based on wall-clock progress.
  A matrix containing **any** `clean=1` cell holds the build lease for the whole matrix,
  including gaps, so a build cannot enter a later clean cell.
- **`--exclusive` applies only when you launch through `ss-slot-boot.sh`, and only for an exclusive-class
  run:** it drains every emulator on the host, so a shared boot must not pass it. Pass it as well as
  the lock ([README-slots](../../SheepShaver/tools/README-slots.md#one-arm-at-a-time---exclusive)); the
  wrapper does not read the mkdir lock, so neither replaces the other.
  ⚠ **A direct-runner boot cannot pass it, and `make e2e` is one.** `make e2e` runs
  `SheepShaver/e2e/run_smoke.py`, which launches `src/Unix/SheepShaver` itself
  (`sse2e/scenario.py:35`, `Runner(argv=[emulator, "--config", prefs])`) and never invokes the
  wrapper, where `--exclusive` lives. An earlier version of this rule required both for `make e2e`;
  that half was unsatisfiable. The direct-runner `make` targets (`e2e`, `e2e-workload`,
  `e2e-pram-roundtrip`, the fidelity and uidump journeys) now take a **shared** admission
  themselves and claim a per-run VNC port (`sse2e/ports.py`). `e2e-bench` is a timing claim and
  takes **exclusive**. A caller that already holds the exclusive lock passes straight through.
  Outcome-only targets that boot through the slot wrapper without `--exclusive`
  (`e2e-newworld-restart`, `e2e-hle-disk`, `-disk-repair`, `-writable-volumes` with no args,
  `e2e-ati-video`, `e2e-uidump-live-items`, `e2e-golden-path`, `e2e-software-stage` and the
  `e2e-siliconsheep-*` journeys) also take a shared admission ([#2299](https://github.com/khawkins98/NewSheep/issues/2299)). Before that an exclusive
  timing cell could neither see nor drain them. Targets that already own a slot `--exclusive` or
  `HostExclusiveLease` (Photoshop, AppleWorks and workload smokes, the native install, webview
  variations, every A/A and A/B campaign) are deliberately left unwrapped: that lease already
  waits for an exclusive run, and a shared token held around it could deadlock against the
  exclusive drain. `e2e-newworld` (with no `E2E_NEWWORLD_ARGS`) and `e2e-newworld-persistence`
  are admitted too: their release baseline accepts the `NS_BOOT_ADMITTED` marker that
  `ns-boot-lock.sh` exports, records it under `admission`, and keeps it out of the compared
  launch identity ([#2299](https://github.com/khawkins98/NewSheep/issues/2299)). `E2E_NEWWORLD_ARGS` timing modes stay unwrapped (they take the
  host-exclusive lease). The runner's own `preflight()` is not a substitute: it refuses only when the boot
  image *it was handed* is already open, and it deliberately kills nothing.
- The mkdir lock has **no queue**. An agent that releases it and then re-acquires it can be
  overtaken by another waiter, so re-check the owner file before assuming your turn.
- **Record load for every measured boot; gate admission only when the claim needs it.**
  Use [`ns-loadgate.sh`](../../SheepShaver/tools/ns-loadgate.sh), not a private substitute.
  - **Functional correctness:** take `sample --phase pre --log <file>`, run
    `monitor --log <file>` during the guest, and retain `report --phase during --log <file>`.
    These existing commands record load without waiting for a threshold. Do **not** run
    `wait`, impose `load5 <= 4`, or require a `QUIET` report merely to test window creation,
    Finder pixels, input, or authentic shutdown. Mark the run **functional / load-recorded /
    timing-unqualified**. `INVADED` is diagnostic context, not a failed functional check.
    No `NS_LOADGATE_ACCEPT_HIGH` override is needed for this recording-only path.
  - **Explicitly load-sensitive timing/convergence claims** (a timing band, a seconds A/B):
    retain the registered quiet-host admission and interference rules. `wait` refuses
    (exit 3) unless `load5 <= 4` for three consecutive samples within 300 s. Since 2026-11-12,
    performance and observer-cost acceptance is by work counts and does not wait for a quiet
    host ([Measure work, not host time](#accepting-performance-work)); this rule covered those
    claims before then. A functional
    pass cannot be reused as qualified timing or a matched-regime convergence comparison.
    A stricter functional campaign must name the specific load-sensitive claim in its
    pre-registration; the word "e2e", a timeout, or exclusive ownership alone is not one.
  - Keep ownership locks, private media, exact live lease identity, bounded timeouts,
    pixel/reference thresholds, guest clock and shutdown checks in **both** modes.
    Investigate a timeout with its retained load/guest evidence; do not infer a guest
    regression from elapsed time alone, extend its budget silently, or dismiss a crash
    or failed assertion as "just load". Report the runner's actual outcome unchanged.
    An unreadable load source is missing evidence, not proof of a quiet host.
  - **`NS_LOADGATE_ACCEPT_HIGH=1` is the only sanctioned bypass**, for throughput work that does not
    depend on the regime. It prints `verdict=ACCEPTED-HIGH`; a claim resting on such a run must say
    so, and must not be compared with gated runs.
  - The gate **never kills a boot**. For load-sensitive claims, an `INVADED` during-run report
    is input to the pre-registered void rule, not a guest verdict. Functional tests do not
    automatically inherit that void rule.
  - Quote the whole verdict line, **denominator included**, not the word `PASS`.
  - ⚠ **Use the gate; do not quote its rationale.** The former "WHY load5 AND WHY 4" table used
    **`sel 9 VMMarkCleanUnused`**, a retracted progress rung, and included ungated K2 ([#1709](https://github.com/khawkins98/NewSheep/issues/1709)).
    [#1829](https://github.com/khawkins98/NewSheep/issues/1829) removes that retracted rationale and makes no threshold recalibration claim.  The
    executable `wait` contract is unchanged; this policy changes **when to use it**, not
    its threshold. Preserve historical refusals and voids under their original protocols;
    this change does not retroactively qualify old runs.

## Claiming

**One PR = one measured claim.** A newly exposed wall gets its own issue, not a wider PR.

**Consolidate before a PR.** A stack of diagnostic branches is evidence, not a reviewable claim.
Move gates default-off onto one clean branch from `main`, put instruments in separate PRs, and run
the gates there ([#1639](https://github.com/khawkins98/NewSheep/issues/1639): a ~66-commit stack carried branch-local HANDOFF edits and never ran plain
`make test-jit`).

**A delegated task is done when its outputs are visible.** Before relaying an agent's result, check
that the issue comment, PR body and evidence README it owed exist, and post what is missing
yourself. On 2026-09-17 agents repeatedly skipped these.

**A success rate needs a written denominator, and it is quoted whole.** For the VM-on recipe arm the
denominator is defined in
[FINDER-VM-ON-RECIPE §6.1](../newworld-boot/FINDER-VM-ON-RECIPE.md#61-definition-a-gate-passing-attempt-and-its-outcomes)
and scored by `SheepShaver/tools/ss-vmon-census.py`. Quote its whole `RATE` line (denominator,
outcome split, load strata, binary count, `recipe_env_fp`), never a ratio counted by hand from a list
of runs. Admission is decided from pre-launch records only; dropping runs after reading their
outcomes is how the withdrawn "4 of 8" was built. An empty denominator is `REFUSED`, not 0. Rules:
[§6.4](../newworld-boot/FINDER-VM-ON-RECIPE.md#64-how-to-quote-a-rate).

**Tag every claim VERIFIED or SUSPECTED**, and say what did *not* happen — the negative
controls, the absent markers, the arms you did not run. A claim with no stated negative is
a claim nobody can falsify.

## Working with agents

Use this setup when a lead session runs sub-agents. Every rule above still applies to every agent.
It keeps the useful parts of the retired multi-agent playbooks (archived in
[`archive/2026-09-freeze/docs/`](https://github.com/khawkins98/NewSheep/tree/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/docs)) without their apparatus. The
examples are from the 2026-11-12 Epicycle review ([history](../planning/EPICYCLE-DECISION.md)).

**When to use sub-agents.** Use them for a non-trivial task with independent questions that can
run in parallel (what the archive knows, what the oracle shows, what a design would cost), or for
several bounded changes that touch different files. Do not use them for one lookup, a fix you can
state and verify yourself, or a short doc edit: a brief and a report cost more than the work. A
stuck problem gets an investigation wave before any implementer starts.

**Roles.** One agent, one role, one deliverable; an agent that needs another role's work asks the
lead. The table names capability tiers rather than models, because model names change; as of
2026-11, top tier was Fable, strong was Opus and fast was Sonnet.

| Role | Owns | Does not | Tier |
|---|---|---|---|
| Lead | Direction, scope, briefs, integration, tracker, reports to the maintainer | Long investigations or large edits | Top |
| Archivist | What the archive, branches, issues and dumps already know, with citations | New experiments | Strong |
| Analyst | One failure or question, from evidence to ranked hypotheses and the next measurement | Fixes | Strong |
| Oracle / test engineer | QEMU references, landmark ladders, divergence verdicts, trial runs and their packets | Production code | Strong |
| Architect scout | One design option: seam, size, risks, staged plan | Implementation | Strong |
| Implementer | One bounded change in its own worktree, with its test | Widening scope; live trials beyond its brief | Strong for CPU/MMU/glue; fast for mechanical or tooling work |
| Reviewer / red team | An independent read of a finding, a direction or a diff | Rubber-stamping; it gets the evidence or the diff, not the lead's conclusion | Top |
| Writer | Tracker updates, handoff text, codex and ledger write-backs from verified findings | Deciding what is true | Fast |

**Team makeups.** Keep about three working agents at once plus the lead; read-only reviewers can
be added. More than that and gates, the host lock and the lead's attention become the queue.

| Situation | Team | Why |
|---|---|---|
| Stuck problem, investigate before building | Archivist first; then an analyst, an oracle engineer and an architect scout in parallel; then one reviewer on the shape decision | The archivist's brief stops the others re-deriving known facts; the three questions do not depend on each other. On 2026-11-12 this wave decoded the mechanism of v2's stall (cause SUSPECTED), built the 9.2.2 QEMU ladder and named the measurement that closed Epicycle, with no implementer started |
| Small implementation stream | One to three implementers, one worktree and one PR each; one red-team reviewer per PR who did not write it; a writer at the end | Each claim lands separately and is checked by someone without the author's assumptions |
| Harvest or cleanup sweep | One analyst to inventory (read-only); then implementers for the items worth a PR; one reviewer | The inventory decides what is worth doing; most of a large branch usually is not (four fixes from about 80k lines on 2026-11-12) |

**Operating rules.**

1. **The lead decides direction; reviews advise.** A review that would change the product's shape
   (which machine we emulate, which ROM, interpreter or JIT, own firmware or HLE) goes to the
   maintainer with the lead's recommendation before anyone acts on it. Epicycle v2 took three such
   turns in two days without that step and ended as a different product.
2. **Investigate before implementing.** No implementer starts until the lead can state the change,
   its acceptance check and what it must not touch in one short brief.
3. **Measure progress by outcome.** Progress is the furthest authentic boot landmark (or other
   functional outcome) on a named arm. Passing fixtures, counts of permitted PCs and gate receipts
   are not progress on their own.
4. **Every brief states** the goal; what is already known or ruled out; where to read; the arm;
   hard limits (what may be launched, edited, killed, pushed); the deliverable; and a word limit on
   the returned summary. Name the arm by its exact profile: on 2026-11-12 two agents booted the
   9.2.1-era `heavy-finder` profile instead of `newworld-native-product-v0228`, and both runs
   were VOID. A performance brief states its pre-registered counts
   ([Measure work, not host time](#accepting-performance-work)).
5. **Reports label each claim** VERIFIED (measured or decoded by the agent), SUSPECTED, or
   REPORTED (read in a document, not re-derived), and say what could not be determined. REPORTED
   is for agent-to-lead reports only: before a claim goes into a PR or doc it becomes SUSPECTED, or
   is re-derived to VERIFIED, per the binding rule above. Before
   relaying a report, the lead spot-checks one load-bearing claim, then follows "A delegated task
   is done when its outputs are visible" above.
6. **One writer per worktree.** Implementers get a fresh worktree from the agreed base; a worktree
   pinned by a gate receipt is not edited or built in. Worktree rules: [Measuring](#measuring)
   and [AGENT-CONTEXT](AGENT-CONTEXT.md); the host gate lock: [Gates](#gates).
7. **Red-team before merge.** A reviewer that did not write the code reviews the diff, not the
   author's summary, then re-reviews the fix commit. Separate **blocking defects** (correctness,
   missing required invariants or tests, false or overbroad claims) from **non-blocking polish**
   (wording, formatting, small cleanups); bundle cosmetic nits before the single branch-tip gate
   or defer them to a follow-up. Never demand heavy re-gates (`task`, `task-observer`,
   `product-smoke`) for PR-body edits, doc-only edits (`tools/gates.sh docs` suffices for
   doc-only branches; on code branches run the five doc scripts or `GATES_DOCS_ALLOW_CODE=1`),
   mechanical conflict merges, or unrelated `main` movement
   ([re-verifying rules](../../CONTRIBUTING.md#re-verifying-when-main-moves)). On 2026-11-12 this
   found a test that would have failed Linux CI and a headline claim that was false for the
   shipped build ([#2931](https://github.com/khawkins98/NewSheep/issues/2931)). The fixer may in turn correct the reviewer: one review premise in [#2929](https://github.com/khawkins98/NewSheep/issues/2929)
   did not hold on reading.
8. **Correct where the claim was made.** A withdrawn or narrowed claim is corrected in the same
   place it was posted (issue comment, PR body, doc), and in tagged restatements
   ([CONTRIBUTING](../../CONTRIBUTING.md#required-pr-protocol)). The first [#2927](https://github.com/khawkins98/NewSheep/issues/2927) oracle verdict was
   corrected by a comment directly under it.
9. **Evidence never lives only in `/tmp`.** Packets go in a new dated directory under the evidence
   root ([evidence routing](AGENT-CONTEXT.md#evidence-routing)) and are never modified; reports a
   tracker depends on are moved into tracked docs (as in
   [`archive/2026-11/epicycle/`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/README.md)).
10. **Status docs stay short.** One status page per stream, current state at the top, history
    below or in the archive ([documentation discipline](../../CONTRIBUTING.md#documentation-discipline)).

### Gate, rebase, and merge discipline for swarms and orchestrators

Standing rules when an orchestrator or lead drives multiple concurrent PRs:

- **(a) Gate once *after* red-team review.** Iterate on fast focused checks (`unittest`,
  `make -C SheepShaver build-ss`, `pnpm test`, doc checks) while building and addressing review
  feedback. Run the narrowest branch-tip `tools/gates.sh` tier once after fixes are bundled.
- **(b) Match `/tmp/ns-gates-lock` capacity.** Keep `<= 3` active writers per swarm (`Team
  makeups` above), run at most **2** concurrent shared-lock `tools/gates.sh` invocations across a
  swarm (matching default `NS_GATES_SHARED_MAX=2` for `tools`, `e2e-offline`, `observer*`, `inner`,
  `task`, `task-observer`), and **never** launch parallel `product-smoke` (or `golden`/`nvram`/
  `full`) waves — exclusive tiers serialize on the lock.
- **(c) Ban swarm-wide rebase storms.** When an unrelated PR lands on `main`, keep already-gated,
  reviewed, `MERGEABLE` branches at their verified tip instead of rebasing and re-gating the
  swarm ([re-verifying rules](../../CONTRIBUTING.md#re-verifying-when-main-moves)).
- **(d) Use signed-off merge trains for multi-PR waves.** Once `>= 2` PRs in a disjoint or cleanly
  stacked wave are independently red-teamed and CI-green (`tools/pr_checks_green.py`), land them
  via a maintainer-signed-off [merge train](../../CONTRIBUTING.md#merge-train-for-a-signed-off-batch).

Copy-pasteable prompt block (drop verbatim into multi-agent / swarm orchestrator briefs):

```markdown
### Gate, Rebase & Merge Discipline (Binding for This Swarm)

1. **Pick the narrowest eligible gate tier.** Select from `CONTRIBUTING.md#build-and-gate-selection` (`docs` -> `tools` -> `e2e-offline` -> `product-smoke` -> `task` / `task-observer`; `full` / `golden` / `nvram` only when required; plain `make test-jit` when JIT, CPU, MMU, ROM, or general emulator code changes). Never run `task`, `task-observer`, or `product-smoke` when `docs`, `tools`, or `e2e-offline` covers the changed paths; never set `NS_GATES_SKIP_HOST_LOCK=1`.
2. **Iterate fast; gate once *after* red-team review.** During development and review fixes, run focused checks (`unittest`, `make -C SheepShaver build-ss`, `pnpm test`, `python3 tools/check_doc_links.py`) instead of repeating heavy `tools/gates.sh` tiers. Red-team the diff first, separate blocking defects from non-blocking polish, bundle cosmetic nits before the single branch-tip gate (or defer to a follow-up), and run the branch-tip gate once after code fixes land.
3. **Match `/tmp/ns-gates-lock` capacity.** Keep `<= 3` active writer worktrees per swarm. Never exceed **2** concurrent shared-lock `tools/gates.sh` runs (`tools`, `e2e-offline`, `observer*`, `inner`, `task`, `task-observer`; default `NS_GATES_SHARED_MAX=2`) across the swarm, and **never** launch parallel `product-smoke` (or `golden`/`nvram`/`full`) waves — exclusive tiers serialize on `/tmp/ns-gates-lock`.
4. **Never re-gate on PR-body edits, doc edits, or unrelated `main` movement.** PR-body edits do not change `HEAD`; `.md` edits are verified with `tools/gates.sh docs` (~2s, no lock) on doc-only branches or the five doc scripts on code branches (if a `.md` commit advances `HEAD`, keep the prior code-gate `<old-SHA>` receipt alongside the new-SHA doc `PASS`). Keep an already-gated, reviewed, `MERGEABLE` tip as-is when unrelated PRs land on `main` (`CONTRIBUTING.md#re-verifying-when-main-moves`).
5. **Resolve only bounded mechanical conflicts with `git merge origin/main`.** Never rebase or force-push a reviewed branch. Only if a conflict hits dual `SheepShaver/docs/diagnostics/instruments.yaml` entries, regenerated `SheepShaver/docs/DIAGNOSTIC-INDEX.md`, independent `Makefile` list/target additions, independent doc/table rows, or independent adjacent-line additions in non-CPU/non-JIT test scripts: merge `origin/main`, keep both additions (or regenerate `DIAGNOSTIC-INDEX.md` with `python3 tools/env_inventory.py emit > SheepShaver/docs/DIAGNOSTIC-INDEX.md`), verify zero conflict markers (`tools/gates.sh docs` on doc-only PRs, or `python3 tools/check_no_conflict_markers.py` on code PRs), and run cheap targeted sanity (`make -C SheepShaver build-ss` if C++ touched + focused tests for conflicted files) without re-running `task`/`task-observer`/`product-smoke`. **Hard stop:** any conflict in `kpx_cpu/`, `machine/`, `emul_op.cpp`, ROM/MMU logic, or any non-additive edit requires a full branch-tip gate at the new SHA.
6. **Preserve exact-SHA receipt honesty.** Record the exact gated base commit and tip SHA in `## Branch-tip gates`. After a mechanical conflict merge, keep the pre-conflict receipt SHA and append a `Post-conflict reconciliation` line naming the new SHA, conflicted path(s), focused sanity `PASS` lines, and explicitly marking the heavy gate `UNMEASURED at <new-SHA> (carried from reviewed tip <old-SHA>; mechanical conflict only)`. Never claim an unrun or skipped gate passed.
7. **Land `>= 2`-PR waves via signed-off merge train.** Once each member is independently red-teamed and CI-green (`tools/pr_checks_green.py <PR> --expect-head <SHA>`) at its tip, land via a maintainer-signed-off merge train (`CONTRIBUTING.md#merge-train-for-a-signed-off-batch`): order any already-up-to-date PR first (so `tree-dedupe.yml` skips its redundant `main` CI run), merge members `2..N` back-to-back with mechanical `git merge origin/main` without intermediate `main` CI waits, and certify once on final `main` (running the `newworld-native-product-v0228` integration boot only if the batch touched emulator runtime, ROM/boot, device, or app-launch code).

**BANNED ANTI-PATTERNS:**
- Swarm-wide rebase/re-gate storms whenever an unrelated PR lands on `main`.
- Running `task`, `task-observer`, or `product-smoke` on every intermediate commit, after PR-body/doc edits, or after mechanical conflict merges.
- Launching `> 2` concurrent shared `tools/gates.sh` runs or parallel `product-smoke` waves across worktrees.
- Rebasing/force-pushing reviewed PR branches, hand-merging `SheepShaver/docs/DIAGNOSTIC-INDEX.md`, or claiming a pre-conflict gate SHA certifies a post-merge SHA without marking the new SHA `UNMEASURED`.
- Demanding a fresh heavy gate for red-team polish nits after branch-tip gating instead of bundling polish beforehand or deferring to a follow-up.
```

## Gates

Gate tiers, merge rules and the host gate lock are documented once, in CONTRIBUTING:
[gate selection](../../CONTRIBUTING.md#build-and-gate-selection) and
[host gate lock](../../CONTRIBUTING.md#host-gate-lock). A gate that cannot run is **unmeasured**,
not passing. Commit and branch conventions:
[CONTRIBUTING](../../CONTRIBUTING.md#branches-commits-and-pull-requests).
