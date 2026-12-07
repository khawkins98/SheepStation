#!/usr/bin/env python3
"""Validate custody for one retained #1516 CHRP transition recorder run.

This tool never launches SheepShaver or reads a live process.  It joins an already-retained
slot run directory to caller-written terminal and identity observations.  It reports only
whether that evidence packet is complete; the recorder's MATCHED/DIVERGED/INCOMPLETE outcome
remains an observed field and is never upgraded by this parser.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Any

SCHEMA = "chrp-transition-custody/1"
IDENTITY_SCHEMA = "chrp-transition-custody-identity/1"
SNAPSHOT_NAMES = ("entry", "rfi_pre", "rfi_post", "later")
HEX8 = r"[0-9a-fA-F]{8}"
SNAPSHOT_RE = re.compile(
    rf"(?P<name>entry|rfi_pre|rfi_post|later)=\{{pc=(?P<pc>{HEX8}),msr=(?P<msr>{HEX8}),"
    rf"srr0=(?P<srr0>{HEX8}),srr1=(?P<srr1>{HEX8}),sdr1=(?P<sdr1>{HEX8}),"
    rf"bat=(?P<bat>{HEX8}(?:,{HEX8}){{15}})\}}")
ROW_RE = re.compile(
    rf"row(?P<index>[0-9]+)=\{{pc=(?P<pc>{HEX8}),spr=(?P<spr>[0-9]+),"
    rf"value=(?P<value>{HEX8}),bat=(?P<bat>{HEX8}(?:,{HEX8}){{15}})\}}")
FINAL_RE = re.compile(r"^\[CHRP-TRANSITION\] outcome=(?P<outcome>MATCHED|DIVERGED|INCOMPLETE) "
                      r"rows=(?P<rows>[0-9]+) frozen=(?P<frozen>[01]) "
                      r"observed=\{entry=(?P<entry>[01]),rfi_pre=(?P<rfi_pre>[01]),"
                      r"rfi_post=(?P<rfi_post>[01]),later=(?P<later>[01]),"
                      r"out_of_phase=(?P<out_of_phase>[01])\}(?P<body>(?: .*)?)$")
ARMED_RE = re.compile(r"^\[CHRP-TRANSITION\] state=ARMED entry=(?P<entry>[0-9a-fA-F]{8}) direct-registers-only$")
OFF_RE = re.compile(r"^\[CHRP-TRANSITION\] state=OFF direct-registers-only$")
OFF_LATER_RE = re.compile(
    rf"^\[CHRP-TRANSITION\] state=OFF later=\{{pc={HEX8},msr={HEX8},srr0={HEX8},srr1={HEX8},sdr1={HEX8}\}}$")
TERM_DUMP_LINE = "[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context"
DUMP_DONE_LINE = "[DUMP-DONE] atexit dumps complete"
ENTRY_FINAL_RE = re.compile(
    r"^\[CHRP-RELOCATED-ENTRY\] outcome=(?P<outcome>MATCHED|DIVERGED|INCOMPLETE) "
    r"frozen=(?P<frozen>[01]) observed=(?P<observed>[01]) "
    r"duplicate_count=(?P<duplicates>[0-9]+) unsupported_lane=(?P<unsupported>[01]) "
    r"(?P<body>first=\{[^{}]*\} duplicate=\{[^{}]*\})$")
ENTRY_FIRST_RE = re.compile(
    rf"^first=\{{observed=1,pc=(?P<pc>{HEX8}),lane=(?P<lane>LEGACY_NATIVE_JIT|CACHED_INTERPRETER),"
    rf"r4=(?P<r4>{HEX8}),r9=(?P<r9>{HEX8}),staging_base=(?P<base>{HEX8}),"
    rf"expected_pc=(?P<expected>{HEX8}),r4_valid=(?P<r4_valid>[01]),"
    rf"r4_refusal=(?P<r4_refusal>{HEX8}),r4_word0=(?P<r4_word0>{HEX8}),"
    rf"r4_page_size=(?P<r4_page>{HEX8}),r9_valid=(?P<r9_valid>[01]),"
    rf"r9_refusal=(?P<r9_refusal>{HEX8}),r9_word0=(?P<r9_word0>{HEX8}),"
    rf"r9_word4=(?P<r9_word4>{HEX8}),r9_word8=(?P<r9_word8>{HEX8}),"
    rf"r9_magic=(?P<r9_magic>{HEX8})\}}$")
ENTRY_DUPLICATE_RE = re.compile(
    rf"^duplicate=\{{observed=1,pc={HEX8},lane=(?:LEGACY_NATIVE_JIT|CACHED_INTERPRETER),"
    rf"r4={HEX8},r9={HEX8}\}}$")
ENTRY_REFUSED_RE = re.compile(
    rf"^\[CHRP-RELOCATED-ENTRY\] state=REFUSED pc=(?P<pc>{HEX8}) "
    rf"lane=(?P<lane>LEGACY_NATIVE_JIT|CACHED_INTERPRETER) r4=(?P<r4>{HEX8}) r9=(?P<r9>{HEX8}) "
    rf"r4_refusal=(?P<r4_refusal>{HEX8}) r9_refusal=(?P<r9_refusal>{HEX8})$")
LOADER_RE = re.compile(r"^\[S2B-LOADER\] placed [0-9]+ PT_LOAD from '(?P<elf>[^']+)' "
                       r"\(family=v02\.27 entry=0x20f078 image-top=0x210260, bytes=94144\)$")


class Incomplete(Exception):
    pass


def load_json(path: Path, role: str) -> dict[str, Any]:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise Incomplete(f"{role}: unreadable JSON: {exc}") from exc
    if not isinstance(value, dict):
        raise Incomplete(f"{role}: JSON object required")
    return value


def canonical(path: Path) -> str:
    return str(path.resolve())


def file_hash(path: Path, algorithm: str) -> str:
    try:
        digest = hashlib.new(algorithm)
        with path.open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(block)
    except (OSError, ValueError) as exc:
        raise Incomplete(f"identity: cannot hash {path}: {exc}") from exc
    return digest.hexdigest()


def parse_launch(path: Path, mode: str) -> dict[str, str]:
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError as exc:
        raise Incomplete(f"launch: unreadable: {exc}") from exc
    fields: dict[str, str] = {}
    for line in lines:
        if "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key in fields:
            raise Incomplete(f"launch: duplicate {key!r} field")
        fields[key] = value
    if fields.get("dry_run") != "0":
        raise Incomplete("launch: dry_run=0 required")
    env = fields.get("env")
    if env is None:
        raise Incomplete("launch: resolved env missing")
    values = re.findall(r"(?:^|\s)NS_CHRP_TRANSITION_RECEIPT=([^\s]+)(?=\s|$)", env)
    if not values:
        raise Incomplete("launch: NS_CHRP_TRANSITION_RECEIPT missing from resolved env")
    wanted = "1" if mode == "on" else "0"
    if values[-1] != wanted:
        raise Incomplete(f"launch: effective NS_CHRP_TRANSITION_RECEIPT={values[-1]!r}, expected {wanted!r}")
    return fields


def parse_identity(path: Path, phase: str, run_dir: str) -> dict[str, Any]:
    data = load_json(path, f"identity-{phase}")
    if data.get("schema") != IDENTITY_SCHEMA:
        raise Incomplete(f"identity-{phase}: schema={data.get('schema')!r}, expected {IDENTITY_SCHEMA!r}")
    if data.get("phase") != phase:
        raise Incomplete(f"identity-{phase}: phase mismatch")
    if data.get("run_dir") != run_dir:
        raise Incomplete(f"identity-{phase}: run_dir does not join slot run")
    observations = data.get("observations")
    if not isinstance(observations, dict):
        raise Incomplete(f"identity-{phase}: observations object required")
    for name in ("binary", "rom", "elf", "prefs"):
        value = observations.get(name)
        if not isinstance(value, dict):
            raise Incomplete(f"identity-{phase}: {name} observation missing")
        if not isinstance(value.get("path"), str) or not re.fullmatch(r"[0-9a-f]{64}", str(value.get("sha256", ""))):
            raise Incomplete(f"identity-{phase}: {name} needs path and lowercase SHA-256")
        actual = file_hash(Path(value["path"]), "sha256")
        if actual != value["sha256"]:
            raise Incomplete(f"identity-{phase}: {name} SHA-256 does not match retained file bytes")
    source = observations.get("source")
    if not isinstance(source, dict) or not isinstance(source.get("path"), str):
        raise Incomplete(f"identity-{phase}: source observation missing")
    for field in ("git_head", "tree", "dirty"):
        if not isinstance(source.get(field), str):
            raise Incomplete(f"identity-{phase}: source.{field} missing")
    if source["dirty"] != "no":
        raise Incomplete(f"identity-{phase}: source must record clean dirty=no, got {source['dirty']!r}")
    try:
        head = subprocess.run(["git", "-C", source["path"], "rev-parse", "HEAD"],
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout.strip()
        tree = subprocess.run(["git", "-C", source["path"], "rev-parse", "HEAD^{tree}"],
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout.strip()
        dirty = subprocess.run(["git", "-C", source["path"], "status", "--porcelain"],
                               text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout
    except (OSError, subprocess.CalledProcessError) as exc:
        raise Incomplete(f"identity-{phase}: source path is not an inspectable git worktree") from exc
    if head != source["git_head"] or tree != source["tree"] or dirty:
        raise Incomplete(f"identity-{phase}: source git identity/cleanliness does not match retained observation")
    return data


def identity_equal(before: dict[str, Any], after: dict[str, Any]) -> bool:
    return before["observations"] == after["observations"]


def emit_identity(out: Path, phase: str, run_dir: Path, source_root: Path,
                  binary: Path, rom: Path, elf: Path, prefs: Path) -> None:
    """Create an observation from bytes and a clean Git tree; it never launches a guest."""
    try:
        head = subprocess.run(["git", "-C", str(source_root), "rev-parse", "HEAD"], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout.strip()
        tree = subprocess.run(["git", "-C", str(source_root), "rev-parse", "HEAD^{tree}"], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout.strip()
        dirty = subprocess.run(["git", "-C", str(source_root), "status", "--porcelain"], text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout
    except (OSError, subprocess.CalledProcessError) as exc:
        raise Incomplete("observe: source root is not an inspectable git worktree") from exc
    if dirty:
        raise Incomplete("observe: clean source is required")
    observations: dict[str, Any] = {"source": {"path": canonical(source_root), "git_head": head,
                                                  "tree": tree, "dirty": "no"}}
    for name, path in (("binary", binary), ("rom", rom), ("elf", elf), ("prefs", prefs)):
        observations[name] = {"path": canonical(path), "sha256": file_hash(path, "sha256")}
    text = json.dumps({"schema": IDENTITY_SCHEMA, "phase": phase, "run_dir": canonical(run_dir),
                       "observations": observations}, indent=2, sort_keys=True) + "\n"
    temporary = out.with_name(out.name + ".tmp")
    if os.path.lexists(out) or os.path.lexists(temporary):
        raise Incomplete("observe: refusing to overwrite an existing identity or pending temporary")
    try:
        with temporary.open("x", encoding="utf-8") as destination:
            destination.write(text)
        temporary.replace(out)
    except OSError as exc:
        raise Incomplete(f"observe: cannot create identity exclusively: {exc}") from exc


TERMINAL_RE = re.compile(r"^SLOT=[0-9]+ RUNDIR=(?P<run>\S+) EXIT=(?P<exit>[0-9]+) "
                         r"TIMED_OUT=(?P<timed>[01]) LOG=(?P<log>\S+) DIAG=(?P<diag>\S+)$")


def parse_terminal(path: Path, run_dir: str) -> dict[str, Any]:
    """Adapt the raw terminal receipt emitted by ss-slot-boot, never a claimed status JSON."""
    try:
        lines = [line for line in path.read_text(encoding="utf-8", errors="replace").splitlines() if line]
    except OSError as exc:
        raise Incomplete(f"terminal: unreadable raw receipt: {exc}") from exc
    if len(lines) != 1:
        raise Incomplete("terminal: exactly one raw ss-slot-boot receipt line required")
    match = TERMINAL_RE.fullmatch(lines[0])
    if not match:
        raise Incomplete("terminal: malformed or unavailable ss-slot-boot receipt")
    if canonical(Path(match.group("run"))) != run_dir:
        raise Incomplete("terminal: RUNDIR does not join slot run")
    if canonical(Path(match.group("log"))) != canonical(Path(run_dir) / "boot.log"):
        raise Incomplete("terminal: LOG does not join same boot.log")
    status = int(match.group("exit"))
    timed_out = match.group("timed") == "1"
    # The drain thread calls exit(1) to begin atexit work, but the final
    # [DUMP-DONE] hook _exit(0)s when g_ns_term_draining is set.  The slot
    # watchdog records its own timeout separately, so the controlled receipt is
    # exactly EXIT=0/TIMED_OUT=1.  Raw 1/1, 124/1, and 137/1 are not that drain.
    if timed_out and status != 0:
        raise Incomplete("terminal: timed-out capture requires controlled drain EXIT=0, not raw failure/escalation")
    return {"exit_status": status, "timed_out": timed_out}


def require_controlled_timeout(log_lines: list[str], witness_at: int, mode: str) -> None:
    """Join the sole pre-TERM custody witness to the actual drain completion."""
    terms = [i for i, line in enumerate(log_lines) if line == TERM_DUMP_LINE]
    done = [i for i, line in enumerate(log_lines) if line == DUMP_DONE_LINE]
    if len(terms) != 1 or witness_at >= terms[0]:
        raise Incomplete(f"terminal: timed-out {mode} needs one custody witness before TERM-DUMP")
    if len(done) != 1 or done[0] <= terms[0]:
        raise Incomplete("terminal: timed-out capture needs one DUMP-DONE completion after TERM-DUMP")


def parse_final(line: str) -> dict[str, Any]:
    match = FINAL_RE.fullmatch(line)
    if not match:
        raise Incomplete("packet: malformed final line or missing frozen=1 schema field")
    if match.group("frozen") != "1":
        raise Incomplete("packet: frozen=1 required")
    body = match.group("body").lstrip()
    # The recorder writes entry/rfi_pre/rfi_post/later, then rows.  Parse from the
    # cursor rather than collecting regex matches by type: reordering a complete-looking
    # packet must be rejected, not accidentally normalized by the validator.
    cursor = 0
    snapshots = []
    observed = {name: match.group(name) == "1" for name in (*SNAPSHOT_NAMES, "out_of_phase")}
    if observed["rfi_pre"] and not observed["entry"]:
        raise Incomplete("packet: observed rfi_pre requires entry")
    if observed["rfi_post"] and not observed["rfi_pre"]:
        raise Incomplete("packet: observed rfi_post requires rfi_pre")
    if observed["later"] and not observed["entry"]:
        raise Incomplete("packet: observed later requires entry")
    snapshots_by_name = {}
    for name in SNAPSHOT_NAMES:
        if not observed[name]:
            continue
        item = SNAPSHOT_RE.match(body, cursor)
        if item is None or item.group("name") != name:
            raise Incomplete("packet: exactly one entry/rfi_pre/rfi_post/later snapshot required in emitted order")
        snapshots.append(item)
        snapshots_by_name[name] = item.groupdict()
        cursor = item.end()
        if cursor < len(body):
            if body[cursor] != " ":
                raise Incomplete("packet: unknown, truncated, or malformed body field")
            cursor += 1
    rows = []
    out_of_phase_seen = False
    while cursor < len(body):
        if observed["out_of_phase"] and body.startswith("out_of_phase=", cursor):
            item = re.compile(rf"out_of_phase=\{{pc={HEX8},spr=[0-9]+,value={HEX8},bat={HEX8}(?:,{HEX8}){{15}}\}}").match(body, cursor)
            if item is None:
                raise Incomplete("packet: malformed out_of_phase BAT evidence")
            out_of_phase_seen = True
            cursor = item.end()
            if cursor != len(body):
                raise Incomplete("packet: unknown, truncated, or malformed body field")
            break
        item = ROW_RE.match(body, cursor)
        if item is None:
            raise Incomplete("packet: unknown, truncated, or malformed body field")
        rows.append(item)
        cursor = item.end()
        if cursor < len(body):
            if body[cursor] != " ":
                raise Incomplete("packet: unknown, truncated, or malformed body field")
            cursor += 1
    declared = int(match.group("rows"))
    if declared != len(rows):
        raise Incomplete("packet: declared row count disagrees with retained rows")
    indices = [int(m.group("index")) for m in rows]
    if indices != list(range(declared)):
        raise Incomplete("packet: row indices must be unique and contiguous from zero")
    if out_of_phase_seen != observed["out_of_phase"]:
        raise Incomplete("packet: observed out_of_phase flag/body disagree")
    outcome = match.group("outcome")
    if outcome == "MATCHED" and (not all(observed[name] for name in SNAPSHOT_NAMES)
                                 or declared != 16 or observed["out_of_phase"]):
        raise Incomplete("packet: MATCHED requires four snapshots, 16 rows, and no out_of_phase row")
    return {"outcome": outcome, "rows": declared, "frozen": 1,
            "observed": observed, "snapshots": snapshots_by_name, "line": line}


def parse_relocated_entry(line: str) -> dict[str, Any]:
    """Parse the immutable #1523 terminal audit without normalizing its fields.

    The audit is allowed after TERM-DUMP: it records the first dispatcher observation
    at atexit.  It cannot repair a primary CHRP packet that was emitted too late.
    """
    match = ENTRY_FINAL_RE.fullmatch(line)
    if not match:
        raise Incomplete("relocated-entry: malformed terminal audit")
    if match.group("frozen") != "1":
        raise Incomplete("relocated-entry: frozen=1 required")
    first_text, duplicate_text = match.group("body").split(" duplicate=", 1)
    duplicate_text = "duplicate=" + duplicate_text
    observed = match.group("observed") == "1"
    duplicates = int(match.group("duplicates"))
    outcome = match.group("outcome")
    unsupported = match.group("unsupported") == "1"
    if not observed:
        if first_text != "first={observed=0}" or duplicate_text != "duplicate={observed=0}":
            raise Incomplete("relocated-entry: absent first observation needs absent first/duplicate bodies")
        if duplicates or outcome != "INCOMPLETE" or unsupported:
            raise Incomplete("relocated-entry: absent first observation cannot have duplicates")
        return {"outcome": outcome, "observed": False, "duplicate_count": 0,
                "unsupported_lane": False, "line": line}
    first = ENTRY_FIRST_RE.fullmatch(first_text)
    if first is None:
        raise Incomplete("relocated-entry: malformed first snapshot")
    if first.group("pc").lower() != "00f10000" or first.group("expected").lower() != "00f10000":
        raise Incomplete("relocated-entry: first PC/expected PC must join relocated 00f10000 entry")
    if first.group("base").lower() != "00c00000":
        raise Incomplete("relocated-entry: staging base must join 00c00000")
    if unsupported:
        raise Incomplete("relocated-entry: observed snapshot cannot be on an unsupported lane")
    duplicate_present = duplicate_text != "duplicate={observed=0}"
    if duplicate_present and ENTRY_DUPLICATE_RE.fullmatch(duplicate_text) is None:
        raise Incomplete("relocated-entry: malformed duplicate snapshot")
    if duplicates > 0xffffffff or bool(duplicates) != duplicate_present:
        raise Incomplete("relocated-entry: duplicate count/body disagree")
    fields = first.groupdict()
    r4_refusal = int(fields["r4_refusal"], 16)
    r9_refusal = int(fields["r9_refusal"], 16)
    if r4_refusal & ~0x0f or r9_refusal & ~0x73:
        raise Incomplete("relocated-entry: refusal contains unknown validation bits")
    if ((int(fields["r4"], 16) & 3) and not (r4_refusal & 1)) or ((int(fields["r4"], 16) & 3) == 0 and (r4_refusal & 1)):
        raise Incomplete("relocated-entry: r4 alignment/refusal bits disagree")
    if ((int(fields["r9"], 16) & 3) and not (r9_refusal & 1)) or ((int(fields["r9"], 16) & 3) == 0 and (r9_refusal & 1)):
        raise Incomplete("relocated-entry: r9 alignment/refusal bits disagree")
    page = int(fields["r4_page"], 16)
    page_bad = page < 0x1000 or page > 0x10000 or (page & (page - 1)) != 0
    if r4_refusal & 3:
        if r4_refusal & ~3 or fields["r4_word0"] != "00000000" or fields["r4_page"] != "00000000":
            raise Incomplete("relocated-entry: r4 address refusal must retain no reads or semantic bits")
    else:
        r4_semantic = (4 if fields["r4_word0"] == "00000000" else 0) | (8 if page_bad else 0)
        if r4_refusal != r4_semantic:
            raise Incomplete("relocated-entry: r4 refusal must equal retained raw semantic causes")
    if r9_refusal & 3:
        if r9_refusal & ~3 or any(fields[name] != "00000000" for name in ("r9_word0", "r9_word4", "r9_word8", "r9_magic")):
            raise Incomplete("relocated-entry: r9 address refusal must retain no reads or semantic bits")
    else:
        r9_semantic = ((16 if fields["r9_magic"].lower() != "486e666f" else 0)
                       | (32 if fields["r9_word0"].lower() != fields["base"].lower() else 0)
                       | (64 if fields["r9_word4"] == "00000000" or fields["r9_word8"] == "00000000" else 0))
        if r9_refusal != r9_semantic:
            raise Incomplete("relocated-entry: r9 refusal must equal retained raw semantic causes")
    r4_ok = (r4_refusal == 0 and fields["r4_word0"] != "00000000"
             and not page_bad)
    r9_ok = (r9_refusal == 0 and fields["r9_word0"].lower() == fields["base"].lower()
             and fields["r9_word4"] != "00000000" and fields["r9_word8"] != "00000000"
             and fields["r9_magic"].lower() == "486e666f")
    if (fields["r4_valid"] == "1") != (r4_refusal == 0) or (fields["r9_valid"] == "1") != (r9_refusal == 0):
        raise Incomplete("relocated-entry: validity bits must equal zero-refusal classification")
    if (fields["r4_valid"] == "1") != r4_ok or (fields["r9_valid"] == "1") != r9_ok:
        raise Incomplete("relocated-entry: validity bits disagree with retained raw validation evidence")
    if outcome == "MATCHED" and (duplicates or not r4_ok or not r9_ok):
        raise Incomplete("relocated-entry: MATCHED requires one fully valid supported first snapshot")
    if outcome == "INCOMPLETE":
        raise Incomplete("relocated-entry: observed first snapshot cannot report INCOMPLETE")
    if outcome == "DIVERGED" and not (duplicates or not r4_ok or not r9_ok):
        raise Incomplete("relocated-entry: DIVERGED needs retained duplicate or validation reason")
    return {"outcome": outcome, "observed": True, "duplicate_count": duplicates,
            "unsupported_lane": False, "first": fields, "line": line}


def validate(run_dir: Path, terminal_path: Path, before_path: Path, after_path: Path, mode: str) -> dict[str, Any]:
    run_dir = run_dir.resolve()
    launch = parse_launch(run_dir / "launch", mode)
    before = parse_identity(before_path, "pre-launch", str(run_dir))
    after = parse_identity(after_path, "post-terminal", str(run_dir))
    if not identity_equal(before, after):
        raise Incomplete("identity: pre/post source, binary, ROM, ELF, or prefs observation changed")
    observations = before["observations"]
    if canonical(Path(observations["binary"]["path"])) != canonical(Path(launch.get("binary", ""))):
        raise Incomplete("identity: binary path does not join launch")
    if canonical(Path(observations["prefs"]["path"])) != canonical(Path(launch.get("prefs", ""))):
        raise Incomplete("identity: prefs path does not join launch")
    # prefs_md5 is a normalized boot-equivalence signature: it removes slot-local
    # paths. Exact custody instead joins retained generated prefs bytes to the producer's
    # separate raw digest. Binary and ROM fields already name raw file bytes.
    for name, launch_key in (("binary", "binary_md5"), ("rom", "rom_md5"),
                             ("prefs", "prefs_file_md5")):
        recorded = launch.get(launch_key)
        if not re.fullmatch(r"[0-9a-f]{32}", recorded or ""):
            raise Incomplete(f"identity: launch {launch_key} missing or malformed")
        if file_hash(Path(observations[name]["path"]), "md5") != recorded:
            raise Incomplete(f"identity: {name} bytes do not join launch {launch_key}")
    source = observations["source"]
    if source["git_head"] != launch.get("git_head") or launch.get("git_dirty") != "no":
        raise Incomplete("identity: clean source observation does not join launch git fields")
    terminal = parse_terminal(terminal_path, str(run_dir))
    try:
        log_lines = (run_dir / "boot.log").read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError as exc:
        raise Incomplete(f"boot.log: unreadable: {exc}") from exc
    armed = [ARMED_RE.fullmatch(line) for line in log_lines if ARMED_RE.fullmatch(line)]
    off = [line for line in log_lines if OFF_RE.fullmatch(line)]
    off_later = [line for line in log_lines if OFF_LATER_RE.fullmatch(line)]
    finals = [line for line in log_lines if line.startswith("[CHRP-TRANSITION] outcome=")]
    relocated_lines = [line for line in log_lines if line.startswith("[CHRP-RELOCATED-ENTRY]")]
    loaders = [line for line in log_lines if line.startswith("[S2B-LOADER]")]
    transition_lines = [line for line in log_lines if line.startswith("[CHRP-TRANSITION]")]
    recognized = set([item.group(0) for item in armed] + off + off_later + finals)
    if any(line not in recognized for line in transition_lines):
        raise Incomplete("packet: unknown CHRP-TRANSITION line")
    if len(loaders) != 1:
        raise Incomplete("loader: exactly one v02.27 loader receipt line required")
    loader = LOADER_RE.fullmatch(loaders[0])
    if loader is None or canonical(Path(loader.group("elf"))) != canonical(Path(observations["elf"]["path"])):
        raise Incomplete("loader: retained ELF path does not join exact v02.27 loader receipt")
    result: dict[str, Any] = {"schema": SCHEMA, "run_dir": str(run_dir), "mode": mode,
                              "terminal_exit_status": terminal["exit_status"],
                              "file_observation_only": True,
                              "limits": "Hashes and paths are retained file observations; they do not attest a loaded image or guest execution beyond the same-log recorder lines."}
    if mode == "on":
        if len(armed) != 1:
            raise Incomplete("ON: exactly one ARMED line required")
        if off or off_later:
            raise Incomplete("ON: OFF control lines must be absent")
        if len(finals) != 1:
            raise Incomplete("ON: exactly one final packet line required")
        packet = parse_final(finals[0])
        if not packet["observed"]["later"]:
            raise Incomplete("ON: primary frozen packet requires same-log later witness")
        if packet["observed"]["entry"] and packet["snapshots"]["entry"]["pc"].lower() != armed[0].group("entry").lower():
            raise Incomplete("packet: entry snapshot PC does not join ARMED entry")
        entry_finals = [line for line in relocated_lines if line.startswith("[CHRP-RELOCATED-ENTRY] outcome=")]
        entry_refusals = [line for line in relocated_lines if line.startswith("[CHRP-RELOCATED-ENTRY] state=REFUSED")]
        if len(entry_finals) != 1 or len(entry_refusals) > 1 or len(relocated_lines) != len(entry_finals) + len(entry_refusals):
            raise Incomplete("ON: exactly one relocated-entry terminal audit required")
        entry = parse_relocated_entry(entry_finals[0])
        if not entry["observed"]:
            raise Incomplete("ON: relocated-entry audit has no authenticated first observation")
        later_pc = packet["snapshots"]["later"]["pc"].lower()
        if later_pc != entry["first"]["pc"].lower():
            raise Incomplete("ON: primary later PC does not join relocated-entry first PC")
        if log_lines.index(finals[0]) > log_lines.index(entry_finals[0]):
            raise Incomplete("ON: primary frozen packet must precede relocated-entry terminal audit")
        jit_values = re.findall(r"(?:^|\s)NS_USE_JIT=([^\s]*)(?=\s|$)", launch["env"])
        if not jit_values or jit_values[-1] not in ("0", "1"):
            raise Incomplete("launch: explicit NS_USE_JIT=0|1 required to join relocated-entry lane")
        expected_lane = "LEGACY_NATIVE_JIT" if jit_values[-1] == "1" else "CACHED_INTERPRETER"
        if entry["first"]["lane"] != expected_lane:
            raise Incomplete("ON: relocated-entry lane does not join effective NS_USE_JIT")
        invalid_first = entry["first"]["r4_valid"] == "0" or entry["first"]["r9_valid"] == "0"
        if invalid_first != bool(entry_refusals):
            raise Incomplete("ON: invalid first snapshot requires exactly one retained refusal")
        if entry_refusals:
            refusal = ENTRY_REFUSED_RE.fullmatch(entry_refusals[0])
            if refusal is None:
                raise Incomplete("ON: malformed relocated-entry refusal")
            joined = entry["first"]
            for name in ("pc", "lane", "r4", "r9", "r4_refusal", "r9_refusal"):
                if refusal.group(name).lower() != joined[name].lower():
                    raise Incomplete("ON: relocated-entry refusal does not join terminal audit")
            if entry["outcome"] != "DIVERGED":
                raise Incomplete("ON: retained refusal requires DIVERGED terminal audit")
            if log_lines.index(entry_refusals[0]) > log_lines.index(entry_finals[0]):
                raise Incomplete("ON: relocated-entry refusal must precede terminal audit")
        if terminal["timed_out"]:
            require_controlled_timeout(log_lines, log_lines.index(finals[0]), "ON")
        result.update(custody="COMPLETE", observed_outcome=packet["outcome"],
                      relocated_entry_outcome=entry["outcome"], observed_rows=packet["rows"],
                      packet=packet, relocated_entry=entry, relocated_entry_expected_lane=expected_lane)
    else:
        if armed or finals or relocated_lines:
            raise Incomplete("OFF: ON ARMED/final packet lines must be absent")
        if len(off) != 1 or len(off_later) != 1:
            raise Incomplete("OFF: exactly one OFF state and one same-log later witness required")
        if terminal["timed_out"]:
            require_controlled_timeout(log_lines, log_lines.index(off_later[0]), "OFF control")
        result.update(custody="COMPLETE", observed_outcome="OFF_CONTROL", observed_rows=0)
    result["launch_profile"] = launch.get("profile", "<none>")
    result["identity_sha256"] = {name: before["observations"][name]["sha256"]
                                 for name in ("binary", "rom", "elf", "prefs")}
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run-dir", required=True, type=Path)
    parser.add_argument("--terminal", type=Path)
    parser.add_argument("--identity-before", type=Path)
    parser.add_argument("--identity-after", type=Path)
    parser.add_argument("--mode", choices=("on", "off"))
    parser.add_argument("--out", type=Path, help="write JSON result atomically; stdout otherwise")
    parser.add_argument("--emit-identity", type=Path, help="write a byte/Git observation instead of validating")
    parser.add_argument("--phase", choices=("pre-launch", "post-terminal"))
    parser.add_argument("--source-root", type=Path)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--rom", type=Path)
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--prefs", type=Path)
    args = parser.parse_args()
    try:
        if args.emit_identity:
            if not all((args.phase, args.source_root, args.binary, args.rom, args.elf, args.prefs)):
                raise Incomplete("observe: --phase, --source-root, --binary, --rom, --elf, and --prefs are required")
            emit_identity(args.emit_identity, args.phase, args.run_dir, args.source_root,
                          args.binary, args.rom, args.elf, args.prefs)
            return 0
        if not all((args.terminal, args.identity_before, args.identity_after, args.mode)):
            raise Incomplete("validate: --terminal, both identities, and --mode are required")
        result = validate(args.run_dir, args.terminal, args.identity_before, args.identity_after, args.mode)
    except Incomplete as exc:
        result = {"schema": SCHEMA, "custody": "INCOMPLETE", "reason": str(exc),
                  "file_observation_only": True}
        code = 3
    else:
        code = 0
    text = json.dumps(result, indent=2, sort_keys=True) + "\n"
    if args.out:
        temporary = args.out.with_name(args.out.name + ".tmp")
        if os.path.lexists(args.out) or os.path.lexists(temporary):
            sys.stdout.write(json.dumps({"schema": SCHEMA, "custody": "INCOMPLETE",
                                         "reason": "result: refusing to overwrite an existing custody result or pending temporary"},
                                        indent=2, sort_keys=True) + "\n")
            return 3
        with temporary.open("x", encoding="utf-8") as destination:
            destination.write(text)
        temporary.replace(args.out)
    else:
        sys.stdout.write(text)
    return code

if __name__ == "__main__":
    raise SystemExit(main())
