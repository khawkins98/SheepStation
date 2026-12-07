# Playbook — "crash in faithful ROM code?" (the [#201](https://github.com/khawkins98/NewSheep/issues/201)-class method)

Standing playbook, codified 2026-07-11 from the [#201](https://github.com/khawkins98/NewSheep/issues/201) marathon. Read this the moment a HEAVY
boot PARKS or CRASHES inside ROM/System code and you are tempted to start disassembling at the
crash PC. **Don't start at the crash. Classify it first, then find the SOURCE.**

Related: `docs/archive/2026-07/planning/newsheep/2026-07-11-bootstate-divergence-detector.md` (the detector this
playbook drives); `docs/newworld-boot/ADDRESS-CODEX.md` (what an address means).

---

## The class

**A crash in FAITHFUL ROM code whose ROOT is an EARLY guest-STATE divergence between HEAVY and
a real/QEMU boot.** The ROM code at the crash is correct. It faults because our incomplete
emulation left the guest in a STATE real hardware is never in — a frozen zone, an un-issued
connect, an un-mounted volume — and the faithful code, fed that state, does the wrong thing
much later. **The bug is upstream of the crash, often by millions of instructions.**

[#201](https://github.com/khawkins98/NewSheep/issues/201) is the exemplar: faithful MemMgr coalesce code parks at `0x50035fd0` because the System
zone is frozen at ~86 KB (HEAVY never issues the populated CFM connect that would grow it to
~1.86 MB). We chased the park PC for a marathon. The source was the un-grown zone, visible at
the *first post-InitZone milestone*.

---

## The method (in order — do NOT skip to step 3)

### Step 0 — Rule out the boring causes (always first)
Stale build (a changed `ppc-registers.hpp` needs a clean PPC recompile; a stale `.o` yields
`test-jit=0`, not a logic bug), wrong probe (`NS_PROBE_PC` vs `NS_PROBE_68K` are mutually
blind), a sampling artifact (HOT-PC/`STUCK` heartbeats are 5-second PC samples, NOT a hang),
a missing asset (`MacOS.elf` purged from `/tmp` — re-stage per
[`ASSETS-AND-TOOLING.md`](../planning/newsheep/ASSETS-AND-TOOLING.md)). The instrument caveats are
in [`../../SheepShaver/docs/DIAGNOSTICS.md`](../../SheepShaver/docs/DIAGNOSTICS.md).

### Step 1 — CLASSIFY: faithful ROM bug, or OUR bug (JIT/codegen)?
Use `NS_M18_INTERP_WINDOW` (`src/include/ns_interp_window.h`) to force the **interpreter** over
the crash window while fast-forwarding to it via JIT:
```
NS_M18_INTERP_WINDOW=pc<crashPC>     # interpret from the crash block to EOF
NS_M18_INTERP_WINDOW=<recStart>+<n>  # interpret an n-record window from recStart
```
- **Reproduces under interp too** → it is a **FAITHFUL bug** (the ROM does this on real
  interpretation). Go to Step 2. *(This is what upgraded [#201](https://github.com/khawkins98/NewSheep/issues/201)'s verdict to CONFIRMED-faithful.)*
- **JIT-only** → it is **OUR bug** (a codegen/AltiVec/carry divergence, like the [#101](https://github.com/khawkins98/NewSheep/issues/101) `vperm`
  bug). Bisect with `NS_JIT_NO_CHAIN`, `NS_JIT_INTERP_RANGE`, and the `make test-jit`
  differential; add a red-first opcode vector. Do NOT boot-state-diff — the source is in the JIT.

### Step 2 — If faithful, it is a STATE bug. Find the EARLIEST divergence, not the symptom.
Capture HEAVY's guest-STATE vector and diff against the QEMU reference:
```
ns_bootstate="$(mktemp "${TMPDIR:-/tmp}/newsheep-bootstate.XXXXXX")"
tools/ss-slot-boot.sh --profile heavy-baseline --label bootstate --timeout 50 \
  --setenv "NS_M18_BOOTSTATE=$ns_bootstate"
make bootstate-diff BS_HEAVY="$ns_bootstate"
```
Read the VERDICT:
- **EARLIEST MEASURED divergence** (a malformed cell — free-list self-link, wrong gzProc) →
  that milestone + cell is your SOURCE. Fix there. Do NOT touch the crash PC.
- **Only SHAPE (OF-confounded) divergences** → the source is a boot-path difference (extent /
  placement / un-issued connect). Classify it (Step 2a). The [#201](https://github.com/khawkins98/NewSheep/issues/201) extent gap is here.
- The detector reports the divergence at the FIRST milestone it appears — that is the altitude
  to work at. If your fix is downstream of it, you are treating a symptom.

### Step 2a — Classify a SHAPE divergence (starvation vs boot-path artifact)
A SHAPE divergence is OF-confounded (QEMU's OpenBIOS pre-loads the System; HEAVY's Trampoline
never mounts), so it is not auto-actionable — but it is not benign either. Ask:
- Does the guest CONSUME this cell on a path that then diverges? (Is the small extent what
  STARVES the faithful code?) → real source. For [#201](https://github.com/khawkins98/NewSheep/issues/201): yes — the 86 KB zone starves FontMgr.
- Is it just a different-but-equivalent placement? (RAMBase 0x10000000 vs 0x2800, both bottom
  of usable RAM) → artifact, ignore.
Trace the CONSUMER (the reader whose behavior forks on this value), per the "systematic
per-node probe = input contract" rule — a value probed on every node and starved is a consumer
contract, not tree noise.

### Step 3 — When oscillating, go outside the model
If a self-correcting thread keeps flipping (faithful↔our-bug, present↔absent), stop single-pass
reasoning: run a **parallel wave** (`ss-converge.py` / `fleet-boot.py --ddmin`) and use an
**outside model** (QEMU oracle, DingusPPC real-Apple-OF, the RE'd NanoKernel source). Bank the
SETTLED state, not the latest flip.

---

## Diagnostics — and when to use them

| Tool / gate | Answers | Use when | Caveat |
|---|---|---|---|
| `NS_M18_INTERP_WINDOW` | faithful vs JIT-only | Step 1 classify | forcing interp un-chains blocks → rec# drifts; key the window on a `pc` or guest state, not a JIT-measured rec# |
| `make bootstate-diff` / `NS_M18_BOOTSTATE` | earliest STATE divergence | Step 2 (faithful) | pre-mount only (HEAVY never mounts); SHAPE cells are OF-confounded |
| `NS_M18_ZONE_DUMP` (`[S82-ZONE]`) | zone header + free-tree spine at park | inspect a specific zone | atexit/non-perturbing; live paged-read/trace-ring perturb the racy heap build |
| `ss-trajdiff.py` | earliest control-flow (PC) divergence | "where does the path first fork?" | PC-reach only; blind to value-only divergence on shared PCs |
| `NS_M18_TRACEBUF` | per-event detail, VBL-safe | need every OFCI/MM/connect line | drains at atexit; ring keeps last N |
| `NS_M18_PC68K_SAMPLE` / `NS_M18_PC_PROF` | terminal PC the block-entry sampler is blind to | "where is it actually spinning?" | sampling — a hot PC is not a hang |
| `NS_M18_PAGED_READ` | live arena NK/DR code bytes | disassemble the EXECUTED arena | self-validate vs KDP cells first; len is DECIMAL words |

---

## Confounds we hit (the traps this playbook exists to prevent)

- **r24-as-68k-PC in native-PPC context.** The DR dispatch hook's r24 is the 68k logical PC
  ONLY when the running PPC block is in the DR arena; off-arena it is a STALE register. A
  probe matching it off-arena fires on a bogus PC (SIGSEGV'd the boot 3×).
- **JIT-only samplers making interp look divergent.** `NS_PROBE_PC` / block-entry hooks are
  BLIND in the decode-cache interpreter (NK cold-init runs there). Absent marker ≠ measured-0.
  Use `NS_M18_DECODE_TRACE` (self-reports LIVE/dead) for absence.
- **Un-built zone read as a divergence.** At `dr68k-start` the System zone is not yet built
  (SysZone==0 → header reads are `0xffffffff`). Comparing that is a FALSE positive; the tool
  marks it UNCOMPARABLE. (MEASURED 2026-07-11 — InitZone runs later, in 68k StartInit.)
- **Halted-snapshot vs trajectory.** A single park snapshot shows the END state; it cannot tell
  you WHEN state diverged. That is why the detector captures a milestone ladder, not one dump.
- **Stale reference verdicts.** The corpus's `first_divergence` (HEAVY free-list self-link) is
  now MEASURED-DEAD (#82-fixed; live free-head = NIL). Re-measure before building on a
  committed verdict — "the memory says X" ≠ "X is true now".
- **Single-pass swinging.** A "doesn't-work → works" flip on one boot is not a result. Require
  a same-run positive control + a second method before banking (the Truth Protocol).

---

## One-line version

Crash in ROM code → (1) `NS_M18_INTERP_WINDOW` to classify faithful vs JIT-only → (2) if
faithful, `make bootstate-diff` to find the EARLIEST state divergence and fix THERE, not at the
crash → (3) parallel-wave + outside-model when oscillating.
