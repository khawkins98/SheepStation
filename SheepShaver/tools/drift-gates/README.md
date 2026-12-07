# Drift-gate harness

A standing regression harness for Operation NewSheep: as the OF layer and the PowerPC base
stack are built out, these gates catch regressions/drift **the day they happen** instead of
weeks later at the next boot wall. Three gates (2, 3 and 4) plus two parent commands. Gate 1,
the HEAVY-era boot fingerprint and its two goldens, was retired in [#3646](https://github.com/khawkins98/NewSheep/issues/3646); git history keeps it.

Run from `SheepShaver/`:

```
make test-all-offline   # CI-able tier — NO ROM/asset/GUI
make test-all           # local full tier — + make e2e (needs the 9.2.2 assets + GUI)
```

`test-all-offline` = `test-jit` (`score=100`, current count reported live) + `e2e-test` (offline unit tests) + Gate 2 + Gate 3
+ Gate 4. `test-all` additionally runs `make e2e`.

`.github/workflows/drift-gates.yml` runs the exact `test-all-offline` parent target after every
push to `main`, so the integrated commit is checked without spending hosted-macOS minutes on every
PR update. PR authors run the same target locally and report the result in the PR; maintainers can
also start an exceptional pre-merge or diagnostic run with `workflow_dispatch`. The workflow uses
GitHub's hosted ARM64 `macos-latest` runner because the JIT gate executes generated AArch64 code
and the macOS build is this fork's supported path; running that gate on x86 would not test this
backend.

Every gate is **GREEN on the committed tree** — a gate that is red on landing is useless. The
baseline file here is the CURRENT measured state; a legitimate advance re-blesses it.

---

## Gate 2 — OF-CI completeness/faithfulness regression (offline, CI-able)

`gate2_of_audit.py` — wraps `make of-audit` (`tools/of-diff.py`, which always exits 0) and
turns its HEADLINE into pass/fail vs `gate2_baseline.json` (currently `0 HIGH`, `2 review`).

**Catches:** any NEW HIGH-impact completeness gap (a property the ROM queries on the critical
path that we start returning NOT-FOUND for) or a NEW faithfulness value-mismatch — i.e. an
OF-tree node/property regression. LOW/MED gaps are reported but not gated (the boot doesn't feel
them). Counts dropping prints a re-bless hint. `--bless` re-records the baseline.

## Gate 3 — gate/poke default-consistency lint (offline, CI-able)

`gate3_poke_lint.py` — reads each gate's ACTUAL default out of the C++ accessor (code = source
of truth) and cross-checks it against the POKE-LEDGER's annotated default, for every gate the
ledger names. Recognises three code idioms: direct `getenv` booleans, `MachineFrontierGate("X")`
(default-ON on NewWorld), and opt-out `NS_M18_NO_X` pairs. Emits
`gate -> code-default -> ledger-annotation -> verdict`.

**Catches:** the exact #16/#17 drift — a POKE-LEDGER annotation that contradicts the code default
(ledger said one polarity while `ExcIrqConsumeEnabled()` defaulted the other way). It FAILS only
on a HIGH-CONFIDENCE contradiction (both sides confidently ON/OFF and opposite); ambiguous or
unparseable rows are reported INFO and never fail, so the gate stays green on the messy real
ledger. Contradictions include every contributing active row ID, ledger file/line,
polarity and exact gate/status annotation, alongside code evidence. Retired rows and a
different gate's status do not contribute. `--all` shows the INFO rows too, including
the separate ON/OFF contributors when an aggregate is ambiguous. The required invariant is `0 MISMATCH`; the MATCH count
is intentionally not pinned here because it grows whenever another classified gate lands.

## Gate 4 — interrupt-chain golden model test (offline, CI-able, no boot)

`src/machine/test_s4_cgrp_gate.cpp` (built + run by `make gate-model-tests`) — a golden model of
the S4 NK→68k level-1 interrupt-take decision, each fact transcribed from measured disasm:

- the DR take reads a MEMORY pending level (`[ECB+0x1d0]` word / `[EDP+0x71]` byte, 0..7) vs
  `SR&7` — NOT a live register;
- **cr2 is NOT the DR's channel:** `mtcrf 0xf,r25` at `0x6806d114` re-derives the whole CR from
  r25, so the historical caller/NK-forged-cr2 experiment was measured inert and has been retired;
- CGRP `CpuCount=1` is the healthy uniprocessor fast-path to PIH (not a delivery block).

**Catches:** a JIT/glue refactor that breaks any of these confirmed semantics — fails here with
no boot needed. The broader `src/machine` test suite is CI-gated separately (`make check-portable`,
PR [#319](https://github.com/khawkins98/NewSheep/issues/319)); this gate runs only the targeted S4 model. (The old `test_dev_openpic` [#139](https://github.com/khawkins98/NewSheep/issues/139) "known-red" is
fixed — it passes now, and [#139](https://github.com/khawkins98/NewSheep/issues/139) is closed.)

---

## Files

```
tools/drift-gates/
  gate2_of_audit.py               Gate 2 — of-audit regression wrapper
  gate3_poke_lint.py              Gate 3 — gate/poke default lint
  gate2_baseline.json             Gate 2 committed baseline counts
  README.md                       this file
src/machine/test_s4_cgrp_gate.cpp  Gate 4 — interrupt-chain golden model (extended)
```

Makefile targets (in `SheepShaver/Makefile`): `test-all-offline`, `test-all`, `gate-of-audit`,
`gate-poke-lint`, `gate-model-tests`.
