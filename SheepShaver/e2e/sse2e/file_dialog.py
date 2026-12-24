"""Layer-3 StandardFile and Navigation Services Open/Save dialog helper (#3537).

Provides reusable, structural Mac OS 9 file-dialog primitives over either a
duck-typed ``UiDriver`` (exposing ``.snapshot()``, ``.wait_for(...)``,
``.vnc``, ``.session``, and ``.capture_failure(...)``) or an explicit
``(session, vnc)`` pair, without importing ``sse2e.driver`` directly.

Key invariants:
  - **Structural item discovery:** locates buttons and fields via
    ``uidump.find_item(..., actionable=True)`` (when #1046 actionability
    metadata is present, refusing dimmed/hidden controls) and never matches
    ``"Save"`` against ``"Don't Save"``.
  - **ADB-safe typing pace:** types filenames at ``>= 0.04 s``/char default
    (``0.06 s``) to stay within the 64-edge ADB keyboard ring (#2058).
  - **Sub-modal safety:** handles ``Replace existing`` confirmation dialogs
    by clicking the structurally located ``Replace`` button (classic
    StandardFile defaults destructive Replace prompts to ``Cancel``), and
    supports ``Don't Save`` / ``Discard`` prompts via ``dismiss_save_changes()``.
  - **Absence + target convergence:** confirms dialog dismissal across
    ``>= 2`` consecutive non-empty snapshots (``uidump.WINDOW_ABSENCE_SAMPLES``
    invariant) plus optional target-window convergence via ``sse2e.waits`` and
    ``sse2e.guards``, capturing a ``failure_bundle`` on timeout or guard trip.
"""
from __future__ import annotations

import inspect
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Sequence

from . import failure_bundle, guards, modal_alert, uidump, waits

ADB_SAFE_KEY_DELAY_S = 0.06
DIALOG_ABSENCE_SAMPLES = uidump.WINDOW_ABSENCE_SAMPLES

_QUOTES = str.maketrans({"\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"'})
_OFFSCREEN = 16384


class FileDialogError(RuntimeError):
    """Base error for structural file-dialog failures."""

    def __init__(
        self,
        message: str,
        *,
        bundle: failure_bundle.FailureBundle | None = None,
    ) -> None:
        self.bundle = bundle
        suffix = f" [bundle={bundle.bundle_dir}]" if bundle is not None else ""
        super().__init__(f"{message}{suffix}")


class FileDialogTimeoutError(waits.WaitTimeoutError):
    """Raised when waiting for a file dialog, readback, or dismissal times out."""


class FileExistsConflictError(FileDialogError):
    """Raised when a Replace confirmation appears and ``replace=False``."""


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
            "file_dialog requires a duck-typed UiDriver, snapshot_fn, session.snapshot, or dump_dir"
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
            res = ctx.capture_failure_fn(**kwargs) if kwargs else ctx.capture_failure_fn(step, reason)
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
    raise FileDialogError(f"cannot send key {key_name!r}: no driver or VNC key transport")


def _send_type_text(ctx: _UiContext, text: str, *, delay: float = ADB_SAFE_KEY_DELAY_S) -> None:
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
    raise FileDialogError("cannot type text: no driver or VNC type_text transport")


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
    raise FileDialogError("cannot click: no driver or VNC click transport")


def _click_item(
    ctx: _UiContext,
    snap: uidump.Snapshot,
    dlg: uidump.Window,
    item: uidump.Item,
    *,
    settle: float = 3.0,
) -> tuple[int, int]:
    # WHY (technical): On NewWorld `--mousebus adb`, the Cuda bridge delivers
    # motion via 7-bit relative deltas (-64..+63 per ~11 ms autopoll, ~740 px/s).
    # WHY (plain): Defaulting to 3.0 s (matching Vnc.click_when_converged) keeps
    # the first dialog click from pressing mid-flight on a long traverse (e.g.
    # hitting the StandardFile file list instead of Save/Open); caller overrides stay intact.
    if not snap.clickable(dlg):
        raise FileDialogError(f"dialog {dlg.title!r} is not clickable right now")
    if not item.enabled or item.hidden is True or item.actionable is False or item.dimmed:
        raise FileDialogError(f"dialog item {item.text!r} is not clickable/actionable")
    vnc_client = ctx.vnc_or_none()
    if vnc_client is not None:
        uidump.sync_guest_geometry(vnc_client, snap)
    pt = item.rect.center
    _send_click(ctx, pt[0], pt[1], settle=settle, snapshot=snap)
    return pt


# ---------------------------------------------------------------------------
# Structural dialog & item inspection
# ---------------------------------------------------------------------------


def _norm(text: str | None) -> str:
    return " ".join((text or "").translate(_QUOTES).casefold().split())


def _has_actionability_metadata(dlg: uidump.Window) -> bool:
    return any(getattr(it, "actionable", None) is not None for it in dlg.items)


def _find_raw_button(dlg: uidump.Window, *labels: str) -> uidump.Item | None:
    """Locate a visible on-screen dialog button/control regardless of dimmed/enabled state."""
    wanted = {_norm(lbl) for lbl in labels if lbl}
    if not wanted:
        return None
    for it in dlg.items:
        if it.type not in ("button", "control"):
            continue
        if _norm(it.text) not in wanted:
            continue
        if it.hidden is True or it.rect.left >= _OFFSCREEN:
            continue
        return it
    return None


def find_button(
    dlg: uidump.Window,
    *labels: str,
    require_actionable: bool = True,
) -> uidump.Item | None:
    """Structurally locate a clickable dialog button by exact normalized label.

    Uses ``uidump.find_item(..., actionable=True)`` whenever the dialog carries
    #1046 actionability metadata (refusing dimmed/hidden decoys), and supports
    StandardFile ``control`` items (such as ``New`` in
    ``uidump-speedometer-save-default.json``).
    """
    wanted = {_norm(lbl) for lbl in labels if lbl}
    if not wanted:
        return None
    has_meta = _has_actionability_metadata(dlg)
    use_actionable = require_actionable and has_meta

    for it in dlg.items:
        if it.type not in ("button", "control"):
            continue
        if _norm(it.text) not in wanted:
            continue
        if it.hidden is True or not it.enabled or it.dimmed or it.rect.left >= _OFFSCREEN:
            continue
        if it.actionable is False:
            continue
        if use_actionable:
            try:
                return uidump.find_item(dlg, type=it.type, text=it.text, actionable=True)
            except AssertionError:
                continue
        return uidump.find_item(dlg, type=it.type, text=it.text)
    return None


def find_edit_field(dlg: uidump.Window) -> uidump.Item | None:
    """Locate the enabled, non-hidden ``editText`` filename field in ``dlg``."""
    candidates = [
        it
        for it in dlg.items
        if it.type == "editText"
        and it.enabled
        and it.hidden is not True
        and it.actionable is not False
        and it.rect.left < _OFFSCREEN
    ]
    if not candidates:
        return None
    focused = [
        it
        for it in candidates
        if getattr(it, "live", None) is not None and getattr(it.live, "focused", None) is True
    ]
    return focused[0] if focused else candidates[0]


def _find_list_item(dlg: uidump.Window) -> uidump.Item | None:
    """Locate the StandardFile / Nav Services file-list ``userItem`` if present."""
    candidates = [
        it
        for it in dlg.items
        if it.type == "userItem"
        and it.enabled
        and it.hidden is not True
        and it.rect.right > it.rect.left
        and it.rect.bottom > it.rect.top
        and (it.rect.bottom - it.rect.top) >= 40
    ]
    if not candidates:
        return None
    return max(candidates, key=lambda it: (it.rect.right - it.rect.left) * (it.rect.bottom - it.rect.top))


def _dialog_static_text(dlg: uidump.Window) -> str:
    return _norm(
        " ".join(it.text or "" for it in dlg.items if it.type in ("staticText", "editText"))
    )


def _button_labels(dlg: uidump.Window, *, actionable_only: bool = False) -> set[str]:
    has_meta = _has_actionability_metadata(dlg)
    labels: set[str] = set()
    for it in dlg.items:
        if it.type not in ("button", "control"):
            continue
        if it.hidden is True or it.rect.left >= _OFFSCREEN:
            continue
        if actionable_only:
            if not it.enabled or it.dimmed or it.actionable is False:
                continue
            if has_meta and it.actionable is not True:
                continue
        lbl = _norm(it.text)
        if lbl:
            labels.add(lbl)
    return labels


def is_file_dialog(snap: uidump.Snapshot, *, mode: str = "any") -> uidump.Window | None:
    """Identify the front dialog when it structurally matches ``mode``.

    Supported modes: ``"open"``, ``"save"``, ``"replace"``, ``"save_changes"``,
    ``"choose_new"``, or ``"any"``.
    """
    dlg = snap.front_dialog()
    if dlg is None or not dlg.visible or dlg.suspect or dlg.collapsed:
        return None
    all_labels = _button_labels(dlg, actionable_only=False)
    static_text = _dialog_static_text(dlg)
    title_norm = _norm(dlg.title)
    has_edit = find_edit_field(dlg) is not None

    is_save_changes = (
        ("don't save" in all_labels or "discard" in all_labels or ({"yes", "no", "cancel"}.issubset(all_labels)))
        and (
            any(k in static_text for k in ("save changes", "before closing", "before quitting", "save"))
            or ("save" in all_labels and "cancel" in all_labels)
        )
    )
    is_replace = "replace" in all_labels and "cancel" in all_labels and (
        "replace" in static_text or "already exists" in static_text
    )
    is_choose_new = "new" in all_labels and "choose new" in static_text
    is_save = (
        not is_save_changes
        and not is_replace
        and (
            ("save" in all_labels and "cancel" in all_labels)
            or ("save as:" in static_text and has_edit)
            or (title_norm in ("save", "save as") and has_edit)
        )
    )
    is_open = (
        not is_save_changes
        and not is_replace
        and not is_save
        and (
            (("open" in all_labels or "choose" in all_labels) and "cancel" in all_labels)
            or title_norm in ("open", "choose", "choose a file")
        )
    )

    if mode == "open":
        return dlg if is_open else None
    if mode == "save":
        return dlg if is_save else None
    if mode == "replace":
        return dlg if is_replace else None
    if mode == "save_changes":
        return dlg if is_save_changes else None
    if mode == "choose_new":
        return dlg if is_choose_new else None
    if mode == "any":
        return dlg if (is_open or is_save or is_replace or is_save_changes or is_choose_new) else None
    raise ValueError(f"unknown file dialog mode {mode!r}")


def _dialog_identity(win: uidump.Window) -> tuple[Any, ...]:
    ptr = getattr(win, "_d", {}).get("ptr") if isinstance(getattr(win, "_d", None), dict) else None
    if ptr:
        return ("ptr", ptr)
    return ("title", _norm(win.title), _dialog_static_text(win))


# ---------------------------------------------------------------------------
# Waiters (dialog arrival, readback, and consecutive-sample dismissal)
# ---------------------------------------------------------------------------


def wait_for_dialog(
    target: Any,
    *,
    mode: str = "any",
    timeout: float = 15.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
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
) -> uidump.Snapshot:
    """Wait via ``waits`` + ``guards`` until a dialog matching ``mode`` is frontmost."""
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
    step = f"file_dialog_wait_{mode}"
    non_modal = guards.non_modal_pipeline(ctx.guards_pipeline, ctx.driver)
    since_line = len(ctx.log_fn().splitlines()) if ctx.log_fn is not None else 0

    def _matched(snap: uidump.Snapshot) -> bool:
        if is_file_dialog(snap, mode=mode) is not None:
            return True
        dlg = snap.front_dialog()
        if dlg is not None:
            # Unexpected modal that isn't the dialog we're waiting for: let ModalAlertGuard trip.
            guards.GuardPipeline([guards.ModalAlertGuard()]).enforce(
                guards.GuardContext(
                    step=step,
                    snapshot=snap,
                    log_text=ctx.log_fn() if ctx.log_fn is not None else None,
                    artifacts_dir=ctx.artifacts_dir,
                    session=ctx.session,
                    vnc=ctx.vnc_or_none(),
                    dump_dir=ctx.dump_dir,
                    since_line=since_line,
                ),
                capture_bundle=ctx.artifacts_dir is not None,
                bundle_dir=ctx.artifacts_dir,
            )
        return False

    try:
        return waits.wait_for_snapshot(
            ctx.raw_snapshot_fn(),
            _matched,
            step=step,
            timeout=timeout,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=non_modal,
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
        bundle = exc.bundle or _capture_failure(ctx, step=step, reason=str(exc))
        raise FileDialogTimeoutError(
            f"timed out waiting for {mode} dialog within {timeout:.2f}s",
            step=step,
            timeout=timeout,
            attempts=exc.attempts,
            bundle=bundle,
        ) from exc


def wait_dialog_dismissed(
    target: Any,
    dialog_or_identity: uidump.Window | tuple[Any, ...] | str | None = None,
    *,
    _witness: Any = None,
    samples: int = DIALOG_ABSENCE_SAMPLES,
    successor: Callable[[uidump.Snapshot], bool] | None = None,
    timeout: float = 20.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    allow_submodal: Callable[[uidump.Snapshot, uidump.Window], bool] | None = None,
    expected_identities: Sequence[tuple[Any, ...]] | set[tuple[Any, ...]] | frozenset[tuple[Any, ...]] = (),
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
) -> uidump.Snapshot:
    """Confirm dialog dismissal via ``>= samples`` consecutive non-empty snapshots.

    Mirrors ``uidump.wait_window_absent`` (non-empty window list + consecutive
    samples so a transient mid-redraw dump cannot false-pass) while enforcing
    ``waits`` outer deadline, lease/liveness checks, and ``guards`` middleware.
    """
    if samples < 1:
        raise ValueError(f"samples must be >= 1 (got {samples})")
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
    step = "file_dialog_dismissed"
    non_modal = guards.non_modal_pipeline(ctx.guards_pipeline, ctx.driver, _witness)
    since_line = len(ctx.log_fn().splitlines()) if ctx.log_fn is not None else 0

    if isinstance(dialog_or_identity, uidump.Window):
        target_id: tuple[Any, ...] | None = _dialog_identity(dialog_or_identity)
        target_title: str | None = dialog_or_identity.title or None
    elif isinstance(dialog_or_identity, tuple):
        target_id = dialog_or_identity
        target_title = None
    elif isinstance(dialog_or_identity, str):
        target_id = None
        target_title = dialog_or_identity
    else:
        target_id = None
        target_title = None

    expected_ids: set[tuple[Any, ...]] = set(expected_identities)
    if target_id is not None:
        expected_ids.add(target_id)

    if _witness is not None:
        samples = max(samples, DIALOG_ABSENCE_SAMPLES)
    streak = 0
    last_snap: uidump.Snapshot | None = None

    def _probe(remaining: float) -> uidump.Snapshot | None:
        nonlocal streak, last_snap
        try:
            snap = ctx.snapshot(
                timeout=min(snapshot_timeout, max(0.05, remaining)),
                enforce_guards=False,
            )
        except (TimeoutError, uidump.SnapshotUnavailable):
            streak = 0
            # Check DSErrGuard immediately on transient snapshot failures so a guest
            # system error ($AF0 != 0) that wedged translation fails closed on poll 1
            # instead of spinning to FileDialogTimeoutError.
            if ctx.log_fn is not None:
                guards.GuardPipeline(
                    [g for g in non_modal.guards if isinstance(g, guards.DSErrGuard)]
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
        non_modal.enforce(
            guard_ctx,
            capture_bundle=ctx.artifacts_dir is not None,
            bundle_dir=ctx.artifacts_dir,
        )

        if _witness is not None and not ctx.driver._dialog_sample_owned(_witness, snap):
            raise FileDialogError("foreground owner or run changed during dialog dismissal")
        front_dlg = snap.front_dialog()
        front_matches_expected = False
        if front_dlg is not None:
            front_id = _dialog_identity(front_dlg)
            if expected_ids and front_id in expected_ids:
                front_matches_expected = True
            elif target_title is not None and front_dlg.title == target_title and front_dlg.is_dialog:
                front_matches_expected = True
            elif not expected_ids and target_title is None and front_dlg.is_dialog:
                front_matches_expected = True

        if (
            front_dlg is not None
            and not front_matches_expected
            and allow_submodal is not None
            and allow_submodal(snap, front_dlg)
        ):
            streak = 0
            return snap

        still_listed = False
        for w in snap.windows:
            if not getattr(w, "visible", False):
                continue
            if expected_ids and _dialog_identity(w) in expected_ids:
                still_listed = True
                break
            if target_title is not None and w.title == target_title and w.is_dialog:
                still_listed = True
                break
            if not expected_ids and target_title is None and w.is_dialog:
                still_listed = True
                break

        if front_dlg is not None and not front_matches_expected:
            # A different unexpected modal surfaced (or sits over an expected dialog):
            # fail immediately via ModalAlertGuard.
            guards.GuardPipeline([guards.ModalAlertGuard()]).enforce(
                guard_ctx,
                capture_bundle=ctx.artifacts_dir is not None,
                bundle_dir=ctx.artifacts_dir,
            )

        qualified = (
            not still_listed
            and front_dlg is None
            and bool(snap.windows)
            and (successor is None or bool(successor(snap)))
        )
        if qualified and _witness is not None:
            front = snap.front_window()
            if (snap.front_window_is_dialog_record is not False or snap.modal_active
                    or front is None or not front.visible or front.suspect
                    or any(w.visible and w.is_dialog for w in snap.windows)):
                raise FileDialogError("dialog dismissal lacks an explicit non-dialog successor")
        streak = streak + 1 if qualified else 0
        if streak >= samples:
            if _witness is not None:
                ctx.driver._dialog_closed(_witness, snap)
            return snap
        return None

    try:
        return waits.wait_until(
            _probe,
            step=step,
            timeout=timeout,
            poll=poll,
            transient_exceptions=(TimeoutError, uidump.SnapshotUnavailable),
            guards_pipeline=None,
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
        bundle = exc.bundle or _capture_failure(
            ctx, step=step, reason=str(exc), snapshot=last_snap
        )
        raise FileDialogTimeoutError(
            f"file dialog did not dismiss cleanly within {timeout:.2f}s",
            step=step,
            timeout=timeout,
            attempts=exc.attempts,
            bundle=bundle,
        ) from exc


# ---------------------------------------------------------------------------
# Navigation inside Open / Save dialogs
# ---------------------------------------------------------------------------


def navigate_in_dialog(
    target: Any,
    path: Sequence[str] = (),
    *,
    desktop: bool = False,
    desktop_climb_up: int = 0,
    key_delay: float = ADB_SAFE_KEY_DELAY_S,
    select_settle: float = 0.4,
    timeout: float = 15.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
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
) -> uidump.Snapshot:
    """Navigate to Desktop and/or a sequence of volumes/folders inside an active file dialog."""
    if desktop_climb_up < 0:
        raise ValueError(f"desktop_climb_up must be >= 0 (got {desktop_climb_up})")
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
    non_modal = guards.non_modal_pipeline(ctx.guards_pipeline, ctx.driver)
    snap = ctx.snapshot(
        timeout=min(snapshot_timeout, max(0.1, deadline - ctx.clock())),
        enforce_guards=False,
    )
    non_modal.enforce(
        guards.GuardContext(
            step="file_dialog_navigate",
            snapshot=snap,
            log_text=ctx.log_fn() if ctx.log_fn is not None else None,
            artifacts_dir=ctx.artifacts_dir,
            session=ctx.session,
            vnc=ctx.vnc_or_none(),
            dump_dir=ctx.dump_dir,
        ),
        capture_bundle=ctx.artifacts_dir is not None,
        bundle_dir=ctx.artifacts_dir,
    )
    dlg = is_file_dialog(snap, mode="any")
    if dlg is None:
        raise FileDialogError("navigate_in_dialog requires an active file dialog")

    if desktop:
        desktop_btn = find_button(dlg, "Desktop", require_actionable=True)
        raw_desktop = desktop_btn or _find_raw_button(dlg, "Desktop")
        before_nonce = getattr(snap, "nonce", "")
        sent_desktop_action = False
        if desktop_btn is not None:
            _click_item(ctx, snap, dlg, desktop_btn)
            sent_desktop_action = True
        elif raw_desktop is None:
            # No Desktop button in dialog (e.g. Nav Services): use Cmd-D.
            # When raw_desktop exists but is dimmed/disabled, we are already at Desktop.
            _send_key(ctx, "super-d")
            sent_desktop_action = True
        rem = deadline - ctx.clock()
        if rem > 0 and sent_desktop_action:
            snap = waits.wait_for_snapshot(
                ctx.raw_snapshot_fn(),
                lambda s: is_file_dialog(s, mode="any") is not None
                and (not before_nonce or getattr(s, "nonce", "") != before_nonce),
                step="file_dialog_desktop",
                timeout=rem,
                poll=poll,
                snapshot_timeout=snapshot_timeout,
                guards_pipeline=non_modal,
                session=ctx.session,
                vnc=ctx.vnc_or_none(),
                alive=ctx.alive,
                log_fn=ctx.log_fn,
                artifacts_dir=ctx.artifacts_dir,
                capture_bundle_on_failure=ctx.artifacts_dir is not None,
                clock=ctx.clock,
                sleep=ctx.sleep,
            )
            dlg = is_file_dialog(snap, mode="any") or dlg

    if desktop_climb_up > 0:
        # Classic/Nav Services dialogs remember the last folder across opens; send Cmd-Up
        # to ascend to Desktop/volume level when Desktop alone stays in a subfolder.
        before_nonce = getattr(snap, "nonce", "")
        for _ in range(desktop_climb_up):
            rem = deadline - ctx.clock()
            if rem <= 0:
                bundle = _capture_failure(
                    ctx,
                    step="file_dialog_desktop_climb_up",
                    reason="timed out climbing file dialog toward Desktop",
                    snapshot=snap,
                )
                raise FileDialogTimeoutError(
                    "timed out climbing file dialog toward Desktop",
                    step="file_dialog_desktop_climb_up",
                    timeout=timeout,
                    attempts=1,
                    bundle=bundle,
                )
            _send_key(ctx, "super-up")
            if select_settle > 0:
                ctx.sleep(min(0.25, select_settle))
        rem = deadline - ctx.clock()
        if rem <= 0:
            bundle = _capture_failure(
                ctx,
                step="file_dialog_desktop_climb_up",
                reason="timed out climbing file dialog toward Desktop",
                snapshot=snap,
            )
            raise FileDialogTimeoutError(
                "timed out climbing file dialog toward Desktop",
                step="file_dialog_desktop_climb_up",
                timeout=timeout,
                attempts=1,
                bundle=bundle,
            )
        snap = waits.wait_for_snapshot(
            ctx.raw_snapshot_fn(),
            lambda s: is_file_dialog(s, mode="any") is not None
            and (not before_nonce or getattr(s, "nonce", "") != before_nonce),
            step="file_dialog_desktop_climb_up",
            timeout=rem,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=non_modal,
            session=ctx.session,
            vnc=ctx.vnc_or_none(),
            alive=ctx.alive,
            log_fn=ctx.log_fn,
            artifacts_dir=ctx.artifacts_dir,
            capture_bundle_on_failure=ctx.artifacts_dir is not None,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )
        dlg = is_file_dialog(snap, mode="any") or dlg

    for component in path:
        rem = deadline - ctx.clock()
        if rem <= 0:
            raise FileDialogTimeoutError(
                f"timed out navigating file dialog to {component!r}",
                step="file_dialog_navigate",
                timeout=timeout,
                attempts=1,
            )
        edit = find_edit_field(dlg)
        if edit is not None and getattr(getattr(edit, "live", None), "focused", None) is True:
            list_item = _find_list_item(dlg)
            if list_item is not None and snap.clickable(dlg):
                vnc_client = ctx.vnc_or_none()
                if vnc_client is not None:
                    uidump.sync_guest_geometry(vnc_client, snap)
                _send_click(ctx, *list_item.rect.center, snapshot=snap)
            else:
                _send_key(ctx, "tab")
            if select_settle > 0:
                ctx.sleep(min(0.2, select_settle))

        _send_type_text(ctx, component, delay=key_delay)
        if select_settle > 0:
            ctx.sleep(select_settle)
        open_btn = find_button(dlg, "Open", require_actionable=True)
        before_nonce = getattr(snap, "nonce", "")
        if open_btn is not None:
            _click_item(ctx, snap, dlg, open_btn)
        else:
            _send_key(ctx, "return")

        rem_after = deadline - ctx.clock()
        if rem_after <= 0:
            raise FileDialogTimeoutError(
                f"timed out opening folder {component!r} inside file dialog",
                step="file_dialog_navigate_folder",
                timeout=timeout,
                attempts=1,
            )
        snap = waits.wait_for_snapshot(
            ctx.raw_snapshot_fn(),
            lambda s: is_file_dialog(s, mode="any") is not None
            and (not before_nonce or getattr(s, "nonce", "") != before_nonce),
            step=f"file_dialog_enter_{failure_bundle.sanitize_step_slug(component)}",
            timeout=rem_after,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=non_modal,
            session=ctx.session,
            vnc=ctx.vnc_or_none(),
            alive=ctx.alive,
            log_fn=ctx.log_fn,
            artifacts_dir=ctx.artifacts_dir,
            capture_bundle_on_failure=ctx.artifacts_dir is not None,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )
        dlg = is_file_dialog(snap, mode="any") or dlg

    return snap


# ---------------------------------------------------------------------------
# High-level Open, Save, and Save-Changes workflows
# ---------------------------------------------------------------------------


def _target_window_converged(
    snap: uidump.Snapshot,
    *,
    target_title: str | None,
    target_title_contains: str | None,
    target_predicate: Callable[[uidump.Snapshot], bool] | None,
) -> bool:
    if snap.front_dialog() is not None or snap.modal_active:
        return False
    if target_predicate is not None:
        return bool(target_predicate(snap))
    if target_title is not None or target_title_contains is not None:
        matches = snap.find(
            title=target_title,
            title_contains=target_title_contains,
            visible=True,
        )
        return any(
            w.content_bounds.right > w.content_bounds.left
            and w.content_bounds.bottom > w.content_bounds.top
            and not w.suspect
            for w in matches
        )
    return True


def open_file(
    target: Any,
    filename: str,
    *,
    path: Sequence[str] = (),
    desktop: bool = False,
    desktop_climb_up: int = 0,
    selection_text: str | None = None,
    trigger: Callable[..., Any] | None = None,
    confirm_by: str = "click",
    allow_submodal: Callable[[uidump.Snapshot, uidump.Window], bool] | None = None,
    target_title: str | None = None,
    target_title_contains: str | None = None,
    target_predicate: Callable[[uidump.Snapshot], bool] | None = None,
    key_delay: float = ADB_SAFE_KEY_DELAY_S,
    select_settle: float = 0.5,
    timeout: float = 30.0,
    dismiss_timeout: float = 20.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    samples: int = DIALOG_ABSENCE_SAMPLES,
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
) -> uidump.Snapshot:
    """Open ``filename`` via a StandardFile or Navigation Services Open dialog."""
    if confirm_by not in ("click", "return"):
        raise ValueError(f"unknown confirm_by {confirm_by!r}")
    if desktop_climb_up < 0:
        raise ValueError(f"desktop_climb_up must be >= 0 (got {desktop_climb_up})")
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
    if trigger is not None:
        if _accepts_positional_arg(trigger):
            trigger(ctx.driver if ctx.driver is not None else ctx.vnc_or_none())
        else:
            trigger()

    snap = wait_for_dialog(
        ctx.driver or ctx.session,
        mode="open",
        timeout=max(0.1, deadline - ctx.clock()),
        poll=poll,
        snapshot_timeout=snapshot_timeout,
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

    if desktop or path or desktop_climb_up > 0:
        snap = navigate_in_dialog(
            ctx.driver or ctx.session,
            path,
            desktop=desktop,
            desktop_climb_up=desktop_climb_up,
            key_delay=key_delay,
            select_settle=select_settle,
            timeout=max(0.1, deadline - ctx.clock()),
            poll=poll,
            snapshot_timeout=snapshot_timeout,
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

    dlg = is_file_dialog(snap, mode="open")
    if dlg is None:
        raise FileDialogError("Open dialog disappeared before selecting file")
    dlg_id = _dialog_identity(dlg)

    edit = find_edit_field(dlg)
    if edit is not None:
        if getattr(getattr(edit, "live", None), "focused", None) is not True:
            _click_item(ctx, snap, dlg, edit)
        _send_key(ctx, "super-a")
    _send_type_text(ctx, selection_text if selection_text is not None else filename, delay=key_delay)
    if select_settle > 0:
        ctx.sleep(select_settle)

    # Re-read snapshot if needed to verify Open button is actionable (e.g. enabled after select).
    open_btn = find_button(dlg, "Open", "Choose", require_actionable=True)
    if open_btn is None and confirm_by == "click":
        snap = waits.wait_for_snapshot(
            ctx.raw_snapshot_fn(),
            lambda s: (d := is_file_dialog(s, mode="open")) is not None
            and find_button(d, "Open", "Choose", require_actionable=True) is not None,
            step="file_dialog_open_button_enabled",
            timeout=max(0.1, min(5.0, deadline - ctx.clock())),
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=guards.non_modal_pipeline(ctx.guards_pipeline, ctx.driver),
            session=ctx.session,
            vnc=ctx.vnc_or_none(),
            alive=ctx.alive,
            log_fn=ctx.log_fn,
            artifacts_dir=ctx.artifacts_dir,
            capture_bundle_on_failure=ctx.artifacts_dir is not None,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )
        dlg = is_file_dialog(snap, mode="open") or dlg
        open_btn = find_button(dlg, "Open", "Choose", require_actionable=True)

    witness = getattr(ctx.driver, "_before_file_dialog_action", lambda *_: None)(snap, dlg)
    if confirm_by == "return" or open_btn is None:
        if open_btn is None and confirm_by == "click":
            bundle = _capture_failure(
                ctx,
                step="file_dialog_open_button",
                reason=f"Open/Choose button is missing or not actionable for {filename!r}",
                snapshot=snap,
            )
            raise FileDialogError(
                f"Open/Choose button is not actionable in {dlg.title!r}",
                bundle=bundle,
            )
        _send_key(ctx, "return")
    else:
        _click_item(ctx, snap, dlg, open_btn)

    return wait_dialog_dismissed(
        ctx.driver or ctx.session,
        dlg_id,
        _witness=witness,
        samples=samples,
        allow_submodal=allow_submodal,
        successor=lambda s: _target_window_converged(
            s,
            target_title=target_title,
            target_title_contains=target_title_contains,
            target_predicate=target_predicate,
        ),
        timeout=min(dismiss_timeout, max(0.1, deadline - ctx.clock())),
        poll=poll,
        snapshot_timeout=snapshot_timeout,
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


def save_file(
    target: Any,
    filename: str,
    *,
    path: Sequence[str] = (),
    desktop: bool = False,
    desktop_climb_up: int = 0,
    trigger: Callable[..., Any] | None = None,
    replace: bool = True,
    allow_new_button: bool = False,
    target_title: str | None = None,
    target_title_contains: str | None = None,
    target_predicate: Callable[[uidump.Snapshot], bool] | None = None,
    key_delay: float = ADB_SAFE_KEY_DELAY_S,
    select_settle: float = 0.4,
    timeout: float = 30.0,
    dismiss_timeout: float = 20.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    samples: int = DIALOG_ABSENCE_SAMPLES,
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
) -> uidump.Snapshot:
    """Save ``filename`` via StandardFile or Navigation Services Save dialog.

    Handles filename entry with ADB-safe pacing, ``TERecord`` readback when
    live, structural ``Save`` button activation, two-stage ``New`` chooser (if
    ``allow_new_button=True``), and ``Replace existing`` sub-modals.
    """
    if desktop_climb_up < 0:
        raise ValueError(f"desktop_climb_up must be >= 0 (got {desktop_climb_up})")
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
    non_modal = guards.non_modal_pipeline(ctx.guards_pipeline, ctx.driver)
    if trigger is not None:
        if _accepts_positional_arg(trigger):
            trigger(ctx.driver if ctx.driver is not None else ctx.vnc_or_none())
        else:
            trigger()

    snap = wait_for_dialog(
        ctx.driver or ctx.session,
        mode="save",
        timeout=max(0.1, deadline - ctx.clock()),
        poll=poll,
        snapshot_timeout=snapshot_timeout,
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

    if desktop or path or desktop_climb_up > 0:
        snap = navigate_in_dialog(
            ctx.driver or ctx.session,
            path,
            desktop=desktop,
            desktop_climb_up=desktop_climb_up,
            key_delay=key_delay,
            select_settle=select_settle,
            timeout=max(0.1, deadline - ctx.clock()),
            poll=poll,
            snapshot_timeout=snapshot_timeout,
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

    dlg = is_file_dialog(snap, mode="save")
    if dlg is None:
        raise FileDialogError("Save dialog disappeared before entering filename")

    edit = find_edit_field(dlg)
    if edit is not None:
        live = getattr(edit, "live", None)
        is_terecord = live is not None and getattr(live, "source", None) == "TERecord"
        if not (is_terecord and getattr(live, "focused", None) is True):
            _click_item(ctx, snap, dlg, edit)
        if edit.text:
            _send_key(ctx, "super-a")
        _send_type_text(ctx, filename, delay=key_delay)
        if is_terecord:
            before_nonce = getattr(snap, "nonce", "")
            snap = waits.wait_for_snapshot(
                ctx.raw_snapshot_fn(),
                lambda s: (
                    (d := is_file_dialog(s, mode="save")) is not None
                    and (not before_nonce or getattr(s, "nonce", "") != before_nonce)
                    and (ef := find_edit_field(d)) is not None
                    and ef.text.strip() == filename.strip()
                ),
                step="file_dialog_filename_readback",
                timeout=max(0.1, min(10.0, deadline - ctx.clock())),
                poll=poll,
                snapshot_timeout=snapshot_timeout,
                guards_pipeline=non_modal,
                session=ctx.session,
                vnc=ctx.vnc_or_none(),
                alive=ctx.alive,
                log_fn=ctx.log_fn,
                artifacts_dir=ctx.artifacts_dir,
                capture_bundle_on_failure=ctx.artifacts_dir is not None,
                clock=ctx.clock,
                sleep=ctx.sleep,
            )
            dlg = is_file_dialog(snap, mode="save") or dlg
    else:
        _send_type_text(ctx, filename, delay=key_delay)

    orig_dlg_id = _dialog_identity(dlg)
    save_btn = find_button(dlg, "Save", require_actionable=True)
    if save_btn is None:
        bundle = _capture_failure(
            ctx,
            step="file_dialog_save_button",
            reason=f"Save button is missing or not actionable for {filename!r}",
            snapshot=snap,
        )
        raise FileDialogError(
            f"Save button is not actionable in {dlg.title!r}",
            bundle=bundle,
        )
    witness = getattr(ctx.driver, "_before_file_dialog_action", lambda *_: None)(snap, dlg)
    _click_item(ctx, snap, dlg, save_btn)

    # Loop until the Save dialog (and any Replace / Choose-New sub-modals) dismisses cleanly.
    # Retain orig_dlg_id alongside handled_submodals so Replace/New closing one frame before
    # the underlying Save dialog does not trip ModalAlertGuard, and already-clicked sub-modals
    # do not short-circuit wait_dialog_dismissed.
    handled_submodals: set[tuple[Any, ...]] = set()
    while True:
        rem = deadline - ctx.clock()
        if rem <= 0:
            bundle = _capture_failure(
                ctx,
                step="file_dialog_save_dismiss",
                reason=f"timed out waiting for Save dialog dismissal for {filename!r}",
                snapshot=snap,
            )
            raise FileDialogTimeoutError(
                f"Save dialog for {filename!r} did not dismiss within {timeout:.2f}s",
                step="file_dialog_save_dismiss",
                timeout=timeout,
                attempts=1,
                bundle=bundle,
            )

        res_snap = wait_dialog_dismissed(
            ctx.driver or ctx.session,
            orig_dlg_id,
            _witness=witness,
            expected_identities=handled_submodals,
            samples=samples,
            successor=lambda s: _target_window_converged(
                s,
                target_title=target_title,
                target_title_contains=target_title_contains,
                target_predicate=target_predicate,
            ),
            allow_submodal=lambda s, fd: (
                _dialog_identity(fd) not in handled_submodals
                and (
                    is_file_dialog(s, mode="replace") is not None
                    or (allow_new_button and is_file_dialog(s, mode="choose_new") is not None)
                )
            ),
            timeout=min(dismiss_timeout, rem),
            poll=poll,
            snapshot_timeout=snapshot_timeout,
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
        sub = res_snap.front_dialog()
        if sub is None:
            return res_snap

        if is_file_dialog(res_snap, mode="replace") is not None:
            sub_id = _dialog_identity(sub)
            if not replace:
                cancel_btn = find_button(sub, "Cancel", require_actionable=True)
                if cancel_btn is not None:
                    _click_item(ctx, res_snap, sub, cancel_btn)
                bundle = _capture_failure(
                    ctx,
                    step="file_dialog_replace_refused",
                    reason=f"Replace prompt appeared for {filename!r} with replace=False",
                    snapshot=res_snap,
                )
                raise FileExistsConflictError(
                    f"file {filename!r} already exists and replace=False",
                    bundle=bundle,
                )
            replace_btn = find_button(sub, "Replace", require_actionable=True)
            if replace_btn is None:
                bundle = _capture_failure(
                    ctx,
                    step="file_dialog_replace_button",
                    reason=f"Replace button is not actionable for {filename!r}",
                    snapshot=res_snap,
                )
                raise FileDialogError(
                    f"Replace button is not actionable for {filename!r}",
                    bundle=bundle,
                )
            if sub_id not in handled_submodals:
                # Classic StandardFile defaults Replace prompts to Cancel; always click Replace.
                _click_item(ctx, res_snap, sub, replace_btn)
                handled_submodals.add(sub_id)
            else:
                ctx.sleep(min(poll, max(0.05, deadline - ctx.clock())))
            continue

        if allow_new_button and is_file_dialog(res_snap, mode="choose_new") is not None:
            sub_id = _dialog_identity(sub)
            new_btn = find_button(sub, "New", require_actionable=True)
            if new_btn is None:
                raise FileDialogError("New button is not actionable in Save chooser")
            if sub_id not in handled_submodals:
                _click_item(ctx, res_snap, sub, new_btn)
                handled_submodals.add(sub_id)
            else:
                ctx.sleep(min(poll, max(0.05, deadline - ctx.clock())))
            continue

        return res_snap


def dismiss_save_changes(
    target: Any,
    *,
    action: str = "discard",
    filename: str | None = None,
    replace: bool = True,
    allow_new_button: bool = False,
    modal_rules: Sequence[modal_alert.KnownModal] = (),
    timeout: float = 15.0,
    dismiss_timeout: float = 15.0,
    poll: float = 0.25,
    snapshot_timeout: float = 5.0,
    samples: int = DIALOG_ABSENCE_SAMPLES,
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
) -> uidump.Snapshot:
    """Dismiss a Save-Changes confirmation modal structurally (``discard`` / ``save`` / ``cancel``)."""
    if action not in ("discard", "save", "cancel"):
        raise ValueError(f"unknown save-changes action {action!r}")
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
    snap = wait_for_dialog(
        ctx.driver or ctx.session,
        mode="save_changes",
        timeout=max(0.1, deadline - ctx.clock()),
        poll=poll,
        snapshot_timeout=snapshot_timeout,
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
    dlg = is_file_dialog(snap, mode="save_changes")
    if dlg is None:
        raise FileDialogError("Save-Changes dialog disappeared before action")
    dlg_id = _dialog_identity(dlg)

    btn: uidump.Item | None = None
    if modal_rules:
        matched = modal_alert.match_known(snap, modal_rules)
        if matched is not None:
            btn = matched[2]

    if btn is None:
        if action == "discard":
            btn = find_button(dlg, "Don't Save", "Discard", require_actionable=True)
            if btn is None:
                labels = _button_labels(dlg, actionable_only=False)
                if "yes" in labels or "save" in labels:
                    btn = find_button(dlg, "No", require_actionable=True)
        elif action == "save":
            btn = find_button(dlg, "Save", "Yes", require_actionable=True)
        else:
            btn = find_button(dlg, "Cancel", require_actionable=True)

    if btn is None:
        bundle = _capture_failure(
            ctx,
            step=f"save_changes_{action}",
            reason=f"could not locate actionable {action!r} button in Save-Changes dialog",
            snapshot=snap,
        )
        raise FileDialogError(
            f"no actionable {action!r} button in Save-Changes dialog {dlg.title!r}",
            bundle=bundle,
        )

    witness = getattr(ctx.driver, "_before_file_dialog_action", lambda *_: None)(snap, dlg)
    _click_item(ctx, snap, dlg, btn)
    res_snap = wait_dialog_dismissed(
        ctx.driver or ctx.session,
        dlg_id,
        _witness=witness,
        samples=samples,
        allow_submodal=(
            (lambda s, _fd: is_file_dialog(s, mode="save") is not None)
            if (action == "save" and filename is not None)
            else None
        ),
        timeout=min(dismiss_timeout, max(0.1, deadline - ctx.clock())),
        poll=poll,
        snapshot_timeout=snapshot_timeout,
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
    if action == "save" and filename is not None and is_file_dialog(res_snap, mode="save") is not None:
        return save_file(
            ctx.driver or ctx.session,
            filename,
            replace=replace,
            allow_new_button=allow_new_button,
            timeout=max(0.1, deadline - ctx.clock()),
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            samples=samples,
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
    return res_snap


class FileDialog:
    """Object-oriented facade over StandardFile and Navigation Services dialogs."""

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

    def wait_for_dialog(self, **kwargs: Any) -> uidump.Snapshot:
        return wait_for_dialog(self._ctx.driver or self._ctx.session, **self._base_kwargs(kwargs))

    def wait_dialog_dismissed(self, dialog_or_identity: Any = None, **kwargs: Any) -> uidump.Snapshot:
        return wait_dialog_dismissed(
            self._ctx.driver or self._ctx.session,
            dialog_or_identity,
            **self._base_kwargs(kwargs),
        )

    def navigate(self, path: Sequence[str] = (), **kwargs: Any) -> uidump.Snapshot:
        return navigate_in_dialog(
            self._ctx.driver or self._ctx.session,
            path,
            **self._base_kwargs(kwargs),
        )

    def open_file(self, filename: str, **kwargs: Any) -> uidump.Snapshot:
        return open_file(
            self._ctx.driver or self._ctx.session,
            filename,
            **self._base_kwargs(kwargs),
        )

    def save_file(self, filename: str, **kwargs: Any) -> uidump.Snapshot:
        return save_file(
            self._ctx.driver or self._ctx.session,
            filename,
            **self._base_kwargs(kwargs),
        )

    def dismiss_save_changes(self, **kwargs: Any) -> uidump.Snapshot:
        return dismiss_save_changes(
            self._ctx.driver or self._ctx.session,
            **self._base_kwargs(kwargs),
        )
