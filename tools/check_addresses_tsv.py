#!/usr/bin/env python3
"""Validate semantic address records, generated views, and the C++ consumer path."""

from __future__ import annotations

import argparse
import base64
import csv
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TSV = ROOT / "docs/newworld-boot/addresses.tsv"
MANUAL = ROOT / "docs/newworld-boot/ADDRESS-CODEX.md"
CPP = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp"
HEADER = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ns_m18_address_records.h"
INC = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ns_m18_addresses.inc"

FIELDS = (
    "address", "space", "name", "meaning", "rom_format", "rom_path", "state",
    "owning_doc", "reading_tool",
)
AXES = {"newworld", "oldworld", "independent", "unknown"}
SPACES = {
    "arena", "guest_memory", "kdp", "loaded_system", "low_memory", "mmio", "rom",
    "trampoline",
}
INDEPENDENT_PROVENANCE = {
    "arena": "INDEPENDENT: emulator arena mapping/source-derived;",
    "loaded_system": "INDEPENDENT: address derived from the named loaded-System resource/run;",
    "low_memory": "INDEPENDENT: classic low-memory ABI/source-defined;",
    "mmio": "INDEPENDENT: platform MMIO mapping/source-derived;",
}
INDEPENDENT_DISPOSITION_COUNTS = {
    # arena bumped 55->60 by task-2/#1219 W2.1 (restores five exact-address labels
    # -- DR dispatch tail/selector/handler entry, NKHWInfo 'Hnfo' sig, EDP+0x808
    # F-line/ftentox slot -- the TSV migration silently dropped from origin-main's
    # ns_m18_symbolize()), then 60->64 by task-3: the new PINNED_EXACT_ADDRESSES
    # coverage floor (below) caught FOUR MORE addresses from that same function
    # that were never their own TSV record even in the source branch (DR
    # operand-fetch/dispatch bridge, DR threaded bgelr dispatch, DR indirect
    # handler entry B, NKHWInfo ptr slot) -- they had only ever been absorbed into
    # the [0x68067f64,0x68067f80] range record or origin-main's separate manual
    # prose. Both are known, audited additions, not drift.
    #
    # arena bumped 64->65 by #1653: 0x68086290, LA_DispatchTable slot 0xc52
    # (`lha r4,0(r18)` = the operand fetch of 68k `cmpi.w #$4EF9,(A2)`). It is
    # identity-independent for the same reason as its already-independent siblings
    # 0x68080000 (the table base), 0x680ff030 ($FE06 slot) and 0x680ff220 (ftentox
    # slot): the address is base | op<<3 over the 68k opcode word, so it is a
    # property of the arena table's structure and the 68k opcode map, not of any
    # ROM identity. What IS run-specific here -- the fault, the register file, the
    # corrupt operand -- lives on the ROM-qualified 0x0068b794 / 0x00674efc /
    # 0x48ab03c0 rows, which carry `newworld`/`newworld`.
    "arena": 65,
    "loaded_system": 22,
    "low_memory": 47,
    "mmio": 16,
}
# Explicit expansion of the shorthand address cells in origin-main
# ADDRESS-CODEX lines 828, 829, 839, and 840. Tests consume this complete
# source-row inventory so a later migration cannot silently keep only the
# first fully spelled member.
V0227_SHORTHAND_SOURCE_ROWS = {
    "origin-main:ADDRESS-CODEX.md:828": {
        "name": "MixedMode context-save envelope opening (v02.27)",
        "addresses": ("0x6806e14c", "0x6806e150", "0x6806e154"),
        "evidence": "Exact save prefix",
    },
    "origin-main:ADDRESS-CODEX.md:829": {
        "name": "direct RAC ContextBlock K save/restore (v02.27)",
        "addresses": ("0x6806e190", "0x6806e194", "0x6806e1a0", "0x6806e1a4"),
        "evidence": "direct key K",
    },
    "origin-main:ADDRESS-CODEX.md:839": {
        "name": "MixedMode context-load terminal arm (v02.27)",
        "addresses": ("0x6806e1f4", "0x6806e1f8", "0x6806e200", "0x6806e204"),
        "evidence": "terminal grammar close",
    },
    "origin-main:ADDRESS-CODEX.md:840": {
        "name": "MixedMode context redispatch arm (v02.27)",
        "addresses": (
            "0x6806e228", "0x6806e22c", "0x6806e240", "0x6806e244",
            "0x6806e25c", "0x6806e260", "0x6806e274",
        ),
        "evidence": "redispatch load",
    },
}
POINT_RE = re.compile(r"0x[0-9a-f]{8}\Z")
RANGE_RE = re.compile(r"\[(0x[0-9a-f]{8}),(0x[0-9a-f]{8})([\]\)])\Z")
BEGIN = "<!-- BEGIN GENERATED ADDRESS SAMPLE -->"
END = "<!-- END GENERATED ADDRESS SAMPLE -->"

# --- Task 3 (#1219 W2.1) coverage floor --------------------------------------
# Pinned verbatim from origin-main's ns_m18_symbolize() body BEFORE the TSV
# migration (commit anchor: git show
# a772b0f49:SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp, function
# ns_m18_symbolize -- cite that file by symbol, never by line).
#
# The floor has TWO halves and they answer different questions.
#
# ROW HALF (PINNED_EXACT_ADDRESSES / PINNED_RANGES, checked by
# require_pinned_coverage): does each pinned PC still have a RECORD OF ITS OWN --
# an exact-point TSV row -- rather than merely falling inside some enclosing
# range? This caught the five labels the migration silently dropped, because a
# check that only asks "does this address resolve to *something*" kept passing
# while every dropped PC sat inside [0x68000000,0x68100000).
#
# OUTPUT HALF (PINNED_SYMBOLIZATION, checked by require_pinned_symbolization):
# does the real C++ resolver still NAME each pinned address, and name it the
# thing recorded here? The row half alone is not enough and the #1219 W2.1 final
# review proved it: fourteen pinned addresses kept their rows and returned NULL,
# five more returned "[ambiguous address record]", and the row half stayed green
# throughout. A row is not a label. The output half is the one that would have
# caught that, so it is the one that must not be weakened.
#
# Both halves are FLOORS, not ceilings: they do not forbid new rows, new ranges,
# or additional qualified records at these same addresses, and they say nothing
# about any address outside the pinned set -- INDEPENDENT_DISPOSITION_COUNTS
# above is the place that pins population totals.
PINNED_EXACT_ADDRESSES = (
    # arena 68LC040 emulator code (0x68xxxxxx; HEAVY/B2 branch)
    "0x6806e8b0", "0x6806e8c0", "0x6806e964", "0x68060000", "0x68080000",
    "0x68067f64", "0x68067f80", "0x68067ee4", "0x680b27d0", "0x68063e20",
    "0x680d85c0", "0x680ff220", "0x68fff808", "0x68ffe000", "0x68fff000",
    "0x68ffefd0", "0x68ff4f00", "0x68ff4f70",
    # 68k ROM execution milestones (0x5000xxxx)
    "0x5000002a", "0x500000b6", "0x5000aa10", "0x5000aa2c", "0x500081f8",
    "0x50008992", "0x50008a0e", "0x500921a0", "0x500081ba", "0x500075d0",
    "0x5000afb4", "0x500ccffa", "0x5000e0c8", "0x5000dfa0", "0x500049c2",
    "0x50000000",
    # 68k low-mem globals (EA < 0x3000; on the NATMEM_EMU 68k page)
    "0x00000000", "0x00000004", "0x00000010", "0x00000028", "0x0000002c",
    "0x0000016a", "0x00000108", "0x0000028e", "0x000002ae", "0x000002b6",
    "0x0000031a", "0x00000b22", "0x00000cb2",
)
assert len(PINNED_EXACT_ADDRESSES) == 47, len(PINNED_EXACT_ADDRESSES)

# (lo, hi, inclusive) as parsed from the pre-migration `if (addr >= lo && addr
# <[=] hi)` guards; inclusive=False means the C-style `addr < hi` upper bound.
PINNED_RANGES = (
    (0x6806d7cc, 0x6806d7e0, True),   # "68k exception dispatcher"
    (0x68000000, 0x68100000, False),  # "arena emulator window"
    (0x68fb0000, 0x69010000, False),  # "forge KernelMemory"
)
assert len(PINNED_RANGES) == 3

# The OUTPUT half of the floor: (address, pre-migration label, label the current
# resolver must return). The middle column is the verbatim string origin-main's
# ns_m18_symbolize() returned; it is kept so a reader can see, without running
# git, that this branch did not quietly retire a symbol. 37 of the 50 labels are
# byte-identical to the pre-migration text; the 13 marked "reworded" carry the
# TSV row's own wording, which is the source of truth now.
#
# The bar is deliberately absolute: every entry must return this exact string.
# NULL and "[ambiguous address record]" are both failures -- those were the two
# ways the W2.1 migration lost 18 of these symbols while every gate stayed green.
# Changing a label here is allowed (the TSV owns the wording) but it must be a
# DELIBERATE edit to this table in the same commit, which is the whole point.

PINNED_SYMBOLIZATION = (
    ('0x6806e8b0', 'emu ENTRY', 'emulator ENTRY'),  # reworded
    ('0x6806e8c0', 'emu entry VECTOR', 'entry VECTOR / slot-0 KCall#0 twi'),  # reworded
    ('0x6806e964', 'RESET continuation', 'RESET continuation'),
    ('0x68060000', 'LA_EmulatorCode', 'LA_EmulatorCode'),
    ('0x68080000', 'LA_DispatchTable', 'LA_DispatchTable'),
    ('0x68067f64', 'DR operand-fetch/dispatch bridge', 'DR operand-fetch/dispatch bridge'),
    ('0x68067f80', 'DR threaded bgelr dispatch', 'DR threaded bgelr dispatch'),
    ('0x68067ee4', 'DR dispatch selector', 'DR dispatch selector'),
    ('0x680b27d0', 'DR indirect handler entry A', 'DR indirect handler entry A'),
    ('0x68063e20', 'DR shared-handler dispatch tail', 'DR shared-handler dispatch tail'),
    ('0x680d85c0', 'DR indirect handler entry B', 'DR indirect handler entry B'),
    ('0x680ff220', 'ftentox handler slot', 'ftentox handler slot'),
    ('0x68fff808', 'EDP+0x808 F-line/ftentox handler slot', 'EDP+0x808 F-line/ftentox handler slot'),
    ('0x6806d7cc', '68k exception dispatcher', 'DR/68LC040 shared 68k exception dispatcher'),  # reworded
    ('0x68ffe000', 'forge KDP', 'forge KDP'),
    ('0x68fff000', 'forge EDP/LA_EmulatorData', 'forge EDP = LA_EmulatorData'),  # reworded
    ('0x68ffefd0', 'NKHWInfo ptr slot', 'NKHWInfo ptr slot'),
    ('0x68ff4f00', 'NKHWInfo base', 'our FORGED Hnfo record (IRP+0xf00)'),  # reworded
    ('0x68ff4f70', "NKHWInfo 'Hnfo' sig", "NKHWInfo 'Hnfo' sig"),
    ('0x68000000', 'arena emulator window', 'arena emulator window'),
    ('0x68fb0000', 'forge KernelMemory', 'forge KernelMemory'),
    ('0x5000002a', '68k reset PC (ROMBase+0x2a)', '68k reset PC (ROMBase+0x2a)'),
    ('0x500000b6', 'VBR setup', 'VBR setup'),
    ('0x5000aa10', 'VBR setup', 'VBR setup'),
    ('0x5000aa2c', 'movec a0,vbr', 'movec a0,vbr'),
    ('0x500081f8', 'first sub-init', 'first sub-init'),
    ('0x50008992', 'JCrsrTask entry ($08ee target)', 'JCrsrTask entry (already indexed at $08ee, §3)'),  # reworded
    ('0x50008a0e', 'CDM device-walk head (#681 rate discriminator)', 'CDM device-walk head — THE #681 DISCRIMINATOR'),  # reworded
    ('0x500921a0', 'CDM cursor stager', 'CDM cursor stager'),
    ('0x500081ba', 'jsr(a2) SANE-float vtable', 'jsr (a2) SANE-float vtable'),  # reworded
    ('0x500075d0', 'ftentox (transcendental)', 'ftentox'),  # reworded
    ('0x5000afb4', "NKHWInfo 'Hnfo' check", "NKHWInfo 'Hnfo' check"),
    ('0x500ccffa', 'FPU-presence probe', 'FPU-presence probe'),
    ('0x5000e0c8', 'trap-init', 'trap-init'),
    ('0x5000dfa0', 'A-line dispatcher', 'A-line dispatcher'),
    ('0x500049c2', '68k debugger catch-all', 'exc-mgr vec-11 stub'),  # reworded
    ('0x50000000', 'ROMBase', 'ROMBase'),
    ('0x00000000', '[0] 68k reset SSP', '[0] 68k reset SSP'),
    ('0x00000004', '[4] 68k reset PC vector', '[4] 68k reset PC vector'),
    ('0x00000010', '[0x10] vec 4 illegal-insn', 'vector 4 — Illegal Instruction'),  # reworded
    ('0x00000028', '[0x28] vec 10 A-line', 'vector 10 — A-line'),  # reworded
    ('0x0000002c', '[0x2c] vec 11 F-line', 'vector 11 — F-line'),  # reworded
    ('0x0000016a', 'Ticks', 'Ticks'),
    ('0x00000108', 'MemTop', 'MemTop'),
    ('0x0000028e', 'ROM85', 'ROM85'),
    ('0x000002ae', 'ROMBase global', 'ROMBase global'),
    ('0x000002b6', 'ExpandMem', 'ExpandMem'),
    ('0x0000031a', 'Lo3Bytes', 'Lo3Bytes'),
    ('0x00000b22', 'HWCfgFlags', 'HWCfgFlags'),
    ('0x00000cb2', 'MMU32bit', 'MMU32bit'),
)
assert len(PINNED_SYMBOLIZATION) == 50, len(PINNED_SYMBOLIZATION)


class Failure(Exception):
    pass


def fail(message: str) -> None:
    raise Failure(message)


def parse_address(value: str, line: int) -> tuple[int, int, bool]:
    if POINT_RE.fullmatch(value):
        point = int(value, 16)
        return point, point, True
    match = RANGE_RE.fullmatch(value)
    if not match:
        fail(f"line {line}: malformed address/range {value!r}")
    lo, hi = int(match.group(1), 16), int(match.group(2), 16)
    inclusive = match.group(3) == "]"
    if lo > hi or (lo == hi and not inclusive):
        fail(f"line {line}: reversed or empty range {value!r}")
    return lo, hi, inclusive


def load_records(path: Path = TSV) -> tuple[str, list[dict[str, str]]]:
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as exc:
        fail(f"cannot read {path}: {exc}")
    lines = text.splitlines()
    if not lines or lines[0] != "\t".join(FIELDS):
        fail("exact TSV header required")
    rows: list[dict[str, str]] = []
    seen_rows: set[tuple[str, ...]] = set()
    seen_semantics: set[tuple[str, ...]] = set()
    # Ruling 6 (Task 1 review, #1219 W2.1): the C++ narrowest-match resolver picks
    # among overlapping records by width = hi - lo, never consulting hi_inclusive.
    # Two records with identical numeric bounds but different inclusivity ([lo,hi)
    # vs [lo,hi]) therefore tie, and the winner is unspecified. Rather than change
    # that resolver's behaviour (out of scope here), make the ambiguous pair
    # unreachable by construction: reject it at the TSV layer, the same place
    # empty/reversed/malformed ranges are already rejected.
    seen_bounds: dict[tuple[int, int], bool] = {}
    for line_number, raw in enumerate(lines[1:], 2):
        fields = raw.split("\t")
        if len(fields) != len(FIELDS):
            fail(f"line {line_number}: expected 9 tab-separated fields")
        if any(not field for field in fields):
            fail(f"line {line_number}: blank required field")
        row = dict(zip(FIELDS, fields))
        lo, hi, inclusive = parse_address(row["address"], line_number)
        if lo != hi:
            prior_inclusive = seen_bounds.get((lo, hi))
            if prior_inclusive is not None and prior_inclusive != inclusive:
                fail(
                    f"line {line_number}: range {row['address']!r} shares numeric bounds "
                    f"[{lo:#010x},{hi:#010x}] with a record of different inclusivity "
                    "(Ruling 6: the C++ narrowest-match resolver ties on width alone and "
                    "does not consult hi_inclusive, so the winner would be unspecified)"
                )
            seen_bounds[(lo, hi)] = inclusive
        if row["rom_format"] not in AXES or row["rom_path"] not in AXES:
            fail(f"line {line_number}: ROM axes must use {sorted(AXES)}")
        if row["space"] not in SPACES:
            fail(f"line {line_number}: unknown address space {row['space']!r}")
        if row["name"].lower() in {"address record", "shortname", "unknown", "0"}:
            fail(f"line {line_number}: non-semantic name {row['name']!r}")
        if row["space"] == "rom" and not (
            "IDENTITY-PINNED" in row["state"] or "DERIVED:" in row["state"]
        ):
            fail(f"line {line_number}: ROM record lost #391 identity/derivation qualification")
        if "independent" in {row["rom_format"], row["rom_path"]} and not (
            "INDEPENDENT:" in row["state"] or "DERIVED:" in row["state"]
        ):
            fail(f"line {line_number}: independent axis lacks source/derivation backing")
        owner = ROOT / row["owning_doc"]
        if not owner.is_file():
            fail(f"line {line_number}: owning_doc does not exist: {row['owning_doc']}")
        exact = tuple(fields)
        semantic = tuple(row[key] for key in ("address", "name", "rom_format", "rom_path", "state"))
        if exact in seen_rows or semantic in seen_semantics:
            fail(f"line {line_number}: exact semantic duplicate (qualified address sharing is allowed)")
        seen_rows.add(exact)
        seen_semantics.add(semantic)
        rows.append(row)
    if not rows:
        fail("no address records")
    require_primary_symbol_sanity(rows)
    return text, rows


def require_primary_symbol_sanity(rows: list[dict[str, str]]) -> None:
    """PRIMARY-SYMBOL in `state` designates which of several equally specific
    records at one address the address-only symbolizer names (see
    ns_m18_symbolize_address()). Two designations at one address would put the
    resolver back on TSV row order, and a designation where nothing collides is
    dead weight that misleads the next reader -- reject both."""
    by_address: dict[str, list[dict[str, str]]] = {}
    for row in rows:
        by_address.setdefault(row["address"], []).append(row)
    for address, group in by_address.items():
        designated = [row for row in group if "PRIMARY-SYMBOL" in row["state"]]
        if len(designated) > 1:
            fail(
                f"{address}: {len(designated)} rows claim PRIMARY-SYMBOL; exactly one row "
                "may be the address-only symbolizer's answer"
            )
        if designated and len(group) == 1:
            fail(
                f"{address}: PRIMARY-SYMBOL on the only record at this address. It "
                "resolves a collision between equally specific records; with no "
                "collision, drop the token."
            )


def matches(rows: list[dict[str, str]], **wanted: str) -> list[dict[str, str]]:
    return [row for row in rows if all(row[key] == value for key, value in wanted.items())]


def require_semantics(rows: list[dict[str, str]]) -> None:
    independent = [
        row for row in rows
        if (row["rom_format"], row["rom_path"]) == ("independent", "independent")
    ]
    disposition_counts = {
        space: sum(row["space"] == space for row in independent)
        for space in INDEPENDENT_DISPOSITION_COUNTS
    }
    if disposition_counts != INDEPENDENT_DISPOSITION_COUNTS:
        deltas = ", ".join(
            f"{space} {INDEPENDENT_DISPOSITION_COUNTS[space]}->{disposition_counts[space]}"
            for space in sorted(INDEPENDENT_DISPOSITION_COUNTS)
            if disposition_counts[space] != INDEPENDENT_DISPOSITION_COUNTS[space]
        )
        fail(
            "origin-main #391 independent-provenance disposition changed: " + deltas + ".\n"
            "  WHY THIS IS LOCKED: `independent/independent` is the strongest claim a row can\n"
            "  make -- it says the address is true of EVERY ROM identity, so the symbolizer may\n"
            "  name it with no identity input. #391 established that claim row by row; an\n"
            "  unreviewed change to the population is how a ROM-specific address would quietly\n"
            "  acquire it.\n"
            "  IF YOUR CHANGE IS INTENTIONAL: update INDEPENDENT_DISPOSITION_COUNTS in\n"
            "  tools/check_addresses_tsv.py to the 'got' numbers above, add a comment there\n"
            "  naming the new row(s), and say in the commit message why each new row is\n"
            "  identity-independent rather than ROM-qualified.\n"
            "  IF IT IS NOT: the row you added is probably ROM-specific -- give it the real\n"
            "  `newworld`/`oldworld` axes instead, and this lock will not fire at all.\n"
            f"  expected {INDEPENDENT_DISPOSITION_COUNTS}, got {disposition_counts}"
        )
    for row in independent:
        provenance = INDEPENDENT_PROVENANCE.get(row["space"])
        if provenance is None or not row["state"].startswith(provenance):
            fail(
                f"independent {row['space']} record {row['address']} lacks its "
                "origin-main #391 domain provenance"
            )

    # These records override #391's domain default. The exception dispatcher is
    # derived from the named 9.0.1 ROM inventory; the remaining instructions are
    # explicitly exact-family v02.13/v02.27 observations in their source rows.
    # Keeping the evidence token here prevents an INDEPENDENT boilerplate string
    # from laundering a source-qualified PC back into address-only lookup.
    source_qualified = {
        ("[0x6806d750,0x6806d7fc]", "DR/68LC040 shared 68k exception dispatcher"):
            ("v02.27/9.0.1", "rom901_inventory.bin"),
        ("[0x6806d7cc,0x6806d7e0]", "DR/68LC040 shared 68k exception dispatcher"):
            ("v02.27/9.0.1", "rom901_inventory.bin"),
        ("0x6806e8c4", "exact v02.13 KCall#1 twui site"):
            ("v02.13", "Exact ROM static"),
        ("0x6806e19c", "conditional linked native call / slot-1 RunAlternateContext route (v02.27)"):
            ("v02.27", "bnel cr2,e8c4"),
        ("0x6806e8c4", "conditional linked native call / slot-1 RunAlternateContext route (v02.27)"):
            ("v02.27", "bnel cr2,e8c4"),
        ("0x6806e1a0", "conditional linked native call / slot-1 RunAlternateContext route (v02.27)"):
            ("v02.27", "bnel cr2,e8c4"),
    }
    for source_row in V0227_SHORTHAND_SOURCE_ROWS.values():
        for address in source_row["addresses"]:
            source_qualified[(address, source_row["name"])] = (
                "v02.27", source_row["evidence"]
            )
    for (address, name), (version, evidence) in source_qualified.items():
        found = matches(rows, address=address, name=name)
        if len(found) != 1:
            fail(f"audited source-qualified record missing or duplicated: {address} {name}")
        row = found[0]
        if (row["rom_format"], row["rom_path"]) != ("newworld", "newworld"):
            fail(f"source-qualified record exposed as identity-independent: {address} {name}")
        if version not in row["state"] or "cross-family applicability unverified" not in row["state"]:
            fail(f"source-qualified record lost exact-family limitation: {address} {name}")
        if evidence not in row["meaning"]:
            fail(f"source-qualified record lost origin-main evidence: {address} {name}")

    reset = matches(rows, address="0x00000000", name="[0] 68k reset SSP")
    if len(reset) != 1 or "0x00100000" not in reset[0]["meaning"] or reset[0]["reading_tool"] != "NS_PROBE_PC":
        fail("the sampled [0] reset-SSP semantic record is missing or conflated")
    if matches(rows, address="0x00001000", name="USB OHCI aperture (OURS) [SUPERSEDED]"):
        fail("OHCI struct offset 0x1000 was emitted as an address")
    if not matches(rows, address="0xf3031000", name="USB OHCI aperture (OURS) [SUPERSEDED]"):
        fail("computed OHCI aperture 0xF3030000+0x1000 is missing")
    if not matches(rows, address="[0x68000000,0x68100000)", name="arena emulator window"):
        fail("arena window must preserve its half-open endpoint")
    if not matches(rows, address="[0x68fb0000,0x69010000)", name="forge KernelMemory"):
        fail("forge KernelMemory must preserve its half-open endpoint")
    if not matches(rows, address="[0x6806d750,0x6806d7fc]", name="DR/68LC040 shared 68k exception dispatcher"):
        fail("inclusive exception-dispatch range is missing")
    if not matches(rows, address="[0x5019cf80,0x5019d0ff]"):
        fail("ATA wildcard band was not preserved as an ordered inclusive range")
    required_ranges = {
        ("[0x00200000,0x00210260)", "TrampolineLoader executable ELF text"),
        ("[0x00211000,0x00212000)", "Open Firmware shim executable range"),
    }
    for address, name in required_ranges:
        found = matches(rows, address=address, name=name)
        if len(found) != 1 or "half-open" not in found[0]["state"] or "upper endpoint is excluded" not in found[0]["meaning"]:
            fail(f"required executable range {address} lost its endpoint convention")
    variants = matches(rows, address="0x6806e8c4")
    if not any("v02.13" in row["name"] + row["meaning"] + row["state"] for row in variants):
        fail("0x6806e8c4 lost its v02.13-qualified semantic record")
    if not any("v02.27" in row["name"] + row["meaning"] + row["state"] for row in variants):
        fail("0x6806e8c4 lost its distinct v02.27-qualified semantic record")
    if len(variants) < 2:
        fail("0x6806e8c4 qualified duplicate records were conflated")
    engines = {
        "68k interpreter identity string": "0x5036ea00",
        "68k dynamic-recompiler identity string": "0x503782a8",
    }
    for name, address in engines.items():
        found = matches(rows, address=address, name=name)
        if len(found) != 1 or "Engine coverage:" not in found[0]["meaning"] or "Branch scope: all." not in found[0]["meaning"] or "Measured" not in found[0]["state"]:
            fail(f"two-engine coverage record missing for {name}")
    if not any(row["space"] == "trampoline" and "DERIVED:" in row["state"] for row in rows):
        fail("no ROM-extracted Trampoline-derived record exists")
    of_record = matches(rows, address="0x01183000", name="the guest's real NKHWInfo/Hnfo record")
    if len(of_record) != 1 or (of_record[0]["rom_format"], of_record[0]["rom_path"]) != ("newworld", "newworld") or "Trampoline/OF claim" not in of_record[0]["state"]:
        fail("the movable Trampoline/OF-claimed NKHWInfo record lost its derivation or axes")
    newworld_rombase = matches(rows, address="0x50000000", rom_format="newworld", rom_path="newworld")
    oldworld_path_rombase = matches(rows, address="0x50000000", rom_format="newworld", rom_path="oldworld")
    if not newworld_rombase or not oldworld_path_rombase:
        fail("ROMBase does not preserve distinct NewWorld-path and Mac OS ROM 1.1 qualifications")
    sih = matches(rows, address="0x5018792c", name="DriverServicesLib SIH drain")
    if len(sih) != 1:
        fail("required 0x5018792c SIH record is missing or duplicated")
    row = sih[0]
    if (row["space"], row["rom_format"], row["rom_path"]) != ("rom", "newworld", "newworld"):
        fail("0x5018792c has incorrect realm or ROM axes")
    if "v02.27" not in row["meaning"] + row["state"] or "REFUTED" not in row["state"]:
        fail("0x5018792c lost exact identity or terminal-cause qualification")
    extvalid = matches(rows, address="0x00207c74", name="★ ExtValid1 bit 58 setter (case 19) [SUPERSEDED]")
    if len(extvalid) != 1 or "ExtValid1 |= 0x04000000" not in extvalid[0]["meaning"] or extvalid[0]["state"] != "DERIVED: admitted ROM-extracted ELF/component; Refuted (#290)" or extvalid[0]["reading_tool"] != "offline disasm + NS_M18_DEV_USB A/B":
        fail("origin-main line 979 lost meaning/state/reader fidelity")
    done_head = matches(rows, address="0xf3030000", name="#480 native USB HID transport and DoneHead auxiliary-status bit")
    if len(done_head) != 1 or "doneHead | 1" not in done_head[0]["meaning"] or "USB mouse end-to-end VERIFIED" not in done_head[0]["state"] or done_head[0]["reading_tool"] != "OHCI disassembly/spec + device counters + VNC captures":
        fail("origin-main line 1529 lost meaning/state/reader fidelity")
    suspicious_reader_starts = ("= ", "1 for ", "sel, ", "0x00020002")
    if any(row["reading_tool"].startswith(suspicious_reader_starts) for row in rows):
        fail("migration left source meaning in reading_tool (Markdown-pipe split signature)")


def require_pinned_coverage(rows: list[dict[str, str]]) -> None:
    """ROW half of the Task 3 (#1219 W2.1) coverage floor: every pinned address
    still has a point record of its own, and every pinned range still exists.

    This half asserts ROWS, NOT SYMBOLIZER OUTPUT, and on its own it is not
    enough -- the W2.1 final review found eighteen pinned addresses that passed
    this check and produced no usable label. require_pinned_symbolization() is
    the half that asserts what ns_m18_symbolize() actually returns; do not read
    a green result here as evidence that any address still has a name.

    Also does NOT cover: any address outside the pinned set, or the population
    counts INDEPENDENT_DISPOSITION_COUNTS already locks elsewhere."""
    # An address string in TSV form is a point (not a range) iff it matches
    # POINT_RE -- ranges are always bracketed ("[lo,hi)"/"[lo,hi]") -- so simple
    # string membership already proves "a record of its own", not merely
    # membership in some enclosing range.
    point_addresses = {row["address"] for row in rows if POINT_RE.fullmatch(row["address"])}
    missing_points = [addr for addr in PINNED_EXACT_ADDRESSES if addr not in point_addresses]
    if missing_points:
        fail(
            "pre-migration coverage floor lost its own point record for: "
            + ", ".join(missing_points)
            + " (still being covered by an enclosing range does not count -- source: "
            "git show a772b0f49:SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp, "
            "function ns_m18_symbolize)"
        )

    range_bounds: set[tuple[int, int, bool]] = set()
    for row in rows:
        match = RANGE_RE.fullmatch(row["address"])
        if match:
            lo, hi = int(match.group(1), 16), int(match.group(2), 16)
            range_bounds.add((lo, hi, match.group(3) == "]"))
    missing_ranges = [
        f"[{lo:#010x},{hi:#010x}{']' if inclusive else ')'}"
        for lo, hi, inclusive in PINNED_RANGES
        if (lo, hi, inclusive) not in range_bounds
    ]
    if missing_ranges:
        fail(
            "pre-migration coverage floor lost range record(s): " + ", ".join(missing_ranges)
        )


def render_inc(tsv_text: str) -> str:
    delimiter = "NSM18TSV"
    terminator = f"){delimiter}\""
    if terminator in tsv_text:
        fail("TSV collides with generated raw-string delimiter")
    return (
        "// Generated from docs/newworld-boot/addresses.tsv by tools/check_addresses_tsv.py.\n"
        "// Do not edit this file by hand.\n"
        f"static const char kNsM18AddressesTsv[] = R\"{delimiter}({tsv_text}){delimiter}\";\n"
    )


def md(value: str) -> str:
    return value.replace("|", "\\|")


def sample_rows(rows: list[dict[str, str]]) -> list[dict[str, str]]:
    selected: list[dict[str, str]] = []
    shorthand_keys = {
        (address, source_row["name"])
        for source_row in V0227_SHORTHAND_SOURCE_ROWS.values()
        for address in source_row["addresses"]
    }
    for row in rows:
        key = (row["address"], row["name"])
        if key in {
            ("0x00000000", "[0] 68k reset SSP"),
            ("0x00000004", "[4] 68k reset PC vector"),
            ("[0x50007ce0,0x500080b8]", "v02.13 SysError dispatcher, alert handler, and wait loop"),
            ("[0x68000000,0x68100000)", "arena emulator window"),
            ("[0x6806d750,0x6806d7fc]", "DR/68LC040 shared 68k exception dispatcher"),
            ("[0x68fb0000,0x69010000)", "forge KernelMemory"),
            ("0x00206358", "ProductInfo overlay builder"),
            ("[0x00200000,0x00210260)", "TrampolineLoader executable ELF text"),
            ("[0x00211000,0x00212000)", "Open Firmware shim executable range"),
            ("0x5036ea00", "68k interpreter identity string"),
            ("0x503782a8", "68k dynamic-recompiler identity string"),
            ("0xf3031000", "USB OHCI aperture (OURS) [SUPERSEDED]"),
            ("[0x5019cf80,0x5019d0ff]", "KeyLargo ATA AIM load/CSOD/rmve event state-machine (the milestone-5 park)"),
            ("0x50000000", "ROMBase (admitted NewWorld path)"),
            ("0x50000000", "ROMBase (Mac OS ROM 1.1 path)"),
            ("0x5018792c", "DriverServicesLib SIH drain"),
        } or key in shorthand_keys or row["address"] == "0x6806e8c4":
            selected.append(row)
    return selected


def render_sample(rows: list[dict[str, str]]) -> str:
    lines = [
        BEGIN,
        "| Address | Space | Name | Meaning | ROM format | ROM path | State | Owner | Reader |",
        "|---|---|---|---|---|---|---|---|---|",
    ]
    for row in sample_rows(rows):
        lines.append("| " + " | ".join(md(row[field]) for field in FIELDS) + " |")
    lines.append(END)
    lines.append("")
    lines.append("## W3 ownership markers (generated)")
    for row in rows:
        qualified = json.dumps(
            [row[field] for field in ("address", "space", "name", "rom_format", "rom_path", "owning_doc")],
            ensure_ascii=False, separators=(",", ":"),
        )
        encoded = base64.urlsafe_b64encode(qualified.encode("utf-8")).decode("ascii").rstrip("=")
        lines.append(f"<!-- W3:OWNER fact=ADDRESS-CODEX key=address:{encoded} -->")
    return "\n".join(lines)


def update_manual(rows: list[dict[str, str]], write: bool) -> None:
    current = MANUAL.read_text(encoding="utf-8")
    # The archive generator rebuilt the entire introduction. Preserve manual
    # identity qualifications: numeric lookup is not live heap authentication.
    suffix_marker = "## Preserved refuted hypotheses"
    owner_header = "## W3 ownership markers (generated)"
    for marker in (BEGIN, END, owner_header, suffix_marker):
        if current.count(marker) != 1:
            fail(f"manual needs exactly one {marker!r}")
    start = current.index(BEGIN)
    end = current.index(END) + len(END)
    owners = current.index(owner_header)
    stop = current.index(suffix_marker)
    if not start < end < owners < stop:
        fail("manual generated section boundaries are out of order")
    if current[end:owners].strip():
        fail("unexpected prose between generated sample and owners; refusing to overwrite")
    owner_lines = current[owners + len(owner_header):stop].splitlines()
    if any(line.strip() and not re.fullmatch(
            r"<!-- W3:OWNER fact=ADDRESS-CODEX key=address:[A-Za-z0-9_-]+ -->", line)
           for line in owner_lines):
        fail("unexpected prose in generated owners; refusing to overwrite")
    expected = current[:start] + render_sample(rows) + "\n\n" + current[stop:]
    if write:
        MANUAL.write_text(expected, encoding="utf-8")
        return
    if current != expected:
        fail("ADDRESS-CODEX.md generated view is stale (run checker with --write-generated)")


def exercise_consumer() -> None:
    compiler = shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
    if compiler is None:
        fail("no C++ compiler available for consumer-path test")
    # `--batch a b c...` prints one "<arg>\t<label|(null)>" line per address so the
    # 50-entry PINNED_SYMBOLIZATION floor costs one process instead of fifty. The
    # single-argument form keeps its exit-code contract (0 = named, 3 = NULL),
    # which the malformed-input and row-order cases below rely on.
    harness = r'''#include "ns_m18_address_records.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    if (argc > 1 && std::string(argv[1]) == "--batch") {
        for (int i = 2; i < argc; ++i) {
            const char *name = ns_m18_symbolize_address(
                (uint32_t)strtoul(argv[i], 0, 0));
            printf("%s\t%s\n", argv[i], name ? name : "(null)");
        }
        return 0;
    }
    unsigned long value = argc > 1 ? strtoul(argv[1], 0, 0) : 0x0000016aUL;
    const char *name = ns_m18_symbolize_address((uint32_t)value);
    if (name) puts(name);
    return name ? 0 : 3;
}
'''
    env = os.environ.copy()
    env.pop("NS_M18_ADDRESS_TSV", None)
    with tempfile.TemporaryDirectory(prefix="address-tsv-check-") as directory:
        tmp = Path(directory)
        source, binary = tmp / "consumer.cpp", tmp / "consumer"
        source.write_text(harness, encoding="utf-8")
        build = subprocess.run(
            [compiler, "-std=c++11", "-I", str(HEADER.parent), str(source), "-o", str(binary)],
            text=True, capture_output=True, timeout=120,
        )
        if build.returncode:
            fail("consumer harness did not compile:\n" + build.stderr)
        normal = subprocess.run([str(binary)], env=env, text=True, capture_output=True, timeout=30)
        if normal.returncode or normal.stdout.strip() != "Ticks":
            fail("embedded consumer path did not symbolize an identity-independent record")

        # OUTPUT half of the coverage floor. This runs the REAL resolver, not a
        # model of it, over every address the pre-migration ns_m18_symbolize()
        # could name. See PINNED_SYMBOLIZATION for why row presence was not enough.
        batch = subprocess.run(
            [str(binary), "--batch"] + [address for address, _, _ in PINNED_SYMBOLIZATION],
            env=env, text=True, capture_output=True, timeout=120,
        )
        if batch.returncode:
            fail("pinned-symbolization batch did not run:\n" + batch.stderr)
        produced = dict(
            line.split("\t", 1) for line in batch.stdout.splitlines() if "\t" in line
        )
        regressions = [
            f"{address}: pre-migration {pre!r}, expected {expected!r}, got "
            f"{produced.get(address, '<no output>')!r}"
            for address, pre, expected in PINNED_SYMBOLIZATION
            if produced.get(address) != expected
        ]
        if regressions:
            fail(
                "ns_m18_symbolize() no longer returns the pinned label for "
                f"{len(regressions)} of {len(PINNED_SYMBOLIZATION)} pre-migration symbols:\n  "
                + "\n  ".join(regressions)
                + "\n  A NULL or '[ambiguous address record]' here is a DIAGNOSTIC "
                "REGRESSION: a boot investigator reading NS_PROBE_PC output sees a bare "
                "hex address where the pre-migration build printed a name.\n"
                "  Pre-migration source: git show "
                "a772b0f49:SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp, function "
                "ns_m18_symbolize.\n"
                "  If a label was RENAMED on purpose, edit that row's `name` in "
                "docs/newworld-boot/addresses.tsv and the third column of "
                "PINNED_SYMBOLIZATION in tools/check_addresses_tsv.py together.\n"
                "  If it went NULL or ambiguous, the row lost its point record, its "
                "identity axes changed, or another record now collides at that address -- "
                "see ns_m18_symbolize_address() in "
                "SheepShaver/src/kpx_cpu/src/cpu/ppc/ns_m18_address_records.h for how "
                "co-located records are resolved and how PRIMARY-SYMBOL designates one."
            )
        # #1394: the post-freeze thunk row existed only in the TSV, with enums
        # the real parser rejects. Verify the regenerated embedding reaches it.
        thunk = subprocess.run([str(binary), "0x5058ffc8"], env=env, text=True, capture_output=True, timeout=30)
        if thunk.returncode or thunk.stdout.strip() != "VideoDoDriverIO native thunk (native_op[NATIVE_VIDEO_DO_DRIVER_IO].func)":
            fail("source-derived VideoDoDriverIO thunk missing from generated consumer")
        independent_mapping = subprocess.run(
            [str(binary), "0x68000000"], env=env, text=True, capture_output=True, timeout=30,
        )
        if independent_mapping.returncode or independent_mapping.stdout.strip() != "arena emulator window":
            fail("genuine emulator-defined independent mapping did not symbolize")
        # Genuine ambiguity survives: two equally narrow records at 0x6806e8c4
        # name DIFFERENT things (the v02.13 twui site and the v02.27 RAC route)
        # and neither is designated PRIMARY-SYMBOL, so no address-only answer is
        # safe. Contrast 0x50000000, where two records under mutually exclusive
        # ROM paths both name ROMBase -- the identity cannot change the answer,
        # so the shared base name is emitted rather than a refusal.
        ambiguous = subprocess.run([str(binary), "0x6806e8c4"], env=env, text=True, capture_output=True, timeout=30)
        if ambiguous.returncode or ambiguous.stdout.strip() != "[ambiguous address record]":
            fail("equally specific records naming different things must stay ambiguous")
        agreeing = subprocess.run([str(binary), "0x50000000"], env=env, text=True, capture_output=True, timeout=30)
        if agreeing.returncode or agreeing.stdout.strip() != "ROMBase":
            fail("co-located records that agree on the entity must resolve to their shared name")
        # A sole ROM-qualified record IS named now (#1219 W2.1 final review, C1).
        # Refusing to name it is what stripped every 0x5000xxxx boot milestone
        # out of probe output while the row-presence floor stayed green.
        qualified = subprocess.run([str(binary), "0x5018792c"], env=env, text=True, capture_output=True, timeout=30)
        if qualified.returncode or qualified.stdout.strip() != "DriverServicesLib SIH drain":
            fail("sole ROM-qualified record was not named by the address-only consumer")
        source_qualified_results = {
            "0x6806d750": (0, "DR/68LC040 shared 68k exception dispatcher"),
            "0x6806d7cc": (0, "DR/68LC040 shared 68k exception dispatcher"),
            "0x6806e1a0": (0, "[ambiguous address record]"),
            "0x6806e19c": (0, "conditional linked native call / slot-1 RunAlternateContext route (v02.27)"),
            "0x6806e8c4": (0, "[ambiguous address record]"),
        }
        for address, expected in source_qualified_results.items():
            result = subprocess.run([str(binary), address], env=env, text=True, capture_output=True, timeout=30)
            actual = (result.returncode, result.stdout.strip())
            if actual != expected:
                fail(
                    f"source-qualified address {address} changed its address-only answer: "
                    f"expected {expected}, got {actual}"
                )
        shorthand_addresses = {
            address
            for source_row in V0227_SHORTHAND_SOURCE_ROWS.values()
            for address in source_row["addresses"]
        }
        for address in sorted(shorthand_addresses):
            result = subprocess.run([str(binary), address], env=env, text=True, capture_output=True, timeout=30)
            if result.stdout.strip() == "arena emulator window":
                fail(f"source shorthand member {address} emitted the generic independent arena label")
        upper = subprocess.run([str(binary), "0x68100000"], env=env, text=True, capture_output=True, timeout=30)
        if upper.returncode == 0 and upper.stdout.strip() == "arena emulator window":
            fail("consumer widened the half-open arena range")

        header = "\t".join(FIELDS) + "\n"
        good = "\t".join([
            "0x00000001", "low_memory", "one", "semantic point", "independent",
            "independent", "INDEPENDENT: source-defined", "docs/newworld-boot/ADDRESS-CODEX.md",
            "offline",
        ])
        bad_cases = {
            "missing": None,
            "bad-enum": header + good.replace("\tindependent\tindependent\t", "\tfilesystem\tindependent\t") + "\n",
            "reversed": header + good.replace("0x00000001", "[0x00000002,0x00000001]") + "\n",
            "empty-half-open": header + good.replace("0x00000001", "[0x00000001,0x00000001)") + "\n",
            "partial": header + good + "\n" + good.replace("0x00000001", "0x1") + "\n",
            "bad-space": header + good.replace("\tlow_memory\t", "\tfilesystem\t") + "\n",
            "unqualified-rom": header + good.replace("\tlow_memory\t", "\trom\t").replace("INDEPENDENT: source-defined", "Live") + "\n",
            "unbacked-independent": header + good.replace("INDEPENDENT: source-defined", "Live") + "\n",
            "semantic-duplicate": header + good + "\n" + good + "\n",
        }
        for label, content in bad_cases.items():
            candidate = tmp / f"{label}.tsv"
            if content is not None:
                candidate.write_text(content, encoding="utf-8")
            case_env = env | {"NS_M18_ADDRESS_TSV": str(candidate)}
            result = subprocess.run([str(binary), "0x1"], env=case_env, text=True, capture_output=True, timeout=30)
            if result.returncode == 0 or "[ADDRESS-TSV] FATAL" not in result.stderr:
                fail(f"consumer did not fail loudly for {label} TSV input")

        reversed_tsv = tmp / "reversed.tsv"
        source_lines = TSV.read_text(encoding="utf-8").splitlines()
        reversed_tsv.write_text(source_lines[0] + "\n" + "\n".join(reversed(source_lines[1:])) + "\n", encoding="utf-8")
        reverse_env = env | {"NS_M18_ADDRESS_TSV": str(reversed_tsv)}
        row_order_addresses = {
            "0x0000016a", "0x68000000", "0x6806d750", "0x6806d7cc", "0x6806e14c",
            "0x6806e190", "0x6806e1a0", "0x6806e19c", "0x6806e8c4", "0x6806e1f4",
            "0x6806e228", "0x50000000", "0x5018792c", "0x68100000",
        }
        row_order_addresses.update(
            address
            for source_row in V0227_SHORTHAND_SOURCE_ROWS.values()
            for address in source_row["addresses"]
        )
        for address in sorted(row_order_addresses):
            forward = subprocess.run([str(binary), address], env=env, text=True, capture_output=True, timeout=30)
            reverse = subprocess.run([str(binary), address], env=reverse_env, text=True, capture_output=True, timeout=30)
            if (forward.returncode, forward.stdout) != (reverse.returncode, reverse.stdout):
                fail(f"consumer result for {address} depends on TSV row order")

        overlap = tmp / "overlap.tsv"
        overlap.write_text(header + "\n".join([
            good.replace("0x00000001", "[0x00000000,0x00000010)").replace("\tindependent\tindependent\t", "\tnewworld\tnewworld\t").replace("INDEPENDENT: source-defined", "DERIVED: NewWorld scope"),
            good.replace("0x00000001", "0x00000001").replace("\tone\t", "\toldworld point\t").replace("\tindependent\tindependent\t", "\tnewworld\toldworld\t").replace("INDEPENDENT: source-defined", "DERIVED: OldWorld path scope"),
        ]) + "\n", encoding="utf-8")
        overlap_env = env | {"NS_M18_ADDRESS_TSV": str(overlap)}
        overlap_result = subprocess.run([str(binary), "0x1"], env=overlap_env, text=True, capture_output=True, timeout=30)
        if overlap_result.returncode or overlap_result.stdout.strip() != "[ambiguous address record]":
            fail("incompatible overlapping qualifications were resolved by narrowest-match selection")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--write-generated", action="store_true")
    args = parser.parse_args()
    try:
        text, rows = load_records()
        # Coverage floor first: a dropped pinned row usually also perturbs the
        # #391 disposition-count lock below, and that message names a population
        # delta, not the address. Naming the address is the more actionable
        # failure, so it must win the race to fail() when both would fire.
        require_pinned_coverage(rows)
        require_semantics(rows)
        generated_inc = render_inc(text)
        if args.write_generated:
            INC.write_text(generated_inc, encoding="utf-8")
            update_manual(rows, write=True)
        else:
            try:
                actual_inc = INC.read_text(encoding="utf-8")
            except OSError as exc:
                fail(f"cannot read generated consumer data: {exc}")
            if actual_inc != generated_inc:
                fail("ns_m18_addresses.inc is stale (run checker with --write-generated)")
            update_manual(rows, write=False)
            cpp = CPP.read_text(encoding="utf-8")
            if '#include "ns_m18_address_records.h"' not in cpp or "fallbacks[]" in cpp:
                fail("ppc-cpu-observers.cpp is not using the sole strict TSV consumer")
            exercise_consumer()
        if args.write_generated:
            print(f"OK: {len(rows)} semantic address records; generated files written; "
                  "C++ consumer NOT verified (run without --write-generated)")
        else:
            print(f"OK: {len(rows)} semantic address records; generated view and C++ consumer verified")
        return 0
    except Failure as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
