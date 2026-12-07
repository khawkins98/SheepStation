"""Checked raw-r24 capture formats (#1257); closure is not execution evidence.

Sheep streams count bare tokens; QEMU streams count indexed rows, not repeats.
Ring totals count stored records; *N may include last-four suppression, so
expanded repetitions do not reconstruct chronology. QEMU's current ring header
omits capacity: this reader supports the producer's documented 2**21 format.
"""
from dataclasses import dataclass, field
import re

TOKEN = re.compile(r"([0-9a-fA-F]{8})(?:\*([1-9][0-9]*))?\Z")
SHEEP_RING = re.compile(r"\[R24RING\] (\d+) transitions recorded \(showing last (\d+),")
QEMU_RING = re.compile(r"\[R24RING-QEMU\] (\d+) transitions recorded \(oldest first;")
SHEEP_END = re.compile(r"\[R24STREAM-END\] tokens=(\d+)(?: capped=([01]))?\Z")
QEMU_END = re.compile(r"# stream-end distinct_records=(\d+) capped=([01])\Z")
SHEEP_HEADER = re.compile(
    r"\[R24STREAM\] non-wrapping genuine 68k-PC \(r24\) transition stream "
    r"\(compatible with r24-pathdiff\.py / r24-runs\.py; token = deduped r24; "
    r"start-r24=0x[0-9a-fA-F]{8} start-block=0x[0-9a-fA-F]{8} "
    r"host-shutdown=[01] postpublish=[01]\)\Z")
QEMU_HEADER = re.compile(
    r"# ns-r24-trajectory v1\s+window=(?:off|on)\[0x[0-9a-fA-F]{8},0x[0-9a-fA-F]{8}\] "
    r"block_gate=\[0x[0-9a-fA-F]{8},0x[0-9a-fA-F]{8}\]\s+a7=([01])\Z")
QEMU_CAPACITY = 1 << 21


@dataclass
class Capture:
    path: str
    format: str = "unknown"
    rows: list = field(default_factory=list)
    lines: int = 0
    total: object = None
    shown: object = None
    ended: bool = False
    capped: object = None
    scope: str = "unmeasured"

    def summary(self):
        return (f"CAPTURE path={self.path} format={self.format} lines_inspected={self.lines} "
                f"records={len(self.rows)} repeat_sum={sum(n for _, n in self.rows)} "
                f"producer_total={self.total} shown={self.shown} end_seen={int(self.ended)} "
                f"capped={self.capped} scope={self.scope}; raw samples, not execution proof")


class CaptureError(ValueError):
    def __init__(self, capture, reason):
        self.capture = capture
        super().__init__(capture.summary() + "\nNON-MEASUREMENT: " + reason)


def read_capture(path, *, prefix=None, expected=None, allow_absent=False, short_prefix=False):
    """Return checked captured records. prefix=N allows only an inspected stream
    prefix of N records, leaving the unread tail unknown; it never accepts a
    short capped capture. short_prefix permits a shorter uncapped closed stream
    for the forward-diff MAX --limit contract. Rings describe retained records.
    allow_absent is for boot logs that may contain only a separate PPC trace ring.
    """
    c = Capture(str(path))
    def fail(reason):
        raise CaptureError(c, reason)
    if prefix is not None and prefix <= 0:
        fail("prefix limit must be positive")
    qemu_columns = None
    ring_closed = False
    ring_suffix = False
    try:
        fh = open(path, errors="replace")
    except OSError as exc:
        fail(str(exc))
    with fh:
        for line in fh:
            c.lines += 1
            s = line.strip()
            sh, qh = SHEEP_RING.match(s), QEMU_RING.match(s)
            qstream, sstream = QEMU_HEADER.fullmatch(s), SHEEP_HEADER.fullmatch(s)
            stream_header = qstream or sstream
            if (s.startswith("# ns-r24-trajectory") or s.startswith("[R24STREAM] non-wrapping")) and not stream_header:
                fail("unsupported or malformed stream header")
            if sh or qh or stream_header:
                if c.format != "unknown":
                    fail("multiple capture headers; select one original capture")
                if sh:
                    c.format = "sheep-ring"
                    c.total, c.shown = map(int, sh.groups())
                    if c.shown > c.total:
                        fail("shown exceeds producer total")
                elif qh:
                    c.format = "qemu-ring"
                    c.total = int(qh.group(1))
                    c.shown = min(c.total, QEMU_CAPACITY)
                elif s.startswith("#"):
                    c.format = "qemu-stream"
                    a7 = re.search(r"\ba7=([01])(?:\s|$)", s)
                    if not a7:
                        fail("missing QEMU a7 column declaration")
                    qemu_columns = 5 if a7.group(1) == "1" else 4
                else:
                    c.format = "sheep-stream"
                if prefix is not None and c.format.endswith("ring"):
                    fail("prefix limit is supported only for streams")
                if expected and c.format != expected:
                    fail(f"expected {expected}")
                continue
            if c.format == "unknown":
                # Some historical Sheep files have bare tokens followed by END,
                # but accepting headerless bodies cannot establish format identity.
                continue
            if c.format.endswith("ring"):
                if c.format == "qemu-ring" and s == "[R24RING-QEMU] ==== end ====":
                    if c.ended or len(c.rows) != c.shown:
                        fail("duplicate/short QEMU ring end")
                    c.ended = True
                    ring_closed = True
                    ring_suffix = True
                    continue
                if ring_suffix:
                    continue
                if len(c.rows) == c.shown:
                    ring_closed = True
                toks = s.split()
                parsed = [TOKEN.fullmatch(t) for t in toks]
                if toks and all(parsed):
                    if ring_closed:
                        fail("extra token rows after declared ring section")
                    c.rows.extend((int(m.group(1), 16), int(m.group(2) or 1)) for m in parsed)
                    if len(c.rows) > c.shown:
                        fail("ring record count exceeds shown")
                elif len(c.rows) < c.shown:
                    fail("interleaved/malformed/short ring section")
                elif c.format == "sheep-ring":
                    ring_suffix = True  # a separator ends the declared complete section
                continue
            end = (QEMU_END if c.format == "qemu-stream" else SHEEP_END).fullmatch(s)
            if end:
                if c.ended:
                    fail("duplicate stream end")
                c.total = int(end.group(1))
                c.capped = int(end.group(2) or 0)
                c.ended = True
                if c.total != len(c.rows):
                    fail("trailer count differs from parsed records")
                continue
            if not s:
                continue
            if c.format == "qemu-stream" and s.startswith("# columns:") and not c.rows and not c.ended:
                wanted = "# columns: index ppc_block_pc r24_68k_pc" + (" a7_68k_sp" if qemu_columns == 5 else "") + " repeat_count"
                if s != wanted:
                    fail("QEMU columns disagree with header")
                continue
            if c.format == "sheep-stream" and re.fullmatch(r"\[R24STREAM-T\] t=\d+\.\d+ n=\d+(?: \(.*\))?", s) and not c.ended:
                count = int(re.search(r" n=(\d+)", s).group(1))
                if count != len(c.rows):
                    fail("time marker count differs from parsed tokens")
                continue
            if c.ended:
                fail("content after stream end")
            if c.format == "qemu-stream":
                p = s.split()
                if (len(p) != qemu_columns or not p[0].isdigit() or
                    int(p[0]) != len(c.rows) or not p[-1].isdigit() or int(p[-1]) < 1 or
                    any(not re.fullmatch(r"[0-9a-fA-F]{8}", x) for x in p[1:-1])):
                    fail("malformed QEMU row, index gap or invalid repeat count")
                rows = [(int(p[2], 16), int(p[-1]))]
            else:
                toks = s.split()
                if any(not re.fullmatch(r"[0-9a-fA-F]{8}", t) for t in toks):
                    fail("malformed/interleaved Sheep stream")
                rows = [(int(t, 16), 1) for t in toks]
            if prefix is not None and len(c.rows) + len(rows) >= prefix:
                c.rows.extend(rows[:prefix-len(c.rows)])
                c.scope = "explicit-prefix; tail/end/cap-uninspected"
                return c
            c.rows.extend(rows)
    if c.format == "unknown":
        if allow_absent:
            return None
        fail("no recognized capture header")
    if not c.rows:
        fail("empty capture has no in-band liveness")
    if c.format.endswith("ring"):
        if len(c.rows) != c.shown or (c.format == "qemu-ring" and not c.ended):
            fail("incomplete retained ring section")
        c.scope = "retained-ring; chronology-not-preserved"
    else:
        if not c.ended:
            fail("missing stream end")
        if c.capped:
            fail("capped capture is only a prefix; use an explicit prefix limit within retained records")
        if prefix is not None and not short_prefix:
            fail("closed stream shorter than requested exact prefix")
        c.scope = "closed-filtered-stream; guest-completion-unknown"
    return c
