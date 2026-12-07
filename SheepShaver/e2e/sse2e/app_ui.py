"""Layer-3 application UI helpers (startup dismissal, progress completion, item lookup).

Strictly obeys ``ARCHITECTURE.md`` §1:
  - Imports only Layer 1–2 modules (``failure_bundle``, ``guards``, ``modal_alert``,
    ``uidump``, ``waits``) plus Python stdlib.
  - Never imports ``driver``, ``menus``, ``finder``, ``file_dialog``, ``journey``,
    ``app_runner``, or any ``run_*.py`` script.
"""
from __future__ import annotations

from contextlib import suppress
import time
from typing import Any, Callable, Sequence

from . import failure_bundle, guards, modal_alert, uidump, waits


def find_item_opt(win: uidump.Window | None, **criteria: Any) -> uidump.Item | None:
    """Return the matching item in ``win``, or ``None`` if absent or ambiguous."""
    if win is None:
        return None
    with suppress(LookupError, AssertionError):
        return uidump.find_item(win, **criteria)
    return None


def _unpack_target(
    ctx_or_driver: Any,
    *,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> tuple[Any, Any, Any, Any, Any, Callable[[], str], Callable[[], float], Callable[[float], None]]:
    driver = getattr(ctx_or_driver, "driver", None) or ctx_or_driver
    session = getattr(ctx_or_driver, "session", None)
    if session is None:
        session = getattr(driver, "session", None)

    vnc = None
    vnc_or_none = getattr(driver, "_vnc_or_none", None)
    if callable(vnc_or_none):
        vnc = vnc_or_none()
    elif hasattr(driver, "vnc"):
        with suppress(Exception):
            vnc = driver.vnc

    dump_dir = getattr(ctx_or_driver, "dump_dir", None)
    if dump_dir is None:
        dump_dir = getattr(driver, "_dump_dir", None)
    if dump_dir is None and session is not None:
        dump_dir = getattr(session, "dump_dir", None)

    artifacts_dir = getattr(ctx_or_driver, "artifacts_dir", None)
    if artifacts_dir is None:
        artifacts_dir = getattr(driver, "artifacts_dir", None)
    if artifacts_dir is None and session is not None:
        artifacts_dir = getattr(session, "artifacts_dir", None)

    ctx_log = getattr(ctx_or_driver, "log_text", None)
    drv_log_fn = getattr(driver, "_log_fn", None)
    drv_read_log = getattr(driver, "_read_log", None)
    if callable(ctx_log):
        log_fn = ctx_log
    elif callable(drv_log_fn):
        log_fn = drv_log_fn
    elif callable(drv_read_log):
        log_fn = lambda: (drv_read_log() or "")
    else:
        log_fn = lambda: ""

    use_clock = (
        clock
        or getattr(ctx_or_driver, "clock", None)
        or getattr(driver, "_clock", None)
        or time.monotonic
    )
    use_sleep = (
        sleep
        or getattr(ctx_or_driver, "sleep", None)
        or getattr(driver, "_sleep", None)
        or time.sleep
    )
    return driver, session, vnc, dump_dir, artifacts_dir, log_fn, use_clock, use_sleep


def _default_non_modal_guards() -> guards.GuardPipeline:
    return guards.GuardPipeline(
        [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
    )


def _try_window_dismiss(
    driver: Any,
    snap: uidump.Snapshot,
    front: uidump.Window,
    window_dismissers: Sequence[Any],
) -> str | None:
    for dismisser in window_dismissers:
        if callable(dismisser):
            res = dismisser(driver, snap, front)
            if res:
                return res if isinstance(res, str) else f"document:{front.title}"
        elif isinstance(dismisser, tuple) and len(dismisser) == 2:
            title, button_text = dismisser
            if front.title == title:
                driver.click_item(
                    front, snap=snap, settle=0.5, type="button", text=button_text
                )
                return f"document:{title}->{button_text}"
        else:
            raise TypeError(f"unsupported window dismisser entry: {dismisser!r}")
    return None


def dismiss_startup_dialogs(
    ctx_or_driver: Any,
    *,
    modal_rules: Sequence[modal_alert.KnownModal] = (),
    window_dismissers: Sequence[Any] = (),
    ready_predicate: Callable[[uidump.Snapshot], Any] | None = None,
    timeout: float = 20.0,
    quiet_seconds: float = 2.5,
    poll: float = 0.25,
    step: str = "dismiss_startup_dialogs",
    guards_pipeline: guards.GuardPipeline | None = None,
    initial_dismissed: Sequence[str] = (),
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> list[str]:
    """Dismiss expected startup modals/document prompts and settle until ``ready_predicate``.

    Fails closed via ``ModalAlertGuard`` on any unknown blocking modal and enforces
    non-modal guards (``DSErrGuard``, ``DiskRepairGuard``, ``SoftwareUpdateGuard``)
    on every readable snapshot.
    """
    driver, session, vnc, dump_dir, artifacts_dir, log_fn, use_clock, use_sleep = _unpack_target(
        ctx_or_driver, clock=clock, sleep=sleep
    )
    non_modal = guards_pipeline if guards_pipeline is not None else _default_non_modal_guards()
    dismissed = list(initial_dismissed)

    deadline = use_clock() + timeout
    quiet_deadline = use_clock() + quiet_seconds
    attempts = 0
    last_snap: uidump.Snapshot | None = None

    while use_clock() < deadline:
        attempts += 1
        req_timeout = min(8.0, max(0.1, deadline - use_clock()))
        try:
            snap = driver.snapshot(timeout=req_timeout, enforce_guards=False)
        except (TimeoutError, uidump.SnapshotUnavailable):
            rem = deadline - use_clock()
            if rem <= 0:
                break
            if poll > 0:
                use_sleep(min(poll, rem))
            continue

        last_snap = snap
        non_modal.enforce(
            guards.GuardContext(
                step=step,
                snapshot=snap,
                log_text=log_fn(),
                artifacts_dir=artifacts_dir,
                session=session,
                vnc=vnc,
                dump_dir=dump_dir,
            ),
            capture_bundle=artifacts_dir is not None,
            bundle_dir=artifacts_dir,
        )

        dlg = snap.front_dialog()
        front = snap.front_window()
        handled = False

        if dlg is not None:
            matched = modal_alert.match_known(snap, modal_rules) if modal_rules else None
            if matched is not None:
                rule, win, _button = matched
                driver.click_item(win, snap=snap, settle=0.5, type="button", text=rule.button)
                dismissed.append(f"modal:{rule.name}->{rule.button}")
                handled = True
            else:
                guards.GuardPipeline([guards.ModalAlertGuard()]).enforce(
                    guards.GuardContext(
                        step=f"{step}_unexpected_modal",
                        snapshot=snap,
                        log_text=log_fn(),
                        artifacts_dir=artifacts_dir,
                        session=session,
                        vnc=vnc,
                        dump_dir=dump_dir,
                    ),
                    capture_bundle=artifacts_dir is not None,
                    bundle_dir=artifacts_dir,
                )
        elif front is not None and window_dismissers:
            label = _try_window_dismiss(driver, snap, front, window_dismissers)
            if label is not None:
                dismissed.append(label)
                handled = True

        if handled:
            quiet_deadline = use_clock() + quiet_seconds
            continue

        ready_ok = True if ready_predicate is None else bool(ready_predicate(snap))
        if ready_ok and use_clock() >= quiet_deadline:
            return dismissed

        rem = deadline - use_clock()
        if rem <= 0:
            break
        if poll > 0:
            use_sleep(min(poll, rem))

    bundle = None
    if artifacts_dir is not None:
        with suppress(Exception):
            bundle = failure_bundle.capture_failure_bundle(
                artifacts_dir,
                step=step,
                reason=f"startup dialogs did not settle within {timeout:.1f}s",
                verdict_class="FAIL",
                session=session,
                vnc=vnc,
                snapshot=last_snap,
                dump_dir=dump_dir,
                log_text=log_fn(),
            )
    raise waits.WaitTimeoutError(
        f"{step} did not settle to ready state within {timeout:.1f}s",
        step=step,
        timeout=timeout,
        attempts=attempts,
        bundle=bundle,
    )


def _dispatch_expected_modal(
    driver: Any,
    snap: uidump.Snapshot,
    fd: uidump.Window,
    expected_modals: Sequence[Any],
) -> bool:
    for entry in expected_modals:
        if isinstance(entry, modal_alert.KnownModal):
            matched = modal_alert.match_known(snap, (entry,))
            if matched is not None:
                rule, win, _btn = matched
                driver.click_item(win, snap=snap, settle=0.4, type="button", text=rule.button)
                return True
        elif callable(entry):
            if entry(driver, snap, fd):
                return True
        elif isinstance(entry, tuple) and len(entry) == 2:
            pred, button_text = entry
            if pred(snap, fd):
                btn = find_item_opt(fd, type="button", text=button_text, actionable=True)
                if btn is not None:
                    driver.click_item(fd, snap=snap, settle=0.4, type="button", text=button_text)
                return True
        else:
            raise TypeError(f"unsupported expected modal entry: {entry!r}")
    return False


def wait_progress_complete(
    ctx_or_driver: Any,
    *,
    progress_title: str | None = None,
    progress_predicate: Callable[[uidump.Snapshot], bool] | None = None,
    done_predicate: Callable[[uidump.Snapshot], bool],
    expected_modals: Sequence[Any] = (),
    settle_samples: int = 2,
    timeout: float = 180.0,
    poll: float = 0.4,
    step: str = "wait_progress_complete",
    guards_pipeline: guards.GuardPipeline | None = None,
) -> uidump.Snapshot:
    """Wait until a progress window disappears and ``done_predicate`` holds for ``settle_samples`` polls."""
    if settle_samples < 1:
        raise ValueError("settle_samples must be >= 1")
    driver, session, vnc, dump_dir, artifacts_dir, log_fn, use_clock, use_sleep = _unpack_target(
        ctx_or_driver
    )
    non_modal = guards_pipeline if guards_pipeline is not None else _default_non_modal_guards()
    done_streak = 0

    def _probe(snap: uidump.Snapshot) -> uidump.Snapshot | None:
        nonlocal done_streak
        fd = snap.front_dialog()
        if fd is not None:
            done_streak = 0
            if expected_modals and _dispatch_expected_modal(driver, snap, fd, expected_modals):
                return None
            guards.GuardPipeline([guards.ModalAlertGuard()]).enforce(
                guards.GuardContext(
                    step=f"{step}_modal",
                    snapshot=snap,
                    log_text=log_fn(),
                    artifacts_dir=artifacts_dir,
                    session=session,
                    vnc=vnc,
                    dump_dir=dump_dir,
                ),
                capture_bundle=artifacts_dir is not None,
                bundle_dir=artifacts_dir,
            )
            return None

        in_progress = False
        if progress_title is not None and any(
            w.visible and w.title == progress_title for w in snap.windows
        ):
            in_progress = True
        if not in_progress and progress_predicate is not None and progress_predicate(snap):
            in_progress = True
        if in_progress:
            done_streak = 0
            return None

        if done_predicate(snap):
            done_streak += 1
            if done_streak >= settle_samples:
                return snap
            return None

        done_streak = 0
        return None

    if hasattr(driver, "wait_for") and callable(driver.wait_for):
        return driver.wait_for(
            _probe,
            step=step,
            timeout=timeout,
            poll=poll,
            guards_pipeline=non_modal,
        )

    return waits.wait_for_snapshot(
        driver.snapshot,
        _probe,
        step=step,
        timeout=timeout,
        poll=poll,
        guards_pipeline=non_modal,
        session=session,
        vnc=vnc,
        alive=getattr(driver, "alive", None),
        log_fn=log_fn,
        artifacts_dir=artifacts_dir,
        clock=use_clock,
        sleep=use_sleep,
    )
