"""Layer-3 high-level ``UiDriver`` facade composing session, console, guards, waits, and OCR.

Strictly obeys the 4-layer dependency contract (``ARCHITECTURE.md`` §1, §5):
  - Imports only Layer 1 (``console_frame``, ``session``, ``uidump``, ``vnc``, ``rpc``),
    Layer 2 (``guards``, ``failure_bundle``, ``waits``), and ``ocr`` fallback.
  - Never imports Layer 4 (``journey``) or any ``run_*.py`` script.
"""
from __future__ import annotations

import json
import tempfile
import time
import uuid
from contextlib import contextmanager
from pathlib import Path
from typing import Any, Callable, Sequence

from PIL import Image

from . import console_frame, failure_bundle, guards, ocr, rpc, session as session_mod, system_alert, uidump, vnc as vnc_mod, waits


class _NonceRpcSnapshotTransport:
    """Snapshot transport using ``RpcClient.ui_snapshot(...)`` with optional options."""

    def __init__(
        self,
        client: Any,
        *,
        method_id: int = rpc.METHOD_UI_SNAPSHOT,
        qualified: bool = False,
        dialog_text: bool = False,
        contract_phase: str | None = None,
    ) -> None:
        self._client = client
        self.method_id = method_id
        self.qualified = bool(qualified)
        self.dialog_text = bool(dialog_text)
        self.contract_phase = contract_phase

    def _resolve_client(self) -> Any:
        return self._client() if callable(self._client) else self._client

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        del timeout
        client = self._resolve_client()
        ui_snap = getattr(client, "ui_snapshot", None)
        if callable(ui_snap):
            nonce = uuid.uuid4().hex[:16]
            fg_var = getattr(uidump, "_foreground_requests", None)
            dt_var = getattr(uidump, "_dialog_text_requests", None)
            fg_ctx = bool(fg_var.get()) if fg_var is not None else False
            dt_ctx = bool(dt_var.get()) if dt_var is not None else False
            want_dt = bool(self.dialog_text or dt_ctx)
            want_fg = bool(self.qualified or fg_ctx or want_dt)
            if want_fg or want_dt or self.contract_phase is not None:
                kwargs: dict[str, Any] = {
                    "ownership": "foreground-v1",
                    "backends": ["A"],
                    "screenshot": False,
                }
                if want_dt:
                    kwargs["dialog_text"] = "static-v1"
                if self.contract_phase is not None:
                    kwargs["contract_phase"] = self.contract_phase
                raw = ui_snap(nonce=nonce, **kwargs)
            else:
                raw = ui_snap(nonce=nonce)
            if not isinstance(raw, dict):
                raise ValueError("RPC ui_snapshot reply must be a JSON object")
            snap = uidump.Snapshot(raw)
            if want_fg:
                snap.foreground_process = uidump.validate_foreground(raw, nonce)
            return snap
        payload = client.invoke_get_string(self.method_id)
        if not payload or not str(payload).strip():
            raise rpc.RpcError(f"RPC method {self.method_id} returned empty UI snapshot")
        raw = json.loads(payload)
        if not isinstance(raw, dict):
            raise ValueError("RPC UI snapshot payload must be a JSON object")
        return uidump.Snapshot(raw)


def _map_guest_box_to_canvas(
    box: tuple[int, int, int, int],
    guest_size: tuple[int, int] | None,
    canvas_size: tuple[int, int],
) -> tuple[int, int, int, int]:
    return console_frame.map_region_to_canvas(box, guest_size, canvas_size)


class UiDriver:
    """Facade over guest session, snapshot transport, console input/capture, guards, waits, and OCR."""

    def __init__(
        self,
        session: Any = None,
        *,
        vnc: Any = None,
        console: Any = None,
        console_transport: str | None = None,
        snapshot_transport: Any = None,
        dump_dir: Path | str | None = None,
        rpc_client: Any = None,
        artifacts_dir: Path | str | None = None,
        guard_pipeline: guards.GuardPipeline | None = None,
        log_fn: Callable[[], str] | None = None,
        alive: Callable[[], bool] | None = None,
        clock: Callable[[], float] | None = None,
        sleep: Callable[[float], None] | None = None,
        auto_sync_geometry: bool = True,
        capture_bundle_on_failure: bool = True,
        close_session: bool = False,
        foreground_qualified: bool | None = None,
    ) -> None:
        if vnc is not None and console is not None:
            raise ValueError("pass at most one of vnc and console")
        self.session = session
        self._vnc = console if vnc is None else vnc
        self._console_owned_by_session = False
        self._console_transport = (
            session_mod.resolve_console_transport(console_transport)
            if console_transport is not None
            else None
        )
        self._foreground_qualified = (
            bool(foreground_qualified)
            if foreground_qualified is not None
            else bool(getattr(session, "foreground_qualified", False))
        )
        self._explicit_transport = snapshot_transport
        self._dump_dir = Path(dump_dir) if dump_dir is not None else (
            Path(session.dump_dir)
            if session is not None and getattr(session, "dump_dir", None) is not None
            else None
        )
        self._rpc_client = rpc_client
        if self._explicit_transport is None:
            if rpc_client is not None:
                self._explicit_transport = _NonceRpcSnapshotTransport(
                    rpc_client,
                    qualified=self._foreground_qualified,
                )
            elif self._dump_dir is not None and (
                session is None
                or (
                    foreground_qualified is not None
                    and isinstance(
                        getattr(session, "snapshot_transport", None),
                        session_mod.FilePollSnapshotTransport,
                    )
                )
            ):
                # Honor foreground_qualified overrides against GuestSession's default
                # FilePollSnapshotTransport without bypassing custom/mock sessions.
                self._explicit_transport = session_mod.FilePollSnapshotTransport(
                    self._dump_dir, qualified=self._foreground_qualified
                )

        resolved_artifacts = artifacts_dir
        if resolved_artifacts is None and session is not None:
            resolved_artifacts = getattr(session, "artifacts_dir", None)
        self.artifacts_dir: Path | None = (
            Path(resolved_artifacts) if resolved_artifacts is not None else None
        )
        self.guard_pipeline: guards.GuardPipeline = (
            guard_pipeline if guard_pipeline is not None else guards.default_pipeline()
        )
        self._explicit_log_fn = log_fn
        self._explicit_alive = alive
        self._clock = time.monotonic if clock is None else clock
        self._sleep = time.sleep if sleep is None else sleep
        self.auto_sync_geometry = auto_sync_geometry
        self.capture_bundle_on_failure = capture_bundle_on_failure
        self._close_session = close_session
        self._last_snapshot: uidump.Snapshot | None = None

        self._opening_boundary = None
        self._opening_window = None
        self._snapshot_run = None
        self._alert_prefix = ""
        self._alert_lease = None
        self._pending_dialog = None

    @property
    def alert_log_cursor(self) -> int:
        return len(self._alert_prefix.splitlines())

    def _active_alert_cursor(self, text):
        if self._alert_prefix:
            self.verify_lease()
            if ((getattr(self.session, "lease_identity", None) != self._alert_lease
                     or getattr(self.session, "epoch", None) != 0)
                    or not (text or "").startswith(self._alert_prefix)):
                self._alert_prefix = ""
                self._alert_lease = None
        return self.alert_log_cursor

    def _expected_dialog_offset(self, ctx, receipt):
        text = ctx.log_text or ""
        offset = self._active_alert_cursor(text)
        witness = receipt if receipt is self._pending_dialog else None
        if witness is None and ctx.snapshot is not None:
            dlg = ctx.snapshot.front_window()
            if dlg is not None:
                witness = self._dialog_witness(ctx.snapshot, dlg)
        if witness is not None:
            self.verify_lease()
            lease, _, prefix = witness
            if (self.session.lease_identity == lease and self.session.epoch == 0
                    and text.startswith(prefix)
                    and (ctx.snapshot is None or ctx.snapshot.foreground_process == witness[1])):
                return len(prefix.splitlines())
        return offset

    def _before_file_dialog_action(self, snap, dlg):
        self._pending_dialog = None
        scoped = [guard for guard in self.guard_pipeline.guards
                  if isinstance(guard, guards.SystemAlertGuard) and guard.expected_dialogs]
        if not scoped:
            return None
        witness = self._dialog_witness(snap, dlg)
        # Only the pending record may be ignored during the pre-click check.
        # A failed click or wait leaves the persistent cursor untouched.
        ctx = self._guard_context(step="expected_dialog_action", snapshot=snap)
        if witness and (ctx.log_text or "").startswith(witness[2]):
            ctx.extra["alert_log_cursor"] = len(witness[2].splitlines())
        guards.GuardPipeline(scoped).enforce(
            ctx, capture_bundle=self.capture_bundle_on_failure, bundle_dir=self.artifacts_dir
        )
        self._pending_dialog = witness
        return witness

    def _observe_opening_boundary(self, snap):
        # A window pointer can be reused. Bound the APP transition on both
        # clocks: it must follow a same-owner non-dialog sample in guest ticks
        # and follow the log prefix read after that sample.
        front = snap.front_window()
        ticks = snap.raw.get("ticks")
        owner = snap.foreground_process
        qualified = (owner is not None and front is not None and front.visible and not front.suspect
                     and type(ticks) is int and ticks >= 0
                     and self._snapshot_run[0] is not None and self._snapshot_run[1] == 0)
        if qualified and snap.front_window_is_dialog_record is False and not snap.modal_active:
            if not any(w.visible and w.is_dialog for w in snap.windows):
                prefix = self._read_log() or ""
                if system_alert.READY_MARKER in prefix and system_alert.SHUTDOWN_MARKER not in prefix:
                    self._opening_boundary = (self._snapshot_run, owner, ticks, prefix)
                    self._opening_window = None
                    return
        if (qualified and snap.front_window_is_dialog_record is True
                and self._opening_boundary and self._opening_boundary[:2] == (self._snapshot_run, owner)):
            identity = (front._d.get("ptr"), front.title)
            if identity[0] and (identity == self._opening_window
                                or (self._opening_window is None and self._pending_dialog is None)):
                self._opening_window = identity
                return

        # A different front dialog breaks continuity even when the process
        # stays put. Returning to the original pointer cannot revive its APP
        # record; only another qualified non-dialog boundary can start over.
        self._opening_boundary = None
        self._opening_window = None
        self._pending_dialog = None

    def _dialog_sample_owned(self, witness, snap):
        self.verify_lease()
        lease, owner, _ = witness
        return (witness is self._pending_dialog and snap is self.last_snapshot
                and self._snapshot_run == (lease, 0) and self.session.epoch == 0
                and self.session.lease_identity == lease and snap.foreground_process == owner)

    def _dialog_witness(self, snap, dlg):
        if (snap is not self.last_snapshot or dlg is not snap.front_window()
                or snap.foreground_process is None or not dlg.visible or not dlg.is_dialog
                or self._explicit_log_fn is not None):
            return None
        self.verify_lease()
        lease = getattr(self.session, "lease_identity", None)
        if (lease is None or getattr(self.session, "epoch", None) != 0
                or self._snapshot_run != (lease, 0)):
            return None
        text = self._read_log() or ""
        boundary = self._opening_boundary
        if (boundary is None or boundary[:2] != (self._snapshot_run, snap.foreground_process)
                or self._opening_window != (dlg._d.get("ptr"), dlg.title)
                or not text.startswith(boundary[3])):
            return None
        offset = self._active_alert_cursor(text)
        lines = text.splitlines(keepends=True)
        ready = next((i for i, line in enumerate(lines) if system_alert.READY_MARKER in line), None)
        if ready is None or system_alert.SHUTDOWN_MARKER in text:
            return None
        # A sampled CurApName alone cannot authenticate a window. Require its
        # pointer and a separately qualified process, and retire one record only.
        records = [(i, m) for i in range(max(offset, ready + 1), len(lines))
                   if (m := system_alert.APP_RE.search(lines[i]))]
        modal = [(i, m) for i, m in records if m["modal"] == "1"]
        if len(modal) != 1 or modal[0] != records[-1]:
            return None
        i, m = modal[0]
        if (i < len(boundary[3].splitlines()) or int(m["ticks"]) <= boundary[2]
                or type(snap.raw.get("ticks")) is not int
                or not lines[i].endswith("\n") or not snap.foreground_process.named(m["app"])
                or not m["app"] or snap.front_window_is_dialog_record is not True
                or int(m["ticks"]) > snap.raw.get("ticks", -1)
                or dlg.title != m["title"] or dlg._d.get("ptr") != f"0x{int(m['win'], 16):08x}"):
            return None
        if not any(rule.front_app == m["app"] and rule.title == dlg.title
                   for guard in self.guard_pipeline.guards if isinstance(guard, guards.SystemAlertGuard)
                   for rule in guard.expected_dialogs):
            return None
        return lease, snap.foreground_process, "".join(lines[:i + 1])

    def _dialog_closed(self, witness, snap):
        if witness is None or witness is not self._pending_dialog:
            return
        owned = self._dialog_sample_owned(witness, snap)
        self._pending_dialog = None
        lease, _, prefix = witness
        if (owned and snap.front_window_is_dialog_record is False
                and snap.front_window() is not None and not snap.modal_active
                and not any(w.visible and w.is_dialog for w in snap.windows)
                and getattr(self.session, "epoch", None) == 0
                and lease == self.session.lease_identity
                and (self._read_log() or "").startswith(prefix)):
            self._alert_prefix = prefix
            self._alert_lease = lease
        self.enforce_guards(step="expected_dialog_closed", snapshot=snap)

    @classmethod
    def from_session(cls, session: Any, **kwargs: Any) -> "UiDriver":
        return cls(session=session, **kwargs)

    def close(self, *, close_session: bool | None = None) -> None:
        """Release owned VNC/RPC/transport handles (and ``session`` if requested)."""
        closed_ids: set[int] = set()

        def _safe_close(obj: Any) -> None:
            if obj is None or id(obj) in closed_ids:
                return
            closed_ids.add(id(obj))
            close_fn = getattr(obj, "close", None)
            if callable(close_fn):
                try:
                    close_fn()
                except Exception:
                    pass

        vnc_client = self._vnc
        self._vnc = None
        if vnc_client is not None:
            _safe_close(vnc_client)
            if self.session is not None:
                if getattr(self.session, "_vnc_client", None) is vnc_client:
                    try:
                        self.session._vnc_client = None
                    except Exception:
                        pass
                if getattr(self.session, "_console_client", None) is vnc_client:
                    try:
                        self.session._console_client = None
                    except Exception:
                        pass

        rpc_client = self._rpc_client
        self._rpc_client = None
        if rpc_client is not None:
            _safe_close(rpc_client)
            if self.session is not None and getattr(self.session, "_rpc_client", None) is rpc_client:
                try:
                    self.session._rpc_client = None
                except Exception:
                    pass

        transport = self._explicit_transport
        self._explicit_transport = None
        if transport is not None:
            _safe_close(transport)

        should_close_session = self._close_session if close_session is None else close_session
        if should_close_session and self.session is not None:
            _safe_close(self.session)

    def __enter__(self) -> "UiDriver":
        return self

    def __exit__(self, *_args: object) -> None:
        self.close()

    @property
    def last_snapshot(self) -> uidump.Snapshot | None:
        return self._last_snapshot

    def finder_observation_session(self) -> session_mod.GuestSession | None:
        """Only pair a session-owned snapshot with that session's own input."""
        guest = self.session
        if (isinstance(guest, session_mod.GuestSession) and self._foreground_qualified
                and (self._explicit_transport is None or self._explicit_transport is guest.snapshot_transport)
                and self._vnc_or_none() is guest.console):
            return guest
        return None

    def _vnc_or_none(self) -> Any:
        if self._vnc is not None:
            if self._console_owned_by_session and self.session is not None:
                raw = getattr(self._vnc, "client", self._vnc)
                if getattr(raw, "is_stale", False):
                    self._vnc = None
                    self._console_owned_by_session = False
            if self._vnc is not None:
                return self._vnc
        if self.session is not None:
            for attr in ("console", "_console_client", "vnc", "_vnc_client"):
                existing = getattr(self.session, attr, None)
                if existing is not None:
                    return existing
        return None

    @property
    def vnc(self) -> Any:
        return self._acquire_vnc("vnc")

    @property
    def console(self) -> Any:
        return self._acquire_vnc("console")

    def _acquire_vnc(self, step: str) -> Any:
        # Until acquisition returns a client, only the session owns this dispatch.
        owner = self._lease_owner()
        try:
            existing = self._vnc_or_none()
            if existing is not None:
                return existing
            if self.session is not None:
                session_transport = getattr(self.session, "console_transport", "vnc")
                transport = (
                    self._console_transport
                    if self._console_transport is not None
                    else session_transport
                )
                if transport != "vnc":
                    if (
                        self._console_transport is None or session_transport == transport
                    ) and callable(getattr(self.session, "attach_console", None)):
                        client = self.session.attach_console()
                        self._vnc = client
                        self._console_owned_by_session = True
                        return client
                    rpc_client = self._rpc_client or getattr(self.session, "_rpc_client", None)
                    if rpc_client is None and callable(getattr(self.session, "attach_rpc", None)):
                        rpc_client = self.session.attach_rpc()
                    if rpc_client is not None:
                        runner = getattr(self.session, "runner", None)
                        guarded = getattr(runner, "guarded_client", None)
                        raw_rpc = (
                            rpc_client.client
                            if callable(guarded) and isinstance(rpc_client, session_mod.LeaseBoundClient)
                            else rpc_client
                        )
                        raw_console = vnc_mod.RpcConsole(raw_rpc, owns_rpc=False)
                        client = guarded(raw_console) if callable(guarded) else raw_console
                        self._vnc = client
                        self._console_owned_by_session = True
                        return client
                else:
                    attach = getattr(self.session, "attach_vnc", None) or getattr(
                        self.session, "attach_console", None
                    )
                    if callable(attach):
                        client = attach()
                        self._vnc = client
                        self._console_owned_by_session = True
                        return client
            elif self._rpc_client is not None:
                transport = session_mod.resolve_console_transport(self._console_transport)
                if transport in ("shm", "rpc"):
                    client = vnc_mod.RpcConsole(self._rpc_client, owns_rpc=False)
                    self._vnc = client
                    return client
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal(step, exc, owner)
            raise
        raise RuntimeError("UiDriver has no console client configured")

    def use_file_snapshots(
        self,
        dump_dir: Path | str | None = None,
        *,
        qualified: bool | None = None,
    ) -> None:
        target = Path(dump_dir) if dump_dir is not None else self._dump_dir
        if target is None:
            raise ValueError("dump_dir is required for file-poll snapshot transport")
        self._dump_dir = target
        use_qualified = self._foreground_qualified if qualified is None else bool(qualified)
        self._foreground_qualified = use_qualified
        transport = session_mod.FilePollSnapshotTransport(target, qualified=use_qualified)
        self._explicit_transport = transport
        if self.session is not None and hasattr(self.session, "snapshot_transport"):
            self.session.snapshot_transport = transport

    def use_rpc_snapshots(
        self,
        rpc_client: Any = None,
        *,
        qualified: bool | None = None,
        dialog_text: bool = False,
        contract_phase: str | None = None,
    ) -> None:
        client = rpc_client if rpc_client is not None else self._rpc_client
        if client is None and self.session is not None:
            client = getattr(self.session, "_rpc_client", None)
            if client is None and callable(getattr(self.session, "attach_rpc", None)):
                client = self.session.attach_rpc()
        if client is None:
            raise RuntimeError("UiDriver has no RPC client configured")
        self._rpc_client = client
        use_qualified = (
            self._foreground_qualified if qualified is None else bool(qualified)
        )
        self._foreground_qualified = use_qualified
        transport = _NonceRpcSnapshotTransport(
            client,
            qualified=use_qualified,
            dialog_text=dialog_text,
            contract_phase=contract_phase,
        )
        self._explicit_transport = transport
        if self.session is not None and hasattr(self.session, "snapshot_transport"):
            self.session.snapshot_transport = transport

    def _read_log(self) -> str | None:
        if self._explicit_log_fn is not None:
            return self._explicit_log_fn()
        if self.session is not None:
            log_fn = getattr(self.session, "log_text", None)
            if callable(log_fn):
                return log_fn()
            if isinstance(log_fn, str):
                return log_fn
            runner = getattr(self.session, "runner", None)
            if runner is not None and callable(getattr(runner, "log_text", None)):
                return runner.log_text()
        return None

    @property
    def _log_fn(self) -> Callable[[], str] | None:
        if self._explicit_log_fn is not None:
            return self._explicit_log_fn
        if self.session is not None:
            log_attr = getattr(self.session, "log_text", None)
            if callable(log_attr):
                return log_attr
            if isinstance(log_attr, str):
                return lambda: getattr(self.session, "log_text")
        return None

    @property
    def alive(self) -> Callable[[], bool] | None:
        if self._explicit_alive is not None:
            return self._explicit_alive
        if self.session is not None:
            is_running = getattr(self.session, "is_running", None)
            if callable(is_running):
                return is_running
            runner = getattr(self.session, "_runner", None)
            if runner is not None and callable(getattr(runner, "is_running", None)):
                return runner.is_running
        return None

    def verify_lease(self, *, require_live: bool = True) -> None:
        if self.session is None:
            return
        for attr in ("verify_lease", "check_lease", "verify"):
            fn = getattr(self.session, attr, None)
            if callable(fn):
                try:
                    fn(require_live=require_live)
                except TypeError:
                    fn()
                return

    def _run_lease_action(self, callback: Callable[[], Any], *, is_vnc_call: bool = False) -> Any:
        if self.session is None:
            return callback()
        # Avoid redundant ps revalidation when VNC is already wrapped in LeaseBoundClient,
        # which checks the lease around every VNC method invocation itself.
        if is_vnc_call and isinstance(self._vnc_or_none(), session_mod.LeaseBoundClient):
            return callback()
        action = getattr(self.session, "action", None)
        if callable(action):
            return action(callback)
        self.verify_lease()
        try:
            return callback()
        finally:
            self.verify_lease()

    @contextmanager
    def _geometry_dispatch(self, client: Any, step: str):
        # Both the setter and the fallback property read dispatch directly to
        # VNC. Only the bound client can identify whose lease refused them.
        owner = client.runner if isinstance(client, session_mod.LeaseBoundClient) else None
        try:
            yield
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal(step, exc, owner)
            raise

    def _sync_geometry(self, snap: uidump.Snapshot | None, *, step: str) -> None:
        if not self.auto_sync_geometry or snap is None:
            return
        vnc_client = self._vnc_or_none()
        if vnc_client is not None:
            with self._geometry_dispatch(vnc_client, step):
                uidump.sync_guest_geometry(vnc_client, snap)

    def _guest_geometry(self, snap: uidump.Snapshot | None = None) -> tuple[int, int] | None:
        ref = snap if snap is not None else self._last_snapshot
        if ref is not None and isinstance(getattr(ref, "raw", None), dict):
            screen = ref.raw.get("screen")
            if isinstance(screen, dict):
                w, h = screen.get("width"), screen.get("height")
                if isinstance(w, int) and isinstance(h, int) and w > 0 and h > 0:
                    return (w, h)
        vnc_client = self._vnc_or_none()
        if vnc_client is not None:
            with self._geometry_dispatch(vnc_client, "capture_region"):
                geom = getattr(vnc_client, "_guest_geometry", None)
            if isinstance(geom, tuple) and len(geom) == 2:
                return geom
        return None

    def _safe_log_text(self) -> str | None:
        try:
            return self._read_log()
        except Exception:
            return None

    def capture_failure(
        self,
        step: str,
        reason: str,
        *,
        verdict_class: str = "FAIL",
        snapshot: uidump.Snapshot | None = None,
        snapshot_error: Exception | None = None,
        screenshot_path: Path | str | None = None,
        since_line: int = 0,
    ) -> failure_bundle.FailureBundle | None:
        if self.artifacts_dir is None:
            return None

        def capture_snapshot():
            if snapshot_error is not None:
                # The triggering request already failed. A diagnostic capture
                # must not retry it or fall back to a different transport.
                raise snapshot_error
            return self._raw_snapshot(timeout=2.0)

        return failure_bundle.capture_failure_bundle(
            self.artifacts_dir,
            step=step,
            reason=reason,
            verdict_class=verdict_class,
            session=self.session,
            vnc=self._vnc_or_none(),
            snapshot=snapshot if snapshot is not None else self._last_snapshot,
            # Use the same lease-bound transport as action snapshots without
            # calling snapshot(), which would try to capture a second bundle.
            snapshot_fn=capture_snapshot,
            screenshot_path=screenshot_path,
            log_text=self._safe_log_text(),
            log_fn=self._log_fn,
            since_line=since_line,
        )

    def _lease_owner(self, client: Any = None) -> session_mod.SlotRunner | None:
        # Bound VNC calls bypass the session action wrapper and use their own runner.
        if isinstance(client, session_mod.LeaseBoundClient):
            return client.runner
        if isinstance(self.session, session_mod.GuestSession):
            return self.session._runner
        if isinstance(self.session, session_mod.SlotRunner):
            return self.session
        return None

    def _capture_lease_refusal(
        self, step: str, exc: session_mod.LifecycleLeaseError,
        owner: session_mod.SlotRunner | None,
    ) -> None:
        if not self.capture_bundle_on_failure or self.artifacts_dir is None:
            return
        record = session_mod.classify_lease_refusal(owner, exc)
        verdict = "FAIL" if record["verdict"] == "FAIL" else "UNMEASURED"
        # Only the dispatch owner's pinned receipt identifies this refusal. Giving
        # the collector the ambient session would enable fresh VNC and log reads.
        try:
            failure_bundle.capture_failure_bundle(
                self.artifacts_dir, step=step, reason=str(exc), verdict_class=verdict,
                lease=owner.guard if owner is not None else None,
            )
        except Exception:
            # Bundle I/O is optional. The caller re-raises the original refusal.
            return

    def _try_capture_failure(
        self,
        step: str,
        reason: str,
        *,
        verdict_class: str = "FAIL",
        snapshot: uidump.Snapshot | None = None,
        snapshot_error: Exception | None = None,
        screenshot_path: Path | str | None = None,
    ) -> failure_bundle.FailureBundle | None:
        if not self.capture_bundle_on_failure or self.artifacts_dir is None:
            return None
        try:
            return self.capture_failure(
                step=step,
                reason=reason,
                verdict_class=verdict_class,
                snapshot=snapshot,
                snapshot_error=snapshot_error,
                screenshot_path=screenshot_path,
            )
        except Exception:
            return None

    def _guard_context(
        self,
        *,
        step: str,
        snapshot: uidump.Snapshot | None = None,
        screenshot_path: Path | str | None = None,
        phase: str = "live",
        since_line: int = 0,
    ) -> guards.GuardContext:
        text = self._read_log()
        return guards.GuardContext(
            step=step,
            snapshot=snapshot,
            log_text=text,
            screenshot_path=screenshot_path,
            phase=phase,
            profile=getattr(self.session, "profile", "") if self.session is not None else "",
            artifacts_dir=self.artifacts_dir,
            session=self.session,
            vnc=self._vnc_or_none(),
            dump_dir=self._dump_dir,
            since_line=since_line,
            extra={"alert_log_cursor": self._active_alert_cursor(text)},
        )

    def check_guards(
        self,
        *,
        step: str = "guard_check",
        snapshot: uidump.Snapshot | None = None,
        screenshot_path: Path | str | None = None,
        phase: str = "live",
        since_line: int = 0,
        pipeline: guards.GuardPipeline | None = None,
    ) -> list[guards.GuardFinding]:
        active = pipeline if pipeline is not None else self.guard_pipeline
        ctx = self._guard_context(
            step=step,
            snapshot=snapshot,
            screenshot_path=screenshot_path,
            phase=phase,
            since_line=since_line,
        )
        return active.check(ctx)

    def enforce_guards(
        self,
        *,
        step: str = "guard_check",
        snapshot: uidump.Snapshot | None = None,
        screenshot_path: Path | str | None = None,
        phase: str = "live",
        since_line: int = 0,
        pipeline: guards.GuardPipeline | None = None,
        capture_bundle: bool | None = None,
    ) -> list[guards.GuardFinding]:
        active = pipeline if pipeline is not None else self.guard_pipeline
        ctx = self._guard_context(
            step=step,
            snapshot=snapshot,
            screenshot_path=screenshot_path,
            phase=phase,
            since_line=since_line,
        )
        should_bundle = (
            self.capture_bundle_on_failure if capture_bundle is None else capture_bundle
        )
        return active.enforce(
            ctx,
            capture_bundle=should_bundle,
            bundle_dir=self.artifacts_dir,
        )

    def _raw_snapshot(self, *, timeout: float = 5.0) -> uidump.Snapshot:
        scoped = any(isinstance(g, guards.SystemAlertGuard) and g.expected_dialogs
                     for g in self.guard_pipeline.guards)
        if scoped:
            initial_run = (getattr(self.session, "lease_identity", None),
                           getattr(self.session, "epoch", None))
        if self._explicit_transport is not None:
            snap = self._run_lease_action(
                lambda: self._explicit_transport.snapshot(timeout=timeout)
            )
        elif self.session is not None and callable(getattr(self.session, "snapshot", None)):
            # GuestSession.snapshot() already wraps its transport in self.action().
            self.verify_lease()
            snap = self.session.snapshot(timeout=timeout)
            self.verify_lease()
        else:
            raise RuntimeError("UiDriver has no snapshot transport or GuestSession configured")
        if scoped:
            self._snapshot_run = (getattr(self.session, "lease_identity", None),
                                  getattr(self.session, "epoch", None))
            if self._snapshot_run != initial_run:
                self._opening_boundary = None
                self._snapshot_run = None
            else:
                self._observe_opening_boundary(snap)
        self._last_snapshot = snap
        return snap

    def snapshot(
        self,
        *,
        timeout: float = 5.0,
        enforce_guards: bool = True,
    ) -> uidump.Snapshot:
        """Capture a fresh lease-bound ``Snapshot``, sync geometry, and enforce guards."""
        owner = self._lease_owner()
        try:
            snap = self._raw_snapshot(timeout=timeout)
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("snapshot", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure("snapshot", str(exc), snapshot_error=exc)
            raise
        try:
            self._sync_geometry(snap, step="snapshot")
        except session_mod.LifecycleLeaseError:
            raise  # Already recorded at the VNC dispatch boundary.
        except Exception as exc:
            self._try_capture_failure("snapshot", str(exc), verdict_class="FAIL")
            raise
        if enforce_guards:
            self.enforce_guards(step="snapshot", snapshot=snap)
        return snap

    def _snapshot_for_wait(self, *, timeout: float = 5.0) -> uidump.Snapshot:
        # Waits run guards themselves on each poll; skip duplicate enforcement here.
        snap = self._raw_snapshot(timeout=timeout)
        self._sync_geometry(snap, step="wait_for")
        return snap

    def _guard_ctx_factory(self, step: str) -> Callable[[], guards.GuardContext]:
        return lambda: self._guard_context(step=step)

    def wait_for(
        self,
        predicate: Callable[[uidump.Snapshot], Any],
        *,
        step: str = "wait_for",
        timeout: float = 30.0,
        poll: float = 0.25,
        snapshot_timeout: float = 5.0,
        guards_pipeline: guards.GuardPipeline
        | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]]
        | None = None,
        enforce_guards: bool = True,
        capture_bundle_on_failure: bool | None = None,
    ) -> uidump.Snapshot:
        """Poll fresh snapshots until ``predicate(snap)`` is truthy or deadline expires."""
        effective_guards: Any
        if not enforce_guards:
            effective_guards = None
        elif guards_pipeline is not None:
            effective_guards = guards_pipeline
        else:
            effective_guards = self.guard_pipeline

        should_bundle = (
            self.capture_bundle_on_failure
            if capture_bundle_on_failure is None
            else capture_bundle_on_failure
        )
        snap = waits.wait_for_snapshot(
            self._snapshot_for_wait,
            predicate,
            step=step,
            timeout=timeout,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=effective_guards,
            guard_ctx_factory=self._guard_ctx_factory(step) if effective_guards is not None else None,
            session=self.session,
            vnc=self._vnc_or_none(),
            alive=self.alive,
            log_fn=self._log_fn,
            artifacts_dir=self.artifacts_dir,
            capture_bundle_on_failure=should_bundle,
            clock=self._clock,
            sleep=self._sleep,
        )
        self._last_snapshot = snap
        self._sync_geometry(snap, step=step)
        return snap

    def wait_for_window(
        self,
        *,
        title: str | None = None,
        title_contains: str | None = None,
        window_class: str | None = None,
        require_front_window: bool = False,
        timeout: float = 30.0,
        poll: float = 0.25,
        snapshot_timeout: float = 5.0,
        step: str | None = None,
        guards_pipeline: guards.GuardPipeline
        | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]]
        | None = None,
        enforce_guards: bool = True,
    ) -> uidump.Snapshot:
        """Wait until a window matching the criteria appears (and is frontmost if requested)."""
        label = step or f"wait_for_window:{title or title_contains or window_class or 'any'}"
        extra_criteria: dict[str, Any] = {"visible": True} if require_front_window else {}
        return self.wait_for(
            lambda snap: uidump.window_ready(
                snap,
                title=title,
                title_contains=title_contains,
                window_class=window_class,
                require_front_window=require_front_window,
                **extra_criteria,
            ),
            step=label,
            timeout=timeout,
            poll=poll,
            snapshot_timeout=snapshot_timeout,
            guards_pipeline=guards_pipeline,
            enforce_guards=enforce_guards,
        )

    def wait_window_absent(
        self,
        title: str,
        *,
        timeout: float = 20.0,
        samples: int = uidump.WINDOW_ABSENCE_SAMPLES,
        successor: Callable[[uidump.Snapshot], bool] | None = None,
        include_hidden: bool = False,
        poll: float = 0.3,
        snapshot_timeout: float = 3.0,
        enforce_guards: bool = True,
    ) -> uidump.Snapshot:
        """Wait until ``title`` is absent for ``samples`` consecutive qualifying snapshots."""
        if samples < 1:
            raise ValueError("samples must be >= 1")
        streak = 0
        last_snap: uidump.Snapshot | None = None
        last_present = False

        def _absent(snap: uidump.Snapshot) -> bool:
            nonlocal streak, last_snap, last_present
            last_snap = snap
            listed = snap.find(title=title, **({} if include_hidden else {"visible": True}))
            last_present = bool(listed)
            qualified = (
                not last_present
                and bool(snap.windows)
                and (successor is None or bool(successor(snap)))
            )
            streak = streak + 1 if qualified else 0
            return streak >= samples

        try:
            return self.wait_for(
                _absent,
                step=f"wait_window_absent:{title}",
                timeout=timeout,
                poll=poll,
                snapshot_timeout=snapshot_timeout,
                enforce_guards=enforce_guards,
            )
        except waits.WaitTimeoutError as exc:
            err = uidump.WindowAbsenceUnproven(str(exc), last_snap, last_present)
            err.bundle = exc.bundle  # type: ignore[attr-defined]
            raise err from exc

    def wait_for_region_settle(
        self,
        box: tuple[int, int, int, int],
        *,
        consecutive: int = 2,
        rms_threshold: float = 0.0,
        step: str = "wait_for_region_settle",
        timeout: float = 15.0,
        poll: float = 0.25,
        guards_pipeline: guards.GuardPipeline
        | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]]
        | None = None,
        enforce_guards: bool = True,
    ) -> waits.RegionSettleResult:
        """Wait for consecutive framebuffer captures of ``box`` to settle."""
        effective_guards: Any = None
        if enforce_guards:
            effective_guards = guards_pipeline if guards_pipeline is not None else self.guard_pipeline
        return waits.wait_for_region_settle(
            lambda path: self.capture_screen(path),
            box,
            consecutive=consecutive,
            rms_threshold=rms_threshold,
            step=step,
            timeout=timeout,
            poll=poll,
            guards_pipeline=effective_guards,
            guard_ctx_factory=self._guard_ctx_factory(step) if effective_guards is not None else None,
            session=self.session,
            alive=self.alive,
            log_fn=self._log_fn,
            artifacts_dir=self.artifacts_dir,
            capture_bundle_on_failure=self.capture_bundle_on_failure,
            clock=self._clock,
            sleep=self._sleep,
        )

    def click(
        self,
        x: int,
        y: int,
        *,
        settle: float = 0.2,
        snapshot: uidump.Snapshot | None = None,
    ) -> tuple[int, int]:
        """Click guest coordinate ``(x, y)`` over VNC with lease verification and geometry sync."""
        vnc_client = self._acquire_vnc("click")
        self._sync_geometry(snapshot if snapshot is not None else self._last_snapshot, step="click")
        owner = self._lease_owner(vnc_client)
        try:
            self._run_lease_action(
                lambda: vnc_client.click(x, y, settle=settle),
                is_vnc_call=True,
            )
            return (x, y)
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("click", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure("click", str(exc), verdict_class="FAIL", snapshot=snapshot)
            raise

    def click_when_converged(
        self,
        x: int,
        y: int,
        *,
        settle: float = 3.0,
        verify_cursor: bool = False,
        tolerance: int = console_frame.DEFAULT_POINTER_TOLERANCE_PX,
        snapshot: uidump.Snapshot | None = None,
    ) -> tuple[int, int]:
        """Click ``(x, y)`` after pointer convergence settle (and optional cursor check)."""
        vnc_client = self._acquire_vnc("click_when_converged")
        self._sync_geometry(snapshot if snapshot is not None else self._last_snapshot, step="click_when_converged")
        owner = self._lease_owner(vnc_client)
        try:
            def _do_click() -> None:
                if verify_cursor:
                    vnc_client.click_when_converged(
                        x, y, settle=settle, verify_cursor=True, tolerance=tolerance
                    )
                else:
                    vnc_client.click_when_converged(x, y, settle=settle)

            self._run_lease_action(_do_click, is_vnc_call=True)
            return (x, y)
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("click_when_converged", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure(
                "click_when_converged", str(exc), verdict_class="FAIL", snapshot=snapshot
            )
            raise

    def click_item(
        self,
        win: uidump.Window | None = None,
        *,
        snap: uidump.Snapshot | None = None,
        settle: float = 0.2,
        enforce_guards: bool = False,
        **criteria: Any,
    ) -> tuple[int, int]:
        """Locate an item in ``win`` (or front window) and click it via ``uidump.click_item``."""
        active_snap = snap if snap is not None else self.snapshot(enforce_guards=enforce_guards)
        target_win = win if win is not None else active_snap.front_window()
        if target_win is None:
            self._try_capture_failure(
                "click_item", "no front window in snapshot", snapshot=active_snap
            )
            raise AssertionError("no front window in snapshot")
        vnc_client = self._acquire_vnc("click_item")
        self._sync_geometry(active_snap, step="click_item")
        owner = self._lease_owner(vnc_client)
        try:
            return self._run_lease_action(
                lambda: uidump.click_item(vnc_client, active_snap, target_win, settle=settle, **criteria),
                is_vnc_call=True,
            )
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("click_item", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure(
                "click_item", str(exc), verdict_class="FAIL", snapshot=active_snap
            )
            raise

    def click_window(
        self,
        win: uidump.Window | None = None,
        *,
        snap: uidump.Snapshot | None = None,
        enforce_guards: bool = False,
        **find_criteria: Any,
    ) -> tuple[int, int]:
        """Click the center of ``win`` (or matched/front window) via ``uidump.click_window``."""
        active_snap = snap if snap is not None else self.snapshot(enforce_guards=enforce_guards)
        if win is not None:
            target_win = win
        elif find_criteria:
            target_win = uidump.assert_window(active_snap, **find_criteria)
        else:
            target_win = active_snap.front_window()
        if target_win is None:
            self._try_capture_failure(
                "click_window", "no matching or front window in snapshot", snapshot=active_snap
            )
            raise AssertionError("no matching or front window in snapshot")
        vnc_client = self._acquire_vnc("click_window")
        self._sync_geometry(active_snap, step="click_window")
        owner = self._lease_owner(vnc_client)
        try:
            return self._run_lease_action(
                lambda: uidump.click_window(vnc_client, active_snap, target_win),
                is_vnc_call=True,
            )
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("click_window", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure(
                "click_window", str(exc), verdict_class="FAIL", snapshot=active_snap
            )
            raise

    def type_text(self, text: str, *, delay: float = 0.0) -> None:
        """Send text over VNC with lease verification."""
        vnc_client = self._acquire_vnc("type_text")
        owner = self._lease_owner(vnc_client)
        try:
            self._run_lease_action(
                lambda: vnc_client.type_text(text, delay=delay),
                is_vnc_call=True,
            )
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("type_text", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure("type_text", str(exc), verdict_class="FAIL")
            raise

    def key(self, name: str) -> None:
        """Send a key or chord (e.g. ``'super-o'``, ``'enter'``) over VNC with lease verification."""
        vnc_client = self._acquire_vnc("key")
        owner = self._lease_owner(vnc_client)
        try:
            self._run_lease_action(lambda: vnc_client.key(name), is_vnc_call=True)
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("key", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure("key", str(exc), verdict_class="FAIL")
            raise

    def capture_screen(self, path: Path | str) -> Path:
        """Capture the full console framebuffer to ``path`` under lease verification."""
        dest = Path(path)
        dest.parent.mkdir(parents=True, exist_ok=True)
        vnc_client = self._acquire_vnc("capture_screen")

        def _do_capture() -> None:
            if getattr(vnc_client, "joined_capture_enabled", False):
                vnc_client.capture_joined(str(dest))
            else:
                vnc_client.capture(str(dest))

        owner = self._lease_owner(vnc_client)
        try:
            self._run_lease_action(_do_capture, is_vnc_call=True)
            return dest
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("capture_screen", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure("capture_screen", str(exc), verdict_class="FAIL")
            raise

    def capture_region(
        self,
        box: tuple[int, int, int, int],
        *,
        path: Path | str | None = None,
        snapshot: uidump.Snapshot | None = None,
    ) -> Image.Image:
        """Capture and crop a guest-coordinate ``box`` through the active console transport."""
        if (
            not isinstance(box, tuple)
            or len(box) != 4
            or any(type(v) is not int for v in box)
        ):
            raise ValueError(f"region box must be 4 integers, got {box!r}")
        left, top, right, bottom = box
        if right <= left or bottom <= top or left < 0 or top < 0:
            raise ValueError(f"invalid capture region box {box!r}")
        ref_snap = snapshot if snapshot is not None else self._last_snapshot
        console_client = self._acquire_vnc("capture_region")
        self._sync_geometry(ref_snap, step="capture_region")
        guest_geom = self._guest_geometry(ref_snap)
        owner = self._lease_owner(console_client)
        raw_console = getattr(console_client, "client", console_client)

        try:
            if getattr(raw_console, "supports_rect_capture_region", False):
                return self._run_lease_action(
                    lambda: console_client.capture_region(
                        box, path=path, guest_geometry=guest_geom
                    ),
                    is_vnc_call=True,
                )

            protocol = getattr(getattr(raw_console, "_client", None), "protocol", None)
            proto_w = getattr(protocol, "width", 0) or 0
            proto_h = getattr(protocol, "height", 0) or 0
            if (
                callable(getattr(raw_console, "capture_region", None))
                and not getattr(raw_console, "joined_capture_enabled", False)
                and isinstance(proto_w, int)
                and isinstance(proto_h, int)
                and proto_w > 0
                and proto_h > 0
            ):
                crop_box = console_frame.map_region_to_canvas(
                    box, guest_geom, (proto_w, proto_h)
                )
                cx, cy = crop_box[0], crop_box[1]
                rw, rh = crop_box[2] - cx, crop_box[3] - cy
                if path is not None:
                    dest = Path(path)
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    self._run_lease_action(
                        lambda: console_client.capture_region(str(dest), cx, cy, rw, rh),
                        is_vnc_call=True,
                    )
                    with Image.open(dest) as opened:
                        return opened.convert("RGB")
                with tempfile.TemporaryDirectory(prefix="sse2e-region-cap-") as tmp_dir:
                    reg_path = Path(tmp_dir) / "region.png"
                    self._run_lease_action(
                        lambda: console_client.capture_region(str(reg_path), cx, cy, rw, rh),
                        is_vnc_call=True,
                    )
                    with Image.open(reg_path) as opened:
                        return opened.convert("RGB")
        except session_mod.LifecycleLeaseError as exc:
            self._capture_lease_refusal("capture_region", exc, owner)
            raise
        except Exception as exc:
            self._try_capture_failure(
                "capture_region", str(exc), verdict_class="FAIL", snapshot=ref_snap
            )
            raise

        with tempfile.TemporaryDirectory(prefix="sse2e-region-cap-") as tmp_dir:
            full_path = Path(tmp_dir) / "full.png"
            self.capture_screen(full_path)
            with Image.open(full_path) as opened:
                rgb = opened.convert("RGB")
                try:
                    crop_box = console_frame.map_region_to_canvas(box, guest_geom, rgb.size)
                except Exception as exc:
                    self._try_capture_failure(
                        "capture_region", str(exc), verdict_class="FAIL", snapshot=ref_snap
                    )
                    raise
                cropped = rgb.crop(crop_box)
        if path is not None:
            console_frame._write_png_atomic(cropped, Path(path))
        return cropped

    def ocr_region(
        self,
        box: tuple[int, int, int, int],
        *,
        psm: int | None = None,
        timeout: float = 60.0,
        path: Path | str | None = None,
        snapshot: uidump.Snapshot | None = None,
    ) -> str:
        """Run ``sse2e.ocr.read`` (confirm-never-refute) on a cropped guest region."""
        cropped = self.capture_region(box, path=path, snapshot=snapshot)
        if path is not None:
            return ocr.read(path, psm=psm, timeout=timeout)
        with tempfile.TemporaryDirectory(prefix="sse2e-ocr-region-") as tmp_dir:
            crop_path = Path(tmp_dir) / "region.png"
            cropped.save(crop_path)
            return ocr.read(crop_path, psm=psm, timeout=timeout)
