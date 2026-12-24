"""Layer-2 bounded predicate and visual-region settle waits.

Replaces blind ``time.sleep`` readiness assumptions with positive observables
(``Snapshot`` state, ``[APP]`` log cursors, host file/HTTP checks, consecutive
equal visual-region hashes) while enforcing:
  - Immediate refusal propagation on lease loss, guest exit, or ``guards.py``
    fatal/refusal findings (never spinning to deadline).
  - A single outer deadline budget covering capture and assessment (#1873/#1900).
  - An explicit bounded ``restore_settle()`` contract for Finder's spatial
    RESTORE boundary (READINESS-WAITS.md §5).
"""
from __future__ import annotations

import hashlib
import inspect
import tempfile
import time
import urllib.error
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Sequence, TypeVar

from PIL import Image, ImageChops, ImageStat

from . import failure_bundle, guards, observe, uidump

T = TypeVar("T")

# Conservative RESTORE bound matching run_photoshop_smoke.py:1055 (~6.9 s margin
# over the max observed +3.08 s post-[READY] Finder window-restore activity).
DEFAULT_RESTORE_SETTLE_S = 10.0


class WaitTimeoutError(TimeoutError):
    """Raised when a bounded positive-observable wait expires."""

    def __init__(
        self,
        message: str,
        *,
        step: str,
        timeout: float,
        attempts: int,
        bundle: failure_bundle.FailureBundle | None = None,
    ) -> None:
        self.step = step
        self.timeout = timeout
        self.attempts = attempts
        self.bundle = bundle
        suffix = f" [bundle={bundle.bundle_dir}]" if bundle is not None else ""
        super().__init__(f"{message}{suffix}")


class GuestExitedError(RuntimeError):
    """Raised immediately when the guest process or slot wrapper exits mid-wait."""

    def __init__(
        self,
        message: str,
        *,
        step: str,
        bundle: failure_bundle.FailureBundle | None = None,
    ) -> None:
        self.step = step
        self.bundle = bundle
        suffix = f" [bundle={bundle.bundle_dir}]" if bundle is not None else ""
        super().__init__(f"{message}{suffix}")


class RestoreBoundaryError(ValueError):
    """Raised when ``restore_settle`` is called with invalid bounds or missing reason."""


@dataclass(frozen=True)
class LogCursorMatch:
    """Result of ``wait_for_log_cursor`` / ``wait_for_app_event``."""

    value: Any
    next_cursor: int
    lines: tuple[str, ...]

    def __bool__(self) -> bool:
        return True


@dataclass(frozen=True)
class RegionSettleResult:
    """Result of ``wait_for_region_settle``."""

    box: tuple[int, int, int, int]
    digest: str
    consecutive: int
    attempts: int
    last_rms: float


@dataclass(frozen=True)
class RestoreSettleReceipt:
    """Receipt returned by ``restore_settle`` honoring READINESS-WAITS.md §5."""

    step: str
    seconds: float
    elapsed_s: float
    reason: str
    checks: int


def _accepts_positional_arg(fn: Callable[..., Any]) -> bool:
    try:
        sig = inspect.signature(fn)
    except (TypeError, ValueError):
        return False
    for param in sig.parameters.values():
        if param.kind in (
            inspect.Parameter.POSITIONAL_ONLY,
            inspect.Parameter.POSITIONAL_OR_KEYWORD,
            inspect.Parameter.VAR_POSITIONAL,
        ):
            return True
    return False


def _accepts_kwarg(fn: Callable[..., Any], name: str) -> bool:
    try:
        sig = inspect.signature(fn)
    except (TypeError, ValueError):
        return False
    for param in sig.parameters.values():
        if param.kind == inspect.Parameter.VAR_KEYWORD:
            return True
        if param.name == name and param.kind in (
            inspect.Parameter.POSITIONAL_OR_KEYWORD,
            inspect.Parameter.KEYWORD_ONLY,
        ):
            return True
    return False


def _try_capture_bundle(
    *,
    artifacts_dir: Path | str | None,
    step: str,
    reason: str,
    verdict_class: str,
    lease: Any = None,
    session: Any = None,
    vnc: Any = None,
    snapshot: Any = None,
    dump_dir: Path | str | None = None,
    screenshot_path: Path | str | None = None,
    log_text: str | None = None,
    since_line: int = 0,
) -> failure_bundle.FailureBundle | None:
    if artifacts_dir is None:
        return None
    try:
        return failure_bundle.capture_failure_bundle(
            artifacts_dir,
            step=step,
            reason=reason,
            verdict_class=verdict_class,
            lease=lease,
            session=session,
            vnc=vnc,
            snapshot=snapshot,
            dump_dir=dump_dir,
            screenshot_path=screenshot_path,
            log_text=log_text,
            since_line=since_line,
        )
    except Exception:
        return None


def _verify_lease_and_liveness(
    *,
    step: str,
    session: Any = None,
    lease: Any = None,
    vnc: Any = None,
    alive: Callable[[], bool] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    last_snapshot: Any = None,
    last_log_text: str | None = None,
) -> None:
    """Propagate lease refusals and guest exits immediately on the first observation."""
    if session is not None:
        for attr in ("verify_lease", "check_lease"):
            fn = getattr(session, attr, None)
            if callable(fn):
                try:
                    fn()
                except Exception as exc:
                    if capture_bundle_on_failure:
                        _try_capture_bundle(
                            artifacts_dir=artifacts_dir,
                            step=step,
                            reason=f"lease refusal: {exc}",
                            verdict_class="UNMEASURED",
                            lease=lease,
                            session=session,
                            vnc=vnc,
                            snapshot=last_snapshot,
                            log_text=last_log_text,
                        )
                    raise
                break

    if lease is not None:
        verify_fn = getattr(lease, "verify", None)
        try:
            if callable(verify_fn):
                verify_fn()
            elif callable(lease):
                lease()
        except Exception as exc:
            if capture_bundle_on_failure:
                _try_capture_bundle(
                    artifacts_dir=artifacts_dir,
                    step=step,
                    reason=f"lease refusal: {exc}",
                    verdict_class="UNMEASURED",
                    lease=lease,
                    session=session,
                    vnc=vnc,
                    snapshot=last_snapshot,
                    log_text=last_log_text,
                )
            raise

    exited = False
    if alive is not None and not alive():
        exited = True
    elif session is not None:
        is_running = getattr(session, "is_running", None)
        if callable(is_running) and not is_running():
            exited = True

    if exited:
        bundle = None
        if capture_bundle_on_failure:
            bundle = _try_capture_bundle(
                artifacts_dir=artifacts_dir,
                step=step,
                reason="guest process exited during wait",
                verdict_class="FAIL",
                lease=lease,
                session=session,
                vnc=vnc,
                snapshot=last_snapshot,
                log_text=last_log_text,
            )
        raise GuestExitedError(
            f"guest process exited while waiting for {step}",
            step=step,
            bundle=bundle,
        )


def _run_guards(
    *,
    guard_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None,
    step: str,
    snapshot: Any = None,
    log_text: str | None = None,
    screenshot_path: Path | str | None = None,
    session: Any = None,
    lease: Any = None,
    vnc: Any = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    since_line: int = 0,
    snapshot_timed_out: bool = False,
) -> None:
    if guard_pipeline is None and guard_ctx_factory is None:
        return

    sess_vnc = (
        getattr(session, "console", None) or getattr(session, "vnc", None)
        if session is not None
        else None
    )
    resolved_vnc = vnc if vnc is not None else sess_vnc
    sess_dump_dir = getattr(session, "dump_dir", None) if session is not None else None
    sess_runner = getattr(session, "runner", None) if session is not None else None

    if guard_ctx_factory is not None:
        ctx = guard_ctx_factory()
        if snapshot is not None and ctx.snapshot is None:
            ctx.snapshot = snapshot
        if log_text is not None and ctx.log_text is None:
            ctx.log_text = log_text
        if screenshot_path is not None and ctx.screenshot_path is None:
            ctx.screenshot_path = screenshot_path
        if ctx.artifacts_dir is None:
            ctx.artifacts_dir = artifacts_dir
        if ctx.lease is None:
            ctx.lease = lease
        if ctx.session is None:
            ctx.session = session
        if ctx.vnc is None:
            ctx.vnc = resolved_vnc
        if ctx.dump_dir is None:
            ctx.dump_dir = sess_dump_dir
        if ctx.runner is None:
            ctx.runner = sess_runner
        if since_line > 0 and ctx.since_line == 0:
            ctx.since_line = since_line
        if not ctx.step or ctx.step == "guard_check":
            ctx.step = step
        if snapshot_timed_out:
            ctx.extra = {**ctx.extra, "_snapshot_timed_out": True}
    else:
        extra = {"_snapshot_timed_out": True} if snapshot_timed_out else {}
        ctx = guards.GuardContext(
            step=step,
            snapshot=snapshot,
            log_text=log_text,
            screenshot_path=screenshot_path,
            artifacts_dir=artifacts_dir,
            lease=lease,
            session=session,
            vnc=resolved_vnc,
            dump_dir=sess_dump_dir,
            runner=sess_runner,
            since_line=since_line,
            extra=extra,
        )

    pipeline = (
        guard_pipeline
        if isinstance(guard_pipeline, guards.GuardPipeline)
        else (
            guards.GuardPipeline([guard_pipeline])
            if guard_pipeline is not None
            else guards.default_pipeline()
        )
    )
    pipeline.enforce(
        ctx,
        capture_bundle=capture_bundle_on_failure,
        bundle_dir=artifacts_dir,
    )


def wait_until(
    predicate: Callable[..., T | None | bool],
    *,
    step: str = "wait_until",
    timeout: float = 30.0,
    poll: float = 0.25,
    transient_exceptions: tuple[type[BaseException], ...] = (TimeoutError,),
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    vnc: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> T:
    """Poll ``predicate`` until it returns a truthy value or the outer deadline expires.

    Contract:
      - One outer deadline budget (``clock() + timeout``): transient timeouts
        retry without resetting the deadline.
      - The deadline covers both capture and assessment: a truthy value whose
        evaluation finishes at or after ``deadline`` is treated as late (unless
        ``timeout <= 0``).
      - Lease refusals, guest exits, and ``guards.py`` blocking findings
        propagate on the first poll instead of spinning to deadline.
    """
    clock = time.monotonic if clock is None else clock
    sleep = time.sleep if sleep is None else sleep
    if timeout < 0:
        raise ValueError(f"timeout must be >= 0 (got {timeout})")
    if poll < 0:
        raise ValueError(f"poll must be >= 0 (got {poll})")

    started = clock()
    deadline = started + timeout
    attempts = 0
    takes_remaining = _accepts_positional_arg(predicate)
    last_error: str | None = None

    while True:
        remaining = deadline - clock()
        if attempts > 0 and remaining <= 0:
            break
        if timeout > 0 and remaining <= 0:
            break

        log_text = log_fn() if log_fn is not None else None
        _verify_lease_and_liveness(
            step=step,
            session=session,
            lease=lease,
            vnc=vnc,
            alive=alive,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            last_log_text=log_text,
        )
        _run_guards(
            guard_pipeline=guards_pipeline,
            step=step,
            log_text=log_text,
            session=session,
            lease=lease,
            vnc=vnc,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            guard_ctx_factory=guard_ctx_factory,
        )

        attempts += 1
        try:
            result = predicate(max(0.0, remaining)) if takes_remaining else predicate()
        except transient_exceptions as exc:
            last_error = str(exc) or type(exc).__name__
            result = None

        # A reply that completes at or after the outer deadline is NOT readiness
        # (READINESS-WAITS.md §7 / #1900).
        if timeout > 0 and clock() >= deadline:
            break

        if result:
            return result  # type: ignore[return-value]

        remaining_after = deadline - clock()
        if remaining_after <= 0:
            break
        if poll > 0:
            sleep(min(poll, remaining_after))

    reason = f"timeout after {timeout:.2f}s waiting for {step} ({attempts} attempt(s))"
    if last_error:
        reason += f"; last transient error: {last_error}"
    log_text = None
    if log_fn is not None:
        try:
            log_text = log_fn()
        except Exception:
            pass
    bundle = None
    if capture_bundle_on_failure:
        bundle = _try_capture_bundle(
            artifacts_dir=artifacts_dir,
            step=step,
            reason=reason,
            verdict_class="FAIL",
            lease=lease,
            session=session,
            vnc=vnc,
            log_text=log_text,
        )
    raise WaitTimeoutError(
        reason,
        step=step,
        timeout=timeout,
        attempts=attempts,
        bundle=bundle,
    )


def wait_for_snapshot(
    snapshot_fn: Callable[..., Any],
    predicate: Callable[[Any], Any],
    *,
    step: str = "wait_for_snapshot",
    timeout: float = 30.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    transient_exceptions: tuple[type[BaseException], ...] = (
        TimeoutError,
        uidump.SnapshotUnavailable,
    ),
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    vnc: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> Any:
    """Wait until a fresh UI snapshot satisfies ``predicate(snap)``."""
    clock = time.monotonic if clock is None else clock
    sleep = time.sleep if sleep is None else sleep
    if timeout < 0:
        raise ValueError(f"timeout must be >= 0 (got {timeout})")
    if poll < 0:
        raise ValueError(f"poll must be >= 0 (got {poll})")

    started = clock()
    deadline = started + timeout
    attempts = 0
    accepts_timeout = _accepts_kwarg(snapshot_fn, "timeout")
    last_snap: Any = None
    last_refusal = None
    last_error: str | None = None

    while (remaining := deadline - clock()) > 0:
        log_text = log_fn() if log_fn is not None else None
        _verify_lease_and_liveness(
            step=step,
            session=session,
            lease=lease,
            vnc=vnc,
            alive=alive,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            last_snapshot=last_snap,
            last_log_text=log_text,
        )

        attempts += 1
        remaining = deadline - clock()
        if remaining <= 0:
            break
        req_timeout = min(snapshot_timeout, remaining)
        try:
            snap = snapshot_fn(timeout=req_timeout) if accepts_timeout else snapshot_fn()
        except transient_exceptions as exc:
            if isinstance(exc, uidump.SnapshotUnavailable):
                last_refusal = str(exc)
            last_error = str(exc) or type(exc).__name__
            # Re-read log and enforce non-snapshot-requiring guards immediately on
            # transient snapshot unavailability/timeout so fatal $AF0 / log / repair
            # errors trip on poll 1 instead of burning the outer deadline into WaitTimeoutError.
            if log_fn is not None:
                log_text = log_fn()
            _run_guards(
                guard_pipeline=guards_pipeline,
                step=step,
                snapshot=None,
                log_text=log_text,
                session=session,
                lease=lease,
                vnc=vnc,
                artifacts_dir=artifacts_dir,
                capture_bundle_on_failure=capture_bundle_on_failure,
                guard_ctx_factory=guard_ctx_factory,
                snapshot_timed_out=True,
            )
            if clock() >= deadline:
                break
            if poll > 0:
                rem = deadline - clock()
                if rem > 0:
                    sleep(min(poll, rem))
            continue

        last_snap = snap
        # Re-read log after snapshot capture so any synchronous [APP]/[UI-AUTH] lines
        # emitted while servicing the snapshot are visible to guards.
        if log_fn is not None:
            log_text = log_fn()
        _run_guards(
            guard_pipeline=guards_pipeline,
            step=step,
            snapshot=snap,
            log_text=log_text,
            session=session,
            lease=lease,
            vnc=vnc,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            guard_ctx_factory=guard_ctx_factory,
        )

        if clock() >= deadline:
            break
        if predicate(snap):
            if clock() >= deadline:
                break
            return snap

        rem = deadline - clock()
        if rem <= 0:
            break
        if poll > 0:
            sleep(min(poll, rem))

    reason = f"timeout after {timeout:.2f}s waiting for snapshot predicate {step} ({attempts} attempt(s))"
    if last_error:
        reason += f"; last snapshot error: {last_error}"
    if last_refusal and last_refusal != last_error:
        reason += f"; last snapshot refusal: {last_refusal}"
    log_text = None
    if log_fn is not None:
        try:
            log_text = log_fn()
        except Exception:
            pass
    bundle = None
    if capture_bundle_on_failure:
        bundle = _try_capture_bundle(
            artifacts_dir=artifacts_dir,
            step=step,
            reason=reason,
            verdict_class="FAIL",
            lease=lease,
            session=session,
            vnc=vnc,
            snapshot=last_snap,
            log_text=log_text,
        )
    raise WaitTimeoutError(
        reason,
        step=step,
        timeout=timeout,
        attempts=attempts,
        bundle=bundle,
    )


def wait_for_log_cursor(
    log_fn: Callable[[], str],
    matcher: Callable[[Sequence[str]], Any],
    *,
    cursor: int = 0,
    step: str = "wait_for_log_cursor",
    timeout: float = 30.0,
    poll: float = 0.2,
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> LogCursorMatch:
    """Wait until log lines at or after ``cursor`` satisfy ``matcher(lines[cursor:])``."""
    def _probe() -> LogCursorMatch | None:
        text = log_fn()
        lines = text.splitlines()
        window = lines[max(0, cursor):]
        _run_guards(
            guard_pipeline=guards_pipeline,
            step=step,
            log_text=text,
            session=session,
            lease=lease,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            guard_ctx_factory=guard_ctx_factory,
            since_line=cursor,
        )
        matched = matcher(window)
        if matched:
            return LogCursorMatch(
                value=matched,
                next_cursor=len(lines),
                lines=tuple(window),
            )
        return None

    return wait_until(
        _probe,
        step=step,
        timeout=timeout,
        poll=poll,
        guards_pipeline=None,  # Already enforced inside _probe against the same log snapshot.
        session=session,
        lease=lease,
        alive=alive,
        log_fn=log_fn,
        artifacts_dir=artifacts_dir,
        capture_bundle_on_failure=capture_bundle_on_failure,
        clock=clock,
        sleep=sleep,
    )


def wait_for_app_event(
    log_fn: Callable[[], str],
    predicate: Callable[[observe.AppEvent], bool],
    *,
    cursor: int = 0,
    step: str = "wait_for_app_event",
    timeout: float = 30.0,
    poll: float = 0.2,
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> LogCursorMatch:
    """Wait for an ``[APP]`` event after ``cursor`` matching ``predicate(AppEvent)``."""
    def _match_app(lines: Sequence[str]) -> observe.AppEvent | None:
        for line in lines:
            ev = observe.parse_app(line)
            if ev is not None and predicate(ev):
                return ev
        return None

    return wait_for_log_cursor(
        log_fn,
        _match_app,
        cursor=cursor,
        step=step,
        timeout=timeout,
        poll=poll,
        guards_pipeline=guards_pipeline,
        guard_ctx_factory=guard_ctx_factory,
        session=session,
        lease=lease,
        alive=alive,
        artifacts_dir=artifacts_dir,
        capture_bundle_on_failure=capture_bundle_on_failure,
        clock=clock,
        sleep=sleep,
    )


def wait_for_file(
    path: Path | str,
    *,
    predicate: Callable[[Path], bool] | None = None,
    require_nonempty: bool = True,
    step: str = "wait_for_file",
    timeout: float = 15.0,
    poll: float = 0.2,
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> Path:
    """Wait for a host file to appear (and optionally satisfy ``predicate(path)``)."""
    target = Path(path)

    def _check() -> Path | None:
        if not target.is_file():
            return None
        if require_nonempty and target.stat().st_size == 0:
            return None
        if predicate is not None and not predicate(target):
            return None
        return target

    return wait_until(
        _check,
        step=step,
        timeout=timeout,
        poll=poll,
        transient_exceptions=(TimeoutError, OSError),
        guards_pipeline=guards_pipeline,
        guard_ctx_factory=guard_ctx_factory,
        session=session,
        lease=lease,
        alive=alive,
        log_fn=log_fn,
        artifacts_dir=artifacts_dir,
        capture_bundle_on_failure=capture_bundle_on_failure,
        clock=clock,
        sleep=sleep,
    )


def wait_for_http(
    url_or_probe: str | Callable[..., Any],
    *,
    expected_status: int = 200,
    predicate: Callable[[Any], bool] | None = None,
    step: str = "wait_for_http",
    timeout: float = 15.0,
    poll: float = 0.25,
    request_timeout: float = 2.0,
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> Any:
    """Wait for an HTTP endpoint (or injectable HTTP probe) to return readiness."""
    if isinstance(url_or_probe, str):
        url = url_or_probe

        def _http_probe(remaining: float) -> Any:
            per_req = min(request_timeout, max(0.05, remaining))
            with urllib.request.urlopen(url, timeout=per_req) as resp:
                status = getattr(resp, "status", None)
                if status is None:
                    status = resp.getcode()
                body = resp.read()
            if status != expected_status:
                return None
            result = {"status": status, "body": body}
            if predicate is not None and not predicate(result):
                return None
            return result

        probe_fn: Callable[..., Any] = _http_probe
    else:
        probe_fn = url_or_probe

    return wait_until(
        probe_fn,
        step=step,
        timeout=timeout,
        poll=poll,
        transient_exceptions=(TimeoutError, OSError, urllib.error.URLError),
        guards_pipeline=guards_pipeline,
        guard_ctx_factory=guard_ctx_factory,
        session=session,
        lease=lease,
        alive=alive,
        log_fn=log_fn,
        artifacts_dir=artifacts_dir,
        capture_bundle_on_failure=capture_bundle_on_failure,
        clock=clock,
        sleep=sleep,
    )


def _crop_region(frame: Path | str | Image.Image, box: tuple[int, int, int, int]) -> Image.Image:
    if isinstance(frame, Image.Image):
        return frame.convert("RGB").crop(box)
    with Image.open(frame) as opened:
        return opened.convert("RGB").crop(box)


def wait_for_region_settle(
    capture_fn: Callable[..., Any],
    box: tuple[int, int, int, int],
    *,
    consecutive: int = 2,
    rms_threshold: float = 0.0,
    step: str = "wait_for_region_settle",
    timeout: float = 15.0,
    poll: float = 0.25,
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> RegionSettleResult:
    """Wait for ``consecutive`` consecutive equal (or within ``rms_threshold``) region captures.

    Use this for explicit Carbon/framebuffer regions (such as filter results or
    custom controls). Do NOT use visual-region or window-set stability heuristics
    for Finder's spatial ``RESTORE`` phase; use ``restore_settle()`` instead.
    """
    clock = time.monotonic if clock is None else clock
    sleep = time.sleep if sleep is None else sleep
    if consecutive < 2:
        raise ValueError(f"consecutive must be >= 2 (got {consecutive})")
    left, top, right, bottom = box
    if right <= left or bottom <= top:
        raise ValueError(f"region box must be non-empty (got {box!r})")

    started = clock()
    deadline = started + timeout
    attempts = 0
    streak = 0
    prev_digest: str | None = None
    prev_crop: Image.Image | None = None
    last_rms = 0.0
    last_screenshot: Path | None = None
    takes_path = _accepts_positional_arg(capture_fn)

    with tempfile.TemporaryDirectory(prefix="sse2e-region-") as tmp_dir:
        tmp_root = Path(tmp_dir)
        while deadline - clock() > 0:
            log_text = log_fn() if log_fn is not None else None
            _verify_lease_and_liveness(
                step=step,
                session=session,
                lease=lease,
                alive=alive,
                artifacts_dir=artifacts_dir,
                capture_bundle_on_failure=capture_bundle_on_failure,
                last_log_text=log_text,
            )

            attempts += 1
            frame_path = tmp_root / f"frame-{attempts:04d}.png"
            try:
                if takes_path:
                    capture_fn(str(frame_path))
                    frame_source: Path | Image.Image = frame_path
                    last_screenshot = frame_path
                else:
                    captured = capture_fn()
                    if isinstance(captured, (str, Path)):
                        frame_source = Path(captured)
                        last_screenshot = frame_source
                    elif isinstance(captured, Image.Image):
                        frame_source = captured
                        captured.save(frame_path)
                        last_screenshot = frame_path
                    else:
                        raise TypeError(f"unsupported capture return value: {type(captured)!r}")
            except TimeoutError:
                streak = 0
                prev_digest = None
                prev_crop = None
                if log_fn is not None:
                    log_text = log_fn()
                _run_guards(
                    guard_pipeline=guards_pipeline,
                    step=step,
                    log_text=log_text,
                    screenshot_path=None,
                    session=session,
                    lease=lease,
                    artifacts_dir=artifacts_dir,
                    capture_bundle_on_failure=capture_bundle_on_failure,
                    guard_ctx_factory=guard_ctx_factory,
                    snapshot_timed_out=True,
                )
                if clock() >= deadline:
                    break
                if poll > 0:
                    rem = deadline - clock()
                    if rem > 0:
                        sleep(min(poll, rem))
                continue

            _run_guards(
                guard_pipeline=guards_pipeline,
                step=step,
                log_text=log_fn() if log_fn is not None else log_text,
                screenshot_path=last_screenshot,
                session=session,
                lease=lease,
                artifacts_dir=artifacts_dir,
                capture_bundle_on_failure=capture_bundle_on_failure,
                guard_ctx_factory=guard_ctx_factory,
            )

            if clock() >= deadline:
                break

            crop = _crop_region(frame_source, box)
            digest = hashlib.sha256(crop.tobytes()).hexdigest()

            if prev_crop is None:
                streak = 1
                last_rms = 0.0
            elif rms_threshold <= 0.0:
                if digest == prev_digest:
                    streak += 1
                    last_rms = 0.0
                else:
                    streak = 1
                    last_rms = 0.0
            else:
                diff = ImageChops.difference(prev_crop, crop)
                last_rms = sum(ImageStat.Stat(diff).rms) / 3.0
                if last_rms <= rms_threshold:
                    streak += 1
                else:
                    streak = 1

            prev_digest = digest
            prev_crop = crop

            if streak >= consecutive:
                return RegionSettleResult(
                    box=box,
                    digest=digest,
                    consecutive=streak,
                    attempts=attempts,
                    last_rms=round(last_rms, 4),
                )

            rem = deadline - clock()
            if rem <= 0:
                break
            if poll > 0:
                sleep(min(poll, rem))

        reason = (
            f"timeout after {timeout:.2f}s waiting for region {box} to settle "
            f"({consecutive} consecutive frames; attempts={attempts}, streak={streak})"
        )
        bundle = None
        if capture_bundle_on_failure:
            log_text = None
            if log_fn is not None:
                try:
                    log_text = log_fn()
                except Exception:
                    pass
            bundle = _try_capture_bundle(
                artifacts_dir=artifacts_dir,
                step=step,
                reason=reason,
                verdict_class="FAIL",
                lease=lease,
                session=session,
                screenshot_path=last_screenshot,
                log_text=log_text,
            )
        raise WaitTimeoutError(
            reason,
            step=step,
            timeout=timeout,
            attempts=attempts,
            bundle=bundle,
        )


def restore_settle(
    seconds: float = DEFAULT_RESTORE_SETTLE_S,
    *,
    reason: str,
    step: str = "finder_restore_settle",
    poll: float = 0.5,
    guards_pipeline: guards.GuardPipeline | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]] | None = None,
    guard_ctx_factory: Callable[[], guards.GuardContext] | None = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> RestoreSettleReceipt:
    """Explicit bounded wait scoped strictly to Finder spatial ``RESTORE`` sites.

    READINESS-WAITS.md §5 contract:
      Finder's saved-window restoration emits no guest completion event and can
      begin up to ~3.08 s after ``[READY]`` with nothing changing beforehand.
      Do NOT replace ``RESTORE`` waits with a window-set stability heuristic
      ("no change yet" != "done"); keep this explicit bounded wait scoped only
      to ``RESTORE`` sites until an in-band emulator restore observable exists.
      Meanwhile, lease refusals, guest exits, and ``guards.py`` fatal findings
      still fail immediately during the settle interval.
    """
    clock = time.monotonic if clock is None else clock
    sleep = time.sleep if sleep is None else sleep
    if seconds <= 0:
        raise RestoreBoundaryError(f"restore_settle seconds must be > 0 (got {seconds})")
    if not isinstance(reason, str) or not reason.strip():
        raise RestoreBoundaryError("restore_settle requires a non-empty RESTORE reason")
    if poll <= 0:
        raise RestoreBoundaryError(f"restore_settle poll must be > 0 (got {poll})")

    started = clock()
    deadline = started + seconds
    checks = 0
    while True:
        log_text = log_fn() if log_fn is not None else None
        _verify_lease_and_liveness(
            step=step,
            session=session,
            lease=lease,
            alive=alive,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            last_log_text=log_text,
        )
        _run_guards(
            guard_pipeline=guards_pipeline,
            step=step,
            log_text=log_text,
            session=session,
            lease=lease,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            guard_ctx_factory=guard_ctx_factory,
        )
        checks += 1
        remaining = deadline - clock()
        if remaining <= 0:
            break
        sleep(min(poll, remaining))

    return RestoreSettleReceipt(
        step=step,
        seconds=seconds,
        elapsed_s=round(clock() - started, 4),
        reason=reason.strip(),
        checks=checks,
    )
