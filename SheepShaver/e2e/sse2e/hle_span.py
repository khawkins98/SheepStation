"""#2017: read the emulator's [HLE-GUEST-SPAN] exit REPORT out of a boot log.

WHY. With the HLE guest-buffer translation default-on (#1934), every adopted HLE
site resolves a guest pointer through vm_guest_buffer_host_ex(), which may REFUSE a
span. On the VM-off arms that `make e2e` (OldWorld) and `make e2e-newworld` run,
a refusal is a behaviour change against the pre-#1934 flat path: a skipped
CheckLoad patch, a paramErr from a Prime, a generic volume icon. The per-site
witness lines are budgeted, so a refusal after the first few is invisible in them.
The REPORT is not budgeted, and since #2017 the emulator prints it at every normal
exit without any env, so these runners can check it on a default configuration.

WHAT THIS DOES NOT ESTABLISH. A REPORT with refused=0 says the ADOPTED sites (the
ones listed in hle_guest_span.h) refused nothing on this boot. It says nothing about
flat accessors that are not adopted, or about workloads this boot did not run. An
ABSENT report is not a zero: the emulator either crashed (no atexit on the fatal
path) or is a binary older than #2017.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field

_ROW = re.compile(
    r"^\[HLE-GUEST-SPAN\] REPORT site=(?P<site>\S+) calls=(?P<calls>\d+) "
    r"served=(?P<served>\d+) translated=(?P<translated>\d+) refused=(?P<refused>\d+) ",
    re.M,
)
_NONE = "[HLE-GUEST-SPAN] REPORT NONE:"


@dataclass
class SpanReport:
    present: bool
    none: bool = False
    sites: dict[str, dict[str, int]] = field(default_factory=dict)

    @property
    def calls(self) -> int:
        return sum(s["calls"] for s in self.sites.values())

    @property
    def refused(self) -> int:
        return sum(s["refused"] for s in self.sites.values())

    def refused_sites(self) -> dict[str, int]:
        return {k: v["refused"] for k, v in self.sites.items() if v["refused"]}

    def to_dict(self) -> dict:
        return {"present": self.present, "none": self.none, "calls": self.calls,
                "refused": self.refused, "sites": self.sites}

    def summary(self) -> str:
        if not self.present:
            return ("[HLE-GUEST-SPAN] REPORT ABSENT (crash exit or a pre-#2017 binary): "
                    "refusals UNMEASURED, not zero")
        if self.none:
            return "[HLE-GUEST-SPAN] REPORT NONE: no adopted site was called (not a zero count)"
        return (f"[HLE-GUEST-SPAN] REPORT calls={self.calls} refused={self.refused} "
                f"sites={len(self.sites)}"
                + (f" refused_by_site={self.refused_sites()}" if self.refused else ""))


def parse(log: str) -> SpanReport:
    """Parse every REPORT row. A site printed twice (two exit paths) keeps the LAST row,
    which is the later and therefore complete count."""
    rows = list(_ROW.finditer(log))
    if not rows:
        return SpanReport(present=_NONE in log, none=_NONE in log)
    sites: dict[str, dict[str, int]] = {}
    for m in rows:
        sites[m.group("site")] = {k: int(m.group(k))
                                  for k in ("calls", "served", "translated", "refused")}
    return SpanReport(present=True, sites=sites)


def refusal_error(log: str) -> str | None:
    """None when the REPORT is present and refused nothing; otherwise the failure reason.

    A missing REPORT is a failure too: on the arms these runners own the exit is a
    clean shutdown, so a missing line means the check did not run, and a check that
    did not run must not read as refused=0."""
    rep = parse(log)
    if not rep.present:
        return rep.summary()
    if rep.refused:
        return (f"HLE guest-span translation refused {rep.refused} span(s) on a VM-off arm "
                f"(by site: {rep.refused_sites()}); each is a behaviour change against the "
                "pre-#1934 flat path -- read the [HLE-GUEST-SPAN]/[RSRC-CHECKLOAD]/"
                "[EXTFS-ICON] witness lines (#2017)")
    return None
