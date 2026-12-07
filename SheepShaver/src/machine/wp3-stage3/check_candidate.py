#!/usr/bin/env python3
"""Exercise the production Stage 3 applier with the pinned recorder."""
import difflib
from pathlib import Path
import re
import shutil
import sys
import tempfile

from check import HERE, ROOT, EXEC, build, prepare

SRC = ROOT / "SheepShaver/src"
PARTIAL = (
    "sprg1-only SPRG1=11111111 SRR0=5004e4f0 SRR1=0000d032 MSR_INVALIDATE=00000001 "
    "MSR=00001000 MSR_OBSERVER_PC=5004e4f0 MMU_MSR=00001000 PC=50412b1c "
    "final=50412b1c,00001000,5004e4f0,0000d032,1fdfe000,11111111,22222222,"
    "1fdfe360,1f71e1c0,50066594,cccccccc,dddddddd,00000000\n"
    "sprg2-only SPRG2=00000000 SRR0=5004e4f0 SRR1=0000d032 MSR_INVALIDATE=00000001 "
    "MSR=00001000 MSR_OBSERVER_PC=5004e4f0 MMU_MSR=00001000 PC=50412b1c "
    "final=50412b1c,00001000,5004e4f0,0000d032,1fdfe000,11111111,00000000,"
    "1fdfe360,1f71e1c0,50066594,cccccccc,dddddddd,00000000\n"
)


def require_equal(expected, observed, name):
    if observed != expected:
        sys.stderr.writelines(difflib.unified_diff(
            expected.splitlines(keepends=True), observed.splitlines(keepends=True),
            fromfile="expected", tofile=name,
        ))
        raise SystemExit(f"{name}: trace mismatch")


def mutant_trace(trace, *, early_pc):
    """Predict all changed events, leaving each row's final tuple intact."""
    rows = []
    changed = 0
    for row in trace.splitlines():
        events = row.split()
        if any(event.startswith("MSR_INVALIDATE=") for event in events):
            invalidate = events.index("MSR_INVALIDATE=00000001")
            observer = next(i for i, event in enumerate(events) if event.startswith("MSR_OBSERVER_PC="))
            mmu, = (event for event in events if event.startswith("MMU_MSR="))
            pc, = (event for event in events if event.startswith("PC="))
            if early_pc:
                events[observer] = "MSR_OBSERVER_" + pc
                events.remove(pc)
                events.insert(invalidate, pc)
            else:
                events.remove(mmu)
                del events[observer]
                del events[invalidate]
            changed += 1
        rows.append(" ".join(events) + "\n")
    return "".join(rows), changed


def applier_bodies(source):
    bodies = re.findall(
        r"^void powerpc_cpu::apply_exception_entry\(const ExcEntryPlan &plan,[^)]*\)\n"
        r"\{\n.*?^\}\n", source, re.MULTILINE | re.DOTALL,
    )
    if len(bodies) != 1:
        raise SystemExit("expected exactly one production exception-entry applier")
    original, = bodies
    msr = "\tset_msr_architectural(plan.entry.msr);\n"
    pc = "\tpc() = plan.entry.pc;\n"
    if original.count(msr) != 1 or original.count(pc) != 1:
        raise SystemExit("candidate mutation anchors missing")
    return (
        ("applier", original, False),
        ("pc-before-msr", original.replace(pc, "").replace(msr, pc + msr), True),
        ("raw-msr", original.replace(msr, "\tregs().msr = plan.entry.msr;\n"), False),
    )


def main():
    historical = (HERE / "old-entry.trace").read_text()
    source = (SRC / "kpx_cpu" / EXEC).read_text()
    (_, original, _), *mutations = applier_bodies(source)
    with tempfile.TemporaryDirectory(prefix="wp3-stage3-candidate-") as temp:
        directory = Path(temp)
        prepare(directory)
        require_equal(historical, build(directory), "pinned writers")
        shutil.copyfile(SRC / "include/exc_entry_plan.h",
                        directory / "src/include/exc_entry_plan.h")
        # The production applier body calls ns_wp3_apply_count() (#3116 applier
        # liveness), so the candidate build needs the current header, not the pinned one.
        shutil.copyfile(SRC / "include/ns_wp3.h", directory / "src/include/ns_wp3.h")
        candidate = directory / "candidate.inc"
        candidate.write_text(original)
        expected = historical + PARTIAL
        observed = build(directory, candidate=True)
        require_equal(expected, observed, "production applier")
        print(f"matched {len(historical.splitlines())} historical rows and 2 partial-save controls")
        print(observed, end="")
        for name, body, early_pc in mutations:
            candidate.write_text(body)
            mutated = build(directory, candidate=True)
            if mutated == observed:
                raise SystemExit(f"{name}: production applier mutant survived")
            predicted, changed = mutant_trace(expected, early_pc=early_pc)
            require_equal(predicted, mutated, name)
            print(f"killed {name} in {changed} applied rows with final states unchanged")
            print(next(row for row in mutated.splitlines() if row.startswith("isi-fetch ")))


if __name__ == "__main__":
    main()
