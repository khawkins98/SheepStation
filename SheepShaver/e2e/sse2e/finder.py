"""Layer-3 Control-Strip-aware Finder navigation and quit convergence (#3537).

Provides semantic Mac OS 9 Finder primitives over either a duck-typed
``UiDriver`` (exposing ``.snapshot()``, ``.wait_for(...)``, ``.vnc``,
``.session``, and ``.capture_failure(...)``) or an explicit ``(session, vnc)``
pair, without importing ``sse2e.driver`` directly.

Key invariants:
  - **Control Strip avoidance:** desktop/window pointer clicks never target the
    bottom-left / screen-bottom Control Strip exclusion region.
  - **Zero-sized utility window tolerance:** transient zero-sized non-dialog
    utility windows are skipped when determining front/opened windows, and a
    degenerate window never satisfies an opened-window target.
  - **No blind post-Cmd-O sleeps:** every volume/folder/app open converges on
    live ``Snapshot`` predicates via ``sse2e.waits`` and ``sse2e.guards``.
    Spatial ``RESTORE`` delays stay explicitly scoped to ``restore_settle()``
    (``READINESS-WAITS.md`` §5).
  - **Transition-safe quit convergence:** ``quit_to_finder()`` handles modal
    Save/Don't Save/Discard prompts structurally and requires ``>= 2``
    consecutive qualifying Finder frames (matching ``drive._await_front_app``)
    so a single spurious Finder idle frame cannot false-pass.
"""
from __future__ import annotations

import inspect
import time
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from . import failure_bundle, finder_shadow, guards, modal_alert, observe, session as session_mod, uidump, waits

# Stock 9.2.2 Control Strip sits in the bottom 24 px (`control_strip_frame.py`);
# 36 px gives margin for the tab/border shadow across 640x480 and larger modes.
DEFAULT_CONTROL_STRIP_HEIGHT = 36
DEFAULT_QUIT_SETTLE_FRAMES = 3
DEFAULT_QUIT_REISSUE_AFTER_S = 5.0
FINDER_TYPE_HEX = "464e4452"
FINDER_SIG_HEX = "4d414353"

_CONTROL_STRIP_TITLES = frozenset({"control strip", "control strip extension"})
_QUOTES = str.maketrans({"\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"'})
_OFFSCREEN = 16384


class FinderError(RuntimeError):
    """Raised when a Finder navigation, click, or ownership invariant fails."""

    def __init__(
        self,
        message: str,
        *,
        bundle: failure_bundle.FailureBundle | None = None,
    ) -> None:
        self.bundle = bundle
        suffix = f" [bundle={bundle.bundle_dir}]" if bundle is not None else ""
        super().__init__(f"{message}{suffix}")


class FinderOpenError(waits.WaitTimeoutError):
    """Raised when a Finder volume, folder, or application open does not converge."""

    def __init__(
        self,
        message: str,
        *,
        step: str,
        timeout: float,
        attempts: int,
        bundle: failure_bundle.FailureBundle | None = None,
        receipt: dict[str, Any] | None = None,
    ) -> None:
        self.receipt = receipt or {}
        super().__init__(
            message,
            step=step,
            timeout=timeout,
            attempts=attempts,
            bundle=bundle,
        )


class FinderQuitError(waits.WaitTimeoutError):
    """Raised when quitting an application does not converge on settled Finder."""


@dataclass
class _UiContext:
    driver: Any
    session: Any
    vnc: Any
    dump_dir: Path | None
    artifacts_dir: Path | None
    snapshot_fn: Callable[..., uidump.Snapshot]
    driver_wait_for: Callable[..., Any] | None
    capture_failure_fn: Callable[..., Any] | None
    log_fn: Callable[[], str] | None
    alive: Callable[[], bool] | None
    guards_pipeline: guards.GuardPipeline | None
    clock: Callable[[], float]
    sleep: Callable[[float], None]

    def snapshot(self, *, timeout: float = 5.0, enforce_guards: bool = False) -> uidump.Snapshot:
        kwargs: dict[str, Any] = {}
        if _accepts_kwarg(self.snapshot_fn, "timeout"):
            kwargs["timeout"] = timeout
        if _accepts_kwarg(self.snapshot_fn, "enforce_guards"):
            kwargs["enforce_guards"] = enforce_guards
        return self.snapshot_fn(**kwargs)

    def raw_snapshot_fn(self) -> Callable[..., uidump.Snapshot]:
        accepts_timeout = _accepts_kwarg(self.snapshot_fn, "timeout")
        accepts_enforce = _accepts_kwarg(self.snapshot_fn, "enforce_guards")
        if not accepts_enforce:
            return self.snapshot_fn

        def _raw_snap(*, timeout: float = 5.0) -> uidump.Snapshot:
            kwargs: dict[str, Any] = {"enforce_guards": False}
            if accepts_timeout:
                kwargs["timeout"] = timeout
            return self.snapshot_fn(**kwargs)

        return _raw_snap

    def vnc_or_none(self) -> Any:
        if self.vnc is not None:
            return self.vnc
        if self.driver is not None:
            fn = getattr(self.driver, "_vnc_or_none", None)
            if callable(fn):
                cand = fn()
                if cand is not None:
                    return cand
            else:
                try:
                    cand = getattr(self.driver, "vnc", None)
                except RuntimeError:
                    cand = None
                if cand is not None:
                    return cand
        if self.session is not None:
            try:
                cand = (
                    getattr(self.session, "console", None)
                    or getattr(self.session, "vnc", None)
                    or getattr(self.session, "_console_client", None)
                    or getattr(self.session, "_vnc_client", None)
                )
            except RuntimeError:
                cand = None
            if cand is not None:
                return cand
        return None

    def _driver_has_vnc(self) -> bool:
        if self.driver is None:
            return False
        fn = getattr(self.driver, "_vnc_or_none", None)
        if callable(fn):
            return fn() is not None
        try:
            return getattr(self.driver, "vnc", None) is not None
        except RuntimeError:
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


def _looks_like_driver(obj: Any) -> bool:
    if obj is None:
        return False
    has_snap = callable(getattr(obj, "snapshot", None))
    if not has_snap:
        return False
    for attr in ("wait_for", "capture_failure", "guard_pipeline", "guards_pipeline", "_vnc_or_none"):
        if hasattr(obj, attr):
            return True
    try:
        return hasattr(obj, "vnc")
    except RuntimeError:
        return True


def _resolve_context(
    target: Any = None,
    vnc: Any = None,
    *,
    session: Any = None,
    dump_dir: Path | str | None = None,
    artifacts_dir: Path | str | None = None,
    log_fn: Callable[[], str] | None = None,
    alive: Callable[[], bool] | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    guards_pipeline: guards.GuardPipeline | None = None,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> _UiContext:
    if isinstance(target, _UiContext):
        return target
    driver = None
    if target is not None:
        if _looks_like_driver(target):
            driver = target
            if session is None:
                session = getattr(target, "session", None)
        else:
            if session is None:
                session = target

    if vnc is None and session is not None:
        try:
            vnc = (
                getattr(session, "console", None)
                or getattr(session, "vnc", None)
                or getattr(session, "_console_client", None)
                or getattr(session, "_vnc_client", None)
            )
        except RuntimeError:
            vnc = None

    resolved_dump = dump_dir
    if resolved_dump is None and driver is not None:
        resolved_dump = getattr(driver, "dump_dir", None)
        if resolved_dump is None:
            resolved_dump = getattr(driver, "_dump_dir", None)
    if resolved_dump is None and session is not None:
        resolved_dump = getattr(session, "dump_dir", None)
    dump_path = Path(resolved_dump) if resolved_dump is not None else None

    resolved_artifacts = artifacts_dir
    if resolved_artifacts is None and driver is not None:
        resolved_artifacts = getattr(driver, "artifacts_dir", None)
    if resolved_artifacts is None and session is not None:
        resolved_artifacts = getattr(session, "artifacts_dir", None)
    artifacts_path = Path(resolved_artifacts) if resolved_artifacts is not None else None

    resolved_log_fn = log_fn
    if resolved_log_fn is None and driver is not None:
        for attr in ("_log_fn", "log_text"):
            cand = getattr(driver, attr, None)
            if callable(cand):
                resolved_log_fn = cand
                break
            if isinstance(cand, str):
                text_val = cand
                resolved_log_fn = lambda t=text_val: t
                break
    if resolved_log_fn is None and session is not None:
        cand = getattr(session, "log_text", None)
        if callable(cand):
            resolved_log_fn = cand
        elif isinstance(cand, str):
            text_val = cand
            resolved_log_fn = lambda t=text_val: t

    resolved_alive = alive
    if resolved_alive is None and driver is not None:
        for attr in ("alive", "is_running"):
            cand = getattr(driver, attr, None)
            if callable(cand):
                resolved_alive = cand
                break
    if resolved_alive is None and session is not None:
        cand = getattr(session, "is_running", None)
        if callable(cand):
            resolved_alive = cand

    resolved_snap_fn = snapshot_fn
    if resolved_snap_fn is None and driver is not None:
        cand = getattr(driver, "snapshot", None)
        if callable(cand):
            resolved_snap_fn = cand
    if resolved_snap_fn is None and session is not None:
        cand = getattr(session, "snapshot", None)
        if callable(cand):
            resolved_snap_fn = cand
    if resolved_snap_fn is None and dump_path is not None:
        resolved_snap_fn = lambda timeout=5.0: uidump.snapshot(dump_path, timeout=timeout)
    if resolved_snap_fn is None:
        raise ValueError(
            "finder requires a duck-typed UiDriver, snapshot_fn, session.snapshot, or dump_dir"
        )

    resolved_guards = guards_pipeline
    if resolved_guards is None and driver is not None:
        resolved_guards = getattr(driver, "guard_pipeline", None)
        if resolved_guards is None:
            resolved_guards = getattr(driver, "guards_pipeline", None)
    if resolved_guards is None:
        resolved_guards = guards.default_pipeline()

    driver_wait_for = getattr(driver, "wait_for", None) if driver is not None else None
    if not callable(driver_wait_for):
        driver_wait_for = None

    capture_failure_fn = (
        getattr(driver, "capture_failure", None) if driver is not None else None
    )
    if not callable(capture_failure_fn):
        capture_failure_fn = None

    # Match the driver's timing source unless the operation explicitly overrides it.
    # Resolve stdlib defaults here so a caller's injected clock can drive the whole poll.
    driver_clock = getattr(driver, "_clock", None)
    driver_sleep = getattr(driver, "_sleep", None)
    if not callable(driver_clock) or not callable(driver_sleep):
        driver_clock, driver_sleep = time.monotonic, time.sleep
    clock = driver_clock if clock is None else clock
    sleep = driver_sleep if sleep is None else sleep

    return _UiContext(
        driver=driver,
        session=session,
        vnc=vnc,
        dump_dir=dump_path,
        artifacts_dir=artifacts_path,
        snapshot_fn=resolved_snap_fn,
        driver_wait_for=driver_wait_for,
        capture_failure_fn=capture_failure_fn,
        log_fn=resolved_log_fn,
        alive=resolved_alive,
        guards_pipeline=resolved_guards,
        clock=clock,
        sleep=sleep,
    )


def _capture_failure(
    ctx: _UiContext,
    *,
    step: str,
    reason: str,
    verdict_class: str = "FAIL",
    snapshot: Any = None,
) -> failure_bundle.FailureBundle | None:
    if ctx.capture_failure_fn is not None:
        try:
            kwargs: dict[str, Any] = {}
            for key, val in (
                ("step", step),
                ("reason", reason),
                ("verdict_class", verdict_class),
                ("snapshot", snapshot),
            ):
                if _accepts_kwarg(ctx.capture_failure_fn, key):
                    kwargs[key] = val
            if kwargs:
                res = ctx.capture_failure_fn(**kwargs)
            else:
                res = ctx.capture_failure_fn(step, reason)
            if isinstance(res, failure_bundle.FailureBundle):
                return res
        except Exception:
            pass
    if ctx.artifacts_dir is None:
        return None
    try:
        return failure_bundle.capture_failure_bundle(
            ctx.artifacts_dir,
            step=step,
            reason=reason,
            verdict_class=verdict_class,
            session=ctx.session,
            vnc=ctx.vnc_or_none(),
            snapshot=snapshot,
            dump_dir=ctx.dump_dir,
            log_fn=ctx.log_fn,
        )
    except Exception:
        return None


def _wait_for_snapshot(
    ctx: _UiContext,
    predicate: Callable[[uidump.Snapshot], Any],
    *,
    step: str,
    timeout: float,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    guards_pipeline: guards.GuardPipeline | None = None,
    use_driver_wait: bool = True,
    capture_bundle_on_failure: bool | None = None,
) -> uidump.Snapshot:
    """Wait via duck-typed ``driver.wait_for`` when compatible, else ``waits.wait_for_snapshot``."""
    pipeline = ctx.guards_pipeline if guards_pipeline is None else guards_pipeline
    should_bundle = (
        (ctx.artifacts_dir is not None)
        if capture_bundle_on_failure is None
        else capture_bundle_on_failure
    )
    if use_driver_wait and ctx.driver_wait_for is not None:
        default_timing = ctx.clock is time.monotonic and ctx.sleep is time.sleep
        driver_timing = (
            ctx.clock is getattr(ctx.driver, "_clock", None)
            and ctx.sleep is getattr(ctx.driver, "_sleep", None)
        )
        accepts_clock = _accepts_kwarg(ctx.driver_wait_for, "clock") and _accepts_kwarg(
            ctx.driver_wait_for, "sleep"
        )
        accepts_guards = guards_pipeline is None or _accepts_kwarg(
            ctx.driver_wait_for, "guards_pipeline"
        )
        if (default_timing or driver_timing or accepts_clock) and accepts_guards:
            kwargs: dict[str, Any] = {}
            for key, val in (
                ("step", step),
                ("timeout", timeout),
                ("poll", poll),
                ("snapshot_timeout", snapshot_timeout),
                ("guards_pipeline", pipeline),
                ("capture_bundle_on_failure", should_bundle),
                ("clock", ctx.clock),
                ("sleep", ctx.sleep),
            ):
                if _accepts_kwarg(ctx.driver_wait_for, key):
                    kwargs[key] = val
            deadline = ctx.clock() + timeout
            attempts = 0
            refusal = None
            try:
                while True:
                    attempts += 1
                    try:
                        return ctx.driver_wait_for(predicate, **kwargs)
                    except uidump.SnapshotUnavailable as exc:
                        refusal = exc
                        # Some duck-typed drivers surface a refused read directly.
                        # Keep using their selected surface and original wait budget.
                        remaining = deadline - ctx.clock()
                        if remaining > 0 and poll > 0:
                            ctx.sleep(min(poll, remaining))
                        remaining = deadline - ctx.clock()
                        if remaining <= 0 or "timeout" not in kwargs:
                            raise waits.WaitTimeoutError(
                                f"{step}: last snapshot refusal: {exc}",
                                step=step, timeout=timeout, attempts=attempts,
                            ) from exc
                        kwargs["timeout"] = remaining
                        if "snapshot_timeout" in kwargs:
                            kwargs["snapshot_timeout"] = min(snapshot_timeout, remaining)
                    except TimeoutError as exc:
                        if refusal is None:
                            raise
                        raise waits.WaitTimeoutError(
                            f"{exc}; last snapshot refusal: {refusal}", step=step,
                            timeout=timeout, attempts=attempts, bundle=getattr(exc, "bundle", None),
                        ) from exc
            except TimeoutError as exc:
                if should_bundle and getattr(exc, "bundle", None) is None:
                    bundle = _capture_failure(ctx, step=step, reason=str(exc))
                    if isinstance(exc, waits.WaitTimeoutError):
                        exc.bundle = bundle
                raise

    return waits.wait_for_snapshot(
        ctx.raw_snapshot_fn(),
        predicate,
        step=step,
        timeout=timeout,
        poll=poll,
        snapshot_timeout=snapshot_timeout,
        guards_pipeline=pipeline,
        session=ctx.session,
        vnc=ctx.vnc_or_none(),
        alive=ctx.alive,
        log_fn=ctx.log_fn,
        artifacts_dir=ctx.artifacts_dir,
        capture_bundle_on_failure=should_bundle,
        clock=ctx.clock,
        sleep=ctx.sleep,
    )


def _send_key(ctx: _UiContext, key_name: str) -> None:
    if (
        ctx.driver is not None
        and callable(getattr(ctx.driver, "key", None))
        and (ctx.vnc is None or ctx._driver_has_vnc())
    ):
        ctx.driver.key(key_name)
        return
    vnc = ctx.vnc_or_none()
    if vnc is not None and callable(getattr(vnc, "key", None)):
        vnc.key(key_name)
        return
    if ctx.driver is not None and callable(getattr(ctx.driver, "key", None)):
        ctx.driver.key(key_name)
        return
    raise FinderError(f"cannot send key {key_name!r}: no driver or VNC key transport")


def _send_type_text(ctx: _UiContext, text: str, *, delay: float = 0.06) -> None:
    if (
        ctx.driver is not None
        and callable(getattr(ctx.driver, "type_text", None))
        and (ctx.vnc is None or ctx._driver_has_vnc())
    ):
        ctx.driver.type_text(text, delay=delay)
        return
    vnc = ctx.vnc_or_none()
    if vnc is not None and callable(getattr(vnc, "type_text", None)):
        vnc.type_text(text, delay=delay)
        return
    if ctx.driver is not None and callable(getattr(ctx.driver, "type_text", None)):
        ctx.driver.type_text(text, delay=delay)
        return
    raise FinderError("cannot type text: no driver or VNC type_text transport")


def _send_click(
    ctx: _UiContext,
    x: int,
    y: int,
    *,
    settle: float = 0.2,
    snapshot: uidump.Snapshot | None = None,
) -> None:
    if (
        ctx.driver is not None
        and callable(getattr(ctx.driver, "click", None))
        and (ctx.vnc is None or ctx._driver_has_vnc())
    ):
        if _accepts_kwarg(ctx.driver.click, "snapshot"):
            ctx.driver.click(x, y, settle=settle, snapshot=snapshot)
        else:
            if snapshot is not None:
                vnc = ctx.vnc_or_none()
                if vnc is not None:
                    uidump.sync_guest_geometry(vnc, snapshot)
            ctx.driver.click(x, y, settle=settle)
        return
    vnc = ctx.vnc_or_none()
    if vnc is not None and callable(getattr(vnc, "click", None)):
        if snapshot is not None:
            uidump.sync_guest_geometry(vnc, snapshot)
        vnc.click(x, y, settle=settle)
        return
    if ctx.driver is not None and callable(getattr(ctx.driver, "click", None)):
        if _accepts_kwarg(ctx.driver.click, "snapshot"):
            ctx.driver.click(x, y, settle=settle, snapshot=snapshot)
        else:
            ctx.driver.click(x, y, settle=settle)
        return
    raise FinderError("cannot click: no driver or VNC click transport")


# ---------------------------------------------------------------------------
# Window geometry, zero-sized utility tolerance, and Control Strip avoidance
# ---------------------------------------------------------------------------


def _window_bounds(win: Any) -> uidump.Rect | None:
    bounds = getattr(win, "content_bounds", None)
    if bounds is None:
        bounds = getattr(win, "rect", None)
    return bounds


def is_degenerate_window(win: Any) -> bool:
    """True when ``win`` has missing or zero/negative area content bounds."""
    bounds = _window_bounds(win)
    if bounds is None:
        return True
    return bounds.right <= bounds.left or bounds.bottom <= bounds.top


def is_nondegenerate_window(win: Any) -> bool:
    """True when ``win`` has positive width and height."""
    return not is_degenerate_window(win)


def is_transient_utility_window(win: Any) -> bool:
    """True for Finder's transient zero-sized non-dialog utility windows.

    Note: ``Desktop`` has ``structBounds=(0,0,0,0)`` in real dumps while its
    ``contentBounds`` spans the screen, so degeneracy is evaluated on
    ``content_bounds`` (or ``.rect``), never ``struct_bounds``.
    """
    return not bool(getattr(win, "is_dialog", False)) and is_degenerate_window(win)


def nondegenerate_windows(
    snap: uidump.Snapshot, *, visible_only: bool = True
) -> list[uidump.Window]:
    """Return windows with non-degenerate bounds (ignoring transient 0x0 utilities)."""
    return [
        w
        for w in (getattr(snap, "windows", None) or ())
        if (not visible_only or getattr(w, "visible", False))
        and is_nondegenerate_window(w)
    ]


def effective_front_window(snap: uidump.Snapshot) -> uidump.Window | None:
    """Return the frontmost visible, non-suspect, non-degenerate window.

    Tolerates transient zero-sized non-dialog utility windows sitting at
    ``front_window()`` by looking through them to the frontmost real window in
    ``snap.windows``. Does NOT treat a degenerate window itself as a valid
    front target.
    """
    fw = snap.front_window()
    if (
        fw is not None
        and getattr(fw, "visible", False)
        and not getattr(fw, "suspect", False)
        and is_nondegenerate_window(fw)
    ):
        return fw
    if fw is not None and not is_transient_utility_window(fw) and getattr(fw, "is_dialog", False):
        return fw if getattr(fw, "visible", False) else None

    candidates = [
        w
        for w in (getattr(snap, "windows", None) or ())
        if getattr(w, "visible", False)
        and not getattr(w, "suspect", False)
        and not getattr(w, "collapsed", False)
        and is_nondegenerate_window(w)
    ]
    if not candidates:
        return None
    active = next((w for w in candidates if getattr(w, "active", False)), None)
    return active if active is not None else candidates[0]


def _screen_dimensions(snap: uidump.Snapshot) -> tuple[int, int] | None:
    raw = getattr(snap, "raw", None)
    if isinstance(raw, dict):
        scr = raw.get("screen")
        if isinstance(scr, dict):
            w, h = scr.get("width"), scr.get("height")
            if isinstance(w, int) and isinstance(h, int) and w > 0 and h > 0:
                return w, h
    for w in getattr(snap, "windows", None) or ():
        if getattr(w, "role", None) == "desktop" or getattr(w, "title", "") == "Desktop":
            b = _window_bounds(w)
            if b is not None and b.right > 0 and b.bottom > 0:
                return b.right, b.bottom
    return None


def is_control_strip_window(win: Any, *, screen_height: int | None = None) -> bool:
    """Detect whether ``win`` represents the Mac OS Control Strip bar."""
    if not getattr(win, "visible", False) or getattr(win, "is_dialog", False):
        return False
    if getattr(win, "role", None) == "desktop":
        return False
    title = (getattr(win, "title", "") or "").strip().casefold()
    if title in _CONTROL_STRIP_TITLES or "control strip" in title:
        return True
    if title != "":
        return False
    bounds = getattr(win, "struct_bounds", None)
    if bounds is None or bounds.right <= bounds.left or bounds.bottom <= bounds.top:
        bounds = _window_bounds(win)
    if bounds is None or bounds.right <= bounds.left or bounds.bottom <= bounds.top:
        return False
    height = bounds.bottom - bounds.top
    if height <= 48 and bounds.left <= 8:
        if screen_height is not None:
            return bounds.bottom >= screen_height - 8
        return bounds.top >= 400
    return False


def control_strip_exclusion_rects(
    snap: uidump.Snapshot,
    *,
    band_height: int = DEFAULT_CONTROL_STRIP_HEIGHT,
) -> list[uidump.Rect]:
    """Return guest-pixel exclusion rects covering the Control Strip region.

    Combines any explicit Control Strip window bounds found in ``snap.windows``
    with the screen-bottom exclusion band (when screen dimensions are known).
    """
    dims = _screen_dimensions(snap)
    screen_h = dims[1] if dims is not None else None
    rects: list[uidump.Rect] = []
    for win in getattr(snap, "windows", None) or ():
        if not is_control_strip_window(win, screen_height=screen_h):
            continue
        sb = getattr(win, "struct_bounds", None)
        cb = _window_bounds(win)
        for rect in (sb, cb):
            if rect is not None and rect.right > rect.left and rect.bottom > rect.top:
                rects.append(rect)
                break
    if band_height > 0 and dims is not None:
        screen_w, screen_h = dims
        rects.append(
            uidump.Rect(
                left=0,
                top=max(0, screen_h - band_height),
                right=screen_w,
                bottom=screen_h,
            )
        )
    return rects


def point_in_exclusion_rects(x: int, y: int, rects: Sequence[uidump.Rect]) -> bool:
    """True when ``(x, y)`` lies inside any exclusion rectangle."""
    return any(r.left <= x < r.right and r.top <= y < r.bottom for r in rects)


def safe_click_point(
    snap: uidump.Snapshot,
    win: uidump.Window,
    *,
    band_height: int = DEFAULT_CONTROL_STRIP_HEIGHT,
    extra_exclusions: Sequence[uidump.Rect] = (),
) -> tuple[int, int] | None:
    """Return a safe clickable ``(x, y)`` inside ``win`` avoiding Control Strip.

    Returns ``None`` if ``win`` is not clickable, has degenerate bounds, or is
    wholly covered by the Control Strip exclusion region.
    """
    if not snap.clickable(win) or is_degenerate_window(win):
        return None
    bounds = _window_bounds(win)
    assert bounds is not None
    dims = _screen_dimensions(snap)
    if dims is not None:
        left = max(0, bounds.left)
        top = max(0, bounds.top)
        right = min(dims[0], bounds.right)
        bottom = min(dims[1], bounds.bottom)
    else:
        left, top, right, bottom = bounds.left, bounds.top, bounds.right, bounds.bottom
    if right <= left or bottom <= top:
        return None

    clipped = uidump.Rect(left=left, top=top, right=right, bottom=bottom)
    exclusions = [*control_strip_exclusion_rects(snap, band_height=band_height), *extra_exclusions]
    cx, cy = clipped.center
    if not point_in_exclusion_rects(cx, cy, exclusions):
        return cx, cy

    xs = sorted(
        {
            clipped.left,
            clipped.right,
            *(max(clipped.left, min(clipped.right, r.left)) for r in exclusions),
            *(max(clipped.left, min(clipped.right, r.right)) for r in exclusions),
        }
    )
    ys = sorted(
        {
            clipped.top,
            clipped.bottom,
            *(max(clipped.top, min(clipped.bottom, r.top)) for r in exclusions),
            *(max(clipped.top, min(clipped.bottom, r.bottom)) for r in exclusions),
        }
    )
    best_point: tuple[int, int] | None = None
    best_score: tuple[int, int] | None = None
    for x0, x1 in zip(xs, xs[1:]):
        if x1 <= x0:
            continue
        for y0, y1 in zip(ys, ys[1:]):
            if y1 <= y0:
                continue
            px = (x0 + x1) // 2
            py = (y0 + y1) // 2
            if point_in_exclusion_rects(px, py, exclusions):
                continue
            area = (x1 - x0) * (y1 - y0)
            score = (area, -py)  # prefer largest safe region, tie-break higher on screen
            if best_score is None or score > best_score:
                best_score = score
                best_point = (px, py)
    return best_point


def click_window(
    target: Any,
    snap: uidump.Snapshot,
    win: uidump.Window,
    *,
    vnc: Any = None,
    session: Any = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    dump_dir: Path | str | None = None,
    band_height: int = DEFAULT_CONTROL_STRIP_HEIGHT,
    settle: float = 0.2,
) -> tuple[int, int]:
    """Click ``win`` at a Control-Strip-safe point after syncing guest geometry."""
    ctx = _resolve_context(
        target,
        vnc=vnc,
        session=session,
        snapshot_fn=snapshot_fn,
        dump_dir=dump_dir,
    )
    pt = safe_click_point(snap, win, band_height=band_height)
    if pt is None:
        raise FinderError(
            f"window {win.title!r} has no clickable point outside Control Strip"
        )
    vnc_client = ctx.vnc_or_none()
    if vnc_client is not None:
        uidump.sync_guest_geometry(vnc_client, snap)
    _send_click(ctx, pt[0], pt[1], settle=settle, snapshot=snap)
    return pt


# ---------------------------------------------------------------------------
# Ownership and front-window predicates
# ---------------------------------------------------------------------------


def is_control_strip_owner(snap: uidump.Snapshot) -> bool:
    """True when ``snap.foreground_process`` is a transient Control Strip turn."""
    owner = getattr(snap, "foreground_process", None)
    if owner is None or snap.modal_active or snap.front_window_is_dialog_record is True:
        return False
    return bool(
        owner.named("Control Strip Extension") or owner.named("Control Strip")
    )


def is_finder_owner(snap: uidump.Snapshot) -> bool:
    """True when ``snap`` shows Finder as the non-modal owner.

    When ``foreground_process`` is populated (qualified ``foreground-v1``),
    verifies Finder name and ``FNDR``/``MACS`` type+creator when present.
    When ``foreground_process`` is ``None`` (unqualified Backend A), verifies
    non-modal state and Finder's ``Special`` menu when a menu bar is present.
    """
    if snap.modal_active or snap.front_window_is_dialog_record is True:
        return False
    owner = getattr(snap, "foreground_process", None)
    if owner is not None:
        if not owner.named("Finder"):
            return False
        type_hex = getattr(owner, "type_hex", None)
        sig_hex = getattr(owner, "signature_hex", None)
        if type_hex is not None and type_hex != FINDER_TYPE_HEX:
            return False
        if sig_hex is not None and sig_hex != FINDER_SIG_HEX:
            return False
        return True
    if snap.menu_bar is not None and snap.menu_bar.menus:
        titles = {m.title for m in snap.menu_bar.menus}
        if "Special" not in titles:
            return False
    return True


def is_desktop_front(snap: uidump.Snapshot, *, require_finder: bool = True) -> bool:
    """True when Finder's non-degenerate Desktop backdrop is frontmost."""
    if require_finder and not is_finder_owner(snap):
        return False
    front = effective_front_window(snap)
    if front is None or front.is_dialog or not front.visible or not front.active:
        return False
    if front.collapsed or front.suspect or is_degenerate_window(front):
        return False
    return front.role == "desktop" or front.title == "Desktop"


def front_window_matches(
    snap: uidump.Snapshot,
    *,
    title: str | None = None,
    title_contains: str | None = None,
    require_active: bool = True,
    require_finder: bool = True,
) -> bool:
    """True when the effective non-degenerate front window matches criteria."""
    if snap.modal_active or snap.front_window_is_dialog_record is True:
        return False
    if require_finder and not is_finder_owner(snap):
        return False
    front = effective_front_window(snap)
    if front is None or front.is_dialog or not front.visible:
        return False
    if require_active and not front.active:
        return False
    if front.collapsed or front.suspect or is_degenerate_window(front):
        return False
    if title is not None and front.title != title:
        return False
    if title_contains is not None and title_contains not in front.title:
        return False
    return True



# ---------------------------------------------------------------------------
# Spatial RESTORE & Desktop settlement
# ---------------------------------------------------------------------------


def restore_settle(
    target: Any = None,
    seconds: float = waits.DEFAULT_RESTORE_SETTLE_S,
    *,
    reason: str = "Finder spatial RESTORE settle after READY (READINESS-WAITS.md §5)",
    poll: float = 0.5,
    vnc: Any = None,
    session: Any = None,
    dump_dir: Path | str | None = None,
    artifacts_dir: Path | str | None = None,
    log_fn: Callable[[], str] | None = None,
    alive: Callable[[], bool] | None = None,
    guards_pipeline: guards.GuardPipeline | None = None,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> waits.RestoreSettleReceipt:
    """Explicit bounded RESTORE settle wrapper around ``waits.restore_settle``."""
    if target is not None or session is not None or log_fn is not None or alive is not None:
        ctx = _resolve_context(
            target,
            vnc=vnc,
            session=session,
            dump_dir=dump_dir,
            artifacts_dir=artifacts_dir,
            log_fn=log_fn,
            alive=alive,
            guards_pipeline=guards_pipeline,
            clock=clock,
            sleep=sleep,
        )
        return waits.restore_settle(
            seconds,
            reason=reason,
            poll=poll,
            guards_pipeline=ctx.guards_pipeline,
            session=ctx.session,
            alive=ctx.alive,
            log_fn=ctx.log_fn,
            artifacts_dir=ctx.artifacts_dir,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )
    return waits.restore_settle(
        seconds,
        reason=reason,
        poll=poll,
        guards_pipeline=guards_pipeline,
        artifacts_dir=artifacts_dir,
        clock=clock,
        sleep=sleep,
    )


def close_to_desktop(
    target: Any,
    *,
    vnc: Any = None,
    session: Any = None,
    dump_dir: Path | str | None = None,
    artifacts_dir: Path | str | None = None,
    log_fn: Callable[[], str] | None = None,
    alive: Callable[[], bool] | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    guards_pipeline: guards.GuardPipeline | None = None,
    max_closes: int = 8,
    timeout: float = 60.0,
    step_timeout: float = 10.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    focus_desktop: bool = False,
    band_height: int = DEFAULT_CONTROL_STRIP_HEIGHT,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> uidump.Snapshot:
    """Close open Finder document windows until Desktop is frontmost.

    Uses live ``Snapshot`` waits after each ``Cmd-W`` instead of blind sleeps,
    tolerating transient Control Strip turns and zero-sized utility windows.
    """
    ctx = _resolve_context(
        target,
        vnc=vnc,
        session=session,
        dump_dir=dump_dir,
        artifacts_dir=artifacts_dir,
        log_fn=log_fn,
        alive=alive,
        snapshot_fn=snapshot_fn,
        guards_pipeline=guards_pipeline,
        clock=clock,
        sleep=sleep,
    )
    deadline = ctx.clock() + timeout
    closed_count = 0
    snap: uidump.Snapshot | None = None

    while True:
        remaining = deadline - ctx.clock()
        if remaining <= 0:
            raise FinderError(
                f"Finder did not settle to Desktop within {timeout:.1f}s"
            )

        def _ready_finder(s: uidump.Snapshot) -> bool:
            if is_control_strip_owner(s):
                return False
            if not is_finder_owner(s):
                return False
            return effective_front_window(s) is not None

        if snap is None:
            snap = _wait_for_snapshot(
                ctx,
                _ready_finder,
                step="finder_await_desktop_or_window",
                timeout=min(step_timeout, remaining),
                poll=poll,
                snapshot_timeout=snapshot_timeout,
            )
        if is_desktop_front(snap):
            if focus_desktop:
                front = effective_front_window(snap)
                if front is not None:
                    click_window(
                        ctx.driver or ctx.session,
                        snap,
                        front,
                        vnc=ctx.vnc_or_none(),
                        session=ctx.session,
                        band_height=band_height,
                    )
            return snap

        front = effective_front_window(snap)
        if front is None or getattr(front, "window_class", "") != "document":
            raise FinderError(
                f"cannot close non-document Finder front window {front!r} to reach Desktop"
            )
        if closed_count >= max_closes:
            bundle = _capture_failure(
                ctx,
                step="finder_close_to_desktop",
                reason=f"exceeded max_closes={max_closes} closing Finder windows",
                snapshot=snap,
            )
            raise FinderError(
                f"Finder still not on Desktop after closing {closed_count} window(s)",
                bundle=bundle,
            )

        before_ptr = getattr(front, "_d", {}).get("ptr") if isinstance(getattr(front, "_d", None), dict) else None
        before_title = front.title
        before_nonce = getattr(snap, "nonce", "")
        _send_key(ctx, "super-w")
        closed_count += 1

        rem_after = deadline - ctx.clock()
        if rem_after <= 0:
            raise FinderError(
                f"Finder did not settle to Desktop within {timeout:.1f}s"
            )

        def _closed_or_desktop(after: uidump.Snapshot) -> bool:
            if before_nonce and getattr(after, "nonce", "") == before_nonce:
                return False
            if is_control_strip_owner(after) or not is_finder_owner(after):
                return False
            if is_desktop_front(after):
                return True
            af = effective_front_window(after)
            if af is None:
                return False
            af_ptr = getattr(af, "_d", {}).get("ptr") if isinstance(getattr(af, "_d", None), dict) else None
            if before_ptr and af_ptr:
                return af_ptr != before_ptr
            return af.title != before_title

        snap = _wait_for_snapshot(
            ctx,
            _closed_or_desktop,
            step=f"finder_close_{closed_count}",
            timeout=min(step_timeout, rem_after),
            poll=poll,
            snapshot_timeout=snapshot_timeout,
        )


# ---------------------------------------------------------------------------
# Volume, folder, path, and application open
# ---------------------------------------------------------------------------


def _await_finder_focus(
    ctx: _UiContext,
    *,
    parent_title: str | None,
    step: str,
    timeout: float,
    poll: float,
    snapshot_timeout: float,
) -> uidump.Snapshot:
    def _finder_ready(snap: uidump.Snapshot) -> bool:
        if is_control_strip_owner(snap):
            return False
        if parent_title is not None:
            if parent_title == "Desktop":
                return is_desktop_front(snap)
            return front_window_matches(snap, title=parent_title)
        return is_finder_owner(snap) and effective_front_window(snap) is not None

    return _wait_for_snapshot(
        ctx,
        _finder_ready,
        step=step,
        timeout=timeout,
        poll=poll,
        snapshot_timeout=snapshot_timeout,
    )


def _focus_token(snap: uidump.Snapshot):
    """Identify a Finder input context, never a selected item.

    Plain snapshots have no process identity. Require positive Finder menu
    evidence there, and never downgrade a qualified sample to that fallback.
    """
    front = snap.front_window()
    if (not is_finder_owner(snap) or front is None or front.is_dialog or front.suspect
            or not snap.nonce or type(snap.front_index) is not int or front.index != snap.front_index
            or snap.raw.get("modalActive") is not False or snap.front_window_is_dialog_record is not False
            or front.collapsed or not front.active or not front.visible or is_degenerate_window(front)):
        return None
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not ptr.removeprefix("0x").strip("0"):
        return None
    owner = snap.foreground_process
    if owner is None:
        if not snap.menu_bar or not any(m.title == "Special" for m in snap.menu_bar.menus):
            return None
        identity = ("menu",)
    elif uidump.qualified_finder_owner(snap):
        identity = ("process", owner.psn)
    else:
        return None
    return identity, ptr, front.title, front.window_class


def _default_shadow(ctx, snap):
    # Raw dump directories, caller-injected snapshots and loose VNC clients
    # cannot bind a WindowPtr to the emulator that will receive the input.
    driver = ctx.driver
    if isinstance(driver, session_mod.GuestSession):
        guest = driver
    elif driver is None:
        guest = ctx.session
    else:
        bound = getattr(driver, "finder_observation_session", None)
        guest = bound() if callable(bound) else None
    if (not isinstance(guest, session_mod.GuestSession) or not guest.finder_shadow
            or not guest.foreground_qualified or guest.profile != "newworld-native-product-v0228"
            or snap.raw.get("sysVersion") != "9.2.2" or not uidump.qualified_finder_owner(snap)
            or snap.front_window().title == "Desktop" or snap.front_window().window_class != "document"):
        return None
    owner = driver if driver is not None else guest
    transport = guest.snapshot_transport
    if (not isinstance(transport, session_mod.FilePollSnapshotTransport)
            or not transport.qualified or transport.dump_dir != guest.dump_dir
            or ctx.snapshot_fn != owner.snapshot or ctx.vnc_or_none() is not guest.console
            or not isinstance(guest.console, session_mod.LeaseBoundClient)
            or guest.console.runner is not guest.runner
            or (ctx.session is not None and ctx.session is not guest and ctx.session is not guest.runner)
            or guest.finder_memory_unavailable == guest.lease_identity):
        return None
    return finder_shadow.FinderShadow(guest, vm_terminal=guest.finder_vm_terminal)


def _dispatch(ctx, before, text, *, expected_name, step, deadline, key_delay, select_settle,
              snapshot_timeout, cursor=None, shadow=None):
    """Check for focus loss during type-to-select. Callers verify the effect."""
    def refuse(reason):
        message = f"Finder Open refused for {text!r}: {reason}"
        raise FinderOpenError(message, step=step, attempts=1, timeout=snapshot_timeout,
                              bundle=_capture_failure(ctx, step=step, reason=message))

    token = _focus_token(before)
    if token is None or not text or ctx.clock() >= deadline:
        refuse("invalid input context or expired deadline")
    _send_type_text(ctx, text, delay=key_delay)
    # This is pacing. No cross-view acknowledgement of selection is qualified.
    if select_settle > 0:
        ctx.sleep(min(select_settle, max(0, deadline - ctx.clock())))
    remaining = deadline - ctx.clock()
    if remaining <= 0:
        refuse("selection exhausted the deadline")

    def focus_snapshot(remaining):
        while True:
            after = ctx.snapshot(timeout=min(remaining, snapshot_timeout), enforce_guards=True)
            # Control Strip / Folder Actions can temporarily expose only a blank
            # zero-area utility. Never look through it or retry a conflicting window.
            front = after.front_window()
            if not (front and not front.title and is_transient_utility_window(front)
                    and len(after.windows) == 1 and after.raw.get("modalActive") is False
                    and after.front_window_is_dialog_record is False
                    and (after.foreground_process is None or is_control_strip_owner(after)
                         or after.foreground_process.named("Folder Actions"))):
                return after
            ctx.sleep(min(0.1, max(0, deadline - ctx.clock())))
            remaining = deadline - ctx.clock()
            if remaining <= 0:
                refuse("no foreground window before deadline")

    after = focus_snapshot(remaining)
    if (_focus_token(after) != token or not after.nonce or after.nonce == before.nonce
            or type(after.raw.get("ticks")) is not int or type(before.raw.get("ticks")) is not int
            or after.raw["ticks"] < before.raw["ticks"]):
        refuse(f"stale or changed focus {token!r} -> {_focus_token(after)!r}")
    # Automatic evidence needs another guarded snapshot. Preserve its full
    # timeout within the existing action budget or skip the extra work.
    remaining = deadline - ctx.clock()
    if shadow is None and remaining > snapshot_timeout:
        shadow = _default_shadow(ctx, after)
        remaining -= snapshot_timeout
    if shadow is not None:
        # The diagnostic cannot authorize an Open. Keep the existing action
        # and outcome checks, and re-qualify focus after the extra delay.
        if remaining <= 0:
            refuse("no time for Finder observation")
        # GuestSession can itself satisfy the driver protocol.
        owner = ctx.session if ctx.session is not None else ctx.driver
        record = shadow.sample(owner, after, expected_name, remaining=remaining)
        remaining = deadline - ctx.clock()
        if remaining <= 0:
            refuse("Finder observation exhausted the deadline")
        fresh = focus_snapshot(remaining)
        if (_focus_token(fresh) != token or fresh.nonce in (before.nonce, after.nonce)
                or type(fresh.raw.get("ticks")) is not int or fresh.raw["ticks"] < after.raw["ticks"]):
            refuse("stale or changed focus after Finder observation")
        shadow.report(record)
    # APP transitions during selection cannot witness launch.
    offset = cursor() if cursor else None
    if ctx.clock() >= deadline:
        refuse("focus observation exhausted the deadline")
    _send_key(ctx, "super-o")
    return offset


def dispatch_open(driver, name: str, *, parent_title: str, select_settle: float = 0.7,
                  timeout: float = 10.0, cursor: Callable[[], int] | None = None,
                  key_delay: float = 0.06, clear: bool = True,
                  vnc: Any = None, dump_dir: Path | str | None = None,
                  alive: Callable[[], bool] | None = None,
                  log_fn: Callable[[], str] | None = None,
                  parent_ptr: str | None = None, selection_name: str | None = None, shadow=None) -> int | None:
    """Dispatch only, for probes with their own modal, disk or log witness.

    Return the caller's optional pre-Open log cursor. This does not establish
    launch or selection. Use open_app/open_item for ordinary journeys.
    As in open_item, selection_name may be a shorter physical typing prefix.
    The advisory comparison always uses the intended full name.
    """
    ctx = _resolve_context(driver, vnc=vnc, dump_dir=dump_dir, alive=alive, log_fn=log_fn)
    deadline = ctx.clock() + timeout
    step = "finder_dispatch_" + failure_bundle.sanitize_step_slug(name)
    before = _await_finder_focus(ctx, parent_title=parent_title, step=step,
                                 timeout=timeout, poll=0.25, snapshot_timeout=5.0)
    # A caller checking a subsequent WindowPtr transition must bind that
    # baseline to this dispatch, even if a replacement has the same title.
    token = _focus_token(before)
    if parent_ptr is not None and (token is None or token[1] != parent_ptr):
        raise FinderOpenError(f"Finder parent changed before opening {name!r}: "
                              f"expected {parent_ptr!r}, got {token!r}",
                              step=step, attempts=1, timeout=timeout)
    if clear and token is not None:
        _send_key(ctx, "esc")
    text = selection_name if selection_name is not None else name
    return _dispatch(ctx, before, text, expected_name=name, step=step, deadline=deadline, key_delay=key_delay,
                     select_settle=select_settle, snapshot_timeout=5.0, cursor=cursor, shadow=shadow)


def open_item(
    target: Any,
    name: str,
    *,
    window_title: str | None = None,
    title_contains: str | None = None,
    selection_name: str | None = None,
    parent_title: str | None = None,
    reopen: bool = False,
    select_settle: float = uidump.FINDER_SELECT_SETTLE,
    key_delay: float = 0.06,
    timeout: float = 15.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    reissue: int = 1,
    reissue_after: float = 8.0,
    require_active: bool = True,
    require_finder: bool = True,
    vnc: Any = None,
    session: Any = None,
    dump_dir: Path | str | None = None,
    artifacts_dir: Path | str | None = None,
    log_fn: Callable[[], str] | None = None,
    alive: Callable[[], bool] | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    guards_pipeline: guards.GuardPipeline | None = None,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
    shadow=None,
) -> uidump.Snapshot:
    """Open a volume or folder by type-to-select + ``Cmd-O`` and converge on ``Snapshot``.

    Never uses a blind ``time.sleep`` after ``Cmd-O``. Immediately polls live
    snapshots via ``waits`` until the non-degenerate front window matches
    ``window_title`` / ``title_contains``.
    """
    if window_title is not None and title_contains is not None:
        raise ValueError("pass window_title or title_contains, not both")
    ctx = _resolve_context(
        target,
        vnc=vnc,
        session=session,
        dump_dir=dump_dir,
        artifacts_dir=artifacts_dir,
        log_fn=log_fn,
        alive=alive,
        snapshot_fn=snapshot_fn,
        guards_pipeline=guards_pipeline,
        clock=clock,
        sleep=sleep,
    )
    expected_title = window_title if window_title is not None else (None if title_contains else name)
    selected_text = selection_name if selection_name is not None else (name.split(" (", 1)[0] or name)
    step = f"finder_open_{failure_bundle.sanitize_step_slug(name)}"
    deadline = ctx.clock() + timeout

    before = _await_finder_focus(
        ctx,
        parent_title=parent_title,
        step=f"{step}_precheck",
        timeout=max(0.1, deadline - ctx.clock()),
        poll=poll,
        snapshot_timeout=snapshot_timeout,
    )
    # Reopening an already front target cannot be witnessed by a matching title.
    original = effective_front_window(before)

    def transitioned(snap):
        front = effective_front_window(snap)
        return bool(front and original and front._d.get("ptr") and
                    (front._d["ptr"], front.title) != (original._d.get("ptr"), original.title))

    if not reopen and front_window_matches(
        before,
        title=expected_title,
        title_contains=title_contains,
        require_active=require_active,
        require_finder=require_finder,
    ):
        return before

    attempts = 0
    for issue in range(reissue + 1):
        rem = deadline - ctx.clock()
        if rem <= 0:
            break
        if issue > 0:
            # Only re-issue when a fresh snapshot proves Finder is on parent_title (or for
            # parent_title="Desktop", recovers from a late Finder spatial RESTORE document).
            if parent_title == "Desktop":

                def _desktop_or_restore(snap: uidump.Snapshot) -> bool:
                    if is_control_strip_owner(snap):
                        return False
                    if is_desktop_front(snap):
                        return True
                    if front_window_matches(
                        snap,
                        title=expected_title,
                        title_contains=title_contains,
                        require_active=require_active,
                        require_finder=require_finder,
                    ):
                        return True
                    fw = effective_front_window(snap)
                    return bool(
                        is_finder_owner(snap)
                        and fw is not None
                        and getattr(fw, "window_class", "") == "document"
                    )

                current = _wait_for_snapshot(
                    ctx,
                    _desktop_or_restore,
                    step=f"{step}_reissue_check",
                    timeout=min(snapshot_timeout, rem),
                    poll=poll,
                    snapshot_timeout=snapshot_timeout,
                )
                if not is_desktop_front(current) and not front_window_matches(
                    current,
                    title=expected_title,
                    title_contains=title_contains,
                    require_active=require_active,
                    require_finder=require_finder,
                ):
                    rem_close = deadline - ctx.clock()
                    if rem_close <= 0:
                        break
                    try:
                        current = close_to_desktop(
                            ctx.driver or ctx.session,
                            vnc=ctx.vnc,
                            session=ctx.session,
                            dump_dir=ctx.dump_dir,
                            artifacts_dir=ctx.artifacts_dir,
                            log_fn=ctx.log_fn,
                            alive=ctx.alive,
                            snapshot_fn=ctx.snapshot_fn,
                            guards_pipeline=ctx.guards_pipeline,
                            timeout=rem_close,
                            step_timeout=min(snapshot_timeout, rem_close),
                            poll=poll,
                            snapshot_timeout=snapshot_timeout,
                            clock=ctx.clock,
                            sleep=ctx.sleep,
                        )
                    except (FinderError, waits.WaitTimeoutError, TimeoutError) as exc:
                        bundle = getattr(exc, "bundle", None)
                        if bundle is None:
                            bundle = _capture_failure(
                                ctx,
                                step=step,
                                reason=str(exc),
                                snapshot=current,
                            )
                        raise FinderOpenError(
                            str(exc),
                            step=step,
                            timeout=timeout,
                            attempts=attempts,
                            bundle=bundle,
                        ) from exc
            else:
                current = _await_finder_focus(
                    ctx,
                    parent_title=parent_title,
                    step=f"{step}_reissue_check",
                    timeout=min(snapshot_timeout, rem),
                    poll=poll,
                    snapshot_timeout=snapshot_timeout,
                )
            if transitioned(current) and front_window_matches(
                current,
                title=expected_title,
                title_contains=title_contains,
                require_active=require_active,
                require_finder=require_finder,
            ):
                return current
            _send_key(ctx, "esc")
            if select_settle > 0:
                ctx.sleep(min(0.5, select_settle))

        attempts += 1
        _dispatch(ctx, current if issue else before, selected_text, expected_name=name, step=step,
                  deadline=deadline, key_delay=key_delay, select_settle=select_settle,
                  snapshot_timeout=snapshot_timeout, shadow=shadow)

        rem_wait = deadline - ctx.clock()
        if rem_wait <= 0:
            break
        wait_budget = rem_wait if issue == reissue else min(reissue_after, rem_wait)

        def _opened(snap: uidump.Snapshot) -> bool:
            if is_control_strip_owner(snap):
                return False
            return transitioned(snap) and front_window_matches(
                snap,
                title=expected_title,
                title_contains=title_contains,
                require_active=require_active,
                require_finder=require_finder,
            )

        try:
            return _wait_for_snapshot(
                ctx,
                _opened,
                step=step,
                timeout=wait_budget,
                poll=poll,
                snapshot_timeout=snapshot_timeout,
                capture_bundle_on_failure=(issue == reissue),
            )
        except waits.WaitTimeoutError as exc:
            if issue == reissue:
                raise FinderOpenError(
                    str(exc),
                    step=step,
                    timeout=timeout,
                    attempts=attempts,
                    bundle=exc.bundle,
                ) from exc
        except TimeoutError as exc:
            if issue == reissue:
                bundle = _capture_failure(ctx, step=step, reason=str(exc))
                raise FinderOpenError(
                    f"Finder did not open {name!r} within {timeout:.2f}s",
                    step=step,
                    timeout=timeout,
                    attempts=attempts,
                    bundle=bundle,
                ) from exc

    bundle = _capture_failure(
        ctx,
        step=step,
        reason=f"Finder did not open {name!r} within {timeout:.2f}s",
    )
    raise FinderOpenError(
        f"Finder did not open {name!r} within {timeout:.2f}s",
        step=step,
        timeout=timeout,
        attempts=attempts,
        bundle=bundle,
    )


def open_volume(target: Any, volume: str, **kwargs: Any) -> uidump.Snapshot:
    """Open a desktop volume by name and converge on its front Finder window."""
    kwargs.setdefault("parent_title", "Desktop")
    return open_item(target, volume, **kwargs)


def open_folder(target: Any, folder: str, **kwargs: Any) -> uidump.Snapshot:
    """Open a Finder folder by name and converge on its front Finder window."""
    return open_item(target, folder, **kwargs)


def open_path(
    target: Any,
    components: Sequence[str],
    *,
    settle_restore: float | None = None,
    restore_reason: str = "Finder spatial RESTORE settle before navigating (READINESS-WAITS.md §5)",
    close_to_desktop_first: bool = True,
    focus_desktop: bool = False,
    **kwargs: Any,
) -> uidump.Snapshot:
    """Navigate a sequence of Finder volumes/folders, converging at each step."""
    ctx = _resolve_context(
        target,
        vnc=kwargs.get("vnc"),
        session=kwargs.get("session"),
        dump_dir=kwargs.get("dump_dir"),
        artifacts_dir=kwargs.get("artifacts_dir"),
        log_fn=kwargs.get("log_fn"),
        alive=kwargs.get("alive"),
        snapshot_fn=kwargs.get("snapshot_fn"),
        guards_pipeline=kwargs.get("guards_pipeline"),
        clock=kwargs.get("clock"),
        sleep=kwargs.get("sleep"),
    )
    if settle_restore is not None:
        restore_settle(
            ctx.session or ctx.driver,
            seconds=settle_restore,
            reason=restore_reason,
            vnc=ctx.vnc,
            dump_dir=ctx.dump_dir,
            artifacts_dir=ctx.artifacts_dir,
            log_fn=ctx.log_fn,
            alive=ctx.alive,
            guards_pipeline=ctx.guards_pipeline,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )

    last_snap: uidump.Snapshot | None = None
    if close_to_desktop_first:
        last_snap = close_to_desktop(
            ctx.driver or ctx.session,
            vnc=ctx.vnc,
            session=ctx.session,
            dump_dir=ctx.dump_dir,
            artifacts_dir=ctx.artifacts_dir,
            log_fn=ctx.log_fn,
            alive=ctx.alive,
            snapshot_fn=ctx.snapshot_fn,
            guards_pipeline=ctx.guards_pipeline,
            focus_desktop=focus_desktop,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )

    for idx, component in enumerate(components):
        step_kwargs = dict(kwargs)
        step_kwargs.setdefault(
            "parent_title", "Desktop" if idx == 0 else components[idx - 1]
        )
        last_snap = open_item(
            ctx.driver or ctx.session,
            component,
            **step_kwargs,
        )
    if last_snap is None:
        last_snap = ctx.snapshot(enforce_guards=False)
        if ctx.guards_pipeline is not None:
            ctx.guards_pipeline.enforce(
                guards.GuardContext(
                    step="finder_open_path",
                    snapshot=last_snap,
                    log_text=ctx.log_fn() if ctx.log_fn is not None else None,
                    artifacts_dir=ctx.artifacts_dir,
                    session=ctx.session,
                    vnc=ctx.vnc_or_none(),
                    dump_dir=ctx.dump_dir,
                ),
                capture_bundle=ctx.artifacts_dir is not None,
                bundle_dir=ctx.artifacts_dir,
            )
    return last_snap


def _process_matches(snap: uidump.Snapshot, app_name: str) -> bool:
    owner = getattr(snap, "foreground_process", None)
    if owner is None:
        return False
    if owner.named(app_name):
        return True
    name_hex = getattr(owner, "name_hex", None)
    if isinstance(name_hex, str):
        try:
            decoded = bytes.fromhex(name_hex).decode("mac_roman", errors="replace")
            if app_name.casefold() in decoded.casefold():
                return True
        except ValueError:
            pass
    return False


def open_app(
    target: Any,
    app_name: str,
    *,
    folder_path: Sequence[str] = (),
    window_title: str | None = None,
    title_contains: str | None = None,
    app_process_name: str | None = None,
    selection_name: str | None = None,
    parent_title: str | None = None,
    select_settle: float = uidump.FINDER_SELECT_SETTLE,
    key_delay: float = 0.06,
    timeout: float = 30.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    settle_restore: float | None = None,
    close_to_desktop_first: bool = True,
    focus_desktop: bool = False,
    vnc: Any = None,
    session: Any = None,
    dump_dir: Path | str | None = None,
    artifacts_dir: Path | str | None = None,
    log_fn: Callable[[], str] | None = None,
    alive: Callable[[], bool] | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    guards_pipeline: guards.GuardPipeline | None = None,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
    shadow=None,
) -> uidump.Snapshot:
    """Launch an application from Finder and converge on a live ``Snapshot`` predicate.

    Never sleeps after ``Cmd-O``. Waits via ``waits`` + ``guards`` until either
    the named application window appears (``window_title`` / ``title_contains``)
    or ``foreground_process`` / a non-Finder window confirms launch.
    """
    if window_title is not None and title_contains is not None:
        raise ValueError("pass window_title or title_contains, not both")
    ctx = _resolve_context(
        target,
        vnc=vnc,
        session=session,
        dump_dir=dump_dir,
        artifacts_dir=artifacts_dir,
        log_fn=log_fn,
        alive=alive,
        snapshot_fn=snapshot_fn,
        guards_pipeline=guards_pipeline,
        clock=clock,
        sleep=sleep,
    )
    if folder_path:
        open_path(
            ctx.driver or ctx.session,
            folder_path,
            settle_restore=settle_restore,
            close_to_desktop_first=close_to_desktop_first,
            focus_desktop=focus_desktop,
            vnc=ctx.vnc,
            dump_dir=ctx.dump_dir,
            artifacts_dir=ctx.artifacts_dir,
            log_fn=ctx.log_fn,
            alive=ctx.alive,
            snapshot_fn=ctx.snapshot_fn,
            guards_pipeline=ctx.guards_pipeline,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )
        if parent_title is None:
            parent_title = folder_path[-1]

    step = f"finder_launch_{failure_bundle.sanitize_step_slug(app_name)}"
    deadline = ctx.clock() + timeout
    before = _await_finder_focus(
        ctx,
        parent_title=parent_title,
        step=f"{step}_precheck",
        timeout=max(0.1, deadline - ctx.clock()),
        poll=poll,
        snapshot_timeout=snapshot_timeout,
    )
    # SimpleText's new "untitled" document can share the boot volume title.
    # Require a different WindowPtr even when the titles happen to match.
    before_ptrs = {w._d.get("ptr") for w in nondegenerate_windows(before)}
    selected_text = selection_name if selection_name is not None else (app_name.split(" (", 1)[0] or app_name)
    proc_target = app_process_name or app_name.removesuffix(".app")
    since_line = _dispatch(
        ctx, before, selected_text, expected_name=app_name, step=step, deadline=deadline, key_delay=key_delay,
        select_settle=select_settle, snapshot_timeout=snapshot_timeout,
        cursor=lambda: len(ctx.log_fn().splitlines()) if ctx.log_fn else 0, shadow=shadow,
    )

    rem = deadline - ctx.clock()
    if rem <= 0:
        bundle = _capture_failure(
            ctx,
            step=step,
            reason=f"timeout launching {app_name!r} before launch wait",
        )
        raise FinderOpenError(
            f"timeout launching {app_name!r}",
            step=step,
            timeout=timeout,
            attempts=1,
            bundle=bundle,
        )

    def _launched(snap: uidump.Snapshot) -> bool:
        if is_control_strip_owner(snap):
            return False
        if snap.modal_active or snap.front_window_is_dialog_record is True:
            return False
        if window_title is not None or title_contains is not None:
            if not front_window_matches(
                snap,
                title=window_title,
                title_contains=title_contains,
                require_active=True,
                require_finder=False,
            ):
                return False
            owner = getattr(snap, "foreground_process", None)
            if owner is not None:
                return owner.named(proc_target)
            front = effective_front_window(snap)
            return bool(front._d.get("ptr") and front._d["ptr"] not in before_ptrs)

        owner = getattr(snap, "foreground_process", None)
        if owner is not None:
            return owner.named(proc_target)

        # A menu change alone could be any other launch. Require a fresh
        # target process event when no specific window was requested.
        front = effective_front_window(snap)
        if (not front or not front.active or front.is_dialog or front.role == "desktop"
                or not front._d.get("ptr") or front._d["ptr"] in before_ptrs or ctx.log_fn is None):
            return False
        for line in reversed(ctx.log_fn().splitlines()[since_line:]):
            event = observe.parse_app(line)
            if event is not None and event.app not in ("Control Strip Extension", "Folder Actions"):
                return proc_target.casefold() == event.app.casefold()
        return False

    try:
        return _wait_for_snapshot(
            ctx,
            _launched,
            step=step,
            timeout=rem,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
        )
    except waits.WaitTimeoutError as exc:
        raise FinderOpenError(
            str(exc),
            step=step,
            timeout=timeout,
            attempts=exc.attempts,
            bundle=exc.bundle,
        ) from exc
    except TimeoutError as exc:
        bundle = _capture_failure(ctx, step=step, reason=str(exc))
        raise FinderOpenError(
            f"application {app_name!r} did not launch within {timeout:.2f}s",
            step=step,
            timeout=timeout,
            attempts=1,
            bundle=bundle,
        ) from exc


# ---------------------------------------------------------------------------
# Transition-safe quit convergence
# ---------------------------------------------------------------------------


def _norm(text: str | None) -> str:
    return " ".join((text or "").translate(_QUOTES).casefold().split())


def _clickable_buttons(win: uidump.Window) -> list[uidump.Item]:
    has_actionable = any(getattr(it, "actionable", None) is not None for it in win.items)
    out: list[uidump.Item] = []
    for it in win.items:
        if it.type not in ("button", "control"):
            continue
        if it.hidden is True or not it.enabled or it.dimmed:
            continue
        if it.rect.left >= _OFFSCREEN:
            continue
        if has_actionable:
            if it.actionable is True:
                out.append(it)
        elif it.actionable is not False:
            out.append(it)
    return out


def _dialog_identity(win: uidump.Window) -> tuple[Any, ...]:
    ptr = getattr(win, "_d", {}).get("ptr") if isinstance(getattr(win, "_d", None), dict) else None
    if ptr:
        return ("ptr", ptr)
    labels = tuple((it.type, _norm(it.text)) for it in win.items)
    return ("struct", _norm(win.title), labels)


def _match_quit_modal_button(
    snap: uidump.Snapshot,
    dlg: uidump.Window,
    *,
    save_policy: str,
    modal_rules: Sequence[modal_alert.KnownModal],
) -> uidump.Item | None:
    if modal_rules:
        matched = modal_alert.match_known(snap, modal_rules)
        if matched is not None:
            return matched[2]

    if save_policy == "fail":
        return None

    buttons = _clickable_buttons(dlg)
    if not buttons:
        return None
    by_label = {_norm(b.text): b for b in buttons if _norm(b.text)}
    static_text = _norm(
        " ".join(it.text or "" for it in dlg.items if it.type in ("staticText", "editText"))
    )
    looks_like_save_prompt = (
        any(k in static_text for k in ("save", "changes", "before closing", "before quitting"))
        or ("save" in by_label and "cancel" in by_label)
        or ({"yes", "no", "cancel"}.issubset(by_label))
    )
    if not looks_like_save_prompt:
        return None

    if save_policy == "discard":
        for label in ("don't save", "discard"):
            if label in by_label:
                return by_label[label]
        if "no" in by_label and ("yes" in by_label or "save" in by_label) and "cancel" in by_label:
            return by_label["no"]
    elif save_policy == "save":
        for label in ("save", "yes"):
            if label in by_label:
                return by_label[label]
    elif save_policy == "cancel":
        if "cancel" in by_label:
            return by_label["cancel"]
    return None


def _finder_quit_settled(
    snap: uidump.Snapshot,
    *,
    app_name: str | None,
    avoid_titles: Sequence[str],
    ignore_titles: Sequence[str] = (),
    log_text: str | None,
    since_line: int,
) -> bool:
    """True for one qualifying settled-Finder frame (must hold for >=2 consecutive frames)."""
    if snap.modal_active or snap.front_window_is_dialog_record is True:
        return False
    if snap.front_dialog() is not None:
        return False
    if any(getattr(w, "visible", False) and getattr(w, "is_dialog", False) for w in snap.windows):
        return False
    if is_control_strip_owner(snap):
        return False
    if not is_finder_owner(snap):
        return False

    visible_windows = nondegenerate_windows(snap, visible_only=True)
    if not visible_windows:
        return False

    avoid_folded = [t.casefold() for t in avoid_titles if t]
    ignore_folded = {t.casefold() for t in ignore_titles if t}
    owner = getattr(snap, "foreground_process", None)
    # When foreground_process explicitly authenticates Finder, Finder's open launch folder
    # window (e.g. "Audion 3.0.2" while quitting "Audion 3") is Finder-owned; only fall back
    # to app_name title substring exclusion when owner is unmeasured (unqualified Backend A).
    # Caller-supplied avoid_titles remains unconditional; does not detect hidden background windows.
    if app_name and owner is None:
        base_app = app_name.removesuffix(".app").casefold()
        if any(
            base_app in (w.title or "").casefold()
            for w in visible_windows
            if w.role != "desktop"
            and w.title != "Desktop"
            and (w.title or "").casefold() not in ignore_folded
        ):
            return False
    if avoid_folded and any((w.title or "").casefold() in avoid_folded for w in visible_windows):
        return False

    front = effective_front_window(snap)
    if front is None or front.is_dialog or front.suspect or is_degenerate_window(front):
        return False

    if snap.menu_bar is not None and snap.menu_bar.menus:
        if "Special" not in {m.title for m in snap.menu_bar.menus}:
            return False

    if log_text is not None and app_name:
        base_app = app_name.removesuffix(".app").casefold()
        app_events = [
            ev
            for ln in log_text.splitlines()[max(0, since_line) :]
            if (ev := observe.parse_app(ln)) is not None
        ]
        if app_events and base_app in app_events[-1].app.casefold():
            return False

    return (
        front.role == "desktop"
        or front.title == "Desktop"
        or front.window_class == "document"
    )


def quit_to_finder(
    target: Any,
    *,
    app_name: str | None = None,
    avoid_titles: Sequence[str] = (),
    ignore_titles: Sequence[str] = (),
    quit_action: Callable[..., Any] | None = None,
    save_policy: str = "discard",
    modal_rules: Sequence[modal_alert.KnownModal] = (),
    settle_frames: int = DEFAULT_QUIT_SETTLE_FRAMES,
    timeout: float = 30.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    reissue_after: float | None = DEFAULT_QUIT_REISSUE_AFTER_S,
    max_reissues: int = 1,
    vnc: Any = None,
    session: Any = None,
    dump_dir: Path | str | None = None,
    artifacts_dir: Path | str | None = None,
    log_fn: Callable[[], str] | None = None,
    alive: Callable[[], bool] | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    guards_pipeline: guards.GuardPipeline | None = None,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
    qualified: bool = False,
) -> uidump.Snapshot:
    """Quit the active app and require ``>= 2`` consecutive Finder frames.

    Sends ``Cmd-Q`` (or ``quit_action`` such as a ``File -> Quit`` menu hook),
    answers Save/Don't Save/Discard confirmation modals structurally, runs
    ``guards`` middleware, and rejects single spurious ``Finder`` idle frames
    (``drive._await_front_app`` invariant).

    ``qualified=True`` enforces that snapshots request ``foreground-v1`` (active
    ``uidump.foreground_snapshots()`` or a ``foreground_qualified`` driver) and
    refuses sessions whose ``extra_env`` lacks ``NS_UI_FOREGROUND_SNAPSHOT=1``.
    """
    if settle_frames < 2:
        raise ValueError(
            f"settle_frames must be >= 2 to reject single spurious Finder frames (got {settle_frames})"
        )
    if save_policy not in ("discard", "save", "cancel", "fail"):
        raise ValueError(f"unknown save_policy {save_policy!r}")

    ctx = _resolve_context(
        target,
        vnc=vnc,
        session=session,
        dump_dir=dump_dir,
        artifacts_dir=artifacts_dir,
        log_fn=log_fn,
        alive=alive,
        snapshot_fn=snapshot_fn,
        guards_pipeline=guards_pipeline,
        clock=clock,
        sleep=sleep,
    )
    if qualified:
        fg_var = getattr(uidump, "_foreground_requests", None)
        fg_ctx = bool(fg_var.get()) if fg_var is not None else False
        drv_fg = bool(getattr(ctx.driver, "_foreground_qualified", False))
        transport_fg = bool(
            getattr(getattr(ctx.driver, "_explicit_transport", None), "qualified", False)
        )
        if not (fg_ctx or drv_fg or transport_fg):
            raise ValueError(
                "qualified quit_to_finder requires uidump.foreground_snapshots() "
                "or a foreground_qualified UiDriver"
            )
        session_env = getattr(ctx.session, "extra_env", None) if ctx.session is not None else None
        if isinstance(session_env, Mapping) and session_env.get("NS_UI_FOREGROUND_SNAPSHOT") != "1":
            raise ValueError(
                "qualified quit_to_finder requires NS_UI_FOREGROUND_SNAPSHOT=1 at boot"
            )
    step = "finder_quit_to_finder"
    non_modal_pipeline = guards.non_modal_pipeline(ctx.guards_pipeline, ctx.driver)
    since_line = len(ctx.log_fn().splitlines()) if ctx.log_fn is not None else 0

    def _issue_quit() -> None:
        if quit_action is not None:
            if _accepts_positional_arg(quit_action):
                quit_action(ctx.driver if ctx.driver is not None else ctx.vnc_or_none())
            else:
                quit_action()
        else:
            _send_key(ctx, "super-q")

    _issue_quit()
    reissues_used = 0
    next_reissue_at = (
        (ctx.clock() + reissue_after)
        if (reissue_after is not None and reissue_after > 0 and max_reissues > 0)
        else None
    )
    streak = 0
    last_snap: uidump.Snapshot | None = None
    last_dialog_sig: tuple[Any, ...] | None = None
    last_dialog_action_at = float("-inf")

    def _probe(remaining: float) -> uidump.Snapshot | None:
        nonlocal streak, last_snap, last_dialog_sig, last_dialog_action_at
        nonlocal reissues_used, next_reissue_at, since_line

        req_timeout = min(snapshot_timeout, remaining)
        try:
            snap = ctx.snapshot(timeout=req_timeout, enforce_guards=False)
        except (TimeoutError, uidump.SnapshotUnavailable):
            streak = 0
            if ctx.log_fn is not None:
                guards.GuardPipeline(
                    [g for g in non_modal_pipeline.guards if isinstance(g, guards.DSErrGuard)]
                ).enforce(
                    guards.GuardContext(
                        step=step,
                        log_text=ctx.log_fn(),
                        artifacts_dir=ctx.artifacts_dir,
                        session=ctx.session,
                        vnc=ctx.vnc_or_none(),
                        dump_dir=ctx.dump_dir,
                        since_line=since_line,
                    ),
                    capture_bundle=ctx.artifacts_dir is not None,
                    bundle_dir=ctx.artifacts_dir,
                )
            raise

        last_snap = snap
        log_text = ctx.log_fn() if ctx.log_fn is not None else None
        guard_ctx = guards.GuardContext(
            step=step,
            snapshot=snap,
            log_text=log_text,
            artifacts_dir=ctx.artifacts_dir,
            session=ctx.session,
            vnc=ctx.vnc_or_none(),
            dump_dir=ctx.dump_dir,
            since_line=since_line,
        )
        non_modal_pipeline.enforce(
            guard_ctx,
            capture_bundle=ctx.artifacts_dir is not None,
            bundle_dir=ctx.artifacts_dir,
        )

        dlg = snap.front_dialog()
        if dlg is not None:
            streak = 0
            btn = _match_quit_modal_button(
                snap, dlg, save_policy=save_policy, modal_rules=modal_rules
            )
            if btn is None:
                # Unexpected actionable modal: let ModalAlertGuard capture bundle & raise.
                # A transient 0-button progress modal returns [] and keeps polling until timeout.
                modal_guard = guards.GuardPipeline(
                    [guards.ModalAlertGuard(known_rules=tuple(modal_rules))]
                )
                modal_guard.enforce(
                    guard_ctx,
                    capture_bundle=ctx.artifacts_dir is not None,
                    bundle_dir=ctx.artifacts_dir,
                )
                if save_policy == "fail" and _clickable_buttons(dlg):
                    # Ensure save_policy="fail" fails immediately on actionable prompts even
                    # if modal_rules contained a matching ignore rule.
                    guards.GuardPipeline([guards.ModalAlertGuard()]).enforce(
                        guard_ctx,
                        capture_bundle=ctx.artifacts_dir is not None,
                        bundle_dir=ctx.artifacts_dir,
                    )
                return None

            sig = _dialog_identity(dlg)
            now = ctx.clock()
            if sig != last_dialog_sig or now - last_dialog_action_at >= 1.0:
                vnc_client = ctx.vnc_or_none()
                if vnc_client is not None:
                    uidump.sync_guest_geometry(vnc_client, snap)
                _send_click(ctx, *btn.rect.center, settle=0.2, snapshot=snap)
                last_dialog_sig = sig
                last_dialog_action_at = now
                if log_text is not None:
                    since_line = len(log_text.splitlines())
            return None

        last_dialog_sig = None
        if _finder_quit_settled(
            snap,
            app_name=app_name,
            avoid_titles=avoid_titles,
            ignore_titles=ignore_titles,
            log_text=log_text,
            since_line=since_line,
        ):
            streak += 1
            if streak >= settle_frames:
                return snap
            return None

        streak = 0
        now = ctx.clock()
        if (
            next_reissue_at is not None
            and now >= next_reissue_at
            and reissues_used < max_reissues
        ):
            reissues_used += 1
            _issue_quit()
            next_reissue_at = (
                (now + reissue_after)
                if (reissue_after is not None and reissues_used < max_reissues)
                else None
            )
        return None

    try:
        return waits.wait_until(
            _probe,
            step=step,
            timeout=timeout,
            poll=poll,
            transient_exceptions=(TimeoutError, uidump.SnapshotUnavailable),
            guards_pipeline=None,  # Evaluated with snapshot inside _probe
            session=ctx.session,
            vnc=ctx.vnc_or_none(),
            alive=ctx.alive,
            log_fn=ctx.log_fn,
            artifacts_dir=ctx.artifacts_dir,
            capture_bundle_on_failure=ctx.artifacts_dir is not None,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )
    except waits.WaitTimeoutError as exc:
        bundle = exc.bundle
        if bundle is None:
            bundle = _capture_failure(
                ctx,
                step=step,
                reason=str(exc),
                snapshot=last_snap,
            )
        raise FinderQuitError(
            f"did not converge to settled Finder ({settle_frames} consecutive frames) "
            f"within {timeout:.2f}s: {exc}",
            step=step,
            timeout=timeout,
            attempts=exc.attempts,
            bundle=bundle,
        ) from exc


class Finder:
    """Object-oriented facade over Finder navigation and quit convergence."""

    def __init__(
        self,
        target: Any = None,
        vnc: Any = None,
        *,
        session: Any = None,
        dump_dir: Path | str | None = None,
        artifacts_dir: Path | str | None = None,
        log_fn: Callable[[], str] | None = None,
        alive: Callable[[], bool] | None = None,
        snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
        guards_pipeline: guards.GuardPipeline | None = None,
        clock: Callable[[], float] | None = None,
        sleep: Callable[[float], None] | None = None,
    ) -> None:
        self._ctx = _resolve_context(
            target,
            vnc=vnc,
            session=session,
            dump_dir=dump_dir,
            artifacts_dir=artifacts_dir,
            log_fn=log_fn,
            alive=alive,
            snapshot_fn=snapshot_fn,
            guards_pipeline=guards_pipeline,
            clock=clock,
            sleep=sleep,
        )

    def _base_kwargs(self, overrides: dict[str, Any]) -> dict[str, Any]:
        kw: dict[str, Any] = {
            "vnc": self._ctx.vnc,
            "session": self._ctx.session,
            "dump_dir": self._ctx.dump_dir,
            "artifacts_dir": self._ctx.artifacts_dir,
            "log_fn": self._ctx.log_fn,
            "alive": self._ctx.alive,
            "snapshot_fn": self._ctx.snapshot_fn,
            "guards_pipeline": self._ctx.guards_pipeline,
            "clock": self._ctx.clock,
            "sleep": self._ctx.sleep,
        }
        kw.update(overrides)
        return kw

    def restore_settle(self, seconds: float = waits.DEFAULT_RESTORE_SETTLE_S, **kwargs: Any) -> waits.RestoreSettleReceipt:
        return restore_settle(self._ctx.driver or self._ctx.session, seconds, **self._base_kwargs(kwargs))

    def click_window(self, snap: uidump.Snapshot, win: uidump.Window, **kwargs: Any) -> tuple[int, int]:
        kw: dict[str, Any] = {
            "vnc": self._ctx.vnc,
            "session": self._ctx.session,
            "snapshot_fn": self._ctx.snapshot_fn,
            "dump_dir": self._ctx.dump_dir,
        }
        kw.update(kwargs)
        return click_window(self._ctx.driver or self._ctx.session, snap, win, **kw)

    def close_to_desktop(self, **kwargs: Any) -> uidump.Snapshot:
        return close_to_desktop(self._ctx.driver or self._ctx.session, **self._base_kwargs(kwargs))

    def open_item(self, name: str, **kwargs: Any) -> uidump.Snapshot:
        return open_item(self._ctx.driver or self._ctx.session, name, **self._base_kwargs(kwargs))

    def open_volume(self, volume: str, **kwargs: Any) -> uidump.Snapshot:
        return open_volume(self._ctx.driver or self._ctx.session, volume, **self._base_kwargs(kwargs))

    def open_folder(self, folder: str, **kwargs: Any) -> uidump.Snapshot:
        return open_folder(self._ctx.driver or self._ctx.session, folder, **self._base_kwargs(kwargs))

    def open_path(self, components: Sequence[str], **kwargs: Any) -> uidump.Snapshot:
        return open_path(self._ctx.driver or self._ctx.session, components, **self._base_kwargs(kwargs))

    def open_app(self, app_name: str, **kwargs: Any) -> uidump.Snapshot:
        return open_app(self._ctx.driver or self._ctx.session, app_name, **self._base_kwargs(kwargs))

    def quit_to_finder(self, **kwargs: Any) -> uidump.Snapshot:
        return quit_to_finder(self._ctx.driver or self._ctx.session, **self._base_kwargs(kwargs))
