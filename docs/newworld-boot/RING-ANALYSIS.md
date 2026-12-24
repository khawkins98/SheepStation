# Analyzing the R24 ring correctly (reachability / absence questions)

> **Why this exists:** on 2026-06-27 a "the importer never walks our tree → D2 refuted" conclusion was
> banked, reported to the user, and used to (wrongly) accuse subagents of confabulating — all from a
> **single-address `grep` of the `NS_DR_R24_RING` dump**. The walk was in fact firing **18,928×**; the four
> exact addresses grepped simply weren't the PCs the ring sampled. This is the one method note that would have
> prevented it. It applies to anyone (human or agent) answering a "was code X reached?" question from the ring.

## The trap

`NS_DR_R24_RING=1` dumps the DR's 68k `r24` (PC) **transitions**, dedup-collapsed (`PC*N` = N repeats). The
ring samples the PCs the emulator actually transitioned through — which are **mostly mid-routine body PCs**,
**not** function-entry addresses. So:

- **A function-entry address can be reached every time and still appear 0× in the ring** (the entry PC wasn't a
  recorded transition; the body PCs were). **A single-address miss is NOT absence.**
- Grepping `grep -c 0xADDR` counts *lines*, and the ring is many PCs per line — so `-c` is also misleading.

This is a specific instance of the truth-protocol rule **"marker-absent ≠ measured-0"**
(`docs/TRUTH-PROTOCOL.md`).

## The correct method — region/symbolic counts

Ask "was **routine R** reached?" by counting the whole **address region** of R (its body PC range), not one PC,
and counting **occurrences** (`grep -o`), not lines:

```bash
# How many times did the 0x50044xxx OF-CI accessor region fire? (occurrences, not lines)
grep -oE '50044[0-9a-f]{3}' boot.log | wc -l

# Which exact PCs in that region, with counts (find the hot ones):
grep -oE '50044[0-9a-f]{3}' boot.log | sort | uniq -c | sort -rn | head

# Gate-ON vs gate-OFF comparison is the decisive form (a 138x swing settled D2):
#   gate-OFF: 137   gate-ON: 18928   => the feature drove the region.
```

Or use the maintained tool, which symbolizes body PCs back to their routine:

```bash
python3 SheepShaver/tools/diagnostics/jit-analyze.py ring [LOG]
```

## Rules of thumb

1. **Region, not address.** Count `PREFIX[0-9a-f]{N}` over the routine's span; never conclude "absent" from one
   exact PC reading 0.
2. **Occurrences, not lines.** `grep -oE ... | wc -l`, not `grep -c`.
3. **Compare, don't assert.** For "did feature X cause Y?", measure Y's region **gate-ON vs gate-OFF**; a large
   ratio is the signal. A bare count in one state proves little.
4. **A complete (non-wrapping) ring** is a can't-lie tool for reachability — but only when read by region. Check
   the `[R24RING] N transitions ... did/did-not wrap` header before trusting an absence.
5. **Two methods before banking a root** (truth-protocol). If a ring count drives a go/no-go, cross-check with
   `jit-analyze.py ring` or a second instrument.

See also: `SheepShaver/docs/DIAGNOSTICS.md` (ring/HOT-PC tooling), `docs/TRUTH-PROTOCOL.md`.
