"""Name the Mac OS 9.2.2 installer's driver-update stall (#3245) instead of a bare copy timeout.

WHY (technical): Mac OS Install launches Drive Setup to update the target's Apple disk drivers,
then waits with no timeout for Drive Setup's obituary PSN to equal the PSN its `PSLaunchFile`
published. On a fast guest `PSLaunchFile` can return noErr without publishing (its 600-tick
procNotFound path), so the slot keeps DFA Server's PSN and the wait never ends. The sheet keeps
saying "Updating Apple hard disk drivers", Apple Software Restore never starts, the target disk
holds only the driver rewrite, and the runner's copy deadline fires. Root cause and the retained
runs: issue #3245 and /Users/Shared/macemu/dumps/i3245-root-cause-r1/. WHY (plain): about half of
quiet-host installs hit this guest race. Reported as a generic "copy deadline expired" it looks
like a slow copy or a fresh regression, so one failed run meant nothing and invited
retry-until-pass habits that would hide real regressions.

`classify()` is pure: it takes the facts dict `collect()` builds from the copy stage's existing
artifacts and returns one of three verdicts. It never changes PASS/FAIL or an exit code; a stall
is still a FAIL.

- DRIVER-UPDATE-STALL: the #3245 signature, every part measured.
- COPY-TIMEOUT: the deadline expired after the copy had demonstrably started.
- UNCLASSIFIED: anything else, including any missing or contradictory fact. Never a guess.

What a verdict does NOT establish: DRIVER-UPDATE-STALL names the observable signature, not the
mechanism (a different bug with the same four observables would be labelled the same). It does not
prove the emulator is correct elsewhere in the run. When `[$AF0]` is unmeasured (the install
runners arm NS_UI_AUTH only with NS_E2E_INSTALL_UI_AUTH=1) the verdict says so; a measured error
vetoes it. COPY-TIMEOUT says the copy was in progress, not that it would have finished.
"""
from __future__ import annotations

import hashlib
import json
import re
from pathlib import Path
from typing import Callable

DRIVER_UPDATE_STALL = "DRIVER-UPDATE-STALL"
COPY_TIMEOUT = "COPY-TIMEOUT"
UNCLASSIFIED = "UNCLASSIFIED"
# Only for a completed copy stage, which the runners never ask about; keeps offline tables total.
NOT_APPLICABLE = "NOT-APPLICABLE"

# The tracking issue, as plain text. WHY: it lives in the private development archive, which public
# users cannot open, and issue numbers do not carry over to the public repository (#3646), so a
# link would 404 now and could later name an unrelated public issue.
ISSUE_REF = "NewSheep issue #3245 (private development archive)"
RECOVERY_DOC = "SheepStation/README.md#install-mac-os-922-on-a-new-disk"

# The "Updating Apple hard disk drivers" status-label pin. Same crop box and digest as
# run_native_atapi_install.COPY_SHEET_STATIC_CROPS["status"] (a test keeps them equal). The label
# is drawn by the installer's custom progress control, so Backend A has no text for it; pixels are
# the only sensor. It matched the first post-Start capture of every retained 9.2.2 stall at
# 640x480 and none of the passes (i3245.hoLgDe/RESULT.md, "Independent pixel check").
DRIVER_UPDATE_STATUS_BOX = (133, 220, 423, 240)
DRIVER_UPDATE_STATUS_SHA256 = "9f181bdf8e184621420168f56694575fe222cb804581100d4652d3761299aa39"

# Target-disk sectors written in the installer boot ([ATA] exit summary, first sec_wr=, the bus
# total). Retained runs: every stall wrote 947 (driver rewrite only, preformatted 2 GiB target);
# initialising the target in the same boot adds about 17,800 (guest-formatted passes 675,096 vs
# preformatted 657,273); the smallest copy in progress at a failure wrote 208,810. So:
#   <= DRIVER_ONLY_MAX_SECTORS  "copy never started" (16 MiB: driver rewrite plus a same-boot
#                                initialisation, with margin; not tied to the fixture's 947)
#   >= COPY_STARTED_MIN_SECTORS  "copy in progress" (32 MiB: far below any observed copy)
# Between the two is deliberately UNCLASSIFIED. Neither bound is calibrated for targets other
# than the 2-32 GiB SheepStation system disks; a far larger target's initialisation could exceed
# the first bound, which then fails safe to UNCLASSIFIED.
DRIVER_ONLY_MAX_SECTORS = 32_768
COPY_STARTED_MIN_SECTORS = 65_536

# Copy-stage outcomes (run_native_atapi_install.installer_copy_failure_outcome). Only a guest
# still running at the deadline can be a stall: a process that exited first was stopped by
# someone or crashed, and the boot log cannot tell those apart (retained SIGTERM stops print no
# [TERM-DUMP] line), so a crash during the driver update must not be excused as the known race.
DEADLINE_OUTCOME = "copy-deadline-expired"
EXIT_OUTCOMES = ("guest-exited-before-copy-deadline", "guest-exit-observed-after-copy-deadline")

# Early, log-only hint in drive_installer: the Cancel-only sheet unchanged this long with no Apple
# Software Restore. Retained passes leave that sheet for Restore within about 25 s of Start; 120 s
# is generous on a loaded host. It changes no timeout and stops nothing.
DRIVER_UPDATE_HINT_SECONDS = 120.0

FIX_TAG = "[INSTALL-PSN-FIX]"
_APP_RE = re.compile(r"^\[APP\] frontApp='(?P<app>[^']*)'")
_ATA_EXIT_PREFIX = "[ATA] reads="
_SEC_WR_RE = re.compile(r"\bsec_wr=(?P<n>\d+)\b")
_SEC_RD_RE = re.compile(r"\bsec_rd=(?P<n>\d+)\b")
_AF0_RE = re.compile(r"\[UI-AUTH\] AF0-LIVE (?:HOLD )?[^\n]*?\b(?:to|value)=(?P<v>[0-9a-fA-F]{4})\b")
_STEP_RE = re.compile(r"^installer-step-(?P<n>\d+)\.txt$")
# Receipts of the emulator-side fix (#3245): `[INSTALL-PSN-FIX] policy|applied|already-patched|
# refused ...` and `[INSTALL-PSN-FIX] summary boundary=ready|exit ... status=<status>`. The exit
# summary's status is the "fix applied" fact (a ready summary is used only when no exit summary
# printed, and the boundary is recorded). `applied` and `already-patched` both mean the patch was
# in place; every other status (guard-refused, page-cut, signature-not-seen, disabled,
# hook-not-reached) means it was not. No tagged line at all means this binary has no fix.
FIX_APPLIED_STATUSES = ("applied", "already-patched")
FIX_STATUSES = FIX_APPLIED_STATUSES + ("guard-refused", "page-cut", "signature-not-seen",
                                       "disabled", "hook-not-reached")
_FIX_SUMMARY_RE = re.compile(r"\[INSTALL-PSN-FIX\] summary\b.*?\bboundary=(?P<b>[\w-]+)")
_FIX_STATUS_RE = re.compile(r"\bstatus=(?P<s>[\w-]+)")


def boot_log_facts(text: str | None) -> dict[str, object]:
    """Facts from the installer boot log copied after the stop drain. None means unmeasured."""
    if text is None:
        return {"bootLog": False, "foregroundTracked": None, "asrSeenBootLog": None,
                "driveSetupSeen": None, "ataExitLine": False, "ataSectorsWritten": None,
                "ataSectorsRead": None, "dumpDone": False,
                "dsErr": {"status": "unmeasured", "values": []},
                "fix": {"present": False, "summary": None, "boundary": None, "status": None,
                        "reportedApplied": None}}
    lines = text.splitlines()
    apps = [m["app"] for m in (_APP_RE.match(line) for line in lines) if m]
    ata = [line for line in lines if line.startswith(_ATA_EXIT_PREFIX)]
    written = read = None
    if ata:
        # The first sec_wr=/sec_rd= on the line is the bus total; the slave breakdown repeats them.
        found_wr, found_rd = _SEC_WR_RE.search(ata[-1]), _SEC_RD_RE.search(ata[-1])
        written = int(found_wr["n"]) if found_wr else None
        read = int(found_rd["n"]) if found_rd else None
    values = [m["v"].lower() for m in _AF0_RE.finditer(text)]
    # 0000 -> ffff -> 0000 is the ROM's initialisation (CLAUDE.md section 4); any other value is
    # a recorded DSErrCode. A last value of ffff means initialisation never settled: unmeasured.
    if not values:
        dserr = "unmeasured"
    elif any(v not in ("0000", "ffff") for v in values):
        dserr = "error"
    elif values[-1] == "0000":
        dserr = "clean"
    else:
        dserr = "unmeasured"
    fix_lines = [line.strip() for line in lines if FIX_TAG in line]
    summaries = [(m["b"], line) for line in fix_lines for m in [_FIX_SUMMARY_RE.search(line)] if m]
    exits = [line for boundary, line in summaries if boundary == "exit"]
    summary = exits[-1] if exits else (summaries[-1][1] if summaries else None)
    boundary = ("exit" if exits else summaries[-1][0]) if summaries else None
    status = applied = None
    if summary is not None:
        found = _FIX_STATUS_RE.search(summary)
        status = found["s"] if found else None
        # An unknown or missing status is unparsed (None), never read as applied or not.
        if status in FIX_STATUSES:
            applied = status in FIX_APPLIED_STATUSES
    return {
        "bootLog": True,
        # [APP] lines need NS_UI_FOREGROUND_SNAPSHOT=1, which both install runners arm. Without
        # any, "Apple Software Restore never appeared" is unmeasured, not negative.
        "foregroundTracked": bool(apps),
        "asrSeenBootLog": ("Apple Software Restore" in apps) if apps else None,
        "driveSetupSeen": ("Drive Setup" in apps) if apps else None,
        "ataExitLine": bool(ata),
        "ataSectorsWritten": written,
        "ataSectorsRead": read,
        "dumpDone": "[DUMP-DONE]" in text,
        "dsErr": {"status": dserr, "values": values[-6:]},
        "fix": {"present": bool(fix_lines), "summary": summary, "boundary": boundary,
                "status": status, "reportedApplied": applied},
    }


def _front_window(render: str) -> tuple[str, list[str]] | None:
    """(title, actionable button texts) of the `<- FRONT` window in a uidump render."""
    title = None
    buttons: list[str] = []
    for line in render.splitlines():
        window = re.match(r"^  \[\d+\] '(?P<title>.*?)'\s{2,}", line)
        if window:
            if title is not None:
                break
            if line.rstrip().endswith("<- FRONT"):
                title = window["title"]
            continue
        if title is not None:
            item = re.match(r"^\s+- button\s+'(?P<text>.*)' \[actionable\]", line)
            if item:
                buttons.append(item["text"])
    return None if title is None else (title, buttons)


def png_status_digest(png: Path) -> str | None:
    """sha256 of the driver-update status crop of one 640x480 capture, or None."""
    try:
        from PIL import Image
        with Image.open(png) as handle:
            frame = handle.convert("RGB")
    except (OSError, ImportError):
        return None
    if frame.size != (640, 480):
        return None
    return hashlib.sha256(frame.crop(DRIVER_UPDATE_STATUS_BOX).tobytes()).hexdigest()


def ui_facts(artifacts: Path,
             status_digest: Callable[[Path], str | None] | None = None) -> dict[str, object]:
    """Facts from the copy stage's `installer-step-NN.txt/.png` and copy timeline."""
    status_digest = status_digest or png_status_digest
    steps = []
    try:
        names = sorted(artifacts.iterdir())
    except OSError:
        names = []
    for path in names:
        found = _STEP_RE.match(path.name)
        if found:
            try:
                steps.append((int(found["n"]), path, path.read_text(errors="replace")))
            except OSError:
                pass
    steps.sort(key=lambda row: row[0])
    fronts = [(n, path, _front_window(text), text) for n, path, text in steps]
    # A step whose front window offers Start is the Start screen; later steps are post-Start.
    start_steps = [n for n, _path, front, _text in fronts if front and "Start" in front[1]]
    post = [row for row in fronts if start_steps and row[0] > start_steps[-1]]
    timeline_start = None
    final_buttons = None
    try:
        timeline = json.loads((artifacts / "installer-copy-timeline.json").read_text())
        events = [str(e.get("event")) for e in timeline.get("events", [])]
        timeline_start = "Start-action-submitted" in events
        last = (timeline.get("lastSemanticState") or {}).get("state") or {}
        if isinstance(last.get("buttons"), list):
            final_buttons = last["buttons"]
    except (OSError, ValueError, AttributeError, TypeError):
        pass
    facts: dict[str, object] = {
        "uiSteps": len(steps), "startStep": start_steps[-1] if start_steps else None,
        "postStartSteps": [n for n, *_ in post],
        "startSubmitted": timeline_start if timeline_start is not None else (
            bool(post) if steps else None),
        "asrSeenUi": None, "lastPostStartStep": None, "driverUpdateLabel": None,
        "finalUiCancelOnly": None, "finalButtons": final_buttons,
    }
    if not post:
        return facts
    facts["asrSeenUi"] = any(
        "Apple Software Restore" in text for _n, _path, _front, text in post)
    n, path, front, _text = post[-1]
    facts["lastPostStartStep"] = n
    digest = status_digest(path.with_suffix(".png"))
    facts["driverUpdateLabel"] = None if digest is None else digest == DRIVER_UPDATE_STATUS_SHA256
    cancel_only = front is not None and front[1] == ["Cancel"]
    if final_buttons is not None and final_buttons != ["Cancel"]:
        cancel_only = False     # the deadline-time sample left the Cancel-only sheet
    facts["finalUiCancelOnly"] = cancel_only
    return facts


def collect(artifacts: Path, boot_log_text: str | None, outcome: str | None,
            status_digest: Callable[[Path], str | None] | None = None) -> dict[str, object]:
    """Gather every fact `classify` reads. Missing files become None (unmeasured), never False."""
    return {"outcome": outcome, **boot_log_facts(boot_log_text),
            **ui_facts(artifacts, status_digest)}


def classify(facts: dict[str, object]) -> dict[str, object]:
    """Return {"verdict", "reasons", "facts", ...}. Pure; see the module docstring for limits."""
    outcome = facts.get("outcome")
    written = facts.get("ataSectorsWritten")
    dserr = (facts.get("dsErr") or {}).get("status", "unmeasured")
    asr_boot, asr_ui = facts.get("asrSeenBootLog"), facts.get("asrSeenUi")
    asr_seen = True if True in (asr_boot, asr_ui) else (
        False if asr_boot is False and asr_ui is False else None)
    fix = facts.get("fix") or {}
    result: dict[str, object] = {"schema": "install-copy-verdict/1", "facts": facts,
                                 "asrSeen": asr_seen, "reasons": []}
    reasons: list[str] = result["reasons"]

    def done(verdict: str) -> dict[str, object]:
        result["verdict"] = verdict
        result["stallDespiteFix"] = (verdict == DRIVER_UPDATE_STALL
                                     and fix.get("reportedApplied") is True)
        return result

    if outcome == "completed":
        reasons.append("copy stage completed; nothing to classify")
        return done(NOT_APPLICABLE)
    if outcome is None:
        reasons.append("no copy-stage outcome was recorded")
        return done(UNCLASSIFIED)
    if outcome != DEADLINE_OUTCOME and outcome not in EXIT_OUTCOMES:
        reasons.append(f"copy-stage outcome {outcome!r} is not a deadline or guest exit; "
                       "its own error names it")
        return done(UNCLASSIFIED)
    if dserr == "error":
        reasons.append("DSErrCode [$AF0] recorded an error value: a system error is a different "
                       f"failure (values {(facts.get('dsErr') or {}).get('values')})")
        return done(UNCLASSIFIED)
    if facts.get("startSubmitted") is not True:
        reasons.append("Start was not observed as submitted")
        return done(UNCLASSIFIED)
    if written is None:
        reasons.append("no [ATA] exit summary in the boot log: sectors written are UNPRINTED")
        return done(UNCLASSIFIED)

    if written >= COPY_STARTED_MIN_SECTORS:
        if outcome != DEADLINE_OUTCOME:
            reasons.append(f"copy had started ({written} sectors written) but the guest exited "
                           "before the deadline was observed: not a timeout")
            return done(UNCLASSIFIED)
        reasons.append(f"{written} target sectors written (>= {COPY_STARTED_MIN_SECTORS}): the "
                       "copy was in progress at the deadline")
        if asr_seen is not True:
            reasons.append("Apple Software Restore was not observed, but only its copy writes "
                           "this much; the write count is the hand-off witness")
        return done(COPY_TIMEOUT)
    if written > DRIVER_ONLY_MAX_SECTORS:
        reasons.append(f"{written} sectors written is between the driver-only bound "
                       f"({DRIVER_ONLY_MAX_SECTORS}) and the copy bound "
                       f"({COPY_STARTED_MIN_SECTORS})")
        return done(UNCLASSIFIED)

    # Copy never started. Every remaining part of the signature must be measured and agree.
    missing = []
    if asr_seen is True:
        reasons.append("Apple Software Restore appeared yet the copy never wrote: contradictory")
        return done(UNCLASSIFIED)
    if asr_seen is None:
        missing.append("Apple Software Restore presence (no [APP] lines or no post-Start step)")
    if facts.get("driveSetupSeen") is not True:
        missing.append("Drive Setup's driver-update launch ([APP] frontApp='Drive Setup')")
    if facts.get("driverUpdateLabel") is not True:
        missing.append("'Updating Apple hard disk drivers' label pin on the last post-Start "
                       f"capture (got {facts.get('driverUpdateLabel')})")
    if facts.get("finalUiCancelOnly") is not True:
        missing.append("Cancel-only progress sheet at the last UI sample "
                       f"(got {facts.get('finalUiCancelOnly')})")
    if missing:
        reasons.append("copy never started, but the stall signature is incomplete: "
                       + "; ".join(missing))
        return done(UNCLASSIFIED)
    if outcome != DEADLINE_OUTCOME:
        reasons.append("full driver-update signature, but the guest exited before the deadline "
                       "was observed (an external stop or a crash; the log cannot tell which)")
        return done(UNCLASSIFIED)
    reasons.append(f"copy never started ({written} sectors written <= {DRIVER_ONLY_MAX_SECTORS}); "
                   "Apple Software Restore never appeared; Drive Setup ran; the sheet still shows "
                   "'Updating Apple hard disk drivers' with only Cancel")
    if dserr == "unmeasured":
        reasons.append("DSErrCode [$AF0] unmeasured (set NS_E2E_INSTALL_UI_AUTH=1 to measure it)")
    return done(DRIVER_UPDATE_STALL)


def summary(result: dict[str, object]) -> str:
    """One stderr line naming the verdict and the facts it used."""
    facts = result["facts"]
    dserr = facts.get("dsErr") or {}
    fix = facts.get("fix") or {}
    parts = [f"INSTALL-COPY-VERDICT: {result['verdict']}",
             f"outcome={facts.get('outcome')}",
             f"label={facts.get('driverUpdateLabel')}",
             f"asrSeen={result.get('asrSeen')}",
             f"ataSectorsWritten={facts.get('ataSectorsWritten')}",
             f"dsErr={dserr.get('status')}",
             f"fixReceipt={'present' if fix.get('present') else 'absent'}"]
    if fix.get("present"):
        parts.append(f"fixStatus={fix.get('status')}")
        parts.append(f"fixReportedApplied={fix.get('reportedApplied')}")
    return " ".join(parts)


def explanation(result: dict[str, object]) -> list[str]:
    """Extra stderr lines: the reasons, the #3245 pointer and the fix receipt, verbatim."""
    lines = [f"  reason: {reason}" for reason in result["reasons"]]
    fix = result["facts"].get("fix") or {}
    if fix.get("present"):
        lines.append(f"  fix receipt: {fix.get('summary')}")
    if result["verdict"] == DRIVER_UPDATE_STALL:
        if result.get("stallDespiteFix"):
            lines.append("  !!! STALL DESPITE FIX: the [INSTALL-PSN-FIX] summary reports the "
                         "patch in place, yet the installer stalled. This IS evidence against the fix.")
        lines.append(f"  known guest race, tracked in {ISSUE_REF}; manual recovery: "
                     f"{RECOVERY_DOC}. One such run is not evidence about the change under test.")
    return lines


def fail_suffix(result: dict[str, object] | None) -> str:
    """Short tag appended to the runner's existing FAIL line (its prefix stays unchanged)."""
    if result is None or result.get("verdict") in (None, NOT_APPLICABLE):
        return ""
    if result["verdict"] == DRIVER_UPDATE_STALL:
        extra = "; STALL DESPITE FIX" if result.get("stallDespiteFix") else ""
        return f" [copy verdict: {DRIVER_UPDATE_STALL}, #3245{extra}]"
    return f" [copy verdict: {result['verdict']}]"
