#!/usr/bin/env python3
"""Maintain a source-derived diagnostic-control snapshot and Markdown view.

The source scanner is deliberately conservative. A control may be read directly by
getenv/MachineEnvFlag/MachineEnvString, through the graduated MachineFrontierGate,
through a helper taking a name, or through a macro/constant passed to one of those
readers. Consequently the inventory conservatively discovers every complete NS_*
string literal in production source (including catalog entries and asset
constants), then prefers a direct reader location when one exists. Comments
are removed before scanning so prose cannot create a fake control. This is a
source-name coverage check, not proof that every discovered name is a live
control or that its record semantics have been audited.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

INDEX = Path("SheepShaver/docs/DIAGNOSTIC-INDEX.md")
DIAGNOSTICS = Path("SheepShaver/docs/DIAGNOSTICS.md")
RECORDS = Path("SheepShaver/docs/diagnostics/instruments.yaml")
# "purpose" is the human documentation column: what the control is FOR, in one cell.
# It is deliberately NOT one of the semantic fields below.  The semantic fields are
# assertions audited against shipping source and hashed into the reviewed snapshot;
# "purpose" is prose carried forward verbatim from the pre-W2.2 catalogue
# (docs/archive/2026-09/DIAGNOSTIC-INDEX-pre-w22.md) so that converting a document into
# records cannot quietly strip a documented variable down to a bare name.  That is the
# failure this column exists to prevent: the sibling W2.1 migration kept every row and
# lost the documentation in them, and its coverage assertion passed because it checked
# row presence rather than what the consumer emits.  tools/check_diagnostic_doc_parity.py
# now asserts this column reaches the generated view for every baseline-documented name.
#
# "source_anchor" (was "source_file:line" until #2033) names WHERE the control lives
# without a line number: ``path`` or ``path:symbol``.  See SOURCE ANCHORS below.
FIELDS = (
    "name", "source_anchor", "purpose", "default", "off_state",
    "couples_behaviour", "output_marker",
    "output_marker_source_file", "lane_visibility",
    "blind_to", "issue", "added", "superseded_by", "receipt",
)
SEMANTIC_FIELDS = FIELDS[3:]
AUDITED_UNKNOWN = "unknown after source/manual audit"
AUDITED_NONE = "none found in source/manual audit"

# These are optional, source/manual-audited declarations.  They describe what an
# instrument says when its control is off, and whether enabling that control can
# alter guest behaviour.  Null remains the honest value for the un-audited legacy
# catalogue; this narrow vocabulary prevents an arbitrary prose label from looking
# like a reviewed state.
OFF_STATES = frozenset({
    "absent-line", "printed-zero", "printed-with-status", "receipt-only",
})
COUPLES_BEHAVIOUR = frozenset({"true", "false"})
OPTIONAL_METADATA_FIELDS = frozenset({"off_state", "couples_behaviour"})

# This digest is the reviewed W2.2 semantic snapshot, not a claim that source
# semantics can be derived universally.  It is deliberately independent of the
# editable records/view pair: changing an audited value and regenerating the
# view must still fail until a new source/manual audit explicitly updates this
# constant.  Deferred cells and newly discovered source names are not hashed.
AUDITED_VALUES_SHA256 = "de5b87bd2c6169e54f796354ead854ea97a1eee2837df464c6748862e30eb52f"

# The compatibility alias's active resolution reader was part of the corrected
# W2.2 audit.  Keep this owner pinned separately from dynamic source-name
# discovery so moving the record back to the stale fingerprint-only occurrence
# cannot be legitimized by regenerating the view.
# 2026-09-10 merge of diag/1151-frontier-20260907 into main.  Eight of these ten pins moved and
# each move was checked by hand against the reader it names; the two KINDS of move are different
# and are recorded separately, because only the first kind is bookkeeping.
#
#   (a) LINE SHIFT, SAME READER.  NS_NK_DELIVER_DEBUG, NS_NK_PROBE_{DELIVER,HANDLER,SKIP},
#       NS_NK_REGPROBE_PC and NS_MMIO_SPAN_CENSUS still resolve at the same call in the same
#       file; the frontier inserted unrelated code above them.  Re-pinned to the new line.
#
#   (b) OWNERSHIP MOVED FILES -- NS_MMIO_SPAN_FAST and NS_MMIO_SPAN_HULL.  Their real resolvers
#       are still mmio_bus.cpp:476 and :180.  What changed is that the frontier added a second
#       direct reader -- a `[NATIVE-CACHE-CONFIG]` receipt printf in the native-cache test
#       fixture, sheepshaver_glue.cpp:13006-13007 -- and `scan()` awards the evidence location to
#       the FIRST direct reader in `git ls-files` order, where `kpx_cpu/` sorts before `machine/`.
#       So a diagnostic printf now owns the record.  This pin cannot outvote that: the generated-
#       view checker requires the record to equal BOTH this constant and `scan()`'s answer, so a
#       pin that disagrees with `scan()` is un-satisfiable rather than authoritative.  Re-pinned
#       to the scanned location to keep the gate honest about what it actually enforces, and
#       flagged here so the next reader knows the owning resolver is still in mmio_bus.cpp.
#
# #2033: the only reader of this table is the archived
# docs/archive/2026-09-freeze/tools/check_generated_views.py, which no live gate runs.  The
# line numbers below are therefore historical (they date from 2026-09-10) and are NOT
# compared with the records, whose `source_anchor` no longer carries a line at all.  Kept
# verbatim as the audit trail the comment above describes; do not re-pin it.
AUDITED_SOURCE_LOCATIONS = {
    "NS_NW_TRAMPOLINE": "SheepShaver/src/machine/machine_profile.cpp:407",
    "NS_NK_DELIVER_DEBUG": "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp:903",
    "NS_NK_PROBE_DELIVER": "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp:830",
    "NS_NK_PROBE_HANDLER": "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp:834",
    "NS_NK_PROBE_SKIP": "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp:856",
    "NS_NK_REGPROBE_PC": "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp:32718",
    # #1252: SheepExcSyscallShim/SheepExcProgramShim gained a resolved_entry
    # parameter (+ its explaining comment) earlier in sheepshaver_glue.cpp,
    # a net +15 lines that shifted every later line number in the file,
    # these two included.
    "NS_MMIO_SPAN_HULL": "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp:13022",
    "NS_MMIO_SPAN_FAST": "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp:13021",
    "NS_MMIO_SPAN_CENSUS": "SheepShaver/src/kpx_cpu/guest_data_mmu_live.cpp:166",
    "NS_MMIO_SPAN_MIXED_TRACE": "SheepShaver/src/machine/mmio_bus.cpp:494",
}

# This is intentionally a partial audit.  A name is listed only when the current
# source or the retained DIAGNOSTICS.md manual establishes the corresponding
# column; all other columns remain null and are not assertions.  Keeping this
# contract in code gives the generated-view checker a negative mutation test:
# deleting a known value cannot turn a reviewed fact back into an unaudited null.
AUDITED_FIELDS: dict[str, frozenset[str]] = {
    "NS_M18_DEC_60HZ": frozenset({"default", "output_marker"}),
    "NS_M18_DEC_DELIVER_OFF": frozenset({"default", "output_marker"}),
    "NS_M18_IRQ_TRACE": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_M18_MMIO_PC_TRACE": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_MMIO_SPAN_CENSUS": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_MMIO_SPAN_FAST": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_MMIO_SPAN_HULL": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_MMIO_SPAN_MIXED_TRACE": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_M18_MMU_LOG": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_M18_HTAB_FAULT": frozenset({
        "default", "off_state", "couples_behaviour", "output_marker",
        "output_marker_source_file", "lane_visibility", "blind_to", "issue", "receipt",
    }),
    "NS_M18_PC68K_SAMPLE": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_M18_PC_SAMPLE": frozenset({"default", "output_marker"}),
    "NS_M18_SNAPSHOT_AT": frozenset({"default", "output_marker", "blind_to"}),
    "NS_M18_TICK_DRIVE": frozenset({"default", "output_marker", "blind_to"}),
    "NS_M18_TICK_SUSTAIN": frozenset({"default", "output_marker", "blind_to"}),
    "NS_M18_TRACEBUF_LINES": frozenset({"default", "output_marker", "blind_to"}),
    "NS_M18_TRACEBUF_MODE": frozenset({"default", "output_marker", "blind_to"}),
    "NS_M18_TRACEDB": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_M18_TRACEDB_JIT": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_M18_TRACEDB_REGIONS": frozenset({"default", "output_marker", "blind_to"}),
    "NS_NW_HOSTIRQ_EDGE_TRACE": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_NW_IRQ_CONSUME": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_BOOT_STALL_SECS": frozenset({"default", "output_marker", "blind_to"}),
    "NS_CUDA_TRACE": frozenset({"default", "output_marker"}),
    "NS_DEC_PROBE": frozenset({"default", "output_marker"}),
    "NS_DEC_WRITE_TRACE": frozenset({"default", "output_marker"}),
    "NS_DIAG_RFI_PROBE": frozenset({"default", "output_marker", "blind_to"}),
    "NS_DR_R24_ALLOC_SNAPSHOT": frozenset({"default", "output_marker", "blind_to"}),
    "NS_DR_R24_RING": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue", "receipt"}),
    "NS_DR_R24_START_PC": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_DR_R24_STREAM": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue", "receipt"}),
    "NS_DUMP_LOWMEM": frozenset({"default", "output_marker"}),
    "NS_DUMP_ROM": frozenset({"default", "output_marker"}),
    "NS_GUEST_INSTRUCTION_A64": frozenset({"default", "blind_to"}),
    "NS_GUEST_INSTRUCTION_A64_TRACE_PCS": frozenset({"default", "output_marker", "blind_to", "receipt"}),
    "NS_GUEST_INSTRUCTION_MMU": frozenset({"default", "blind_to"}),
    "NS_INTERP_RING": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "receipt"}),
    "NS_JIT_DEBUG_PC": frozenset({"default", "output_marker", "receipt"}),
    "NS_JIT_DIAG_LOG": frozenset({"default", "output_marker", "blind_to"}),
    "NS_JIT_DUMP_ARM64": frozenset({"default", "output_marker"}),
    "NS_JIT_INTERP_RANGE": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "receipt"}),
    "NS_JIT_MEMDUMP": frozenset({"default", "output_marker"}),
    "NS_JIT_MEMDUMP_AT": frozenset({"default", "output_marker"}),
    "NS_JIT_MEMDUMP_PATH": frozenset({"default", "output_marker"}),
    "NS_JIT_NO_CHAIN": frozenset({"default", "blind_to", "issue"}),
    "NS_JIT_NO_ROM": frozenset({"default", "blind_to"}),
    "NS_JIT_PROFILE": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_JIT_VERIFY": frozenset({"default", "output_marker", "blind_to"}),
    "NS_JIT_VERIFY_PC": frozenset({"default", "blind_to"}),
    "NS_JIT_WATCH_ADDR": frozenset({"default", "output_marker", "blind_to"}),
    "NS_LOG_FIRST_BLOCKS": frozenset({"default", "output_marker"}),
    "NS_LOG_ILLEGAL": frozenset({"default", "output_marker"}),
    "NS_M18_BOOT_LADDER": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "receipt"}),
    "NS_M18_C5_FETCH": frozenset({"default", "output_marker", "blind_to", "receipt"}),
    "NS_M18_C5_PTCH": frozenset({"default", "output_marker", "blind_to", "receipt"}),
    "NS_M18_DECODE_TRACE": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue", "added", "receipt"}),
    "NS_M18_FIRST_INTERP_SHADOW_SCALAR_LOAD": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "receipt"}),
    "NS_M18_FRAME_WATCH": frozenset({"default", "output_marker", "blind_to", "receipt"}),
    "NS_M18_FRAME_WATCH_TOP": frozenset({"output_marker", "blind_to", "issue", "receipt"}),
    "NS_M18_PAGED_READ": frozenset({"default", "output_marker", "blind_to", "issue", "added"}),
    "NS_M18_REACH": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue", "added", "receipt"}),
    "NS_M18_STEP_TRACE": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue", "added"}),
    "NS_M18_TRACE_68K": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue", "added"}),
    "NS_M18_TRACE_68K_PC": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_M18_VM_ACTIVATION_LEDGER": frozenset({"default", "output_marker", "blind_to", "receipt"}),
    "NS_M18_VM_POSTPUBLISH_RECEIPT": frozenset({"default", "blind_to", "receipt"}),
    "NS_PROBE_68K": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue"}),
    "NS_PROBE_PC": frozenset({"default", "output_marker", "lane_visibility", "blind_to", "issue"}),
    "NS_TERM_DUMP": frozenset({"default", "output_marker", "blind_to", "receipt"}),
    "NS_TIME_SCALE": frozenset({"default", "blind_to"}),
    "NS_DUMP_TRAP_BYTES": frozenset({"default", "output_marker"}),
    "NS_EMULOP_COUNTS": frozenset({"default", "output_marker"}),
    "NS_EMULOP_TRACE": frozenset({"default", "output_marker"}),
    "NS_EXC_BARE": frozenset({"default", "output_marker"}),
    "NS_EXC_ENTRY": frozenset({"default", "output_marker"}),
    "NS_EXC_SC": frozenset({"default", "output_marker"}),
    "NS_INPUT_MOTION_TRACE": frozenset({"default", "output_marker", "blind_to"}),
    "NS_JIT_TRACE_RING": frozenset({"default", "output_marker"}),
    "NS_M18_ADB_HLE_TRACE": frozenset({"default", "output_marker", "issue"}),
    "NS_M18_ATA_ACCEPT": frozenset({"default", "output_marker", "blind_to"}),
    "NS_M18_ATA_IMAGE": frozenset({"default"}),
    "NS_M18_ATA_TRACE": frozenset({"default", "output_marker"}),
    "NS_M18_ATAPI_DEVICE": frozenset({"default", "output_marker"}),
    "NS_M18_ATAPI_IMAGE": frozenset({"default"}),
    "NS_M18_ATAPI_KIND": frozenset({"default"}),
    "NS_M18_DEV_ATA": frozenset({"default", "output_marker"}),
    "NS_M18_DISK_ISO": frozenset({"default", "output_marker"}),
    "NS_M18_DISK_SERVE": frozenset({"default", "output_marker"}),
    "NS_M18_MMU_S1": frozenset({"default", "output_marker", "blind_to"}),
    "NS_M18_NK_TRACE": frozenset({"default", "output_marker"}),
    "NS_M18_PML_FLAT_PHYS_READER": frozenset({"default", "output_marker"}),
    "NS_M18_PML_IDENTITY_PAGE_CACHE": frozenset({"default", "output_marker"}),
    "NS_M18_PML_IDENTITY_PAGE_PROFILE": frozenset({"default", "output_marker"}),
    "NS_NK_DELIVER_DEBUG": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_NK_PROBE_DELIVER": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_NK_PROBE_HANDLER": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_NK_PROBE_SKIP": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_NK_REGPROBE_PC": frozenset({"default", "output_marker", "lane_visibility", "blind_to"}),
    "NS_PML_VERIFY_IDENTITY": frozenset({"default", "output_marker"}),
    "NS_S1_BENCH_VMACCESS": frozenset({"default", "output_marker"}),
    "NS_SEED_MEM": frozenset({"default", "output_marker"}),
    "NS_SYNTH_DEC": frozenset({"default", "output_marker"}),
    "NS_UI_DUMP_DIR": frozenset({"default"}),
    "NS_NW_TRAMPOLINE": frozenset({"default", "output_marker", "superseded_by"}),
}

# These deferred metadata cells are deliberately part of the production contract:
# W2.2 records must not acquire invented issue/receipt history merely because the
# generated view is regenerated.  Keep this separate from AUDITED_FIELDS so the
# semantic digest remains scoped to authorized non-null values.
REQUIRED_NULL_FIELDS: dict[str, frozenset[str]] = {
    name: frozenset({"issue", "added", "superseded_by", "receipt"})
    for name in (
        "NS_MMIO_SPAN_HULL", "NS_MMIO_SPAN_FAST",
        "NS_MMIO_SPAN_CENSUS", "NS_MMIO_SPAN_MIXED_TRACE",
    )
}

# Complete names only: prefix fragments such as "NS_M18_" are not controls.
NAME = rb"NS_[A-Z0-9_]*[A-Z0-9]"
LITERAL = re.compile(rb'"(' + NAME + rb')"')
READERS = re.compile(
    rb'(?:getenv|MachineEnvFlag|MachineEnvString|MachineFrontierGate|input_flag)\s*\(\s*'
    rb'(?:inputs\s*,\s*)?"('
    + NAME + rb')"'
)
DIRECT_READERS = READERS
IN_SCOPE = ("SheepShaver/src/", "shared/")
OUT_OF_SCOPE = ("SheepShaver/src/machine/test_", "/tests/", "_test.cpp", "_test.h")


def in_scope(path: str) -> bool:
    return path.startswith(IN_SCOPE) and not any(part in path for part in OUT_OF_SCOPE)


def repo_root() -> Path:
    out = subprocess.run(["git", "rev-parse", "--show-toplevel"], capture_output=True,
                         text=True, check=True, timeout=60)
    return Path(out.stdout.strip())


def tracked_files(root: Path) -> list[str]:
    out = subprocess.run(["git", "ls-files", "-z", "--", *IN_SCOPE], cwd=root,
                         capture_output=True, check=True, timeout=60)
    return [item.decode("utf8", "surrogateescape") for item in out.stdout.split(b"\0") if item]


def _comments_removed(data: bytes) -> bytes:
    """Blank C/C++ comments while retaining quoted strings and newlines."""
    out = bytearray(data)
    i = 0
    quote: int | None = None
    while i < len(data):
        ch = data[i]
        if quote is not None:
            if ch == 0x5c:  # escaped byte in a quoted C string
                i += 2
                continue
            if ch == quote:
                quote = None
            i += 1
            continue
        if ch in (0x22, 0x27):
            quote = ch
            i += 1
            continue
        if ch == 0x2f and i + 1 < len(data) and data[i + 1] in (0x2f, 0x2a):
            block = data[i + 1] == 0x2a
            out[i] = out[i + 1] = 0x20
            i += 2
            while i < len(data):
                if block and data[i] == 0x2a and i + 1 < len(data) and data[i + 1] == 0x2f:
                    out[i] = out[i + 1] = 0x20
                    i += 2
                    break
                if not block and data[i] == 0x0a:
                    break
                if data[i] != 0x0a:
                    out[i] = 0x20
                i += 1
            continue
        i += 1
    return bytes(out)


def scan(root: Path) -> dict[str, tuple[str, int]]:
    """Return production NS_* controls and their best source-evidence locations.

    All literals form the conservative coverage set. Direct literal reads replace a
    macro/catalog/helper location, while indirect literals retain the location at which
    source supplies the name. This covers all four W2.2 read forms without a fixed count.
    """
    found: dict[str, tuple[str, int]] = {}
    direct: dict[str, tuple[str, int]] = {}
    for rel in tracked_files(root):
        if not in_scope(rel):
            continue
        try:
            data = _comments_removed((root / rel).read_bytes())
        except OSError:
            continue
        for lineno, raw in enumerate(data.split(b"\n"), start=1):
            for match in LITERAL.finditer(raw):
                found.setdefault(match.group(1).decode(), (rel, lineno))
            for match in DIRECT_READERS.finditer(raw):
                direct.setdefault(match.group(1).decode(), (rel, lineno))
    found.update(direct)
    return found


def documented(root: Path) -> set[str]:
    """Names in the generated catalogue and its source records."""
    text = ""
    for doc in (INDEX, RECORDS):
        path = root / doc
        if path.exists():
            text += path.read_text(encoding="utf8", errors="replace")
    return set(re.findall(r"\bNS_[A-Z0-9_]*[A-Z0-9]\b", text))


EXACT_BRACKETED_MARKER = re.compile(r"^`?(\[[A-Z][A-Z0-9_-]*\])`?$")
PRINTER_CALL = re.compile(r"\b(?:f?printf|puts|log|add)\s*\(")

# ---------------------------------------------------------------------------------------------
# SOURCE ANCHORS (#2033)
#
# WHY (technical).  Records used to pin `path:LINE` for the control's reader and for its
# printer.  Line numbers in ppc-cpu.cpp / ppc-jit.cpp / main_unix.cpp move on almost every
# PR, so every PR that inserted code above a printer had to re-pin dozens to hundreds of
# records, and two such PRs then conflicted in instruments.yaml and the generated
# DIAGNOSTIC-INDEX.md even though they touched unrelated code (#1945 re-pinned 349 at once).
# The reader pins were also never compared with the source: on 2026-09-24, 645 of the 776
# numeric `source_file:line` pins did not land on a line naming the control.
#
# WHY (plain).  A line number is a fact about one commit.  An anchor is a fact about the code,
# so it survives unrelated edits and two branches can both be right at once.
#
# The committed records therefore carry no line numbers.  A `source_anchor` is one of:
#
#   `path`         -- the control's own quoted name ("NS_FOO") occurs in `path`, in code
#                     (comments stripped).  The default, used by nearly every record.
#   `path:symbol`  -- the C identifier `symbol` occurs in `path`, in code.  Used when the
#                     name reaches the reader through a helper or macro, so the file that
#                     owns the control need not spell the name literally.
#
# and the printer anchor is `output_marker_source_file: path` together with the record's
# exact bracketed `output_marker`: that literal must occur in `path`, in code, within
# PRINTER_WINDOW lines of a printer call.  Lines are resolved only when a tool runs
# (`locate`), never stored.
#
# What an anchor does NOT establish, stated so a pass is not over-read:
#   * It is a token-presence contract in the declared file, not proof that the site is live,
#     reached, or armed at runtime.  An actual run still needs its own witness.
#   * An anchor names a token, not one site.  Several matching sites all satisfy the same
#     claim ("this file reads NS_FOO" / "this file prints [FOO]"), so `locate` lists them
#     all rather than refusing.  What IS refused as ambiguous is an anchor cell that does not
#     parse to exactly one file and at most one identifier (`a.cpp:`, `a.cpp:x:y`,
#     `a.cpp:not an identifier`), and a legacy numeric pin (`a.cpp:123`), which would
#     otherwise quietly reintroduce the conflict source.  `check` also fails when an anchor
#     matches NOTHING, so "the declared site exists" is as strong as it was for printers and
#     is newly enforced for readers.
#   * If a PR deletes the intended site while another site with the same token survives in
#     the same file, the anchor still resolves.  Same limit as any token-based anchor.
# ---------------------------------------------------------------------------------------------
LEGACY_SOURCE_FIELD = "source_file:line"
IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
# Markers conventionally sit on the line after the fprintf( opener, or a few lines below it in
# a multi-line call.  The old per-pin check accepted marker and printer anywhere within a
# five-line window around the pin, i.e. at most four lines apart; this keeps that tolerance
# exactly, so no record that passed the line check fails the anchored one on distance alone,
# and a distant comment or unrelated string still cannot masquerade as a printer.
PRINTER_WINDOW = 4
MIGRATE_HINT = "run: python3 tools/env_inventory.py migrate-anchors"


class AnchorError(ValueError):
    """An anchor cell that cannot be resolved to exactly one file and token."""


def parse_anchor(cell: object) -> tuple[str, str | None]:
    """Split an anchor cell into (repository-relative path, optional symbol)."""
    if not isinstance(cell, str) or not cell.strip():
        raise AnchorError("empty anchor")
    path, separator, token = cell.partition(":")
    if not path:
        raise AnchorError(f"anchor names no file: {cell!r}")
    if not separator:
        return path, None
    if token.isdigit():
        raise AnchorError(f"legacy line pin {cell!r}: anchors carry no line number; {MIGRATE_HINT}")
    if IDENTIFIER.fullmatch(token) is None:
        raise AnchorError(
            f"ambiguous anchor {cell!r}: expected `path` or `path:symbol` with one C identifier"
        )
    return path, token


def _anchor_file(root: Path, path: str) -> Path:
    """Resolve a repository-relative anchor path, refusing paths outside the checkout."""
    candidate = root / path
    try:
        candidate.resolve().relative_to(root.resolve())
    except ValueError:
        raise AnchorError(f"path escapes checkout: {path}") from None
    if not candidate.is_file():
        raise AnchorError(f"file not found: {path}")
    return candidate


def _code_lines(source: Path, cache: dict[Path, list[str]] | None = None) -> list[str]:
    """Comment-stripped lines; `cache` lets one run read each big file once."""
    key = source.resolve()
    if cache is not None and key in cache:
        return cache[key]
    try:
        data = source.read_bytes()
    except OSError as exc:
        raise AnchorError(f"{source}: {exc}") from None
    lines = _comments_removed(data).decode("utf8", "surrogateescape").splitlines()
    if cache is not None:
        cache[key] = lines
    return lines


def source_sites(root: Path, row: dict, cache: dict | None = None) -> tuple[str, list[int]]:
    """Return (token, 1-based lines) where the record's source anchor matches."""
    path, symbol = parse_anchor(row.get("source_anchor"))
    lines = _code_lines(_anchor_file(root, path), cache)
    if symbol is not None:
        pattern = re.compile(r"\b" + re.escape(symbol) + r"\b")
        return symbol, [i for i, text in enumerate(lines, 1) if pattern.search(text)]
    literal = f'"{row.get("name", "")}"'
    return literal, [i for i, text in enumerate(lines, 1) if literal in text]


def marker_sites(root: Path, row: dict, cache: dict | None = None) -> tuple[str, list[int]] | None:
    """Return (marker, printer lines) for an opted-in exact bracketed marker, else None.

    A record opts in only by citing output_marker_source_file.  The file must exist whatever
    the marker cell says; the printer-site assertion is made only for an exact bracketed
    marker, because prose/template marker cells do not name one emitted token.
    `source_anchor` continues to name the control's reader/owner; this is the separate printer
    assertion, so gate and printer may live in different files, explicitly.
    """
    marker = row.get("output_marker")
    declared = row.get("output_marker_source_file")
    if declared is None:
        return None
    path, symbol = parse_anchor(declared)
    if symbol is not None:
        raise AnchorError(
            f"printer anchor is the output_marker itself; give a path, not {declared!r}"
        )
    lines = _code_lines(_anchor_file(root, path), cache)
    match = EXACT_BRACKETED_MARKER.fullmatch(marker) if isinstance(marker, str) else None
    if match is None:
        return None
    literal = match.group(1)
    sites = []
    for i, text in enumerate(lines, 1):
        if literal not in text:
            continue
        window = lines[max(0, i - 1 - PRINTER_WINDOW):i + PRINTER_WINDOW]
        if any(PRINTER_CALL.search(candidate) for candidate in window):
            sites.append(i)
    return literal, sites


def marker_errors(root: Path, rows: list[dict], cache: dict | None = None) -> list[str]:
    """Return records whose bracketed marker has no printer in their declared file.

    Comments are stripped so a prose mention cannot satisfy the static check.  It is not
    proof that a runtime reaches or arms a printer; an actual run still needs that witness.
    """
    cache = {} if cache is None else cache
    errors: list[str] = []
    for row in rows:
        name = row.get("name", "<unnamed>")
        declared = row.get("output_marker_source_file")
        try:
            found = marker_sites(root, row, cache)
        except AnchorError as exc:
            errors.append(f"MARKER-SOURCE {name} ({exc})")
            continue
        if found is not None and not found[1]:
            errors.append(f"MARKER-MISSING {name} {found[0]} ({declared})")
    return errors


def source_anchor_errors(root: Path, rows: list[dict], cache: dict | None = None) -> list[str]:
    """Return records whose reader/owner anchor is unparseable or absent from its file."""
    cache = {} if cache is None else cache
    errors: list[str] = []
    for row in rows:
        name = row.get("name", "<unnamed>")
        cell = row.get("source_anchor")
        if cell is None:
            continue
        try:
            token, sites = source_sites(root, row, cache)
        except AnchorError as exc:
            errors.append(f"SOURCE-ANCHOR {name} ({exc})")
            continue
        if not sites:
            errors.append(f"SOURCE-ANCHOR-MISSING {name} {token} is not in the code of {cell}")
    return errors


def field_errors(rows: list[dict]) -> list[str]:
    """Refuse fields the renderer would silently drop -- chiefly a pre-#2033 line pin."""
    known = set(FIELDS)
    errors = []
    for row in rows:
        for field in row:
            if field not in known:
                hint = f" (retired by #2033; {MIGRATE_HINT})" if field == LEGACY_SOURCE_FIELD else ""
                errors.append(f"UNKNOWN-FIELD {row.get('name', '<unnamed>')}: {field!r}{hint}")
    return errors


def anchor_errors(root: Path, rows: list[dict]) -> list[str]:
    cache: dict[Path, list[str]] = {}
    return field_errors(rows) + source_anchor_errors(root, rows, cache) + marker_errors(root, rows, cache)


# The one-shot, re-runnable migration.  Deliberately line-oriented rather than a
# load/re-serialise round trip: yaml_records() is not byte-stable against the committed file
# (a bare `issue: 1546` re-serialises quoted), and a migration that rewrote unrelated lines
# would itself generate conflicts.  Only the two anchor fields' lines change, and a second run
# changes nothing, so it can be re-run after every rebase.
_LEGACY_SOURCE_LINE = re.compile(r'^(    |  - )"source_file:line": (.*)$')
_MARKER_SOURCE_LINE = re.compile(r"^(    |  - )output_marker_source_file: (.*)$")
_LINE_TAIL = re.compile(r"^(.*):[0-9]+$")


def migrate_cell(value: object) -> object:
    """`path:123` -> `path`; `path`, `path:symbol` and null are unchanged."""
    if isinstance(value, str):
        match = _LINE_TAIL.fullmatch(value)
        if match:
            return match.group(1)
    return value


def migrate_text(text: str) -> tuple[str, int]:
    """Return (records text with line pins converted to anchors, number of lines changed)."""
    out = []
    changed = 0
    for line in text.splitlines(keepends=True):
        body = line.rstrip("\n")
        newline = line[len(body):]
        for pattern, key in ((_LEGACY_SOURCE_LINE, "source_anchor"),
                             (_MARKER_SOURCE_LINE, "output_marker_source_file")):
            match = pattern.match(body)
            if match:
                value = migrate_cell(_yaml_scalar(match.group(2)))
                rendered = "null" if value is None else json.dumps(value, ensure_ascii=False)
                body = f"{match.group(1)}{key}: {rendered}"
                break
        if body + newline != line:
            changed += 1
        out.append(body + newline)
    return "".join(out), changed


def metadata_errors(rows: list[dict]) -> list[str]:
    """Reject invented values in the optional #1605 metadata slice.

    Null deliberately means "not audited".  This validator checks vocabulary,
    not source truth: opting a record into a non-null value remains a reviewed
    source/manual claim covered by AUDITED_FIELDS.
    """
    errors: list[str] = []
    for row in rows:
        name = row.get("name", "<unnamed>")
        off_state = row.get("off_state")
        couples_behaviour = row.get("couples_behaviour")
        if off_state is not None and off_state not in OFF_STATES:
            errors.append(
                f"OFF-STATE {name}: {off_state!r} is not one of "
                f"{', '.join(sorted(OFF_STATES))}"
            )
        if couples_behaviour is not None and couples_behaviour not in COUPLES_BEHAVIOUR:
            errors.append(
                f"COUPLES-BEHAVIOUR {name}: {couples_behaviour!r} is not one of "
                f"{', '.join(sorted(COUPLES_BEHAVIOUR))}"
            )
    return errors


def _yaml_scalar(value: str):
    value = value.strip()
    if value == "null":
        return None
    if value.startswith('"') and value.endswith('"'):
        return json.loads(value)
    if re.fullmatch(r"-?[0-9]+", value):
        # Bare integers: `issue: 1300` is how the records file spells an issue number,
        # and rejecting it made `emit` -- the documented way to regenerate the view --
        # unrunnable on main (#1357). Reading it as an int keeps the round-trip exact.
        return int(value)
    raise ValueError(f"unsupported YAML scalar: {value!r}")


def load_records_file(path: Path) -> list[dict]:
    """Read the records' deliberately small, dependency-free YAML subset."""
    rows: list[dict] = []
    current: dict | None = None
    for lineno, raw in enumerate(path.read_text(encoding="utf8").splitlines(), 1):
        line = raw.rstrip()
        if not line or line.startswith("#") or line == "records:":
            continue
        if line.startswith("  - "):
            if current is not None:
                rows.append(current)
            current = {}
            line = "    " + line[4:]
        if current is None or not line.startswith("    "):
            raise ValueError(f"{path}:{lineno}: expected a record field")
        body = line.strip()
        if ": " not in body:
            raise ValueError(f"{path}:{lineno}: malformed field")
        key, value = body.split(": ", 1)
        if key.startswith('"') and key.endswith('"'):
            key = json.loads(key)
        if key in current:
            raise ValueError(f"{path}:{lineno}: duplicate field {key!r}")
        current[key] = _yaml_scalar(value)
    if current is not None:
        rows.append(current)
    return rows


def load_records(root: Path) -> list[dict]:
    return load_records_file(root / RECORDS)


def yaml_records(rows: list[dict]) -> str:
    out = [
        "# W2.2 source-name records. Reviewed semantic fields are evidence-backed; null fields are deferred.",
        "# Edit this file, then run env_inventory.py emit for the generated view.",
        "records:",
    ]
    for row in rows:
        for index, field in enumerate(FIELDS):
            # #1605's fields deliberately do not force a synthetic null into
            # every legacy record.  Their absence means un-audited, exactly as
            # an explicit null would, while a non-null opt-in is linted below.
            if field in OPTIONAL_METADATA_FIELDS and row.get(field) is None:
                continue
            prefix = "  - " if index == 0 else "    "
            key = json.dumps(field) if ":" in field else field
            value = "null" if row.get(field) is None else json.dumps(str(row[field]), ensure_ascii=False)
            out.append(f"{prefix}{key}: {value}")
    return "\n".join(out) + "\n"


_ARCHIVE_BLOB = "https://github.com/khawkins98/NewSheep/blob/main"


def _issue_link(n: int) -> str:
    """An explicit link to issue `n` in the development archive (see markdown_view)."""
    return f"[#{n}](https://github.com/khawkins98/NewSheep/issues/{n})"


def markdown_view(rows: list[dict]) -> str:
    audited_names = sum(bool(AUDITED_FIELDS.get(row.get("name", ""))) for row in rows)
    audited_fields = sum(
        sum(row.get(field) is not None for field in AUDITED_FIELDS.get(row.get("name", ""), ()))
        for row in rows
    )
    header = (
        "# Diagnostic Instrument Records (generated)\n\n"
        "> Generated by [`<repo-root>/tools/env_inventory.py`](../../tools/env_inventory.py) from\n"
        "> [`diagnostics/instruments.yaml`](diagnostics/instruments.yaml). Edit the records, then regenerate.\n"
        "> This is a conservative snapshot of `NS_*` names discovered in shipping source, including\n"
        "> direct readers, `MachineFrontierGate`, and names passed indirectly through constants/helpers.\n"
        f"> Semantic audit coverage is {audited_names} controls / {audited_fields} field values. Null\n"
        "> semantic fields are deferred because this source/manual pass could not establish them;\n"
        "> they do not assert a default, marker, lane, issue, or receipt. This is not a universal\n"
        "> completeness claim about semantic coverage.\n"
        # Issue numbers in this header are explicit links, not bare `#N` (#3646): the public
        # export turns bare `#N` in Markdown into archive links, and this header is generator
        # code it cannot rewrite, so a bare one would make `check-generated` fail there.
        "> `off_state` and `couples_behaviour` are optional\n"
        f"> {_issue_link(1605)} metadata: only a source/manual-audited\n"
        "> record may opt in. `off_state` is one of `absent-line`, `printed-zero`,\n"
        "> `printed-with-status`, or `receipt-only`; `couples_behaviour` is `true` or `false`.\n"
        "> The `purpose` column is the documentation carried forward from the pre-W2.2 catalogue\n"
        # Archive links are absolute URLs into the development repository, not relative
        # paths (#3646): the public export drops docs/archive/ and rewrites relative links
        # into it in the view, which this generator cannot follow, so `check-generated`
        # would fail in the exported tree.  The archive files are frozen, so `main` is safe.
        f"> ([`DIAGNOSTIC-INDEX-pre-w22.md`]({_ARCHIVE_BLOB}/docs/archive/2026-09/DIAGNOSTIC-INDEX-pre-w22.md));\n"
        "> a null `purpose` means the variable was undocumented before the migration as well, and\n"
        # The parity checker moved into the 2026-09 freeze archive, but the generator kept
        # emitting the live path -- so regenerating the view introduced a broken link, and
        # the committed view (which carries the archive path) could not be reproduced from
        # its own generator. Agree with the view (#1357). Absolute, for the same
        # public-export reason as the pre-W2.2 catalogue above (#3646).
        "> [`<repo-root>/tools/check_diagnostic_doc_parity.py`]"
        f"({_ARCHIVE_BLOB}/docs/archive/2026-09-freeze/tools/check_diagnostic_doc_parity.py)\n"
        "> fails if a documented one loses it.\n"
        "> For tool selection and the caveats that make these fields safe to interpret, start with the\n"
        "> [manual selection guide](DIAGNOSTICS.md#selection-guide--question--tool) and\n"
        "> [hard-won caveats](DIAGNOSTICS.md#hard-won-caveats-read-before-trusting-any-output).\n"
        # #2033: committed line numbers conflicted on nearly every PR touching a big source
        # file, so this view carries file + anchor only.  Tell the reader how to get the line.
        "> `source_anchor` is `file` (the quoted name occurs there) or `file:symbol`; neither\n"
        f"> carries a line number ({_issue_link(2033)}). For the current `file:line` of a control's reader and\n"
        "> printer, run `python3 tools/env_inventory.py where NS_NAME` from the repository root.\n\n"
    )
    out = [header, "| " + " | ".join(FIELDS) + " |", "|" + "---|" * len(FIELDS)]
    for row in rows:
        vals = []
        for field in FIELDS:
            value = "null" if row.get(field) is None else str(row[field])
            vals.append(value.replace("|", "\\|").replace("\n", " "))
        out.append("| " + " | ".join(vals) + " |")
    # W3 ownership markers are generated alongside this view.  They are
    # standalone lines (never table-cell comments), so the ownership checker
    # can prove that every source inventory record has exactly one owner.
    #
    # NOTE: this file used to plant a synthetic `<a id="hard-won-caveats-...">` anchor here so
    # DIAGNOSTICS.md's "full explanation" link would resolve -- that anchor satisfied the link
    # gate while landing the reader on 723 lines of base64 owner comments, not the caveats. That
    # is the exact laundering shape this PR exists to stop, introduced by this same generator.
    # The caveats now live in DIAGNOSTICS.md's own "## Hard-won caveats" section, which already
    # has this anchor for free (GitHub's heading-to-slug rule); DIAGNOSTICS.md links to itself
    # instead. Do not re-add a stub anchor here to make a link resolve -- fix the destination.
    import base64
    out.extend([
        "",
        "## W3 ownership markers (generated)",
    ])
    for row in rows:
        encoded = base64.urlsafe_b64encode(row["name"].encode("utf-8")).decode("ascii").rstrip("=")
        out.append(f"<!-- W3:OWNER fact=DIAGNOSTIC-INDEX key=env:{encoded} -->")
    return "\n".join(out) + "\n"


def cmd_list(root: Path, _args) -> int:
    for name, (path, line) in sorted(scan(root).items()):
        print(f"{name}\t{path}:{line}")
    return 0


def cmd_check(root: Path, args) -> int:
    found = {name: where for name, where in scan(root).items() if in_scope(where[0])}
    known = documented(root)
    missing = sorted(set(found) - known)
    rows = load_records(root)
    # Source and printer anchors (#2033) replace the old per-line marker window; the printer
    # half keeps that check's guarantee, the source half is new (line pins were never checked).
    anchor_failures = anchor_errors(root, rows)
    metadata_failures = metadata_errors(rows)
    if missing:
        if not args.quiet:
            for name in missing:
                path, line = found[name]
                print(f"MISSING {name} ({path}:{line})")
    if anchor_failures and not args.quiet:
        for failure in anchor_failures:
            print(failure)
    if metadata_failures and not args.quiet:
        for failure in metadata_failures:
            print(failure)
    if missing or anchor_failures or metadata_failures:
        return 1
    if not args.quiet:
        print(f"env_inventory: {len(found)} in-scope NS_* source controls; "
              f"{len(set(found) & known)} named in the catalogue.")
        print("env_inventory: records include every currently discovered in-scope source name")
        print(_anchor_summary(rows))
    return 0


def _anchor_summary(rows: list[dict]) -> str:
    sources = sum(row.get("source_anchor") is not None for row in rows)
    printers = sum(
        row.get("output_marker_source_file") is not None
        and isinstance(row.get("output_marker"), str)
        and EXACT_BRACKETED_MARKER.fullmatch(row["output_marker"]) is not None
        for row in rows
    )
    # Report the denominator: a pass over zero anchors has abstained, not passed.
    return (f"env_inventory: {sources} source anchors and {printers} printer anchors resolve "
            "in their declared files (token presence in code, not runtime reach)")


def cmd_check_anchors(root: Path, _args) -> int:
    """Anchors only: every declared reader/owner and printer token exists in its file."""
    rows = load_records(root)
    failures = anchor_errors(root, rows)
    for failure in failures:
        print(failure)
    if failures:
        print(f"env_inventory: {len(failures)} anchor failure(s)", file=sys.stderr)
        return 1
    if not any(row.get("source_anchor") is not None for row in rows):
        print("env_inventory: REFUSED -- 0 source anchors parsed; an empty domain has "
              "abstained, not passed", file=sys.stderr)
        return 1
    print(_anchor_summary(rows))
    return 0


def cmd_locate(root: Path, args) -> int:
    """Resolve anchors to current line numbers, on demand; nothing is written back."""
    rows = load_records(root)
    wanted = set(args.names)
    unknown = wanted - {row.get("name") for row in rows}
    status = 0
    for name in sorted(unknown):
        print(f"{name}\tNO-RECORD", file=sys.stderr)
        status = 1
    cache: dict[Path, list[str]] = {}
    for row in rows:
        name = row.get("name")
        if wanted and name not in wanted:
            continue
        for kind, resolve, cell in (
            ("source", source_sites, row.get("source_anchor")),
            ("printer", marker_sites, row.get("output_marker_source_file")),
        ):
            if cell is None:
                continue
            try:
                found = resolve(root, row, cache)
            except AnchorError as exc:
                print(f"{name}\t{kind}\t{cell}\tERROR {exc}")
                status = 1
                continue
            if found is None:
                continue
            token, sites = found
            path = parse_anchor(cell)[0]
            where = ",".join(str(line) for line in sites) if sites else "MISSING"
            print(f"{name}\t{kind}\t{token}\t{path}:{where}")
            status |= int(not sites)
    return status


def cmd_migrate_anchors(root: Path, _args) -> int:
    """Rewrite legacy `path:LINE` pins in the records as anchors, in place (idempotent)."""
    path = root / RECORDS
    text = path.read_text(encoding="utf8")
    migrated, changed = migrate_text(text)
    if migrated != text:
        path.write_text(migrated, encoding="utf8")
    print(f"env_inventory: migrate-anchors rewrote {changed} line(s) in {RECORDS}")
    failures = anchor_errors(root, load_records(root))
    for failure in failures:
        print(failure)
    if failures:
        print("env_inventory: the rewrite is mechanical; fix the anchors above by hand",
              file=sys.stderr)
        return 1
    print(f"env_inventory: now run: python3 tools/env_inventory.py emit > {INDEX}")
    return 0


def cmd_check_generated(root: Path, _args) -> int:
    """Exact source/view parity; independent of source-name or semantic coverage."""
    rows = load_records(root)
    names = [row["name"] for row in rows]
    if len(names) != len(set(names)):
        print("env_inventory: duplicate owning records", file=sys.stderr)
        return 1
    # A field outside FIELDS renders as nothing, so parity would pass while the record's
    # value vanished from the view -- e.g. a pre-#2033 `source_file:line` merged from an
    # old branch.  Refuse it here, not only in `check`.
    unknown = field_errors(rows)
    if unknown:
        for failure in unknown:
            print(failure, file=sys.stderr)
        return 1
    expected = markdown_view(rows)
    path = root / INDEX
    if not path.exists() or path.read_text(encoding="utf8") != expected:
        print("env_inventory: generated index differs from owning records; "
              "review changes, then run tools/env_inventory.py emit", file=sys.stderr)
        return 1
    print(f"env_inventory: generated index matches {len(rows)} owning records "
          "(rendering parity only; semantics not audited)")
    return 0


def cmd_emit(root: Path, _args) -> int:
    sys.stdout.write(markdown_view(load_records(root)))
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list", help="every in-scope NS_* source control, with evidence location")
    check = sub.add_parser(
        "check",
        help="require source-control coverage, and every source/printer anchor in its declared file",
    )
    check.add_argument("--quiet", action="store_true", help="only print on failure")
    sub.add_parser("check-anchors",
                   help="only the anchor half of check: missing/ambiguous/legacy anchors fail")
    # `where` restores what the retired line pins were good for -- jumping straight from a
    # catalogue row to the getenv/printer site -- computed live instead of committed.
    locate = sub.add_parser("where", aliases=["locate"],
                            help="print the current file:line(s) each record's anchors resolve to")
    locate.add_argument("names", nargs="*", help="NS_* names (default: every record)")
    sub.add_parser("migrate-anchors",
                   help="rewrite legacy path:LINE pins in the records as anchors (idempotent)")
    sub.add_parser("check-generated", help="require exact owning-record/rendered-index parity")
    sub.add_parser("emit", help="render the committed Markdown view from records")
    args = parser.parse_args(argv)
    root = repo_root()
    return {
        "list": cmd_list, "check": cmd_check, "check-anchors": cmd_check_anchors,
        "where": cmd_locate, "locate": cmd_locate, "migrate-anchors": cmd_migrate_anchors, "emit": cmd_emit,
        "check-generated": cmd_check_generated,
    }[args.cmd](root, args)


if __name__ == "__main__":
    raise SystemExit(main())
