"""Detect a system alert or unplanned dialog still up when a boot is judged.

WHY (technical): the READY/health judges score the desktop that settled, then pixels that match
"a Finder desktop". On 2026-11-01 every native-NVRAM 9.2.2 boot of the `make e2e` lane showed a
Notification Manager alert ("An error occurred while trying to start up your AppleTalk
connection..."), floating over the Finder; the pixel matcher accepted it and the lane scored
PASS. WHY (plain): a Mac that boots with an error message showing has not booted cleanly.

Three readers, one rule ("an alert or dialog nobody planned, still up when the harness asks the
guest to shut down, is an alert"):
  * ``scan_nm``: the emulator's `[NM-TRACE]` receipts (NS_NM_TRACE, ppc-cpu.cpp), one per
    _NMInstall/_NMRemove, with the alert text. With ``scan_nm_queue`` below, the only readers
    that see a Notification Manager alert: measured 2026-11-01, the AppleTalk alert was posted BEFORE [READY] and floated over
    the Finder while 27 UIDUMP snapshots listed only 'Mac OS 9.2.2' and the Desktop (the walker
    reads LowMem WindowList, one layer) and no `[APP] modal=1` line appeared before the
    shutdown request. Its `summary installs=N` is the liveness witness: a 9.2.2 boot posts
    ordinary notifications (24 measured), so N=0 means the tracer was blind, not "no alert".
  * ``scan_log``: `[APP] ... modal=1` lines (the ungated emul_op.cpp printer: a dialog record
    became the front window) between `[READY] desktop settled` and the harness's own shutdown
    request (`[BOOT] host shutdown requested`, after which the Shut Down dialog is expected).
  * ``scan_snapshot``: every visible `isDialog` window in one UIDUMP snapshot, including one
    without a clickable button (``modal_alert.classify``'s "awaiting input" test misses those).

ALLOWLIST (dialogs) and NM_ALLOWLIST (alert texts) hold what a lane provokes itself, each with
its reason. Nothing else is benign.

Modes (`--system-alert`, a CLI flag because the release baseline refuses ambient NS_* controls,
sheeplib/baseline.py): `off` arms nothing and judges nothing (timing lanes); `report` arms the
tracer and records the finding without changing the verdict; `enforce` makes an alert FAIL and an
unreadable or blind witness UNMEASURED. DEFAULT_MODE is `enforce`: the supported v02.28
e2e profile now has the product's GMAC card, so factory EtherTalk settings have hardware.

Two sources for the Notification Manager reader (#3175), chosen with `--nm-reader` on runners
that offer it (run_installed_target_check: default `queue`; run_newworld, behind `make e2e`:
default `auto`, which is `queue` on the `*-v0228` 9.2.2 profiles and `trace` elsewhere):
  * ``queue`` (``scan_nm_queue``, NS_NM_QUEUE): the emulator walks the Notification Manager queue
    at guest idle and at the shutdown request and prints the records still queued. It needs no
    dispatch observer, so the JIT fast path stays LIVE. Its liveness witness is an identity
    check (the guest's own _NMInstall handler names the queue header the reader walks), not an
    install count.
  * ``trace`` (``scan_nm``, NS_NM_TRACE): one receipt per _NMInstall/_NMRemove, caught at the DR
    dispatch hook. It holds dispatch observer bit NM_TRACE, so every JIT block returns to the C
    dispatcher (`[JIT-FASTPATH] state=OFF held=NM_TRACE`): about twice the host work per boot.
    Use it when a judge must count notifications that were installed and removed again
    (WP3's through-POWERDOWN check), which the queue reader cannot see.
For "an alert still posted at the shutdown request" the two answer the same question; the queue
reader reads the queue itself, where the trace pairs removals with installs by NMRec address.
Measured on the `make e2e` lane (2026-11-20, 9.2.2 ISO x v02.28, native NVRAM on, GMAC card
removed so the guest posts the real AppleTalk fallback alert, both readers armed): the queue
listed that alert at the request and both readers scored it; the trace saw no _NMRemove for it.
So the Notification Manager did not dequeue it while it was on screen, in that run.

What it does NOT establish: an alert that came and went between the readers' windows is
counted only by `scan_nm`; a removal is matched to its install by NMRec address only. By default
nothing after the shutdown request is judged. WP3 also checks Notification Manager installs through
authentic POWERDOWN. `[APP]` carries only the title, often empty.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from typing import Optional

MODES = ("off", "report", "enforce")
NM_TRACE_ENV = "NS_NM_TRACE=1"
NM_QUEUE_ENV = "NS_NM_QUEUE=1"
NM_READERS = ("queue", "trace")
DEFAULT_NM_READER = "queue"
NM_RE = re.compile(r"\[NM-TRACE\] (?P<kind>install|remove) rec=(?P<rec>[0-9a-f]{8})(?P<rest>.*)")
NM_SUMMARY_RE = re.compile(r"\[NM-TRACE\] summary installs=(?P<installs>\d+) alerts=(?P<alerts>\d+)")
NM_TEXT_RE = re.compile(r' text="(?P<text>[^"]*)"')
DEFAULT_MODE = "enforce"
NMQ_IDENTITY_RE = re.compile(r"\[NM-QUEUE\] identity=(?P<state>verified|unverified)\b(?P<rest>.*)")
NMQ_REQUEST_RE = re.compile(r"\[NM-QUEUE\] request polls=(?P<polls>\d+) "
                            r"(?:records=(?P<records>\d+) alerts=(?P<alerts>\d+) seen=(?P<seen>\d+)"
                            r"|malformed=(?P<malformed>\S+))")
NMQ_RECORD_RE = re.compile(r"\[NM-QUEUE\] request-record rec=(?P<rec>[0-9a-f]{8})(?P<rest>.*)")
READY_MARKER = "[READY] desktop settled"
SHUTDOWN_MARKER = "[BOOT] host shutdown requested"
APP_RE = re.compile(r"\[APP\] frontApp='(?P<app>[^']*)' modal=(?P<modal>\d) "
                    r"win=(?P<win>0x[0-9a-fA-F]+) title='(?P<title>[^']*)' ticks=(?P<ticks>\d+)")


@dataclass(frozen=True)
class Allowed:
    """A dialog a lane provokes itself: matched on front app and exact title."""
    front_app: str
    title: str
    reason: str


ALLOWLIST: tuple[Allowed, ...] = (
    # run_installed_target_check (and the install journeys) quit the first-boot Setup Assistant
    # before the Power-key request; Cmd-Q makes it show its own untitled "quit?" modal, which
    # the harness answers (run_siliconsheep_install.log_has_assistant_modal_after keys on it).
    Allowed("Mac OS Setup Assistant", "",
            "the harness's own Cmd-Q of the first-boot Setup Assistant shows its quit modal"),
)


# Notification texts a lane provokes itself. None is known: every alert observed so far on
# the 9.2.2 lanes is a startup error (the AppleTalk one above). Add an entry only with a reason.
NM_ALLOWLIST: tuple[tuple[str, str], ...] = ()


@dataclass
class AlertReport:
    status: str                      # "clear" | "alert" | "unmeasured"
    reason: str
    alerts: list[dict] = field(default_factory=list)
    source: str = ""

    def to_dict(self) -> dict:
        return {"status": self.status, "reason": self.reason, "alerts": self.alerts,
                "source": self.source}


def add_argument(parser) -> None:
    parser.add_argument(
        "--system-alert", choices=MODES, default=DEFAULT_MODE,
        help="judge an alert/dialog still up at shutdown: 'enforce' = FAIL (UNMEASURED if "
             "unreadable or blind); 'report' = arm NS_NM_TRACE and record only; 'off' = neither "
             f"(timing lanes). Default {DEFAULT_MODE!r}")


def wants_trace(mode: str) -> bool:
    return mode in ("report", "enforce")


def add_reader_argument(parser, *, auto: bool = False) -> None:
    """``auto`` adds the profile-keyed choice (resolve_reader) and makes it the default."""
    choices = ("auto", *NM_READERS) if auto else NM_READERS
    default = "auto" if auto else DEFAULT_NM_READER
    extra = (" 'auto' (default) is 'queue' on a *-v0228 profile and 'trace' otherwise." if auto
             else "")
    parser.add_argument(
        "--nm-reader", choices=choices, default=default,
        help="Notification Manager source for --system-alert (#3175): 'queue' reads the queue at "
             "the shutdown request and keeps the JIT fast path live; 'trace' arms NS_NM_TRACE, "
             "which turns the fast path off for the whole boot." + extra)


def resolve_reader(reader: str, profile: str) -> str:
    """``auto``: the queue reader on `*-v0228` profiles, the trace elsewhere.

    WHY: the queue reader's identity check matches the exact _NMRemove code it was verified
    against, the universal Mac OS 9.2.2 System that every `*-v0228` profile boots (measured on
    the installed disk and on the `make e2e` ISO). Another System build prints identity=unverified
    and the judge scores UNMEASURED, so the 9.2.1 `newworld-e2e` research scene keeps the trace
    and its verdicts stay as they were. Same scope rule as run_newworld.resolve_native_mode.
    What it does NOT establish: that every `*-v0228` medium passes the identity check; a
    profile that fails it reports UNMEASURED, never PASS."""
    if reader == "auto":
        return "queue" if profile.endswith("-v0228") else "trace"
    if reader not in NM_READERS:
        raise ValueError(f"unknown Notification Manager reader {reader!r}")
    return reader


def reader_env(mode: str, reader: str = DEFAULT_NM_READER) -> list[str]:
    """The emulator --env overlays the Notification Manager reader needs under ``mode``."""
    if not wants_trace(mode):
        return []
    if reader not in NM_READERS:
        raise ValueError(f"unknown Notification Manager reader {reader!r}")
    return [NM_QUEUE_ENV if reader == "queue" else NM_TRACE_ENV]


def scan_nm_for(reader: str, text: str) -> "AlertReport":
    return scan_nm_queue(text) if reader == "queue" else scan_nm(text)


def scored(report: AlertReport, mode: str) -> Optional[str]:
    """The verdict this report forces under ``mode``: "FAIL", "UNMEASURED" or None."""
    if mode != "enforce":
        return None
    return {"alert": "FAIL", "unmeasured": "UNMEASURED"}.get(report.status)


def _allowed(front_app: str, title: str, allow) -> Optional[Allowed]:
    return next((a for a in allow if a.front_app == front_app and a.title == title), None)


def scan_log(text: str, *, allow=ALLOWLIST) -> AlertReport:
    """Dialogs that came frontmost between READY and the harness's shutdown request."""
    lines = text.splitlines()
    if not any(APP_RE.search(line) for line in lines):
        # The printer is ungated; no [APP] line at all means this log cannot witness anything.
        return AlertReport("unmeasured", "no [APP] front-window lines in the boot log", source="log")
    ready = next((i for i, line in enumerate(lines) if READY_MARKER in line), None)
    if ready is None:
        return AlertReport("unmeasured", "no [READY] line to start the window from", source="log")
    stop = next((i for i in range(ready + 1, len(lines)) if SHUTDOWN_MARKER in lines[i]),
                len(lines))
    alerts = []
    for line in lines[ready + 1:stop]:
        match = APP_RE.search(line)
        if not match or match["modal"] != "1":
            continue
        if _allowed(match["app"], match["title"], allow) is not None:
            continue
        alerts.append({"front_app": match["app"], "win": match["win"],
                       "title": match["title"], "ticks": int(match["ticks"])})
    if alerts:
        first = alerts[0]
        return AlertReport("alert", f"{len(alerts)} unexpected dialog(s) came frontmost after "
                           f"READY, first: app={first['front_app']!r} win={first['win']} "
                           f"title={first['title']!r} ticks={first['ticks']}", alerts, "log")
    return AlertReport("clear", "no dialog came frontmost between READY and the shutdown "
                       "request", source="log")


def scan_nm(text: str, *, allow=NM_ALLOWLIST, through_poweroff: str | None = None) -> AlertReport:
    """Check outstanding alerts, and with a poweroff marker also check every shutdown install."""
    lines = text.splitlines()
    summary = next((NM_SUMMARY_RE.search(line) for line in reversed(lines)
                    if NM_SUMMARY_RE.search(line)), None)
    gap = None
    if summary is None:
        gap = "no [NM-TRACE] summary (tracer not armed, or the process did not reach exit)"
    elif int(summary["installs"]) < 1:
        gap = "[NM-TRACE] saw no _NMInstall at all; the tracer was blind on this lane, which is not 'no alert'"
    if gap and through_poweroff is None:
        return AlertReport("unmeasured", gap, source="nm")
    request = next((i for i, line in enumerate(lines) if SHUTDOWN_MARKER in line), len(lines))
    stop = request
    if through_poweroff is not None:
        stop = next((i for i in range(request + 1, len(lines)) if lines[i] == through_poweroff),
                    len(lines))
    live: dict[str, dict] = {}
    shutdown_alerts = []
    for index, line in enumerate(lines[:stop]):
        match = NM_RE.search(line)
        if not match:
            continue
        if match["kind"] == "remove":
            if index < request:
                live.pop(match["rec"], None)
            continue
        if " alert=1" not in match["rest"]:
            continue
        found = NM_TEXT_RE.search(match["rest"])
        text_value = found["text"] if found else None
        if text_value is not None and any(fragment in text_value for fragment, _ in allow):
            continue
        alert = {"rec": match["rec"], "text": text_value,
                 "readable": text_value is not None and "<unreadable>" not in match["rest"]}
        if index > request:
            # An unexpected shutdown alert counts even if the guest removes
            # it before poweroff. The original pre-request policy stays intact.
            shutdown_alerts.append(alert)
        else:
            live[match["rec"]] = alert
    candidates = [*live.values(), *shutdown_alerts]
    readable = [a for a in candidates if a["readable"]]
    if readable:
        scope = ("unexpected Notification Manager alert(s)" if through_poweroff else
                 "Notification Manager alert(s) posted and not removed before shutdown")
        return AlertReport("alert", f"{len(readable)} {scope}, first: {readable[0]['text']!r}",
                           readable, "nm")
    # A readable install is positive evidence even when the final liveness
    # summary is unavailable. The gap still rules out a clear verdict.
    if gap:
        return AlertReport("unmeasured", gap, candidates, source="nm")
    if candidates:
        return AlertReport("unmeasured", f"{len(candidates)} Notification Manager alert(s) whose text "
                           "could not be read", candidates, "nm")
    scope = "outstanding or installed during shutdown" if through_poweroff else "outstanding"
    return AlertReport("clear", f"no Notification Manager alert {scope} "
                       f"({summary['installs']} install(s) observed)", source="nm")


def scan_nm_queue(text: str, *, allow=NM_ALLOWLIST) -> AlertReport:
    """Alerts still in the Notification Manager queue at the harness's shutdown request.

    Reads the emulator's `[NM-QUEUE] request` block (NS_NM_QUEUE, emul_op.cpp), printed just
    before `[BOOT] host shutdown requested`. Liveness is the identity line: the guest's own
    _NMInstall handler names the header the reader walked. Without it, an empty queue cannot
    be told from a misread header, so the result is "unmeasured", never "clear".

    Limits: a record listed is queued, not necessarily drawn; a notification installed and
    removed before the request is never listed (it is not outstanding either). It does not
    judge anything after the request.
    """
    lines = text.splitlines()
    request = next((i for i, line in enumerate(lines) if SHUTDOWN_MARKER in line), None)
    if request is None:
        return AlertReport("unmeasured", "no shutdown request in the log, so no [NM-QUEUE] "
                           "request snapshot to read", source="nm-queue")
    before = lines[:request]
    summary_at = next((i for i in range(len(before) - 1, -1, -1)
                       if NMQ_REQUEST_RE.search(before[i])), None)
    if summary_at is None:
        return AlertReport("unmeasured", "no [NM-QUEUE] request snapshot before the shutdown "
                           "request (reader not armed)", source="nm-queue")
    summary = NMQ_REQUEST_RE.search(before[summary_at])
    identity = next((NMQ_IDENTITY_RE.search(line) for line in reversed(before[:summary_at])
                     if NMQ_IDENTITY_RE.search(line)), None)
    if summary["malformed"]:
        return AlertReport("unmeasured", f"[NM-QUEUE] queue walk at the request failed "
                           f"({summary['malformed']})", source="nm-queue")
    if identity is None or identity["state"] != "verified":
        detail = identity["rest"].strip() if identity is not None else "no identity line"
        return AlertReport("unmeasured", "[NM-QUEUE] header identity not verified against the "
                           f"guest's _NMInstall handler ({detail}); an empty queue is not 'no "
                           "alert'", source="nm-queue")
    records = []
    i = summary_at - 1
    while i >= 0 and NMQ_RECORD_RE.search(before[i]):
        records.append(NMQ_RECORD_RE.search(before[i]))
        i -= 1
    records.reverse()
    if len(records) != int(summary["records"]):
        return AlertReport("unmeasured", f"[NM-QUEUE] request lists {len(records)} record "
                           f"line(s) but counted {summary['records']}", source="nm-queue")
    candidates = []
    for match in records:
        if " alert=1" not in match["rest"]:
            continue
        found = NM_TEXT_RE.search(match["rest"])
        text_value = found["text"] if found else None
        if text_value is not None and any(fragment in text_value for fragment, _ in allow):
            continue
        candidates.append({"rec": match["rec"], "text": text_value,
                           "readable": text_value is not None
                           and "<unreadable>" not in match["rest"]})
    readable = [a for a in candidates if a["readable"]]
    if readable:
        return AlertReport("alert", f"{len(readable)} Notification Manager alert(s) still queued "
                           f"at the shutdown request, first: {readable[0]['text']!r}",
                           readable, "nm-queue")
    if candidates:
        return AlertReport("unmeasured", f"{len(candidates)} queued Notification Manager "
                           "alert(s) whose text could not be read", candidates, "nm-queue")
    return AlertReport("clear", f"no Notification Manager alert queued at the shutdown request "
                       f"({summary['records']} record(s) queued, {summary['polls']} poll(s), "
                       "header identity verified)", source="nm-queue")


def scan_snapshot(snap, *, allow_titles: tuple[str, ...] = (), expected_dialogs=()) -> AlertReport:
    """Every visible dialog window in one UIDUMP snapshot (``allow_titles``: exact titles)."""
    from .modal_alert import _collect_text
    if snap is None:
        return AlertReport("unmeasured", "no UIDUMP snapshot", source="uidump")
    if not snap.windows:
        return AlertReport("unmeasured", "UIDUMP listed no windows", source="uidump")
    alerts = []
    for win in snap.windows:
        if not win.visible or win.role == "desktop" or not win.is_dialog:
            continue
        if win.title in allow_titles:
            continue
        # Only foreground-v1 authenticates the current process. Its identity
        # applies to the front window alone. The [APP] log samples CurApName,
        # which can belong to a background extension, so never reuse this
        # exception there.
        owner = getattr(snap, "foreground_process", None)
        if expected_dialogs and owner is not None and win is snap.front_window():
            if any(rule.title == win.title and rule.front_app and owner.named(rule.front_app)
                   for rule in expected_dialogs):
                continue
        alerts.append({"title": win.title, "text": _collect_text(win),
                       "buttons": [i.text for i in win.items if i.type == "button"],
                       "ptr": win._d.get("ptr")})
    if alerts:
        first = alerts[0]
        return AlertReport("alert", f"{len(alerts)} dialog window(s) on screen, first: "
                           f"title={first['title']!r} text={first['text']!r}", alerts, "uidump")
    return AlertReport("clear", "no visible dialog window", source="uidump")


def combine(*reports: AlertReport) -> AlertReport:
    """alert outranks unmeasured outranks clear; reasons are kept for the record."""
    for status in ("alert", "unmeasured"):
        hits = [r for r in reports if r.status == status]
        if hits:
            return AlertReport(status, "; ".join(f"{r.source}: {r.reason}" for r in hits),
                               [a for r in hits for a in r.alerts],
                               "+".join(r.source for r in hits))
    return AlertReport("clear", "; ".join(f"{r.source}: {r.reason}" for r in reports),
                       source="+".join(r.source for r in reports))
