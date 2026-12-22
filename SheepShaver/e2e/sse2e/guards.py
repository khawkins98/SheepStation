"""Composable Layer-2 guard middleware unifying guest failure detectors.

Composes five previously fragmented detectors into one ordered pipeline:
  1. DSErrCode [$AF0] transitions (fail-closed on nonzero codes; ignores 0000 -> ffff init)
  2. Blocking modal alerts (sse2e.modal_alert)
  3. System / Notification Manager alerts (sse2e.system_alert)
  4. Disk First Aid completed repair (sse2e.repair)
  5. Scheduled Software Update stall (sse2e.guest_software_update)

Any fatal or refusal finding captures a self-contained failure bundle via
``sse2e.failure_bundle`` (when an artifacts directory is supplied) before
raising ``GuardTrippedError``.
"""
from __future__ import annotations

from dataclasses import dataclass, field, replace
from pathlib import Path
from typing import Any, Callable, Protocol, Sequence

from . import failure_bundle, guest_software_update, modal_alert, repair, system_alert


BLOCKING_SEVERITIES = frozenset({"fatal", "refusal"})


@dataclass(frozen=True)
class GuardFinding:
    """Structured finding emitted by a single guard check."""

    guard: str
    severity: str       # "fatal" | "refusal" | "warning"
    verdict_class: str  # "FAIL" | "UNMEASURED" | "WARNING"
    code: str
    message: str
    details: dict[str, Any] = field(default_factory=dict)

    @property
    def is_blocking(self) -> bool:
        return self.severity in BLOCKING_SEVERITIES

    def to_dict(self) -> dict[str, Any]:
        return {
            "guard": self.guard,
            "severity": self.severity,
            "verdict_class": self.verdict_class,
            "code": self.code,
            "message": self.message,
            "details": dict(self.details),
        }


class GuardTrippedError(RuntimeError):
    """Raised by ``GuardPipeline.enforce`` when one or more blocking findings trip."""

    def __init__(
        self,
        findings: Sequence[GuardFinding],
        *,
        bundle: failure_bundle.FailureBundle | None = None,
        bundle_error: str | None = None,
    ) -> None:
        self.findings = tuple(findings)
        self.bundle = bundle
        self.bundle_error = bundle_error
        blocking = [f for f in self.findings if f.is_blocking]
        primary = blocking[0] if blocking else self.findings[0]
        suffix = f" [bundle={bundle.bundle_dir}]" if bundle is not None else ""
        if len(blocking) > 1:
            suffix += f" (+{len(blocking) - 1} more blocking finding(s))"
        super().__init__(f"[{primary.guard}:{primary.code}] {primary.message}{suffix}")

    @property
    def primary(self) -> GuardFinding:
        for finding in self.findings:
            if finding.is_blocking:
                return finding
        return self.findings[0]

    @property
    def verdict_class(self) -> str:
        # FAIL outranks UNMEASURED when multiple guards trip together.
        blocking = [f for f in self.findings if f.is_blocking]
        if any(f.verdict_class == "FAIL" for f in blocking):
            return "FAIL"
        return blocking[0].verdict_class if blocking else "FAIL"


@dataclass
class GuardContext:
    """Observations and optional session handles evaluated by a ``GuardPipeline``."""

    step: str = "guard_check"
    snapshot: Any = None
    log_text: str | None = None
    screenshot_path: Path | str | None = None
    phase: str = "live"  # "live" | "shutdown"
    profile: str = ""
    timed_out: bool = False
    exit_code: int | None = None
    dserr_status: str | None = None
    artifacts_dir: Path | str | None = None
    lease: Any = None
    session: Any = None
    vnc: Any = None
    dump_dir: Path | str | None = None
    runner: Any = None
    since_line: int = 0
    extra: dict[str, Any] = field(default_factory=dict)


class Guard(Protocol):
    """Protocol for composable guard steps."""

    name: str

    def __call__(self, ctx: GuardContext) -> Sequence[GuardFinding]: ...


def _resolve_vnc(ctx: GuardContext) -> Any:
    if ctx.vnc is not None:
        return ctx.vnc
    if ctx.session is None:
        return None
    return getattr(ctx.session, "console", None) or getattr(ctx.session, "vnc", None)


def _resolve_runner(ctx: GuardContext) -> Any:
    if ctx.runner is not None:
        return ctx.runner
    if ctx.session is not None:
        runner = getattr(ctx.session, "runner", None)
        if runner is not None:
            return runner
        # A GuestSession itself can serve as the per-boot repair host handle when it
        # exposes dump_dir (repair.check_and_dismiss reads .dump_dir and attempt counters).
        if getattr(ctx.session, "dump_dir", None) is not None:
            return ctx.session
    return None


def _resolve_dump_dir(ctx: GuardContext) -> Path | str | None:
    if ctx.dump_dir is not None:
        return ctx.dump_dir
    if ctx.session is not None:
        dump_dir = getattr(ctx.session, "dump_dir", None)
        if dump_dir is not None:
            return dump_dir
    runner = _resolve_runner(ctx)
    return getattr(runner, "dump_dir", None) if runner is not None else None


# ---------------------------------------------------------------------------
# 1. DSErrCode [$AF0] transition guard
# ---------------------------------------------------------------------------


def check_dserr(
    ctx: GuardContext,
    *,
    require_measured: bool = False,
    require_settled: bool = False,
) -> list[GuardFinding]:
    """Fail closed on any nonzero DSErrCode [$AF0] transition.

    Ignores ROM initialization values (``0000`` and ``ffff``, including
    ``0000 -> ffff`` and ``none -> ffff``). Trips immediately on any nonzero
    error code (``0002``, ``0003``, ``000a``, ``000b``, etc.).
    """
    summary = failure_bundle.analyze_dserr(ctx.log_text, snapshot=ctx.snapshot)
    if summary.status == "error":
        named = [
            f"{c} ({failure_bundle.DSERR_NAMES[c]})"
            if c in failure_bundle.DSERR_NAMES
            else c
            for c in summary.codes
        ]
        return [
            GuardFinding(
                guard="dserr",
                severity="fatal",
                verdict_class="FAIL",
                code="dserr-nonzero",
                message=f"DSErrCode [$AF0] recorded nonzero error(s): {', '.join(named)}",
                details={
                    "status": summary.status,
                    "codes": list(summary.codes),
                    "samples": list(summary.samples),
                },
            )
        ]

    if require_measured and summary.status == "unmeasured":
        return [
            GuardFinding(
                guard="dserr",
                severity="refusal",
                verdict_class="UNMEASURED",
                code="dserr-unmeasured",
                message="DSErrCode [$AF0] has no settled readable sample",
                details={
                    "status": summary.status,
                    "codes": [],
                    "samples": list(summary.samples),
                },
            )
        ]

    if require_settled and summary.samples and summary.samples[-1] != "0000":
        return [
            GuardFinding(
                guard="dserr",
                severity="refusal",
                verdict_class="UNMEASURED",
                code="dserr-unsettled",
                message=f"DSErrCode [$AF0] did not settle to 0000 (last={summary.samples[-1]})",
                details={
                    "status": summary.status,
                    "codes": [],
                    "samples": list(summary.samples),
                },
            )
        ]
    return []


@dataclass(frozen=True)
class DSErrGuard:
    require_measured: bool = False
    require_settled: bool = False
    name: str = "dserr"

    def __call__(self, ctx: GuardContext) -> list[GuardFinding]:
        return check_dserr(
            ctx,
            require_measured=self.require_measured,
            require_settled=self.require_settled,
        )


# ---------------------------------------------------------------------------
# 2. Blocking modal alert guard (sse2e.modal_alert)
# ---------------------------------------------------------------------------


def check_modal_alert(
    ctx: GuardContext,
    *,
    known_rules: Sequence[modal_alert.KnownModal] = (),
    dismiss_known: bool = False,
    ignore_known: bool = True,
    require_snapshot: bool = False,
    unhandled_verdict_class: str = "FAIL",
) -> list[GuardFinding]:
    """Detect blocking modal dialogs structurally via ``sse2e.modal_alert.classify``."""
    snap = ctx.snapshot
    if snap is None:
        if (
            require_snapshot
            and not ctx.extra.get("_snapshot_dismissed")
            and not ctx.extra.get("_snapshot_timed_out")
        ):
            return [
                GuardFinding(
                    guard="modal_alert",
                    severity="refusal",
                    verdict_class="UNMEASURED",
                    code="modal-snapshot-missing",
                    message="no UI snapshot available for modal_alert check",
                )
            ]
        return []

    verdict = modal_alert.classify(snap)
    if not verdict.awaiting_input:
        return []

    matched = modal_alert.match_known(snap, known_rules) if known_rules else None
    if matched is not None:
        rule, _win, _btn = matched
        if dismiss_known:
            vnc = _resolve_vnc(ctx)
            dump_dir = _resolve_dump_dir(ctx)
            if vnc is None or dump_dir is None:
                return [
                    GuardFinding(
                        guard="modal_alert",
                        severity="refusal",
                        verdict_class="UNMEASURED",
                        code="modal-dismiss-unconfigured",
                        message=(
                            f"known modal {rule.name!r} matched but VNC or dump_dir is "
                            "missing for dismissal"
                        ),
                        details={"rule": rule.name, "verdict": verdict.to_dict()},
                    )
                ]
            try:
                dismissal = modal_alert.dismiss_known(
                    vnc, dump_dir, known_rules, snap=snap
                )
            except modal_alert.ModalUnmeasured as exc:
                return [
                    GuardFinding(
                        guard="modal_alert",
                        severity="refusal",
                        verdict_class="UNMEASURED",
                        code="modal-dismiss-failed",
                        message=str(exc),
                        details={"rule": rule.name, "verdict": verdict.to_dict()},
                    )
                ]
            return [
                GuardFinding(
                    guard="modal_alert",
                    severity="warning",
                    verdict_class="WARNING",
                    code="modal-known-dismissed",
                    message=f"dismissed known modal {rule.name!r} ({verdict.text or verdict.title})",
                    details={
                        "rule": rule.name,
                        "clicked": list(dismissal.clicked) if dismissal else None,
                        "verdict": verdict.to_dict(),
                    },
                )
            ]
        if ignore_known:
            return []

    return [
        GuardFinding(
            guard="modal_alert",
            severity="fatal" if unhandled_verdict_class == "FAIL" else "refusal",
            verdict_class=unhandled_verdict_class,
            code="modal-awaiting-input",
            message=verdict.log_line(),
            details={"verdict": verdict.to_dict()},
        )
    ]


@dataclass(frozen=True)
class ModalAlertGuard:
    known_rules: tuple[modal_alert.KnownModal, ...] = ()
    dismiss_known: bool = False
    ignore_known: bool = True
    require_snapshot: bool = False
    unhandled_verdict_class: str = "FAIL"
    name: str = "modal_alert"

    def __call__(self, ctx: GuardContext) -> list[GuardFinding]:
        return check_modal_alert(
            ctx,
            known_rules=self.known_rules,
            dismiss_known=self.dismiss_known,
            ignore_known=self.ignore_known,
            require_snapshot=self.require_snapshot,
            unhandled_verdict_class=self.unhandled_verdict_class,
        )


# ---------------------------------------------------------------------------
# 3. System / Notification Manager alert guard (sse2e.system_alert)
# ---------------------------------------------------------------------------


def _scan_log_since(
    text: str,
    *,
    allow: Sequence[system_alert.Allowed],
    allow_titles: tuple[str, ...],
    since_line: int,
) -> system_alert.AlertReport:
    """Delegate to ``system_alert.scan_log`` while scoping modal lines to ``lines[since_line:]``."""
    scan_text = text
    if since_line > 0 and text:
        lines = text.splitlines()
        ready = next(
            (i for i, line in enumerate(lines) if system_alert.READY_MARKER in line),
            None,
        )
        if ready is not None and since_line > ready + 1:
            # Preserve an [APP] liveness witness before READY (outside scan_log's
            # ready+1..stop modal window) plus READY itself so pre-step modals in
            # lines[ready+1:since_line] do not permanently re-trip subsequent waits.
            first_app = next(
                (line for line in lines[:since_line] if system_alert.APP_RE.search(line)),
                None,
            )
            shutdown_before_since = any(
                system_alert.SHUTDOWN_MARKER in line
                for line in lines[ready + 1 : since_line]
            )
            window_lines: list[str] = []
            if first_app is not None:
                window_lines.append(first_app)
            window_lines.append(lines[ready])
            if shutdown_before_since:
                window_lines.append(system_alert.SHUTDOWN_MARKER)
            window_lines.extend(lines[since_line:])
            scan_text = "\n".join(window_lines)

    report = system_alert.scan_log(scan_text, allow=allow)
    if report.status == "alert" and allow_titles:
        remaining = [a for a in report.alerts if a.get("title") not in allow_titles]
        if not remaining:
            return system_alert.AlertReport(
                "clear",
                "no unallowed dialog came frontmost after READY",
                source="log",
            )
        first = remaining[0]
        return system_alert.AlertReport(
            "alert",
            f"{len(remaining)} unexpected dialog(s) came frontmost after READY, "
            f"first: app={first['front_app']!r} win={first['win']} "
            f"title={first['title']!r} ticks={first['ticks']}",
            remaining,
            "log",
        )
    return report


def check_system_alert(
    ctx: GuardContext,
    *,
    mode: str = system_alert.DEFAULT_MODE,
    nm_reader: str = "auto",
    readers: Sequence[str] | None = None,
    allow: Sequence[system_alert.Allowed] = system_alert.ALLOWLIST,
    nm_allow: Sequence[tuple[str, str]] = system_alert.NM_ALLOWLIST,
    allow_titles: Sequence[str] = (),
    expected_dialogs: Sequence[system_alert.Allowed] = (),
    through_poweroff: str | None = None,
    since_line: int = 0,
    require_snapshot: bool = False,
) -> list[GuardFinding]:
    """Compose ``sse2e.system_alert`` readers and allowlists."""
    if mode not in system_alert.MODES:
        raise ValueError(f"unknown system_alert mode {mode!r}")
    if mode == "off":
        return []

    allow_titles_tuple = tuple(allow_titles)
    effective_since = max(0, since_line, ctx.since_line, ctx.extra.get("alert_log_cursor", 0))
    snapshot_dismissed = bool(ctx.extra.get("_snapshot_dismissed"))
    snapshot_timed_out = bool(ctx.extra.get("_snapshot_timed_out"))
    is_shutdown = ctx.phase == "shutdown" or bool(
        ctx.log_text and system_alert.SHUTDOWN_MARKER in ctx.log_text
    )

    if readers is None:
        if is_shutdown:
            shutdown_readers = ["nm", "log"]
            if (
                ctx.snapshot is not None
                and not snapshot_dismissed
                and not snapshot_timed_out
            ):
                shutdown_readers.append("snapshot")
            selected_readers: tuple[str, ...] = tuple(shutdown_readers)
        else:
            # During live polling before shutdown, NM queue/trace summaries have not been
            # printed yet; evaluate snapshot dialogs (and [APP] modal=1 when [READY] exists).
            live: list[str] = []
            if (
                ctx.snapshot is not None
                and not snapshot_dismissed
                and not snapshot_timed_out
            ):
                live.append("snapshot")
            if ctx.log_text and system_alert.READY_MARKER in ctx.log_text:
                live.append("log")
            selected_readers = tuple(live)
    else:
        if snapshot_dismissed or snapshot_timed_out:
            selected_readers = tuple(r for r in readers if r != "snapshot")
        else:
            selected_readers = tuple(readers)

    if not selected_readers:
        return []

    resolved_nm_reader = system_alert.resolve_reader(nm_reader, ctx.profile)
    reports: list[system_alert.AlertReport] = []
    for reader_name in selected_readers:
        if reader_name == "nm":
            text = ctx.log_text or ""
            if resolved_nm_reader == "queue":
                reports.append(system_alert.scan_nm_queue(text, allow=nm_allow))
            else:
                reports.append(
                    system_alert.scan_nm(
                        text, allow=nm_allow, through_poweroff=through_poweroff
                    )
                )
        elif reader_name == "nm_queue":
            reports.append(system_alert.scan_nm_queue(ctx.log_text or "", allow=nm_allow))
        elif reader_name == "nm_trace":
            reports.append(
                system_alert.scan_nm(
                    ctx.log_text or "", allow=nm_allow, through_poweroff=through_poweroff
                )
            )
        elif reader_name == "log":
            reports.append(
                _scan_log_since(
                    ctx.log_text or "",
                    allow=allow,
                    allow_titles=allow_titles_tuple,
                    since_line=effective_since,
                )
            )
        elif reader_name == "snapshot":
            # Transient empty snap.windows during live waits (mid-redraw / pre-desktop)
            # is not a fatal UNMEASURED abort; reserve empty-window refusal for
            # phase == "shutdown" or explicit require_snapshot=True.
            if (
                ctx.snapshot is not None
                and not getattr(ctx.snapshot, "windows", None)
                and not is_shutdown
                and not require_snapshot
            ):
                reports.append(
                    system_alert.AlertReport(
                        "clear",
                        "UIDUMP listed no windows during live phase (transient)",
                        source="uidump",
                    )
                )
            else:
                reports.append(
                    system_alert.scan_snapshot(
                        ctx.snapshot, allow_titles=allow_titles_tuple, expected_dialogs=expected_dialogs
                    )
                )
        else:
            raise ValueError(f"unknown system_alert reader {reader_name!r}")

    combined = system_alert.combine(*reports)
    if combined.status == "clear":
        return []

    verdict = system_alert.scored(combined, mode)
    if combined.status == "alert":
        severity = "fatal" if verdict == "FAIL" else "warning"
        verdict_class = "FAIL" if verdict == "FAIL" else "WARNING"
        code = "system-alert"
    else:
        severity = "refusal" if verdict == "UNMEASURED" else "warning"
        verdict_class = "UNMEASURED" if verdict == "UNMEASURED" else "WARNING"
        code = "system-alert-unmeasured"

    return [
        GuardFinding(
            guard="system_alert",
            severity=severity,
            verdict_class=verdict_class,
            code=code,
            message=combined.reason,
            details={
                "mode": mode,
                "nm_reader": resolved_nm_reader,
                "report": combined.to_dict(),
            },
        )
    ]


@dataclass(frozen=True)
class SystemAlertGuard:
    mode: str = system_alert.DEFAULT_MODE
    nm_reader: str = "auto"
    readers: tuple[str, ...] | None = None
    allow: tuple[system_alert.Allowed, ...] = system_alert.ALLOWLIST
    nm_allow: tuple[tuple[str, str], ...] = system_alert.NM_ALLOWLIST
    allow_titles: tuple[str, ...] = ()
    through_poweroff: str | None = None
    since_line: int = 0
    require_snapshot: bool = False
    name: str = "system_alert"
    expected_dialogs: tuple[system_alert.Allowed, ...] = ()

    def __call__(self, ctx: GuardContext) -> list[GuardFinding]:
        return check_system_alert(
            ctx,
            mode=self.mode,
            nm_reader=self.nm_reader,
            readers=self.readers,
            allow=self.allow,
            nm_allow=self.nm_allow,
            allow_titles=self.allow_titles,
            expected_dialogs=self.expected_dialogs,
            through_poweroff=self.through_poweroff,
            since_line=self.since_line,
            require_snapshot=self.require_snapshot,
        )


# ---------------------------------------------------------------------------
# 4. Disk First Aid completed-repair guard (sse2e.repair)
# ---------------------------------------------------------------------------


def check_disk_repair(
    ctx: GuardContext,
    *,
    auto_dismiss: bool = False,
    fail_on_detect: bool = True,
    fail_on_host_dismiss: bool = False,
) -> list[GuardFinding]:
    """Detect (and optionally dismiss) a completed Disk First Aid alert via ``sse2e.repair``.

    Reports loudly whenever host-side detection/dismissal fires because
    ``NS_AUTO_CONFIRM_REPAIR`` is expected to handle it in-emulator.
    """
    runner = _resolve_runner(ctx)
    vnc = _resolve_vnc(ctx)
    artifacts_raw = (
        ctx.artifacts_dir
        if ctx.artifacts_dir is not None
        else (getattr(ctx.session, "artifacts_dir", None) if ctx.session is not None else None)
    )
    if auto_dismiss and runner is not None and vnc is not None:
        artifacts = Path(artifacts_raw) if artifacts_raw is not None else None
        if artifacts is not None:
            try:
                fired = repair.check_and_dismiss(runner, vnc, artifacts)
            except repair.DiskRepairStuckError as exc:
                return [
                    GuardFinding(
                        guard="disk_repair",
                        severity="fatal",
                        verdict_class="FAIL",
                        code="disk-repair-stuck",
                        message=str(exc),
                        details={"regression": True},
                    )
                ]
            if fired:
                sev = "fatal" if fail_on_host_dismiss else "warning"
                vclass = "FAIL" if fail_on_host_dismiss else "WARNING"
                return [
                    GuardFinding(
                        guard="disk_repair",
                        severity=sev,
                        verdict_class=vclass,
                        code="disk-repair-host-dismissed",
                        message=(
                            "WARNING: host-side Disk First Aid dismissal fired; "
                            "in-emulator NS_AUTO_CONFIRM_REPAIR gate did not handle it"
                        ),
                        details={"dismissed": True, "regression": True},
                    )
                ]
            return []

    button = repair.completed_disk_repair_button(ctx.snapshot) if ctx.snapshot is not None else None
    visual = False
    unsupported_size: tuple[int, int] | None = None

    def _record_size(size: tuple[int, int]) -> None:
        nonlocal unsupported_size
        unsupported_size = size

    if button is None and ctx.screenshot_path is not None:
        visual = repair.is_completed_disk_repair_frame(
            Path(ctx.screenshot_path),
            on_unsupported_size=_record_size,
        )

    if button is None and not visual:
        return []

    source = "uidump" if button is not None else "visual-640x480"
    sev = "fatal" if fail_on_detect else "warning"
    vclass = "FAIL" if fail_on_detect else "WARNING"
    return [
        GuardFinding(
            guard="disk_repair",
            severity=sev,
            verdict_class=vclass,
            code="disk-repair-completed",
            message=(
                f"WARNING: completed Disk First Aid alert detected via {source}; "
                "in-emulator NS_AUTO_CONFIRM_REPAIR gate did not clear it"
            ),
            details={
                "source": source,
                "button": button.text if button is not None else None,
                "regression": True,
                "unsupported_size": unsupported_size,
            },
        )
    ]


@dataclass(frozen=True)
class DiskRepairGuard:
    auto_dismiss: bool = False
    fail_on_detect: bool = True
    fail_on_host_dismiss: bool = False
    name: str = "disk_repair"

    def __call__(self, ctx: GuardContext) -> list[GuardFinding]:
        return check_disk_repair(
            ctx,
            auto_dismiss=self.auto_dismiss,
            fail_on_detect=self.fail_on_detect,
            fail_on_host_dismiss=self.fail_on_host_dismiss,
        )


# ---------------------------------------------------------------------------
# 5. Scheduled Software Update stall guard (sse2e.guest_software_update)
# ---------------------------------------------------------------------------


def check_software_update(ctx: GuardContext) -> list[GuardFinding]:
    """Classify a Shut Down timeout caused by Mac OS 9's scheduled Software Update Engine.

    Delegates strictly to ``sse2e.guest_software_update.stall_excuse`` so all
    $AF0, crash, and panel-seen vetoes stay authoritative.
    """
    if not ctx.log_text or not ctx.timed_out:
        return []

    dserr_status = ctx.dserr_status
    if dserr_status is None:
        summary = failure_bundle.analyze_dserr(ctx.log_text, snapshot=ctx.snapshot)
        if summary.status in ("clean", "error"):
            dserr_status = summary.status

    excuse = guest_software_update.stall_excuse(
        ctx.log_text,
        timed_out=ctx.timed_out,
        exit_code=ctx.exit_code,
        dserr_status=dserr_status,
    )
    if not excuse.granted:
        return []

    report = guest_software_update.scan(ctx.log_text)
    return [
        GuardFinding(
            guard="software_update",
            severity="refusal",
            verdict_class="UNMEASURED",
            code=guest_software_update.OUTCOME,
            message=guest_software_update.explain(report, excuse),
            details={
                "outcome": guest_software_update.OUTCOME,
                "af0_readings": excuse.af0_readings,
                "reason": excuse.reason,
                "report": report.to_dict(),
            },
        )
    ]


@dataclass(frozen=True)
class SoftwareUpdateGuard:
    name: str = "software_update"

    def __call__(self, ctx: GuardContext) -> list[GuardFinding]:
        return check_software_update(ctx)


# ---------------------------------------------------------------------------
# Composable pipeline
# ---------------------------------------------------------------------------


class GuardPipeline:
    """Ordered, composable sequence of Layer-2 guards."""

    def __init__(self, guards: Sequence[Callable[[GuardContext], Sequence[GuardFinding]]] = ()):
        self._guards = tuple(guards)

    @property
    def guards(self) -> tuple[Callable[[GuardContext], Sequence[GuardFinding]], ...]:
        return self._guards

    def with_guard(
        self, guard: Callable[[GuardContext], Sequence[GuardFinding]]
    ) -> "GuardPipeline":
        return GuardPipeline((*self._guards, guard))

    def check(self, ctx: GuardContext) -> list[GuardFinding]:
        """Run all guards in order and return every finding."""
        findings: list[GuardFinding] = []
        eval_ctx = ctx
        for guard in self._guards:
            step_findings = list(guard(eval_ctx))
            findings.extend(step_findings)
            if any(
                f.code in ("disk-repair-host-dismissed", "modal-known-dismissed")
                and not f.is_blocking
                for f in step_findings
            ):
                # Pre-dismiss snapshot is stale once a guard just sent a dismissal action;
                # skip downstream snapshot alert checks in this same pass.
                extra = dict(eval_ctx.extra)
                extra["_snapshot_dismissed"] = True
                eval_ctx = replace(eval_ctx, snapshot=None, extra=extra)
        return findings

    def enforce(
        self,
        ctx: GuardContext,
        *,
        capture_bundle: bool = True,
        bundle_dir: Path | str | None = None,
    ) -> list[GuardFinding]:
        """Run all guards; on blocking findings, capture a failure bundle then raise."""
        findings = self.check(ctx)
        blocking = [f for f in findings if f.is_blocking]
        if not blocking:
            return findings

        target_artifacts = bundle_dir if bundle_dir is not None else ctx.artifacts_dir
        bundle: failure_bundle.FailureBundle | None = None
        bundle_error: str | None = None
        if capture_bundle and target_artifacts is not None:
            verdict_class = (
                "FAIL"
                if any(f.verdict_class == "FAIL" for f in blocking)
                else blocking[0].verdict_class
            )
            reason = "; ".join(f"[{f.guard}:{f.code}] {f.message}" for f in blocking)
            try:
                bundle = failure_bundle.capture_failure_bundle(
                    target_artifacts,
                    step=ctx.step,
                    reason=reason,
                    verdict_class=verdict_class,
                    lease=ctx.lease,
                    session=ctx.session,
                    vnc=ctx.vnc,
                    snapshot=ctx.snapshot,
                    dump_dir=ctx.dump_dir,
                    screenshot_path=ctx.screenshot_path,
                    log_text=ctx.log_text,
                    since_line=ctx.since_line,
                )
            except Exception as exc:
                bundle_error = str(exc) or type(exc).__name__

        raise GuardTrippedError(findings, bundle=bundle, bundle_error=bundle_error)


def non_modal_pipeline(
    pipeline: GuardPipeline | None, driver=None, witness=None,
) -> GuardPipeline:
    """Retain DSErr / DiskRepair / SoftwareUpdate guards while driving expected dialogs."""
    if pipeline is None:
        pipeline = default_pipeline()
    filtered = []
    for guard in pipeline.guards:
        if isinstance(guard, ModalAlertGuard):
            continue
        if isinstance(guard, SystemAlertGuard):
            # Legacy structural waits omit both alert guards for this step.
            # Only a caller supplying scoped rules opts into checking the live
            # window and log here; the base pipeline keeps all its readers.
            if not guard.expected_dialogs:
                continue

            def check_during_dialog(ctx, original=guard):
                offset_fn = getattr(driver, "_expected_dialog_offset", None)
                offset = offset_fn(ctx, witness) if offset_fn else 0
                return original(replace(ctx, since_line=offset))

            filtered.append(check_during_dialog)
        else:
            filtered.append(guard)
    return GuardPipeline(filtered)


def default_pipeline(
    *,
    system_alert_mode: str = system_alert.DEFAULT_MODE,
    nm_reader: str = "auto",
    allow: Sequence[system_alert.Allowed] = system_alert.ALLOWLIST,
    allow_titles: Sequence[str] = (),
    expected_dialogs: Sequence[system_alert.Allowed] = (),
    since_line: int = 0,
    nm_allow: Sequence[tuple[str, str]] = system_alert.NM_ALLOWLIST,
    known_modals: Sequence[modal_alert.KnownModal] = (),
    dismiss_known_modals: bool = False,
    auto_dismiss_repair: bool = False,
    require_dserr_measured: bool = False,
) -> GuardPipeline:
    """Construct the standard ordered Layer-2 guard pipeline.

    Order:
      1. DSErrCode [$AF0] transitions (fail-closed at lowest layer)
      2. Disk First Aid completed repair (before generic modal alert catches it)
      3. Blocking modal alerts
      4. System / Notification Manager alerts
      5. Scheduled Software Update stall (at shutdown timeouts)
    """
    return GuardPipeline(
        [
            DSErrGuard(require_measured=require_dserr_measured),
            DiskRepairGuard(auto_dismiss=auto_dismiss_repair),
            ModalAlertGuard(
                known_rules=tuple(known_modals),
                dismiss_known=dismiss_known_modals,
            ),
            SystemAlertGuard(
                mode=system_alert_mode,
                nm_reader=nm_reader,
                allow=tuple(allow),
                nm_allow=tuple(nm_allow),
                allow_titles=tuple(allow_titles),
                expected_dialogs=tuple(expected_dialogs),
                since_line=since_line,
            ),
            SoftwareUpdateGuard(),
        ]
    )
