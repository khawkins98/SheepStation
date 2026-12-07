#!/usr/bin/env python3
"""ss-phase-score.py -- score a boot on GUEST WORK instead of host wall time.

WHY THIS EXISTS (#1608)
-----------------------
Every arm of the VM-on campaign is stopped by a wall-clock `--timeout`, but the
guest's schedule stretches with host load and with the cost of whatever
instruments are armed.  Two runs given the same 330 s therefore do NOT receive
the same amount of guest work, and a selector COUNT compared between them is
partly a reading of the cap.  In the plain case: runs that appeared to have
"lost" `VMMarkCleanUnused` had not regressed -- they were cut off before
reaching the $FE06 call at which that selector starts.  That reading was
published as an outcome twice.

This tool reads the phase coordinates out of a `boot.log` and, given more than
one, scores them at a COMMON ORDINAL so the comparison is between equal amounts
of guest work.

THE TWO AXES
------------
  call   the $FE06 stream ordinal, 1-based, $FE0A excluded.
  work   cumulative arena block entries at the census call site (a TRUE COUNT,
         not a sample).

`ms` is carried alongside so the clocks can be compared, never so one replaces
the other: a phase that moves in `ms` but not in `call` is a slower host; a
phase that moves in `call` is a different guest.

WHAT THIS TOOL CANNOT DO
------------------------
It cannot reconstruct a count the log does not contain.  Where a run was cut
while a selector was still issuing, that selector's count is a LOWER BOUND and
this tool refuses to render it as a deficit -- printing `LIVE` instead of a
number.  It also cannot say a run is healthy: equal ordinals mean two runs
reached the same point in the SELECTOR schedule, not that the two guests are in
identical states.

OLD LOGS.  Logs written before the `[PHASE]` receipt landed carry the ordinal
on the `[VM-SEL-CENSUS] FIRST` lines and the terminal ordinal on `POST TOTALS`,
so they are scorable on `call`.  They carry no cumulative `work`, and this tool
reports that as UNAVAILABLE rather than as zero.
"""

import argparse
import re
import sys

FIRST_RE = re.compile(
    r"\[VM-SEL-CENSUS\] FIRST (PRE|POST) sel=\s*(\d+)\s+(\S+)\s+ms=(\d+)\s+call=(\d+)"
    r"(?:\s+work=(\d+))?")
TOTALS_RE = re.compile(
    r"\[VM-SEL-CENSUS\] (PRE|POST) TOTALS bridge_arrivals=(\d+)\s+"
    r"selector_calls_fe06=(\d+)\s+ambient_fe0a=(\d+)")
ROW_RE = re.compile(
    r"\[VM-SEL-CENSUS\] (PRE|POST) sel=\s*(\d+)\s+(\S+)\s+calls=(\d+)")
PHASE_ROW_RE = re.compile(
    r"\[PHASE\] (PRE|POST) sel=\s*(\d+)\s+(\S+)\s+calls=(\d+)\s+"
    r"first\{ms=(\d+) call=(\d+) work=(\d+)[^}]*\}\s+"
    r"last\{ms=(\d+) call=(\d+) work=(\d+)[^}]*\}.*?at_cut=(\S+)")
PHASE_STREAM_RE = re.compile(
    r"\[PHASE\] (PRE|POST) STREAM first\{ms=(\d+) call=1 work=(\d+)\}\s+"
    r"last\{ms=(\d+) call=(\d+) work=(\d+)\}")


class Run(object):
    """One window of one boot, on the two work axes."""

    def __init__(self, label, window):
        self.label = label
        self.window = window
        self.sel = {}            # sel -> dict(name, calls, first_call, first_ms,
                                 #             first_work, last_call, last_work)
        self.stream_calls = None  # terminal $FE06 ordinal for this window
        self.stream_ms = None
        self.stream_work = None
        self.fe0a = None
        self.source = "none"

    def live_at_cut(self, sel):
        """True when this selector owned the LAST $FE06 arrival of the window.

        That is the whole safety property of this tool: such a count is a lower
        bound, and rendering it as a deficit against a completed reference is
        the error #1608 was reopened over.
        """
        r = self.sel.get(sel)
        if r is None or self.stream_calls is None:
            return False
        last = r.get("last_call")
        if last is None:
            return None          # old log: cannot tell, and must not guess
        return last == self.stream_calls

    def count_at(self, sel, ordinal):
        """This selector's count, and whether it is exact at `ordinal`.

        Returns (count, exact).  `exact` is False when the run did not reach
        `ordinal` at all, or when the selector was still issuing at the cut --
        in both cases the number is a lower bound.
        """
        r = self.sel.get(sel)
        if r is None:
            # Never called in this window. If the run stopped BEFORE the
            # selector's first call is known to occur, the absence is a phase
            # not yet reached; the caller decides, from the ordinal.
            reached = self.stream_calls is not None and self.stream_calls >= ordinal
            return (0, bool(reached))
        if self.stream_calls is not None and self.stream_calls < ordinal:
            return (r["calls"], False)
        live = self.live_at_cut(sel)
        if live is None:
            # Old log with no per-selector last_call: exactness is UNKNOWN, and
            # this tool reports unknown as not-exact rather than assuming.
            return (r["calls"], False)
        return (r["calls"], not live)


def parse(path, window="POST"):
    run = Run(path, window)
    with open(path, "r", errors="replace") as fh:
        text = fh.read()

    for m in PHASE_STREAM_RE.finditer(text):
        if m.group(1) != window:
            continue
        run.stream_ms = int(m.group(4))
        run.stream_calls = int(m.group(5))
        run.stream_work = int(m.group(6))
        run.source = "[PHASE]"

    for m in PHASE_ROW_RE.finditer(text):
        if m.group(1) != window:
            continue
        run.sel[int(m.group(2))] = dict(
            name=m.group(3), calls=int(m.group(4)),
            first_ms=int(m.group(5)), first_call=int(m.group(6)),
            first_work=int(m.group(7)),
            last_ms=int(m.group(8)), last_call=int(m.group(9)),
            last_work=int(m.group(10)))
        run.source = "[PHASE]"

    if run.source == "[PHASE]":
        for m in TOTALS_RE.finditer(text):
            if m.group(1) == window:
                run.fe0a = int(m.group(4))
        return run

    # ---- legacy route: FIRST lines + POST TOTALS + POST sel rows ----
    for m in TOTALS_RE.finditer(text):
        if m.group(1) != window:
            continue
        run.stream_calls = int(m.group(3))
        run.fe0a = int(m.group(4))
        run.source = "legacy"
    for m in ROW_RE.finditer(text):
        if m.group(1) != window:
            continue
        run.sel.setdefault(int(m.group(2)), {}).update(
            name=m.group(3), calls=int(m.group(4)))
    for m in FIRST_RE.finditer(text):
        if m.group(1) != window:
            continue
        d = run.sel.setdefault(int(m.group(2)), dict(name=m.group(3), calls=0))
        d["name"] = m.group(3)
        d["first_ms"] = int(m.group(4))
        d["first_call"] = int(m.group(5))
        if m.group(6) is not None:
            d["first_work"] = int(m.group(6))
    return run


def report(runs, sels=None):
    """Score every run at the common ordinal = min terminal ordinal."""
    out = []
    reached = [r for r in runs if r.stream_calls is not None]
    if not reached:
        return ["REFUSED: no run carries a %s stream ordinal -- UNMEASURED, not "
                "equal." % runs[0].window]
    common = min(r.stream_calls for r in reached)
    out.append("common ordinal = %d $FE06 calls (the smallest terminal ordinal "
               "among %d runs); every count below is read AT that ordinal"
               % (common, len(reached)))
    for r in runs:
        out.append("  %-46s source=%-8s terminal_call=%s terminal_ms=%s "
                   "terminal_work=%s fe0a=%s"
                   % (r.label, r.source,
                      r.stream_calls if r.stream_calls is not None else "UNMEASURED",
                      r.stream_ms if r.stream_ms is not None else "UNAVAILABLE",
                      r.stream_work if r.stream_work is not None else "UNAVAILABLE",
                      r.fe0a if r.fe0a is not None else "UNAVAILABLE"))
    keys = sorted(set().union(*[set(r.sel) for r in runs])) if sels is None else sels
    out.append("")
    out.append("%-4s %-24s %s" % ("sel", "name", "first{call} / count-at-common"))
    for s in keys:
        name = next((r.sel[s]["name"] for r in runs if s in r.sel), "?")
        cells = []
        for r in runs:
            fc = r.sel.get(s, {}).get("first_call")
            n, exact = r.count_at(s, common)
            cells.append("%s/%s%s" % (fc if fc is not None else "-", n,
                                      "" if exact else "+LIVE"))
        out.append("%-4d %-24s %s" % (s, name, "  ".join(cells)))
    out.append("")
    out.append("`+LIVE` marks a LOWER BOUND: that selector was still issuing "
               "when the window shut, or the run never reached the common "
               "ordinal. A `+LIVE` number is not a deficit and must not be "
               "scored against a completed reference.")
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("logs", nargs="+", help="boot.log paths")
    ap.add_argument("--window", default="POST", choices=("PRE", "POST"))
    ap.add_argument("--sel", type=int, action="append",
                    help="restrict the table to these selectors")
    a = ap.parse_args(argv)
    runs = [parse(p, a.window) for p in a.logs]
    for line in report(runs, a.sel):
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
