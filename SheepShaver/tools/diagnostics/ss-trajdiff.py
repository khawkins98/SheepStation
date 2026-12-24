#!/usr/bin/env python3
"""
ss-trajdiff.py — control-flow FIRST-DIVERGENCE harness (the anti-re-rooting tool).

Operation NewSheep diagnostic tooling. Read-only. Design:
  docs/archive/2026-07/planning/2026-07-02-trajdiff-design.md  (+ kickoff 2026-07-02-trajectory-first-divergence-kickoff.md)

WHAT IT DOES
  Runs the QEMU oracle and HEAVY boots against a SHARED behavioral-landmark ladder
  (landmarks/101.yaml) and finds WHERE HEAVY's execution path first diverges from a
  working boot's. The first divergence IS the root; everything downstream is a symptom;
  the branches in the interval (last_agreed, first_divergence) are the trigger-set.

  It COMPOSES with the trace-DB library (ss-tracedb.py): store landmarks are
  trace-DB queries (--oracle-tracedb).

TRUTH-PROTOCOL GUARDS (hard, in code — the whole point):
  * V2 DECODE-TRACE positives name exact pre-handler/block-leader observations.
    Fetch/attempt/containment units and zeros cannot prove instruction execution or
    absence. Legacy aggregates have unknown units; anchors cannot certify them.
  * UNMEASURED is EXCLUDED from first-divergence. If an UNMEASURED row (on either rig)
    precedes the earliest certified divergence, the verdict is UNDETERMINED and the tool
    NAMES the missing measurement + the recipe to get it.
  * Store landmarks INHERIT trace-DB coverage verdicts (captured / no-store / uncaptured).
  * Manifest lint REJECTS System-RAM PCs (0x0/0x1xxxxxxx) as cross-rig PC landmarks.
  * Relocated semantic events use kind E and a stable event_id, never a fabricated fixed PC.
  * The oracle side is SYMMETRIC: a PC-only oracle landmark with no pcs-plugin capture is
    UNMEASURED (not "not reached").  A working differ + honest UNMEASURED beats a fake 100%.

Analysis exits 2 on UNDETERMINED (human and JSON); other modes retain their contracts.

USAGE
  ss-trajdiff.py --manifest landmarks/101.yaml \
      --oracle-tracedb /tmp/fresh.tracedb.jsonl \
      --heavy bootA.log --heavy bootB.log ... [--json]
  ss-trajdiff.py --manifest landmarks/101.yaml --emit-heavy-recipes   # print the boot cmds
  ss-trajdiff.py --manifest landmarks/101.yaml --lint                  # manifest lint only
"""

import argparse, glob, json, os, re, sys, importlib
_TOOLS = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
for _sub in (_TOOLS, os.path.join(_TOOLS, "diagnostics")):
    if _sub not in sys.path:
        sys.path.insert(0, _sub)
import decode_trace_receipt
_TDB = None
def tdb():
    global _TDB
    if _TDB is None:
        _TDB = importlib.import_module("ss-tracedb")
    return _TDB

RELOC_DELTA = 0x4f400000            # static_pc = reloc_pc + delta (DECODE_TRACE both forms)
# QEMU mac99 ROMBase 0xffc00000 -> our SS ROMBase 0x50000000 (same map as ss-tracedb.py).
# ROM landmark: qemu_virt = ss_pc + QEMU_ROM_DELTA. Arena PCs (0x6806xxxx) share the VA.
QEMU_ROM_DELTA = 0xafc00000
QEMU_ROM_BASE  = 0xffc00000

def ss_to_qemu(ss_pc):
    """Map an SS-form landmark PC to its QEMU guest virtual address."""
    if 0x50000000 <= ss_pc <= 0x50ffffff:
        return (ss_pc + QEMU_ROM_DELTA) & 0xffffffff   # ROM rebase
    return ss_pc                                       # arena/identity VA

def qemu_to_ss(virt):
    """Inverse of ss_to_qemu: QEMU guest virt -> SS-form PC."""
    if virt >= QEMU_ROM_BASE:
        return (virt - QEMU_ROM_DELTA) & 0xffffffff
    return virt

# ----- verdict constants --------------------------------------------------------
REACHED    = "REACHED"
TRUE_NEG   = "TRUE_NEG"
UNMEASURED = "UNMEASURED"
NEVER      = "NEVER"                # oracle-side for INV rows (HEAVY-only pathology)
ORACLE_NEG = "ORACLE_NEG"          # oracle side MEASURED reached-not (armed pcs-plugin, never fired)


# ================================================================ mini-YAML
# The repo has no PyYAML. This parses exactly the 101.yaml subset:
#   top-level `key: scalar` / `key: >` folded / `landmarks:` block list of
#   `- key: scalar` and `key: { flow map }` items.
def _scalar(v):
    v = v.strip()
    if v == "" or v == "null" or v == "~":
        return None
    if v in ("true", "True"):  return True
    if v in ("false", "False"): return False
    if (v[0] == v[-1]) and v[0] in ("'", '"'):
        return v[1:-1]
    if re.fullmatch(r"0x[0-9a-fA-F]+", v):
        return int(v, 16)
    if re.fullmatch(r"-?\d+", v):
        return int(v)
    return v

def _flow_map(s):
    # { k: v, k2: v2 }  — values may be quoted, hex, null, bool.
    out = {}
    body = s.strip()[1:-1]
    for part in _split_top(body, ","):
        if not part.strip():
            continue
        k, _, v = part.partition(":")
        out[k.strip()] = _scalar(v)
    return out

def _split_top(s, sep):
    # split on sep not inside quotes
    parts, cur, q = [], [], None
    for ch in s:
        if q:
            cur.append(ch)
            if ch == q: q = None
        elif ch in ("'", '"'):
            q = ch; cur.append(ch)
        elif ch == sep:
            parts.append("".join(cur)); cur = []
        else:
            cur.append(ch)
    parts.append("".join(cur))
    return parts

def load_manifest(path):
    with open(path) as f:
        raw = f.readlines()
    # strip comments (outside quotes) + trailing newline
    lines = []
    for ln in raw:
        s = "".join(_split_top(ln.rstrip("\n"), "#")[:1]) if "#" in ln else ln.rstrip("\n")
        # only strip a # that is not inside quotes: _split_top on '#' keeps left part
        lines.append(s)
    top = {}
    landmarks = []
    i = 0
    n = len(lines)
    while i < n:
        ln = lines[i]
        if not ln.strip():
            i += 1; continue
        if ln.rstrip() == "landmarks:":
            i += 1
            cur = None
            while i < n:
                l2 = lines[i]
                if l2.strip() == "":
                    i += 1; continue
                if not l2.startswith(" ") and not l2.startswith("\t"):
                    break                                   # dedent -> end of block
                m = re.match(r"\s*-\s+(.*)$", l2)
                if m:                                       # new list item
                    if cur is not None:
                        landmarks.append(cur)
                    cur = {}
                    rest = m.group(1)
                    k, _, v = rest.partition(":")
                    cur[k.strip()] = _parse_val(v, lines, i)
                else:
                    k, _, v = l2.strip().partition(":")
                    if cur is not None:
                        cur[k.strip()] = _parse_val(v, lines, i)
                i += 1
            if cur is not None:
                landmarks.append(cur)
            continue
        # top-level key
        k, _, v = ln.partition(":")
        vs = v.strip()
        if vs == ">":                                       # folded scalar — join indented
            i += 1; buf = []
            while i < n and (lines[i].startswith("  ") or lines[i].strip() == ""):
                buf.append(lines[i].strip()); i += 1
            top[k.strip()] = " ".join(x for x in buf if x)
            continue
        top[k.strip()] = _parse_val(v, lines, i)
        i += 1
    top["landmarks"] = landmarks
    return top

def _parse_val(v, lines, i):
    vs = v.strip()
    if vs.startswith("{"):
        return _flow_map(vs)
    return _scalar(vs)


# ================================================================ heavy log parsing
class HeavyBoot:
    """Parsed evidence from one HEAVY boot.log."""
    def __init__(self, path):
        self.path = path
        with open(path, errors="replace") as stream:
            self.text = stream.read()
        self.lines = self.text.splitlines()
        self.semantic_armed = set()
        self.semantic_negative_armed = set()
        self.semantic_reached = {}
        self.semantic_rejected = {}
        # The arm receipt is intentionally allowed at shutdown: only then can it attest
        # closed=1 and overflow=0.  Authenticate the whole file before accepting hits.
        for idx, ln in enumerate(self.lines):
            if "[SEM-LANDMARK-ARM]" in ln:
                event_id, reason, negative_ready = _validate_sem_arm(_fields(ln))
                if reason:
                    self.semantic_rejected[event_id or "<invalid>"] = reason
                else:
                    self.semantic_armed.add(event_id)
                    if negative_ready:
                        self.semantic_negative_armed.add(event_id)
        for idx, ln in enumerate(self.lines):
            if "[SEM-LANDMARK]" in ln and "[SEM-LANDMARK-ARM]" not in ln:
                fields = _fields(ln)
                event_id = fields.get("event_id")
                try:
                    seq = int(fields.get("seq", "")); hits = int(fields.get("hits", ""))
                except ValueError:
                    self.semantic_rejected[event_id or "<invalid>"] = "invalid semantic hit seq/hits"
                    continue
                if event_id not in self.semantic_armed or hits < 1:
                    key = event_id or "<invalid>"
                    self.semantic_rejected.setdefault(
                        key, "semantic hit lacks prior valid arm or positive hits")
                    continue
                prev = self.semantic_reached.get(event_id)
                self.semantic_reached[event_id] = (seq, hits, idx) if prev is None else \
                    (min(seq, prev[0]), max(hits, prev[1]), min(idx, prev[2]))
        # ss-slot-boot writes a sibling `launch` file recording the exact env line — the
        # AUTHORITATIVE source for NS_JIT_WATCH_ADDR / NS_JIT_NO_CHAIN / INTERP_RANGE / build sha
        # (the boot.log does not echo the env). Fall back to scanning boot.log if absent.
        self.launch_env = ""
        self.build_sha = None
        ldir = os.path.dirname(os.path.abspath(path))
        lf = os.path.join(ldir, "launch")
        if os.path.exists(lf):
            for ln in open(lf, errors="replace"):
                if ln.startswith("env="):
                    self.launch_env = ln[4:].strip()
                elif ln.startswith("git_head="):
                    self.build_sha = ln.split("=", 1)[1].strip()
        env_text = self.launch_env + "\n" + self.text
        self.no_chain = bool(re.search(r"NS_JIT_NO_CHAIN=1", env_text)) or \
                        bool(re.search(r"\[JIT\].*NO[_-]?CHAIN", self.text, re.I))
        # forced-interpreter range: "[JIT] NS_JIT_INTERP_RANGE: [68060000..6806f000) forced..."
        self.interp_ranges = []
        for mm in re.finditer(r"NS_JIT_INTERP_RANGE:\s*\[([0-9a-fA-F]{8})\.\.([0-9a-fA-F]{8})\)", self.text):
            self.interp_ranges.append((int(mm.group(1), 16), int(mm.group(2), 16)))
        for mm in re.finditer(r"NS_JIT_INTERP_RANGE=([0-9a-fA-F]+)-([0-9a-fA-F]+)", self.launch_env):
            rng = (int(mm.group(1), 16), int(mm.group(2), 16))
            if rng not in self.interp_ranges:
                self.interp_ranges.append(rng)
        # DECODE-TRACE liveness: "[DECODE-TRACE] LIVENESS: anchors fired NNx (instrument LIVE)"
        m = re.search(r"\[DECODE-TRACE\] LIVENESS: anchors fired (\d+)", self.text)
        self.dtrace_live = (int(m.group(1)) > 0) if m else False
        self.dtrace_receipt = decode_trace_receipt.parse(self.text)
        self.dtrace_present = ("[DECODE-TRACE]" in self.text) or self.dtrace_receipt["present"]
        # Shadow publication makes canonical immediate-use IJIT mandatory. Its
        # native entries do not pass through DECODE_TRACE, so a later 0 must
        # remain unmeasured unless an IJIT receipt or another observer covers it.
        self.vm_shadow_active = "[NW-VM-SHADOW] INSTALLED" in self.text
        # target hit counts from the atexit summary:
        #   "[DECODE-TRACE]   target 500dcbb4(alt 000dcbb4)            : 2 hits"
        self.target_hits = {}       # pc(int) -> hits(int)  (keyed on BOTH forms)
        for mm in re.finditer(
                r"\[DECODE-TRACE\]\s+target ([0-9a-fA-F]{8})\(alt ([0-9a-fA-F]{8})\)\s*:\s*(\d+) hits",
                self.text):
            pc  = int(mm.group(1), 16); alt = int(mm.group(2), 16); h = int(mm.group(3))
            self.target_hits[pc] = h
            self.target_hits[alt] = h
        # first-hit line index (temporal proxy) from "[DECODE-TRACE hit#1] pc=XXXXXXXX"
        self.first_hit_line = {}
        for idx, ln in enumerate(self.lines):
            mm = re.search(r"\[DECODE-TRACE hit#\d+\] pc=([0-9a-fA-F]{8})", ln)
            if mm:
                pc = int(mm.group(1), 16)
                self.first_hit_line.setdefault(pc, idx)
                self.first_hit_line.setdefault(alt_form(pc), idx)
        self.dtrace_observed_lines = {}
        for idx, ln in enumerate(self.lines):
            mm = re.match(r"\[DECODE-TRACE V2 hit#\d+\] pc=([0-9a-fA-F]{8}) unit=(decode-pre-handler|jit-block-leader)(?: |$)", ln)
            if mm:
                self.dtrace_observed_lines.setdefault((int(mm.group(1), 16), mm.group(2)), idx)
        # The authenticated immediate-use IJIT runs after VM shadow publication
        # outside the decoded-block observer.  A success receipt is therefore a
        # direct heavy-side PC hit; a missing decode trace in such a run is not a
        # certified negative.
        self.ijit_hits = {}
        self.ijit_first_hit_line = {}
        self.ijit_ranges = []       # (start, end-exclusive, first-line)
        self.ijit_trace_pcs = set()
        for mm in re.finditer(r"NS_GUEST_INSTRUCTION_A64_TRACE_PCS=([0-9a-fA-Fx;]+)",
                              self.launch_env):
            for token in mm.group(1).split(";"):
                if token:
                    self.ijit_trace_pcs.add(int(token, 0))
        for idx, ln in enumerate(self.lines):
            mm = re.search(r"\[GUEST-IJIT\] pc=([0-9a-fA-F]{8}) status=.*?\bend=([0-9a-fA-F]{8})", ln)
            if not mm:
                continue
            pc = int(mm.group(1), 16)
            end = int(mm.group(2), 16)
            self.ijit_hits[pc] = self.ijit_hits.get(pc, 0) + 1
            self.ijit_hits[alt_form(pc)] = self.ijit_hits[pc]
            self.ijit_first_hit_line.setdefault(pc, idx)
            self.ijit_first_hit_line.setdefault(alt_form(pc), idx)
            if end > pc and (end - pc) % 4 == 0:
                self.ijit_ranges.append((pc, end, idx))
        # Selector-0's authenticated VM shadow is a sealed, immediate-use
        # execution lane.  Its bounded receipt names *dispatch endpoints*, not
        # a contiguous decoded range: a non-linear exit must not accidentally
        # certify every PC numerically between entry and exit.  Record only the
        # two PCs that the receipt actually proves, plus its exact success
        # anchor, so a missing generic DECODE_TRACE result stays UNMEASURED.
        for idx, ln in enumerate(self.lines):
            mm = re.search(
                r"\[NW-VM-RECEIPT\] EDGE token=1 seq=\d+ entry=([0-9a-fA-F]{8}) exit=([0-9a-fA-F]{8})",
                ln)
            if not mm:
                mm = re.search(
                    r"\[NW-VM-RECEIPT\] ANCHOR token=1 pc=([0-9a-fA-F]{8}) exit=([0-9a-fA-F]{8})",
                    ln)
            if not mm:
                continue
            for text_pc in mm.groups():
                pc = int(text_pc, 16)
                self.ijit_hits[pc] = self.ijit_hits.get(pc, 0) + 1
                self.ijit_hits[alt_form(pc)] = self.ijit_hits[pc]
                self.ijit_first_hit_line.setdefault(pc, idx)
                self.ijit_first_hit_line.setdefault(alt_form(pc), idx)
        # WATCH events: "[WATCH] pc=... addr=AAAAAAAA value=VVVVVVVV (was WWWWWWWW ...)"
        self.watch_events = {}      # addr(int) -> list[(line_idx, value)]
        self.watch_armed = set()    # addrs that appear in a NS_JIT_WATCH_ADDR= env
        for mm in re.finditer(r"NS_JIT_WATCH_ADDR=([0-9a-fA-F,]+)", env_text):
            for a in mm.group(1).split(","):
                a = a.strip()
                if a:
                    self.watch_armed.add(int(a, 16))
        for idx, ln in enumerate(self.lines):
            mm = re.search(r"\[WATCH\].*addr=([0-9a-fA-F]{8}) value=([0-9a-fA-F]{8})", ln)
            if mm:
                addr = int(mm.group(1), 16); val = int(mm.group(2), 16)
                self.watch_events.setdefault(addr, []).append((idx, val))
        # park (0x68067ed4 outside banner lines) + stage logs
        self.park_hits = sum(
            1 for ln in self.lines
            if "68067ed4" in ln and not re.search(
                r"NRLIB-PEF-FINALIZE|CFM-CANARY|PARK-CLEAR past|BOOT-PROGRESS|trajdiff", ln))
        self.has_program8 = bool(re.search(r"program_max=8", self.text))
        self.has_dr68k = bool(re.search(r"dr68k=1|\[DR68K\] first instruction", self.text))

    def program8_line(self):
        for idx, ln in enumerate(self.lines):
            if "program_max=8" in ln: return idx
        return None
    def dr68k_line(self):
        for idx, ln in enumerate(self.lines):
            if re.search(r"dr68k=1|\[DR68K\] first instruction", ln): return idx
        return None
    def park_line(self):
        for idx, ln in enumerate(self.lines):
            if "68067ed4" in ln and not re.search(
                    r"NRLIB-PEF-FINALIZE|CFM-CANARY|PARK-CLEAR past|BOOT-PROGRESS|trajdiff", ln):
                return idx
        return None


def alt_form(pc):
    return (pc - RELOC_DELTA) if pc >= 0x50000000 else (pc + RELOC_DELTA)


# ================================================================ oracle PC-landmark trajectory
class OracleTraj:
    """Parsed /tmp/oracle.traj.jsonl from the QEMU pcs= landmark plugin.

    Two record types:
      {"_meta": {...}}                                    header (armed set etc.)
      {"pc_ss","pc_qemu","first_seq","hits", ...}         a REACHED landmark (optional main_weak
                                                          fields when produced with --compare)

    armed = the set of SS-form PCs the plugin was armed for. A PC in `armed` but
    absent from `reached` is an ORACLE TRUE-NEG (reached-not) — measured, not
    unmeasured. A PC not in `armed` is UNMEASURED (never armed on this capture)."""
    def __init__(self, path):
        self.path = path
        self.armed = set()          # ss-form PCs
        self.reached = {}           # ss-form pc -> {"first_seq","hits","pc_qemu",...}
        self.main_weak = {}         # ss-form pc -> {"reason", "obs"}
        self.semantic_armed = set()
        self.semantic_negative_armed = set()
        self.semantic_reached = {}
        self.semantic_rejected = {}
        semantic_candidates = {}
        self.meta = {}
        with open(path, errors="replace") as f:
            for ln in f:
                ln = ln.strip()
                if not ln:
                    continue
                obj = json.loads(ln)
                if "_meta" in obj:
                    self.meta = obj["_meta"]
                    for a in self.meta.get("armed_pcs_ss", []):
                        self.armed.add(int(a, 16) if isinstance(a, str) else a)
                    continue
                event_id = obj.get("event_id")
                if event_id is not None:
                    if obj.get("armed"):
                        self.semantic_armed.add(event_id)
                    if obj.get("negative_armed"):
                        self.semantic_negative_armed.add(event_id)
                    if obj.get("rejected"):
                        self.semantic_rejected[event_id] = obj.get("reason", "invalid receipt")
                    if obj.get("first_seq") is not None:
                        semantic_candidates[event_id] = obj
                    continue
                pc = obj.get("pc_ss")
                if pc is None:
                    continue
                pc = int(pc, 16) if isinstance(pc, str) else pc
                self.reached[pc] = obj
                self.armed.add(pc)  # reached implies armed
                if obj.get("main_weak"):
                    self.main_weak[pc] = {
                        "reason": obj.get("main_weak_reason") or "main-side sampled REACH row is WEAK",
                        "obs": obj.get("main_weak_obs"),
                    }
                else:
                    self.main_weak.pop(pc, None)
        for event_id, obj in semantic_candidates.items():
            if event_id in self.semantic_armed:
                self.semantic_reached[event_id] = obj
            else:
                self.semantic_rejected[event_id] = \
                    "semantic JSONL reached record lacks independently valid armed:true receipt"

    def verdict(self, ss_pc):
        """(verdict, detail) for an SS-form landmark PC."""
        forms = (ss_pc, alt_form(ss_pc))
        for f in forms:
            if f in self.reached:
                r = self.reached[f]
                detail = {"oracle_seq": r.get("first_seq"), "hits": r.get("hits"),
                          "pc_qemu": r.get("pc_qemu"),
                          "note": "QEMU pcs= landmark fired (real boot reached it)"}
                if r.get("main_weak"):
                    detail["main_weak"] = True
                    detail["main_weak_reason"] = (
                        r.get("main_weak_reason") or "main-side sampled REACH row is WEAK"
                    )
                    if r.get("main_weak_obs") is not None:
                        detail["main_weak_obs"] = r.get("main_weak_obs")
                return REACHED, detail
        for f in forms:
            if f in self.armed:
                return ORACLE_NEG, {"pc_qemu": hexs(ss_to_qemu(ss_pc)),
                                    "note": "QEMU pcs= plugin ARMED for this PC but it never "
                                            "executed on the real boot (measured reached-not)"}
        return None, None          # not armed -> caller falls back to UNMEASURED

    def semantic_verdict(self, event_id):
        if event_id in self.semantic_rejected:
            return UNMEASURED, {"reason": self.semantic_rejected[event_id]}
        if event_id in self.semantic_reached:
            r = self.semantic_reached[event_id]
            return REACHED, {"oracle_seq": r.get("first_seq"), "hits": r.get("hits"),
                             "event_id": event_id,
                             "note": "authenticated bounded semantic receipt fired"}
        if event_id in self.semantic_armed:
            if event_id in self.semantic_negative_armed:
                return ORACLE_NEG, {"event_id": event_id,
                                    "note": "authenticated bounded semantic receipt armed and closed"}
            return UNMEASURED, {"event_id": event_id,
                                "reason": "semantic arm did not close without overflow"}
        return None, None


SEM_REQUIRED = {
    "identity": "ptch420:7c20:d5e69250",
    "base": "authenticated",
    "postpublish": "1",
    "anchor": "ptch420-post-selector13",
    "liveness": "1",
    "read_fail": "0",
    "close_chain": "defer0-acquire-defer1-release-resume783a",
    "pc_convention": "r24-pc-plus-2",
}
SEM_EVENT_RE = re.compile(r"^[a-z0-9][a-z0-9._-]{0,63}$")


def _fields(line):
    return dict(re.findall(r"\b([a-z_]+)=([^\s]+)", line))


def _validate_sem_arm(fields):
    event_id = fields.get("event_id")
    if not event_id or not SEM_EVENT_RE.fullmatch(event_id):
        return event_id, "missing or invalid stable event_id", False
    for key, wanted in SEM_REQUIRED.items():
        got = fields.get(key)
        if got != wanted:
            return event_id, "semantic arm %s=%r, require %r" % (key, got, wanted), False
    for key in ("closed", "overflow"):
        if fields.get(key) not in ("0", "1"):
            return event_id, "semantic arm %s must be literal 0 or 1" % key, False
    negative_ready = fields["closed"] == "1" and fields["overflow"] == "0"
    return event_id, None, negative_ready


def fold_oracle_landmarks(log_paths, out_path):
    """Fold [LANDMARK]/[LANDMARK-ARM] lines from a QEMU pcs= capture into
    oracle.traj.jsonl. Returns (armed_ss, reached_count)."""
    armed_qemu = []
    reached = {}   # pc_qemu -> (first_seq, hits)
    semantic_armed = set()
    semantic_negative_armed = set()
    semantic_reached = {}
    semantic_rejected = {}
    arm_re    = re.compile(r"\[LANDMARK-ARM\]\s+idx=\d+\s+pc_qemu=0x([0-9a-fA-F]+)")
    hit_re    = re.compile(r"\[LANDMARK\]\s+seq=(\d+)\s+pc_qemu=0x([0-9a-fA-F]+)\s+hits=(\d+)\s+(\w+)")
    for path in log_paths:
        local_semantic_armed = set()
        local_semantic_hits = []
        local_semantic_rejected = {}
        with open(path, errors="replace") as f:
            for ln in f:
                if "[SEM-LANDMARK-ARM]" in ln:
                    event_id, reason, negative_ready = _validate_sem_arm(_fields(ln))
                    if reason:
                        local_semantic_rejected[event_id or "<invalid>"] = reason
                    else:
                        local_semantic_armed.add(event_id)
                        if negative_ready:
                            semantic_negative_armed.add(event_id)
                    continue
                if "[SEM-LANDMARK]" in ln:
                    fields = _fields(ln)
                    event_id = fields.get("event_id")
                    try:
                        seq = int(fields.get("seq", "")); hits = int(fields.get("hits", ""))
                    except ValueError:
                        local_semantic_rejected[event_id or "<invalid>"] = "invalid semantic hit seq/hits"
                        continue
                    local_semantic_hits.append((event_id, seq, hits))
                    continue
                m = arm_re.search(ln)
                if m:
                    v = int(m.group(1), 16)
                    if v not in armed_qemu:
                        armed_qemu.append(v)
                    continue
                m = hit_re.search(ln)
                if m:
                    seq = int(m.group(1)); v = int(m.group(2), 16); hits = int(m.group(3))
                    prev = reached.get(v)
                    # keep the FIRST-hit (lowest seq / "first" tag) as the reach seq;
                    # keep the MAX hits seen.
                    if prev is None:
                        reached[v] = [seq, hits]
                    else:
                        prev[0] = min(prev[0], seq)
                        prev[1] = max(prev[1], hits)
        # Authentication is capture-local. Never let an arm in one boot validate a hit
        # from another boot merely because both files were folded in one invocation.
        semantic_armed.update(local_semantic_armed)
        semantic_rejected.update(local_semantic_rejected)
        for event_id, seq, hits in local_semantic_hits:
            if event_id not in local_semantic_armed or hits < 1:
                key = event_id or "<invalid>"
                semantic_rejected.setdefault(
                    key, "semantic hit lacks valid arm in the same input log or positive hits")
                continue
            prev = semantic_reached.get(event_id)
            semantic_reached[event_id] = [seq, hits] if prev is None else \
                [min(seq, prev[0]), max(hits, prev[1])]
    armed_ss = [hexs(qemu_to_ss(v)) for v in armed_qemu]
    meta = {"_meta": {"rig": "qemu", "source": "QEMU landmark capture: %s" % ",".join(log_paths),
                      "captured_utc": None, "armed_pcs_ss": armed_ss,
                      "armed_count": len(armed_qemu), "reached_count": len(reached),
                      "semantic_armed_count": len(semantic_armed),
                      "semantic_reached_count": len(semantic_reached),
                      "rom_delta": hexs(QEMU_ROM_DELTA)}}
    with open(out_path, "w") as w:
        w.write(json.dumps(meta) + "\n")
        for v, (seq, hits) in sorted(reached.items(), key=lambda kv: kv[1][0]):
            rec = {"pc_ss": hexs(qemu_to_ss(v)), "pc_qemu": hexs(v),
                   "first_seq": seq, "hits": hits}
            w.write(json.dumps(rec) + "\n")
        for event_id in sorted(semantic_armed):
            rec = {"event_id": event_id, "armed": True,
                   "negative_armed": event_id in semantic_negative_armed}
            if event_id in semantic_reached:
                rec["first_seq"], rec["hits"] = semantic_reached[event_id]
            w.write(json.dumps(rec) + "\n")
        for event_id, reason in sorted(semantic_rejected.items()):
            w.write(json.dumps({"event_id": event_id, "rejected": True, "reason": reason}) + "\n")
    return armed_ss + ["event:" + e for e in sorted(semantic_armed)], \
        len(reached) + len(semantic_reached)


# ================================================================ heavy verdict per landmark
def ijit_receipt_for_pc(boot, pc):
    """Return an exact IJIT entry or sealed block receipt covering pc."""
    # A receipt names the full sealed native block.  Check that authoritative
    # interval before its entry alias so the diagnostic reports the real
    # instruction span rather than inventing an entry-sized four-byte range.
    for start, end, line in boot.ijit_ranges:
        if start <= pc < end:
            return 1, line, start, end
    for f in (pc, alt_form(pc)):
        if f in boot.ijit_hits:
            return boot.ijit_hits[f], boot.ijit_first_hit_line[f], f, f + 4
    return None

def heavy_pc_verdict(lm, boots):
    """PC landmark (kind R/A). Returns (verdict, detail)."""
    pc = lm["heavy"].get("pc")
    anchor = lm["heavy"].get("anchor")
    leader = bool(lm["heavy"].get("leader"))
    best = None
    for b in boots:
        forms = (pc, alt_form(pc))
        ijit = ijit_receipt_for_pc(b, pc)
        if ijit:
            ijit_hits, ijit_line, ijit_start, ijit_end = ijit
            return REACHED, {"boot": os.path.basename(b.path), "hits": ijit_hits,
                             "heavy_seq": ijit_line,
                             "anchor_hits": _anchor_hits(anchor, b),
                             "note": "GUEST-IJIT sealed receipt %s..%s" %
                                     (hexs(ijit_start), hexs(ijit_end))}
        if b.dtrace_receipt["present"]:
            # V2 identity is an actually observed address. Neither the requested
            # alias nor a manifest's leader flag substitutes for a hook witness.
            observed = decode_trace_receipt.observation(b.dtrace_receipt, pc)
            if observed["status"] == "OBSERVED":
                return REACHED, {"boot": os.path.basename(b.path), "hits": observed["count"],
                                 "observed_pc": hexs(observed["address"]), "unit": observed["unit"],
                                 "heavy_seq": b.dtrace_observed_lines.get((pc, observed["unit"])),
                                 "note": observed["reason"]}
            best = (UNMEASURED, {"boot": os.path.basename(b.path),
                                 "reason": observed["reason"], "observations": observed["observations"]})
            continue  # never feed vector/attempt/zero rows to a legacy certificate
        hits = next((b.target_hits[f] for f in forms if f in b.target_hits), None)
        if hits is None:
            continue
        # Preserve the separate historical IJIT receipt path; this is not a
        # DECODE-TRACE certificate. V2 rows cannot enter it (above).
        if hits == 0 and pc in b.ijit_trace_pcs and b.ijit_hits:
            best = (TRUE_NEG, {"boot": os.path.basename(b.path), "hits": 0,
                               "note": "bounded IJIT receipt armed but no sealed block covered pc"})
            continue
        best = (UNMEASURED, {"boot": os.path.basename(b.path), "hits": hits,
                             "reason": "legacy DECODE-TRACE aggregate has unknown observation units; "
                                       "anchors, NO_CHAIN and manifest leader flags cannot certify it"})
    if best:
        return best
    return UNMEASURED, {"reason": "no HEAVY boot traced pc %s (add it to a DECODE_TRACE partition)"
                        % hexs(pc), "recipe": "see --emit-heavy-recipes"}

def _anchor_hits(anchor, boot):
    if anchor is None:
        return None
    for f in (anchor, alt_form(anchor)):
        if f in boot.target_hits:
            return boot.target_hits[f]
    return None

def _why_uncertified(leader, ah, boot, interp_cov=False):
    r = []
    if not leader and not interp_cov:
        r.append("not a leader and PC outside any boot INTERP_RANGE (mid-block false-0 risk)")
    if ah is None: r.append("anchor not co-traced this boot")
    elif ah < 1:   r.append("anchor 0 hits (decode-cache didn't reach neighborhood)")
    if not boot.no_chain:    r.append("NS_JIT_NO_CHAIN not in env")
    if not boot.dtrace_live: r.append("DECODE-TRACE liveness anchors did not fire")
    return "; ".join(r) or "uncertified"

def _store_predicate(lm):
    """Return the optional fixed-cell value predicate in normalized form.

    ``width`` is the width of the architecturally fixed cell being compared,
    not a claim about the instruction that produced a HEAVY WATCH sample (the
    WATCH receipt does not carry an access size).  Keeping the matcher here
    makes the QEMU trace-DB and HEAVY log apply exactly the same value rule.
    """
    p = lm.get("store_predicate")
    if p is None:
        return None
    return (p["width"], p["mask"], p["value"])

def _store_value_matches(value, observed_width, predicate):
    if predicate is None:
        return value != 0
    width, mask, wanted = predicate
    if observed_width < width:
        return False
    # Guest cells are big-endian.  HEAVY WATCH reports the enclosing 32-bit
    # word at the watched address (BootDrive -> 0x8023ffff), whereas QEMU's
    # sz=2 store record reports the halfword itself (0x8023).  Normalize both
    # to the fixed cell before applying the shared mask/value predicate.
    value >>= (observed_width - width) * 8
    width_mask = (1 << (width * 8)) - 1
    return (value & width_mask & mask) == (wanted & mask)

def heavy_store_verdict(lm, boots):
    """Store landmark (kind S). WATCH is engine-independent -> reliable."""
    addr = lm["heavy"].get("store")
    if isinstance(addr, str):
        addr = int(addr, 16)
    watch = lm["heavy"].get("watch")
    wa = int(watch, 16) if isinstance(watch, str) else (watch if watch is not None else addr)
    predicate = _store_predicate(lm)
    for b in boots:
        # WATCH_ADDR is the observation boundary.  Do not transfer evidence
        # from the store proxy (or any nearby cell) when a manifest names a
        # distinct watch address: fixed-cell predicates are meaningful only at
        # the exact address that the engine-independent watcher observed.
        evs = b.watch_events.get(wa)
        if evs:
            matches = [(i, v) for (i, v) in evs if _store_value_matches(v, 4, predicate)]
            if matches:
                return REACHED, {"boot": os.path.basename(b.path), "heavy_seq": matches[0][0],
                                 "value": hexs(matches[0][1]),
                                 "note": "WATCH fired (first matching fixed-cell value)"}
    if predicate is not None:
        # A predicate miss is a measured negative only when one boot proves
        # both halves of the observation contract: this exact address was
        # armed, and the same engine-independent WATCH produced live writes at
        # it.  Nonmatching writes are the positive liveness control; arming
        # alone, events at another address, or evidence split across boots is
        # insufficient.
        for b in boots:
            evs = b.watch_events.get(wa) or []
            if wa in b.watch_armed and evs:
                return TRUE_NEG, {"boot": os.path.basename(b.path),
                                  "writes": len(evs), "watch": hexs(wa),
                                  "note": "exact WATCH armed and live; all writes missed fixed-cell predicate"}
        return UNMEASURED, {"reason": "no HEAVY WATCH event matched fixed-cell predicate",
                            "store": hexs(addr), "watch": hexs(wa), "width": predicate[0],
                            "mask": hexs(predicate[1]), "value": hexs(predicate[2])}
    # not fired anywhere -> certify TRUE_NEG only if a boot ARMED this addr
    for b in boots:
        if wa in b.watch_armed or addr in b.watch_armed:
            return TRUE_NEG, {"boot": os.path.basename(b.path),
                              "note": "WATCH armed but never fired (engine-independent -> certified)"}
    return UNMEASURED, {"reason": "no HEAVY boot armed NS_JIT_WATCH_ADDR=%s" % (watch or hexs(addr)),
                        "recipe": "boot 8-gate+FINALIZE with NS_JIT_TRACE_RING=1 NS_JIT_WATCH_ADDR=%s"
                                  % (watch or hexs(addr))}

def heavy_log_verdict(lm, boots):
    """L landmark (program_max / DR68K)."""
    pat = lm["heavy"].get("log")
    if not pat:
        return UNMEASURED, {"reason": "no heavy.log pattern"}
    for b in boots:
        for idx, ln in enumerate(b.lines):
            if re.search(pat, ln):
                return REACHED, {"boot": os.path.basename(b.path), "heavy_seq": idx}
    # absent: certify TRUE_NEG only if the boot clearly ran further (park reached) -> the
    # pre-park L landmark must have fired; absence w/ park = a real negative. Else UNMEASURED.
    for b in boots:
        if b.park_hits > 0 or b.has_dr68k:
            return TRUE_NEG, {"boot": os.path.basename(b.path),
                              "note": "boot advanced past this stage yet log absent (certified)"}
    return UNMEASURED, {"reason": "no boot reached a later stage to certify absence"}

def heavy_inv_verdict(lm, boots):
    for b in boots:
        if b.park_hits > 0:
            return REACHED, {"boot": os.path.basename(b.path), "heavy_seq": b.park_line(),
                             "park_hits": b.park_hits}
    return UNMEASURED, {"reason": "no boot recorded the park 0x68067ed4"}


# ================================================================ oracle verdict per landmark
def oracle_verdict(lm, db, traj=None):
    kind = lm["kind"]
    q = lm.get("qemu", {}) or {}
    if kind == "INV":
        # INV = HEAVY-only pathology. If the pcs= plugin was armed for it and it
        # DID fire on the real boot, that's a real cross-rig fact worth surfacing,
        # but it is never a divergence candidate -> keep NEVER for the engine.
        return NEVER, {"note": "HEAVY-only pathology; not a divergence candidate"}
    if kind == "L":
        return UNMEASURED, {"reason": "oracle has no equivalent log line (%s)" % (q.get("log"),),
                            "recipe": "N/A (L landmark is HEAVY-side stage marker)"}
    if kind == "E":
        if traj is None:
            return UNMEASURED, {"reason": "semantic oracle trajectory not supplied"}
        verdict = traj.semantic_verdict(lm["event_id"])
        if verdict[0] is not None:
            return verdict
        return UNMEASURED, {"reason": "semantic event %s was not validly armed" % lm["event_id"]}
    # PC landmark (R/A/N): the QEMU pcs= plugin trajectory is the primary oracle.
    if kind in ("R", "A", "N") and traj is not None:
        pc = (lm.get("heavy") or {}).get("pc")
        if pc is not None:
            tv, td = traj.verdict(pc)
            if tv is not None:
                return tv, td      # REACHED or ORACLE_NEG (measured)
        # armed-set didn't cover it -> fall through to store-proxy / UNMEASURED
    # store landmark, or a PC landmark carrying a store proxy
    store = q.get("store")
    if store is not None and db is not None:
        v = db.coverage_verdict(store)
        if v == "captured":
            predicate = _store_predicate(lm)
            stores = db.stores_to(store)
            # Preserve the original event-only semantics for legacy store rows;
            # value filtering is opt-in through an explicit predicate.
            matches = stores if predicate is None else [
                s for s in stores if _store_value_matches(s.value, s.sz, predicate)]
            if matches:
                first = matches[0]
                return REACHED, {"oracle_seq": first.seq, "value": hexs(first.value),
                                 "writer": first.writer_pc_ss, "coverage": v,
                                 "note": "trace-DB first matching fixed-cell store"}
            if predicate is not None:
                return UNMEASURED, {"coverage": v,
                                    "reason": "no oracle store matched fixed-cell predicate",
                                    "store": hexs(store), "width": predicate[0],
                                    "mask": hexs(predicate[1]), "value": hexs(predicate[2])}
        if v in ("no-store-in-capture",):
            return UNMEASURED, {"coverage": v,
                                "reason": "cell watched but no store landed -> not a working-boot event here",
                                "recipe": "verify region_set covers the true event cell"}
        return UNMEASURED, {"coverage": v,
                            "reason": "cell outside trace-DB region_set (uncaptured)",
                            "recipe": "recapture trace-DB with a region_set covering %s" % hexs(store)}
    if kind in ("R", "A", "N"):
        # PC-only oracle landmark: needs the QEMU pcs= plugin (not built in v1).
        proxy = "virt %s" % hexs((lm["heavy"].get("pc") or 0) - RELOC_DELTA) if kind == "R" \
                else "identity VA %s" % hexs(lm["heavy"].get("pc"))
        return UNMEASURED, {"reason": "PC-only oracle landmark (%s); QEMU pcs= plugin not armed" % proxy,
                            "recipe": "build the QEMU pcs= TB-exec plugin (design §4) and capture "
                                      "/tmp/oracle.traj.jsonl, OR find a store proxy in the trace-DB"}
    if kind == "S":
        # store landmark whose cell is outside the trace-DB region_set (e.g. [0x1da4]).
        h = (lm.get("heavy") or {}).get("store")
        return UNMEASURED, {"reason": "store cell %s not in oracle trace-DB region_set" % hexs(h),
                            "recipe": "recapture the oracle trace-DB with a region_set covering %s"
                                      % hexs(h)}
    return UNMEASURED, {"reason": "unhandled kind %s" % kind}


# ================================================================ helpers
def hexs(v):
    if v is None:
        return None
    if isinstance(v, str):
        v = int(v, 16)
    return "0x%08x" % (v & 0xffffffff)

def heavy_verdict(lm, boots):
    k = lm["kind"]
    if k == "L":   return heavy_log_verdict(lm, boots)
    if k == "S":   return heavy_store_verdict(lm, boots)
    if k == "INV": return heavy_inv_verdict(lm, boots)
    if k == "E":   return heavy_semantic_verdict(lm, boots)
    return heavy_pc_verdict(lm, boots)                 # R / A / N


def heavy_semantic_verdict(lm, boots):
    event_id = lm["event_id"]
    best = None
    for b in boots:
        if event_id in b.semantic_rejected:
            if best is None:
                best = (UNMEASURED, {"boot": os.path.basename(b.path),
                                      "reason": b.semantic_rejected[event_id]})
            continue
        if event_id in b.semantic_reached:
            seq, hits, line = b.semantic_reached[event_id]
            return REACHED, {"boot": os.path.basename(b.path), "event_id": event_id,
                             "heavy_seq": seq, "hits": hits, "line": line,
                             "note": "authenticated bounded semantic receipt fired"}
        if event_id in b.semantic_armed:
            if event_id in b.semantic_negative_armed:
                best = (TRUE_NEG, {"boot": os.path.basename(b.path), "event_id": event_id,
                                   "note": "authenticated bounded semantic receipt armed and closed"})
            elif best is None:
                best = (UNMEASURED, {"boot": os.path.basename(b.path), "event_id": event_id,
                                     "reason": "semantic arm did not close without overflow"})
    return best or (UNMEASURED, {"reason": "no valid semantic arm for %s" % event_id})


# ================================================================ manifest lint
def lint_manifest(mani):
    errs = []
    seen = set()
    seen_events = set()
    if not mani["landmarks"]:
        errs.append("manifest has no landmarks (wrong schema or empty ladder)")
    for lm in mani["landmarks"]:
        nm = lm.get("name")
        if nm in seen:
            errs.append("duplicate landmark name: %s" % nm)
        seen.add(nm)
        kind = lm.get("kind")
        if kind not in ("L", "R", "A", "N", "S", "E", "INV"):
            errs.append("%s: bad kind %r" % (nm, kind))
        if lm.get("store_predicate") is not None and kind != "S":
            errs.append("%s: store_predicate is supported only for kind S" % nm)
        if kind == "E":
            event_id = lm.get("event_id")
            if not isinstance(event_id, str) or not SEM_EVENT_RE.fullmatch(event_id):
                errs.append("%s: kind E needs stable event_id [a-z0-9._-], max 64" % nm)
            elif event_id in seen_events:
                errs.append("duplicate semantic event_id: %s" % event_id)
            else:
                seen_events.add(event_id)
            if (lm.get("heavy") or {}).get("pc") is not None or \
                    (lm.get("qemu") or {}).get("pc") is not None:
                errs.append("%s: kind E rejects run-local/fake PC equivalence" % nm)
        # System-RAM PC as a cross-rig PC landmark is the 9.2.1-vs-9.0.1 trap.
        if kind in ("R", "A", "N"):
            pc = (lm.get("heavy") or {}).get("pc")
            if pc is None:
                errs.append("%s: kind %s needs heavy.pc" % (nm, kind))
            elif (pc >> 28) == 0x1 or (pc < 0x10000000 and pc >= 0x02000000):
                errs.append("%s: PC %s is guest-RAM (0x1xxxxxxx) — NOT a cross-rig landmark "
                            "(reject per design §cross-rig)" % (nm, hexs(pc)))
            # arena must be 0x6806xxxx, ROM 0x50xxxxxx
            if kind == "A" and not (0x68000000 <= pc <= 0x68ffffff):
                errs.append("%s: kind A pc %s not in arena range" % (nm, hexs(pc)))
            if kind == "R" and not (0x50000000 <= pc <= 0x50ffffff):
                errs.append("%s: kind R pc %s not in ROM range" % (nm, hexs(pc)))
            # N is the loaded NanoKernel's physical executable image.  It is
            # distinct from guest System RAM: the same authenticated image is
            # visible at 0x00fxxxxx on both rigs, while 0x1xxxxxxx is not.
            if kind == "N" and not (0x00f00000 <= pc <= 0x00ffffff):
                errs.append("%s: kind N pc %s not in relocated-NK range" % (nm, hexs(pc)))
        if kind == "S":
            if (lm.get("heavy") or {}).get("store") is None:
                errs.append("%s: kind S needs heavy.store" % nm)
            pred = lm.get("store_predicate")
            if pred is not None:
                if not isinstance(pred, dict):
                    errs.append("%s: store_predicate must be a map" % nm)
                    continue
                missing = [k for k in ("width", "mask", "value") if pred.get(k) is None]
                if missing:
                    errs.append("%s: store_predicate needs explicit %s" %
                                (nm, ", ".join(missing)))
                else:
                    width = pred["width"]
                    mask = pred["mask"]
                    value = pred["value"]
                    if width not in (1, 2, 4):
                        errs.append("%s: store_predicate width must be 1, 2, or 4 bytes" % nm)
                    elif not isinstance(mask, int) or not isinstance(value, int):
                        errs.append("%s: store_predicate mask/value must be integers" % nm)
                    else:
                        width_mask = (1 << (width * 8)) - 1
                        if mask < 0 or mask > width_mask:
                            errs.append("%s: store_predicate mask exceeds width" % nm)
                        if value < 0 or value > width_mask:
                            errs.append("%s: store_predicate value exceeds width" % nm)
    return errs


# ================================================================ recipes
def emit_recipes(mani):
    """Partition PC landmarks into DECODE_TRACE boots (<=16 PCs, one INTERP_RANGE each)
    and store landmarks into WATCH boots (<=4 addrs). Print ss-slot-boot commands."""
    rom_pcs, arena_pcs, store_addrs = [], [], []
    for lm in mani["landmarks"]:
        h = lm.get("heavy") or {}
        if lm["kind"] == "R" and h.get("pc"):
            rom_pcs.append((lm["name"], h["pc"], h.get("anchor")))
        elif lm["kind"] in ("A", "N", "INV") and h.get("pc"):
            arena_pcs.append((lm["name"], h["pc"], h.get("anchor")))
        elif lm["kind"] == "S" and h.get("watch"):
            store_addrs.append((lm["name"], h["watch"]))
    base = ("SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline "
            "--label trajdiff-%s --timeout 60 \\\n"
            "  --env 'NS_M18_NRLIB_PEF_FINALIZE=1 %s'")
    print("# ss-trajdiff HEAVY capture recipes (8-gate HEAVY + NRLIB_PEF_FINALIZE=1)")
    print("# ---- DECODE_TRACE: ROM prefix (rows R) ----")
    # ROM: anchors + targets; interp over the CFM cluster; NO_CHAIN certifies TRUE_NEG
    rt = ";".join("0x%08x" % p for _, p, _ in rom_pcs)
    ranchors = ";".join(sorted({"0x%08x" % a for _, _, a in rom_pcs if a and a >= 0x50000000}))
    print(base % ("romA",
        "NS_JIT_NO_CHAIN=1 NS_JIT_INTERP_RANGE=500dc000-500ea000 "
        "NS_M18_DECODE_TRACE=%s;%s" % (rt, ranchors)))
    print()
    print("# ---- DECODE_TRACE: arena (rows A/INV) ----")
    at = ";".join("0x%08x" % p for _, p, _ in arena_pcs)
    # positive-control / anchor: 0x6806d780 runs 1011x per s165 findings
    print(base % ("arena",
        "NS_JIT_NO_CHAIN=1 NS_JIT_INTERP_RANGE=68060000-6806f000 "
        "NS_M18_DECODE_TRACE=%s;0x6806d780" % at))
    print()
    print("# ---- WATCH: store landmarks (rows S), <=4 per boot ----")
    for gi in range(0, len(store_addrs), 4):
        grp = store_addrs[gi:gi+4]
        addrs = ",".join(a for _, a in grp)
        names = ",".join(n for n, _ in grp)
        print("# %s" % names)
        print(base % ("watch%d" % (gi // 4),
            "NS_JIT_TRACE_RING=1 NS_JIT_WATCH_DUMPS=0 NS_JIT_WATCH_ADDR=%s" % addrs))
        print()


# ================================================================ divergence engine
def analyze(mani, boots, db, traj=None):
    rows = []
    for lm in mani["landmarks"]:
        ov, od = oracle_verdict(lm, db, traj)
        hv, hd = heavy_verdict(lm, boots)
        rows.append({"name": lm["name"], "kind": lm["kind"],
                     "oracle": {"verdict": ov, **od},
                     "heavy":  {"verdict": hv, **hd},
                     "expect_order_after": lm.get("expect_order_after")})

    # first_divergence = earliest row (ladder order) oracle=REACHED & heavy=TRUE_NEG.
    first_div = None
    last_agreed = None
    fd_idx = None
    for idx, r in enumerate(rows):
        ov = r["oracle"]["verdict"]; hv = r["heavy"]["verdict"]
        if ov == REACHED and hv == REACHED:
            last_agreed = r["name"]
        if ov == REACHED and hv == TRUE_NEG:
            first_div = {"name": r["name"], "last_agreed": last_agreed, "certified": True,
                         "note": "oracle REACHED & HEAVY certified TRUE_NEG"}
            fd_idx = idx
            break
    # earliest-blockers = every UPSTREAM row (before the certified divergence, or the whole
    # ladder if none) that is NOT confirmed-agreed (both REACHED) and is a real candidate
    # (not INV / not oracle-NEVER). These are the coverage holes that PREVENT crowning an
    # earliest root — each names the missing measurement + recipe. This is the anti-re-rooting
    # core: a downstream certified divergence can NEVER be called "the root" while an upstream
    # row is unmeasured.
    scan_hi = fd_idx if fd_idx is not None else len(rows)
    blockers = []
    for r in rows[:scan_hi]:
        ov = r["oracle"]["verdict"]; hv = r["heavy"]["verdict"]
        if r["kind"] == "INV" or ov == NEVER:
            continue
        # L landmarks are HEAVY-side stage markers; the oracle has no equivalent log
        # line so its verdict is UNMEASURED BY CONSTRUCTION. When HEAVY reached the
        # stage AND a certified divergence exists DOWNSTREAM (=> the oracle demonstrably
        # progressed past this stage to reach the divergence landmark), both rigs
        # provably passed it — it is not a real coverage hole. A HEAVY miss on an L row
        # (heavy != REACHED) IS a real regression and stays a blocker.
        if r["kind"] == "L" and hv == REACHED and first_div is not None:
            continue
        # A blocker is a genuine COVERAGE HOLE (something UNMEASURED on either rig).
        # A row that is FULLY MEASURED on both sides — oracle in {REACHED, ORACLE_NEG}
        # AND heavy in {REACHED, TRUE_NEG} — is NOT a hole even when the two disagree
        # or agree-on-skip; it just isn't the earliest certified divergence.
        oracle_measured = ov in (REACHED, ORACLE_NEG)
        heavy_measured  = hv in (REACHED, TRUE_NEG)
        if oracle_measured and heavy_measured:
            continue
        blockers.append({"name": r["name"], "oracle": ov, "heavy": hv,
                         "missing": _blocker_missing(r),
                         "recipe": r["oracle"].get("recipe") or r["heavy"].get("recipe")})

    # order inversions (weaker): both reached but heavy order violates expect_order_after
    order_inv = []
    name_seq = {r["name"]: r["heavy"].get("heavy_seq") for r in rows}
    for r in rows:
        pred = r["expect_order_after"]
        if not pred: continue
        a = name_seq.get(pred); b = name_seq.get(r["name"])
        if (r["heavy"]["verdict"] == REACHED and
                rows_reached(rows, pred) and a is not None and b is not None and b < a):
            order_inv.append({"landmark": r["name"], "before": pred,
                              "heavy_seq": b, "pred_seq": a})

    inverted_reached = [r["name"] for r in rows
                        if r["kind"] == "INV" and r["heavy"]["verdict"] == REACHED]

    # verdict: DIVERGED only when a certified divergence has NO upstream coverage hole;
    # UNDETERMINED when a divergence exists (or not) but upstream rows are unmeasured;
    # AGREE when the whole ladder is both-REACHED with no divergence.
    if first_div and not blockers:
        verdict = "DIVERGED"
    elif first_div and blockers:
        verdict = "UNDETERMINED"
    elif blockers:
        verdict = "UNDETERMINED"
    else:
        verdict = "AGREE"

    coverage = _coverage(rows, boots)
    main_weak_rows = [r["name"] for r in rows if r["oracle"].get("main_weak")]
    return {
        "manifest": mani.get("manifest"),
        "landmarks": rows,
        "first_divergence": first_div,
        "earliest_uncertain_blockers": blockers,
        "order_inversions": order_inv,
        "inverted_reached": inverted_reached,
        "main_weak_rows": main_weak_rows,
        "triggers": triggers_for(first_div, rows, db, mani),
        "coverage": coverage,
        "verdict": verdict,
        "verdict_explain": _verdict_explain(verdict, first_div, blockers),
    }

def rows_reached(rows, name):
    for r in rows:
        if r["name"] == name:
            return r["heavy"]["verdict"] == REACHED
    return False

def _blocker_missing(r):
    miss = []
    if r["oracle"]["verdict"] == UNMEASURED:
        miss.append("oracle-reach (%s)" % r["oracle"].get("reason", ""))
    if r["heavy"]["verdict"] == UNMEASURED:
        why = r["heavy"].get("reason", "")
        if r["oracle"].get("main_weak"):
            w = "main-side REACH WEAK (%s)" % r["oracle"].get("main_weak_reason", "")
            why = ("%s; %s" % (why, w)) if why else w
        miss.append("heavy-reach (%s)" % why)
    if not miss:   # e.g. heavy TRUE_NEG + oracle UNMEASURED already caught; or oracle REACHED+heavy TRUE_NEG upstream
        miss.append("oracle=%s heavy=%s" % (r["oracle"]["verdict"], r["heavy"]["verdict"]))
    return "; ".join(miss)

def _order_index(rows, name):
    for i, r in enumerate(rows):
        if r["name"] == name: return i
    return -1

def _coverage(rows, boots):
    measured = sum(1 for r in rows if r["heavy"]["verdict"] in (REACHED, TRUE_NEG))
    unmeasured_h = [r["name"] for r in rows if r["heavy"]["verdict"] == UNMEASURED]
    unmeasured_o = [r["name"] for r in rows
                    if r["oracle"]["verdict"] == UNMEASURED and r["kind"] not in ("L", "INV")]
    return {"landmarks_total": len(rows),
            "heavy_measured": measured,
            "heavy_unmeasured": unmeasured_h,
            "oracle_unmeasured": unmeasured_o,
            "boots_used": [os.path.basename(b.path) for b in boots]}

def _verdict_explain(verdict, first_div, blockers):
    if verdict == "AGREE":
        return "no certified divergence and no unmeasured blockers on the ladder."
    if verdict == "DIVERGED":
        return ("first certified divergence at '%s' (last agreed: %s); no earlier unmeasured row."
                % (first_div["name"], first_div.get("last_agreed")))
    # UNDETERMINED
    parts = []
    if first_div:
        parts.append("a certified divergence exists at '%s'" % first_div["name"])
    if blockers:
        parts.append("but earlier rows are UNMEASURED: " +
                     "; ".join("%s [missing %s]" % (b["name"], b["missing"]) for b in blockers))
    return ". ".join(parts) + ". Cannot crown an earliest root until the named measurements exist."


# ================================================================ trigger-set
def triggers_for(first_div, rows, db, mani):
    """For the interval (last_agreed, first_divergence): the candidate coupled preconditions.
    v1: the trace-DB writers active in the interval + a known-branch note where the design
    already pinned it (s165 gate). Best-effort; capstone branch-extraction is a follow-up."""
    if not first_div:
        return {"note": "no certified divergence -> no interval to characterize"}
    fd = first_div["name"]
    la = first_div.get("last_agreed")
    out = {"interval": [la, fd], "candidates": [], "notes": []}
    # If the divergence row is the s165 switchisa gate, surface the pinned branch trigger.
    lm = next((l for l in mani["landmarks"] if l["name"] == fd), None)
    if lm and lm.get("heavy", {}).get("pc") in (0x6806c4b8, 0x6806c440):
        out["candidates"].append({
            "pc": "0x6806c490", "insn": "beqlr cr7",
            "cr_source": "cmpw r7,r6 <- r25-state (cr7 SO=1 / r25=0x27 every HEAVY entry)",
            "source": "docs s165 findings (0x6806c440 falls through on oracle; HEAVY returns at beqlr cr7)"})
        out["notes"].append("s165 gate: HEAVY enters 0x6806c440 but beqlr cr7 returns; "
                            "the r25 register-state is the coupled precondition.")
    # trace-DB writers active between the interval's oracle seqs (if store-anchored)
    if db is not None:
        oseq = _oracle_seq(rows, fd)
        pseq = _oracle_seq(rows, la)
        if oseq is not None:
            lo = pseq if pseq is not None else max(0, oseq - 200)
            writers = {}
            for s in db.stores:
                if lo <= s.seq <= oseq:
                    writers.setdefault(s.writer_pc_ss or "unmapped", 0)
                    writers[s.writer_pc_ss or "unmapped"] += 1
            out["interval_writers"] = sorted(
                ({"writer": w, "stores": c} for w, c in writers.items()),
                key=lambda x: -x["stores"])[:12]
    return out

def _oracle_seq(rows, name):
    for r in rows:
        if r["name"] == name:
            return r["oracle"].get("oracle_seq")
    return None


# ================================================================ human render
def human(res):
    print("== ss-trajdiff: %s ==" % res.get("manifest"))
    print("%-26s %-11s %-11s" % ("landmark", "oracle", "heavy"))
    for r in res["landmarks"]:
        note = r["heavy"].get("note") or r["heavy"].get("reason") or ""
        if r["oracle"].get("main_weak"):
            note = ("%s [main-REACH WEAK]" % note).strip()
        print("  %-24s %-11s %-11s  %s" % (
            r["name"], r["oracle"]["verdict"], r["heavy"]["verdict"], note))
    print()
    fd = res["first_divergence"]
    if fd:
        print("FIRST DIVERGENCE (certified): %s   (last agreed: %s)" % (fd["name"], fd.get("last_agreed")))
    else:
        print("FIRST DIVERGENCE: none certified")
    if res["earliest_uncertain_blockers"]:
        print("UNMEASURED BLOCKERS (upstream, prevent crowning earliest root):")
        for b in res["earliest_uncertain_blockers"]:
            print("  - %s: missing %s" % (b["name"], b["missing"]))
            if b.get("recipe"): print("      recipe: %s" % b["recipe"])
    if res["inverted_reached"]:
        print("INVERTED (HEAVY-only) reached: %s" % ", ".join(res["inverted_reached"]))
    print("VERDICT: %s" % res["verdict"])
    print("  %s" % res["verdict_explain"])
    tr = res["triggers"]
    if tr.get("candidates"):
        print("TRIGGER-SET for interval %s:" % (tr.get("interval"),))
        for c in tr["candidates"]:
            print("  %s  %s  <- %s" % (c["pc"], c["insn"], c["cr_source"]))
    cov = res["coverage"]
    print("COVERAGE: heavy_measured=%d/%d  heavy_unmeasured=%s  oracle_unmeasured=%s"
          % (cov["heavy_measured"], cov["landmarks_total"],
             cov["heavy_unmeasured"], cov["oracle_unmeasured"]))


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(description="control-flow first-divergence differ (#101)")
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--oracle-tracedb", default=None, help="trace-DB .jsonl for store landmarks")
    ap.add_argument("--oracle-traj", "--oracle", dest="oracle_traj", default=None,
                    help="QEMU pcs= plugin PC-landmark trajectory (oracle.traj.jsonl)")
    ap.add_argument("--heavy", action="append", default=[], help="HEAVY boot.log (repeatable; globs ok)")
    ap.add_argument("--emit-heavy-recipes", action="store_true")
    ap.add_argument("--fold-oracle-landmarks", metavar="QEMU_LOG", default=None,
                    help="fold [LANDMARK] lines from a QEMU pcs= capture -> --out oracle.traj.jsonl "
                         "(accepts a glob); requires --out")
    ap.add_argument("--out", default=None, help="output path for --fold-oracle-landmarks")
    ap.add_argument("--lint", action="store_true")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    if args.fold_oracle_landmarks:
        if not args.out:
            sys.exit("--fold-oracle-landmarks requires --out")
        logs = sorted(glob.glob(args.fold_oracle_landmarks)) or [args.fold_oracle_landmarks]
        armed, nreached = fold_oracle_landmarks(logs, args.out)
        sys.stderr.write("[ss-trajdiff] folded %d log(s) -> %s: armed=%d reached=%d\n"
                         % (len(logs), args.out, len(armed), nreached))
        print(args.out)
        return

    mani = load_manifest(args.manifest)
    errs = lint_manifest(mani)
    if errs:
        sys.stderr.write("MANIFEST LINT FAILED:\n" + "\n".join("  - " + e for e in errs) + "\n")
        if args.lint:
            sys.exit(2)
        sys.exit(2)
    if args.lint:
        print("manifest lint OK: %d landmarks" % len(mani["landmarks"]))
        # Best-effort byte-world preflight: refuse a 68k landmark armed for a PPC-exec
        # pcs= oracle capture (the 2026-07-16 trap). Non-fatal here if the ROM dump is
        # absent or capstone is missing — preflight-landmarks.py is the standalone gate.
        try:
            import subprocess
            here = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
            r = subprocess.run([sys.executable, os.path.join(here, "diagnostics/preflight-landmarks.py"),
                                args.manifest, "--warn-only"],
                               capture_output=True, text=True)
            if r.stdout:
                sys.stdout.write(r.stdout)
        except Exception as e:
            sys.stderr.write("[ss-trajdiff] landmark world-preflight skipped: %s\n" % e)
        return
    if args.emit_heavy_recipes:
        emit_recipes(mani)
        return

    db = None
    if args.oracle_tracedb:
        db = tdb().TraceDB.load(args.oracle_tracedb)

    traj = None
    if args.oracle_traj:
        if os.path.exists(args.oracle_traj):
            traj = OracleTraj(args.oracle_traj)
        elif not args.json:
            sys.stderr.write("[ss-trajdiff] WARNING: --oracle-traj %s not found -> PC landmarks UNMEASURED\n"
                             % args.oracle_traj)

    boot_paths = []
    for h in args.heavy:
        boot_paths.extend(sorted(glob.glob(h)) or [h])
    boots = [HeavyBoot(p) for p in boot_paths if os.path.exists(p)]
    if not boots and not args.json:
        sys.stderr.write("[ss-trajdiff] WARNING: no HEAVY boot logs -> all heavy verdicts UNMEASURED\n")

    res = analyze(mani, boots, db, traj)
    if traj is not None:
        res["oracle_traj"] = {"path": traj.path, "armed": len(traj.armed),
                              "reached": len(traj.reached), "main_weak": len(traj.main_weak),
                              "meta": traj.meta}
    if db is not None:
        res["oracle_provenance"] = db.staleness()
    if args.json:
        print(json.dumps(res, indent=2))
    else:
        human(res)
    if res["verdict"] == "UNDETERMINED":
        sys.exit(2)


if __name__ == "__main__":
    main()
