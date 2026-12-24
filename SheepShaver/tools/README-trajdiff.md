# `ss-trajdiff` — control-flow FIRST-DIVERGENCE harness (the anti-re-rooting tool)

The missing half of the differential-debugging practice. The state tools
(trace-DB store landmarks / `DECODE_TRACE`) answer **what state differs**;
`ss-trajdiff` answers **where the execution path first goes wrong**.

Design: `docs/archive/2026-07/planning/2026-07-02-trajdiff-design.md` (+ kickoff
`docs/archive/2026-07/planning/2026-07-02-trajectory-first-divergence-kickoff.md`).

## Why it exists

The [#101](https://github.com/khawkins98/NewSheep/issues/101)/[#165](https://github.com/khawkins98/NewSheep/issues/165) effort kept **re-rooting**: find "the root", build for it, measure, discover
it was a symptom of a deeper thing. That happens because our method is **backward + local**
(measure the crash → its immediate cause → build) and our L2/L3 tools are **state-differential**
(blind to control flow — which is exactly why the `r25` root was invisible).

`ss-trajdiff` runs the QEMU oracle and HEAVY against a **shared behavioral-landmark ladder**
(`landmarks/101.yaml`) and finds the **earliest landmark where a working boot RAN but HEAVY
did NOT**. That first divergence IS the root; everything downstream is a symptom; the branches
in the interval `(last_agreed, first_divergence)` are the coupled **trigger-set**.

It stops re-rooting *structurally*: on a FIXED ladder, new evidence can only move the root
**earlier** or **densify** an interval — never crown a downstream symptom. Findings get
**PLACED** (as landmark rows), not promoted.

## Composition

New tool that **composes with the trace-DB** library (`ss-tracedb.py`): store
landmarks are trace-DB queries (`--oracle-tracedb`).

## Cross-rig constraint (governs landmark choice)

QEMU boots 9.2.1 System; HEAVY loads 9.0.1 → **System-RAM PCs are NOT shareable landmarks**
(the manifest lint rejects `0x0/0x1xxxxxxx` PCs). Shareable: **[R]** ROM PCs `0x50xxxxxx`
(rebase to QEMU virt `0xffcXXXXX`), **[A]** arena PCs `0x6806xxxx` (same VA both rigs), **[S]**
store events to architecturally-fixed cells (the *event*, first non-zero write, is the
landmark even if the value differs), **[INV]** HEAVY-only pathology (reached-HEAVY /
never-oracle — not a divergence candidate), **[L]** boot-stage log markers (HEAVY-side),
and **[N]** the loaded NanoKernel physical executable image `0x00fxxxxx` (identity only
when both captures prove that exact relocated realm). `N` is not a general low-address
escape hatch: guest System-RAM remains rejected.

Relocated payload investigations use **[E] semantic events**, keyed by a stable `event_id`.
An E row may not carry a PC: run-local heap addresses are not cross-rig identities. Each side
must emit its own complete arm receipt before any hit. The strict [#1166](https://github.com/khawkins98/NewSheep/issues/1166) receipt is:

```
[SEM-LANDMARK-ARM] event_id=selector12-wrapper-rts-ready identity=ptch420:7c20:d5e69250 base=authenticated postpublish=1 anchor=ptch420-post-selector13 liveness=1 read_fail=0 close_chain=defer0-acquire-defer1-release-resume783a closed=1 overflow=0 pc_convention=r24-pc-plus-2
[SEM-LANDMARK] seq=42 event_id=selector12-wrapper-rts-ready hits=1 first
```

Identity, base, postpublish, anchor, liveness, zero read failures, and the PC convention
authenticate a positive hit.
Such a hit proves its own reachability even if the tail later reports `closed=0` or `overflow=1`.
Only `closed=1 overflow=0` certifies a no-hit measured negative; both fields must be literal `0`
or `1`. Any register/stack read failure, or another missing or malformed guard, makes every event
in that capture **UNMEASURED**; a positive hit cannot waive a poisoned observation channel.

The arm's `anchor=ptch420-post-selector13` says only that the authenticated payload recorder saw
the selector-13 return which starts this trajectory. It does **not** attest ATA command 856: this
recorder has no per-run ATA-transaction receipt. The [#1166](https://github.com/khawkins98/NewSheep/issues/1166) workflow must admit command 856 from
separate run-level evidence before comparing these E rows; never copy that fact into an E receipt.
For the same reason, `closed=1` has a narrow meaning: the recorder observed the ordered terminal
chain `defer-selector0 -> critical-acquire -> defer-selector1 -> critical-release -> resume-783a`.
An unrelated or earlier `+0x783a` hit cannot close the capture.

Receipt fields not named by the schema remain non-crowning detail in the source log. For example,
the [#1166](https://github.com/khawkins98/NewSheep/issues/1166) ladder uses one normalized `interrupt-service` event while a recorder may append
`route=22` or `route=26`. Those route values describe different machine delivery paths; they are
not asserted equal and do not recreate the already-known benign route fork as a new divergence.
Likewise, `selector12-worker-rts-fetch` may be emitted as optional raw detail, but is deliberately
absent from the crownable ladder: Sheep's JIT block-entry lane is known blind to that fallthrough
fetch. `selector12-wrapper-rts-ready` follows `selector12-helper-result`; the subsequent
`continuation-first-outside` event is the control-transfer/retirement proof.
Fold QEMU receipts with `--fold-oracle-landmarks` as for PC landmarks; the resulting JSONL may
contain both PC and semantic records. The initial ladder is
`landmarks/1166-post-selector12-semantic.yaml`.

## Truth-protocol guards (hard, in code — the whole point)

- **DECODE-TRACE V2 positives name hook observations**, never retirement. Only an exact
  `decode-pre-handler` or actual `jit-block-leader` counter at the landmark's observed
  address can yield REACHED, with its unit in the detail. A manifest leader flag or
  alternate requested form cannot substitute for that address witness. Fetch success,
  fetch attempts and block containment remain visible detail but cannot yield REACHED.
  V2 zeros and historical DECODE-TRACE aggregates are UNMEASURED; global anchors and
  NO_CHAIN no longer certify them. Separate IJIT and semantic-event contracts retain
  their existing scope; this change is not a whole-instrument rewrite.
- **UNMEASURED is excluded from first-divergence.** A certified divergence downstream can never
  be crowned "the root" while an upstream row is unmeasured → verdict **UNDETERMINED**, and the
  tool NAMES each missing measurement + the recipe to get it.
- **Store landmarks inherit trace-DB coverage verdicts** (captured / no-store / uncaptured).
- **Oracle side is symmetric**: a PC-only oracle landmark with no `pcs=` plugin capture is
  **UNMEASURED**, not "not reached". A working differ + honest UNMEASURED beats a fake 100%.

## Versioned receipt and exit compatibility ([#1264](https://github.com/khawkins98/NewSheep/issues/1264))

The parser requires one complete V2 BEGIN/END row grid with known units, dimensions,
consistent address identities and no duplicate rows. This is structural completeness
only: shutdown counts are noncoherent and no whole-run coverage is asserted. Sampled
hit lines cannot replace a missing trailer. Legacy logs remain readable, but their
mixed-unit DECODE-TRACE totals cannot certify either execution or absence.

Analysis now exits **2 on UNDETERMINED** in both human and JSON modes; callers must
retain output on that status rather than treating it as a successful comparison.
Lint and capture/recipe modes retain their own contracts. No live caller is made into
a new boot experiment by this change; existing synthetic consumer tests cover the CLI.

`cfm-contract-gate.sh --log FILE` evaluates retained receipts without a guest launch.
Missing, malformed, legacy or fetch-only site evidence reports UNMEASURED/2 explicitly.
A positive site hook plus a prepared-node observation satisfies only that bounded
conjunction, not the complete S40 causal chain. Replay cannot use the old park-based
fallback because it has no validated launch environment. The unchanged non-replay
launcher still omits the required explicit profile; [#1460](https://github.com/khawkins98/NewSheep/issues/1460)
owns that separate repair (`LOG=` remains a valid wrapper receipt). That launch path is
**not validated or advertised as runnable by these offline tests**.

## Usage

```bash
# 1. print the partitioned HEAVY capture commands (DECODE_TRACE + WATCH boots)
python3 ss-trajdiff.py --manifest landmarks/101.yaml --emit-heavy-recipes

# 2. run the boots via the slot protocol, then diff (point --heavy at the RUNDIR boot.log so
#    the sibling `launch` env sidecar resolves — it carries NS_JIT_WATCH_ADDR / NO_CHAIN / build sha)
python3 ss-trajdiff.py --manifest landmarks/101.yaml \
    --oracle-tracedb /tmp/fresh.tracedb.jsonl \
    --heavy <rundir>/arena/boot.log --heavy <rundir>/romA/boot.log \
    --heavy <rundir>/watch0/boot.log --heavy <rundir>/watchB/boot.log --json

python3 ss-trajdiff.py --manifest landmarks/101.yaml --lint   # manifest lint only
```

`--json` is the agent path. HEAVY logs are **repeatable** (each landmark is measured by
whichever boot traced it; partition ≈ 3-4 boots). The oracle side uses the trace-DB for store
landmarks and the QEMU `pcs=` PC-landmark capture (`--oracle /tmp/oracle.traj.jsonl`).

## Oracle PC-landmark capture (QEMU `pcs=` plugin, built 2026-07-02)

The ROM/arena/relocated-NK PC landmarks are measured on the healthy boot by the `pcs=` mode of
`qemu-memwatch-traj-plugin.c` — a per-instruction exec callback armed for a colon-separated
list of guest-virtual PCs (ROM rebased `ss + 0xafc00000` → `0xffcXXXXX`; arena `0x6806xxxx`
and loaded-NK `0x00fxxxxx` are identity only under their authenticated mapping contracts). On execution it emits `[LANDMARK] seq=N pc_qemu=0x... hits=K first|hit`; at install
it announces `[LANDMARK-ARM] idx=I pc_qemu=0x...` so a landmark ARMED but never emitted is an
**ORACLE_NEG** (measured reached-not), not UNMEASURED — the symmetric truth-protocol guard.

```bash
cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup -I/opt/homebrew/include \
   $(pkg-config --cflags glib-2.0) SheepShaver/tools/qemu_oracle/qemu-memwatch-traj-plugin.c \
   -o /tmp/qemu-memwatch-traj-plugin.so

# ONE qemu-rig boot, plugin armed for the manifest ROM+arena landmark virts
# (COLON-separated — QEMU splits args on commas before the plugin sees them):
PCS="pcs=0xffce9d2c:0xffce2544:0xffcdcbb4:0xffc16a70:0xffd81a50:0xffc001f6:0x6806c440:0x6806c4b8:0x6806e2a0:0x68067ed4"
QEMU_EXTRA_ARGS="-plugin /tmp/qemu-memwatch-traj-plugin.so,$PCS -d plugin" \
    SheepShaver/tools/qemu_oracle/qemu-rig.sh --rundir /tmp/qemu-oracle --timeout 75 --ladder 70

python3 ss-trajdiff.py --manifest landmarks/101.yaml \
    --fold-oracle-landmarks /tmp/qemu-oracle/qemu.log --out /tmp/oracle.traj.jsonl
```
NOTE the rig's `--ladder ""` trips `set -u`; pass a numeric ladder (`--ladder 70`).

## JSON schema

```
{ landmarks:[ {name, kind, oracle:{verdict,...}, heavy:{verdict,...}, expect_order_after} ],
  first_divergence:{name, last_agreed, certified},
  earliest_uncertain_blockers:[ {name, oracle, heavy, missing, recipe} ],
  order_inversions:[...], inverted_reached:[...],
  triggers:{interval, candidates:[{pc,insn,cr_source}], interval_writers:[...]},
  coverage:{landmarks_total, heavy_measured, heavy_unmeasured, oracle_unmeasured, boots_used},
  verdict: DIVERGED | AGREE | UNDETERMINED,  verdict_explain }
```
`verdict` is **UNMEASURED-honest**: `DIVERGED` needs a certified divergence with **no** upstream
coverage hole; any upstream unmeasured row → `UNDETERMINED`.

## [#101](https://github.com/khawkins98/NewSheep/issues/101) applied result (DEFINITIVE, measured 2026-07-02 — oracle PC-landmarks now armed)

4 HEAVY boots (8-gate + `NS_M18_NRLIB_PEF_FINALIZE=1`) + oracle EDP trace-DB
(`/tmp/fresh.tracedb.jsonl`) + **QEMU `pcs=` PC-landmark capture** (`/tmp/oracle.traj.jsonl`,
8/10 armed PCs reached). **16/16 landmarks measured on HEAVY, no upstream coverage hole.**

- **First certified divergence = `nrlib-init` (`0x50181a50`, the NRLib PEF body-init routine)** —
  oracle **REACHED** (pcs= first-hit seq 12, runs once on the healthy boot) ∧ HEAVY **certified
  TRUE_NEG** (0 hits LIVE in the romA boot; anchor `0x500dcbb4`=2 hits + NO_CHAIN + liveness 10366×).
  **last_agreed = `gsl-connect-worker` (`0x500e2544`).**
- **The divergence moved EARLIER — from row 11 (`switchisa-fallthrough`, the s165 gate) to the
  NRLib-init cluster (row 4).** The s165 gate and its `transition-counters`/`sp-slots` symptoms are
  all downstream of `nrlib-init` and correctly PLACED as symptoms.
- **VERDICT: DIVERGED.** All upstream rows are measured: `sel2-prepare` + `gsl-connect-worker` are
  both-REACHED (agree); the two L stage-markers are HEAVY-REACHED and the oracle demonstrably
  progressed past them. `abe9-install` is oracle-UNMEASURED but sits DOWNSTREAM of the divergence,
  so it is not a blocker.
- **Oracle corrections banked into the manifest** (the pcs= capture is what pinned them):
  - `cfm-frag-registration` (`0x500e9d2c`) was the row-2 **mislabel**: the oracle runs it LATE
    (seq 13, AFTER `nrlib-init`). Repositioned to seq order; HEAVY-TRUE_NEG there is a downstream
    symptom, not the root.
  - `pef-expander` (`0x50016a70`) is **ORACLE_NEG** — the healthy boot NEVER executes it. This
    **refutes the "PEF-prepare via expander `0x50016a70` = prepare gate" hypothesis**; both rigs
    skip it (kept as a negative control).
  - `park-spin` (`0x68067ed4`) executes **~1,000,000×** on the healthy boot — a HOT shared arena
    routine, NOT HEAVY-only. The pathology is the HEAVY *spin*, which reach-counting can't
    distinguish from a transient pass (kept INV; noted).
- **Trigger-set for the interval `(gsl-connect-worker, nrlib-init)`**: needs **densification** — a
  capstone disasm of the ROM CFM-connect→NRLib-init path between `0x500e2544` and `0x50181a50` to
  enumerate the coupled branches (the v1 hardcoded trigger only covered the old s165 switchisa gate).

## Scope / follow-ups (v1.1)

- **Densify the `(gsl-connect-worker, nrlib-init)` interval** — capstone the shared ROM code in the
  interval + the connect-worker's return-value branch that gates reaching `nrlib-init` on the
  healthy boot but not on HEAVY (likely the -2804 connect failure surfacing as a skipped init).
- **`abe9-install` oracle**: recapture the QEMU trace-DB (or add `addrs=0x1da4`/`0xf1da4` to the
  pcs= boot) to close the one remaining `oracle_unmeasured` row (downstream of the divergence).
- HEAVY captures are **build-volatile** — the `launch` sidecar stamps `git_head`; recapture per
  build (do NOT commit HEAVY boot.logs). The QEMU oracle trace-DB + `oracle.traj.jsonl` are
  near-immutable references (keyed on ROM, not build).

## Known limit — blind to VALUE-only divergences (2026-07-02, [#101](https://github.com/khawkins98/NewSheep/issues/101) densification)

`ss-trajdiff` compares **PC-reach order**. It is BLIND when a failing path and a succeeding path traverse
**identical PCs** and differ only in a **returned/stored value**. Measured on [#101](https://github.com/khawkins98/NewSheep/issues/101): the CFM connect worker
`0x500e2544` is called twice — CALL#1 succeeds (`r3≥0`), CALL#2 returns `-2804` — but BOTH traverse the same
inner PCs (resolver → not-found-merge → `lha`-return); only the err value at `[r1+0x38]` differs. So trajdiff
correctly places `nrlib-init` as the first PC-reach divergence, but the CAUSAL step (the worker `bge` at
`0x500e25ac` on CALL#2) is far earlier and value-gated — invisible to a PC-reach ladder.

**Implication:** trajdiff names the INTERVAL; closing a value-gated interval needs the state/VALUE tools
(`DECODE_TRACE:rN`, `NS_M18_PAGED_READ`, the trace-DB) — the "close the WHY" half. A future increment: a
**value-diff companion** that, at a shared-PC branch both rigs reach, diffs the deciding register/cell
(real-vs-HEAVY) to pin the value-gated divergence. Until then: when trajdiff's interval endpoints are BOTH
reached on HEAVY (no PC TRUE_NEG inside), suspect a value-only divergence and switch to the value tools.

## 9.2.2 / v02.28 ladder (QEMU ladder922, [#2927](https://github.com/khawkins98/NewSheep/issues/2927) WP1)

Manifest: [`landmarks/922-v0228-early-boot.yaml`](landmarks/922-v0228-early-boot.yaml), the first
non-9.0.1 ladder: NanoKernel start to Finder on the universal Mac OS 9.2.2 ISO with its own v02.28
ROM, guest VM off. The rows and their order come from one table in `qemu-ladder922.py` (`LADDER`);
`test_qemu_ladder922.py` fails if the manifest and that table drift apart.

Tools:

- `qemu-ladder922-plugin.c` is a read-only TCG observer (one vCPU). Against one per-instruction
  counter it records the emulator's first read of 36 selected 68k ROM opcodes (`[ROMRD]`), first
  hits of watched PPC PCs including the save-record allocate/release (`6806e328`/`e474`) and slot 15
  (`6806e8fc`) with the depth (`[ALLOC]`/`[REL]`/`[DEPTH]`), every exception keyed by
  100M-instruction bucket x vector x source PC (`[CENSUS]`), 68k low-memory stores (`[LM]`), and
  host-time ticks for mapping screenshots to instruction counts. It writes no guest state but it
  does change timing: without `-icount` the guest clock follows host time and the callbacks slow
  the guest against it, so census rates and interrupt placement are those of an instrumented boot.
- `qemu-ladder922.py run --out DIR` builds the plugin into `DIR/observation`, resolves the ISO
  with `sheep resolve iso-922` and refuses any identity but the pinned universal 9.2.2 one, and boots
  through `ns-boot-lock.sh shared` and `qemu-rig.sh --no-probes --qmp --quit`. Admission happens
  while the guest is paused (one CPU, 256 MiB, the ISO as the only medium, read-only); a failed
  admission never continues the guest. Screenshots follow run r2's schedule (0.1 s steps from
  7 to 14 s). Keep `DIR` short: `run` refuses a directory whose QMP socket path exceeds the Unix
  socket limit before it hashes the ISO or creates anything.
- `analyze DIR` writes `DIR/observation/ladder.json`: each row's instruction count, whether the
  measured order matches the `LADDER` table, census by vector between the emulator's first KCall0 and
  the BootDrive store (whole buckets only), per-10 s host-time census windows, and save-record depth.
  The first exception per vector comes from the `[CENSUS]` summary (the `[EXC]` lines skip the
  first DEC at the cold-entry `rfi`). It exits 3 and marks `capture_complete: false` when the
  plugin's `[FINAL]` line is missing or a per-event log cap was hit.
- `reach-env` prints the `NS_M18_REACH` value that observes the 13 ROM rows on main
  (opcode+2, the DR's `r24` convention, with `[0xaf0]`, `[0x824]`, `[0x210]` captured at each row).
- `compare LADDER.json BOOT.log` sets main's `[REACH]`, `[EXC-CENSUS]` and `[SAVEREC-DEPTH]` lines
  against the ladder. It first checks the arm from main's own receipts (`[S2B-ROM-ADMITTED]
  family=v02.28`, `[SYSV] osVersion=0x0922`, the final `[ARCHITECTURE]` line with `rom=v02.28
  vm=off`) and the QEMU run's pinned ISO sha256 (from `ladder.json` or adjacent `launch.json`);
  any mismatch or missing receipt (including an unrecorded ISO identity) is refused as
  `UNDETERMINED` with no rows. Exit codes: `0` = `NO-DIVERGENCE-FOUND` (absence of a finding, not
  a certified match), `1` = `DIVERGED-CANDIDATE`, `2` = `UNDETERMINED`.
- `oracle-traj LADDER.json OUT.jsonl [--compare CMP.json]` writes the oracle side in the form
  `ss-trajdiff --oracle` reads, optionally carrying main-side `WEAK` rows from an admitted
  `compare` JSON (`main_weak`, `main_weak_obs`, `main_weak_reason`).

Main-side observers (default-off, catalogued in `instruments.yaml`): `NS_EXC_CENSUS=1` counts DEC,
EXT, `sc` and 0x700 deliveries with their KCall slot in 10 s host-time windows and records each
class's first delivery timestamp (`[EXC-CENSUS] first_t`, in host monotonic seconds since first
delivery, or `none` if unseen), placing `first-ext` in host time alongside `dec`/`sc`/`program`
(order vs REACH `obs` or QEMU `ic` remains not comparable; older logs without `first_t` remain
reached-only). `NS_SAVEREC_DEPTH=1` samples `[0x68fff0e8]`/`[0x68fff0ec]` at those deliveries: it
classifies the address with the live MMU shadow and reads the plain NATMEM view at the resulting
physical address, only for an identity or guest-RAM mapping that is not MMIO, and only on the exact
v02.28 ROM (otherwise it refuses and reports `NOT-LIVE`). Its maximum is sampled before deliveries,
so it is a lower bound; QEMU's is exact. Both reports register via
`NSExitDumpRegisterNamed("excc_report", excc_report)` with an atomic once-guard so they print once
across normal exits, `NS_TERM_DUMP=1` / `NS_NVRAM_NATIVE_WIRE=1` drains, and controlled fatal
rescues. Plain SIGTERM without `NS_TERM_DUMP=1` (product profiles under `#2958` `NS_TERM_ROUTE` /
default `SIG_DFL`) intentionally skips `atexit` and exit dumps (`ARMED-NO-REPORT`); `excc_arm()`
emits a stderr `NOTE:` when `NS_TERM_DUMP` is off so callers see the requirement immediately. Main
has no instruction counter on the JIT, so its census is per time, not per instruction.

What each comparison can and cannot say:

- A main `MISS` comes from a sampled latch (`r24` seen only at DR dispatch boundaries), so
  `compare` calls a first MISS a candidate. Certify 68k ROM rows (`0x5000xxxx`) with
  `NS_JIT_NO_CHAIN=1` alongside `NS_M18_REACH=$(qemu-ladder922.py reach-env)` (`NS_M18_DECODE_TRACE`
  keys on PPC block-entry PCs and is blind to 68k ROM addresses) before calling it a divergence. A
  MISS under the latch's own `[REACH] SCOPE` warning (pre-publish window only) is `UNMEASURED`.
- A `HIT` the latch marks `REGS UNRELIABLE` (r24-stale, never seen at an in-arena DR dispatch) is
  `WEAK`: listed in `weak_rows`, never ordered, never a divergence. Any WEAK row keeps the verdict
  `UNDETERMINED`.
- An observer whose `ARMED` line printed but whose exit report is missing is `ARMED-NO-REPORT`
  (plain SIGTERM without `NS_TERM_DUMP=1` intentionally skips exit dumps per `#2958`), and the
  verdict is `UNDETERMINED`.
- QEMU instruction counts drift by tens of percent between runs (host-time clock), so compare order,
  never distances. A QEMU `[ROMRD]` row is a data read of the opcode and may be a prefetch.
- Rows that main cannot observe stay in the manifest header as NOT-COMPARABLE with their reason:
  the relocated NanoKernel's first `rfi`, ScreenBase and BootDrive values, the first save-record
  allocation and first depth 2, and Happy Mac. Main's depth is sampled only at exception deliveries,
  so its maximum is a lower bound and cannot be placed among ROM rows.
- Main's census lacks DSI, ISI, FP and AltiVec-unavailable counts (not delivered at those seams;
  `NS_DSI_BAND_CENSUS=1` covers prepared DSIs). Main's `[EXC-CENSUS]` clock starts at its first
  delivery; QEMU's windows start at the first KCall0.
- KCall slot 5 (`kcPowerDispatch`, `twui r31, 5` / `0x0fff0005`) is `NOT-COMPARABLE` between main
  and QEMU (`#2948`). On exact v02.28, the NanoKernel idle loop executes it inline at `0x00f24fec`
  (not via the 68k-arena slot-5 word `0x6806e8d4`, which is 0 on both rigs). Both rigs use
  `via-cuda` (not PMU) and both execute 7400 `MSR[POW]` nap, but QEMU `mac99` exposes
  `/uni-n@f8000000`, so Apple's `Core99Plugin` attaches after extension load and handles idle via
  `sc #46` (`MPCpuPlugin` -> `MSR[POW]` at `0x004380c8`), leaving only 14–18 early-boot `0x00f24fec`
  calls on QEMU; SheepStation omits `/uni-n` (which requires UniNorth MMIO registers), so
  `Core99Plugin` declines to attach and NanoKernel idle stays on its built-in `0x00f24fec`
  `kcPowerDispatch` fallback for the whole run. The plugin watches `0x00f24fec` (`nk-idle-kcall5`),
  `analyze` also recovers it from `[CENSUS]` on older captures, and `compare` labels the ratio
  `NOT-COMPARABLE`.
- Certifying weak 68k ROM rows (`#2948`, 2026-11-28, `fb57d3b10`): `NS_M18_DECODE_TRACE` keys on
  PPC block-entry PCs (`ppc-cpu.cpp`), so it does not observe 68k ROM addresses (`0x5000xxxx`)
  executed inside the DR emulator arena `[0x68060000, 0x68070000)`. Adding `NS_JIT_NO_CHAIN=1`
  alongside `NS_M18_REACH=$(qemu-ladder922.py reach-env)` forces every DR dispatch boundary to exit
  JIT into `reach_latch_record()` with an in-arena PPC PC. On clean `origin/main` `fb57d3b10`
  (universal 9.2.2 ISO, `v02.28`, Coherent Memory, 256 MiB, VM off, `NS_TERM_DUMP=1`,
  `NS_EXC_CENSUS=1`, `NS_SAVEREC_DEPTH=1`, `NS_JIT_NO_CHAIN=1`, archive
  `/Users/Shared/macemu/dumps/i2948-ladder922-decode-20261128/`), all 13/13 ROM rows — including
  all six previously-weak rows (`rom-2c6`, `rom-52f8a`, `rom-300`, `rom-70322`, `rom-34a`,
  `rom-39bc`) — recorded certified in-arena hits (`weak_rows=[]`, `undetermined_reasons=[]`):
  12/13 rows (`1fe`, `268`, `2c6`, `52f8a`, `300`, `33a`, `33e`, `344`, `34a`, `354`, `3600`,
  `39bc`) occurred in exact QEMU order (`obs` `2,936,464` .. `268,859,958`, zero inversions), and
  `rom-70322` (`move.l (a3),$0824` under `bne` at `0x70320`) recorded a certified in-arena hit at
  `obs #614,767,119` (after `rom-39bc` and `[READY]`, `compare` exit code `1` =
  `DIVERGED-CANDIDATE`), while `[0x824]` already transitioned `0x000fdeb0 -> 0x82008000` in the
  `rom-33a..rom-33e` interval. This rules out a latch blind spot for `rom-70322` and confirms the
  ordering difference is the `[ROMRD]` prefetch-vs-execution asymmetry already documented in
  `landmarks/922-v0228-early-boot.yaml` (QEMU's `[ROMRD]` fires on DR opcode-word prefetch ~629k
  instructions before ScreenBase changes, whereas main's `r24` fires on actual 68k execution).
