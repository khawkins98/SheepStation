# Arena-backing audit + Hnfo field-diff (`ss-arena-audit.py`, `ss-hnfo-diff.py`)

**Environment-fidelity harnesses** (of-audit family). HEAVY runs the *real* NewWorld ROM, so
most boot bugs are not in the ROM's logic — they are in the **environment HEAVY hands the ROM**.
These two tools measure where that environment diverges from what the ROM expects, systematically
and repeatably (so you find the *siblings* of a one-off anomaly, not just the one you tripped over).

Indexed in `SheepShaver/docs/DIAGNOSTIC-INDEX.md` (Differential / oracle). Design/first results:
`docs/planning/newsheep/2026-07-10-arena-backing-audit-findings.md`. Seeded issue: **[#215](https://github.com/khawkins98/NewSheep/issues/215)**.

---

## `ss-arena-audit.py` — arena-backing audit

**Question it answers:** *which pointers the Trampoline computes/publishes land in unmapped
(unbacked) arena memory?* A dangling env pointer silently poisons whatever consumer walks it.

**How:** for each target pointer it runs one isolated 8-gate slot boot that probes the address via
the existing `NS_M18_PAGED_READ` oracle, with a known-backed self-validate cell first (so a silent
target is never mistaken for backed). Verdicts:

| result | meaning |
|---|---|
| `MEASURED` | backed (mapped + readable) |
| `TRANSLATE-FAIL` | unbacked — no arena mapping |
| `EXIT=133` (boot SIGSEGV) | unbacked identity-regime host page — **the [#215](https://github.com/khawkins98/NewSheep/issues/215) signature** |

It diffs each target against QEMU (where these are all backed on a working boot), and separates
**unbacked** (a backing bug) from **backed-but-zero** (a *content* gap — the memory is fine, the
producer just never wrote it; e.g. the [#201](https://github.com/khawkins98/NewSheep/issues/201) parcel-path destinations `0x1004d458` / `0x000ac498` /
the relocate band — which is how the audit *confirms* "the pass never runs" rather than "the pass
faults on a dangling target").

```bash
# offline (byte-reproducible against the committed corpus — no boot, safe anywhere):
python3 SheepShaver/tools/diagnostics/ss-arena-audit.py --mode offline

# live (orchestrates isolated slot boots, <=8 concurrent; refreshes the corpus):
python3 SheepShaver/tools/diagnostics/ss-arena-audit.py --mode live [--jobs 8] [--only 0x6400000c,0x640363e4]
```

Corpus: `SheepShaver/tools/oracle-corpus/arena-backing-901/` (per-target probe logs +
`hnfo-dump-901.sample.txt`). Commit a refreshed corpus after a `--mode live` run so the offline
gate reflects the new state.

## `ss-hnfo-diff.py` — Hnfo / NKSystemInfo field-diff

**Question it answers:** *which Hnfo-record fields does HEAVY get wrong/zero, and which record does
the consumer actually read?*

**Cell-identity caveat (important):** there are **three distinct Hnfo bases** — do **not** conflate:

| base | who builds it | who reads it |
|---|---|---|
| live `0x1fdf4f00` | NK template-copy | (well-populated; only defect = the DT-band backing) |
| forge `0x68ff4f00` | glue, hand-built | the sparse one (NIL `+0x04` DeviceTreeBase, `+0x10/+0x14` vector tables) |
| KDP `0x68ffefd0` | KDP path | the **44 68k consumers read THIS one** |

So "3 of 27 fields set" was about the *forge* record — the *live* record is well-populated. The
[#215](https://github.com/khawkins98/NewSheep/issues/215) Facet-B question is therefore a **redirect/reconcile** (why does the consumer path read the
sparse forge/KDP record instead of the well-populated live one), not "populate 24 missing fields."

```bash
python3 SheepShaver/tools/diagnostics/ss-hnfo-diff.py --mode offline   # or --mode live
```

---

## Caveats (truth-protocol)

- A probe SIGSEGV → unbacked is **sound**. A `+0x00 == 0` read on a *backed* cell is
  *consistent-with*, **not proof-of**, "never constructed" — disassemble the consumer before
  asserting a pointer's role (cell-identity gate).
- The vector-region offset labels (`+0x78/+0x80`) in the Hnfo dump are flagged **APPROXIMATE**; the
  pointer fields `+0x00..+0x18` and the `'Hnfo'` tag are MEASURED-solid.
- Never global-pkill; both tools use the slot protocol (`ss-slot-boot.sh` / `ss-reap.sh`) and reap
  their own boots. A boot you did not launch is left alone (it may be the user's or another agent's).
