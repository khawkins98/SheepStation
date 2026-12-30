"""App-owned backend for the native-NVRAM lane, using production acceptance CLI.

The app creates/imports and supervises each Mac, including in-process same-PID Restart.
Only the existing hilite driver sends guest input. No profile JSON is authored.
"""
from __future__ import annotations

import fcntl
import json
import os
import shutil
import signal
import stat
import subprocess
import time
from pathlib import Path

from sse2e import hilite, menus, newworld, rpc, session, siliconsheep, system_alert
from sse2e.console_frame import RpcConsole
from sse2e import nvram_lane
from sse2e.nvram_lane import Monitor
from sse2e import nvram_storage as storage
from sse2e.session import _launch_home


def app_restart_proof(old_log: str, verdict: dict, old_dir: Path) -> dict:
    """The slot's own typed exit record, not app stdout or a synthesized token."""
    return {"guest_reset": session._has_reset_ack(old_log),
            "slot_exit_75": (verdict.get("schema") == "ss-slot-verdict/1"
                             and verdict.get("boot_log") == str(old_dir / "boot.log")
                             and verdict.get("exit") == "75")}


def app_same_pid_restart_proof(full_text: str, gen0_offset: int, gen1_offset: int,
                               initial_log: Path, current_log: Path, is_alive: bool) -> dict:
    gen0_text = full_text[gen0_offset:gen1_offset]
    gen1_text = full_text[gen1_offset:]
    return {
        "guest_reset": session._has_reset_ack(gen0_text),
        "in_process_unwind": session._find_reset_unwind(gen0_text) is not None,
        "same_boot_log": initial_log.resolve() == current_log.resolve(),
        "same_pid_live": is_alive,
        "post_reset_ready": hilite.READY in gen1_text and hilite.SYSV_922 in gen1_text,
    }


def _validate_alert_mode(alert_mode: str) -> str:
    if alert_mode not in system_alert.MODES:
        raise ValueError(f"unknown system-alert mode {alert_mode!r}; "
                         f"expected one of {system_alert.MODES}")
    return alert_mode


def launch_overlays(env_args, ui_dir: Path, *,
                    alert_mode: str = system_alert.DEFAULT_MODE) -> dict[str, str]:
    """Build app-backend launch overlays for a functional guest boot.

    Arms NS_NM_TRACE=1 whenever ``alert_mode`` wants Notification Manager
    receipts (``enforce`` or ``report``) unless the caller explicitly passed
    ``NS_NM_TRACE`` in ``env_args``. Uses the trace reader rather than
    NS_NM_QUEUE because app-backend boots shut down via Finder Special >
    Shut Down / same-PID Restart without a host SIGUSR1 shutdown marker.
    """
    _validate_alert_mode(alert_mode)
    overlays = dict(value.split("=", 1) for value in env_args)
    # The actual profile binding/Off setting owns the native route; an
    # inherited manual switch must not mask a broken app default or handoff.
    overlays.pop("NS_NVRAM_NATIVE_WIRE", None)
    overlays.update(NS_UI_AUTH="1", NS_INPUT_LOCKOUT="1",
                    NS_UI_DUMP_DIR=str(ui_dir), NS_UI_FOREGROUND_SNAPSHOT="1",
                    NS_NVRAM_SERVICE_WITNESS="1")
    if system_alert.wants_trace(alert_mode):
        key, value = system_alert.NM_TRACE_ENV.split("=", 1)
        overlays.setdefault(key, value)
    return overlays


def score_boot_log(text: str, *, include_app_log: bool = True) -> system_alert.AlertReport:
    """Score one cleanly-exited app-backend boot log for unexpected alerts.

    Every functional boot is judged by ``system_alert.scan_nm`` (``NS_NM_TRACE``).
    Non-Appearance desktop boots also run ``system_alert.scan_log`` matching
    ``run_newworld``; boots that opened the Appearance control panel / Color
    Picker omit ``scan_log`` because those guest dialogs legitimately log
    ``[APP] ... modal=1``.
    """
    nm = system_alert.scan_nm(text)
    if not include_app_log:
        return nm
    return system_alert.combine(nm, system_alert.scan_log(text))


def score_same_pid_gen0(text: str, *, include_app_log: bool = True) -> system_alert.AlertReport:
    """Score Gen 0 of a same-PID restart before process exit.

    At restart within the same PID, [NM-TRACE] summary is not yet printed
    (it runs at atexit on final process shutdown). Check scan_nm for any
    positive alert installs, and scan_log for unexpected [APP] modal dialogs
    (omitted if Appearance was opened).
    """
    nm = system_alert.scan_nm(text, through_poweroff="")
    if nm.status == "alert":
        if include_app_log:
            log_rep = system_alert.scan_log(text)
            if log_rep.status == "alert":
                return system_alert.combine(nm, log_rep)
        return nm
    if include_app_log:
        return system_alert.scan_log(text)
    return system_alert.AlertReport("clear", "Appearance control panel open; log modal check omitted", source="log")


def score_same_pid_shutdown(full_text: str, gen1_text: str, *,
                            include_app_log: bool = True) -> system_alert.AlertReport:
    """Score the post-exit log of a same-PID run.

    ``scan_nm`` evaluates the entire process lifetime across all generations,
    verifying process-exit ``[NM-TRACE] summary`` and any unhandled alerts.
    ``scan_log`` evaluates only Gen 1 (``gen1_text``) so Gen-0 Appearance
    modals do not contaminate Gen-1's dialog check.
    """
    nm = system_alert.scan_nm(full_text)
    if not include_app_log:
        return nm
    return system_alert.combine(nm, system_alert.scan_log(gen1_text))


def judge_system_alert(result: dict, verdict: str, reasons: list[str], *,
                       alert_mode: str = system_alert.DEFAULT_MODE) -> tuple[str, list[str]]:
    """Apply ``sse2e.system_alert`` enforcement to an app-backend stage verdict.

    FAIL outranks UNMEASURED (matching ``run_installed_target_check.judge`` and
    ``hilite.judge``). In ``enforce`` mode, an unexpected alert forces FAIL and
    an unmeasured, missing, or unrecognized alert witness downgrades PASS to
    UNMEASURED. In ``report`` or ``off`` mode, the verdict is left unchanged
    while any recorded ``result["system_alert"]`` summary stays in the stage JSON.
    """
    _validate_alert_mode(alert_mode)
    if alert_mode != "enforce":
        return verdict, list(reasons)
    updated = list(reasons)
    record = result.get("system_alert")
    if not isinstance(record, dict) or not record.get("status"):
        if verdict == "PASS":
            updated.append("system-alert witness: no cleanly-exited boot log was scored")
            return "UNMEASURED", updated
        return verdict, updated
    status = record["status"]
    if status not in ("clear", "alert", "unmeasured"):
        updated.append(f"system-alert witness: unrecognized status {status!r}")
        return ("FAIL" if verdict == "FAIL" else "UNMEASURED"), updated
    report = system_alert.AlertReport(
        status=status,
        reason=record.get("reason", ""),
        alerts=list(record.get("alerts") or ()),
        source=record.get("source", ""),
    )
    forced = system_alert.scored(report, alert_mode)
    if forced == "FAIL":
        updated.append(f"system alert: {report.reason}")
        return "FAIL", updated
    if forced == "UNMEASURED":
        updated.append(f"system-alert witness: {report.reason}")
        return ("FAIL" if verdict == "FAIL" else "UNMEASURED"), updated
    return verdict, updated


def app_result_judge(base_judge, *, alert_mode: str = system_alert.DEFAULT_MODE):
    """Wrap a stage or hilite judge with ``sse2e.system_alert`` enforcement."""
    _validate_alert_mode(alert_mode)
    def judge(result: dict, **kwargs) -> tuple[str, list[str]]:
        verdict, reasons = base_judge(result, **kwargs)
        return judge_system_alert(result, verdict, reasons, alert_mode=alert_mode)
    return judge


class AppRun(hilite.Run):
    _wait_wrapper_before_term = True

    def __init__(self, *args, adapter, profile,
                 alert_mode: str = system_alert.DEFAULT_MODE, **kwargs):
        _validate_alert_mode(alert_mode)
        super().__init__(*args, **kwargs)
        self.adapter, self.app_profile = adapter, profile
        self.alert_mode = alert_mode
        self.vm_id = profile["id"]
        self.home = adapter.library / self.vm_id
        self.clone = Path(profile["system_disk"])
        self._appearance_opened = False
        self._alert_reports: list[system_alert.AlertReport] = []
        self.result.update(clone=str(self.clone), home=str(self.home), backend="app",
                           system_alerts=[])

    def _bind_vm_home(self) -> Path | None:
        return self.home

    def _bind_previous_logs(self, previous: Path | None) -> tuple[Path, ...]:
        seen: list[Path] = []
        for candidate in (previous, getattr(self, "_pre_launch_log", None)):
            if candidate is not None and candidate not in seen:
                seen.append(candidate)
        return tuple(seen)

    def _bind_started_ms(self) -> int | None:
        return getattr(self, "_launch_start_ms", None)

    def launch(self, ordinal):
        self._gen_offset = 0
        overlays = launch_overlays(self.args.env, self.ui, alert_mode=self.alert_mode)
        self._appearance_opened = False
        # Snapshot last_run.log right before spawning so a preceding app_refusal run
        # cannot let the next launch bind to the refusal log before reader_thread flips the link.
        try:
            self._pre_launch_log = (self.home / "last_run.log").resolve(strict=True)
        except OSError:
            self._pre_launch_log = None
        self._launch_start_ms = time.time_ns() // 1_000_000
        self.launch_label, self.launch_start = "siliconsheep", self._launch_start_ms // 1000
        self.proc = self.adapter.launch(self.vm_id, overlays, launcher=self.observer.launch)
        self.reader = session.OutputReader(self.proc)
        self.result["launches"].append({"ordinal": ordinal,
            "command": self.adapter.command("launch", "--id", self.vm_id), "overlays": overlays})
        self.await_ready(ordinal, launch_timeout=self.args.launch_timeout)

    def _open_console(self, boot_log: Path):
        listen_prefix = "[RPC] C2.0 server listening at "
        deadline = time.monotonic() + 10.0
        socket_path: Path | None = None
        while True:
            text = (
                self.guard.read_text(boot_log, require_live=self.alive())
                if self.guard
                else boot_log.read_text(errors="replace")
            )
            count = text.count(listen_prefix)
            if count > 1:
                raise hilite.HarnessRefusal(
                    f"expected at most 1 RPC listener in {boot_log}, found {count}"
                )
            if count == 1:
                socket_path = rpc.socket_path_from_log(text)
                if socket_path is not None:
                    break
            if not self.alive() or time.monotonic() >= deadline:
                raise hilite.HarnessRefusal(
                    f"no unique RPC listener announced in {boot_log}"
                )
            time.sleep(0.2)
        client = rpc.RpcClient.connect(socket_path, timeout=20.0)
        try:
            return RpcConsole(client, owns_rpc=True)
        except BaseException:
            client.close()
            raise

    def open_appearance(self):
        self._appearance_opened = True
        return super().open_appearance()

    def _record_alert_report(self, ordinal: str, boot_log: Path | None,
                             report: system_alert.AlertReport | None) -> system_alert.AlertReport | None:
        if self.alert_mode == "off" or report is None:
            return None
        self._alert_reports.append(report)
        entry = dict(report.to_dict(), ordinal=ordinal, boot_log=str(boot_log),
                     mode=self.alert_mode, reader="trace")
        self.result.setdefault("system_alerts", []).append(entry)
        combined = system_alert.combine(*self._alert_reports)
        self.result["system_alert"] = dict(combined.to_dict(), mode=self.alert_mode,
                                           reader="trace")
        print(f"SYSTEM-ALERT ({self.alert_mode}, trace, {ordinal}): {report.status}: "
              f"{report.reason}", flush=True)
        return report

    def _record_boot_alert(self, ordinal: str, boot_log: Path | None,
                           text: str) -> system_alert.AlertReport | None:
        if self.alert_mode == "off":
            return None
        report = score_boot_log(text, include_app_log=not self._appearance_opened)
        return self._record_alert_report(ordinal, boot_log, report)

    def shutdown(self, ordinal: str) -> None:
        try:
            super().shutdown(ordinal)
        finally:
            if self.boot_log is not None and not self.alive() and self.boot_log.exists():
                if getattr(self, "guard", None):
                    full_text = self.guard.read_text(self.boot_log, require_live=False)
                else:
                    full_text = self.boot_log.read_text(errors="replace")
                report = score_same_pid_shutdown(full_text, self.finish_text(),
                                                 include_app_log=not self._appearance_opened)
                self._record_alert_report(ordinal, self.boot_log, report)

    def _special_select_kwargs(self, item_label: str) -> dict:
        snap = getattr(self, "snapshot_cache", None)
        if snap is None or not hasattr(self.vnc, "held_menu_review_select"):
            return {}
        special_menu = snap.menu_bar.menu("Special") if snap.menu_bar is not None else None
        menu_x = (
            (special_menu.left + special_menu.title_right) // 2
            if (
                special_menu is not None
                and special_menu.left is not None
                and special_menu.title_right is not None
                and special_menu.title_right > special_menu.left
            )
            else 247
        )
        bar_height = (
            snap.menu_bar.height
            if snap.menu_bar is not None and snap.menu_bar.height and snap.menu_bar.height > 0
            else 20
        )
        screen = snap.raw.get("screen") if isinstance(snap.raw, dict) else None
        guest_size = (
            (screen["width"], screen["height"])
            if isinstance(screen, dict)
            and isinstance(screen.get("width"), int)
            and isinstance(screen.get("height"), int)
            and screen["width"] > 0
            and screen["height"] > 0
            else None
        )

        def _lower_edge_review(path, menu, item):
            left, top, right, bottom = menus.locate_menu_item_bounds(
                path, menu, item, bar_height=bar_height, guest_size=guest_size,
            )
            return (left, max(top + 1, bottom - 1), right, max(top + 2, bottom + 1))

        def _select() -> str:
            try:
                menus.select_menu(
                    None,
                    "Special",
                    item_label,
                    vnc=self.vnc,
                    snapshot=snap,
                    allow_shortcut=False,
                    settle=2.5,
                    review=_lower_edge_review,
                )
                return "done"
            except menus.MenuSelectionError as exc:
                # Desktop CUDA can omit disabled Sleep visually (8 bands vs 9 items); only
                # fall back to fixed desktop coordinates on that structural band mismatch.
                if "could not align visual rows" in str(exc):
                    return "fallback"
                return "retry"

        return {"menu_x": menu_x, "visual_select": _select}

    def restart(self):
        old_log = self.boot_log
        old_ordinal = (self.result["launches"][-1]["ordinal"]
                       if self.result.get("launches") else "boot")
        gen0_offset = getattr(self, "_gen_offset", 0)

        def began():
            if not self.alive():
                return True
            txt = old_log.read_text(errors="replace")
            return session._has_reset_ack(txt[gen0_offset:])

        item_y = self.special_y(("Restart",))
        hilite._finder_shutdown_select(
            self.vnc,
            item_y=item_y,
            confirm=began,
            timeout=60,
            **self._special_select_kwargs("Restart"),
        )

        deadline = time.monotonic() + 30.0
        full_text = ""
        unwind: tuple[int, str] | None = None
        while time.monotonic() < deadline and self.alive():
            if self.guard:
                self.guard.verify()
            full_text = (self.guard.read_text(old_log, require_live=self.alive())
                         if self.guard else old_log.read_text(errors="replace"))
            unwind = session._find_reset_unwind(full_text, gen0_offset)
            if session._has_reset_ack(full_text[gen0_offset:]) and unwind is not None:
                break
            time.sleep(0.2)
        if unwind is None:
            unwind = session._find_reset_unwind(full_text, gen0_offset)
        if unwind is None:
            raise hilite.GuestFailure(
                f"app same-PID restart did not observe {hilite.CUDA_UNWIND} or {session.PMU_UNWIND_MARKER}"
            )
        unwind_idx, unwind_marker = unwind
        gen0_end = unwind_idx + len(unwind_marker)
        if gen0_end < len(full_text) and full_text[gen0_end] == "\n":
            gen0_end += 1
        gen0_text = full_text[gen0_offset:gen0_end]
        if self.alert_mode != "off":
            report = score_same_pid_gen0(gen0_text, include_app_log=not self._appearance_opened)
            self._record_alert_report(old_ordinal, old_log, report)
        self._appearance_opened = False
        self._gen_offset = gen0_end

        self.await_ready("restart", launch_timeout=self.args.launch_timeout)
        full_text = (self.guard.read_text(old_log, require_live=self.alive())
                     if self.guard else old_log.read_text(errors="replace"))
        proof = app_same_pid_restart_proof(full_text, gen0_offset, gen0_end,
                                           old_log, self.boot_log, self.alive())
        self.result["restart_proof"] = proof
        self.log("app-same-pid-restarted", **proof)
        if not all(proof.values()):
            raise hilite.GuestFailure(f"app same-PID restart lacks authentic in-process reset: {proof}")


def cold_inject(bundle: Path, fault: str, identity: str, artifacts: Path):
    """Destructive test-only operation on a stopped, privately created app Mac."""
    fd = os.open(bundle / ".storage.lock", os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        named, held = os.lstat(bundle / ".storage.lock"), os.fstat(fd)
        if (not stat.S_ISREG(held.st_mode) or held.st_nlink != 1 or named.st_nlink != 1
                or (named.st_dev, named.st_ino) != (held.st_dev, held.st_ino)):
            raise hilite.HarnessRefusal("fault injection lost its stopped bundle custody")
        path = bundle / "nvram-state/state.v1"
        before = path.read_bytes()
        (artifacts / "before-injection.v1").write_bytes(before)
        if fault == "missing-store":
            path.unlink()
            after = None
        else:
            after = storage.corrupt_for_test(before, identity, fault)
            path.write_bytes(after)
        (artifacts / "injection.json").write_text(json.dumps({"fault": fault,
            "before_sha256": storage.sha(before), "after_sha256": storage.sha(after) if after else None,
            "diagnostic_only": True}, indent=2)+"\n")
    finally:
        os.close(fd)


def app_refusal(run: AppRun, artifacts: Path):
    """Require an app launch refusal and preserve the Store bytes, without a guest verdict."""
    state = run.home / "nvram-state"
    before = {p.name: storage.file_sha(p) for p in state.iterdir() if p.is_file()}
    last_run_link = run.home / "last_run.log"
    previous_log: Path | None = None
    try:
        previous_log = last_run_link.resolve(strict=True)
    except OSError:
        previous_log = None
    started_ms = time.time_ns() // 1_000_000
    started = started_ms // 1000
    proc = run.adapter.launch(run.vm_id, {"NS_INPUT_LOCKOUT": "1"},
                              launcher=run.observer.launch)
    try:
        output, _ = proc.communicate(timeout=90)
    except subprocess.TimeoutExpired:
        # Bind while its app parent still lives, then stop only the exact
        # descendant. Never terminate the app first and orphan its engine.
        guard = run.observer.bind(proc, "siliconsheep", started,
                                  timeout=15, vm_home=run.home,
                                  previous_log=previous_log, started_ms=started_ms)
        guard.verify()
        target_pid = (guard.identity.emulator_pid
                      if hasattr(guard.identity, "vm_home")
                      else guard.identity.wrapper_pid)
        os.kill(target_pid, signal.SIGTERM)
        output, _ = proc.communicate(timeout=60)
        raise hilite.HarnessRefusal("app refusal exceeded the host bound")
    (artifacts / "app-refusal.out").write_text(output)
    try:
        log = (run.home / "last_run.log").resolve(strict=True)
    except OSError as exc:
        raise hilite.HarnessRefusal(f"app refusal last_run.log unavailable: {exc}") from exc
    legacy_lease = (log.parent.parents[1] / "lease"
                    if len(log.parent.parents) >= 2 and log.parent.parent.name == "runs"
                    else None)
    if legacy_lease is not None and session._lease_path_is_regular_slot_file(legacy_lease):
        identity = session.lifecycle_lease_identity(legacy_lease, invocation_pid=proc.pid,
            invocation_start=started, expected_binary=run.observer.binary, expected_label="siliconsheep",
            processes=session._host_processes(), require_live=False)
        fields = newworld.key_value_file(legacy_lease)
        if (identity.run_dir.resolve() != log.parent.resolve()
                or _launch_home(fields.get("env", "")) != run.home.resolve()):
            raise hilite.HarnessRefusal("app refusal log is not the finished owned lease")
        shutil.copytree(log.parent, artifacts / "refusal-slot", symlinks=True,
                        ignore=shutil.ignore_patterns("*.dsk", "*.img", "ata-clone-*"))
        text = log.read_text(errors="replace")
        identity_dict = identity.to_dict()
    else:
        try:
            nvram_lane._lstat_regular_dir(run.home, "app refusal vm home")
            vm_home = run.home.resolve(strict=True)
            if vm_home.name != run.home.name or vm_home.name != run.vm_id:
                raise hilite.HarnessRefusal("app refusal vm home does not match vm_id")
            log, _logs_stat, _log_stat = nvram_lane._resolve_direct_boot_log(vm_home)
        except session.LifecycleLeaseError as exc:
            raise hilite.HarnessRefusal(f"app refusal direct launch log invalid: {exc}") from exc
        if previous_log is not None and log == previous_log:
            raise hilite.HarnessRefusal("app refusal last_run.log still points to previous run")
        receipt = vm_home / nvram_lane.RECEIPT_FILE
        try:
            os.lstat(receipt)
        except FileNotFoundError:
            pass
        except OSError as exc:
            raise hilite.HarnessRefusal(f"app refusal receipt check failed: {exc}") from exc
        else:
            raise hilite.HarnessRefusal("app refusal left launch-receipt.json behind")
        events = siliconsheep.parse_events(output)
        launched = [(i, e) for i, e in enumerate(events)
                    if e.get("event") == "launched" and e.get("id") == run.vm_id]
        stopped = [(i, e) for i, e in enumerate(events)
                   if e.get("event") == "stopped" and e.get("id") == run.vm_id]
        if (len(launched) != 1 or len(stopped) != 1
                or launched[0][0] >= stopped[0][0]
                or bool(stopped[0][1].get("admissionTimedOut"))
                or type(stopped[0][1].get("code")) is not int
                or stopped[0][1]["code"] == 0):
            raise hilite.HarnessRefusal("app refusal did not emit launched and nonzero stopped events")
        refusal_dir = artifacts / "refusal-slot"
        refusal_dir.mkdir(parents=True, exist_ok=True)
        try:
            raw_log = nvram_lane._read_regular_file_bytes(log)
        except session.LifecycleLeaseError as exc:
            raise hilite.HarnessRefusal(f"app refusal log read refused: {exc}") from exc
        (refusal_dir / "boot.log").write_bytes(raw_log)
        text = raw_log.decode("utf-8", errors="replace")
        identity_dict = {
            "backend": "direct-rust",
            "vm_home": str(vm_home),
            "vm_id": run.vm_id,
            "boot_log": str(log),
            "events": {"launched": launched[0][1], "stopped": stopped[0][1]},
        }
    after = {p.name: storage.file_sha(p) for p in state.iterdir() if p.is_file()}
    if (proc.returncode == 0 or "[NVRAM-NATIVE-WIRE] REFUSED" not in text
            or "[READY]" in text or "[OFCI]" in text or before != after):
        raise hilite.GuestFailure("app native refusal did not preserve the expected pre-guest boundary")
    run.result["refusal"] = {"exit": proc.returncode, "before": before, "after": after,
                              "identity": identity_dict}


def worker(args, lane) -> int:
    if args.stage == "reset":
        from sse2e.nvram_reset_lane import worker as reset_worker
        return reset_worker(args, lane)
    root = args.artifacts
    # Keep lifecycle identity checks on the selected file, including packaged
    # engines. Selecting only --app otherwise silently measures the checkout.
    engine = getattr(args, "engine", None) or lane.BINARY
    adapter = siliconsheep.PackagedAcceptance(args.app, root / "VMs", emulator=engine)
    # Packaged (SDL3 Console) launches open no VNC listener; authorise this process's
    # RPC input/SHM frame console ownership via --console-owner-pid in ui-test builds.
    adapter.console_owner_pid = os.getpid()
    request = root / "create.json"
    siliconsheep.create_request(request, args.system)
    value = json.loads(request.read_text())
    value["sheepssl"] = "off"
    if args.stage in ("legacy-no-import", "wire-off"):
        value["nativeNvram"] = False
    request.write_text(json.dumps(value, indent=2)+"\n")
    # This operation imports a stopped disk, never starts a guest. subprocess.run
    # owns/reaps its exact child on timeout; partial creation remains in this
    # private packet for inspection. The per-guest 355/360s bound is separate.
    created = adapter.create(request, timeout=900)
    lane.write(root / "created.json", created)
    profile = created["profile"]
    bundle = adapter.library / profile["id"]
    managed = Path(profile["system_disk"]).resolve()
    if managed == args.system.resolve() or managed.parent != bundle.resolve():
        raise hilite.HarnessRefusal("app did not import the source into its own private bundle")
    binding = profile.get("native_nvram_device")
    if (args.stage not in ("legacy-no-import", "wire-off")) and not binding:
        raise hilite.GuestFailure("eligible app creation did not default native NVRAM on")
    if args.stage in ("legacy-no-import", "wire-off") and binding:
        raise hilite.GuestFailure("explicit app opt-out created a native device")
    state = bundle / "nvram-state/state.v1"
    with Monitor(root / "leases", engine) as monitor:
        def factory(*pargs, **kwargs):
            return AppRun(*pargs, adapter=adapter, profile=profile, **kwargs)
        def drive(run):
            if args.stage in ("green", "black", "wire-off"):
                hilite.drive(run)
                if args.stage != "wire-off":
                    for reading in run.result["readings"]:
                        lane.native_reading(reading)
            elif args.stage in lane.REFUSALS or args.stage == "one-bank":
                lane.health_driver(run, "prime")
                cold_inject(bundle, args.stage, binding, root)
                if args.stage == "one-bank":
                    lane.health_driver(run, "one-bank")
                else:
                    app_refusal(run, root)
            elif args.stage == "legacy-no-import":
                lane.health_driver(run, "legacy-off")
                if (bundle / "nvram-state").exists():
                    raise hilite.GuestFailure("legacy app launch created a native namespace")
                legacy = bundle / ".sheepshaver_nvram"
                digest = storage.file_sha(legacy)
                enabled = adapter.one_shot("set-native-nvram", "--id", profile["id"], "--state", "on")
                lane.write(root / "enabled.json", enabled)
                after = lane.health_driver(run, "first-native")
                if after["hiliteRGB"] != lane.LAVENDER or storage.file_sha(legacy) != digest:
                    raise hilite.GuestFailure("app On imported or changed legacy XPRAM")
                run.result["legacy_no_import"] = {"legacy_sha256": digest, "after": after}
            elif args.stage == "health":
                reading = lane.health_driver(run, "health")
                if reading["hiliteRGB"] != lane.LAVENDER:
                    raise hilite.GuestFailure("first default-on app boot did not start lavender")
            elif args.stage == "crash":
                lane.crash_driver(run, monitor, state, binding, root)
            run.result["stage_complete"] = True
        color = "Black" if args.stage == "black" else "Green"
        argv = ["--system", str(args.system), "--artifacts", str(root / "guest"),
                "--boot-timeout", "360", "--ready-timeout", "240",
                "--colors", "Azul", color, "--persist-color", color]
        if args.stage == "wire-off":
            argv += ["--negative-control"]
        else:
            argv += ["--store-witness", "[NVRAM-NATIVE-WIRE] OWNER admitted"]
        base_judge = hilite.judge if args.stage in ("green", "black", "wire-off") else lane.stage_judge
        rc = hilite.main(argv, observer=monitor, driver=drive, run_factory=factory,
                         result_judge=app_result_judge(base_judge))
    if monitor.errors:
        raise hilite.HarnessRefusal("; ".join(monitor.errors))
    if rc == 0 and args.stage not in lane.REFUSALS and args.stage != "wire-off":
        profile = adapter.profile(profile["id"])["profile"]
        decoded = storage.inspect(state, profile["native_nvram_device"])
        expected = {"health": lane.LAVENDER, "green": lane.GREEN, "black": lane.BLACK}.get(args.stage)
        if decoded["selected_bank"] is None or decoded["partition_error"] or (expected and decoded["hiliteRGB"] != expected):
            raise hilite.GuestFailure("app selected-bank storage witness failed")
        lane.write(root / "storage-witness.json", decoded)
    return rc
